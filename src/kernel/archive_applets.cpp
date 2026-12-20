#include "kernel/applets.hpp"

#include "core/hash.hpp"
#include "fs/vfs.hpp"
#include "util/path.hpp"
#include "util/utf8.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <bzlib.h>
#include <lzma.h>
#include <mbedtls/md5.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha3.h>
#include <mbedtls/sha512.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <fnmatch.h>
#include <memory>
#include <string_view>

// BZ_NO_STDIO needs an assertion hook. Invalid user input is reported by the
// normal BZ_* status codes, this hook is only for internal library invariants.
extern "C" void bz_internal_error(int) { std::abort(); }

namespace {
using std::string;
using std::string_view;
using std::to_string;
using Args = std::vector<string>;

// Account for expanded bytes, even when the command is only testing a stream.
constexpr size_t max_bytes = 64 * 1024 * 1024;
constexpr size_t max_members = 4096;
constexpr size_t chunk_size = 32768;

TerminalReply output(string data, int code = 0) {
  TerminalReply result;
  result.code = code;
  if (!data.empty()) result.output.push_back(std::move(data));
  return result;
}

string path_from(const string& cwd, const string& name) {
  return normalize_path(is_absolute(name) ? name : cwd + "/" + name);
}

struct Command {
  const Args& args;
  VFS& fs;
  const string& cwd;
  const string& input;

  TerminalReply fail(const string& message) const {
    return {{args[0] + ": " + message + "\n"}, {}, false, 1};
  }

  Result<string> read(const string& name) const {
    if (name == "-") {
      if (input.size() > max_bytes) return {Err::Overflow, {}, "input too large"};
      return {Err::Ok, input, {}};
    }
    auto path = path_from(cwd, name);
    auto id = fs.resolve(path);
    if (is_ok(id.err) && !fs.is_synthetic(path)) {
      const auto& node = fs.get_node(id.value);
      if (node.kind == NodeKind::Dir) return {Err::IsDir, {}, name + ": is a directory"};
      if (node.content.size() > max_bytes) return {Err::Overflow, {}, name + ": input too large"};
      return {Err::Ok, string(node.content.begin(), node.content.end()), {}};
    }
    auto r = fs.read(path);
    if (!is_ok(r.err)) return {r.err, {}, name + ": " + r.msg};
    return {Err::Ok, string(r.value.begin(), r.value.end()), {}};
  }

  TerminalReply save(const string& name, string data, bool replace = true) const {
    if (name == "-") return output(std::move(data));
    auto r = fs.write(path_from(cwd, name), ByteVec(data.begin(), data.end()),
                      replace ? Create::May : Create::Never, false);
    if (!is_ok(r.err)) return fail(name + ": " + r.msg);
    return {};
  }
};

// POSIX cksum feeds the byte count least significant byte first after the data.
uint32_t posix_cksum(const string& data) {
  uint32_t crc = 0;
  auto feed = [&](unsigned char b) {
    crc ^= uint32_t(b) << 24;
    for (int i = 0; i < 8; ++i)
      crc = (crc << 1) ^ ((crc >> 31) ? 0x04c11db7u : 0);
  };
  for (unsigned char b : data) feed(b);
  for (size_t n = data.size(); n; n >>= 8) feed(n & 255);
  return ~crc;
}

string sum(const string& data, bool sysv) {
  uint32_t value = 0;
  for (unsigned char c : data) {
    if (sysv) value += c;
    else value = (((value >> 1) | (value << 15)) + c) & 65535;
  }
  if (sysv) {
    value = (value & 65535) + (value >> 16);
    value = (value & 65535) + (value >> 16);
    return to_string(value) + " " + to_string((data.size() + 511) / 512);
  }
  char line[40];
  std::snprintf(line, sizeof(line), "%05u %5zu", value, (data.size() + 1023) / 1024);
  return line;
}

string digest(const string& cmd, const string& data, size_t bits) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(data.data());
  uint8_t out[64];
  int error;
  if (cmd == "sha256sum") return sha256_hex(data);
  if (cmd == "md5sum") error = mbedtls_md5(bytes, data.size(), out);
  else if (cmd == "sha1sum") error = mbedtls_sha1(bytes, data.size(), out);
  else if (cmd == "sha512sum") error = mbedtls_sha512(bytes, data.size(), out, 0);
  else {
    auto id = bits == 224 ? MBEDTLS_SHA3_224 : bits == 256 ? MBEDTLS_SHA3_256 :
              bits == 384 ? MBEDTLS_SHA3_384 : MBEDTLS_SHA3_512;
    error = mbedtls_sha3(id, bytes, data.size(), out, bits / 8);
  }
  return error ? "" : hex_encode(out, bits / 8);
}

