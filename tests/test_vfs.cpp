#include "util/path.hpp"
#include "fs/vfs.hpp"
#include "core/hash.hpp"
#include "core/time.hpp"
#include <cassert>
#include <iostream>
#include <string>

static void check(Err e, Err expected, const std::string& what) {
  if (e != expected) {
    std::cerr << "FAIL " << what << ": expected " << (int)expected
              << " got " << (int)e << "\n";
    std::exit(1);
  }
}

int main() {
  VFS vfs;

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
