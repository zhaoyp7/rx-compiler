#include "backend.h"
#include "codegen/abi.h"
#include "codegen/layout.h"
#include "codegen/lower.h"
#include "codegen/mir.h"
#include <ostream>

namespace rx::codegen {

int alignTo(int value, int align) {
  return (value + align - 1) / align * align;
}
void computeFrame(const MFunction &function, FrameLayout &out) {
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
    cur = alignTo(cur, 4);
    res.spillOffsets[i] = cur;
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
bool generateAssembly(const ir::Module &module, std::ostream &out) {
  CgTypeArena arena;
  TypeParser parser(arena);
  LayoutComputer layouts(arena, parser);
  MirLowerer lowerer(arena, parser, layouts);
  MModule machine;
  AssemblyEmitter emitter(out);
  if (!lowerer.lower(module, machine)) {
    return false;
  }
  return emitter.emit(machine);
}
AssemblyEmitter::AssemblyEmitter(std::ostream &out) : out(out) {}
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
  int offest = frame.spillOffsets[value];
  emitLoadWord(destination, offest);
}
void AssemblyEmitter::storeVReg(const FrameLayout &frame, VReg value,
                                PhysReg source) {
  int offest = frame.spillOffsets[value];
  emitStoreWord(source, offest);
}
bool AssemblyEmitter::emitFunction(const MFunction &function,
                                   int functionIndex) {
  FrameLayout frame;
  computeFrame(function, frame);
  std::string epilogue = returnLabel(functionIndex);
  out << ".p2align 2\n.globl " << function.name << '\n';
  out << function.name << ":\n";
  emitAdjustStack(-frame.frameSize);
  if (frame.raOffset >= 0) {
    emitStoreWord(PhysReg::Ra, frame.raOffset);
  }
  for (int i = 0; i < (int)function.parameters.size(); i++) {
    const MParameter &parameter = function.parameters[i];
    const ABIArgument &argument = function.abi.arguments[i];
    storeVReg(frame, parameter.incoming, argument.location.reg);
  }
  for (int i = 0; i < (int)function.blocks.size(); i++) {
    out << blockLabel(functionIndex, i) << ":\n";
    for (const auto &inst : function.blocks[i].instructions) {
      if (!emitInstruction(function, frame, inst, functionIndex)) {
        return false;
      }
    }
  }
  out << epilogue << ":\n";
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
  if (op == MOpcode::LoadImm) {
    std::int64_t bits = instruction.operands[0].bits;
    if (bits >= 0x80000000) {
      bits -= (1ll << 32);
    }
    out << "li t0, " << bits << '\n';
    storeVReg(frame, instruction.result, PhysReg::T0);
  } else if (op == MOpcode::Copy) {
    loadVReg(frame, instruction.operands[0].index, PhysReg::T0);
    storeVReg(frame, instruction.result, PhysReg::T0);
  } else if (op == MOpcode::FrameAddr) {
    int object = instruction.operands[0].index;
    int offset = frame.objectOffsets[object];
    emitFrameAddress(PhysReg::T0, offset);
    storeVReg(frame, instruction.result, PhysReg::T0);
  } else if (op == MOpcode::Load32) {
    loadVReg(frame, instruction.operands[0].index, PhysReg::T0);
    out << "  lw t1, 0(t0)" << '\n';
    storeVReg(frame, instruction.result, PhysReg::T1);
  } else if (op == MOpcode::Store32) {
    loadVReg(frame, instruction.operands[0].index, PhysReg::T0);
    loadVReg(frame, instruction.operands[1].index, PhysReg::T1);
    out << "  sw t0, 0(t1)" << '\n';
  } else if (op == MOpcode::Call) {
    const CallInfo &call = instruction.call;
    for (int i = 0; i < (int)call.arguments.size(); i++) {
      loadVReg(frame, call.arguments[i].index,
               call.abi.arguments[i].location.reg);
    }
    out << "  call " << call.callee << '\n';
    if (call.abi.returnKind == ReturnKind::Scalar) {
      storeVReg(frame, instruction.result, PhysReg::A0);
    }
  } else if (op == MOpcode::Jump) {
    int target = instruction.operands[0].index;
    out << "  j " << blockLabel(functionIndex, target) << '\n';
  } else if (op == MOpcode::Return) {
    if (function.abi.returnKind == ReturnKind::Scalar) {
      loadVReg(frame, instruction.operands[0].index, PhysReg::A0);
    }
    out << "  j " << returnLabel(functionIndex) << '\n';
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
void AssemblyEmitter::emitStoreWord(PhysReg source, int offset) {
  if (offset >= -2048 && offset <= 2047) {
    out << "  sw " << registerName(source) << ", " << offset << "(sp)\n";
  } else {
    out << "  li t6, " << offset << '\n';
    out << "  add t6, sp, t6\n";
    out << "  sw " << registerName(source) << ", 0(t6)\n";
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

} // namespace rx::codegen
