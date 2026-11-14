#include "codegen/abi.h"
#include "codegen/type.h"

namespace rx::codegen {
ABITypeKind classifyABIType(CgTypeId type, const CgTypeArena &arena) {
  if (!arena.isValid(type)) {
    return ABITypeKind::Invalid;
  }
  const CgType &info = arena.get(type);
  if (info.kind == CgTypeKind::Void) {
    return ABITypeKind::Void;
  } else if (info.kind == CgTypeKind::Pointer) {
    return ABITypeKind::Scalar;
  } else if (info.kind == CgTypeKind::Integer) {
    if (info.bitWidth == 1 || info.bitWidth == 8 || info.bitWidth == 32) {
      return ABITypeKind::Scalar;
    }
  } else if (info.kind == CgTypeKind::Array ||
             info.kind == CgTypeKind::Struct) {
    return ABITypeKind::Aggregate;
  }
  return ABITypeKind::Invalid;
}
ArgLocation locateArgument(int wordIndex) {
  static constexpr PhysReg argRegs[8] = {PhysReg::A0, PhysReg::A1, PhysReg::A2,
                                         PhysReg::A3, PhysReg::A4, PhysReg::A5,
                                         PhysReg::A6, PhysReg::A7};
  ArgLocation location;
  if (wordIndex < 8) {
    location.kind = ArgLocationKind::Register;
    location.reg = argRegs[wordIndex];
  } else {
    location.kind = ArgLocationKind::Stack;
    location.stackOffset = (wordIndex - 8) * 4;
  }
  return location;
}
bool computeFunctionABI(CgTypeId returnType,
                        const std::vector<CgTypeId> &paramTypes,
                        const CgTypeArena &arena, bool isExternal,
                        FunctionABI &out) {
  FunctionABI res;
  ABITypeKind returnClass = classifyABIType(returnType, arena);
  int nextWord = 0;
  if (returnClass == ABITypeKind::Invalid) {
    return false;
  } else if (isExternal && returnClass == ABITypeKind::Aggregate) {
    return false;
  }
  res.returnType = returnType;
  if (returnClass == ABITypeKind::Void) {
    res.returnKind = ReturnKind::Void;
  } else if (returnClass == ABITypeKind::Scalar) {
    res.returnKind = ReturnKind::Scalar;
  } else if (returnClass == ABITypeKind::Aggregate) {
    res.returnKind = ReturnKind::Indirect;
    res.hiddenReturn = locateArgument(nextWord);
    nextWord++;
  }
  for (CgTypeId param : paramTypes) {
    ABITypeKind paramClass = classifyABIType(param, arena);
    if (paramClass == ABITypeKind::Invalid || paramClass == ABITypeKind::Void) {
      return false;
    } else if (isExternal && paramClass == ABITypeKind::Aggregate) {
      return false;
    }
    ABIArgument argument;
    argument.type = param;
    argument.indirect = (paramClass == ABITypeKind::Aggregate);
    argument.location = locateArgument(nextWord);
    res.arguments.push_back(argument);
    nextWord++;
  }
  res.stackArgBytes = (nextWord > 8 ? (nextWord - 8) * 4 : 0);
  out = res;
  return true;
}
const std::vector<PhysReg> &callerSavedRegisters() {
  static const std::vector<PhysReg> registers = {
      PhysReg::Ra, PhysReg::A0, PhysReg::A1, PhysReg::A2,
      PhysReg::A3, PhysReg::A4, PhysReg::A5, PhysReg::A6,
      PhysReg::A7, PhysReg::T0, PhysReg::T1, PhysReg::T2,
      PhysReg::T3, PhysReg::T4, PhysReg::T5, PhysReg::T6};
  return registers;
}
const char *registerName(PhysReg reg) {
  static constexpr const char *names[32] = {
      "zero", "ra", "sp", "gp", "tp",  "t0",  "t1", "t2", "s0", "s1", "a0",
      "a1",   "a2", "a3", "a4", "a5",  "a6",  "a7", "s2", "s3", "s4", "s5",
      "s6",   "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};
  int idx = (int)reg;
  return ((idx >= 0 && idx < 32) ? names[idx] : "invalid");
}
} // namespace rx::codegen