#include "codegen/lower.h"
#include "codegen/abi.h"
#include "codegen/mir.h"
#include "codegen/operand.h"
#include "ir/ir.h"

namespace rx::codegen {
MirLowerer::MirLowerer(CgTypeArena &arena, TypeParser &parser,
                       LayoutComputer &layouts)
    : arena(arena), parser(parser), layouts(layouts), decoder(arena, parser) {}
bool MirLowerer::lower(const ir::Module &module, MModule &out) {
  if (!layouts.loadNamedTypes(module) || !collectSignatures(module)) {
    return false;
  }
  MModule ans;
  for (const auto &function : module.getFunctions()) {
    if (function.isDeclaration) {
      continue;
    }
    MFunction res;
    if (!lowerFunction(function, res)) {
      return false;
    }
    ans.functions.push_back(res);
  }
  out = ans;
  return true;
}
bool MirLowerer::isWordType(CgTypeId type, const CgTypeArena &arena) {
  const CgType &info = arena.get(type);
  if (info.kind == CgTypeKind::Pointer) {
    return true;
  } else if (info.kind == CgTypeKind::Integer) {
    return (info.bitWidth == 32);
  }
  return false;
}
bool MirLowerer::collectSignatures(const ir::Module &module) {
  signatures.clear();
  for (const auto &function : module.getFunctions()) {
    std::vector<CgTypeId> paramTypes;
    FunctionABI abi;
    std::string name = function.name;
    auto it = signatures.find(name);
    if (it != signatures.end()) {
      return false;
    }
    TypeParseResult returnResult = parser.parse(function.returnType);
    if (!returnResult.ok) {
      return false;
    }
    for (const auto &param : function.params) {
      TypeParseResult tmp = parser.parse(param.type);
      if (!tmp.ok) {
        return false;
      }
      paramTypes.push_back(tmp.type);
    }
    if (!computeFunctionABI(returnResult.type, paramTypes, arena,
                            function.isDeclaration, abi)) {
      return false;
    }
    if (abi.returnKind != ReturnKind::Void &&
        !isWordType(abi.returnType, arena)) {
      return false;
    }
    for (const auto &argument : abi.arguments) {
      if (!isWordType(argument.type, arena)) {
        return false;
      }
    }
    if (abi.arguments.size() > 8) {
      return false;
    }
    signatures[name] = abi;
  }
  return true;
}
bool MirLowerer::lowerFunction(const ir::Function &source, MFunction &out) {
  MFunction result;
  FunctionContext context{result};
  result.name = source.name;
  auto it = signatures.find(source.name);
  if (it == signatures.end()) {
    return false;
  }
  result.abi = it->second;
  for (int i = 0; i < (int)source.params.size(); ++i) {
    const auto &argument = result.abi.arguments[i];
    std::string name = source.params[i].name;
    std::string valueName = "%" + name;
    VReg reg = createVReg(result, argument.type, arena, valueName);
    result.parameters.push_back(MParameter{name, reg, InvalidFrameIndex});
    context.valueTypes[valueName] = argument.type;
    context.valueRegs[valueName] = reg;
  }
  for (const auto &block : source.blocks) {
    int idx = result.blocks.size();
    result.blocks.push_back(MBasicBlock{block.label});
    context.blockIndices[block.label] = idx;
  }
  for (const auto &block : source.blocks) {
    for (const auto &inst : block.insts) {
      CgTypeId resultType = InvalidCgType;
      if (inst.kind == ir::Instruction::Kind::ALLOCA) {
        resultType = arena.getPointer();
      } else if (inst.kind == ir::Instruction::Kind::LOAD) {
        TypeParseResult parsed = parser.parse(inst.type);
        if (!parsed.ok || !isWordType(parsed.type, arena)) {
          return false;
        }
        resultType = parsed.type;
      } else if (inst.kind == ir::Instruction::Kind::CALL) {
        const FunctionABI &callee = signatures[inst.op];
        if (callee.returnKind == ReturnKind::Void) {
          continue;
        }
        resultType = callee.returnType;
      } else if (inst.kind == ir::Instruction::Kind::STORE) {
        continue;
      } else if (inst.kind == ir::Instruction::Kind::RET) {
        continue;
      } else if (inst.kind == ir::Instruction::Kind::BR) {
        if (inst.operands.size() != 1) {
          return false;
        }
        continue;
      } else {
        return false;
      }
      if (context.valueTypes.find(inst.result) != context.valueTypes.end()) {
        return false;
      }
      VReg reg = createVReg(result, resultType, arena, inst.result);
      context.valueTypes[inst.result] = resultType;
      context.valueRegs[inst.result] = reg;
    }
  }
  for (int i = 0; i < (int)source.blocks.size(); i++) {
    const auto &block = source.blocks[i];
    for (const auto &inst : block.insts) {
      if (!lowerInstruction(inst, context, result.blocks[i])) {
        return false;
      }
    }
  }
  out = result;
  return true;
}
bool MirLowerer::lowerInstruction(const ir::Instruction &instruction,
                                  FunctionContext &context,
                                  MBasicBlock &block) {
  MInstruction res;
  if (instruction.kind == ir::Instruction::Kind::ALLOCA) {
    TypeParseResult parsed = parser.parse(instruction.type);
    if (!parsed.ok) {
      return false;
    }
    CgLayout layout;
    if (!layouts.getLayout(parsed.type, layout)) {
      return false;
    }
    FrameIndex object =
        addStackObject(context.function, layout.size, layout.align,
                       StackObjectKind::Alloca, instruction.result);
    res.opcode = MOpcode::FrameAddr;
    res.result = context.valueRegs[instruction.result];
    res.operands.push_back(MOperand{MOperandKind::FrameIndex, object, 0});
  } else if (instruction.kind == ir::Instruction::Kind::LOAD) {
    OperandResult decoded = decoder.decodeValue(
        instruction.operands[0], arena.getPointer(), context.valueTypes);
    if (!decoded.ok) {
      return false;
    }
    VReg addr;
    materialize(decoded.value, context, block, addr);
    res.opcode = MOpcode::Load32;
    res.result = context.valueRegs[instruction.result];
    res.operands.push_back(MOperand{MOperandKind::VReg, addr, 0});
  } else if (instruction.kind == ir::Instruction::Kind::STORE) {
    TypeParseResult parsed = parser.parse(instruction.type);
    if (!parsed.ok || !isWordType(parsed.type, arena)) {
      return false;
    }
    OperandResult decodedValue = decoder.decodeValue(
        instruction.operands[0], parsed.type, context.valueTypes);
    OperandResult decodedAddr = decoder.decodeValue(
        instruction.operands[1], arena.getPointer(), context.valueTypes);
    if (!decodedValue.ok || !decodedAddr.ok) {
      return false;
    }
    VReg value, addr;
    materialize(decodedValue.value, context, block, value);
    materialize(decodedAddr.value, context, block, addr);
    res.opcode = MOpcode::Store32;
    res.operands.push_back(MOperand{MOperandKind::VReg, value, 0});
    res.operands.push_back(MOperand{MOperandKind::VReg, addr, 0});
  } else if (instruction.kind == ir::Instruction::Kind::CALL) {
    const FunctionABI &callee = signatures.at(instruction.op);
    res.opcode = MOpcode::Call;
    res.call.callee = instruction.op;
    res.call.abi = callee;
    for (const auto &operand : instruction.operands) {
      OperandResult decoded = decoder.decodeTyped(operand, context.valueTypes);
      if (!decoded.ok) {
        return false;
      }
      VReg addr;
      materialize(decoded.value, context, block, addr);
      res.call.arguments.push_back(MOperand{MOperandKind::VReg, addr, 0});
    }
    if (callee.returnKind == ReturnKind::Scalar) {
      res.result = context.valueRegs[instruction.result];
    }
  } else if (instruction.kind == ir::Instruction::Kind::RET) {
    res.opcode = MOpcode::Return;
    if (context.function.abi.returnKind == ReturnKind::Scalar) {
      OperandResult decoded = decoder.decodeValue(
          instruction.operands[0], context.function.abi.returnType,
          context.valueTypes);
      if (!decoded.ok) {
        return false;
      }
      VReg addr;
      materialize(decoded.value, context, block, addr);
      res.operands.push_back(MOperand{MOperandKind::VReg, addr, 0});
    }
  } else if (instruction.kind == ir::Instruction::Kind::BR) {
    int idx = context.blockIndices[instruction.operands[0]];
    res.opcode = MOpcode::Jump;
    res.operands.push_back(MOperand{MOperandKind::Block, idx, 0});
  } else {
    return false;
  }
  block.instructions.push_back(res);
  return true;
}
void MirLowerer::materialize(const DecodedOperand &operand,
                             FunctionContext &context, MBasicBlock &block,
                             VReg &out) {
  VReg reg;
  MInstruction load;
  MOperand imm;
  imm.kind = MOperandKind::Immediate;
  load.opcode = MOpcode::LoadImm;
  if (operand.kind == OperandKind::ValueRef) {
    out = context.valueRegs[operand.name];
    return;
  } else if (operand.kind == OperandKind::Integer) {
    reg = createVReg(context.function, operand.type, arena);
    imm.bits = operand.bits;
    load.result = reg;
    load.operands.push_back(imm);
  } else if (operand.kind == OperandKind::Null) {
    reg = createVReg(context.function, operand.type, arena);
    imm.bits = 0;
    load.result = reg;
    load.operands.push_back(imm);
  }
  block.instructions.push_back(load);
  out = reg;
}
} // namespace rx::codegen
