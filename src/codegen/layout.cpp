#include "codegen/layout.h"
#include "codegen/type.h"
#include "ir/ir.h"

namespace rx::codegen {

LayoutComputer::LayoutComputer(CgTypeArena &arena, TypeParser &parser)
    : arena(arena), parser(parser) {}
bool LayoutComputer::loadNamedTypes(const ir::Module &module) {
  structs.clear();
  states.clear();
  layouts.clear();
  for (auto type : module.getTypes()) {
    auto it = structs.find(type.name);
    if (it != structs.end()) {
      return false;
    }
    NamedStructInfo info;
    info.type = arena.getStruct(type.name);
    if (info.type == InvalidCgType) {
      return false;
    }
    structs[type.name] = info;
  }
  for (auto type : module.getTypes()) {
    auto &info = structs[type.name];
    for (auto field : type.fields) {
      auto res = parser.parse(field);
      if (!res.ok) {
        return false;
      }
      info.fields.push_back(res.type);
    }
  }
  for (auto it : structs) {
    auto &info = it.second;
    CgLayout out;
    if (!getLayout(info.type, out)) {
      return false;
    }
  }
  return true;
}
bool LayoutComputer::getLayout(CgTypeId type, CgLayout &out) {
  if (!arena.isValid(type)) {
    return false;
  }
  auto it = states.find(type);
  if (it == states.end()) {
    states[type] = State::Visiting;
    if (compute(type, out)) {
      states[type] = State::Done;
      layouts[type] = out;
      return true;
    } else {
      return false;
    }
  } else if (it->second == State::Done) {
    out = layouts[type];
    return true;
  } else {
    return false;
  }
}
const NamedStructInfo *LayoutComputer::findStruct(std::string name) const {
  auto it = structs.find(name);
  if (it == structs.end()) {
    return nullptr;
  }
  return &(it->second);
}
bool LayoutComputer::compute(CgTypeId type, CgLayout &out) {
  CgType cgtype = arena.get(type);
  if (cgtype.kind == CgTypeKind::Integer && cgtype.bitWidth == 1) {
    out.size = out.align = 1;
    out.fieldOffsets.clear();
  } else if (cgtype.kind == CgTypeKind::Integer && cgtype.bitWidth == 8) {
    out.size = out.align = 1;
    out.fieldOffsets.clear();
  } else if (cgtype.kind == CgTypeKind::Integer && cgtype.bitWidth == 32) {
    out.size = out.align = 4;
    out.fieldOffsets.clear();
  } else if (cgtype.kind == CgTypeKind::Pointer) {
    out.size = out.align = 4;
    out.fieldOffsets.clear();
  } else if (cgtype.kind == CgTypeKind::Struct) {
    return computeStruct(cgtype, out);
  } else if (cgtype.kind == CgTypeKind::Array) {
    return computeArray(cgtype, out);
  } else {
    return false;
  }
  return true;
}
bool LayoutComputer::computeArray(const CgType &type, CgLayout &out) {
  CgLayout elementLayout;
  if (!getLayout(type.elementType, elementLayout)) {
    return false;
  }
  out.align = elementLayout.align;
  out.size = type.length * elementLayout.size;
  out.fieldOffsets.clear();
  return true;
}
bool LayoutComputer::computeStruct(const CgType &type, CgLayout &out) {
  const NamedStructInfo *info = findStruct(type.name);
  if (info == nullptr) {
    return false;
  }
  std::uint32_t offset = 0, align = 1;
  out.fieldOffsets.clear();
  for (auto field : info->fields) {
    CgLayout layout;
    if (!getLayout(field, layout)) {
      return false;
    }
    alignUp(offset, layout.align, offset);
    out.fieldOffsets.push_back(offset);
    offset += layout.size;
    align = std::max(align, layout.align);
  }
  alignUp(offset, align, offset);
  out.size = offset;
  out.align = align;
  return true;
}
bool LayoutComputer::alignUp(std::uint64_t value, std::uint32_t align,
                             std::uint32_t &out) const {
  if (align == 0) {
    return false;
  }
  std::uint32_t tmp = align;
  while (tmp) {
    if ((tmp & 1) && tmp != 1) {
      return false;
    }
    tmp >>= 1;
  }
  value = (value + align - 1) / align * align;
  out = value;
  return true;
}

} // namespace rx::codegen