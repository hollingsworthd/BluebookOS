#pragma once

#include "core/json.hpp"
#include "core/types.hpp"

#include <string>

// bluebookos.uni: raw bytes + parsed JSON. Never re-serialized.
struct Uni {
  std::string raw;      // exact file bytes
  json doc;             // parsed
  bool valid = false;
};

// Load from a file path.
Err uni_load_file(const std::string& path, Uni& out);

// Load from an in-memory buffer (embedded assets).
Err uni_load_bytes(const std::string& raw, Uni& out);

// The loader also recognizes the marker in an unparsed raw prompt.
inline bool uni_valid(const Uni& u) { return u.valid; }
