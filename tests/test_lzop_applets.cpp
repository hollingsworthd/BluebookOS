#include "core/hash.hpp"
#include "fs/vfs.hpp"
#include "kernel/applets.hpp"

#include <cassert>
#include <cstdlib>
#include <iostream>

int main() {
  using std::string;
  VFS fs;
  const string cwd = "/home/user";
  assert(is_ok(fs.mkdir(cwd, true).err));
  auto run = [&](std::vector<string> args, const string& input = "", bool success = true) {
    auto result = lzop_applets(args, fs, cwd, input);
    assert(result);
    if ((result->code == 0) != success) {
      for (auto& arg : args) std::cerr << arg << ' ';
      for (auto& error : result->errors) std::cerr << error;
      std::abort();
    }
    assert(result->output.size() <= 1);
    return result->output.empty() ? string{} : result->output.front();
  };

  assert(!lzop_applets({"other"}, fs, cwd, ""));
  for (string app : {"lzop", "unlzop", "lzopcat"})
    assert(run({app, "--help"}).starts_with("Usage: " + app));

  // Independent LZO1X vector. Three literals followed by a 27-byte copy at
  // distance 3. Header, compressed and expanded data have separate CRC32s.
  ByteVec encoded;
  assert(hex_decode("894c5a4f000d0a1a0a103020a00940010503001300000081a40000000000000000"
                    "03666f6fe050e2d90000001e0000000a48b1fc81a0a6f95e1461626339080011000000000000",
                    encoded));
  string fixture(encoded.begin(), encoded.end());
  const string expected = "abcabcabcabcabcabcabcabcabcabc";
  assert(run({"lzopcat"}, fixture) == expected);
  assert(run({"unlzop", "-c"}, fixture + fixture) == expected + expected);
  for (size_t i = 0; i < fixture.size(); ++i)
    run({"lzop", "-t"}, fixture.substr(0, i), false);
  for (size_t i : {0, 2, 30, 37, 41, 45, 49, 53, 58, 70}) {
    auto corrupt = fixture;
    corrupt[i] ^= char(0x80);
    run({"lzopcat"}, corrupt, false);
  }
  assert(run({"lzopcat"}, run({"lzop", "-c"})).empty());
  string data;
  for (int i = 0; i < 600000; ++i) data += char(i);
  auto packed = run({"lzop", "-c"}, data);
  assert(packed.size() < data.size() && packed.starts_with("\x89LZO"));
  assert(run({"lzop", "-dc"}, packed) == data);
  assert(run({"unlzop", "-t"}, packed).empty());
  // Corrupt the first compressed token, leaving all framing intact.
  auto invalid = packed;
  invalid.replace(50, 3, "\x11\x00\x00", 3);
  run({"lzopcat"}, invalid, false);
  invalid = packed;
  invalid[38] = 5; // A declared block above the 64 MiB expansion limit.
  run({"lzopcat"}, invalid, false);
  assert(run({"lzopcat"}, run({"lzop"}, "abc")) == "abc");

  assert(is_ok(fs.write(cwd + "/x", {0,128,255}, Create::May, false).err));
  run({"lzop", "x"});
  assert(fs.exists(cwd + "/x") && fs.exists(cwd + "/x.lzo"));
  run({"unlzop", "x.lzo"}, "", false);
  assert(fs.exists(cwd + "/x.lzo"));
  run({"unlzop", "-fU", "x.lzo"});
  assert(!fs.exists(cwd + "/x.lzo"));
  assert(fs.read(cwd + "/x").value == ByteVec({0,128,255}));
  run({"lzop", "-f", "-o", "x", "x"}, "", false);
  run({"unlzop", "-o", "unpacked", "-"}, fixture);
  assert(fs.read_text(cwd + "/unpacked").value == expected);
  assert(!fs.exists(cwd + "/foo"));
  assert(is_ok(fs.write(cwd + "/bad.lzo", {0}, Create::May, false).err));
  run({"unlzop", "-U", "bad.lzo"}, "", false);
  assert(fs.exists(cwd + "/bad.lzo") && !fs.exists(cwd + "/bad"));
}
