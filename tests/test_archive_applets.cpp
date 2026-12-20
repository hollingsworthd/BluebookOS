#include "kernel/applets.hpp"
#include "core/hash.hpp"
#include "fs/vfs.hpp"

#include <cassert>
#include <cstdio>
#include <iostream>

int main() {
  VFS fs;
  const std::string cwd = "/home/user";
  assert(is_ok(fs.mkdir(cwd, true).err));
  auto run = [&](std::vector<std::string> args, const std::string& input = "", bool success = true) {
    auto result = archive_applets(args, fs, cwd, input);
    assert(result);
    if ((result->code == 0) != success) {
      std::cerr << "unexpected code " << result->code << " for";
      for (auto& arg : args) std::cerr << ' ' << arg;
      for (auto& line : result->output) std::cerr << '\n' << line;
      std::cerr << '\n';
      std::exit(1);
    }
    assert(result->output.size() <= 1);
    return result->output.empty() ? std::string{} : result->output.front();
  };

  assert(!archive_applets({"other"}, fs, cwd, ""));
  assert(run({"md5sum"}, "abc") == "900150983cd24fb0d6963f7d28e17f72  -\n");
  assert(run({"sha1sum"}, "abc") == "a9993e364706816aba3e25717850c26c9cd0d89d  -\n");
  assert(run({"sha256sum"}, "abc") ==
    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  -\n");
  assert(run({"sha512sum"}, "abc") ==
    "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
    "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f  -\n");
  assert(run({"sha3sum", "-a", "256"}, "abc") ==
    "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532  -\n");
  assert(run({"cksum"}, "abc") == "1219131554 3\n");
  assert(run({"sum"}, "abc") == "16556     1\n");
  assert(run({"sum", "-s"}, "abc") == "294 1\n");
  assert(is_ok(fs.write(cwd + "/x", {'a','b','c'}, Create::May, false).err));
  auto sums = run({"sha256sum", "x"});
  assert(run({"sha256sum", "-c"}, sums) == "x: OK\n");
  sums[0] = '0';
  assert(run({"sha256sum", "-c"}, sums, false) == "x: FAILED\n");
  run({"md5sum", "-c"}, "bad\n", false);
  run({"md5sum", "nonexistent"}, "", false);

  std::string binary("abc\0xyz", 7);
  binary.append(100000, '\xff');
  for (std::string cmd : {"gzip", "bzip2", "xz", "lzma"}) {
    auto data = run({cmd, "-1c"}, binary);
    assert(run({cmd, "-dc"}, data) == binary);
    assert(run({cmd, "-t"}, data).empty());
    run({cmd, "-dc"}, data.substr(0, data.size() / 2), false);
    if (cmd != "lzma") assert(run({cmd, "-dc"}, data + data) == binary + binary);
  }
  run({"gzip", "-k", "x"});
  assert(fs.exists(cwd + "/x"));
  assert(run({"zcat", "x.gz"}) == "abc");
  run({"gunzip", "x.gz"}, "", false);
  assert(fs.exists(cwd + "/x.gz"));
  run({"gunzip", "-f", "x.gz"});
  assert(!fs.exists(cwd + "/x.gz") && fs.read_text(cwd + "/x").value == "abc");
  run({"gunzip", "x"}, "", false);

  assert(run({"uncompress", "-c"}, "\x1f\x9d\x90\x61\xc4\x8c\x01") == "abc");
  assert(is_ok(fs.mkdir(cwd + "/tree/empty", true).err));
  assert(is_ok(fs.write(cwd + "/tree/bin", {0,1,255}, Create::May, false).err));
  assert(is_ok(fs.chmod(cwd + "/tree/bin", 0751).err));
  assert(is_ok(fs.mkdir(cwd + "/out", true).err));
  run({"tar", "czf", "a.tgz", "tree", "x"});
  assert(run({"tar", "-tf", "a.tgz"}) == "tree/\ntree/bin\ntree/empty/\nx\n");
  assert(run({"tar", "-xzOf", "a.tgz", "x"}) == "abc");
  run({"tar", "-xzf", "a.tgz", "-C", "out", "tree"});
  assert(fs.exists(cwd + "/out/tree/empty"));
  assert(!fs.exists(cwd + "/out/x"));
  assert(fs.read(cwd + "/out/tree/bin").value == ByteVec({0,1,255}));
  assert(fs.stat(cwd + "/out/tree/bin").value.mode == 0751);
  for (std::string opt : {"-cf", "-cjf", "-cJf"}) {
    auto archive = run({"tar", opt, "-", "tree/bin"});
    assert(run({"tar", "-tf", "-"}, archive) == "tree/bin\n");
    run({"tar", "-xf", "-", "--strip-components=1", "-C", "out"}, archive);
    assert(fs.read(cwd + "/out/bin").value == ByteVec({0,1,255}));
  }
  run({"tar", "-xf", "-"}, "bad", false);
  run({"tar", "-cf", "-", "../user/x"}, "", false);
  run({"tar", "-tf", "missing"}, "", false);
  run({"tar", "-cf", "x", "x"}, "", false);
  assert(fs.read_text(cwd + "/x").value == "abc");

  // A late unsafe entry must fail the entire validation pass before creating
  // even the first file. Recompute the header checksum after changing it.
  const auto two = run({"tar", "-cf", "-", "x", "tree/bin"});
  for (auto path : {"../other", "/outside"}) {
    auto bad = two;
    size_t start = bad.find("tree/bin");
    assert(start != bad.npos && start % 512 == 0 && start + 512 <= bad.size());
    bad.replace(start, 8, path);
    bad.replace(start+148, 8, 8, ' ');
    unsigned checksum = 0;
    for (size_t i = start; i < start+512; ++i) checksum += (unsigned char)bad[i];
    std::snprintf(bad.data() + start+148, 8, "%06o", checksum);
    auto before = fs.epoch();
    run({"tar", "-xf", "-", "-C", "out"}, bad, false);
    assert(fs.epoch() == before);
  }
  auto cpio = run({"cpio", "-o", "-H", "newc"}, "tree\ntree/bin\nx\n");
  assert(cpio.starts_with("070701"));
  assert(run({"cpio", "-it"}, cpio) == "tree\ntree/bin\nx\n");
  run({"ar", "rc", "lib.a", "x", "tree/bin"});
  assert(run({"ar", "t", "lib.a"}) == "x\nbin\n");
  assert(run({"ar", "p", "lib.a", "x"}) == "abc");
  run({"ar", "d", "lib.a", "bin"});
  assert(run({"ar", "t", "lib.a"}) == "x\n");

  // Independently generated DEFLATE ZIP, single member "folder/x".
  ByteVec zip;
  assert(hex_decode("504b0304140000000800d69d935dc2412435050000000300000008000000666f"
                    "6c6465722f784b4c4a0600504b01021403140000000800d69d935dc241243505"
                    "00000003000000080000000000000000000000800100000000666f6c6465722f"
                    "78504b05060000000001000100360000002b0000000000", zip));
  std::string zip_data(zip.begin(), zip.end());
  assert(run({"unzip", "-p", "-"}, zip_data) == "abc");
  run({"unzip", "-", "-d", "zipped"}, zip_data);
  assert(fs.read_text(cwd + "/zipped/folder/x").value == "abc");
  for (std::string name : {"../bad/x", "/badfile", "C:/bad/x", "dir/../x"}) {
    auto bad = zip_data;
    bad.replace(bad.find("folder/x"), 8, name);
    bad.replace(bad.find("folder/x"), 8, name);
    auto epoch = fs.epoch();
    run({"unzip", "-", "-d", "out"}, bad, false);
    assert(fs.epoch() == epoch);
  }
  zip_data[39] ^= 1;
  run({"unzip", "-t", "-"}, zip_data, false);

  for (std::string name : {"tar", "ar", "cpio", "unzip", "dpkg-deb", "rpm2cpio", "rpm", "volname",
       "gzip", "gunzip", "zcat", "bzip2", "bunzip2", "bzcat", "xz", "unxz", "xzcat",
       "lzma", "unlzma", "lzcat", "lzmacat", "uncompress", "md5sum", "sha1sum",
       "sha256sum", "sha512sum", "sha3sum", "cksum", "sum"})
    assert(run({name, "--help"}).starts_with("Usage: " + name + " "));

  auto write = [&](std::string name, std::string text) {
    assert(is_ok(fs.write(cwd + "/" + name, ByteVec(text.begin(), text.end()),
                          Create::May, true).err));
  };
  write("debian-binary", "2.0\n");
  write("control", "Package: test\nDescription: sample\n continued\n");
  run({"tar", "-czf", "control.tar.gz", "./control"});
  run({"tar", "-cJf", "data.tar.xz", "./x"});
  run({"ar", "rc", "sample.deb", "debian-binary", "control.tar.gz", "data.tar.xz"});
  assert(run({"dpkg-deb", "-f", "sample.deb", "Package"}) == "test\n");
  assert(run({"dpkg-deb", "-c", "sample.deb"}).find("./x") != std::string::npos);
  run({"dpkg-deb", "-x", "sample.deb", "pkg"});
  assert(fs.read_text(cwd + "/pkg/x").value == "abc");
  run({"dpkg-deb", "-e", "sample.deb"});
  assert(fs.read_text(cwd + "/DEBIAN/control").value.starts_with("Package: test"));
  run({"dpkg-deb", "-c", "lib.a"}, "", false);
  // The RPM lead and two empty headers precede a compressed cpio payload.
  std::string lead = "\xed\xab\xee\xdb\x03";
  lead.resize(96, 0);
  std::string header = "\x8e\xad\xe8\x01";
  header.resize(16, 0);
  auto rpm = lead + header + header + run({"gzip", "-c"}, cpio);
  assert(run({"rpm2cpio"}, rpm) == cpio);
  run({"rpm2cpio"}, cpio, false);

  // The signature data needs seven bytes of padding before the main header.
  auto be = [](uint32_t value) {
    std::string bytes;
    for (int n : {24,16,8,0}) bytes += char(value >> n);
    return bytes;
  };
  std::string tags, values;
  auto tag = [&](int number, int type, int count, std::string data) {
    tags += be(number) + be(type) + be(values.size()) + be(count);
    values += data;
  };
  using namespace std::string_literals;
  tag(1000, 6, 1, "sample\0"s);
  tag(1001, 6, 1, "1.0\0"s);
  tag(1002, 6, 1, "5\0"s);
  tag(1022, 6, 1, "noarch\0"s);
  auto index = values.size();
  tag(1116, 4, 2, be(1) + be(0));
  tag(1117, 8, 2, "sample\0config\0"s);
  tag(1118, 8, 2, "/etc/\0/usr/bin/\0"s);
  auto prefix = lead + header.substr(0,12) + be(1) + std::string(8,0) +
                header.substr(0,8) + be(tags.size()/16) + be(values.size()) + tags;
  write("sample.rpm", prefix + values);
  auto epoch = fs.epoch();
  assert(run({"rpm", "-qp", "sample.rpm"}) == "sample-1.0-5.noarch\n");
  assert(run({"rpm", "-qlp", "sample.rpm"}) == "/usr/bin/sample\n/etc/config\n");
  run({"rpm", "-i", "sample.rpm"}, "", false);
  run({"rpm", "-qp", "-"}, prefix, false);
  values.replace(index, 4, be(0xffffffff));
  run({"rpm", "-qlp", "-"}, prefix + values, false);
  assert(fs.epoch() == epoch);

  std::string iso(18 * 2048, 0);
  iso.replace(16*2048+1, 6, "CD001\x01");
  iso.replace(17*2048, 7, "\x01" "CD001\x01");
  iso.replace(17*2048+40, 32, "BLUEBOOKOS" + std::string(22, ' '));
  write("test.iso", iso);
  assert(run({"volname", "test.iso"}) == "BLUEBOOKOS\n");
  run({"volname", "-"}, iso.substr(0, 17*2048), false);
  run({"volname", "x"}, "", false);

  write("café.txt", "coffee");
  auto unicode = run({"tar", "-cf", "-", "café.txt"});
  assert(run({"tar", "-tf", "-"}, unicode) == "café.txt\n");
}
