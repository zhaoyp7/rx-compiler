#include "codegen/operand.h"
#include "codegen/type.h"
#include <cctype>

namespace rx::codegen {

OperandDecoder::OperandDecoder(CgTypeArena &arena, TypeParser &parser)
    : arena(arena), parser(parser) {}
OperandResult
OperandDecoder::decodeValue(std::string text, CgTypeId expected,
                            const FunctionValueTypes &values) const {
  if (expected == InvalidCgType || expected == arena.getVoid()) {
    return OperandResult{false};
  }
  int begin = 0, end = text.size();
  trimBounds(text, begin, end);
  std::string token = text.substr(begin, end - begin);
  if (token == "") {
    return OperandResult{false};
  }
  if (!arena.isValid(expected)) {
    return OperandResult{false};
  }
  CgType type = arena.get(expected);
  if (type.kind == CgTypeKind::Void) {
    return OperandResult{false};
  }
  OperandResult res;
  res.value.type = expected;
  if (token[0] == '%') {
    auto it = values.find(token);
    if (it == values.end() || it->second != expected) {
      return OperandResult{false};
    }
    res.value.kind = OperandKind::ValueRef;
    res.value.name = token;
    res.ok = true;
  } else if (token == "true" || token == "false") {
    if (type.kind != CgTypeKind::Integer || type.bitWidth != 1) {
      return OperandResult{false};
    }
    res.value.kind = OperandKind::Integer;
    res.value.bits = (token == "true" ? 1 : 0);
    res.ok = true;
  } else if (token == "null") {
    if (type.kind != CgTypeKind::Pointer) {
      return OperandResult{false};
    }
    res.value.kind = OperandKind::Null;
    res.ok = true;
  } else {
    if (type.kind != CgTypeKind::Integer) {
      return OperandResult{false};
    }
    std::uint32_t bits = 0;
    if (!parseInteger(token, type.bitWidth, bits)) {
      return OperandResult{false};
    }
    res.value.kind = OperandKind::Integer;
    res.value.bits = bits;
    res.ok = true;
  }
  return res;
}
OperandResult OperandDecoder::decodeTyped(std::string text,
                                          const FunctionValueTypes &values) {
  TypeParseResult parse = parser.parsePrefix(text);
  int pos = parse.next;
  if (!parse.ok || pos >= text.size() || !std::isspace(text[pos])) {
    return OperandResult{false};
  }
  while (pos < text.size() && std::isspace(text[pos])) {
    pos++;
  }
  OperandResult res = decodeValue(text.substr(pos), parse.type, values);
  if (!res.ok) {
    return OperandResult{false};
  }
  return res;
}
bool OperandDecoder::parseInteger(std::string text, std::uint32_t width,
                                  std::uint32_t &bits) const {
  int pos = 0;
  bool neg = false;
  if (width != 1 && width != 8 && width != 32) {
    return false;
  } else if (text == "") {
    return false;
  }
  if (text[pos] == '-') {
    pos++;
    neg = true;
  }
  if (pos == text.size()) {
    return false;
  }
  std::uint64_t value = 0;
  while (pos < text.size()) {
    if (text[pos] < '0' || text[pos] > '9') {
      return false;
    }
    value = value * 10 + text[pos++] - '0';
  }
  std::uint64_t modulus = (std::uint64_t)1 << width;
  std::uint64_t mask = modulus - 1;
  std::uint64_t ans = (neg ? modulus - value : value);
  ans &= mask;
  bits = ans;
  return true;
}
void OperandDecoder::trimBounds(std::string text, int &begin, int &end) {
  while (begin < end && std::isspace(text[begin])) {
    begin++;
  }
  while (begin < end && std::isspace(text[end - 1])) {
    end--;
  }
}

} // namespace rx::codegen