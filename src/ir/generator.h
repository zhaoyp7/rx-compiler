#pragma once

#include <iosfwd>

namespace rx {

struct Crate;
class SemanticAnalyzer;
namespace ir {
class Module;
}

class IrGenerator {
public:
  IrGenerator(const Crate &crate, const SemanticAnalyzer &analyzer);

  bool generate(std::ostream &out);
  bool buildModule(ir::Module &module);

private:
  const Crate &crate;
  const SemanticAnalyzer &analyzer;
};

} // namespace rx