TerminalReply checksums(const Command& c) {
  const auto& cmd = c.args[0];
  const bool legacy = cmd == "cksum" || cmd == "sum";
  size_t bits = cmd == "md5sum" ? 128 : cmd == "sha1sum" ? 160 :
                cmd == "sha512sum" ? 512 : 256;
  bool check = false, binary = false, quiet = false, silent = false, sysv = false;
  bool options = true;
  Args files;
  for (size_t i = 1; i < c.args.size(); ++i) {
    const auto& arg = c.args[i];
    if (options && arg == "--") { options = false; continue; }
    if (!options || arg.size() < 2 || arg[0] != '-') { files.push_back(arg); continue; }
    if (!legacy && arg == "--check") { check = true; continue; }
    if (!legacy && arg == "--quiet") { quiet = true; continue; }
    if (!legacy && arg == "--status") { silent = true; continue; }
    if (cmd == "sha3sum" && arg.starts_with("-a")) {
      if (arg.size() == 2 && ++i == c.args.size()) return c.fail("missing SHA-3 size");
      auto n = arg.size() > 2 ? arg.substr(2) : c.args[i];
      if (n != "224" && n != "256" && n != "384" && n != "512")
        return c.fail("expected 224, 256, 384 or 512");
      std::from_chars(n.data(), n.data() + n.size(), bits);
      continue;
    }
    for (char opt : string_view(arg).substr(1)) {
      if (cmd == "sum" && (opt == 's' || opt == 'r')) sysv = opt == 's';
      else if (!legacy && opt == 'c') check = true;
      else if (!legacy && opt == 's') silent = true;
      else if (!legacy && (opt == 'b' || opt == 't')) binary = opt == 'b';
      else if (legacy || opt != 'w') return c.fail("unsupported option " + arg);
    }
  }

  bool failed = false;
  string out;
  if (files.empty()) files.push_back("-");
  for (const auto& file : files) {
    auto r = c.read(file);
    if (!is_ok(r.err)) return c.fail(r.msg);
    if (legacy) {
      out += cmd == "sum" ? sum(r.value, sysv) :
             to_string(posix_cksum(r.value)) + " " + to_string(r.value.size());
      if (file != "-") out += " " + file;
      out += '\n';
    } else if (!check) {
      auto hash = digest(cmd, r.value, bits);
      if (hash.empty()) return c.fail("digest failed");
      out += hash + (binary ? " *" : "  ") + file + "\n";
    } else {
      string_view lines(r.value);
      size_t offset = bits / 4;
      size_t checked = 0;
      while (!lines.empty()) {
        auto line = lines.substr(0, lines.find('\n'));
        lines.remove_prefix(std::min(line.size() + 1, lines.size()));
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.empty() || line.starts_with('#')) continue;
        if (line.size() <= offset + 2 || line[offset] != ' ' ||
            (line[offset + 1] != ' ' && line[offset + 1] != '*') ||
            line.substr(0, offset).find_first_not_of("0123456789abcdefABCDEF") != line.npos)
          return c.fail("malformed checksum line");
        string want(line.substr(0, offset)), name(line.substr(offset + 2));
        for (char& ch : want) if (ch >= 'A' && ch <= 'F') ch += 'a' - 'A';
        if (checked >= max_members) return c.fail("too many checksums");
        auto data = c.read(name);
        bool ok = is_ok(data.err) && digest(cmd, data.value, bits) == want;
        if (!ok) failed = true;
        if (!silent && (!ok || !quiet)) out += name + (ok ? ": OK\n" : ": FAILED\n");
        ++checked;
      }
      if (!checked) return c.fail("no checksums found");
    }
  }
  return output(std::move(out), failed ? 1 : 0);
}

enum class Codec { plain, gzip, bzip, xz, lzma, compress, rpm };
using Reader = std::unique_ptr<archive, decltype(&archive_read_free)>;

Codec detect_codec(string_view data) {
  if (data.starts_with("\x1f\x8b")) return Codec::gzip;
  if (data.starts_with("BZh")) return Codec::bzip;
  if (data.starts_with("\xfd" "7zXZ")) return Codec::xz;
  if (data.starts_with("\x1f\x9d")) return Codec::compress;
  return Codec::plain;
}

bool read_member(archive* reader, string& out, size_t limit) {
  std::array<char, chunk_size> buf;
  for (;;) {
    auto n = archive_read_data(reader, buf.data(), buf.size());
    if (n == 0) return true;
    if (n < 0 || size_t(n) > limit - out.size()) return false;
    out.append(buf.data(), n);
  }
}

// All three stream APIs use next_in/out and avail_in/out. Keep the bounded
// output loop in one place and release each codec even for truncated inputs.
template<class Stream, class Step>
bool pump(Stream& s, string_view& input, string& out, Step step, int ok, int end) {
  using Pointer = decltype(s.next_out);
  s.next_in = reinterpret_cast<Pointer>(const_cast<char*>(input.data()));
  s.avail_in = input.size();
  std::array<char, chunk_size> buf;
  for (;;) {
    size_t before = s.avail_in;
    s.next_out = reinterpret_cast<Pointer>(buf.data());
    s.avail_out = buf.size();
    int status = step();
    auto n = buf.size() - s.avail_out;
    if (n > max_bytes - out.size()) return false;
    out.append(buf.data(), n);
    if (status == end) {
      input.remove_prefix(input.size() - s.avail_in);
      return true;
    }
    if (status != ok || (n == 0 && before == s.avail_in)) return false;
  }
}

