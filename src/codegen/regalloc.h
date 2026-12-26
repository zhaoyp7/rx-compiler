#pragma once

#include "codegen/mir.h"
#include <set>

namespace rx::codegen {
enum class AllocationMode { Stack, LinearScan };
using LiveSet = std::set<VReg>;
struct BlockLiveness {
  std::vector<int> successors;
  LiveSet use;
  LiveSet def;
  LiveSet liveIn;
  LiveSet liveOut;
};
struct LiveInterval {
  VReg value = InvalidVReg;
  int start = -1;
  int end = -1;
};
struct RematInfo {
  MOpcode opcode = MOpcode::Invalid;
  MOperand operand;
};
struct RegisterAllocation {
  std::vector<PhysReg> registers;
  std::vector<PhysReg> usedCalleeSaved;
  std::vector<LiveInterval> intervals;
  std::vector<RematInfo> remat;
  bool canRematerialize(VReg value) const;
};
std::vector<BlockLiveness> analyzeLiveness(const MFunction &function);
std::vector<LiveInterval>
buildLiveIntervals(const MFunction &function,
                   const std::vector<BlockLiveness> &liveness);
RegisterAllocation allocateRegisters(const MFunction &function,
                                     AllocationMode mode);
} // namespace rx::codegen
