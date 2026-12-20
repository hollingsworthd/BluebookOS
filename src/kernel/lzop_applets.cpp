#include "kernel/applets.hpp"
#include "fs/vfs.hpp"
#include "util/path.hpp"

#include <lzokay.hpp>
#include <zlib.h>

#include <algorithm>
#include <string_view>

namespace {
using std::string;
using std::string_view;
using Args = std::vector<string>;

constexpr string_view magic("\x89LZO\0\r\n\x1a\n", 9);
constexpr size_t output_limit = 64 * 1024 * 1024;
constexpr size_t block_size = 256 * 1024;
constexpr uint32_t adler_data = 1, adler_packed = 2, extra_field = 0x40,
                   crc_data = 0x100, crc_packed = 0x200, filter = 0x800, crc_header = 0x1000;

const uint8_t* bytes(string_view s) {
  return reinterpret_cast<const uint8_t*>(s.data());
}

uint32_t sum(string_view data, bool crc) {
  return crc ? crc32(0, bytes(data), data.size()) : adler32(1, bytes(data), data.size());
}

void put(string& dest, uint32_t value, int width = 4) {
  while (width > 0) dest += char(value >> (8 * --width));
}

bool encode(string_view data, string& dest) {
  // Deterministic LZOP 1.03 container, LZO1X-999, no embedded pathname.
  dest = magic;
  put(dest, 0x1030, 2);
  put(dest, 0x20a0, 2);
  put(dest, 0x0940, 2);
  put(dest, 3, 1);
  put(dest, 9, 1);
  put(dest, 0x03000000 | adler_data);
  put(dest, 0100644);
  put(dest, 0);
  put(dest, 0);
  put(dest, 0, 1);
  put(dest, sum(string_view(dest).substr(magic.size()), false));

  lzokay::Dict<> dict;
  ByteVec packed(lzokay::compress_worst_size(block_size));
  while (!data.empty()) {
    auto block = data.substr(0, block_size);
    size_t used = 0;
    if (lzokay::compress(bytes(block), block.size(), packed.data(), packed.size(),
                         used, dict) != lzokay::EResult::Success) return false;
    const auto length = std::min(block.size(), used);
    if (length + 16 > output_limit - dest.size()) return false;
    put(dest, block.size());
    put(dest, length);
    put(dest, sum(block, false));
    if (length == block.size()) dest += block;
    else dest.append(reinterpret_cast<const char*>(packed.data()), length);
    data.remove_prefix(block.size());
  }
  put(dest, 0);
  return true;
}

struct Reader {
  string_view rest;
  bool valid = true;

  string_view take(size_t n) {
    if (n > rest.size()) {
      valid = false;
      return {};
    }
    auto data = rest.substr(0, n);
    rest.remove_prefix(n);
    return data;
  }

  uint32_t get(size_t n = 4) {
    uint32_t result = 0;
    for (unsigned char c : take(n)) result = (result << 8) | c;
    return result;
  }

  bool header(uint32_t& flags) {
    if (take(magic.size()) != magic) return false;
    auto start = rest;
    auto version = get(2);
    get(2); // LZO library version
    bool modern = version >= 0x0940;
    auto required = modern ? get(2) : 0x0900;
    auto method = get(1);
    auto level = modern ? get(1) : 0;
    if (version < 0x0900 || required < 0x0900 || required > 0x1040 ||
        method < 1 || method > 3 || level > 9) return false;
    flags = get();
    if ((flags & filter) && get() != 0) return false;
    take(modern ? 12 : 8); // Mode and timestamps
    take(get(1));          // Never use the stored name as a destination.
    bool crc = flags & crc_header;
    auto body = start.substr(0, start.size() - rest.size());
    if (!valid || get() != sum(body, crc)) return false;
    if (flags & extra_field) {
      auto extra = rest;
      take(get());
      auto field = extra.substr(0, extra.size() - rest.size());
      if (!valid || get() != sum(field, crc)) return false;
    }
    return valid;
  }
};

bool decode(string_view data, string& dest) {
  Reader reader{data};
  size_t blocks = 0;
  do {
    uint32_t flags;
    if (!reader.header(flags)) return false;
    for (;;) {
      const size_t size = reader.get();
      if (!reader.valid || ++blocks > 65536) return false;
      if (!size) break;
      const size_t stored = reader.get();
      if (size > output_limit - dest.size() || stored == 0 || stored > size) return false;
      const bool packed = stored < size;
      auto adler = flags & adler_data ? reader.get() : 0;
      auto crc = flags & crc_data ? reader.get() : 0;
      auto packed_adler = packed && (flags & adler_packed) ? reader.get() : 0;
      auto packed_crc = packed && (flags & crc_packed) ? reader.get() : 0;
      auto payload = reader.take(stored);
      if (!reader.valid) return false;
      if (packed && (flags & adler_packed) && sum(payload, false) != packed_adler) return false;
      if (packed && (flags & crc_packed) && sum(payload, true) != packed_crc) return false;
      auto offset = dest.size();
      if (packed) {
        dest.resize(offset + size);
        size_t used = 0;
        auto* dst = reinterpret_cast<uint8_t*>(dest.data() + offset);
        auto result = lzokay::decompress(bytes(payload), payload.size(), dst, size, used);
        if (result != lzokay::EResult::Success || used != size) return false;
      } else {
        dest += payload;
      }
      auto block = string_view(dest).substr(offset);
      if ((flags & adler_data) && sum(block, false) != adler) return false;
      if ((flags & crc_data) && sum(block, true) != crc) return false;
    }
  } while (!reader.rest.empty());
  return true;
}
}  // namespace

