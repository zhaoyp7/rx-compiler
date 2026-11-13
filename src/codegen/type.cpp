#include "codegen/type.h"
#include <cctype>

namespace rx::codegen {
bool CgType::operator==(const CgType &other) const {
  if (kind != other.kind) {
    return false;
  }
  if (kind == CgTypeKind::Array) {
    return (elementType == other.elementType && length == other.length);
  } else if (kind == CgTypeKind::Integer) {
    return (bitWidth == other.bitWidth);
  } else if (kind == CgTypeKind::Struct) {
    return (name == other.name);
  } else {
    return true;
  }
}
CgTypeArena::CgTypeArena() {
  types.push_back(CgType());
  getVoid();
  getInteger(1);
  getInteger(8);
  getInteger(32);
  getPointer();
}
CgTypeId CgTypeArena::getVoid() {
  CgType tmp = CgType{CgTypeKind::Void};
  return intern(tmp);
}
CgTypeId CgTypeArena::getInteger(int width) {
  if (width != 1 && width != 8 && width != 32) {
    return InvalidCgType;
  }
  CgType tmp = CgType{CgTypeKind::Integer, width};
  return intern(tmp);
}
CgTypeId CgTypeArena::getPointer() {
  CgType tmp = CgType{CgTypeKind::Pointer};
  return intern(tmp);
}
CgTypeId CgTypeArena::getArray(CgTypeId element, int count) {
  if (!isValid(element) || element == getVoid()) {
    return InvalidCgType;
  }
  CgType tmp = CgType{CgTypeKind::Array, 0, element, count};
  return intern(tmp);
}
CgTypeId CgTypeArena::getStruct(const std::string &name) {
  if (name == "" || name == "%" || name[0] != '%') {
    return InvalidCgType;
  }
  CgType tmp = CgType{CgTypeKind::Struct, 0, InvalidCgType, 0, name};
  return intern(tmp);
}
bool CgTypeArena::isValid(CgTypeId id) const {
  return (id > InvalidCgType && id < (int) types.size());
}
const CgType &CgTypeArena::get(CgTypeId id) const {
  return types[id];
}
CgTypeId CgTypeArena::intern(const CgType &type) {
  for (int i = 1; i < (int) types.size(); i++) {
    if (type == types[i]) {
      return i;
    }
  }
  types.push_back(type);
  return (int) types.size() - 1;
}
TypeParser::TypeParser(CgTypeArena &arena) : arena(arena) {}
TypeParseResult TypeParser::parse(std::string text) {
  TypeParseResult res = parsePrefix(text, 0);
  if (!res.ok) {
    return res;
  }
  int pos = res.next;
  while (pos < text.size() && std::isspace(text[pos])) {
    pos++;
  }
  if (pos != text.size()) {
    return TypeParseResult{false};
  }
  return res;
}
TypeParseResult TypeParser::parsePrefix(std::string text, int start) {
  Cursor cursor = Cursor{text, start};
  CgTypeId type = InvalidCgType;
  TypeParseResult res;
  if (start >= text.size()) {
    return TypeParseResult{false};
  }
  if (parseType(cursor, type)) {
    res = TypeParseResult{true, type, cursor.pos};
  }
  return res;
}
bool TypeParser::parseType(Cursor &cursor, CgTypeId &out) {
  int &pos = cursor.pos;
  std::string &text = cursor.text;

  skipSpaces(cursor);
  if (pos == text.size()) {
    return fail();
  }
  if (text[pos] == '[') {
    return parseArray(cursor, out);
  } else if (text[pos] == '%') {
    return parseNamed(cursor, out);
  } else {
    return parseScalar(cursor, out);
  }
}
bool TypeParser::parseScalar(Cursor &cursor, CgTypeId &out) {
  int &pos = cursor.pos;
  std::string &text = cursor.text;

  int st = pos;
  std::string token;
  while (pos < text.size() && !std::isspace(text[pos]) && text[pos] != ']') {
    token += text[pos++];
  }
  if (token == "void") {
    out = arena.getVoid();
    return true;
  } else if (token == "i1") {
    out = arena.getInteger(1);
    return true;
  } else if (token == "i8") {
    out = arena.getInteger(8);
    return true;
  } else if (token == "i32") {
    out = arena.getInteger(32);
    return true;
  } else if (token == "ptr") {
    out = arena.getPointer();
    return true;
  } else {
    pos = st;
    return fail();
  }
}
bool TypeParser::parseArray(Cursor &cursor, CgTypeId &out) {
  int &pos = cursor.pos;
  std::string &text = cursor.text;

  uint32_t count = 0;
  CgTypeId element = InvalidCgType;
  if (text[pos] != '[') {
    return fail();
  }
  pos++;
  skipSpaces(cursor);
  if (!readCount(cursor, count)) {
    return fail();
  }
  skipSpaces(cursor);
  if (text[pos] != 'x') {
    return fail();
  }
  pos++;
  skipSpaces(cursor);
  if (!parseType(cursor, element)) {
    return fail();
  }
  skipSpaces(cursor);
  if (text[pos] != ']') {
    return fail();
  }
  pos++;
  CgTypeId type = arena.getArray(element,count);
  if (type == InvalidCgType) {
    return fail();
  }
  out = type;
  return true;
}
bool TypeParser::parseNamed(Cursor &cursor, CgTypeId &out) {
  int &pos = cursor.pos;
  std::string &text = cursor.text;

  int st = pos;
  std::string name = "";
  while (pos < text.size() && !std::isspace(text[pos]) && text[pos] != ']') {
    name += text[pos++];
  }
  if (name == "") {
    return fail();
  }
  for (int i = 1; i < name.size(); i++) {
    auto x = name[i];
    if (!(x >= 'a' && x <= 'z') && !(x >= 'A' && x <= 'Z') && !(x >= '0' && x <= '9') && x != '_' && x != '.' && x != '$') {
      return fail();
    }
  }
  auto tmp = arena.getStruct(name);
  if (tmp == InvalidCgType) {
    return fail();
  }
  out = tmp;
  return true;
}
bool TypeParser::readCount(Cursor &cursor, uint32_t &out) {
  int &pos = cursor.pos;
  std::string &text = cursor.text;

  int st = pos;
  uint32_t value = 0;
  while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
    value = value * 10 + text[pos] - '0';
    pos++;
  }
  if (pos == st) {
    return false;
  }
  out = value;
  return true;
}
void TypeParser::skipSpaces(Cursor &cursor) const {
  int &pos = cursor.pos;
  std::string &text = cursor.text;

  while (pos < text.size() && std::isspace(text[pos])) {
    pos++;
  }
}
bool TypeParser::fail() const {return false;}

} // namespace rx::codegen