bool transform(Codec codec, bool decode, string_view in, string& out, int level = 6) {
  if (in.size() > max_bytes) return false;
  if (codec == Codec::compress || codec == Codec::rpm) {
    if (!decode) return false;
    Reader a(archive_read_new(), archive_read_free);
    archive_entry* entry;
    bool rpm = codec == Codec::rpm;
    auto support = rpm ? archive_read_support_filter_rpm : archive_read_support_filter_compress;
    return a && support(a.get()) == ARCHIVE_OK &&
           archive_read_support_format_raw(a.get()) == ARCHIVE_OK &&
           archive_read_open_memory(a.get(), in.data(), in.size()) == ARCHIVE_OK &&
           archive_read_next_header(a.get(), &entry) == ARCHIVE_OK &&
           archive_filter_code(a.get(), 0) == (rpm ? ARCHIVE_FILTER_RPM : ARCHIVE_FILTER_COMPRESS) &&
           read_member(a.get(), out, max_bytes);
  }
  if (codec == Codec::xz || codec == Codec::lzma) {
    lzma_stream s = LZMA_STREAM_INIT;
    constexpr uint64_t ceiling = 128 * 1024 * 1024;
    lzma_ret status;
    if (decode) {
      status = codec == Codec::xz ? lzma_stream_decoder(&s, ceiling, LZMA_CONCATENATED)
                                  : lzma_alone_decoder(&s, ceiling);
    } else {
      if (lzma_easy_encoder_memusage(level) > ceiling) return false;
      lzma_options_lzma preset;
      if (lzma_lzma_preset(&preset, level)) return false;
      status = codec == Codec::xz ? lzma_easy_encoder(&s, level, LZMA_CHECK_CRC64)
                                  : lzma_alone_encoder(&s, &preset);
    }
    bool ok = status == LZMA_OK && pump(s, in, out, [&] { return lzma_code(&s, LZMA_FINISH); },
                                        LZMA_OK, LZMA_STREAM_END);
    lzma_end(&s);
    return ok && in.empty();
  }
  // gzip and bzip2 permit a sequence of independently compressed members.
  do {
    size_t before = in.size();
    bool ok;
    if (codec == Codec::gzip) {
      z_stream s{};
      int status = decode ? inflateInit2(&s, 31) :
          deflateInit2(&s, level, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY);
      if (status != Z_OK) return false;
      ok = pump(s, in, out, [&] {
        return decode ? inflate(&s, Z_NO_FLUSH) : deflate(&s, Z_FINISH);
      }, Z_OK, Z_STREAM_END);
      if (decode) inflateEnd(&s);
      else deflateEnd(&s);
    } else {
      bz_stream s{};
      int status = decode ? BZ2_bzDecompressInit(&s, 0, 0)
                          : BZ2_bzCompressInit(&s, level, 0, 30);
      if (status != BZ_OK) return false;
      ok = pump(s, in, out, [&] {
        return decode ? BZ2_bzDecompress(&s) : BZ2_bzCompress(&s, BZ_FINISH);
      }, decode ? BZ_OK : BZ_FINISH_OK, BZ_STREAM_END);
      if (decode) BZ2_bzDecompressEnd(&s);
      else BZ2_bzCompressEnd(&s);
    }
    if (!ok || (!in.empty() && before == in.size())) return false;
  } while (decode && !in.empty());
  return in.empty();
}

TerminalReply compress_files(const Command& c, Codec codec, const string& suffix) {
  auto& cmd = c.args[0];
  bool to_stdout = cmd.ends_with("cat"), keep = false, force = false, test = false;
  bool decode = to_stdout || cmd.starts_with("un") || cmd == "gunzip" || cmd == "bunzip2";
  bool options = true;
  int level = codec == Codec::bzip ? 9 : 6;
  Args files;
  for (size_t i = 1; i < c.args.size(); ++i) {
    auto& arg = c.args[i];
    if (options && arg == "--") { options = false; continue; }
    if (!options || arg.size() < 2 || arg[0] != '-') { files.push_back(arg); continue; }
    if (arg == "--stdout") to_stdout = true;
    else if (arg == "--decompress") decode = true;
    else if (arg == "--test") test = decode = true;
    else if (arg == "--keep") keep = true;
    else if (arg == "--force") force = true;
    else for (char opt : string_view(arg).substr(1)) {
      if (opt == 'c') to_stdout = true;
      else if (opt == 'd') decode = true;
      else if (opt == 'k') keep = true;
      else if (opt == 'f') force = true;
      else if (opt == 't') test = decode = true;
      else if (opt >= '1' && opt <= '9') level = opt - '0';
      else if (opt != 'q' && opt != 'n') return c.fail("unsupported option " + arg);
    }
  }
  if (files.empty()) files.push_back("-");
  string out;
  for (const auto& file : files) {
    auto r = c.read(file);
    if (!is_ok(r.err)) return c.fail(r.msg);
    string data;
    auto format = codec;
    if (decode && codec == Codec::gzip && r.value.starts_with("\x1f\x9d"))
      format = Codec::compress;
    if (!transform(format, decode, r.value, data, level))
      return c.fail(file + (decode ? ": invalid, truncated or oversized data" :
                                    ": compression failed or memory limit exceeded"));
    if (test) continue;
    if (file == "-" || to_stdout) {
      if (data.size() > max_bytes - out.size()) return c.fail("output too large");
      out += data;
      continue;
    }
    string dest;
    if (!decode) {
      if (file.ends_with(suffix)) return c.fail(file + ": already has suffix " + suffix);
      dest = file + suffix;
    } else if (file.ends_with(suffix)) dest = file.substr(0, file.size() - suffix.size());
    else if (format == Codec::compress && file.ends_with(".Z")) dest = file.substr(0, file.size()-2);
    else if (codec == Codec::gzip && file.ends_with(".tgz")) dest = file.substr(0, file.size()-4) + ".tar";
    else return c.fail(file + ": unknown suffix");
    if (dest.empty() || dest.ends_with('/') || dest == "-") return c.fail("invalid output path");
    auto src = c.fs.resolve(path_from(c.cwd, file));
    if (!is_ok(src.err)) return c.fail(src.msg);
    auto mode = c.fs.get_node(src.value).mode;
    auto mtime = c.fs.get_node(src.value).mtime;
    auto result = c.save(dest, std::move(data), force);
    if (result.code) return result;
    c.fs.chmod(path_from(c.cwd, dest), mode);
    c.fs.touch(path_from(c.cwd, dest), mtime);
    if (!keep) {
      auto removed = c.fs.remove(path_from(c.cwd, file), false);
      if (!is_ok(removed.err)) return c.fail(removed.msg);
    }
  }
  return output(std::move(out));
}

struct Member {
  string name;
  string data;
  bool dir;
  uint32_t mode;
  int64_t mtime;
};

struct Options {
  string file = "-";
  string dir;
  Args names, excludes;
  char action = 0;
  Codec codec = Codec::plain;
  bool verbose = false, quiet = false, no_replace = false, junk_paths = false;
  size_t strip = 0;
};

bool matches(const Args& patterns, const string& name) {
  for (const auto& pattern : patterns)
    if (fnmatch(pattern.c_str(), name.c_str(), 0) == 0 ||
        name.starts_with(pattern + "/") || (pattern.ends_with('/') && name.starts_with(pattern)))
      return true;
  return false;
}

