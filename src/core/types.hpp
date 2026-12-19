#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

using NodeId = uint64_t;   // 0 = invalid
using Hash = std::array<uint8_t, 32>;
using HashHex = std::string;     // 64 lowercase hex chars
using ByteVec = std::vector<uint8_t>;

enum class Err {
  Ok,
  NotFound,
  Exists,
  NotDir,
  IsDir,
  NotEmpty,
  InvalidPath,
  InvalidUtf8,
  Busy,
  Conflict,
  Io,
  Sqlite,
  Http,
  Llm,
  Tool,
  Overflow,
  ContextExceeded
};

template <class T>
struct Result {
  Err err = Err::Ok;
  T value{};
  std::string msg;
};
template <>
struct Result<void> {
  Err err = Err::Ok;
  std::string msg;
};

inline bool is_ok(Err e) { return e == Err::Ok; }

inline const char* err_name(Err e) {
  switch (e) {
    case Err::Ok: return "Ok";
    case Err::NotFound: return "NotFound";
    case Err::Exists: return "Exists";
    case Err::NotDir: return "NotDir";
    case Err::IsDir: return "IsDir";
    case Err::NotEmpty: return "NotEmpty";
    case Err::InvalidPath: return "InvalidPath";
    case Err::InvalidUtf8: return "InvalidUtf8";
    case Err::Busy: return "Busy";
    case Err::Conflict: return "Conflict";
    case Err::Io: return "Io";
    case Err::Sqlite: return "Sqlite";
    case Err::Http: return "Http";
    case Err::Llm: return "Llm";
    case Err::Tool: return "Tool";
    case Err::Overflow: return "Overflow";
    case Err::ContextExceeded: return "ContextExceeded";
  }
  return "Unknown";
}
