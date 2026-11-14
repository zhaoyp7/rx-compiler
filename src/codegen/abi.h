#pragma once

#include "codegen/type.h"

namespace rx::codegen {

// clang-format off
enum class PhysReg {
  Invalid = -1,
  Zero = 0, Ra, Sp, Gp, Tp,
  T0, T1, T2, S0, S1,
  A0, A1, A2, A3, A4, A5, A6, A7,
  S2, S3, S4, S5, S6, S7, S8, S9, S10, S11,
  T3, T4, T5, T6
};
enum class ABITypeKind { Invalid, Void, Scalar, Aggregate };
enum class ReturnKind { Void, Scalar, Indirect };
enum class ArgLocationKind { Register, Stack };
// clang-format on

struct ArgLocation {
  ArgLocationKind kind = ArgLocationKind::Register;
  PhysReg reg = PhysReg::Invalid;
  int stackOffset = 0;
};
struct ABIArgument {
  CgTypeId type = InvalidCgType;
  bool indirect = false;
  ArgLocation location;
};
struct FunctionABI {
  CgTypeId returnType = InvalidCgType;
  ReturnKind returnKind = ReturnKind::Void;
  ArgLocation hiddenReturn;
  std::vector<ABIArgument> arguments;
  int stackArgBytes = 0;
};

ABITypeKind classifyABIType(CgTypeId type, const CgTypeArena &arena);
ArgLocation locateArgument(int wordIndex);
bool computeFunctionABI(CgTypeId returnType,
                        const std::vector<CgTypeId> &paramTypes,
                        const CgTypeArena &arena, bool isExternal,
                        FunctionABI &out);
const std::vector<PhysReg> &callerSavedRegisters();
const char *registerName(PhysReg reg);
} // namespace rx::codegen