// Do this before normalizing or stripping components. No archive path can
// select a parent directory, drive, alternate path separator or absolute path.
bool safe_name(const string& name) {
  if (name.empty() || name.size() > 4096 || is_absolute(name) ||
      name.find('\\') != name.npos || name.find('\0') != name.npos ||
      !is_valid_utf8(name)) return false;
  auto parts = split_path(name);
  if (parts.size() > 64) return false;
  for (const auto& p : parts)
    if (p == ".." || (p.size() >= 2 && p[1] == ':')) return false;
  return true;
}

struct Members {
  size_t bytes = 0;
  std::vector<Member> items;
  bool fits(size_t size) const {
    return items.size() < max_members && size <= max_bytes - bytes;
  }

  string collect(const Command& c, const Options& o, const string& name, bool child = false) {
    auto path = path_from(o.dir, name);
    if (o.file != "-" && path == path_from(c.cwd, o.file))
      return child ? "" : "cannot add the archive to itself";
    bool recursive = c.args[0] == "tar";
    auto st = c.fs.resolve(path);
    if (!is_ok(st.err)) return st.msg;
    const auto& node = c.fs.get_node(st.value);
    bool dir = node.kind == NodeKind::Dir;
    if (dir && c.args[0] == "ar") return name + ": is a directory";
    string stored = c.args[0] == "ar" ? last_segment(path) : name;
    if (is_absolute(stored)) stored = path == "/" ? "." : path.substr(1);
    while (stored.size() > 1 && stored.ends_with('/')) stored.pop_back();
    if (!safe_name(stored)) return name + ": unsafe or too deep";
    if (matches(o.excludes, stored)) return "";
    if (dir && recursive) stored += '/';
    if (!fits(node.content.size())) return "archive too large";
    items.push_back({stored, string(node.content.begin(), node.content.end()), dir,
                     node.mode, node.mtime});
    bytes += node.content.size();
    if (dir && recursive) {
      for (const auto& ent : c.fs.list(path).value) {
        auto err = collect(c, o, name + "/" + ent.name, true);
        if (!err.empty()) return err;
      }
    }
    return "";
  }
};

la_ssize_t append_bytes(archive*, void* dest, const void* data, size_t len) {
  auto& out = *static_cast<string*>(dest);
  if (len > max_bytes - out.size()) return -1;
  out.append(static_cast<const char*>(data), len);
  return static_cast<la_ssize_t>(len);
}

TerminalReply create_archive(const Command& c, const Options& o, const Members& members) {
  const auto& cmd = c.args[0];
  string data, listing;
  std::unique_ptr<archive, decltype(&archive_write_free)> a(archive_write_new(), archive_write_free);
  if (!a) return c.fail("cannot allocate writer");
  int status = cmd == "tar" ? archive_write_set_format_pax_restricted(a.get()) :
               cmd == "cpio" ? archive_write_set_format_cpio_newc(a.get()) :
                               archive_write_set_format_ar_bsd(a.get());
  if (status != ARCHIVE_OK || archive_write_set_bytes_per_block(a.get(), 0) != ARCHIVE_OK ||
      archive_write_open(a.get(), &data, nullptr, append_bytes, nullptr) != ARCHIVE_OK)
    return c.fail("cannot open archive");
  size_t ino = 0;
  for (const auto& m : members.items) {
    std::unique_ptr<archive_entry, decltype(&archive_entry_free)> entry(
        archive_entry_new(), archive_entry_free);
    if (!entry) return c.fail("cannot allocate entry");
    archive_entry_set_pathname(entry.get(), m.name.c_str());
    archive_entry_set_mode(entry.get(), (m.dir ? AE_IFDIR : AE_IFREG) | (m.mode & 0777));
    archive_entry_set_mtime(entry.get(), m.mtime, 0);
    archive_entry_set_size(entry.get(), m.data.size());
    archive_entry_set_ino(entry.get(), ++ino);
    archive_entry_set_nlink(entry.get(), 1);
    if (archive_write_header(a.get(), entry.get()) != ARCHIVE_OK ||
        (!m.data.empty() && archive_write_data(a.get(), m.data.data(), m.data.size()) !=
                            static_cast<la_ssize_t>(m.data.size())) ||
        archive_write_finish_entry(a.get()) != ARCHIVE_OK)
      return c.fail(m.name + ": cannot write archive member");
    if (o.verbose) listing += m.name + "\n";
  }
  if (archive_write_close(a.get()) != ARCHIVE_OK) return c.fail("cannot finish archive");
  if (o.codec != Codec::plain) {
    string compressed;
    if (!transform(o.codec, false, data, compressed)) return c.fail("compression failed");
    data = std::move(compressed);
  }
  auto ret = c.save(o.file, std::move(data));
  if (!ret.code && o.file != "-" && o.verbose) ret.output.push_back(std::move(listing));
  return ret;
}

