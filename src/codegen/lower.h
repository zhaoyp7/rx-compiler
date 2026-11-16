#pragma once

#include "codegen/layout.h"
#include "codegen/mir.h"
#include "codegen/operand.h"
#include "ir/ir.h"

namespace rx::codegen {

class MirLowerer {
public:
  MirLowerer(CgTypeArena &arena, TypeParser &parser, LayoutComputer &layouts);
  bool lower(const ir::Module &module, MModule &out);

private:
  struct FunctionContext {
    MFunction &function;
    FunctionValueTypes valueTypes;
    std::unordered_map<std::string, VReg> valueRegs;
    std::unordered_map<std::string, FrameIndex> valueObjects;
    std::unordered_map<std::string, int> blockIndices;
  };

  bool isWordType(CgTypeId type, const CgTypeArena &arena);
  bool collectSignatures(const ir::Module &module);
  bool lowerFunction(const ir::Function &source, MFunction &out);
  bool lowerInstruction(const ir::Instruction &instruction,
                        FunctionContext &context, MBasicBlock &block);
  bool lowerBinary(const ir::Instruction &instruction, FunctionContext &context,
                   MBasicBlock &block);
  bool lowerCompare(const ir::Instruction &instruction,
                    FunctionContext &context, MBasicBlock &block);
  bool lowerCast(const ir::Instruction &instruction, FunctionContext &context,
                 MBasicBlock &block);
  bool lowerGep(const ir::Instruction &instruction, FunctionContext &context,
                MBasicBlock &block);
  bool lowerCall(const ir::Instruction &instruction, FunctionContext &context,
                 MBasicBlock &block);
  void materialize(const DecodedOperand &operand, FunctionContext &context,
                   MBasicBlock &block, VReg &out);
  bool registerValue(const std::string &name, CgTypeId type,
                     FunctionContext &context);
  void appendFrameAddress(VReg destination, FrameIndex object,
                          MBasicBlock &block);
  bool appendAggregateCopy(VReg destination, VReg source, CgTypeId type,
                           FunctionContext &context, MBasicBlock &block);

  CgTypeArena &arena;
  TypeParser &parser;
  LayoutComputer &layouts;
  OperandDecoder decoder;
  std::unordered_map<std::string, FunctionABI> signatures;
};

} // namespace rx::codegen
