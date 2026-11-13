#pragma once

#include <cstdint>
#include <string>
#include <vector>


namespace rx::codegen {

using CgTypeId = int;
constexpr CgTypeId InvalidCgType = 0;

enum class CgTypeKind {
  Invalid, Void, Integer, Pointer, Array, Struct
};
struct CgType {
  CgTypeKind kind = CgTypeKind::Invalid;
  int bitWidth = 0;
  CgTypeId elementType = InvalidCgType;
  int length = 0;
  std::string name;

  bool operator==(const CgType &other) const;
};
struct Cursor {
  std::string text;
  int pos = 0;
};

class CgTypeArena {
public:
  CgTypeArena();
  CgTypeId getVoid();
  CgTypeId getInteger(int width);
  CgTypeId getPointer();
  CgTypeId getArray(CgTypeId element, int count);
  CgTypeId getStruct(const std::string &name);
  bool isValid(CgTypeId id) const;
  const CgType &get(CgTypeId id) const;

private:
  CgTypeId intern(const CgType &type);
  std::vector<CgType> types;
};

struct TypeParseResult {
  bool ok = false;
  CgTypeId type = InvalidCgType;
  int next = 0;
};

class TypeParser {
public:
  explicit TypeParser(CgTypeArena &arena);
  TypeParseResult parse(std::string text);
  TypeParseResult parsePrefix(std::string text, int start = 0);

private:
  bool parseType(Cursor &cursor, CgTypeId &out);
  bool parseScalar(Cursor &cursor, CgTypeId &out);
  bool parseArray(Cursor &cursor, CgTypeId &out);
  bool parseNamed(Cursor &cursor, CgTypeId &out);
  bool readCount(Cursor &cursor, uint32_t &out);
  void skipSpaces(Cursor &cursor) const;
  bool fail() const;

  CgTypeArena &arena;
};

} // namespace rx::codegen