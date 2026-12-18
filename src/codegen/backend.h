#pragma once

#include "codegen/mir.h"

namespace rx::ir {
class Module;
}

namespace rx::codegen {

struct FrameLayout {
  std::vector<int> objectOffsets;
  std::vector<int> spillOffsets;
  int outgoingBytes = 0;
  int raOffset = -1;
  int frameSize = 0;
};

void computeFrame(const MFunction &function, FrameLayout &out);
bool generateAssembly(const ir::Module &module, std::ostream &out);
int alignTo(int value, int align);

class AssemblyEmitter {
public:
  explicit AssemblyEmitter(std::ostream &out);
  bool emit(const MModule &module);

private:
  void loadVReg(const FrameLayout &frame, VReg value, PhysReg destination);
  void storeVReg(const FrameLayout &frame, VReg value, PhysReg source);
  bool emitFunction(const MFunction &function, int functionIndex);
  bool emitInstruction(const MFunction &function, const FrameLayout &frame,
                       const MInstruction &instruction, int functionIndex);
  void emitLoadWord(PhysReg destination, int offset);
  void emitStoreWord(PhysReg source, int offset);
  void emitFrameAddress(PhysReg destination, int offset);
  void emitAdjustStack(int amount);
  void saveIncomingArgument(const FrameLayout &frame,
                            const ArgLocation &location, VReg destination);
  std::string blockLabel(int funcIdx, int blockIdx) const;
  std::string returnLabel(int funcIdx) const;

  int branchCounter = 0;
  std::ostream &out;
};

} // namespace rx::codegen
