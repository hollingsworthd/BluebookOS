#include "util/path.hpp"
#include "fs/vfs.hpp"
#include "core/hash.hpp"
#include "core/time.hpp"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <string>
#include <utility>

static void check(Err e, Err expected, const std::string& what) {
  if (e != expected) {
    std::cerr << "FAIL " << what << ": expected " << (int)expected
              << " got " << (int)e << "\n";
    std::exit(1);
  }
}

static void check_index(VFS& fs) {
  size_t linked = 0;
  for (const auto& [parent, entries] : fs.children()) {
    assert(fs.get_node(parent).id == parent);
    assert(fs.get_node(parent).kind == NodeKind::Dir);
    std::string previous;
    for (NodeId id : entries) {
      const Node& child = fs.get_node(id);
      assert(child.id == id && child.parent == parent);
      assert(previous < child.name);
      previous = child.name;
      ++linked;
    }
  }
  assert(linked + 1 == fs.nodes().size());
}

static void test_directory_index() {
  VFS fs;
  std::vector<std::string> files;
  for (int i = 0; i < 256; ++i) {
    auto path = "/var/cache/file_" + std::to_string((i * 131) % 256);
    assert(fs.write(path, {uint8_t(i)}, Create::May, true).err == Err::Ok);
    files.push_back(std::move(path));
  }
  check_index(fs);
  for (size_t i = 0; i < files.size(); ++i)
    assert(fs.read(files[i]).value == ByteVec{uint8_t(i)});
  assert(!fs.exists("/var/cache/file_1000"));
  assert(!fs.exists("/var/cache/a") && !fs.exists("/var/cache/z"));
  auto listing = fs.list("/var/cache");
  assert(listing.value.size() == files.size());
  assert(std::is_sorted(listing.value.begin(), listing.value.end(),
                        [](const DirEnt& a, const DirEnt& b) { return a.name < b.name; }));

  // A normalized rename onto itself must preserve the file and its ID.
  NodeId id = fs.resolve(files[0]).value;
  auto epoch = fs.epoch();
  assert(fs.rename(files[0], "/var/cache/./file_0").err == Err::Ok);
  assert(fs.epoch() == epoch && fs.resolve(files[0]).value == id);
  assert(fs.read(files[0]).value == ByteVec{0});
  assert(fs.rename(files[0], files[1]).err == Err::Ok);
  assert(!fs.exists(files[0]) && fs.resolve(files[1]).value == id);
  assert(fs.rename(files[1], "/var/cache/z").err == Err::Ok);
  assert(!fs.exists(files[1]) && fs.resolve("/var/cache/z").value == id);
  assert(fs.write("/bin/a", {'x'}, Create::May, true).err == Err::Ok);
  assert(fs.rename("/var/cache/z", "/bin/a").err == Err::Ok);
  assert(fs.resolve("/bin/a").value == id && !fs.exists("/var/cache/z"));
  assert(fs.rename("/var", "/var/cache/moved").err == Err::InvalidPath);
  assert(fs.rename("/var/cache", "/bin").err == Err::NotEmpty);
  assert(fs.rename("/var/cache", "/bin/sub").err == Err::Ok);
  assert(fs.exists("/bin/sub/file_1") && !fs.exists("/var/cache"));
  check_index(fs);

  // Simulate unordered database rows, including a file loaded before its
  // parent directory. Checkout replaces a VFS by moving the rebuilt tree.
  VFS restored;
  restored.restore_begin();
  auto link = [&](const Node& n) {
    restored.restore_insert(n);
    if (n.parent) restored.restore_link(n.parent, n.id);
  };
  for (const auto& [key, node] : fs.nodes()) if (node.kind == NodeKind::File) link(node);
  for (const auto& [key, node] : fs.nodes()) if (node.kind == NodeKind::Dir) link(node);
  assert(!restored.epoch());
  fs = std::move(restored);
  check_index(fs);
  assert(fs.read("/bin/a").value == ByteVec{0});
  assert(fs.read("/bin/sub/file_1").err == Err::Ok);
  assert(fs.remove("/bin/sub/file_1", false).err == Err::Ok);
  assert(!fs.exists("/bin/sub/file_1"));
  assert(fs.remove("/bin", true).err == Err::Ok);
  assert(!fs.exists("/bin/a"));
  assert(fs.write("/bin/a", {'b'}, Create::May, true).err == Err::Ok);
  assert(fs.read_text("/bin/a").value == "b");
  check_index(fs);
  fs.restore_begin();
  check_index(fs);
  assert(!fs.exists("/bin/a"));
}

