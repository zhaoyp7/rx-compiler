#pragma once
#include "codegen/type.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace rx::ir {
class Module;
}

namespace rx::codegen {

struct CgLayout {
  std::uint32_t size = 0;
  std::uint32_t align = 1;
  std::vector<std::uint32_t> fieldOffsets;
};
struct NamedStructInfo {
  CgTypeId type = InvalidCgType;
  std::vector<CgTypeId> fields;
};

class LayoutComputer {
public:
  LayoutComputer(CgTypeArena &arena, TypeParser &parser);
  bool loadNamedTypes(const ir::Module &module);
  bool getLayout(CgTypeId type, CgLayout &out);
  const NamedStructInfo *findStruct(std::string name) const;

private:
  enum class State { Visiting, Done };
  bool compute(CgTypeId type, CgLayout &out);
  bool computeArray(const CgType &type, CgLayout &out);
  bool computeStruct(const CgType &type, CgLayout &out);
  bool alignUp(std::uint64_t value, std::uint32_t align,
               std::uint32_t &out) const;

  CgTypeArena &arena;
  TypeParser &parser;
  std::unordered_map<std::string, NamedStructInfo> structs;
  std::unordered_map<CgTypeId, State> states;
  std::unordered_map<CgTypeId, CgLayout> layouts;
};

} // namespace rx::codegen
