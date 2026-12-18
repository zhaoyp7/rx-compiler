#include "codegen/mir.h"
#include "codegen/abi.h"

namespace rx::codegen {

VReg createVReg(MFunction &function, CgTypeId type, const CgTypeArena &arena,
                const std::string &name) {
  auto tmp = classifyABIType(type, arena);
  if (tmp != ABITypeKind::Scalar) {
    return InvalidVReg;
  }
  VReg id = (int)function.vregs.size();
  function.vregs.push_back(VRegInfo{type, name});
  return id;
}
FrameIndex addStackObject(MFunction &function, std::uint32_t size,
                          std::uint32_t align, StackObjectKind kind,
                          const std::string &name) {
  FrameIndex idx = (int)function.stackObjects.size();
  if (align == 0 || (align & (align - 1)) != 0) {
    return InvalidFrameIndex;
  }
  function.stackObjects.push_back(StackObject{size, align, kind, name});
  return idx;
}
std::vector<VReg> getDefs(const MInstruction &instruction) {
  if (instruction.result == InvalidVReg) {
    return std::vector<VReg>();
  }
  return std::vector<VReg>{instruction.result};
}
std::vector<VReg> getUses(const MInstruction &instruction) {
  std::vector<VReg> res;
  for (const MOperand &operand : instruction.operands) {
    if (operand.kind == MOperandKind::VReg && operand.index != 0) {
      bool flag = 0;
      for (auto idx : res) {
        flag |= (idx == operand.index);
      }
      if (!flag) {
        res.push_back(operand.index);
      }
    }
  }
  if (instruction.opcode == MOpcode::Call) {
    for (const MOperand &operand : instruction.call.arguments) {
      if (operand.kind == MOperandKind::VReg && operand.index != 0) {
        bool flag = 0;
        for (auto idx : res) {
          flag |= (idx == operand.index);
        }
        if (!flag) {
          res.push_back(operand.index);
        }
      }
    }
  }
  return res;
}
bool isTerminator(MOpcode opcode) {
  return (opcode == MOpcode::Jump || opcode == MOpcode::Branch ||
          opcode == MOpcode::Return || opcode == MOpcode::Unreachable);
}
bool mayReadMemory(const MInstruction &instruction) {
  auto op = instruction.opcode;
  return (op == MOpcode::Load8 || op == MOpcode::Load32 ||
          op == MOpcode::AggregateCopy || op == MOpcode::Call);
}
bool mayWriteMemory(const MInstruction &instruction) {
  auto op = instruction.opcode;
  return (op == MOpcode::Store8 || op == MOpcode::Store32 ||
          op == MOpcode::AggregateCopy || op == MOpcode::Call);
}
bool hasSideEffects(const MInstruction &instruction) {
  if (isTerminator(instruction.opcode)) {
    return true;
  } else if (mayReadMemory(instruction) || mayWriteMemory(instruction)) {
    return true;
  }
  return false;
}
const std::vector<PhysReg> &getClobbers(const MInstruction &instruction) {
  static const std::vector<PhysReg> empty;
  if (instruction.opcode == MOpcode::Call) {
    return callerSavedRegisters();
  } else if (instruction.opcode == MOpcode::AggregateCopy) {
    return callerSavedRegisters();
  }
  return empty;
}
} // namespace rx::codegen
