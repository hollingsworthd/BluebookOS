#include "prompt/uni.hpp"
#include "core/log.hpp"
#include <fstream>

Err uni_load_file(const std::string& path, Uni& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { LOG_ERROR("cannot open uni: " + path); return Err::Io; }
  std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  return uni_load_bytes(raw, out);
}

Err uni_load_bytes(const std::string& raw, Uni& out) {
  out.raw = raw;
  try {
    out.doc = json::parse(raw);
    out.valid = out.doc.is_object() && out.doc.contains("bluebookos_system");
  } catch (const std::exception& e) {
    // Official bluebookos.uni uses trailing commas. Kernel still sends the raw bytes.
    LOG_WARN("bluebookos.uni is not strict JSON (" + std::string(e.what()) + "); using raw bytes");
    out.doc = json::object();
    out.valid = raw.find("\"bluebookos_system\"") != std::string::npos;
  }
  if (!out.valid) {
    LOG_ERROR("bluebookos.uni missing bluebookos_system");
    return Err::Io;
  }
  return Err::Ok;
}