std::optional<TerminalReply> lzop_applets(const Args& args, VFS& fs, const string& cwd,
                                           const string& input) {
  if (args.empty() || (args[0] != "lzop" && args[0] != "lzopcat" && args[0] != "unlzop"))
    return std::nullopt;
  const auto& cmd = args[0];
  auto fail = [&](const string& message) {
    return TerminalReply::error(cmd + ": " + message + "\n");
  };
  auto path = [&](const string& name) {
    return normalize_path(is_absolute(name) ? name : cwd + "/" + name);
  };
  bool decompress = cmd != "lzop", to_stdout = cmd == "lzopcat", test = false;
  bool force = false, remove = false, options = true;
  Args files;
  string target;
  for (size_t i = 1; i < args.size(); ++i) {
    const auto& arg = args[i];
    if (options && arg == "--") { options = false; continue; }
    if (!options || arg.size() < 2 || arg[0] != '-') { files.push_back(arg); continue; }
    if (arg == "--help") {
      TerminalReply usage;
      usage.output.push_back("Usage: " + cmd + " [-cdftUk] [-o OUTPUT] [FILE...]\n");
      return usage;
    }
    if (arg == "-o") {
      if (++i == args.size() || args[i].empty()) return fail("missing output path");
      target = args[i];
      continue;
    }
    for (char flag : string_view(arg).substr(1)) {
      if (flag == 'c') to_stdout = true;
      else if (flag == 'd') decompress = true;
      else if (flag == 't') test = decompress = true;
      else if (flag == 'f') force = true;
      else if (flag == 'U' || flag == 'k') remove = flag == 'U';
      else if (flag != 'q') return fail("unsupported option " + arg);
    }
  }
  if (files.empty()) files.push_back("-");
  if (!target.empty() && (files.size() != 1 || to_stdout || test)) return fail("conflicting output options");
  string out;
  for (const auto& file : files) {
    string_view source = input;
    auto id = fs.resolve(path(file));
    if (file != "-") {
      if (!is_ok(id.err)) return fail(id.msg);
      const auto& node = fs.get_node(id.value);
      if (node.kind != NodeKind::File) return fail(file + ": is a directory");
      source = node.content.empty() ? string_view{} :
               string_view(reinterpret_cast<const char*>(node.content.data()), node.content.size());
    }
    if (source.size() > output_limit) return fail("input too large");
    string result;
    if (decompress ? !decode(source, result) : !encode(source, result))
      return fail(decompress ? "invalid or oversized LZOP stream" : "compression failed or output too large");
    if (test) continue;
    if (to_stdout || target == "-" || (file == "-" && target.empty())) {
      if (result.size() > output_limit - out.size()) return fail("output too large");
      out += result;
      continue;
    }
    string name = target;
    if (target.empty()) {
      if (file.ends_with(".lzo") != decompress) return fail(file + ": unexpected suffix");
      name = decompress ? file.substr(0, file.size()-4) : file + ".lzo";
    }
    string dest = path(name);
    if (name.empty() || name.ends_with('/') || (file != "-" && dest == path(file)) ||
        fs.is_synthetic(dest)) return fail("invalid output path");
    auto write = fs.write(dest, ByteVec(result.begin(), result.end()),
                          force ? Create::May : Create::Never, false);
    if (!is_ok(write.err)) return fail(name + ": " + write.msg);
    if (file != "-") {
      const auto& node = fs.get_node(id.value);
      fs.chmod(dest, node.mode);
      fs.touch(dest, node.mtime);
      if (remove) {
        auto removed = fs.remove(path(file), false);
        if (!is_ok(removed.err)) return fail(removed.msg);
      }
    }
  }
  TerminalReply result;
  if (!out.empty()) result.output.push_back(std::move(out));
  return result;
}
