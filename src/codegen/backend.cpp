#include "backend.h"
#include "codegen/abi.h"
#include "codegen/layout.h"
#include "codegen/lower.h"
#include "codegen/mir.h"
#include <ostream>
#include <string>
#include <utility>

namespace rx::codegen {
namespace {
const char *binaryMnemonic(MOpcode opcode) {
  if (opcode == MOpcode::Add) {
    return "add";
  } else if (opcode == MOpcode::Sub) {
    return "sub";
  } else if (opcode == MOpcode::Mul) {
    return "mul";
  } else if (opcode == MOpcode::Mulh) {
    return "mulh";
  } else if (opcode == MOpcode::Mulhu) {
    return "mulhu";
  } else if (opcode == MOpcode::Div) {
    return "div";
  } else if (opcode == MOpcode::Divu) {
    return "divu";
  } else if (opcode == MOpcode::Rem) {
    return "rem";
  } else if (opcode == MOpcode::Remu) {
    return "remu";
  } else if (opcode == MOpcode::And) {
    return "and";
  } else if (opcode == MOpcode::Or) {
    return "or";
  } else if (opcode == MOpcode::Xor) {
    return "xor";
  } else if (opcode == MOpcode::Sll) {
    return "sll";
  } else if (opcode == MOpcode::Srl) {
    return "srl";
  } else if (opcode == MOpcode::Sra) {
    return "sra";
  } else if (opcode == MOpcode::Slt) {
    return "slt";
  } else if (opcode == MOpcode::Sltu) {
    return "sltu";
  }
  return nullptr;
}
} // namespace

int alignTo(int value, int align) {
  return (value + align - 1) / align * align;
}
void computeFrame(const MFunction &function,
                  const RegisterAllocation &allocation, FrameLayout &out) {
  FrameLayout res;
  int cur = 0;
  bool saveRa = false;
  res.objectOffsets.resize(function.stackObjects.size());
  res.spillOffsets.resize(function.vregs.size());
  for (int i = 0; i < (int)res.spillOffsets.size(); i++) {
    res.spillOffsets[i] = -1;
  }
  for (const auto &block : function.blocks) {
    for (const auto &inst : block.instructions) {
      if (inst.opcode == MOpcode::Call) {
        res.outgoingBytes =
            std::max(res.outgoingBytes, inst.call.abi.stackArgBytes);
      }
      for (const PhysReg &preg : getClobbers(inst)) {
        saveRa |= (preg == PhysReg::Ra);
      }
    }
  }
  cur = alignTo(res.outgoingBytes, 4);
  for (int i = 0; i < (int)function.stackObjects.size(); i++) {
    const StackObject &object = function.stackObjects[i];
    cur = alignTo(cur, object.align);
    res.objectOffsets[i] = cur;
    cur += object.size;
  }
  for (int i = 1; i < (int)function.vregs.size(); i++) {
    if (allocation.registers[i] == PhysReg::Invalid &&
        !allocation.canRematerialize(i)) {
      cur = alignTo(cur, 4);
      res.spillOffsets[i] = cur;
      cur += 4;
    }
  }
  for (auto reg : allocation.usedCalleeSaved) {
    cur = alignTo(cur, 4);
    res.savedRegisters.push_back(SavedRegister{reg, cur});
    cur += 4;
  }
  if (saveRa) {
    cur = alignTo(cur, 4);
    res.raOffset = cur;
    cur += 4;
  }
  res.frameSize = alignTo(cur, 16);
  out = res;
}
bool generateAssembly(const ir::Module &module, std::ostream &out,
                      AllocationMode mode) {
  CgTypeArena arena;
  TypeParser parser(arena);
  LayoutComputer layouts(arena, parser);
  MirLowerer lowerer(arena, parser, layouts);
  MModule machine;
  AssemblyEmitter emitter(out, mode);
  if (!lowerer.lower(module, machine)) {
    return false;
  }
  return emitter.emit(machine);
}
AssemblyEmitter::AssemblyEmitter(std::ostream &out, AllocationMode mode)
    : mode(mode), out(out) {}
bool AssemblyEmitter::emit(const MModule &module) {
  out << ".text" << '\n';
  for (int i = 0; i < (int)module.functions.size(); i++) {
    if (!emitFunction(module.functions[i], i)) {
      return false;
    }
  }
  return true;
}
void AssemblyEmitter::loadVReg(const FrameLayout &frame, VReg value,
                               PhysReg destination) {
  PhysReg source = allocation.registers[value];
  if (source != PhysReg::Invalid) {
    if (source != destination) {
      out << "  mv " << registerName(destination) << ", "
          << registerName(source) << '\n';
    }
  } else if (allocation.canRematerialize(value)) {
    const RematInfo &info = allocation.remat[value];
    if (info.opcode == MOpcode::FrameAddr) {
      int object = info.operand.index;
      int offset = frame.objectOffsets[object];
      emitFrameAddress(destination, offset);
    } else if (info.opcode == MOpcode::LoadImm) {
      emitLoadImm(destination, info.operand.bits);
    }
  } else {
    int offest = frame.spillOffsets[value];
    emitLoadWord(destination, offest);
  }
}
void AssemblyEmitter::storeVReg(const FrameLayout &frame, VReg value,
                                PhysReg source) {
  PhysReg destination = allocation.registers[value];
  if (destination == PhysReg::Invalid) {
    int offest = frame.spillOffsets[value];
    emitStoreWord(source, offest);
  } else if (source != destination) {
    out << "  mv " << registerName(destination) << ", " << registerName(source)
        << '\n';
  }
}
bool AssemblyEmitter::emitFunction(const MFunction &function,
                                   int functionIndex) {
  branchCounter = 0;
  FrameLayout frame;
  allocation = allocateRegisters(function, mode);
  computeFrame(function, allocation, frame);
  std::string epilogue = returnLabel(functionIndex);
  out << ".p2align 2\n.globl " << function.name << '\n';
  out << function.name << ":\n";
  emitAdjustStack(-frame.frameSize);
  if (frame.raOffset >= 0) {
    emitStoreWord(PhysReg::Ra, frame.raOffset);
  }
  for (auto [reg, offset] : frame.savedRegisters) {
    emitStoreWord(reg, offset);
  }
  receiveArguments(function, frame);
  for (int i = 0; i < (int)function.blocks.size(); i++) {
    out << blockLabel(functionIndex, i) << ":\n";
    for (const auto &inst : function.blocks[i].instructions) {
      if (!emitInstruction(function, frame, inst, functionIndex)) {
        return false;
      }
    }
  }
  out << epilogue << ":\n";
  for (auto [reg, offset] : frame.savedRegisters) {
    emitLoadWord(reg, offset);
  }
  if (frame.raOffset >= 0) {
    emitLoadWord(PhysReg::Ra, frame.raOffset);
  }
  emitAdjustStack(frame.frameSize);
  out << "  ret\n";
  return true;
}
bool AssemblyEmitter::emitInstruction(const MFunction &function,
                                      const FrameLayout &frame,
                                      const MInstruction &instruction,
                                      int functionIndex) {
  auto op = instruction.opcode;
  if (instruction.result != InvalidVReg &&
      allocation.canRematerialize(instruction.result)) {
    return true;
  }
  const char *binary = binaryMnemonic(op);
  if (binary != nullptr) {
    PhysReg lhs = readVReg(frame, instruction.operands[0].index, PhysReg::T0);
    PhysReg rhs = readVReg(frame, instruction.operands[1].index, PhysReg::T1);
    PhysReg rd = resultReg(instruction.result, PhysReg::T0);
    out << "  " << binary << " " << registerName(rd) << ", "
        << registerName(lhs) << ", " << registerName(rhs) << '\n';
    storeVReg(frame, instruction.result, rd);
  } else if (op == MOpcode::LoadImm) {
    PhysReg rd = resultReg(instruction.result, PhysReg::T0);
    emitLoadImm(rd, instruction.operands[0].bits);
    storeVReg(frame, instruction.result, rd);
  } else if (op == MOpcode::Copy) {
    emitCopy(frame, instruction.result, instruction.operands[0].index);
  } else if (op == MOpcode::FrameAddr) {
    int object = instruction.operands[0].index;
    int offset = frame.objectOffsets[object];
    PhysReg rd = resultReg(instruction.result, PhysReg::T0);
    emitFrameAddress(rd, offset);
    storeVReg(frame, instruction.result, rd);
  } else if (op == MOpcode::Load32) {
    PhysReg addr = readVReg(frame, instruction.operands[0].index, PhysReg::T0);
    PhysReg rd = resultReg(instruction.result, PhysReg::T1);
    out << "  lw " << registerName(rd) << ", 0(" << registerName(addr) << ")\n";
    storeVReg(frame, instruction.result, rd);
  } else if (op == MOpcode::Load8) {
    PhysReg addr = readVReg(frame, instruction.operands[0].index, PhysReg::T0);
    PhysReg rd = resultReg(instruction.result, PhysReg::T1);
    out << "  lbu " << registerName(rd) << ", 0(" << registerName(addr)
        << ")\n";
    storeVReg(frame, instruction.result, rd);
  } else if (op == MOpcode::Store32) {
    PhysReg src = readVReg(frame, instruction.operands[0].index, PhysReg::T0);
    PhysReg addr = readVReg(frame, instruction.operands[1].index, PhysReg::T1);
    out << "  sw " << registerName(src) << ", 0(" << registerName(addr) << ")"
        << '\n';
  } else if (op == MOpcode::Store8) {
    PhysReg src = readVReg(frame, instruction.operands[0].index, PhysReg::T0);
    PhysReg addr = readVReg(frame, instruction.operands[1].index, PhysReg::T1);
    out << "  sb " << registerName(src) << ", 0(" << registerName(addr) << ")"
        << '\n';
  } else if (op == MOpcode::Call) {
    const CallInfo &call = instruction.call;
    prepareCallArguments(frame, call);
    out << "  call " << call.callee << '\n';
    if (call.abi.returnKind == ReturnKind::Scalar &&
        instruction.result != InvalidVReg) {
      storeVReg(frame, instruction.result, PhysReg::A0);
    }
  } else if (op == MOpcode::Jump) {
    int target = instruction.operands[0].index;
    out << "  tail " << blockLabel(functionIndex, target) << '\n';
  } else if (op == MOpcode::Return) {
    if (function.abi.returnKind == ReturnKind::Scalar) {
      loadVReg(frame, instruction.operands[0].index, PhysReg::A0);
    }
    out << "  tail " << returnLabel(functionIndex) << '\n';
  } else if (op == MOpcode::Branch) {
    std::string label = ".Lrx_f" + std::to_string(functionIndex) + "_branch" +
                        std::to_string(branchCounter) + "_false";
    branchCounter++;
    VReg cond = instruction.operands[0].index;
    int thenBlock = instruction.operands[1].index;
    int elseBlock = instruction.operands[2].index;
    PhysReg reg = readVReg(frame, cond, PhysReg::T0);
    out << "  beq " << registerName(reg) << ", zero, " << label << '\n';
    out << "  tail " << blockLabel(functionIndex, thenBlock) << '\n';
    out << "  " << label << ":\n";
    out << "  tail " << blockLabel(functionIndex, elseBlock) << '\n';
  } else if (op == MOpcode::Unreachable) {
    out << "  .word 0\n";
  } else {
    return false;
  }
  return true;
}
void AssemblyEmitter::emitLoadWord(PhysReg destination, int offset) {
  if (offset >= -2048 && offset <= 2047) {
    out << "  lw " << registerName(destination) << ", " << offset << "(sp)\n";
  } else {
    out << "  li t6, " << offset << '\n';
    out << "  add t6, sp, t6\n";
    out << "  lw " << registerName(destination) << ", 0(t6)\n";
  }
}
void AssemblyEmitter::emitLoadImm(PhysReg destination, std::uint32_t bits) {
  std::int64_t value = bits;
  if (bits >= 0x80000000) {
    value -= (1ll << 32);
  }
  out << "li " << registerName(destination) << ", " << value << '\n';
}
void AssemblyEmitter::emitStoreWord(PhysReg source, int offset) {
  if (offset >= -2048 && offset <= 2047) {
    out << "  sw " << registerName(source) << ", " << offset << "(sp)\n";
  } else {
    out << "  li t6, " << offset << '\n';
    out << "  add t6, sp, t6\n";
    out << "  sw " << registerName(source) << ", 0(t6)\n";
  }
}
PhysReg AssemblyEmitter::readVReg(const FrameLayout &frame, VReg value,
                                  PhysReg scratch) {
  PhysReg reg = allocation.registers[value];
  if (reg != PhysReg::Invalid) {
    return reg;
  } else {
    loadVReg(frame, value, scratch);
    return scratch;
  }
}
PhysReg AssemblyEmitter::resultReg(VReg value, PhysReg scratch) const {
  PhysReg reg = allocation.registers[value];
  return (reg != PhysReg::Invalid ? reg : scratch);
}
void AssemblyEmitter::emitCopy(const FrameLayout &frame, VReg dest, VReg sour) {
  PhysReg dst = allocation.registers[dest];
  if (dst != PhysReg::Invalid) {
    loadVReg(frame, sour, dst);
    return;
  } else {
    PhysReg tmp = readVReg(frame, sour, PhysReg::T0);
    storeVReg(frame, dest, tmp);
  }
}
void AssemblyEmitter::emitFrameAddress(PhysReg destination, int offset) {
  if (offset >= -2048 && offset <= 2047) {
    out << "  addi " << registerName(destination) << ", sp, " << offset << '\n';
  } else {
    out << "  li t6, " << offset << '\n';
    out << "  add " << registerName(destination) << ", sp, t6\n";
  }
}
void AssemblyEmitter::emitAdjustStack(int amount) {
  if (amount == 0) {
    return;
  }
  if (amount >= -2048 && amount <= 2047) {
    out << "  addi sp, sp, " << amount << '\n';
  } else {
    out << "  li t6, " << amount << '\n';
    out << "  add sp, sp, t6\n";
  }
}
std::string AssemblyEmitter::blockLabel(int funcIdx, int blockIdx) const {
  return ".Lrx_f" + std::to_string(funcIdx) + "_bb" + std::to_string(blockIdx);
}
std::string AssemblyEmitter::returnLabel(int funcIdx) const {
  return ".Lrx_f" + std::to_string(funcIdx) + "_return";
}
void AssemblyEmitter::saveIncomingArgument(const FrameLayout &frame,
                                           const ArgLocation &location,
                                           VReg destination) {
  if (location.kind == ArgLocationKind::Register) {
    storeVReg(frame, destination, location.reg);
  } else if (location.kind == ArgLocationKind::Stack) {
    int offset = frame.frameSize + location.stackOffset;
    PhysReg reg = resultReg(destination, PhysReg::T0);
    emitLoadWord(reg, offset);
    storeVReg(frame, destination, reg);
  }
}
void AssemblyEmitter::emitRegisterMoves(std::vector<RegisterMove> moves) {
  std::vector<RegisterMove> tmp;
  for (auto move : moves) {
    if (move.destination != move.source) {
      tmp.push_back(move);
    }
  }
  moves = tmp;
  while (!moves.empty()) {
    int cnt = -1;
    for (int i = 0; i < (int)moves.size(); i++) {
      bool flag = true;
      for (int j = 0; j < (int)moves.size(); j++) {
        if (moves[j].source == moves[i].destination) {
          flag = false;
          break;
        }
      }
      if (flag) {
        cnt = i;
        break;
      }
    }
    if (cnt != -1) {
      const auto &move = moves[cnt];
      out << "  mv " << registerName(move.destination) << ", "
          << registerName(move.source) << '\n';
      moves.erase(moves.begin() + cnt);
      continue;
    } else {
      PhysReg saved = moves.front().destination;
      out << "  mv t0, " << registerName(saved) << '\n';
      for (auto &move : moves) {
        if (move.source == saved) {
          move.source = PhysReg::T0;
        }
      }
    }
  }
}
void AssemblyEmitter::receiveArguments(const MFunction &function,
                                       const FrameLayout &frame) {
  std::vector<std::pair<ArgLocation, VReg>> incoming;
  if (function.abi.returnKind == ReturnKind::Indirect) {
    incoming.push_back(
        std::make_pair(function.abi.hiddenReturn, function.hiddenReturn));
  }
  for (int i = 0; i < (int)function.parameters.size(); i++) {
    const MParameter &parameter = function.parameters[i];
    const ABIArgument &argument = function.abi.arguments[i];
    incoming.push_back(std::make_pair(argument.location, parameter.incoming));
  }
  std::vector<RegisterMove> moves;
  for (auto [location, reg] : incoming) {
    if (location.kind == ArgLocationKind::Register) {
      PhysReg dst = allocation.registers[reg];
      if (dst == PhysReg::Invalid) {
        saveIncomingArgument(frame, location, reg);
      } else {
        moves.push_back(RegisterMove{dst, location.reg});
      }
    }
  }
  emitRegisterMoves(std::move(moves));
  for (auto [location, reg] : incoming) {
    if (location.kind == ArgLocationKind::Stack) {
      saveIncomingArgument(frame, location, reg);
    }
  }
}
void AssemblyEmitter::prepareCallArguments(const FrameLayout &frame,
                                           const CallInfo &call) {
  std::vector<RegisterMove> moves;
  for (int i = 0; i < (int)call.arguments.size(); i++) {
    VReg reg = call.arguments[i].index;
    const ArgLocation &loc = call.abi.arguments[i].location;
    if (loc.kind == ArgLocationKind::Register) {
      PhysReg src = allocation.registers[reg];
      if (src != PhysReg::Invalid) {
        moves.push_back(RegisterMove{loc.reg, src});
      }
    } else {
      PhysReg src = readVReg(frame, reg, PhysReg::T0);
      emitStoreWord(src, loc.stackOffset);
    }
  }
  emitRegisterMoves(std::move(moves));
  for (int i = 0; i < (int)call.arguments.size(); i++) {
    VReg reg = call.arguments[i].index;
    const ArgLocation &loc = call.abi.arguments[i].location;
    if (loc.kind == ArgLocationKind::Register) {
      if (allocation.registers[reg] == PhysReg::Invalid) {
        loadVReg(frame, reg, loc.reg);
      }
    }
  }
  if (call.abi.returnKind == ReturnKind::Indirect) {
    int offset = frame.objectOffsets[call.resultObject];
    emitFrameAddress(call.abi.hiddenReturn.reg, offset);
  }
}

} // namespace rx::codegen