string read_archive(const Command& c, const Options& o, Members& members) {
  const auto& cmd = c.args[0];
  auto r = c.read(o.file);
  if (!is_ok(r.err)) return r.msg;
  auto codec = o.codec;
  if (codec == Codec::plain && cmd == "tar") codec = detect_codec(r.value);
  if (codec != Codec::plain) {
    string unpacked;
    if (!transform(codec, true, r.value, unpacked)) return "invalid or oversized compressed file";
    r.value = std::move(unpacked);
  }
  Reader a(archive_read_new(), archive_read_free);
  if (!a) return "cannot allocate reader";
  int status = cmd == "tar" ? archive_read_support_format_tar(a.get()) :
               cmd == "cpio" ? archive_read_support_format_cpio(a.get()) :
               cmd == "ar" ? archive_read_support_format_ar(a.get()) :
                             archive_read_support_format_zip_seekable(a.get());
  if (status != ARCHIVE_OK ||
      archive_read_open_memory(a.get(), r.value.data(), r.value.size()) != ARCHIVE_OK)
    return o.file + ": invalid archive";
  archive_entry* entry;
  while ((status = archive_read_next_header(a.get(), &entry)) == ARCHIVE_OK) {
    const char* original = archive_entry_pathname(entry);
    if (!original) return "missing name";
    string name(original);
    if (cmd == "ar" && (name == "/" || name == "//" || name == "/SYM64/" || name == "__.SYMDEF" ||
                        name == "__.SYMDEF SORTED")) continue;
    bool dir = archive_entry_filetype(entry) == AE_IFDIR;
    if (!safe_name(name)) return "unsafe member path";
    bool link = archive_entry_hardlink(entry) || archive_entry_symlink(entry);
    if (link && o.action == 't') {
      if (!members.fits(0)) return "archive too large";
      members.items.push_back({name, {}, false, 0, 0});
      continue;
    }
    if ((!dir && archive_entry_filetype(entry) != AE_IFREG) || link || archive_entry_is_encrypted(entry))
      return name + ": unsupported member type";
    if (cmd == "unzip" && string_view(archive_format_name(a.get())).ends_with("(ppmd-1)"))
      return name + ": unsupported compression";
    auto size = archive_entry_size(entry);
    if (size < 0 || uint64_t(size) > max_bytes || !members.fits(size))
      return "archive too large";
    Member m{name, {}, dir, uint32_t(archive_entry_perm(entry)) & 0777,
             archive_entry_mtime(entry)};
    if (!read_member(a.get(), m.data, max_bytes - members.bytes))
      return name + ": corrupt or oversized member";
    members.bytes += m.data.size();
    members.items.push_back(std::move(m));
  }
  if (status != ARCHIVE_EOF) return "corrupt archive";
  return "";
}

TerminalReply extract_archive(const Command& c, const Options& o, const Members& members) {
  if (o.action == 'x' && (o.dir.empty() || o.dir.size() > 4096 || split_path(o.dir).size() > 64))
    return c.fail("invalid extraction directory");
  string out;
  bool found = false;
  for (const auto& m : members.items) {
    if ((!o.names.empty() && !matches(o.names, m.name)) || matches(o.excludes, m.name))
      continue;
    found = true;
    if (o.action == 'p') {
      out += m.data;
      continue;
    }
    if (o.action == 't' || o.action == 'T') {
      if (o.action == 't' || !o.quiet) {
        if (o.verbose || c.args[0] == "unzip") out += to_string(m.data.size()) + " ";
        out += m.name + (o.action == 'T' ? " OK\n" : "\n");
      }
      continue;
    }
    auto parts = split_path(m.name);
    if (parts.size() <= o.strip || (o.junk_paths && m.dir)) continue;
    parts.erase(parts.begin(), parts.begin() + o.strip);
    auto dest = path_from(o.dir, o.junk_paths ? parts.back() : join_path(parts, false));
    if (dest == o.dir && m.dir) continue;
    auto prefix = o.dir == "/" ? "/" : o.dir + "/";
    if (dest == o.dir || !dest.starts_with(prefix) || c.fs.is_synthetic(dest))
      return c.fail("unsafe destination");
    bool exists = c.fs.exists(dest);
    if (exists && o.no_replace) continue;
    if (m.dir && exists) {
      if (!is_ok(c.fs.resolve_dir(dest).err)) return c.fail(dest + ": not a directory");
    } else {
      auto created = m.dir ? c.fs.mkdir(dest, true)
                           : c.fs.write(dest, ByteVec(m.data.begin(), m.data.end()), Create::May, true);
      if (!is_ok(created.err)) return c.fail(dest + ": " + created.msg);
      c.fs.chmod(dest, m.mode);
      c.fs.touch(dest, m.mtime);
    }
    if (o.verbose && !o.quiet) out += m.name + "\n";
  }
  if (!found && !o.names.empty()) return c.fail("member not found");
  return output(std::move(out));
}

