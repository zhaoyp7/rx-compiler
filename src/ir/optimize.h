#pragma once
#include "ir/ir.h"

namespace rx::ir {

class Module;

void optimizeModule(Module &module);

} // namespace rx::ir