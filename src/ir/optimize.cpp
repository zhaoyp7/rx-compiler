#include "ir/optimize.h"
#include "ir/ir.h"
#include <string>
#include <unordered_map>
#include <unordered_set>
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
      if (width) {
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

struct InstructionPosition {
  int block;
  int inst;
};
std::vector<std::vector<int>> buildSuccessors(const Function &function) {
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
std::vector<bool>
findReachableBlocks(const std::vector<std::vector<int>> &successors) {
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
  std::vector<std::vector<int>> successors = buildSuccessors(function);
  std::vector<std::vector<int>> predecessors(blockCount);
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
void removeUnreachableBlocks(Function &function) {
  auto successors = buildSuccessors(function);
  auto reachable = findReachableBlocks(successors);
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
  std::unordered_map<std::string, InstructionPosition> definitions;
  std::vector<std::vector<bool>> live(function.blocks.size());
  std::vector<InstructionPosition> pending;
  for (int b = 0; b < (int)function.blocks.size(); b++) {
    for (int i = 0; i < (int)function.blocks[b].insts.size(); i++) {
      live[b].push_back(false);
      const auto &inst = function.blocks[b].insts[i];
      if (inst.result != "") {
        definitions[inst.result] = InstructionPosition{b, i};
      }
      if (isDceRoot(inst, slots)) {
        live[b][i] = true;
        pending.push_back(InstructionPosition{b, i});
      }
    }
  }
  while (!pending.empty()) {
    InstructionPosition pos = pending.back();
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
using InlineCandidates = std::unordered_map<std::string, const Function *>;
bool isInlineCandidate(const Function &function) {
  const int limit = 32;
  if (function.isDeclaration || function.blocks.size() != 1) {
    return false;
  }
  const auto &insts = function.blocks.front().insts;
  if (insts.back().kind != Instruction::Kind::RET || insts.size() - 1 > limit) {
    return false;
  }
  if (integerWidth(function.returnType) == 0 && function.returnType != "void") {
    return false;
  }
  for (const auto &param : function.params) {
    if (integerWidth(param.type) == 0 && param.type != "ptr") {
      return false;
    }
  }
  std::vector<std::string> allocas;
  for (const auto &inst : insts) {
    if ((inst.kind == Instruction::Kind::LOAD || inst.kind == Instruction::Kind::STORE) && integerWidth(inst.type) == 0 && inst.type != "ptr") {
      return false;
    } else if (inst.kind == Instruction::Kind::CALL) {
      return false;
    } else if (inst.kind == Instruction::Kind::ALLOCA) {
      allocas.push_back(inst.result);
    }
  }
  if (!allocas.empty()) {
    ScalarSlots slots = collectScalarSlots(function);
    for (const auto &name : allocas) {
      if (slots.find(name) == slots.end()) {
        return false;
      }
    }
  }
  return true;
}
InlineCandidates collectInlineCandidates(const Module &module) {
  InlineCandidates candidates;
  for (const auto &function : module.getFunctions()) {
    if (isInlineCandidate(function)) {
      candidates[function.name] = &function;
    }
  }
  return candidates;
}
void replaceInlineUses(Instruction &inst, const InlineValues &values) {
  for (int i = 0; i < (int) inst.operands.size(); i++) {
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
std::string resolveInlineResult(std::string value, InlineValues &returnedValues) {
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
void cloneInlineCall(const Instruction &call, const Function &callee, int site,std::vector<Instruction> &insts,std::vector<Instruction> &allocas,InlineValues &returnedValues) {
  int nextDef = 0;
  InlineValues values;
  for (int i = 0; i < (int) callee.params.size(); i++) {
    int st = valueStart(call ,i);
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
      clone.result = "%inl." + std::to_string(site) + '.' + std::to_string(nextDef++);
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
bool inlineCallsInFunction(Function &caller, const InlineCandidates &candidates) {
  int site = 0;
  int addedInstructions = 0;
  InlineValues returnedValues;
  std::vector<Instruction> allocas;
  for (int b = 0; b < (int) caller.blocks.size(); b++) {
    std::vector<Instruction> kept;
    for (auto &inst : caller.blocks[b].insts) {
      if (inst.kind != Instruction::Kind::CALL) {
        kept.push_back(std::move(inst));
        continue;
      }
      auto it = candidates.find(inst.op);
      if (it == candidates.end()) {
        kept.push_back(std::move(inst));
        continue;
      }
      const Function &callee = *it->second;
      int bodySize = (int) callee.blocks.front().insts.size() - 1;
      int growth = (bodySize > 1 ? bodySize - 1 : 0);
      if (addedInstructions + growth > 128) {
        kept.push_back(std::move(inst));
        continue;
      }
      cloneInlineCall(inst, callee, site, kept, allocas, returnedValues);
      addedInstructions += growth;
      site++;
    }
    caller.blocks[b].insts = std::move(kept);
  }
  if (site == 0) {
    return false;
  }
  if (!allocas.empty()) {
    auto &entry = caller.blocks.front();
    for (auto &inst : entry.insts) {
      allocas.push_back(std::move(inst));
    }
    entry.insts = std::move(allocas);
  }
  for (const auto &entry : returnedValues) {
    resolveInlineResult(entry.first, returnedValues);
  }
  for (auto &block : caller.blocks) {
    for (auto &inst : block.insts) {
      replaceInlineUses(inst, returnedValues);
    }
  }
  return true;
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
}

} // namespace rx::ir
