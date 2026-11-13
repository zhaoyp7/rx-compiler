#pragma once
#include "codegen/type.h"
#include <cstdint>
#include <string>
#include <unordered_map>

namespace rx::codegen {

using FunctionValueTypes = std::unordered_map<std::string, CgTypeId>;
enum class OperandKind { ValueRef, Integer, Null };

struct DecodedOperand {
  CgTypeId type = InvalidCgType;
  OperandKind kind = OperandKind::Integer;
  std::string name;
  std::uint32_t bits = 0;
};
struct OperandResult {
  bool ok = false;
  DecodedOperand value;
};

class OperandDecoder {
public:
  OperandDecoder(CgTypeArena &arena, TypeParser &parser);
  OperandResult decodeValue(std::string text, CgTypeId expected,
                            const FunctionValueTypes &values) const;
  OperandResult decodeTyped(std::string text, const FunctionValueTypes &values);

private:
  bool parseInteger(std::string text, std::uint32_t width,
                    std::uint32_t &bits) const;
  static void trimBounds(std::string text, int &begin, int &end);
  CgTypeArena &arena;
  TypeParser &parser;
};

} // namespace rx::codegen
