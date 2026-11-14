#pragma once

#include "codegen/abi.h"
#include <iosfwd>

namespace rx::codegen {

using VReg = int;
using FrameIndex = int;
constexpr VReg InvalidVReg = 0;
constexpr FrameIndex InvalidFrameIndex = -1;

// clang-format off
enum class MOpcode {
  Invalid,
  LoadImm, Copy, FrameAddr,
  Load8, Load32, Store8, Store32,
  Add, Sub, Mul, Div, Divu, Rem, Remu,
  And, Or, Xor, Sll, Srl, Sra, Slt, Sltu,
  AggregateCopy, Call,
  Jump, Branch, Return, Unreachable
};
enum class MOperandKind { VReg, Immediate, FrameIndex, Block };
enum class StackObjectKind { Alloca, Spill, Aggregate };
// clang-format on

struct MOperand {
  MOperandKind kind = MOperandKind::VReg;
  int index = 0;
  std::uint32_t bits = 0;
};
struct CallInfo {
  std::string callee;
  FunctionABI abi;
  std::vector<MOperand> arguments;
  FrameIndex resultObject = InvalidFrameIndex;
};
struct MInstruction {
  MOpcode opcode = MOpcode::Invalid;
  VReg result = InvalidVReg;
  std::vector<MOperand> operands;
  CallInfo call;
};
struct VRegInfo {
  CgTypeId type = InvalidCgType;
  std::string name;
};
struct StackObject {
  std::uint32_t size = 0;
  std::uint32_t align = 1;
  StackObjectKind kind = StackObjectKind::Alloca;
  std::string name;
};
struct MParameter {
  std::string name;
  VReg incoming = InvalidVReg;
  FrameIndex localObject = InvalidFrameIndex;
};
struct MBasicBlock {
  std::string label;
  std::vector<MInstruction> instructions;
};
struct MFunction {
  std::string name;
  FunctionABI abi;
  std::vector<MParameter> parameters;
  VReg hiddenReturn = InvalidVReg;
  std::vector<VRegInfo> vregs = {VRegInfo{}};
  std::vector<StackObject> stackObjects;
  std::vector<MBasicBlock> blocks;
};
struct MModule {
  std::vector<MFunction> functions;
};

VReg createVReg(MFunction &function, CgTypeId type, const CgTypeArena &arena,
                const std::string &name = "");
FrameIndex addStackObject(MFunction &function, std::uint32_t size,
                          std::uint32_t align, StackObjectKind kind,
                          const std::string &name = "");
std::vector<VReg> getDefs(const MInstruction &instruction);
std::vector<VReg> getUses(const MInstruction &instruction);
bool isTerminator(MOpcode opcode);
bool mayReadMemory(const MInstruction &instruction);
bool mayWriteMemory(const MInstruction &instruction);
bool hasSideEffects(const MInstruction &instruction);
const std::vector<PhysReg> &getClobbers(const MInstruction &instruction);
const char *opcodeName(MOpcode opcode);
void printOperand(std::ostream &out, const MOperand &operand);
void printFunction(std::ostream &out, const MFunction &function);

} // namespace rx::codegen