int main() {
  VFS vfs;
  test_directory_index();
  assert(vfs.read_text("/proc/mounts").value == "root / vfs rw 0 0\nproc /proc proc rw 0 0\n");
  assert(vfs.write("/binary", {0xff}, Create::May, true).err == Err::Ok);
  assert(vfs.read_text("/binary").err == Err::InvalidUtf8);
  assert(vfs.read("/binary").value == ByteVec{0xff});

  // normalize
  assert(normalize_path("/a//b/./c/../d") == "/a/b/d");
  assert(normalize_path("a/b") == "/a/b");
  assert(normalize_path("/") == "/");
  std::cout << "normalize OK\n";

  // mkdir + write + read
  {
    auto r = vfs.mkdir("/home", false);
    check(r.err, Err::Ok, "mkdir /home");
    auto r2 = vfs.mkdir("/home/user", false);
    check(r2.err, Err::Ok, "mkdir /home/user");
    // recursive
    auto r3 = vfs.mkdir("/a/b/c", true);
    check(r3.err, Err::Ok, "mkdir /a/b/c recursive");
    // exists
    assert(vfs.exists("/home/user"));
    assert(!vfs.exists("/nope"));
  }

  // write file
  {
    std::string text = "hello vfs";
    auto r = vfs.write("/home/user/note.txt",
                       ByteVec(text.begin(), text.end()), Create::May, true);
    check(r.err, Err::Ok, "write note.txt");
    assert(r.value.id != 0);
    auto rd = vfs.read("/home/user/note.txt");
    check(rd.err, Err::Ok, "read note.txt");
    assert(std::string(rd.value.begin(), rd.value.end()) == text);
    auto rt = vfs.read_text("/home/user/note.txt");
    check(rt.err, Err::Ok, "read_text note.txt");
    assert(rt.value == text);
  }

  // list
  {
    auto r = vfs.list("/home/user");
    check(r.err, Err::Ok, "list /home/user");
    assert(r.value.size() == 1);
    assert(r.value[0].name == "note.txt");
    assert(r.value[0].kind == NodeKind::File);
  }

  // stat
  {
    auto r = vfs.stat("/home/user/note.txt");
    check(r.err, Err::Ok, "stat note.txt");
    assert(r.value.size == (int64_t)std::string("hello vfs").size());
  }

  // rename
  {
    auto r = vfs.rename("/home/user/note.txt", "/home/user/memo.txt");
    check(r.err, Err::Ok, "rename");
    assert(vfs.exists("/home/user/memo.txt"));
    assert(!vfs.exists("/home/user/note.txt"));
    auto rd = vfs.read("/home/user/memo.txt");
    check(rd.err, Err::Ok, "read after rename");
    assert(std::string(rd.value.begin(), rd.value.end()) == "hello vfs");
  }

  // remove
  {
    auto r = vfs.remove("/home/user/memo.txt", false);
    check(r.err, Err::Ok, "remove file");
    assert(!vfs.exists("/home/user/memo.txt"));
  }

  // remove non-empty dir without recursive -> NotEmpty
  {
    vfs.mkdir("/dir/inner", true);
    vfs.write("/dir/inner/f.txt", ByteVec{1,2,3}, Create::May, true);
    auto r = vfs.remove("/dir", false);
    check(r.err, Err::NotEmpty, "remove non-empty dir no recursive");
    auto r2 = vfs.remove("/dir", true);
    check(r2.err, Err::Ok, "remove dir recursive");
    assert(!vfs.exists("/dir"));
  }

  check(vfs.remove("/home/..", true).err, Err::InvalidPath, "refuse normalized root");
  assert(vfs.exists("/home/user"));

  // chmod
  {
    vfs.write("/home/user/chmod.txt", ByteVec{'x'}, Create::May, true);
    auto r = vfs.chmod("/home/user/chmod.txt", 0600);
    check(r.err, Err::Ok, "chmod");
    auto s = vfs.stat("/home/user/chmod.txt");
    check(s.err, Err::Ok, "stat after chmod");
    assert(s.value.mode == 0600);
  }

  // epoch bumps on mutation
  {
    uint64_t e0 = vfs.epoch();
    vfs.write("/home/user/e.txt", ByteVec{'a'}, Create::May, true);
    assert(vfs.epoch() > e0);
  }

  std::cout << "test_vfs: PASS\n";
  return 0;
}
