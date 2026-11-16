#include "codegen/lower.h"
#include "codegen/abi.h"
#include "codegen/mir.h"
#include "codegen/operand.h"
#include "codegen/type.h"
#include "ir/ir.h"

namespace rx::codegen {
namespace {
MOpcode selectBinaryOpcode(const std::string &op) {
  if (op == "add") {
    return MOpcode::Add;
  } else if (op == "sub") {
    return MOpcode::Sub;
  } else if (op == "mul") {
    return MOpcode::Mul;
  } else if (op == "sdiv") {
    return MOpcode::Div;
  } else if (op == "udiv") {
    return MOpcode::Divu;
  } else if (op == "srem") {
    return MOpcode::Rem;
  } else if (op == "urem") {
    return MOpcode::Remu;
  } else if (op == "and") {
    return MOpcode::And;
  } else if (op == "or") {
    return MOpcode::Or;
  } else if (op == "xor") {
    return MOpcode::Xor;
  } else if (op == "shl") {
    return MOpcode::Sll;
  } else if (op == "lshr") {
    return MOpcode::Srl;
  } else if (op == "ashr") {
    return MOpcode::Sra;
  }
  return MOpcode::Invalid;
}
} // namespace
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
        if (!parsed.ok) {
          return false;
        } else if (!isWordType(parsed.type, arena) &&
                   parsed.type != arena.getInteger(8) &&
                   parsed.type != arena.getInteger(1)) {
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
        continue;
      } else if (inst.kind == ir::Instruction::Kind::BINARY) {
        TypeParseResult parsed = parser.parse(inst.type);
        if (!parsed.ok) {
          return false;
        }
        resultType = parsed.type;
      } else if (inst.kind == ir::Instruction::Kind::ICMP) {
        resultType = arena.getInteger(1);
      } else if (inst.kind == ir::Instruction::Kind::CAST) {
        TypeParseResult parsed = parser.parse(inst.operands[1]);
        if (!parsed.ok) {
          return false;
        }
        resultType = parsed.type;
      } else if (inst.kind == ir::Instruction::Kind::UNREACHABLE) {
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
    CgTypeId type = context.valueTypes[instruction.result];
    res.opcode = (isWordType(type, arena) ? MOpcode::Load32 : MOpcode::Load8);
    res.result = context.valueRegs[instruction.result];
    res.operands.push_back(MOperand{MOperandKind::VReg, addr, 0});
  } else if (instruction.kind == ir::Instruction::Kind::STORE) {
    TypeParseResult parsed = parser.parse(instruction.type);
    if (!parsed.ok) {
      return false;
    } else if (!isWordType(parsed.type, arena) &&
               parsed.type != arena.getInteger(8) &&
               parsed.type != arena.getInteger(1)) {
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
    res.opcode =
        (isWordType(parsed.type, arena) ? MOpcode::Store32 : MOpcode::Store8);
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
    if (instruction.operands.size() == 1) {
      int idx = context.blockIndices[instruction.operands[0]];
      res.opcode = MOpcode::Jump;
      res.operands.push_back(MOperand{MOperandKind::Block, idx, 0});
    } else {
      OperandResult decoded = decoder.decodeValue(
          instruction.operands[0], arena.getInteger(1), context.valueTypes);
      if (!decoded.ok) {
        return false;
      }
      VReg cond;
      materialize(decoded.value, context, block, cond);
      int thenBlock = context.blockIndices[instruction.operands[1]];
      int elseBlock = context.blockIndices[instruction.operands[2]];
      res.opcode = MOpcode::Branch;
      res.operands.push_back(MOperand{MOperandKind::VReg, cond, 0});
      res.operands.push_back(MOperand{MOperandKind::Block, thenBlock, 0});
      res.operands.push_back(MOperand{MOperandKind::Block, elseBlock, 0});
    }
  } else if (instruction.kind == ir::Instruction::Kind::BINARY) {
    return lowerBinary(instruction, context, block);
  } else if (instruction.kind == ir::Instruction::Kind::ICMP) {
    return lowerCompare(instruction, context, block);
  } else if (instruction.kind == ir::Instruction::Kind::CAST) {
    return lowerCast(instruction, context, block);
  } else if (instruction.kind == ir::Instruction::Kind::UNREACHABLE) {
    res.opcode = MOpcode::Unreachable;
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
bool MirLowerer::lowerBinary(const ir::Instruction &instruction,
                             FunctionContext &context, MBasicBlock &block) {
  CgTypeId type = context.valueTypes[instruction.result];
  MOpcode opcode = selectBinaryOpcode(instruction.op);
  if (opcode == MOpcode::Invalid) {
    return false;
  }
  OperandResult lhsDecoded =
      decoder.decodeValue(instruction.operands[0], type, context.valueTypes);
  OperandResult rhsDecoded =
      decoder.decodeValue(instruction.operands[1], type, context.valueTypes);
  if (!lhsDecoded.ok || !rhsDecoded.ok) {
    return false;
  }
  VReg lhs, rhs;
  materialize(lhsDecoded.value, context, block, lhs);
  materialize(rhsDecoded.value, context, block, rhs);
  MInstruction machine;
  machine.opcode = opcode;
  machine.result = context.valueRegs[instruction.result];
  machine.operands.push_back(MOperand{MOperandKind::VReg, lhs});
  machine.operands.push_back(MOperand{MOperandKind::VReg, rhs});
  block.instructions.push_back(machine);
  return true;
}
bool MirLowerer::lowerCompare(const ir::Instruction &instruction,
                              FunctionContext &context, MBasicBlock &block) {
  TypeParseResult parsed = parser.parse(instruction.type);
  if (!parsed.ok) {
    return false;
  }
  CgTypeId operandType = parsed.type;
  std::string pred = instruction.op;
  OperandResult lhsDecoded = decoder.decodeValue(
      instruction.operands[0], operandType, context.valueTypes);
  OperandResult rhsDecoded = decoder.decodeValue(
      instruction.operands[1], operandType, context.valueTypes);
  if (!lhsDecoded.ok || !rhsDecoded.ok) {
    return false;
  }
  VReg lhs, rhs, res = context.valueRegs[instruction.result];
  materialize(lhsDecoded.value, context, block, lhs);
  materialize(rhsDecoded.value, context, block, rhs);
  MInstruction machine;
  machine.result = res;
  if (pred == "slt") {
    machine.opcode = MOpcode::Slt;
    machine.operands.push_back(MOperand{MOperandKind::VReg, lhs});
    machine.operands.push_back(MOperand{MOperandKind::VReg, rhs});
  } else if (pred == "sgt") {
    machine.opcode = MOpcode::Slt;
    machine.operands.push_back(MOperand{MOperandKind::VReg, rhs});
    machine.operands.push_back(MOperand{MOperandKind::VReg, lhs});
  } else if (pred == "sge") {
    VReg test = createVReg(context.function, arena.getInteger(1), arena);
    DecodedOperand tmp;
    tmp.kind = OperandKind::Integer;
    tmp.type = arena.getInteger(1);
    tmp.bits = 1;
    VReg one;
    materialize(tmp, context, block, one);
    MInstruction comparison;
    comparison.result = test;
    comparison.opcode = MOpcode::Slt;
    comparison.operands.push_back(MOperand{MOperandKind::VReg, lhs});
    comparison.operands.push_back(MOperand{MOperandKind::VReg, rhs});
    block.instructions.push_back(comparison);
    machine.opcode = MOpcode::Xor;
    machine.operands.push_back(MOperand{MOperandKind::VReg, test});
    machine.operands.push_back(MOperand{MOperandKind::VReg, one});
  } else if (pred == "sle") {
    VReg test = createVReg(context.function, arena.getInteger(1), arena);
    DecodedOperand tmp;
    tmp.kind = OperandKind::Integer;
    tmp.type = arena.getInteger(1);
    tmp.bits = 1;
    VReg one;
    materialize(tmp, context, block, one);
    MInstruction comparison;
    comparison.result = test;
    comparison.opcode = MOpcode::Slt;
    comparison.operands.push_back(MOperand{MOperandKind::VReg, rhs});
    comparison.operands.push_back(MOperand{MOperandKind::VReg, lhs});
    block.instructions.push_back(comparison);
    machine.opcode = MOpcode::Xor;
    machine.operands.push_back(MOperand{MOperandKind::VReg, test});
    machine.operands.push_back(MOperand{MOperandKind::VReg, one});
  } else if (pred == "ult") {
    machine.opcode = MOpcode::Sltu;
    machine.operands.push_back(MOperand{MOperandKind::VReg, lhs});
    machine.operands.push_back(MOperand{MOperandKind::VReg, rhs});
  } else if (pred == "ugt") {
    machine.opcode = MOpcode::Sltu;
    machine.operands.push_back(MOperand{MOperandKind::VReg, rhs});
    machine.operands.push_back(MOperand{MOperandKind::VReg, lhs});
  } else if (pred == "uge") {
    VReg test = createVReg(context.function, arena.getInteger(1), arena);
    DecodedOperand tmp;
    tmp.kind = OperandKind::Integer;
    tmp.type = arena.getInteger(1);
    tmp.bits = 1;
    VReg one;
    materialize(tmp, context, block, one);
    MInstruction comparison;
    comparison.result = test;
    comparison.opcode = MOpcode::Sltu;
    comparison.operands.push_back(MOperand{MOperandKind::VReg, lhs});
    comparison.operands.push_back(MOperand{MOperandKind::VReg, rhs});
    block.instructions.push_back(comparison);
    machine.opcode = MOpcode::Xor;
    machine.operands.push_back(MOperand{MOperandKind::VReg, test});
    machine.operands.push_back(MOperand{MOperandKind::VReg, one});
  } else if (pred == "ule") {
    VReg test = createVReg(context.function, arena.getInteger(1), arena);
    DecodedOperand tmp;
    tmp.kind = OperandKind::Integer;
    tmp.type = arena.getInteger(1);
    tmp.bits = 1;
    VReg one;
    materialize(tmp, context, block, one);
    MInstruction comparison;
    comparison.result = test;
    comparison.opcode = MOpcode::Sltu;
    comparison.operands.push_back(MOperand{MOperandKind::VReg, rhs});
    comparison.operands.push_back(MOperand{MOperandKind::VReg, lhs});
    block.instructions.push_back(comparison);
    machine.opcode = MOpcode::Xor;
    machine.operands.push_back(MOperand{MOperandKind::VReg, test});
    machine.operands.push_back(MOperand{MOperandKind::VReg, one});
  } else if (pred == "ne") {
    VReg difference = createVReg(context.function, arena.getInteger(32), arena);
    DecodedOperand tmp;
    tmp.kind = OperandKind::Integer;
    tmp.type = arena.getInteger(32);
    tmp.bits = 0;
    VReg zero;
    materialize(tmp, context, block, zero);
    MInstruction diff;
    diff.result = difference;
    diff.opcode = MOpcode::Xor;
    diff.operands.push_back(MOperand{MOperandKind::VReg, lhs});
    diff.operands.push_back(MOperand{MOperandKind::VReg, rhs});
    block.instructions.push_back(diff);
    machine.opcode = MOpcode::Sltu;
    machine.operands.push_back(MOperand{MOperandKind::VReg, zero});
    machine.operands.push_back(MOperand{MOperandKind::VReg, difference});
  } else if (pred == "eq") {
    VReg difference = createVReg(context.function, arena.getInteger(32), arena);
    DecodedOperand tmp;
    tmp.kind = OperandKind::Integer;
    tmp.type = arena.getInteger(32);
    tmp.bits = 0;
    VReg zero;
    materialize(tmp, context, block, zero);
    tmp.kind = OperandKind::Integer;
    tmp.type = arena.getInteger(1);
    tmp.bits = 1;
    VReg one;
    materialize(tmp, context, block, one);
    MInstruction diff;
    diff.result = difference;
    diff.opcode = MOpcode::Xor;
    diff.operands.push_back(MOperand{MOperandKind::VReg, lhs});
    diff.operands.push_back(MOperand{MOperandKind::VReg, rhs});
    block.instructions.push_back(diff);
    VReg test = createVReg(context.function, arena.getInteger(1), arena);
    MInstruction comparison;
    comparison.result = test;
    comparison.opcode = MOpcode::Sltu;
    comparison.operands.push_back(MOperand{MOperandKind::VReg, zero});
    comparison.operands.push_back(MOperand{MOperandKind::VReg, difference});
    block.instructions.push_back(comparison);
    machine.opcode = MOpcode::Sltu;
    machine.operands.push_back(MOperand{MOperandKind::VReg, test});
    machine.operands.push_back(MOperand{MOperandKind::VReg, one});
  } else {
    return false;
  }
  block.instructions.push_back(machine);
  return true;
}
bool MirLowerer::lowerCast(const ir::Instruction &instruction,
                           FunctionContext &context, MBasicBlock &block) {
  TypeParseResult sourceParsed = parser.parse(instruction.type);
  if (!sourceParsed.ok) {
    return false;
  }
  CgTypeId sourceType = sourceParsed.type;
  CgTypeId targetType = context.valueTypes[instruction.result];
  OperandResult decoded = decoder.decodeValue(instruction.operands[0],
                                              sourceType, context.valueTypes);
  if (!decoded.ok) {
    return false;
  }
  VReg source, result = context.valueRegs[instruction.result], mask;
  materialize(decoded.value, context, block, source);
  MInstruction machine;
  machine.result = result;
  if (instruction.op == "zext" && sourceType == arena.getInteger(1) &&
      (targetType == arena.getInteger(8) ||
       targetType == arena.getInteger(32))) {
    machine.opcode = MOpcode::Copy;
    machine.operands.push_back(MOperand{MOperandKind::VReg, source});
  } else if (instruction.op == "trunc" && sourceType == arena.getInteger(8) &&
             targetType == arena.getInteger(1)) {
    DecodedOperand tmp;
    tmp.kind = OperandKind::Integer;
    tmp.type = arena.getInteger(32);
    tmp.bits = 1;
    materialize(tmp, context, block, mask);
    machine.opcode = MOpcode::And;
    machine.operands.push_back(MOperand{MOperandKind::VReg, source});
    machine.operands.push_back(MOperand{MOperandKind::VReg, mask});
  } else {
    return false;
  }
  block.instructions.push_back(machine);
  return true;
}

} // namespace rx::codegen
