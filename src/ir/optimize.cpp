#include "ir/optimize.h"
#include "ir/ir.h"
#include <algorithm>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rx::ir {
namespace {
struct IntConstant {
  int width;
  std::uint32_t bits;
};
enum class FactKind { Pending, Constant, Varying };
struct Fact {
  FactKind kind = FactKind::Pending;
  IntConstant constant{};
};
using KnownValues = std::unordered_map<std::string, IntConstant>;
using ScalarSlots = std::unordered_set<std::string>;
using Facts = std::unordered_map<std::string, Fact>;

int integerWidth(std::string type) {
  if (type == "i1") {
    return 1;
  } else if (type == "i8") {
    return 8;
  } else if (type == "i32") {
    return 32;
  } else {
    return 0;
  }
}
IntConstant parseIntConstant(std::string token, int width) {
  if (width == 0) {
    return IntConstant{0, 0};
  } else if (width == 1) {
    return IntConstant{1, (token == "true") ? 1u : 0u};
  }
  std::int64_t parsed = std::stoll(token);
  std::uint64_t modulus = (std::uint64_t)1 << width;
  std::uint64_t mask = modulus - 1;
  std::uint32_t bits = parsed & mask;
  return IntConstant{width, bits};
}
std::string formatIntConstant(IntConstant value) {
  if (value.width == 1) {
    return (value.bits ? "true" : "false");
  } else {
    return std::to_string(value.bits);
  }
}
IntConstant foldBinary(std::string op, IntConstant lhs, IntConstant rhs) {
  int width = lhs.width;
  std::uint64_t mask = ((std::uint64_t)1 << width) - 1;
  std::uint64_t left = lhs.bits;
  std::uint64_t right = rhs.bits;
  std::uint64_t ans;
  if (op == "mul") {
    ans = left * right;
  } else if (op == "add") {
    ans = left + right;
  } else if (op == "sub") {
    ans = left - right;
  } else if (op == "and") {
    ans = left & right;
  } else if (op == "or") {
    ans = left | right;
  } else if (op == "xor") {
    ans = left ^ right;
  } else if (op == "shl" || op == "lshr" || op == "ashr") {
    if (right >= (std::uint64_t)(width)) {
      return IntConstant{0, 0};
    }
    if (op == "shl") {
      ans = left << right;
    } else {
      ans = left >> right;
      std::uint64_t signBit = ((std::uint64_t)1 << (width - 1));
      if (op == "ashr" && (left & signBit) != 0) {
        ans |= mask ^ (mask >> right);
      }
    }
  } else if (op == "udiv" || op == "urem") {
    if (right == 0) {
      return IntConstant{0, 0};
    }
    ans = (op == "udiv" ? left / right : left % right);
  } else if (op == "sdiv" || op == "srem") {
    std::int64_t signBit = ((std::int64_t)1 << (width - 1));
    std::int64_t signedLeft = (std::int64_t)(left);
    std::int64_t signedRight = (std::int64_t)(right);
    if (signedLeft >= signBit) {
      signedLeft -= signBit * 2;
    }
    if (signedRight >= signBit) {
      signedRight -= signBit * 2;
    }
    if (signedRight == 0 || (signedLeft == -signBit && signedRight == -1)) {
      return IntConstant{0, 0};
    }
    ans = (op == "sdiv" ? signedLeft / signedRight : signedLeft % signedRight);
  } else {
    return IntConstant{0, 0};
  }
  return IntConstant{width, (std::uint32_t)(ans & mask)};
}
IntConstant foldCompare(std::string pred, IntConstant lhs, IntConstant rhs) {
  std::int64_t left = lhs.bits;
  std::int64_t right = rhs.bits;
  if (pred == "eq") {
    return IntConstant{1, (lhs.bits == rhs.bits ? 1u : 0u)};
  } else if (pred == "ne") {
    return IntConstant{1, (lhs.bits != rhs.bits ? 1u : 0u)};
  }
  if (pred[0] == 's') {
    std::int64_t signBit = ((std::int64_t)1 << (lhs.width - 1));
    if (left >= signBit) {
      left -= signBit * 2;
    }
    if (right >= signBit) {
      right -= signBit * 2;
    }
  }
  bool ans;
  if (pred == "slt" || pred == "ult") {
    ans = (left < right);
  } else if (pred == "sle" || pred == "ule") {
    ans = (left <= right);
  } else if (pred == "sgt" || pred == "ugt") {
    ans = (left > right);
  } else if (pred == "sge" || pred == "uge") {
    ans = (left >= right);
  } else {
    return IntConstant{0, 0};
  }
  return IntConstant{1, (ans ? 1u : 0u)};
}
IntConstant foldCast(std::string op, IntConstant input, int targetWidth) {
  if (op == "zext") {
    return IntConstant{targetWidth, input.bits};
  } else if (op == "trunc") {
    std::uint64_t mask = ((std::uint64_t)1 << targetWidth) - 1;
    return IntConstant{targetWidth, (std::uint32_t)(input.bits & mask)};
  }
  return IntConstant{0, 0};
}
int valueStart(const Instruction &inst, int index) {
  auto kind = inst.kind;
  if (kind == Instruction::Kind::RET || kind == Instruction::Kind::LOAD ||
      kind == Instruction::Kind::STORE || kind == Instruction::Kind::BINARY ||
      kind == Instruction::Kind::ICMP) {
    return 0;
  } else if (kind == Instruction::Kind::CALL) {
    return inst.operands[index].rfind(' ') + 1;
  } else if (kind == Instruction::Kind::GEP) {
    return (index == 0) ? 0 : (inst.operands[index].rfind(' ') + 1);
  } else if (kind == Instruction::Kind::BR) {
    return (inst.operands.size() == 3 && index == 0) ? 0 : -1;
  } else if (kind == Instruction::Kind::CAST) {
    return (index == 0) ? 0 : -1;
  } else if (kind == Instruction::Kind::PHI) {
    return (index % 2 == 0) ? 0 : -1;
  }
  return -1;
}
IntConstant readConstant(std::string token, int width,
                         const KnownValues &values) {
  if (token[0] == '%') {
    auto it = values.find(token);
    return (it == values.end() ? IntConstant{} : it->second);
  }
  return parseIntConstant(token, width);
}
IntConstant evaluateScalar(const Instruction &inst, const KnownValues &values) {
  int width = integerWidth(inst.type);
  if (inst.kind == Instruction::Kind::BINARY ||
      inst.kind == Instruction::Kind::ICMP) {
    IntConstant lhs = readConstant(inst.operands[0], width, values);
    IntConstant rhs = readConstant(inst.operands[1], width, values);
    if (lhs.width == 0 || rhs.width == 0) {
      return IntConstant{0, 0};
    }
    if (inst.kind == Instruction::Kind::BINARY) {
      return foldBinary(inst.op, lhs, rhs);
    } else {
      return foldCompare(inst.op, lhs, rhs);
    }
  } else if (inst.kind == Instruction::Kind::CAST) {
    IntConstant value = readConstant(inst.operands[0], width, values);
    if (value.width == 0) {
      return IntConstant{0, 0};
    }
    int targetWidth = integerWidth(inst.operands[1]);
    return foldCast(inst.op, value, targetWidth);
  }
  return IntConstant{0, 0};
}
void replaceKnownUses(Instruction &inst, const Facts &values) {
  for (int i = 0; i < (int)inst.operands.size(); i++) {
    int st = valueStart(inst, i);
    if (st == -1) {
      continue;
    }
    std::string token = inst.operands[i].substr(st);
    auto it = values.find(token);
    if (it == values.end() || it->second.kind != FactKind::Constant) {
      continue;
    }
    std::string tmp = formatIntConstant(it->second.constant);
    inst.operands[i].replace(st, inst.operands[i].size() - st, tmp);
  }
}
void foldBranch(Instruction &inst) {
  if (inst.kind != Instruction::Kind::BR || inst.operands.size() != 3) {
    return;
  }
  std::string condition = inst.operands[0];
  if (condition != "true" && condition != "false") {
    return;
  }
  std::string target = inst.operands[(condition == "true") ? 1 : 2];
  inst.operands = {target};
}
ScalarSlots collectScalarSlots(const Function &function) {
  ScalarSlots ans;
  for (const auto &block : function.blocks) {
    for (const auto &inst : block.insts) {
      if (inst.kind != Instruction::Kind::ALLOCA) {
        continue;
      }
      int width = integerWidth(inst.type);
      if (width || inst.type == "ptr") {
        ans.insert(inst.result);
      }
    }
  }
  for (const auto &block : function.blocks) {
    for (const auto &inst : block.insts) {
      for (int i = 0; i < (int)inst.operands.size(); i++) {
        if (inst.kind == Instruction::Kind::LOAD && i == 0) {
          continue;
        } else if (inst.kind == Instruction::Kind::STORE && i == 1) {
          continue;
        }
        int st = valueStart(inst, i);
        if (st == -1) {
          continue;
        }
        std::string token = inst.operands[i].substr(st);
        auto it = ans.find(token);
        if (it != ans.end()) {
          ans.erase(it);
        }
      }
    }
  }
  return ans;
}
std::vector<int>
getSuccessors(const BasicBlock &block,
              const std::unordered_map<std::string, int> &labelToIndex) {
  std::vector<int> ans;
  const Instruction &last = block.insts.back();
  if (last.kind == Instruction::Kind::BR) {
    if (last.operands.size() == 1) {
      ans.push_back(labelToIndex.at(last.operands[0]));
    } else if (last.operands.size() == 3) {
      ans.push_back(labelToIndex.at(last.operands[1]));
      ans.push_back(labelToIndex.at(last.operands[2]));
    }
  }
  return ans;
}
bool sameFact(const Fact &a, const Fact &b) {
  if (a.kind != b.kind) {
    return false;
  }
  if (a.kind != FactKind::Constant) {
    return true;
  }
  return (a.constant.width == b.constant.width &&
          a.constant.bits == b.constant.bits);
}
Fact mergeFacts(Fact a, Fact b) {
  if (a.kind == FactKind::Pending) {
    return b;
  } else if (b.kind == FactKind::Pending) {
    return a;
  } else if (a.kind == FactKind::Varying || b.kind == FactKind::Varying) {
    return Fact{FactKind::Varying, IntConstant{}};
  } else if (a.constant.width == b.constant.width &&
             a.constant.bits == b.constant.bits) {
    return a;
  } else {
    return Fact{FactKind::Varying, IntConstant{}};
  }
}
Fact readFact(std::string token, int width, const Facts &values) {
  if (token[0] == '%') {
    return values.at(token);
  }
  IntConstant value = parseIntConstant(token, width);
  if (value.width == 0) {
    return Fact{FactKind::Varying, IntConstant{}};
  }
  return Fact{FactKind::Constant, value};
}
Fact evaluateScalar(const Instruction &inst, const Facts &values) {
  IntConstant ans{};
  if (inst.kind == Instruction::Kind::BINARY ||
      inst.kind == Instruction::Kind::ICMP) {
    int width = integerWidth(inst.type);
    Fact lhs = readFact(inst.operands[0], width, values);
    Fact rhs = readFact(inst.operands[1], width, values);
    if (lhs.kind == FactKind::Varying || rhs.kind == FactKind::Varying) {
      return Fact{FactKind::Varying, IntConstant{}};
    }
    if (lhs.kind == FactKind::Pending || rhs.kind == FactKind::Pending) {
      return Fact{};
    }
    if (inst.kind == Instruction::Kind::BINARY) {
      ans = foldBinary(inst.op, lhs.constant, rhs.constant);
    } else {
      ans = foldCompare(inst.op, lhs.constant, rhs.constant);
    }
  } else if (inst.kind == Instruction::Kind::CAST) {
    int width = integerWidth(inst.type);
    int targetWidth = integerWidth(inst.operands[1]);
    Fact value = readFact(inst.operands[0], width, values);
    if (value.kind != FactKind::Constant) {
      return value;
    }
    ans = foldCast(inst.op, value.constant, targetWidth);
  }
  if (ans.width == 0) {
    return Fact{FactKind::Varying, IntConstant{}};
  } else {
    return Fact{FactKind::Constant, ans};
  }
}

using BlockGraph = std::vector<std::vector<int>>;
struct InstPos {
  int block;
  int inst;
};
BlockGraph buildSuccessors(const Function &function) {
  int blockCount = function.blocks.size();
  std::unordered_map<std::string, int> labelToIndex;
  for (int i = 0; i < blockCount; i++) {
    labelToIndex[function.blocks[i].label] = i;
  }
  std::vector<std::vector<int>> successors(blockCount);
  for (int i = 0; i < blockCount; i++) {
    successors[i] = getSuccessors(function.blocks[i], labelToIndex);
  }
  return successors;
}
std::vector<bool> findReachableBlocks(const BlockGraph &successors) {
  std::vector<bool> reachable(successors.size());
  for (int i = 0; i < reachable.size(); i++) {
    reachable[i] = false;
  }
  std::vector<int> pending{0};
  reachable[0] = true;
  while (!pending.empty()) {
    int block = pending.back();
    pending.pop_back();
    for (int next : successors[block]) {
      if (!reachable[next]) {
        reachable[next] = true;
        pending.push_back(next);
      }
    }
  }
  return reachable;
}
void propagateConstants(Function &function) {
  int blockCount = function.blocks.size();
  BlockGraph successors = buildSuccessors(function);
  BlockGraph predecessors(blockCount);
  for (int i = 0; i < blockCount; i++) {
    for (int next : successors[i]) {
      predecessors[next].push_back(i);
    }
  }
  std::vector<bool> reachable = findReachableBlocks(successors);
  Facts values;
  for (const auto &param : function.params) {
    values["%" + param.name] = Fact{FactKind::Varying, IntConstant{}};
  }
  for (const auto &block : function.blocks) {
    for (const auto &inst : block.insts) {
      if (inst.result != "") {
        values[inst.result] = Fact{};
      }
    }
  }
  ScalarSlots slots = collectScalarSlots(function);
  std::unordered_map<std::string, int> slotIds;
  int slotCount = 0;
  for (const auto &slot : slots) {
    slotIds[slot] = slotCount++;
  }
  std::vector<std::vector<Fact>> in(blockCount, std::vector<Fact>(slotCount));
  std::vector<std::vector<Fact>> out(blockCount, std::vector<Fact>(slotCount));
  std::vector<Fact> entry(slotCount, Fact{FactKind::Varying, IntConstant{}});
  bool changed = true;
  while (changed) {
    changed = false;
    for (int b = 0; b < blockCount; b++) {
      if (!reachable[b]) {
        continue;
      }
      std::vector<Fact> newIn(slotCount,
                              Fact{FactKind::Pending, IntConstant{}});
      if (b == 0) {
        newIn = entry;
      }
      for (auto pre : predecessors[b]) {
        if (reachable[pre]) {
          for (int i = 0; i < slotCount; i++) {
            newIn[i] = mergeFacts(newIn[i], out[pre][i]);
          }
        }
      }
      in[b] = newIn;
      std::vector<Fact> cur = in[b];
      for (const auto &inst : function.blocks[b].insts) {
        if (inst.kind == Instruction::Kind::STORE) {
          auto it = slotIds.find(inst.operands[1]);
          if (it == slotIds.end()) {
            continue;
          }
          int id = it->second;
          Fact fact =
              readFact(inst.operands[0], integerWidth(inst.type), values);
          cur[id] = fact;
        } else if (inst.kind == Instruction::Kind::LOAD) {
          auto it = slotIds.find(inst.operands[0]);
          Fact fact =
              (it == slotIds.end() ? Fact{FactKind::Varying, IntConstant{}}
                                   : cur[it->second]);
          changed |= !sameFact(values[inst.result], fact);
          values[inst.result] = mergeFacts(values[inst.result], fact);
        } else if (inst.result != "") {
          Fact fact = evaluateScalar(inst, values);
          changed |= !sameFact(values[inst.result], fact);
          values[inst.result] = mergeFacts(values[inst.result], fact);
        }
      }
      for (int i = 0; i < slotCount; i++) {
        changed |= !sameFact(out[b][i], cur[i]);
      }
      out[b] = cur;
    }
  }
  for (int b = 0; b < blockCount; b++) {
    if (reachable[b]) {
      for (auto &inst : function.blocks[b].insts) {
        replaceKnownUses(inst, values);
      }
      foldBranch(function.blocks[b].insts.back());
    }
  }
}
bool isDceRoot(const Instruction &inst, const ScalarSlots &slots) {
  if (inst.isTerminator()) {
    return true;
  } else if (inst.kind == Instruction::Kind::CALL ||
             inst.kind == Instruction::Kind::STORE) {
    return true;
  } else if (inst.kind == Instruction::Kind::LOAD) {
    return (slots.find(inst.operands[0]) == slots.end());
  }
  return false;
}
void prunePhiInputs(Function &function, const BlockGraph &successors,
                    const std::vector<bool> &reachable) {
  std::unordered_map<int, std::unordered_map<std::string, int>> incoming;
  for (int from = 0; from < (int)successors.size(); from++) {
    if (!reachable[from]) {
      continue;
    }
    for (int to : successors[from]) {
      if (function.blocks[to].insts.front().kind == Instruction::Kind::PHI) {
        incoming[to][function.blocks[from].label]++;
      }
    }
  }
  for (const auto &[block, counts] : incoming) {
    for (auto &phi : function.blocks[block].insts) {
      if (phi.kind != Instruction::Kind::PHI) {
        break;
      }
      auto remaining = counts;
      std::vector<std::string> kept;
      for (std::size_t i = 0; i < phi.operands.size(); i += 2) {
        auto it = remaining.find(phi.operands[i + 1]);
        if (it != remaining.end() && it->second > 0) {
          it->second--;
          kept.push_back(std::move(phi.operands[i]));
          kept.push_back(std::move(phi.operands[i + 1]));
        }
      }
      phi.operands = std::move(kept);
    }
  }
}
void removeUnreachableBlocks(Function &function) {
  auto successors = buildSuccessors(function);
  auto reachable = findReachableBlocks(successors);
  prunePhiInputs(function, successors, reachable);
  std::vector<BasicBlock> ans;
  for (int i = 0; i < (int)function.blocks.size(); i++) {
    if (reachable[i]) {
      ans.push_back(std::move(function.blocks[i]));
    }
  }
  function.blocks = std::move(ans);
}
bool removeUnusedInstructions(Function &function, const ScalarSlots &slots) {
  bool flag = false;
  std::unordered_map<std::string, InstPos> definitions;
  std::vector<std::vector<bool>> live(function.blocks.size());
  std::vector<InstPos> pending;
  for (int b = 0; b < (int)function.blocks.size(); b++) {
    for (int i = 0; i < (int)function.blocks[b].insts.size(); i++) {
      live[b].push_back(false);
      const auto &inst = function.blocks[b].insts[i];
      if (inst.result != "") {
        definitions[inst.result] = InstPos{b, i};
      }
      if (isDceRoot(inst, slots)) {
        live[b][i] = true;
        pending.push_back(InstPos{b, i});
      }
    }
  }
  while (!pending.empty()) {
    InstPos pos = pending.back();
    pending.pop_back();
    const Instruction &inst = function.blocks[pos.block].insts[pos.inst];
    for (int i = 0; i < (int)inst.operands.size(); i++) {
      int st = valueStart(inst, i);
      if (st == -1) {
        continue;
      }
      std::string token = inst.operands[i].substr(st);
      auto it = definitions.find(token);
      if (it != definitions.end()) {
        auto pos = it->second;
        if (!live[pos.block][pos.inst]) {
          live[pos.block][pos.inst] = true;
          pending.push_back(pos);
        }
      }
    }
  }
  for (int b = 0; b < (int)function.blocks.size(); b++) {
    std::vector<Instruction> kept;
    for (int i = 0; i < (int)live[b].size(); i++) {
      if (live[b][i]) {
        kept.push_back(function.blocks[b].insts[i]);
      }
    }
    flag |= (kept.size() != live[b].size());
    function.blocks[b].insts = kept;
  }
  return flag;
}
bool removeUnreadSlotStores(Function &function, const ScalarSlots &slots) {
  bool flag = false;
  ScalarSlots readSlots;
  for (const auto &block : function.blocks) {
    for (const auto &inst : block.insts) {
      if (inst.kind == Instruction::Kind::LOAD) {
        std::string token = inst.operands[0];
        if (slots.find(token) != slots.end()) {
          readSlots.insert(token);
        }
      }
    }
  }
  for (int b = 0; b < (int)function.blocks.size(); b++) {
    std::vector<Instruction> kept;
    for (int i = 0; i < (int)function.blocks[b].insts.size(); i++) {
      const auto &inst = function.blocks[b].insts[i];
      if (inst.kind == Instruction::Kind::STORE) {
        std::string addr = inst.operands[1];
        if (slots.find(addr) != slots.end() &&
            readSlots.find(addr) == readSlots.end()) {
          continue;
        }
      }
      kept.push_back(inst);
    }
    flag |= (kept.size() != function.blocks[b].insts.size());
    function.blocks[b].insts = kept;
  }
  return flag;
}
void eliminateDeadCode(Function &function) {
  removeUnreachableBlocks(function);
  bool flag = true;
  while (flag) {
    flag = false;
    ScalarSlots slots = collectScalarSlots(function);
    flag |= removeUnusedInstructions(function, slots);
    flag |= removeUnreadSlotStores(function, slots);
  }
}

struct TailCallSite {
  int block;
  int suffixSize;
};
struct TailParameter {
  std::string name;
  std::string type;
  std::string storageType;
  std::string slot;
  std::string value;
};
bool canReuseTailFrame(const Function &function, const ScalarSlots &slots) {
  if (function.returnType != "i32" && function.returnType != "i1") {
    return false;
  }
  for (const auto &param : function.params) {
    if (param.type != "i32" && param.type != "i1") {
      return false;
    }
  }
  for (const auto &inst : function.blocks.front().insts) {
    if (inst.kind == Instruction::Kind::ALLOCA) {
      if (slots.find(inst.result) == slots.end()) {
        return false;
      }
    }
  }
  return true;
}
std::string findTailReturnSlot(const BasicBlock &block,
                               const ScalarSlots &slots,
                               const std::string &returnType) {
  if (block.insts.size() != 2) {
    return "";
  }
  const auto &load = block.insts[0];
  const auto &ret = block.insts[1];
  if (load.kind != Instruction::Kind::LOAD || load.type != returnType) {
    return "";
  }
  if (ret.kind != Instruction::Kind::RET || ret.operands[0] != load.result) {
    return "";
  }
  auto it = slots.find(load.operands[0]);
  return (it == slots.end() ? "" : *it);
}
std::vector<TailCallSite> findTailCallSites(const Function &function,
                                            const ScalarSlots &slots) {
  std::unordered_map<std::string, std::string> returnSlots;
  for (const auto &block : function.blocks) {
    std::string slot = findTailReturnSlot(block, slots, function.returnType);
    if (slot != "") {
      returnSlots[block.label] = slot;
    }
  }
  std::vector<TailCallSite> sites;
  for (int b = 0; b < (int)function.blocks.size(); b++) {
    const auto &insts = function.blocks[b].insts;
    if (insts.size() < 2) {
      continue;
    }
    const auto &last = insts.back();
    const auto &previous = insts[insts.size() - 2];
    if (previous.kind == Instruction::Kind::CALL &&
        previous.op == function.name && last.kind == Instruction::Kind::RET &&
        last.operands[0] == previous.result) {
      sites.push_back(TailCallSite{b, 2});
      continue;
    }
    if (insts.size() < 3 || last.kind != Instruction::Kind::BR ||
        last.operands.size() != 1) {
      continue;
    }
    auto returnSlot = returnSlots.find(last.operands[0]);
    if (returnSlot == returnSlots.end()) {
      continue;
    }
    const auto &call = insts[insts.size() - 3];
    const auto &store = previous;
    if (call.kind == Instruction::Kind::CALL && call.op == function.name &&
        store.kind == Instruction::Kind::STORE &&
        store.type == function.returnType && store.operands[0] == call.result &&
        store.operands[1] == returnSlot->second) {
      sites.push_back(TailCallSite{b, 3});
    }
  }
  return sites;
}
void replaceTailParameterUses(Function &function,
                              const std::vector<TailParameter> &parameters) {
  std::unordered_map<std::string, std::string> replacements;
  for (const auto &parameter : parameters) {
    replacements[parameter.name] = parameter.value;
  }
  for (auto &block : function.blocks) {
    for (auto &inst : block.insts) {
      for (int i = 0; i < (int)inst.operands.size(); i++) {
        auto &operand = inst.operands[i];
        int st = valueStart(inst, i);
        if (st == -1) {
          continue;
        }
        std::string token = operand.substr(st);
        auto it = replacements.find(token);
        if (it != replacements.end()) {
          operand.replace(st, operand.size() - st, it->second);
        }
      }
    }
  }
}
void appendTailParameterStore(BasicBlock &block, const TailParameter &parameter,
                              const std::string &value,
                              const std::string &castResult) {
  std::string storedValue = value;
  if (parameter.type == "i1") {
    block.insts.push_back(Instruction{Instruction::Kind::CAST,
                                      castResult,
                                      parameter.type,
                                      "zext",
                                      {value, parameter.storageType}});
    storedValue = castResult;
  }
  block.insts.push_back(Instruction{Instruction::Kind::STORE,
                                    "",
                                    parameter.storageType,
                                    "",
                                    {storedValue, parameter.slot}});
}
BasicBlock prepareTailEntry(Function &function,
                            const std::vector<TailParameter> &parameters) {
  auto &oldEntry = function.blocks.front();
  BasicBlock newEntry{"tre.entry", {}};
  std::vector<Instruction> body;
  for (auto &inst : oldEntry.insts) {
    if (inst.kind == Instruction::Kind::ALLOCA) {
      newEntry.insts.push_back(std::move(inst));
    } else {
      body.push_back(std::move(inst));
    }
  }
  for (int i = 0; i < (int)parameters.size(); i++) {
    const auto &param = parameters[i];
    newEntry.insts.push_back(Instruction{
        Instruction::Kind::ALLOCA, param.slot, param.storageType, "", {}});
    appendTailParameterStore(newEntry, param, param.name,
                             "%tre.init." + std::to_string(i));
  }
  newEntry.insts.push_back(
      Instruction{Instruction::Kind::BR, "", "", "", {oldEntry.label}});
  oldEntry.insts.clear();
  for (int i = 0; i < (int)parameters.size(); i++) {
    const auto &param = parameters[i];
    if (param.type == "i32") {
      oldEntry.insts.push_back(Instruction{Instruction::Kind::LOAD,
                                           param.value,
                                           param.storageType,
                                           "",
                                           {param.slot}});
    } else {
      std::string loaded = "%tre.byte." + std::to_string(i);
      oldEntry.insts.push_back(Instruction{Instruction::Kind::LOAD,
                                           loaded,
                                           param.storageType,
                                           "",
                                           {param.slot}});
      oldEntry.insts.push_back(Instruction{Instruction::Kind::CAST,
                                           param.value,
                                           param.storageType,
                                           "trunc",
                                           {loaded, param.type}});
    }
  }
  for (auto &inst : body) {
    oldEntry.insts.push_back(std::move(inst));
  }
  return newEntry;
}
void rewriteTailCall(Function &function, const TailCallSite &site,
                     const std::vector<TailParameter> &parameters) {
  auto &block = function.blocks[site.block];
  auto callIndex = block.insts.size() - site.suffixSize;
  const auto &call = block.insts[callIndex];
  std::vector<std::string> args;
  for (int i = 0; i < (int)call.operands.size(); i++) {
    int st = valueStart(call, i);
    args.push_back(call.operands[i].substr(st));
  }
  block.insts.resize(callIndex);
  for (int i = 0; i < (int)args.size(); i++) {
    appendTailParameterStore(block, parameters[i], args[i],
                             "%tre.arg." + std::to_string(site.block) + '.' +
                                 std::to_string(i));
  }
  block.insts.push_back(Instruction{
      Instruction::Kind::BR, "", "", "", {function.blocks.front().label}});
}
bool eliminateSelfTailRecursion(Function &function) {
  ScalarSlots slots = collectScalarSlots(function);
  if (!canReuseTailFrame(function, slots)) {
    return false;
  }
  std::vector<TailCallSite> sites = findTailCallSites(function, slots);
  if (sites.empty()) {
    return false;
  }
  std::vector<TailParameter> parameters(function.params.size());
  for (int i = 0; i < (int)function.params.size(); i++) {
    parameters[i].name = "%" + function.params[i].name;
    parameters[i].type = function.params[i].type;
    parameters[i].slot = "%tre.slot." + std::to_string(i);
    parameters[i].value = "%tre.value." + std::to_string(i);
    parameters[i].storageType =
        (function.params[i].type == "i1" ? "i8" : "i32");
  }
  replaceTailParameterUses(function, parameters);
  BasicBlock entry = prepareTailEntry(function, parameters);
  for (const auto &site : sites) {
    rewriteTailCall(function, site, parameters);
  }
  function.blocks.insert(function.blocks.begin(), std::move(entry));
  return true;
}

using InlineValues = std::unordered_map<std::string, std::string>;
constexpr int InlineGrowthLimit = 128;
struct InlineCandidate {
  const Function *callee = nullptr;
  int returnCount = 0;
  int growth = 0;
};
using InlineCandidates = std::unordered_map<std::string, InlineCandidate>;
struct InlineSite {
  InlineValues values;
  InlineValues labels;
  std::string continuation;
  std::string resultSlot;
};
struct InlineState {
  int site = 0;
  int addedInstructions = 0;
  std::vector<BasicBlock> blocks;
  std::vector<Instruction> allocas;
  InlineValues returnedValues;
};
std::vector<std::string> getSroaFields(const std::string &type,
                                       const std::vector<NamedType> &types);
bool canInlineSlots(const Function &function,
                    const std::vector<NamedType> &types);
bool isInlineCandidate(const Function &function,
                       const std::vector<NamedType> &types,
                       InlineCandidate &candidate) {
  if (function.isDeclaration) {
    return false;
  }
  if (integerWidth(function.returnType) == 0 && function.returnType != "void" &&
      getSroaFields(function.returnType, types).empty()) {
    return false;
  }
  for (const auto &param : function.params) {
    if (integerWidth(param.type) == 0 && param.type != "ptr" &&
        getSroaFields(param.type, types).empty()) {
      return false;
    }
  }
  int count = 0;
  int returnCount = 0;
  bool hasAlloca = false;
  for (const auto &block : function.blocks) {
    for (const auto &inst : block.insts) {
      count++;
      if ((inst.kind == Instruction::Kind::LOAD ||
           inst.kind == Instruction::Kind::STORE) &&
          integerWidth(inst.type) == 0 && inst.type != "ptr" &&
          getSroaFields(inst.type, types).empty()) {
        return false;
      } else if (inst.kind == Instruction::Kind::CALL) {
        return false;
      } else if (inst.kind == Instruction::Kind::ALLOCA) {
        hasAlloca = true;
      } else if (inst.kind == Instruction::Kind::RET) {
        returnCount++;
      }
    }
  }
  if (hasAlloca && !canInlineSlots(function, types)) {
    return false;
  } else if (returnCount == 0) {
    return false;
  }
  int growth = 0;
  if (function.blocks.size() == 1) {
    if (count - 1 > 32) {
      return false;
    }
    growth = std::max(0, count - 2);
  } else {
    growth = count;
    if (returnCount > 1 && function.returnType != "void") {
      growth += returnCount + 2;
    }
  }
  if (growth > InlineGrowthLimit) {
    return false;
  }
  candidate.callee = &function;
  candidate.returnCount = returnCount;
  candidate.growth = growth;
  return true;
}
InlineCandidates collectInlineCandidates(const Module &module) {
  InlineCandidates candidates;
  for (const auto &function : module.getFunctions()) {
    InlineCandidate candidate{&function};
    if (isInlineCandidate(function, module.getTypes(), candidate)) {
      candidates[function.name] = candidate;
    }
  }
  return candidates;
}
void replaceInlineUses(Instruction &inst, const InlineValues &values) {
  for (int i = 0; i < (int)inst.operands.size(); i++) {
    int st = valueStart(inst, i);
    if (st == -1) {
      continue;
    }
    auto &operand = inst.operands[i];
    auto it = values.find(operand.substr(st));
    if (it != values.end()) {
      operand.replace(st, operand.size() - st, it->second);
    }
  }
}
std::string resolveInlineResult(std::string value,
                                InlineValues &returnedValues) {
  std::vector<std::string> path;
  auto it = returnedValues.find(value);
  while (it != returnedValues.end()) {
    path.push_back(value);
    value = it->second;
    it = returnedValues.find(value);
  }
  for (const auto &name : path) {
    returnedValues[name] = value;
  }
  return value;
}
void cloneInlineCall(const Instruction &call, const Function &callee, int site,
                     std::vector<Instruction> &insts,
                     std::vector<Instruction> &allocas,
                     InlineValues &returnedValues) {
  int nextDef = 0;
  InlineValues values;
  for (int i = 0; i < (int)callee.params.size(); i++) {
    int st = valueStart(call, i);
    if (st == -1) {
      continue;
    }
    values["%" + callee.params[i].name] = call.operands[i].substr(st);
  }
  for (auto &inst : callee.blocks.front().insts) {
    if (inst.kind == Instruction::Kind::RET) {
      break;
    }
    Instruction clone = inst;
    replaceInlineUses(clone, values);
    if (inst.result != "") {
      clone.result =
          "%inl." + std::to_string(site) + '.' + std::to_string(nextDef++);
      values[inst.result] = clone.result;
    }
    if (clone.kind == Instruction::Kind::ALLOCA) {
      allocas.push_back(std::move(clone));
    } else {
      insts.push_back(std::move(clone));
    }
  }
  if (!call.result.empty()) {
    Instruction ret = callee.blocks.front().insts.back();
    replaceInlineUses(ret, values);
    returnedValues[call.result] = ret.operands[0];
  }
}
InlineSite prepareInlineSite(const Instruction &call,
                             const InlineCandidate &candidate, int site) {
  InlineSite ans;
  const Function &callee = *candidate.callee;
  int num = 0;
  for (int i = 0; i < (int)callee.params.size(); i++) {
    int st = valueStart(call, i);
    ans.values["%" + callee.params[i].name] = call.operands[i].substr(st);
  }
  for (int b = 0; b < (int)callee.blocks.size(); b++) {
    const auto &block = callee.blocks[b];
    ans.labels[block.label] =
        "inl.bb." + std::to_string(site) + "." + std::to_string(b);
    for (const auto &inst : block.insts) {
      if (inst.result == "") {
        continue;
      }
      ans.values[inst.result] =
          "%inl." + std::to_string(site) + "." + std::to_string(num++);
    }
  }
  ans.continuation = "inl.cont." + std::to_string(site);
  if (candidate.returnCount > 1 && call.type != "void") {
    ans.resultSlot = "%inl.ret." + std::to_string(site);
  }
  return ans;
}
void replaceInlineTargets(Instruction &inst, const InlineValues &labels) {
  int st = (inst.operands.size() == 1 ? 0 : 1);
  for (int i = st; i < (int)inst.operands.size(); i++) {
    inst.operands[i] = labels.at(inst.operands[i]);
  }
}
BasicBlock cloneInlineBlock(const BasicBlock &block, const Instruction &call,
                            const InlineSite &site, InlineState &state) {
  BasicBlock ans;
  ans.label = site.labels.at(block.label);
  for (const auto &inst : block.insts) {
    Instruction clone = inst;
    replaceInlineUses(clone, site.values);
    if (inst.result != "") {
      clone.result = site.values.at(inst.result);
    }
    if (clone.kind == Instruction::Kind::ALLOCA) {
      state.allocas.push_back(std::move(clone));
      continue;
    } else if (clone.kind == Instruction::Kind::BR) {
      replaceInlineTargets(clone, site.labels);
    } else if (clone.kind == Instruction::Kind::RET) {
      if (call.type != "void") {
        if (site.resultSlot.empty()) {
          state.returnedValues[call.result] = clone.operands[0];
        } else {
          ans.insts.push_back(
              Instruction{Instruction::Kind::STORE,
                          "",
                          call.type,
                          "",
                          {clone.operands[0], site.resultSlot}});
        }
      }
      ans.insts.push_back(
          Instruction{Instruction::Kind::BR, "", "", "", {site.continuation}});
      continue;
    }
    ans.insts.push_back(std::move(clone));
  }
  return ans;
}
void cloneInlineRegion(const Instruction &call,
                       const InlineCandidate &candidate, BasicBlock &current,
                       InlineState &state) {
  const Function &callee = *candidate.callee;
  InlineSite site = prepareInlineSite(call, candidate, state.site);
  if (!site.resultSlot.empty()) {
    state.allocas.push_back(Instruction{
        Instruction::Kind::ALLOCA, site.resultSlot, call.type, "", {}});
  }
  std::string target = site.labels.at(callee.blocks.front().label);
  current.insts.push_back(
      Instruction{Instruction::Kind::BR, "", "", "", {target}});
  state.blocks.push_back(std::move(current));
  for (const auto &block : callee.blocks) {
    BasicBlock clone = cloneInlineBlock(block, call, site, state);
    state.blocks.push_back(std::move(clone));
  }
  current = BasicBlock{site.continuation};
  if (!site.resultSlot.empty()) {
    current.insts.push_back(Instruction{Instruction::Kind::LOAD,
                                        call.result,
                                        call.type,
                                        "",
                                        {site.resultSlot}});
  }
}
bool inlineCallsInFunction(Function &caller,
                           const InlineCandidates &candidates) {
  InlineState state;
  for (const auto &block : caller.blocks) {
    BasicBlock cur{block.label};
    for (const auto &inst : block.insts) {
      if (inst.kind == Instruction::Kind::ALLOCA) {
        state.allocas.push_back(inst);
        continue;
      } else if (inst.kind != Instruction::Kind::CALL) {
        cur.insts.push_back(std::move(inst));
        continue;
      }
      auto it = candidates.find(inst.op);
      if (it == candidates.end()) {
        cur.insts.push_back(std::move(inst));
        continue;
      }
      const InlineCandidate &candidate = it->second;
      const Function &callee = *it->second.callee;
      if (state.addedInstructions + candidate.growth > InlineGrowthLimit) {
        cur.insts.push_back(inst);
        continue;
      }
      if (callee.blocks.size() == 1) {
        cloneInlineCall(inst, callee, state.site, cur.insts, state.allocas,
                        state.returnedValues);
      } else {
        cloneInlineRegion(inst, candidate, cur, state);
      }
      state.addedInstructions += candidate.growth;
      state.site++;
    }
    state.blocks.push_back(std::move(cur));
  }
  if (state.site == 0) {
    return false;
  }
  if (!state.allocas.empty()) {
    auto &entry = state.blocks.front();
    for (auto &inst : entry.insts) {
      state.allocas.push_back(std::move(inst));
    }
    entry.insts = std::move(state.allocas);
  }
  for (const auto &entry : state.returnedValues) {
    resolveInlineResult(entry.first, state.returnedValues);
  }
  for (auto &block : state.blocks) {
    for (auto &inst : block.insts) {
      replaceInlineUses(inst, state.returnedValues);
    }
  }
  caller.blocks = std::move(state.blocks);
  return true;
}

struct SroaSlot {
  std::vector<std::string> fields;
  std::vector<int> copies;
  bool blocked = false;
};
struct SroaPart {
  int slot;
  int index;
};
struct SroaInfo {
  std::vector<SroaSlot> slots;
  std::unordered_map<std::string, int> roots;
  std::unordered_map<std::string, SroaPart> parts;
  std::unordered_map<std::string, int> sources;
};
std::vector<std::string> getSroaFields(const std::string &type,
                                       const std::vector<NamedType> &types) {
  if (type.find("%struct.") == 0) {
    for (const auto &item : types) {
      if (item.name == type) {
        for (const auto &field : item.fields) {
          if (integerWidth(field) == 0 && field != "ptr") {
            return std::vector<std::string>();
          }
        }
        return item.fields;
      }
    }
  } else if (type[0] == '[') {
    int pos = type.find(" x ");
    std::string len = type.substr(1, pos - 1);
    std::string elem = type.substr(pos + 3, type.size() - pos - 4);
    std::int64_t count = std::stoll(len);
    if (integerWidth(elem) == 0 || count > 64) {
      return std::vector<std::string>();
    }
    return std::vector<std::string>(count, elem);
  }
  return std::vector<std::string>();
}
int getSroaIndex(const Instruction &inst, int count) {
  if (inst.operands.size() != 3 || inst.operands[1] != "i32 0") {
    return -1;
  }
  int st = valueStart(inst, 2);
  std::string token = inst.operands[2].substr(st);
  if (token[0] == '%') {
    return -1;
  }
  std::int64_t idx = std::stoll(token);
  if (idx < 0 || idx >= count) {
    return -1;
  }
  return idx;
}
std::string sroaSlotName(int slot, int index) {
  return "%sroa.slot." + std::to_string(slot) + '.' + std::to_string(index);
}
std::string sroaValueName(const std::string &result, int index) {
  return "%sroa.val." + result.substr(1) + '.' + std::to_string(index);
}
SroaInfo collectSroaDefinitions(const Function &function,
                                const std::vector<NamedType> &types) {
  SroaInfo ans;
  for (const auto &inst : function.blocks.front().insts) {
    if (inst.kind != Instruction::Kind::ALLOCA) {
      continue;
    }
    auto fields = getSroaFields(inst.type, types);
    if (fields.empty()) {
      continue;
    }
    int id = ans.slots.size();
    ans.roots[inst.result] = id;
    ans.slots.push_back(SroaSlot{std::move(fields)});
  }
  for (const auto &block : function.blocks) {
    for (const auto &inst : block.insts) {
      if (inst.kind != Instruction::Kind::GEP &&
          inst.kind != Instruction::Kind::LOAD) {
        continue;
      }
      auto it = ans.roots.find(inst.operands[0]);
      if (it == ans.roots.end()) {
        continue;
        ;
      }
      int id = it->second;
      if (inst.kind == Instruction::Kind::GEP) {
        int sz = ans.slots[id].fields.size();
        int idx = getSroaIndex(inst, sz);
        if (idx == -1) {
          ans.slots[id].blocked = true;
        } else {
          ans.parts[inst.result] = SroaPart{id, idx};
        }
      } else if (inst.kind == Instruction::Kind::LOAD) {
        ans.sources[inst.result] = id;
      }
    }
  }
  return ans;
}
bool canInlineSlots(const Function &function,
                    const std::vector<NamedType> &types) {
  ScalarSlots slots = collectScalarSlots(function);
  SroaInfo info = collectSroaDefinitions(function, types);
  for (const auto &inst : function.blocks.front().insts) {
    if (inst.kind != Instruction::Kind::ALLOCA) {
      continue;
    }
    auto it = slots.find(inst.result);
    if (it != slots.end()) {
      continue;
    }
    auto root = info.roots.find(inst.result);
    if (root == info.roots.end() || info.slots[root->second].blocked) {
      return false;
    }
  }
  for (const auto &block : function.blocks) {
    for (const auto &inst : block.insts) {
      for (int i = 0; i < (int)inst.operands.size(); i++) {
        int st = valueStart(inst, i);
        if (st == -1) {
          continue;
        }
        std::string token = inst.operands[i].substr(st);
        auto root = info.roots.find(token);
        auto part = info.parts.find(token);
        if (root != info.roots.end()) {
          if (inst.kind == Instruction::Kind::GEP && i == 0) {
            continue;
          } else if (inst.kind == Instruction::Kind::LOAD && i == 0) {
            continue;
          } else if (inst.kind == Instruction::Kind::STORE && i == 1) {
            continue;
          }
          return false;
        } else if (part != info.parts.end()) {
          if (inst.kind == Instruction::Kind::LOAD && i == 0) {
            continue;
          } else if (inst.kind == Instruction::Kind::STORE && i == 1) {
            continue;
          }
          return false;
        }
      }
    }
  }
  return true;
}
void checkSroaUses(const Function &function, SroaInfo &info) {
  for (const auto &block : function.blocks) {
    for (const auto &inst : block.insts) {
      if (inst.kind == Instruction::Kind::STORE) {
        auto src = info.sources.find(inst.operands[0]);
        auto dst = info.roots.find(inst.operands[1]);
        if (src != info.sources.end() && dst != info.roots.end()) {
          int u = src->second, v = dst->second;
          info.slots[u].copies.push_back(v);
          info.slots[v].copies.push_back(u);
          continue;
        }
      }
      for (int i = 0; i < (int)inst.operands.size(); i++) {
        int st = valueStart(inst, i);
        if (st == -1) {
          continue;
        }
        std::string token = inst.operands[i].substr(st);
        auto root = info.roots.find(token);
        auto part = info.parts.find(token);
        auto source = info.sources.find(token);
        if (root != info.roots.end()) {
          if (inst.kind == Instruction::Kind::GEP && i == 0) {
            continue;
          } else if (inst.kind == Instruction::Kind::LOAD && i == 0) {
            continue;
          }
          info.slots[root->second].blocked = true;
        } else if (part != info.parts.end()) {
          if (inst.kind == Instruction::Kind::LOAD && i == 0) {
            continue;
          } else if (inst.kind == Instruction::Kind::STORE && i == 1) {
            continue;
          }
          info.slots[part->second.slot].blocked = true;
        } else if (source != info.sources.end()) {
          info.slots[source->second].blocked = true;
        }
      }
    }
  }
}
void propagateBlockedSlots(std::vector<SroaSlot> &slots) {
  std::vector<int> pending;
  for (int i = 0; i < (int)slots.size(); i++) {
    if (slots[i].blocked) {
      pending.push_back(i);
    }
  }
  while (!pending.empty()) {
    int k = pending.back();
    pending.pop_back();
    for (auto v : slots[k].copies) {
      if (!slots[v].blocked) {
        slots[v].blocked = true;
        pending.push_back(v);
      }
    }
  }
}
void rewriteSroaInstruction(Instruction &inst, const SroaInfo &info,
                            std::vector<Instruction> &kept) {
  if (inst.kind == Instruction::Kind::ALLOCA) {
    auto it = info.roots.find(inst.result);
    if (it != info.roots.end()) {
      int id = it->second;
      const auto &slot = info.slots[id];
      if (!slot.blocked) {
        for (int i = 0; i < (int)slot.fields.size(); i++) {
          std::string name = sroaSlotName(id, i);
          std::string type = slot.fields[i];
          kept.push_back(
              Instruction{Instruction::Kind::ALLOCA, name, type, "", {}});
        }
        return;
      }
    }
  } else if (inst.kind == Instruction::Kind::GEP) {
    auto it = info.parts.find(inst.result);
    if (it != info.parts.end()) {
      int id = it->second.slot;
      if (!info.slots[id].blocked) {
        return;
      }
    }
  } else if (inst.kind == Instruction::Kind::LOAD) {
    auto part = info.parts.find(inst.operands[0]);
    if (part != info.parts.end()) {
      int id = part->second.slot;
      int index = part->second.index;
      if (!info.slots[id].blocked) {
        inst.operands[0] = sroaSlotName(id, index);
      }
    } else {
      auto source = info.sources.find(inst.result);
      if (source != info.sources.end()) {
        int id = source->second;
        const auto &slot = info.slots[id];
        if (!info.slots[id].blocked) {
          for (int i = 0; i < (int)slot.fields.size(); i++) {
            std::string addr = sroaSlotName(id, i);
            std::string value = sroaValueName(inst.result, i);
            std::string type = slot.fields[i];
            kept.push_back(
                Instruction{Instruction::Kind::LOAD, value, type, "", {addr}});
          }
          return;
        }
      }
    }
  } else if (inst.kind == Instruction::Kind::STORE) {
    auto part = info.parts.find(inst.operands[1]);
    if (part != info.parts.end()) {
      int id = part->second.slot;
      int index = part->second.index;
      if (!info.slots[id].blocked) {
        inst.operands[1] = sroaSlotName(id, index);
      }
    } else {
      auto root = info.roots.find(inst.operands[1]);
      if (root != info.roots.end()) {
        int id = root->second;
        const auto &slot = info.slots[id];
        if (!info.slots[id].blocked) {
          for (int i = 0; i < (int)slot.fields.size(); i++) {
            std::string addr = sroaSlotName(id, i);
            std::string value = sroaValueName(inst.operands[0], i);
            std::string type = slot.fields[i];
            kept.push_back(Instruction{
                Instruction::Kind::STORE, "", type, "", {value, addr}});
          }
          return;
        }
      }
    }
  }
  kept.push_back(std::move(inst));
}
bool splitAggregateSlots(Function &function,
                         const std::vector<NamedType> &types) {
  SroaInfo info = collectSroaDefinitions(function, types);
  if (info.slots.empty()) {
    return false;
  }
  checkSroaUses(function, info);
  propagateBlockedSlots(info.slots);
  bool flag = false;
  for (const auto &slot : info.slots) {
    flag |= !slot.blocked;
  }
  if (!flag) {
    return false;
  }
  for (auto &block : function.blocks) {
    std::vector<Instruction> kept;
    for (auto &inst : block.insts) {
      rewriteSroaInstruction(inst, info, kept);
    }
    block.insts = std::move(kept);
  }
  return true;
}

using PromotionSlotIds = std::unordered_map<std::string, int>;
struct PromotionSlot {
  std::string name;
  std::string type;
  std::vector<InstPos> loads;
  std::vector<InstPos> stores;
};
struct PromotionCfg {
  BlockGraph successors;
  BlockGraph predecessors;
  std::vector<int> reversePostorder;
  std::vector<int> rank;
  std::vector<int> idom;
  BlockGraph children;
  BlockGraph frontier;
};
struct SlotPhi {
  int slot;
  Instruction inst;
};
std::vector<PromotionSlot> collectPromotionSlots(const Function &function) {
  PromotionSlotIds slotIds;
  std::vector<PromotionSlot> ans;
  ScalarSlots slots = collectScalarSlots(function);
  for (const auto &inst : function.blocks.front().insts) {
    if (inst.kind == Instruction::Kind::ALLOCA) {
      auto it = slots.find(inst.result);
      if (it == slots.end()) {
        continue;
      }
      PromotionSlot tmp;
      tmp.name = inst.result;
      tmp.type = inst.type;
      slotIds[tmp.name] = (int)ans.size();
      ans.push_back(std::move(tmp));
    }
  }
  for (int b = 0; b < (int)function.blocks.size(); b++) {
    for (int i = 0; i < (int)function.blocks[b].insts.size(); i++) {
      const auto &inst = function.blocks[b].insts[i];
      if (inst.kind != Instruction::Kind::LOAD &&
          inst.kind != Instruction::Kind::STORE) {
        continue;
      }
      std::string addr =
          (inst.kind == Instruction::Kind::LOAD ? inst.operands[0]
                                                : inst.operands[1]);
      auto it = slotIds.find(addr);
      if (it == slotIds.end()) {
        continue;
      }
      auto &slot = ans[it->second];
      InstPos pos{b, i};
      if (inst.kind == Instruction::Kind::LOAD) {
        slot.loads.push_back(pos);
      } else {
        slot.stores.push_back(pos);
      }
    }
  }
  return ans;
}
void appendPostorder(int block, const BlockGraph &successors,
                     std::vector<bool> &visited, std::vector<int> &order) {
  visited[block] = true;
  for (int next : successors[block]) {
    if (!visited[next]) {
      appendPostorder(next, successors, visited, order);
    }
  }
  order.push_back(block);
}
int intersectDominators(int a, int b, const PromotionCfg &cfg) {
  while (a != b) {
    if (cfg.rank[a] > cfg.rank[b]) {
      a = cfg.idom[a];
    } else {
      b = cfg.idom[b];
    }
  }
  return a;
}
PromotionCfg buildPromotionCfg(const Function &function) {
  int sz = function.blocks.size();
  PromotionCfg cfg;
  cfg.successors = buildSuccessors(function);
  cfg.predecessors.resize(sz);
  cfg.rank.resize(sz);
  cfg.children.resize(sz);
  cfg.frontier.resize(sz);
  cfg.idom.assign(sz, -1);
  for (int b = 0; b < sz; b++) {
    for (auto nxt : cfg.successors[b]) {
      cfg.predecessors[nxt].push_back(b);
    }
  }
  std::vector<bool> visited(function.blocks.size());
  appendPostorder(0, cfg.successors, visited, cfg.reversePostorder);
  std::reverse(cfg.reversePostorder.begin(), cfg.reversePostorder.end());
  for (int i = 0; i < sz; i++) {
    cfg.rank[cfg.reversePostorder[i]] = i;
  }
  cfg.idom[0] = 0;
  bool flag = true;
  while (flag) {
    flag = false;
    for (int i = 1; i < sz; i++) {
      int res = -1, b = cfg.reversePostorder[i];
      for (auto pre : cfg.predecessors[b]) {
        if (cfg.idom[pre] != -1) {
          res = (res == -1 ? pre : intersectDominators(res, pre, cfg));
        }
      }
      if (cfg.idom[b] != res) {
        cfg.idom[b] = res;
        flag = true;
      }
    }
  }
  for (int b = 1; b < sz; b++) {
    cfg.children[cfg.idom[b]].push_back(b);
  }
  for (int b = 0; b < sz; b++) {
    if (cfg.predecessors[b].size() > 1) {
      for (auto pre : cfg.predecessors[b]) {
        int pos = pre;
        while (pos != cfg.idom[b]) {
          if (cfg.frontier[pos].empty() || cfg.frontier[pos].back() != b) {
            cfg.frontier[pos].push_back(b);
          }
          pos = cfg.idom[pos];
        }
      }
    }
  }
  return cfg;
}
bool canPromoteWithoutPhi(const PromotionSlot &slot, const PromotionCfg &cfg) {
  if (slot.stores.empty()) {
    return false;
  }
  InstPos first = slot.stores.front();
  for (const auto &store : slot.stores) {
    if (store.block != first.block) {
      return false;
    }
  }
  for (const auto &load : slot.loads) {
    if (load.block == first.block) {
      if (load.inst <= first.inst) {
        return false;
      }
    } else {
      if (slot.stores.size() > 1) {
        return false;
      }
      int b = load.block;
      while (b != first.block && b != 0) {
        b = cfg.idom[b];
      }
      if (b != first.block) {
        return false;
      }
    }
  }
  return true;
}
std::vector<bool> findSlotLiveIn(const PromotionSlot &slot,
                                 const PromotionCfg &cfg) {
  int sz = cfg.idom.size();
  std::vector<int> firstStore(sz, -1);
  std::vector<bool> useBeforeStore(sz);
  std::vector<bool> liveIn(sz);
  for (const auto &store : slot.stores) {
    if (firstStore[store.block] == -1) {
      firstStore[store.block] = store.inst;
    }
  }
  for (const auto &load : slot.loads) {
    int first = firstStore[load.block];
    if (first == -1 || load.inst < first) {
      useBeforeStore[load.block] = true;
    }
  }
  bool flag = true;
  while (flag) {
    flag = false;
    for (int i = sz - 1; i >= 0; i--) {
      int b = cfg.reversePostorder[i];
      bool liveOut = false;
      for (int suc : cfg.successors[b]) {
        liveOut |= liveIn[suc];
      }
      bool nxt = useBeforeStore[b] || (liveOut && firstStore[b] == -1);
      flag |= (liveIn[b] != nxt);
      liveIn[b] = nxt;
    }
  }
  return liveIn;
}
void placeSlotPhis(int id, const PromotionSlot &slot, const PromotionCfg &cfg,
                   std::vector<std::vector<SlotPhi>> &phis) {
  int sz = cfg.idom.size();
  std::vector<int> pending;
  std::vector<bool> visited(sz, false);
  std::vector<bool> hasPhi(sz, false);
  std::vector<bool> liveIn = findSlotLiveIn(slot, cfg);
  for (auto store : slot.stores) {
    pending.push_back(store.block);
  }
  while (!pending.empty()) {
    int b = pending.back();
    pending.pop_back();
    for (auto join : cfg.frontier[b]) {
      if (!liveIn[join] || hasPhi[join]) {
        continue;
      }
      std::string name =
          "%m2r.phi." + std::to_string(join) + "." + std::to_string(id);
      phis[join].push_back(SlotPhi{
          id, Instruction{Instruction::Kind::PHI, name, slot.type, "", {}}});
      hasPhi[join] = true;
      if (!visited[join]) {
        visited[join] = true;
        pending.push_back(join);
      }
    }
  }
}
void renamePromotedSlots(int block, Function &function, const PromotionCfg &cfg,
                         const PromotionSlotIds &slotIds,
                         std::vector<std::vector<SlotPhi>> &phis,
                         std::vector<std::vector<std::string>> &values,
                         InlineValues &replacements) {
  std::vector<int> pushed;
  for (const auto &phi : phis[block]) {
    values[phi.slot].push_back(phi.inst.result);
    pushed.push_back(phi.slot);
  }
  auto &current = function.blocks[block];
  std::vector<Instruction> kept;
  kept.reserve(current.insts.size());
  for (auto &inst : current.insts) {
    const std::string *address;
    if (inst.kind == Instruction::Kind::ALLOCA) {
      address = &inst.result;
    } else if (inst.kind == Instruction::Kind::LOAD) {
      address = &inst.operands[0];
    } else if (inst.kind == Instruction::Kind::STORE) {
      address = &inst.operands[1];
    } else {
      kept.push_back(std::move(inst));
      continue;
    }
    auto it = slotIds.find(*address);
    if (it == slotIds.end()) {
      kept.push_back(std::move(inst));
      continue;
    }
    int id = it->second;
    if (inst.kind == Instruction::Kind::STORE) {
      values[id].push_back(resolveInlineResult(inst.operands[0], replacements));
      pushed.push_back(id);
    } else if (inst.kind == Instruction::Kind::LOAD) {
      replacements[inst.result] = values[id].back();
    }
  }
  current.insts = std::move(kept);
  for (int next : cfg.successors[block]) {
    for (auto &phi : phis[next]) {
      phi.inst.operands.push_back(values[phi.slot].back());
      phi.inst.operands.push_back(current.label);
    }
  }
  for (int child : cfg.children[block]) {
    renamePromotedSlots(child, function, cfg, slotIds, phis, values,
                        replacements);
  }
  for (auto it = pushed.rbegin(); it != pushed.rend(); ++it) {
    values[*it].pop_back();
  }
}
void applyReplacements(Function &function, InlineValues &replacements) {
  for (const auto &entry : replacements) {
    resolveInlineResult(entry.first, replacements);
  }
  for (auto &block : function.blocks) {
    for (auto &inst : block.insts) {
      replaceInlineUses(inst, replacements);
    }
  }
}
std::string simplifyBinary(const Instruction &inst, int width) {
  const auto &op = inst.op;
  const auto &lhs = inst.operands[0];
  const auto &rhs = inst.operands[1];
  std::string zero = formatIntConstant(IntConstant{width, 0});
  std::string one = formatIntConstant(IntConstant{width, 1});
  if (op == "add" || op == "or") {
    if (rhs == zero) {
      return lhs;
    } else if (lhs == zero) {
      return rhs;
    }
  } else if (op == "sub") {
    if (rhs == zero) {
      return lhs;
    }
  } else if (op == "mul") {
    if (lhs == zero || rhs == zero) {
      return zero;
    } else if (lhs == one) {
      return rhs;
    } else if (rhs == one) {
      return lhs;
    }
  } else if (op == "and") {
    if (lhs == zero || rhs == zero) {
      return zero;
    }
  } else if (op == "xor") {
    if (lhs == rhs) {
      return zero;
    }
  }
  return "";
}
std::string simplifyInstruction(const Instruction &inst) {
  if (inst.kind != Instruction::Kind::BINARY &&
      inst.kind != Instruction::Kind::ICMP &&
      inst.kind != Instruction::Kind::CAST) {
    return "";
  }
  int width = integerWidth(inst.type);
  if (width == 0) {
    return "";
  }
  IntConstant folded = evaluateScalar(inst, KnownValues{});
  if (folded.width != 0) {
    return formatIntConstant(folded);
  }
  if (inst.kind == Instruction::Kind::BINARY) {
    return simplifyBinary(inst, width);
  }
  return "";
}
bool combineInstructions(Function &function) {
  InlineValues replacements;
  while (true) {
    int sz = replacements.size();
    for (const auto &block : function.blocks) {
      for (const auto &inst : block.insts) {
        if (inst.result == "") {
          continue;
        } else if (replacements.find(inst.result) != replacements.end()) {
          continue;
        }
        std::string res = simplifyInstruction(inst);
        if (res != "") {
          replacements[inst.result] = res;
        }
      }
    }
    if (replacements.size() == sz) {
      break;
    }
    applyReplacements(function, replacements);
  }
  return !replacements.empty();
}
bool promoteScalarSlots(Function &function) {
  const auto slots = collectPromotionSlots(function);
  if (slots.empty()) {
    return false;
  }
  const PromotionCfg cfg = buildPromotionCfg(function);
  PromotionSlotIds slotIds;
  std::vector<std::vector<std::string>> values(slots.size());
  std::vector<std::vector<SlotPhi>> phis(function.blocks.size());
  for (int i = 0; i < (int)slots.size(); i++) {
    const auto &slot = slots[i];
    if (!canPromoteWithoutPhi(slot, cfg)) {
      placeSlotPhis(i, slot, cfg, phis);
    }
    slotIds[slot.name] = i;
    if (slot.type == "i1") {
      values[i].push_back("false");
    } else if (slot.type == "ptr") {
      values[i].push_back("null");
    } else {
      values[i].push_back("0");
    }
  }
  InlineValues replacements;
  renamePromotedSlots(0, function, cfg, slotIds, phis, values, replacements);
  for (int b = 0; b < (int)phis.size(); b++) {
    if (phis[b].empty()) {
      continue;
    }
    auto &insts = function.blocks[b].insts;
    std::vector<Instruction> withPhis;
    withPhis.reserve(phis[b].size() + insts.size());
    for (auto &phi : phis[b]) {
      withPhis.push_back(std::move(phi.inst));
    }
    for (auto &inst : insts) {
      withPhis.push_back(std::move(inst));
    }
    insts = std::move(withPhis);
  }
  applyReplacements(function, replacements);
  return true;
}

using SccpUsers = std::unordered_map<std::string, std::vector<InstPos>>;
struct SccpState {
  Facts values;
  SccpUsers users;
  std::unordered_map<std::string, int> labelToIndex;
  std::vector<bool> executable;
  std::vector<std::unordered_set<int>> executablePreds;
  std::queue<InstPos> pending;
};
SccpState buildSccpState(const Function &function) {
  SccpState state;
  int blockCount = function.blocks.size();
  state.executable.resize(blockCount, false);
  state.executablePreds.resize(blockCount);
  for (const auto &param : function.params) {
    state.values["%" + param.name] = Fact{FactKind::Varying, IntConstant{}};
  }
  for (int b = 0; b < blockCount; b++) {
    const auto &block = function.blocks[b];
    state.labelToIndex[block.label] = b;
    for (int i = 0; i < (int)block.insts.size(); i++) {
      const auto &inst = block.insts[i];
      if (inst.result != "") {
        state.values[inst.result] = Fact{};
      }
      for (int j = 0; j < (int)inst.operands.size(); j++) {
        int st = valueStart(inst, j);
        if (st == -1) {
          continue;
        }
        std::string token = inst.operands[j].substr(st);
        if (token[0] == '%') {
          state.users[token].push_back(InstPos{b, i});
        }
      }
    }
  }
  return state;
}
void scheduleSccpBlock(const Function &function, int block, SccpState &state) {
  bool flag = state.executable[block];
  state.executable[block] = true;
  for (int i = 0; i < (int)function.blocks[block].insts.size(); i++) {
    const auto &inst = function.blocks[block].insts[i];
    if (flag && inst.kind != Instruction::Kind::PHI) {
      break;
    }
    state.pending.push(InstPos{block, i});
  }
}
void markSccpEdge(const Function &function, int from, int to,
                  SccpState &state) {
  if (!state.executablePreds[to].insert(from).second) {
    return;
  }
  scheduleSccpBlock(function, to, state);
}
void visitSccpBranch(const Function &function, int block, SccpState &state) {
  const auto &inst = function.blocks[block].insts.back();
  if (inst.operands.size() == 1) {
    int to = state.labelToIndex.at(inst.operands[0]);
    markSccpEdge(function, block, to, state);
  } else {
    Fact cond = readFact(inst.operands[0], 1, state.values);
    if (cond.kind == FactKind::Pending) {
      return;
    } else if (cond.kind == FactKind::Constant) {
      int idx = cond.constant.bits ? 1 : 2;
      int to = state.labelToIndex.at(inst.operands[idx]);
      markSccpEdge(function, block, to, state);
    } else if (cond.kind == FactKind::Varying) {
      int l = state.labelToIndex.at(inst.operands[1]);
      int r = state.labelToIndex.at(inst.operands[2]);
      markSccpEdge(function, block, l, state);
      markSccpEdge(function, block, r, state);
    }
  }
}
Fact evaluateSccpPhi(const Instruction &inst, int block,
                     const SccpState &state) {
  int width = integerWidth(inst.type);
  if (width == 0) {
    return Fact{FactKind::Varying};
  }
  Fact ans{};
  const auto &preds = state.executablePreds[block];
  for (int i = 0; i < (int)inst.operands.size(); i += 2) {
    int from = state.labelToIndex.at(inst.operands[i + 1]);
    if (preds.find(from) == preds.end()) {
      continue;
    }
    Fact input = readFact(inst.operands[i], width, state.values);
    ans = mergeFacts(ans, input);
  }
  return ans;
}
void updateSccpValue(const std::string &name, Fact candidate,
                     SccpState &state) {
  Fact &old = state.values.at(name);
  Fact next = mergeFacts(old, candidate);
  if (sameFact(old, next)) {
    return;
  }
  old = next;
  auto it = state.users.find(name);
  if (it == state.users.end()) {
    return;
  }
  for (const auto &pos : it->second) {
    if (state.executable[pos.block]) {
      state.pending.push(pos);
    }
  }
}
void solveSccp(const Function &function, SccpState &state) {
  scheduleSccpBlock(function, 0, state);
  while (!state.pending.empty()) {
    InstPos pos = state.pending.front();
    state.pending.pop();
    const auto &inst = function.blocks[pos.block].insts[pos.inst];
    if (inst.kind == Instruction::Kind::BR) {
      visitSccpBranch(function, pos.block, state);
      continue;
    } else if (inst.result == "") {
      continue;
    }
    Fact cur;
    if (inst.kind == Instruction::Kind::PHI) {
      cur = evaluateSccpPhi(inst, pos.block, state);
    } else {
      cur = evaluateScalar(inst, state.values);
    }
    updateSccpValue(inst.result, cur, state);
  }
}
bool runSccp(Function &function) {
  SccpState state = buildSccpState(function);
  solveSccp(function, state);
  bool flag = false;
  for (int b = 0; b < (int)function.blocks.size(); b++) {
    if (!state.executable[b]) {
      continue;
    }
    for (auto &inst : function.blocks[b].insts) {
      if (inst.result != "" &&
          state.values.at(inst.result).kind == FactKind::Constant) {
        flag = true;
      }
      replaceKnownUses(inst, state.values);
    }
    auto &last = function.blocks[b].insts.back();
    int sz = last.operands.size();
    foldBranch(last);
    flag |= (sz != last.operands.size());
  }
  return flag;
}

} // namespace

void optimizeModule(Module &module) {
  for (Function &function : module.getFunctions()) {
    if (!function.isDeclaration) {
      propagateConstants(function);
      eliminateDeadCode(function);
      if (eliminateSelfTailRecursion(function)) {
        eliminateDeadCode(function);
      }
    }
  }
  const InlineCandidates candidates = collectInlineCandidates(module);
  for (Function &function : module.getFunctions()) {
    if (function.isDeclaration) {
      continue;
    }
    if (inlineCallsInFunction(function, candidates)) {
      eliminateDeadCode(function);
    }
  }
  for (Function &function : module.getFunctions()) {
    if (function.isDeclaration) {
      continue;
    }
    bool split = splitAggregateSlots(function, module.getTypes());
    bool promoted = promoteScalarSlots(function);
    bool combined = combineInstructions(function);
    bool propagated = runSccp(function);
    if (split || promoted || combined || propagated) {
      eliminateDeadCode(function);
    }
  }
}

} // namespace rx::ir
