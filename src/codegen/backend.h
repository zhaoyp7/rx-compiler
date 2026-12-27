#pragma once

#include "codegen/mir.h"
#include "codegen/regalloc.h"

namespace rx::ir {
class Module;
}

namespace rx::codegen {

struct SavedRegister {
  PhysReg reg = PhysReg::Invalid;
  int offset = 0;
};
struct FrameLayout {
  std::vector<int> objectOffsets;
  std::vector<int> spillOffsets;
  std::vector<SavedRegister> savedRegisters;
  int outgoingBytes = 0;
  int raOffset = -1;
  int frameSize = 0;
};

void computeFrame(const MFunction &function,
                  const RegisterAllocation &allocation, FrameLayout &out);
bool generateAssembly(const ir::Module &module, std::ostream &out,
                      AllocationMode mode = AllocationMode::LinearScan);
int alignTo(int value, int align);

class AssemblyEmitter {
public:
  explicit AssemblyEmitter(std::ostream &out,
                           AllocationMode mode = AllocationMode::LinearScan);
  bool emit(const MModule &module);

private:
  struct RegisterMove {
    PhysReg destination;
    PhysReg source;
  };
  
  void loadVReg(const FrameLayout &frame, VReg value, PhysReg destination);
  void storeVReg(const FrameLayout &frame, VReg value, PhysReg source);
  PhysReg readVReg(const FrameLayout &frame, VReg value, PhysReg scratch);
  PhysReg resultReg(VReg value, PhysReg scratch) const;
  void emitCopy(const FrameLayout &frame, VReg dest, VReg sour);
  bool emitFunction(const MFunction &function, int functionIndex);
  bool emitInstruction(const MFunction &function, const FrameLayout &frame,
                       const MInstruction &instruction, int functionIndex);
  void emitLoadWord(PhysReg destination, int offset);
  void emitLoadImm(PhysReg destination, std::uint32_t bits);
  void emitStoreWord(PhysReg source, int offset);
  void emitFrameAddress(PhysReg destination, int offset);
  void emitAdjustStack(int amount);
  void saveIncomingArgument(const FrameLayout &frame,
                            const ArgLocation &location, VReg destination);
  std::string blockLabel(int funcIdx, int blockIdx) const;
  std::string returnLabel(int funcIdx) const;
  void emitRegisterMoves(std::vector<RegisterMove> moves);
  void receiveArguments(const MFunction &function, const FrameLayout &frame);
  void prepareCallArguments(const FrameLayout &frame, const CallInfo &call);

  AllocationMode mode;
  RegisterAllocation allocation;
  int branchCounter = 0;
  std::ostream &out;
};

} // namespace rx::codegen
