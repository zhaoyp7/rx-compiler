#include "codegen/lower.h"
#include "codegen/abi.h"
#include "codegen/layout.h"
#include "codegen/mir.h"
#include "codegen/operand.h"
#include "codegen/type.h"
#include "ir/ir.h"
#include <algorithm>
#include <map>

namespace rx::codegen {
namespace {
struct PhiCopy {
  VReg destination;
  MOperand source;
};
void appendPhiCopy(const PhiCopy &copy, MBasicBlock &block) {
  MOpcode opcode = (copy.source.kind == MOperandKind::VReg) ? MOpcode::Copy
                                                            : MOpcode::LoadImm;
  block.instructions.push_back(
      MInstruction{opcode, copy.destination, {copy.source}, {}});
}
void appendParallelCopies(std::vector<PhiCopy> copies, MFunction &function,
                          const CgTypeArena &arena, MBasicBlock &block) {
  copies.erase(std::remove_if(copies.begin(), copies.end(),
                              [](const PhiCopy &copy) {
                                return copy.source.kind == MOperandKind::VReg &&
                                       copy.source.index == copy.destination;
                              }),
               copies.end());
  while (!copies.empty()) {
    auto ready =
        std::find_if(copies.begin(), copies.end(), [&](const PhiCopy &copy) {
          return std::none_of(
              copies.begin(), copies.end(), [&](const PhiCopy &other) {
                return other.source.kind == MOperandKind::VReg &&
                       other.source.index == copy.destination;
              });
        });
    if (ready != copies.end()) {
      appendPhiCopy(*ready, block);
      copies.erase(ready);
      continue;
    }
    VReg saved = copies.front().destination;
    VReg temp = createVReg(function, function.vregs[saved].type, arena);
    appendPhiCopy(PhiCopy{temp, {MOperandKind::VReg, saved, 0}}, block);
    for (auto &copy : copies) {
      if (copy.source.kind == MOperandKind::VReg &&
          copy.source.index == saved) {
        copy.source.index = temp;
      }
    }
  }
}
void placePhiEdgeCopies(int from, int to, std::vector<PhiCopy> copies,
                        MFunction &function, const CgTypeArena &arena) {
  MBasicBlock edge;
  appendParallelCopies(std::move(copies), function, arena, edge);
  if (edge.instructions.empty()) {
    return;
  }
  auto &instructions = function.blocks[from].instructions;
  if (instructions.back().opcode == MOpcode::Jump) {
    MInstruction jump = std::move(instructions.back());
    instructions.pop_back();
    for (auto &inst : edge.instructions) {
      instructions.push_back(std::move(inst));
    }
    instructions.push_back(std::move(jump));
    return;
  }
  int edgeIndex = (int)function.blocks.size();
  for (auto &operand : instructions.back().operands) {
    if (operand.kind == MOperandKind::Block && operand.index == to) {
      operand.index = edgeIndex;
    }
  }
  edge.label = "phi.edge." + std::to_string(from) + "." + std::to_string(to);
  edge.instructions.push_back(MInstruction{
      MOpcode::Jump, InvalidVReg, {{MOperandKind::Block, to, 0}}, {}});
  function.blocks.push_back(std::move(edge));
}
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
struct DivisionMagic {
  std::uint32_t multiplier;
  int shift;
  bool needsAdd;
};
int floorLog2(std::uint32_t value) {
  int shift = 0;
  while (value > 1) {
    value >>= 1;
    ++shift;
  }
  return shift;
}
std::int64_t signedWord(std::uint32_t bits) {
  std::int64_t value = bits;
  if ((bits & 0x80000000u) != 0) {
    value -= ((std::int64_t)1 << 32);
  }
  return value;
}
DivisionMagic computeUnsignedMagic(std::uint32_t divisor) {
  int shift = floorLog2(divisor);
  std::uint64_t scaled = ((std::uint64_t)1 << (32 + shift));
  std::uint64_t quotient = scaled / divisor;
  std::uint64_t remainder = scaled % divisor;
  bool needsAdd = (divisor - remainder >= ((std::uint64_t)1 << shift));
  if (needsAdd) {
    quotient = 2 * quotient + ((2 * remainder >= divisor) ? 1 : 0);
  }
  return DivisionMagic{(std::uint32_t)(quotient + 1), shift, needsAdd};
}
DivisionMagic computeSignedMagic(std::uint32_t magnitude) {
  int shift = floorLog2(magnitude);
  std::uint64_t scaled = ((std::uint64_t)1 << (31 + shift));
  std::uint64_t quotient = scaled / magnitude;
  std::uint64_t remainder = scaled % magnitude;
  bool needsAdd = (magnitude - remainder >= ((std::uint64_t)1 << shift));
  if (needsAdd) {
    quotient = 2 * quotient + ((2 * remainder >= magnitude) ? 1 : 0);
  } else {
    shift--;
  }
  return DivisionMagic{(std::uint32_t)(quotient + 1), shift, needsAdd};
}
void appendBinary(MOpcode opcode, VReg result, VReg lhs, VReg rhs,
                  MBasicBlock &block) {
  MInstruction machine;
  machine.opcode = opcode;
  machine.result = result;
  machine.operands.push_back(MOperand{MOperandKind::VReg, lhs});
  machine.operands.push_back(MOperand{MOperandKind::VReg, rhs});
  block.instructions.push_back(machine);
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
  if (result.abi.returnKind == ReturnKind::Indirect) {
    result.hiddenReturn = createVReg(result, arena.getPointer(), arena);
  }
  for (int i = 0; i < (int)source.params.size(); ++i) {
    const auto &argument = result.abi.arguments[i];
    std::string name = source.params[i].name;
    std::string valueName = "%" + name;
    if (!registerValue(valueName, argument.type, context)) {
      return false;
    }
    VReg incoming;
    FrameIndex localObject = InvalidFrameIndex;
    if (argument.indirect) {
      incoming = createVReg(result, arena.getPointer(), arena);
      localObject = context.valueObjects[valueName];
    } else {
      incoming = context.valueRegs[valueName];
    }
    result.parameters.push_back(MParameter{name, incoming, localObject});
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
      } else if (inst.kind == ir::Instruction::Kind::LOAD ||
                 inst.kind == ir::Instruction::Kind::PHI) {
        TypeParseResult parsed = parser.parse(inst.type);
        if (!parsed.ok) {
          return false;
        }
        if (inst.kind == ir::Instruction::Kind::PHI &&
            classifyABIType(parsed.type, arena) != ABITypeKind::Scalar) {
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
      } else if (inst.kind == ir::Instruction::Kind::GEP) {
        resultType = arena.getPointer();
      } else {
        return false;
      }
      if (context.valueTypes.find(inst.result) != context.valueTypes.end()) {
        return false;
      }
      if (!registerValue(inst.result, resultType, context)) {
        return false;
      }
    }
  }
  MBasicBlock &entryBlock = result.blocks[0];
  for (int i = 0; i < (int)result.parameters.size(); i++) {
    const auto &parameter = result.parameters[i];
    const auto &argument = result.abi.arguments[i];
    if (!argument.indirect) {
      continue;
    }
    std::string valueName = "%" + parameter.name;
    VReg destination = context.valueRegs[valueName];
    appendFrameAddress(destination, parameter.localObject, entryBlock);
    if (!appendAggregateCopy(destination, parameter.incoming, argument.type,
                             context, entryBlock)) {
      return false;
    }
  }
  for (int i = 0; i < (int)source.blocks.size(); i++) {
    const auto &block = source.blocks[i];
    for (const auto &inst : block.insts) {
      if (inst.kind == ir::Instruction::Kind::PHI) {
        continue;
      }
      if (!lowerInstruction(inst, context, result.blocks[i])) {
        return false;
      }
    }
  }
  if (!lowerPhiEdges(source, context)) {
    return false;
  }
  out = result;
  return true;
}
bool MirLowerer::lowerPhiEdges(const ir::Function &source,
                               FunctionContext &context) {
  for (int to = 0; to < (int)source.blocks.size(); to++) {
    std::map<int, std::vector<PhiCopy>> copiesByPredecessor;
    for (const auto &phi : source.blocks[to].insts) {
      if (phi.kind != ir::Instruction::Kind::PHI) {
        break;
      }
      VReg destination = context.valueRegs.at(phi.result);
      CgTypeId type = context.valueTypes.at(phi.result);
      for (std::size_t i = 0; i < phi.operands.size(); i += 2) {
        int from = context.blockIndices.at(phi.operands[i + 1]);
        auto &copies = copiesByPredecessor[from];
        if (!copies.empty() && copies.back().destination == destination) {
          continue;
        }
        OperandResult decoded =
            decoder.decodeValue(phi.operands[i], type, context.valueTypes);
        if (!decoded.ok) {
          return false;
        }
        MOperand value =
            (decoded.value.kind == OperandKind::ValueRef)
                ? MOperand{MOperandKind::VReg,
                           context.valueRegs.at(decoded.value.name), 0}
                : MOperand{MOperandKind::Immediate, 0, decoded.value.bits};
        copies.push_back(PhiCopy{destination, value});
      }
    }
    for (auto &[from, copies] : copiesByPredecessor) {
      placePhiEdgeCopies(from, to, std::move(copies), context.function, arena);
    }
  }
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
    if (classifyABIType(type, arena) == ABITypeKind::Aggregate) {
      VReg destination = context.valueRegs[instruction.result];
      FrameIndex object = context.valueObjects[instruction.result];
      appendFrameAddress(destination, object, block);
      if (!appendAggregateCopy(destination, addr, type, context, block)) {
        return false;
      }
      return true;
    } else {
      res.opcode = (isWordType(type, arena) ? MOpcode::Load32 : MOpcode::Load8);
      res.result = context.valueRegs[instruction.result];
      res.operands.push_back(MOperand{MOperandKind::VReg, addr, 0});
    }
  } else if (instruction.kind == ir::Instruction::Kind::STORE) {
    TypeParseResult parsed = parser.parse(instruction.type);
    if (!parsed.ok) {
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
    if (classifyABIType(parsed.type, arena) == ABITypeKind::Aggregate) {
      return appendAggregateCopy(addr, value, parsed.type, context, block);
    }
    res.opcode =
        (isWordType(parsed.type, arena) ? MOpcode::Store32 : MOpcode::Store8);
    res.operands.push_back(MOperand{MOperandKind::VReg, value, 0});
    res.operands.push_back(MOperand{MOperandKind::VReg, addr, 0});
  } else if (instruction.kind == ir::Instruction::Kind::CALL) {
    return lowerCall(instruction, context, block);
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
    } else if (context.function.abi.returnKind == ReturnKind::Indirect) {
      auto returnType = context.function.abi.returnType;
      OperandResult decoded = decoder.decodeValue(
          instruction.operands[0], returnType, context.valueTypes);
      if (!decoded.ok) {
        return false;
      }
      VReg sourceAddr;
      materialize(decoded.value, context, block, sourceAddr);
      if (!appendAggregateCopy(context.function.hiddenReturn, sourceAddr,
                               returnType, context, block)) {
        return false;
      }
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
  } else if (instruction.kind == ir::Instruction::Kind::GEP) {
    return lowerGep(instruction, context, block);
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
  VReg result = context.valueRegs[instruction.result];
  if (tryLowerConstDivRem(opcode, type, lhsDecoded.value, rhsDecoded.value,
                          result, context, block)) {
    return true;
  }
  VReg lhs, rhs;
  materialize(lhsDecoded.value, context, block, lhs);
  materialize(rhsDecoded.value, context, block, rhs);
  appendBinary(opcode, result, lhs, rhs, block);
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
bool MirLowerer::registerValue(const std::string &name, CgTypeId type,
                               FunctionContext &context) {
  if (context.valueTypes.find(name) != context.valueTypes.end()) {
    return false;
  }
  ABITypeKind kind = classifyABIType(type, arena);
  VReg reg;
  if (kind == ABITypeKind::Scalar) {
    reg = createVReg(context.function, type, arena);
  } else if (kind == ABITypeKind::Aggregate) {
    CgLayout layout;
    if (!layouts.getLayout(type, layout)) {
      return false;
    }
    FrameIndex obj = addStackObject(context.function, layout.size, layout.align,
                                    StackObjectKind::Aggregate, name);
    reg = createVReg(context.function, arena.getPointer(), arena, name);
    context.valueObjects[name] = obj;
  }
  context.valueTypes[name] = type;
  context.valueRegs[name] = reg;
  return true;
}
void MirLowerer::appendFrameAddress(VReg destination, FrameIndex object,
                                    MBasicBlock &block) {
  MInstruction machine;
  machine.opcode = MOpcode::FrameAddr;
  machine.result = destination;
  machine.operands.push_back(MOperand{MOperandKind::FrameIndex, object});
  block.instructions.push_back(machine);
}
bool MirLowerer::appendAggregateCopy(VReg destination, VReg source,
                                     CgTypeId type, FunctionContext &context,
                                     MBasicBlock &block) {
  CgLayout layout;
  if (!layouts.getLayout(type, layout)) {
    return false;
  } else if (layout.size == 0) {
    return true;
  }
  DecodedOperand tmp;
  tmp.kind = OperandKind::Integer;
  tmp.type = arena.getInteger(32);
  tmp.bits = layout.size;
  VReg sizeReg;
  materialize(tmp, context, block, sizeReg);
  MInstruction machine;
  machine.opcode = MOpcode::Call;
  machine.result = InvalidVReg;
  machine.call.callee = "memmove";
  machine.call.abi = signatures["memmove"];
  machine.call.arguments.push_back(MOperand{MOperandKind::VReg, destination});
  machine.call.arguments.push_back(MOperand{MOperandKind::VReg, source});
  machine.call.arguments.push_back(MOperand{MOperandKind::VReg, sizeReg});
  block.instructions.push_back(machine);
  return true;
}
bool MirLowerer::lowerGep(const ir::Instruction &instruction,
                          FunctionContext &context, MBasicBlock &block) {
  TypeParseResult parsed = parser.parse(instruction.type);
  if (!parsed.ok) {
    return false;
  }
  CgTypeId currentType = parsed.type;
  OperandResult baseDecoded = decoder.decodeValue(
      instruction.operands[0], arena.getPointer(), context.valueTypes);
  if (!baseDecoded.ok) {
    return false;
  }
  VReg addr;
  materialize(baseDecoded.value, context, block, addr);
  int constantOffset = 0;
  VReg result = context.valueRegs[instruction.result];
  CgLayout layout;
  if (!layouts.getLayout(currentType, layout)) {
    return false;
  }
  int stride = layout.size;
  for (int i = 1; i < (int)instruction.operands.size(); i++) {
    const auto &operand = instruction.operands[i];
    OperandResult decoded = decoder.decodeTyped(operand, context.valueTypes);
    if (!decoded.ok) {
      return false;
    }
    if (i != 1) {
      CgType cur = arena.get(currentType);
      if (cur.kind == CgTypeKind::Array) {
        currentType = cur.elementType;
        if (!layouts.getLayout(currentType, layout)) {
          return false;
        }
        stride = layout.size;
      } else if (cur.kind == CgTypeKind::Struct) {
        if (!layouts.getLayout(currentType, layout)) {
          return false;
        }
        const auto *info = layouts.findStruct(cur.name);
        std::uint32_t field = decoded.value.bits;
        constantOffset += layout.fieldOffsets[field];
        currentType = info->fields[field];
        continue;
      } else {
        return false;
      }
    }
    if (decoded.value.kind == OperandKind::Integer) {
      constantOffset += decoded.value.bits * stride;
    } else {
      DecodedOperand tmp;
      tmp.kind = OperandKind::Integer;
      tmp.type = arena.getInteger(32);
      tmp.bits = stride;
      VReg indexReg, strideReg;
      materialize(decoded.value, context, block, indexReg);
      materialize(tmp, context, block, strideReg);
      VReg product = createVReg(context.function, arena.getInteger(32), arena);
      VReg nextAddr = createVReg(context.function, arena.getPointer(), arena);
      MInstruction multiply;
      multiply.opcode = MOpcode::Mul;
      multiply.result = product;
      multiply.operands.push_back(MOperand{MOperandKind::VReg, indexReg});
      multiply.operands.push_back(MOperand{MOperandKind::VReg, strideReg});
      block.instructions.push_back(multiply);
      MInstruction addition;
      addition.opcode = MOpcode::Add;
      addition.result = nextAddr;
      addition.operands.push_back(MOperand{MOperandKind::VReg, addr});
      addition.operands.push_back(MOperand{MOperandKind::VReg, product});
      block.instructions.push_back(addition);
      addr = nextAddr;
    }
  }
  MInstruction machine;
  machine.result = result;
  if (constantOffset) {
    DecodedOperand tmp;
    tmp.kind = OperandKind::Integer;
    tmp.type = arena.getInteger(32);
    tmp.bits = constantOffset;
    VReg offestReg;
    materialize(tmp, context, block, offestReg);
    machine.opcode = MOpcode::Add;
    machine.operands.push_back(MOperand{MOperandKind::VReg, addr});
    machine.operands.push_back(MOperand{MOperandKind::VReg, offestReg});
  } else {
    machine.opcode = MOpcode::Copy;
    machine.operands.push_back(MOperand{MOperandKind::VReg, addr});
  }
  block.instructions.push_back(machine);
  return true;
}
bool MirLowerer::lowerCall(const ir::Instruction &instruction,
                           FunctionContext &context, MBasicBlock &block) {
  const FunctionABI &callee = signatures.at(instruction.op);
  MInstruction machine;
  machine.opcode = MOpcode::Call;
  machine.call.callee = instruction.op;
  machine.call.abi = callee;
  for (const auto &operand : instruction.operands) {
    OperandResult decoded = decoder.decodeTyped(operand, context.valueTypes);
    if (!decoded.ok) {
      return false;
    }
    VReg addr;
    materialize(decoded.value, context, block, addr);
    machine.call.arguments.push_back(MOperand{MOperandKind::VReg, addr, 0});
  }
  if (callee.returnKind == ReturnKind::Scalar) {
    machine.result = context.valueRegs[instruction.result];
    block.instructions.push_back(machine);
    return true;
  } else if (callee.returnKind == ReturnKind::Void) {
    machine.result = 0;
    block.instructions.push_back(machine);
    return true;
  } else if (callee.returnKind == ReturnKind::Indirect) {
    machine.result = InvalidVReg;
    machine.call.resultObject = context.valueObjects[instruction.result];
    block.instructions.push_back(machine);
    appendFrameAddress(context.valueRegs[instruction.result],
                       machine.call.resultObject, block);
    return true;
  }
  return true;
}

bool MirLowerer::tryLowerConstDivRem(MOpcode opcode, CgTypeId type,
                                     const DecodedOperand &lhs,
                                     const DecodedOperand &rhs, VReg result,
                                     FunctionContext &context,
                                     MBasicBlock &block) {
  if ((opcode != MOpcode::Div && opcode != MOpcode::Divu &&
       opcode != MOpcode::Rem && opcode != MOpcode::Remu) ||
      type != arena.getInteger(32) || rhs.kind != OperandKind::Integer ||
      rhs.bits == 0) {
    return false;
  }
  bool isSigned = (opcode == MOpcode::Div || opcode == MOpcode::Rem);
  bool wantsRemainder = (opcode == MOpcode::Rem || opcode == MOpcode::Remu);
  std::int64_t divisor = (isSigned ? signedWord(rhs.bits) : rhs.bits);
  bool negative = (divisor < 0);
  std::uint32_t magnitude = (std::uint32_t)(negative ? -divisor : divisor);
  bool powerOfTwo = ((magnitude & (magnitude - 1)) == 0);
  // Quotient correction and remainder reconstruction cost more than rem
  // with the current emitter's register moves.
  if (opcode == MOpcode::Rem && !powerOfTwo &&
      computeSignedMagic(magnitude).needsAdd) {
    return false;
  }
  if (magnitude == 1 && wantsRemainder) {
    MInstruction zero;
    zero.opcode = MOpcode::LoadImm;
    zero.result = result;
    zero.operands.push_back(MOperand{MOperandKind::Immediate, 0, 0});
    block.instructions.push_back(zero);
    return true;
  }
  VReg dividend;
  materialize(lhs, context, block, dividend);
  if (magnitude == 1) {
    if (negative) {
      VReg zero = materializeWord(0, context, block);
      appendBinary(MOpcode::Sub, result, zero, dividend, block);
    } else {
      MInstruction copy;
      copy.opcode = MOpcode::Copy;
      copy.result = result;
      copy.operands.push_back(MOperand{MOperandKind::VReg, dividend});
      block.instructions.push_back(copy);
    }
    return true;
  }
  if (!isSigned && powerOfTwo) {
    if (wantsRemainder) {
      VReg mask = materializeWord(magnitude - 1, context, block);
      appendBinary(MOpcode::And, result, dividend, mask, block);
    } else {
      VReg shift = materializeWord(floorLog2(magnitude), context, block);
      appendBinary(MOpcode::Srl, result, dividend, shift, block);
    }
    return true;
  }
  VReg quotient = result;
  if (wantsRemainder || negative) {
    quotient = createVReg(context.function, type, arena);
  }
  if (powerOfTwo) {
    VReg shift = materializeWord(floorLog2(magnitude), context, block);
    VReg signShift = materializeWord(31, context, block);
    VReg sign =
        appendWordBinary(MOpcode::Sra, dividend, signShift, context, block);
    VReg mask = materializeWord(magnitude - 1, context, block);
    VReg bias = appendWordBinary(MOpcode::And, sign, mask, context, block);
    VReg adjusted =
        appendWordBinary(MOpcode::Add, dividend, bias, context, block);
    appendBinary(MOpcode::Sra, quotient, adjusted, shift, block);
    if (wantsRemainder) {
      VReg product =
          appendWordBinary(MOpcode::Sll, quotient, shift, context, block);
      appendBinary(MOpcode::Sub, result, dividend, product, block);
      return true;
    }
  } else if (isSigned) {
    emitSignedMagicQuotient(dividend, magnitude, quotient, context, block);
  } else {
    emitUnsignedMagicQuotient(dividend, magnitude, quotient, context, block);
  }
  if (wantsRemainder) {
    VReg factor = materializeWord(magnitude, context, block);
    VReg product =
        appendWordBinary(MOpcode::Mul, quotient, factor, context, block);
    appendBinary(MOpcode::Sub, result, dividend, product, block);
  } else if (negative) {
    VReg zero = materializeWord(0, context, block);
    appendBinary(MOpcode::Sub, result, zero, quotient, block);
  }
  return true;
}
VReg MirLowerer::materializeWord(std::uint32_t bits, FunctionContext &context,
                                 MBasicBlock &block) {
  DecodedOperand tmp;
  tmp.type = arena.getInteger(32);
  tmp.kind = OperandKind::Integer;
  tmp.bits = bits;
  VReg result;
  materialize(tmp, context, block, result);
  return result;
}
VReg MirLowerer::appendWordBinary(MOpcode opcode, VReg lhs, VReg rhs,
                                  FunctionContext &context,
                                  MBasicBlock &block) {
  VReg res = createVReg(context.function, arena.getInteger(32), arena);
  appendBinary(opcode, res, lhs, rhs, block);
  return res;
}
void MirLowerer::emitUnsignedMagicQuotient(VReg dividend, std::uint32_t divisor,
                                           VReg result,
                                           FunctionContext &context,
                                           MBasicBlock &block) {
  DivisionMagic magic = computeUnsignedMagic(divisor);
  VReg multiplier = materializeWord(magic.multiplier, context, block);
  VReg high =
      appendWordBinary(MOpcode::Mulhu, dividend, multiplier, context, block);
  if (magic.needsAdd) {
    VReg difference =
        appendWordBinary(MOpcode::Sub, dividend, high, context, block);
    VReg one = materializeWord(1, context, block);
    VReg half = appendWordBinary(MOpcode::Srl, difference, one, context, block);
    high = appendWordBinary(MOpcode::Add, high, half, context, block);
  }
  VReg shift = materializeWord(magic.shift, context, block);
  appendBinary(MOpcode::Srl, result, high, shift, block);
}
void MirLowerer::emitSignedMagicQuotient(VReg dividend, std::uint32_t magnitude,
                                         VReg result, FunctionContext &context,
                                         MBasicBlock &block) {
  DivisionMagic magic = computeSignedMagic(magnitude);
  VReg multiplier = materializeWord(magic.multiplier, context, block);
  VReg quotient =
      appendWordBinary(MOpcode::Mulh, dividend, multiplier, context, block);
  if (magic.needsAdd) {
    quotient =
        appendWordBinary(MOpcode::Add, quotient, dividend, context, block);
  }
  if (magic.shift != 0) {
    VReg shift = materializeWord(magic.shift, context, block);
    quotient = appendWordBinary(MOpcode::Sra, quotient, shift, context, block);
  }
  VReg signShift = materializeWord(31, context, block);
  VReg correction =
      appendWordBinary(MOpcode::Srl, quotient, signShift, context, block);
  appendBinary(MOpcode::Add, result, quotient, correction, block);
}

} // namespace rx::codegen
