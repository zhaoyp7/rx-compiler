#include "codegen/regalloc.h"
#include "codegen/abi.h"
#include "codegen/mir.h"
#include <algorithm>

namespace rx::codegen {
namespace {
using RegMask = std::uint32_t;
static constexpr PhysReg savedPool[] = {
    PhysReg::S0, PhysReg::S1, PhysReg::S2,  PhysReg::S3,
    PhysReg::S4, PhysReg::S5, PhysReg::S6,  PhysReg::S7,
    PhysReg::S8, PhysReg::S9, PhysReg::S10, PhysReg::S11};
std::vector<int> getSuccessors(const MBasicBlock &block) {
  const MInstruction &last = block.instructions.back();
  std::vector<int> ans;
  if (last.opcode == MOpcode::Jump) {
    ans.push_back(last.operands[0].index);
    return ans;
  } else if (last.opcode == MOpcode::Branch) {
    ans.push_back(last.operands[1].index);
    ans.push_back(last.operands[2].index);
    return ans;
  }
  return ans;
}
void collectUseDef(const MBasicBlock &block, LiveSet &use, LiveSet &def) {
  use.clear();
  def.clear();
  for (const auto &inst : block.instructions) {
    for (VReg reg : getUses(inst)) {
      if (def.find(reg) == def.end()) {
        use.insert(reg);
      }
    }
    for (VReg reg : getDefs(inst)) {
      def.insert(reg);
    }
  }
}
void touchInterval(LiveInterval &interval, int position) {
  if (interval.start == -1) {
    interval.start = interval.end = position;
  } else {
    interval.start = std::min(interval.start, position);
    interval.end = std::max(interval.end, position);
  }
}
bool cmp(LiveInterval a, LiveInterval b) {
  return (a.start == b.start ? a.value < b.value : a.start < b.start);
}
RegMask registerBit(PhysReg reg) { return (1u << (int)reg); }
std::vector<RegMask>
collectForbiddenRegisters(const MFunction &function,
                          const std::vector<BlockLiveness> &liveness) {
  std::vector<RegMask> forbidden(function.vregs.size(), 0);
  for (int b = 0; b < (int)function.blocks.size(); b++) {
    LiveSet live = liveness[b].liveOut;
    const auto &block = function.blocks[b];
    for (int i = (int)block.instructions.size() - 1; i >= 0; i--) {
      const auto &inst = block.instructions[i];
      for (auto reg : getDefs(inst)) {
        live.erase(reg);
      }
      RegMask mask = 0;
      for (auto reg : getClobbers(inst)) {
        mask |= registerBit(reg);
      }
      if (mask) {
        for (auto reg : live) {
          forbidden[reg] |= mask;
        }
      }
      for (auto reg : getUses(inst)) {
        live.insert(reg);
      }
    }
  }
  return forbidden;
}
std::vector<PhysReg> makeRegisterPool() {
  std::vector<PhysReg> ans;
  ans.push_back(PhysReg::T2);
  ans.push_back(PhysReg::T3);
  ans.push_back(PhysReg::T4);
  ans.push_back(PhysReg::T5);
  for (int i = 0; i < 8; i++) {
    ans.push_back(locateArgument(i).reg);
  }
  for (auto reg : savedPool) {
    ans.push_back(reg);
  }
  return ans;
}
PhysReg findFreeRegister(const std::vector<PhysReg> &pool,
                         const std::set<PhysReg> &freeRegisters,
                         RegMask forbidden) {
  for (auto reg : pool) {
    if (freeRegisters.find(reg) == freeRegisters.end()) {
      continue;
    } else if (forbidden & registerBit(reg)) {
      continue;
    }
    return reg;
  }
  return PhysReg::Invalid;
}
int findSpillCandidate(const std::vector<int> &active,
                       const RegisterAllocation &alloc, const LiveInterval &cur,
                       RegMask forbidden) {
  for (int pos = (int)active.size() - 1; pos >= 0; pos--) {
    const LiveInterval &old = alloc.intervals[active[pos]];
    if (old.end <= cur.end) {
      return -1;
    }
    auto reg = alloc.registers[old.value];
    if (forbidden & registerBit(reg)) {
      continue;
    }
    return pos;
  }
  return -1;
}
void collectRematInfo(const MFunction &function, RegisterAllocation &alloc) {
  std::vector<int> defCount(function.vregs.size(), 0);
  for (const auto &block : function.blocks) {
    for (const auto &inst : block.instructions) {
      if (inst.result != InvalidVReg) {
        defCount[inst.result]++;
      }
    }
  }
  for (const auto &block : function.blocks) {
    for (const auto &inst : block.instructions) {
      if (inst.opcode != MOpcode::FrameAddr &&
          inst.opcode != MOpcode::LoadImm) {
        continue;
      }
      VReg value = inst.result;
      if (alloc.registers[value] != PhysReg::Invalid || defCount[value] != 1) {
        continue;
      }
      alloc.remat[value] = RematInfo{inst.opcode, inst.operands[0]};
    }
  }
}
} // namespace
bool RegisterAllocation::canRematerialize(VReg value) const {
  return (remat[value].opcode != MOpcode::Invalid);
}
std::vector<BlockLiveness> analyzeLiveness(const MFunction &function) {
  std::vector<BlockLiveness> blocks(function.blocks.size());
  bool changed = true;
  for (int i = 0; i < (int)function.blocks.size(); i++) {
    blocks[i].successors = getSuccessors(function.blocks[i]);
    collectUseDef(function.blocks[i], blocks[i].use, blocks[i].def);
  }
  while (changed) {
    changed = false;
    for (int i = (int)function.blocks.size() - 1; i >= 0; i--) {
      LiveSet newOut, newIn;
      for (auto suc : blocks[i].successors) {
        newOut.insert(blocks[suc].liveIn.begin(), blocks[suc].liveIn.end());
      }
      newIn = blocks[i].use;
      for (auto tmp : newOut) {
        if (blocks[i].def.find(tmp) == blocks[i].def.end()) {
          newIn.insert(tmp);
        }
      }
      if (blocks[i].liveIn != newIn || blocks[i].liveOut != newOut) {
        changed = true;
        blocks[i].liveIn = newIn;
        blocks[i].liveOut = newOut;
      }
    }
  }
  return blocks;
}
std::vector<LiveInterval>
buildLiveIntervals(const MFunction &function,
                   const std::vector<BlockLiveness> &liveness) {
  std::vector<LiveInterval> valueIntervals(function.vregs.size());
  std::vector<int> blockStarts(function.blocks.size());
  std::vector<int> blockEnds(function.blocks.size());
  std::vector<LiveInterval> intervals;
  int cursor = 2;
  for (int i = 0; i < (int)function.vregs.size(); i++) {
    valueIntervals[i].value = i;
  }
  for (const auto &parameter : function.parameters) {
    touchInterval(valueIntervals[parameter.incoming], 0);
  }
  if (function.abi.returnKind == ReturnKind::Indirect) {
    touchInterval(valueIntervals[function.hiddenReturn], 0);
  }
  for (int i = 0; i < (int)function.blocks.size(); i++) {
    blockStarts[i] = cursor;
    cursor += 2;
    for (const auto &inst : function.blocks[i].instructions) {
      for (auto reg : getUses(inst)) {
        touchInterval(valueIntervals[reg], cursor);
      }
      for (auto reg : getDefs(inst)) {
        touchInterval(valueIntervals[reg], cursor);
      }
      cursor += 2;
    }
    blockEnds[i] = cursor;
    cursor += 2;
  }
  for (int i = 0; i < (int)function.blocks.size(); i++) {
    for (auto reg : liveness[i].liveIn) {
      touchInterval(valueIntervals[reg], blockStarts[i]);
    }
    for (auto reg : liveness[i].liveOut) {
      touchInterval(valueIntervals[reg], blockEnds[i]);
    }
  }
  for (int i = 1; i < (int)valueIntervals.size(); i++) {
    if (valueIntervals[i].start == -1) {
      continue;
    }
    intervals.push_back(valueIntervals[i]);
  }
  std::sort(intervals.begin(), intervals.end(), cmp);
  return intervals;
}
RegisterAllocation allocateRegisters(const MFunction &function,
                                     AllocationMode mode) {
  RegisterAllocation ans;
  ans.registers.resize(function.vregs.size());
  ans.remat.resize(function.vregs.size());
  for (auto &reg : ans.registers) {
    reg = PhysReg::Invalid;
  }
  if (mode == AllocationMode::Stack) {
    return ans;
  }
  std::vector<BlockLiveness> liveness = analyzeLiveness(function);
  std::vector<RegMask> forbidden =
      collectForbiddenRegisters(function, liveness);
  ans.intervals = buildLiveIntervals(function, liveness);
  std::set<PhysReg> freeRegisters;
  std::vector<PhysReg> pool = makeRegisterPool();
  for (auto reg : pool) {
    freeRegisters.insert(reg);
  }
  std::vector<int> active;
  auto byEnd = [&ans](int lhs, int rhs) {
    const auto &a = ans.intervals[lhs];
    const auto &b = ans.intervals[rhs];
    return (a.end == b.end ? a.value < b.value : a.end < b.end);
  };
  for (int i = 0; i < (int)ans.intervals.size(); i++) {
    const LiveInterval &interval = ans.intervals[i];
    while (!active.empty()) {
      const LiveInterval &old = ans.intervals[active.front()];
      if (old.end >= interval.start) {
        break;
      }
      freeRegisters.insert(ans.registers[old.value]);
      active.erase(active.begin());
    }
    RegMask mask = forbidden[interval.value];
    PhysReg reg = findFreeRegister(pool, freeRegisters, mask);
    if (reg != PhysReg::Invalid) {
      freeRegisters.erase(reg);
    } else {
      int pos = findSpillCandidate(active, ans, interval, mask);
      if (pos == -1) {
        continue;
      }
      const LiveInterval &old = ans.intervals[active[pos]];
      reg = ans.registers[old.value];
      ans.registers[old.value] = PhysReg::Invalid;
      active.erase(active.begin() + pos);
    }
    ans.registers[interval.value] = reg;
    active.push_back(i);
    std::sort(active.begin(), active.end(), byEnd);
  }
  std::set<PhysReg> used;
  for (int i = 1; i < (int)ans.registers.size(); i++) {
    PhysReg reg = ans.registers[i];
    if (reg != PhysReg::Invalid) {
      used.insert(reg);
    }
  }
  for (PhysReg reg : savedPool) {
    if (used.find(reg) != used.end()) {
      ans.usedCalleeSaved.push_back(reg);
    }
  }
  collectRematInfo(function, ans);
  return ans;
}
} // namespace rx::codegen