TerminalReply archives(const Command& c) {
  const auto& cmd = c.args[0];
  Options o;
  o.dir = c.cwd;
  bool options = true, extract_stdout = false, null_separator = false;
  bool auto_compress = false, exclude = false, file_set = false;
  if (cmd == "unzip") o.action = 'x';
  for (size_t i = 1; i < c.args.size(); ++i) {
    const auto& arg = c.args[i];
    if (options && arg == "--") { options = false; continue; }
    if (options && cmd == "tar" && arg.starts_with("--strip-components")) {
      string value;
      if (arg.starts_with("--strip-components=")) value = arg.substr(19);
      else if (arg == "--strip-components" && i + 1 < c.args.size()) value = c.args[++i];
      auto [end, err] = std::from_chars(value.data(), value.data() + value.size(), o.strip);
      if (err != std::errc{} || end != value.data() + value.size())
        return c.fail("invalid --strip-components");
      continue;
    }
    if (options && cmd == "tar" && arg.starts_with("--exclude=")) {
      o.excludes.push_back(arg.substr(10));
      continue;
    }
    if (options && cmd == "tar" && arg == "--lzma") { o.codec = Codec::lzma; continue; }
    bool old_style = i == 1 && (cmd == "ar" || cmd == "tar") && !arg.starts_with('-');
    if (!old_style && (!options || arg.size() < 2 || arg[0] != '-')) {
      if (!file_set && (cmd == "ar" || cmd == "unzip")) {
        o.file = arg;
        file_set = true;
      } else if (exclude) o.excludes.push_back(arg);
      else o.names.push_back(arg);
      continue;
    }
    for (size_t j = !old_style; j < arg.size(); ++j) {
      char opt = arg[j];
      if ((cmd == "tar" && (opt == 'f' || opt == 'C')) ||
          (cmd == "cpio" && (opt == 'F' || opt == 'H')) ||
          (cmd == "unzip" && opt == 'd')) {
        string value;
        if (!old_style && j + 1 < arg.size()) { value = arg.substr(j+1); j = arg.size(); }
        else if (i + 1 < c.args.size()) value = c.args[++i];
        if (value.empty()) return c.fail(string("missing operand for -") + opt);
        if (opt == 'C' || opt == 'd') o.dir = path_from(c.cwd, value);
        else if (opt == 'H') {
          if (value != "newc") return c.fail("only newc output is supported");
        } else o.file = value;
      } else if (opt == 'v') {
        if (cmd == "unzip") o.action = 't';
        o.verbose = true;
      } else if (cmd == "tar") {
        if (opt == 'c' || opt == 't' || opt == 'x') {
          if (o.action && o.action != opt) return c.fail("choose one of c, t, x");
          o.action = opt;
        } else if (opt == 'z') o.codec = Codec::gzip;
        else if (opt == 'j') o.codec = Codec::bzip;
        else if (opt == 'J') o.codec = Codec::xz;
        else if (opt == 'a') auto_compress = true;
        else if (opt == 'O') extract_stdout = true;
        else if (opt == 'k') o.no_replace = true;
        else if (opt != 'p' && opt != 'h') return c.fail("unsupported option " + arg);
      } else if (cmd == "cpio") {
        if (opt == 't') o.action = 't';
        else if (opt == 'i' && o.action != 't') o.action = 'x';
        else if (opt == 'o') o.action = 'c';
        else if (opt == '0') null_separator = true;
        else if (string_view("idum").find(opt) == string_view::npos)
          return c.fail("unsupported option " + arg);
      } else if (cmd == "ar") {
        if (string_view("txprqd").find(opt) != string_view::npos) o.action = opt;
        else if (opt != 'c' && opt != 's') return c.fail("unsupported option " + arg);
      } else {
        if (opt == 't') o.action = 'T';
        else if (opt == 'l') o.action = 't';
        else if (opt == 'p') o.action = 'p';
        else if (opt == 'q') o.quiet = true;
        else if (opt == 'j') o.junk_paths = true;
        else if (opt == 'n' || opt == 'o') o.no_replace = opt == 'n';
        else if (opt == 'x') exclude = true;
        else return c.fail("unsupported option " + arg);
      }
    }
  }
  if (!o.action) return c.fail("missing operation");
  if (!file_set && (cmd == "ar" || cmd == "unzip")) return c.fail("missing archive name");
  if (cmd == "tar" && !is_ok(c.fs.resolve_dir(o.dir).err)) return c.fail(o.dir + ": not a directory");
  if (extract_stdout && o.action == 'x') o.action = 'p';
  if (cmd == "cpio" && o.action == 'c') {
    string_view list(c.input);
    while (!list.empty()) {
      auto name = list.substr(0, list.find(null_separator ? '\0' : '\n'));
      list.remove_prefix(std::min(list.size(), name.size() + 1));
      if (name.empty()) continue;
      if (o.names.size() >= max_members) return c.fail("too many entries");
      o.names.emplace_back(name);
    }
  }

  Members members;
  bool add = o.action == 'q' || o.action == 'r';
  if (o.action != 'c' && (!add || c.fs.exists(path_from(c.cwd, o.file)))) {
    auto err = read_archive(c, o, members);
    if (!err.empty()) return c.fail(err);
    if (!add && o.action != 'd') return extract_archive(c, o, members);
    if (o.action == 'r' || o.action == 'd') {
      std::erase_if(members.items, [&](const Member& m) {
        for (const auto& file : o.names) {
          if (m.name != last_segment(file)) continue;
          members.bytes -= m.data.size();
          return true;
        }
        return false;
      });
    }
  }
  if (o.action != 'd') {
    if (cmd == "tar" && o.names.empty()) return c.fail("missing file names");
    for (const auto& name : o.names) {
      auto err = members.collect(c, o, name);
      if (!err.empty()) return c.fail(err);
    }
  }
  if (auto_compress && o.codec == Codec::plain) {
    if (o.file.ends_with(".gz") || o.file.ends_with(".tgz")) o.codec = Codec::gzip;
    if (o.file.ends_with(".bz2") || o.file.ends_with(".tbz2")) o.codec = Codec::bzip;
    if (o.file.ends_with(".xz") || o.file.ends_with(".txz")) o.codec = Codec::xz;
  }
  return create_archive(c, o, members);
}

