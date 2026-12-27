#include "codegen/regalloc.h"
#include "codegen/abi.h"
#include "codegen/mir.h"
#include <algorithm>
#include <ratio>

namespace rx::codegen {
namespace {
using RegMask = std::uint32_t;
using ConflictTable = std::vector<int>;
static constexpr int NoConflict = -1;
static constexpr int MultipleConflicts = -2;
static constexpr PhysReg savedPool[] = {
    PhysReg::S0, PhysReg::S1, PhysReg::S2,  PhysReg::S3,
    PhysReg::S4, PhysReg::S5, PhysReg::S6,  PhysReg::S7,
    PhysReg::S8, PhysReg::S9, PhysReg::S10, PhysReg::S11};
RegMask registerBit(PhysReg reg) { return (1u << (int)reg); }
void appendSegment(LiveInterval &interval, int start, int end) {
  if (interval.segments.empty() || end < interval.segments.back().start) {
    interval.segments.push_back(LiveSegment{start, end});
  } else {
    auto &last = interval.segments.back();
    last.start = std::min(last.start, start);
    last.end = std::max(last.end, end);
  }
}
bool cmp(const LiveInterval &a, const LiveInterval &b) {
  return (a.start == b.start ? a.value < b.value : a.start < b.start);
}
bool intersects(const LiveInterval &a, const LiveInterval &b) {
  if (a.segments.empty() || b.segments.empty()) {
    return false;
  }
  int pos = 0, sza = a.segments.size(), szb = b.segments.size();
  for (int i = 0; i < sza; i++) {
    while (pos < szb && b.segments[pos].end <= a.segments[i].start) {
      pos++;
    }
    if (pos < szb && b.segments[pos].start < a.segments[i].end) {
      return true;
    }
  }
  return false;
}
ConflictTable collectConflicts(const std::vector<int> &assigned,
                               const RegisterAllocation &alloc,
                               const LiveInterval &cur) {
  ConflictTable conflicts(32, NoConflict);
  for (int idx : assigned) {
    const LiveInterval &old = alloc.intervals[idx];
    if (!intersects(old, cur)) {
      continue;
    }
    PhysReg reg = alloc.registers[old.value];
    if (conflicts[(int)reg] == NoConflict) {
      conflicts[(int)reg] = idx;
    } else {
      conflicts[(int)reg] = MultipleConflicts;
    }
  }
  return conflicts;
}
PhysReg findFreeRegister(const std::vector<PhysReg> &pool,
                         const ConflictTable &conflicts, RegMask forbidden) {
  for (auto reg : pool) {
    if (conflicts[(int)reg] != NoConflict) {
      continue;
    } else if (forbidden & registerBit(reg)) {
      continue;
    }
    return reg;
  }
  return PhysReg::Invalid;
}
int findSpillCandidate(const std::vector<PhysReg> &pool,
                       const ConflictTable &conflicts,
                       const RegisterAllocation &alloc, const LiveInterval &cur,
                       RegMask forbidden) {
  int ans = -1;
  const LiveInterval *res = &cur;
  for (auto reg : pool) {
    if (forbidden & registerBit(reg)) {
      continue;
    }
    int idx = conflicts[(int)reg];
    if (idx < 0) {
      continue;
    }
    const LiveInterval &old = alloc.intervals[idx];
    if (old.spillCost < res->spillCost) {
      ans = idx;
      res = &old;
    } else if (old.spillCost == res->spillCost && old.end > res->end) {
      ans = idx;
      res = &old;
    }
  }
  return ans;
}
std::vector<RematInfo> collectRematCandidates(const MFunction &function) {
  std::vector<RematInfo> ans(function.vregs.size());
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
      if (defCount[value] != 1) {
        continue;
      }
      ans[value] = RematInfo{inst.opcode, inst.operands[0]};
    }
  }
  return ans;
}
std::vector<bool>
findReachableBlocks(const std::vector<BlockLiveness> &liveness, int skipped) {
  std::vector<bool> ans(liveness.size(), false);
  if (skipped == 0) {
    return ans;
  }
  std::vector<int> pending;
  pending.push_back(0);
  ans[0] = true;
  while (!pending.empty()) {
    int cur = pending.back();
    pending.pop_back();
    for (auto nxt : liveness[cur].successors) {
      if (nxt != skipped && !ans[nxt]) {
        ans[nxt] = true;
        pending.push_back(nxt);
      }
    }
  }
  return ans;
}
std::vector<int> computeLoopDepths(const std::vector<BlockLiveness> &liveness) {
  int n = liveness.size();
  std::vector<int> depth(n, 0);
  std::vector<std::vector<int>> predecessors(n);
  for (int i = 0; i < n; i++) {
    for (auto nxt : liveness[i].successors) {
      predecessors[nxt].push_back(i);
    }
  }
  auto reachable = findReachableBlocks(liveness, -1);
  for (int i = 0; i < n; i++) {
    if (!reachable[i]) {
      continue;
    } else if (i != 0 && predecessors[i].size() < 2) {
      continue;
    }
    auto without = findReachableBlocks(liveness, i);
    std::vector<bool> visited(n, false);
    std::vector<int> pending;
    bool backEdge = false;
    visited[i] = true;
    for (auto pre : predecessors[i]) {
      if (reachable[pre] && !without[pre]) {
        backEdge = true;
        if (!visited[pre]) {
          visited[pre] = true;
          pending.push_back(pre);
        }
      }
    }
    if (!backEdge) {
      continue;
    }
    while (!pending.empty()) {
      int cur = pending.back();
      pending.pop_back();
      for (auto pre : predecessors[cur]) {
        if (reachable[pre] && !visited[pre]) {
          visited[pre] = true;
          pending.push_back(pre);
        }
      }
    }
    for (int i = 0; i < n; i++) {
      if (visited[i]) {
        depth[i]++;
      }
    }
  }
  return depth;
}
std::uint64_t blockWeight(int depth) {
  if (depth == 0) {
    return 1;
  } else if (depth == 1) {
    return 10;
  } else if (depth == 2) {
    return 100;
  } else {
    return 1000;
  }
}
void computeSpillCosts(const MFunction &function,
                       const std::vector<BlockLiveness> &liveness,
                       const std::vector<RematInfo> &candidates,
                       std::vector<LiveInterval> &intervals) {
  auto depth = computeLoopDepths(liveness);
  std::vector<std::uint64_t> costs(function.vregs.size(), 0);
  for (const auto &parameter : function.parameters) {
    costs[parameter.incoming] += 64;
  }
  if (function.abi.returnKind == ReturnKind::Indirect) {
    costs[function.hiddenReturn] += 64;
  }
  for (int i = 0; i < (int)function.blocks.size(); i++) {
    std::uint64_t weight = blockWeight(depth[i]);
    for (const auto &inst : function.blocks[i].instructions) {
      for (auto reg : getDefs(inst)) {
        if (candidates[reg].opcode == MOpcode::Invalid) {
          costs[reg] += 64 * weight;
        }
      }
      for (auto reg : getUses(inst)) {
        if (candidates[reg].opcode == MOpcode::Invalid) {
          costs[reg] += 64 * weight;
        } else {
          costs[reg] += weight;
        }
      }
    }
  }
  for (auto &interval : intervals) {
    interval.spillCost = costs[interval.value];
  }
}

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
  std::vector<LiveInterval> intervals;
  int cursor = 2;
  for (int i = 0; i < (int)function.vregs.size(); i++) {
    valueIntervals[i].value = i;
  }
  for (const auto &block : function.blocks) {
    cursor += 2 * (int)block.instructions.size();
  }
  for (int i = (int)function.blocks.size() - 1; i >= 0; i--) {
    const auto &block = function.blocks[i];
    LiveSet live = liveness[i].liveOut;
    for (int j = (int)block.instructions.size() - 1; j >= 0; j--) {
      const auto &inst = block.instructions[j];
      cursor -= 2;
      LiveSet write = live;
      for (auto reg : getDefs(inst)) {
        write.insert(reg);
        live.erase(reg);
      }
      for (auto reg : getUses(inst)) {
        live.insert(reg);
      }
      for (auto reg : write) {
        appendSegment(valueIntervals[reg], cursor + 1, cursor + 2);
      }
      for (auto reg : live) {
        appendSegment(valueIntervals[reg], cursor, cursor + 1);
      }
    }
  }
  for (const auto &parameter : function.parameters) {
    appendSegment(valueIntervals[parameter.incoming], 0, 2);
  }
  if (function.abi.returnKind == ReturnKind::Indirect) {
    appendSegment(valueIntervals[function.hiddenReturn], 0, 2);
  }
  for (int i = 1; i < (int)valueIntervals.size(); i++) {
    auto &interval = valueIntervals[i];
    if (interval.segments.empty()) {
      continue;
    }
    std::reverse(interval.segments.begin(), interval.segments.end());
    interval.start = interval.segments.front().start;
    interval.end = interval.segments.back().end;
    intervals.push_back(std::move(interval));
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
  auto candidates = collectRematCandidates(function);
  computeSpillCosts(function, liveness, candidates, ans.intervals);
  std::vector<PhysReg> pool = makeRegisterPool();
  std::vector<int> assigned;
  for (int i = 0; i < (int)ans.intervals.size(); i++) {
    const LiveInterval &interval = ans.intervals[i];
    for (int j = 0; j < (int)assigned.size();) {
      if (ans.intervals[assigned[j]].end <= interval.start) {
        assigned.erase(assigned.begin() + j);
      } else {
        j++;
      }
    }
    ConflictTable conflicts = collectConflicts(assigned, ans, interval);
    RegMask mask = forbidden[interval.value];
    PhysReg reg = findFreeRegister(pool, conflicts, mask);
    if (reg == PhysReg::Invalid) {
      int idx = findSpillCandidate(pool, conflicts, ans, interval, mask);
      if (idx == -1) {
        continue;
      }
      const LiveInterval &old = ans.intervals[idx];
      reg = ans.registers[old.value];
      ans.registers[old.value] = PhysReg::Invalid;
      assigned.erase(std::find(assigned.begin(), assigned.end(), idx));
    }
    ans.registers[interval.value] = reg;
    assigned.push_back(i);
  }
  std::set<PhysReg> used;
  for (int i = 1; i < (int)ans.registers.size(); i++) {
    PhysReg reg = ans.registers[i];
    if (reg != PhysReg::Invalid) {
      used.insert(reg);
    } else {
      ans.remat[i] = candidates[i];
    }
  }
  for (PhysReg reg : savedPool) {
    if (used.find(reg) != used.end()) {
      ans.usedCalleeSaved.push_back(reg);
    }
  }
  return ans;
}
} // namespace rx::codegen