TerminalReply deb_fields(const Command& c, const string& control) {
  if (c.args.size() == 3) return output(control);
  string text;
  string_view rest(control);
  bool show = false;
  while (!rest.empty()) {
    auto line = rest.substr(0, rest.find('\n'));
    rest.remove_prefix(std::min(line.size() + 1, rest.size()));
    if (line.empty()) break;
    if (line.front() != ' ' && line.front() != '\t') {
      auto colon = line.find(':');
      if (colon == line.npos) return c.fail("malformed control file");
      auto field = line.substr(0, colon);
      show = std::any_of(c.args.begin()+3, c.args.end(), [&](const string& word) {
        return std::equal(field.begin(), field.end(), word.begin(), word.end(),
          [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
      });
      if (c.args.size() == 4) {
        line.remove_prefix(colon + 1);
        while (line.starts_with(' ')) line.remove_prefix(1);
      }
    }
    if (show) { text += line; text += '\n'; }
  }
  return output(std::move(text));
}

TerminalReply dpkg_deb(const Command& c) {
  const auto& args = c.args;
  if (args.size() < 3) return c.fail("expected operation and package file");
  bool fields = args[1] == "-f", control = fields || args[1] == "-e";
  bool list = args[1] == "-c";
  if (!control && !list && args[1] != "-x" && args[1] != "-X")
    return c.fail("unsupported operation " + args[1]);
  if (!control && !list && args.size() != 4) return c.fail("expected destination directory");

  // Only the data or control tarball is decoded. Maintainer scripts, if any,
  // are opaque bytes, exactly like regular files in a tar archive.
  Members package;
  Options o;
  o.file = args[2];
  auto err = read_archive({{"ar"}, c.fs, c.cwd, c.input}, o, package);
  if (!err.empty()) return c.fail(err);
  if (package.items.empty() || package.items[0].name != "debian-binary" ||
      !package.items[0].data.starts_with("2.0\n")) return c.fail("invalid Debian package");
  string base = control ? "control.tar" : "data.tar";
  for (auto& part : package.items) {
    if (part.name != base && !part.name.starts_with(base + ".")) continue;
    auto suffix = part.name.substr(base.size());
    if (!suffix.empty() && suffix != ".gz" && suffix != ".bz2" &&
        suffix != ".xz" && suffix != ".lzma")
      return c.fail("unsupported package compression " + suffix);
    o.file = "-";
    o.dir = path_from(c.cwd, args.size() > 3 ? args[3] : "DEBIAN");
    o.action = list ? 't' : 'x';
    o.verbose = list || args[1] == "-X";
    if (suffix == ".lzma") o.codec = Codec::lzma;
    Members members;
    err = read_archive({{"tar"}, c.fs, c.cwd, part.data}, o, members);
    if (!err.empty()) return c.fail(err);
    if (!fields) return extract_archive(c, o, members);
    for (const auto& member : members.items)
      if (normalize_path(member.name) == "/control" && !member.dir)
        return deb_fields(c, member.data);
    return c.fail("control file missing");
  }
  return c.fail("missing " + base);
}

TerminalReply rpm2cpio(const Command& c) {
  if (c.args.size() > 2) return c.fail("expected one package");
  auto input = c.read(c.args.size() == 1 ? "-" : c.args[1]);
  if (!is_ok(input.err)) return c.fail(input.msg);
  string payload;
  if (!transform(Codec::rpm, true, input.value, payload)) return c.fail("invalid RPM package");
  auto codec = detect_codec(payload);
  if (codec == Codec::plain && payload.starts_with('\x5d')) codec = Codec::lzma;
  if (codec != Codec::plain) {
    string data;
    if (!transform(codec, true, payload, data)) return c.fail("invalid RPM data");
    payload = std::move(data);
  }
  if (!payload.starts_with("070701") && !payload.starts_with("070702") &&
      !payload.starts_with("070707")) return c.fail("unsupported RPM payload");
  return output(std::move(payload));
}

// Query RPM metadata alone. No payload decoder, package database, signature
// checks or maintainer scripts participate in these read-only queries.
uint32_t be32(string_view data, size_t offset) {
  const auto* p = reinterpret_cast<const unsigned char*>(data.data()+offset);
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

struct RpmHeader {
  string_view table, values;

  bool parse(string_view& data) {
    if (data.size() < 16 || !data.starts_with("\x8e\xad\xe8\x01")) return false;
    size_t count = be32(data, 8), bytes = be32(data, 12);
    data.remove_prefix(16);
    if (count > data.size()/16 || count > 65536) return false;
    table = data.substr(0, count * 16);
    data.remove_prefix(table.size());
    if (bytes > data.size()) return false;
    values = data.substr(0, bytes);
    data.remove_prefix(bytes);
    return true;
  }

  bool strings(uint32_t tag, std::vector<string_view>& result, bool single = false) const {
    for (size_t i = 0; i < table.size(); i += 16) {
      if (be32(table, i) != tag) continue;
      size_t start = be32(table, i+8), count = be32(table, i+12);
      if (be32(table, i+4) != (single ? 6u : 8u) || start >= values.size() ||
          count == 0 || count > 65536 || (single && count != 1)) return false;
      auto rest = values.substr(start);
      for (size_t n = 0; n < count; ++n) {
        size_t end = rest.find('\0');
        if (end > 4096) return false;
        auto value = rest.substr(0, end);
        if (value.find_first_of("\r\n\x1b") != value.npos) return false;
        result.push_back(value);
        rest.remove_prefix(end + 1);
      }
      return true;
    }
    return false;
  }

  bool list(string& out) const {
    // RPMTAG_DIRINDEXES maps each BASENAMES entry to a DIRNAMES prefix.
    std::vector<string_view> bases, dirs;
    for (size_t i = 0; i < table.size(); i += 16) {
      if (be32(table, i) != 1116) continue;
      size_t offset = be32(table, i+8), count = be32(table, i+12);
      if (be32(table, i+4) != 4 || offset > values.size() ||
          count > (values.size()-offset)/4 || !strings(1117, bases) ||
          count != bases.size() || !strings(1118, dirs)) return false;
      for (size_t n = 0; n < count; ++n) {
        auto dir = be32(values, offset + 4*n);
        if (dir >= dirs.size() || dirs[dir].size()+bases[n].size()+1 > max_bytes-out.size())
          return false;
        out += dirs[dir];
        out += bases[n];
        out += '\n';
      }
      return true;
    }
    // Older RPM packages store a single array of complete filenames.
    if (!strings(1027, bases)) return false;
    for (auto path : bases) {
      if (path.size()+1 > max_bytes-out.size()) return false;
      out += path;
      out += '\n';
    }
    return true;
  }
};

TerminalReply rpm_query(const Command& c) {
  string flags;
  size_t i = 1;
  for (; i < c.args.size() && c.args[i].size() > 1 && c.args[i][0] == '-'; ++i) {
    if (c.args[i] == "--") { ++i; break; }
    flags += c.args[i].substr(1);
  }
  if (flags.find_first_not_of("qpl") != flags.npos || flags.find('q') == flags.npos ||
      flags.find('p') == flags.npos || i == c.args.size())
    return c.fail("supported queries are -qp and -qlp PACKAGE");
  string out;
  for (; i < c.args.size(); ++i) {
    auto r = c.read(c.args[i]);
    if (!is_ok(r.err)) return c.fail(r.msg);
    string_view data(r.value);
    if (data.size() < 96 || !data.starts_with("\xed\xab\xee\xdb") || (data[4] != 3 && data[4] != 4))
      return c.fail("invalid RPM lead");
    data.remove_prefix(96);
    RpmHeader header;
    if (!header.parse(data)) return c.fail("invalid RPM signature header");
    // The main header starts on an 8-byte boundary after the signature.
    size_t padding = (8 - header.values.size()%8)%8;
    if (padding > data.size()) return c.fail("truncated RPM package");
    data.remove_prefix(padding);
    if (!header.parse(data)) return c.fail("invalid RPM header");
    if (flags.find('l') != flags.npos) {
      if (!header.list(out)) return c.fail("missing or invalid RPM file list");
    } else {
      std::vector<string_view> label;
      for (uint32_t tag : {1000, 1001, 1002, 1022})
        if (!header.strings(tag, label, true)) return c.fail("incomplete RPM package name");
      out += string(label[0]) + "-" + string(label[1]) + "-" + string(label[2]) + "." +
             string(label[3]) + "\n";
      if (out.size() > max_bytes) return c.fail("output too large");
    }
  }
  return output(std::move(out));
}

TerminalReply volname(const Command& c) {
  if (c.args.size() > 2) return c.fail("expected one ISO image");
  // The descriptor set starts at sector 16. Inspect the resident bytes
  // directly, since an ISO can be much larger than the archive output cap.
  string_view image(c.input);
  if (c.args.size() == 2 && c.args[1] != "-") {
    auto id = c.fs.resolve(path_from(c.cwd, c.args[1]));
    if (!is_ok(id.err)) return c.fail(id.msg);
    const auto& file = c.fs.get_node(id.value);
    if (file.kind != NodeKind::File || file.content.empty()) return c.fail("expected an ISO image");
    image = string_view(reinterpret_cast<const char*>(file.content.data()), file.content.size());
  }
  constexpr size_t sector = 2048;
  for (size_t n = 16; n < image.size()/sector; ++n) {
    auto record = image.substr(n*sector, sector);
    if (record.substr(1, 6) != "CD001\x01" || uint8_t(record[0]) == 255) break;
    if (record[0] != 1) continue;
    auto label = record.substr(40, 32);
    while (label.ends_with(' ') || label.ends_with('\0')) label.remove_suffix(1);
    for (unsigned char ch : label)
      if (ch < 32 || ch >= 127) return c.fail("invalid volume name");
    return output(string(label) + "\n");
  }
  return c.fail("missing ISO 9660 primary volume descriptor");
}

string usage(const string& cmd) {
  if (cmd == "tar") return "[-cxt] [-zjJavOk] [-f ARCHIVE] [-C DIR] [--strip-components=N] [FILE...]";
  if (cmd == "ar") return "[-]{t|x|p|r|q|d}[cv] ARCHIVE [FILE...]";
  if (cmd == "cpio") return "-o|-i|-t [-0dv] [-H newc] [-F ARCHIVE] [FILE...]";
  if (cmd == "unzip") return "[-lptqjnvo] ARCHIVE [FILE...] [-x PATTERN...] [-d DIR]";
  if (cmd == "dpkg-deb") return "-c|-f|-e|-x|-X PACKAGE [DIR|FIELD...]";
  if (cmd == "rpm2cpio") return "[PACKAGE]";
  if (cmd == "rpm") return "-qp [-l] PACKAGE...";
  if (cmd == "volname") return "[ISO_IMAGE]";
  if (cmd == "cksum") return "[FILE...]";
  if (cmd == "sum") return "[-rs] [FILE...]";
  if (cmd == "sha3sum") return "[-cbtsw] [-a 224|256|384|512] [FILE...]";
  if (cmd == "md5sum" || cmd == "sha1sum" || cmd == "sha256sum" || cmd == "sha512sum")
    return "[-cbtsw] [FILE...]";
  if (cmd == "gzip" || cmd == "gunzip" || cmd == "zcat" || cmd == "bzip2" ||
      cmd == "bunzip2" || cmd == "bzcat" || cmd == "xz" || cmd == "unxz" ||
      cmd == "xzcat" || cmd == "lzma" || cmd == "unlzma" || cmd == "lzcat" ||
      cmd == "lzmacat" || cmd == "uncompress")
    return "[-cdktfq] [-1..9] [FILE...]";
  return "";
}

}  // namespace

std::optional<TerminalReply> archive_applets(const Args& args, VFS& vfs,
    const string& cwd, const string& input) {
  if (args.empty()) return std::nullopt;
  Command c{args, vfs, cwd, input};
  const auto& cmd = args[0];
  if (args.size() > 1 && args[1] == "--help") {
    auto options = usage(cmd);
    if (options.empty()) return std::nullopt;
    return output("Usage: " + cmd + " " + options + "\n");
  }
  if (cmd == "md5sum" || cmd == "sha1sum" || cmd == "sha256sum" ||
      cmd == "sha512sum" || cmd == "sha3sum" || cmd == "cksum" || cmd == "sum")
    return checksums(c);
  if (cmd == "gzip" || cmd == "gunzip" || cmd == "zcat")
    return compress_files(c, Codec::gzip, ".gz");
  if (cmd == "bzip2" || cmd == "bunzip2" || cmd == "bzcat")
    return compress_files(c, Codec::bzip, ".bz2");
  if (cmd == "xz" || cmd == "unxz" || cmd == "xzcat")
    return compress_files(c, Codec::xz, ".xz");
  if (cmd == "lzma" || cmd == "unlzma" || cmd == "lzcat" || cmd == "lzmacat")
    return compress_files(c, Codec::lzma, ".lzma");
  if (cmd == "uncompress") return compress_files(c, Codec::compress, ".Z");
  if (cmd == "tar" || cmd == "cpio" || cmd == "ar" || cmd == "unzip")
    return archives(c);
  if (cmd == "dpkg-deb") return dpkg_deb(c);
  if (cmd == "rpm2cpio") return rpm2cpio(c);
  if (cmd == "rpm") return rpm_query(c);
  if (cmd == "volname") return volname(c);
  return std::nullopt;
}
