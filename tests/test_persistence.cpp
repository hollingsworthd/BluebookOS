#include "fs/persist.hpp"
#include "util/utf8.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

int main() {
  char path[] = "/tmp/bluebookos-store-XXXXXX";
  int fd = mkstemp(path);
  assert(fd >= 0);
  close(fd);
  {
    VFS fs;
    Persist db;
    assert(is_ok(db.open(path)) && is_ok(db.load(fs)));
    assert(is_ok(fs.write("/a/x", {'1'}, Create::May, true).err));
    assert(is_ok(fs.write("/b/y", {'2'}, Create::May, true).err));
    assert(is_ok(db.flush(fs)));
    assert(is_ok(fs.rename("/a/x", "/b/y").err));
    assert(is_ok(fs.write("/a/x", {'3'}, Create::May, false).err));
    assert(is_ok(fs.rename("/a", "/c").err));
    assert(is_ok(fs.chmod("/c/x", 0700).err));
    assert(is_ok(db.flush(fs)));
    auto before = sqlite3_total_changes64(db.db().handle());
    assert(is_ok(fs.touch("/c/x", 123).err));
    assert(is_ok(db.flush(fs)));
    // Touching one file must not checkpoint the whole tree.
    assert(sqlite3_total_changes64(db.db().handle()) - before < 5);
    assert(is_ok(fs.remove("/b", true).err));
    assert(db.flush(fs, [] { return Err::Tool; }) == Err::Tool);
    VFS stale;
    Persist second;
    assert(is_ok(second.open(path)) && is_ok(second.load(stale)));
    assert(stale.read_text("/b/y").value == "1");
    assert(is_ok(db.flush(fs)));
    assert(is_ok(stale.mkdir("/stale", false).err));
    assert(second.flush(stale) == Err::Conflict);
    assert(is_ok(second.refresh(stale)) && !stale.exists("/stale") && !stale.exists("/b"));
    assert(is_ok(stale.mkdir("/shared", false).err) && is_ok(second.flush(stale)));
#ifndef BLUEBOOKOS_WASM
    assert(is_ok(db.refresh(fs)) && fs.exists("/shared"));
#endif
  }
  {
    VFS restored;
    Persist db;
    assert(is_ok(db.open(path)) && is_ok(db.load(restored)));
    assert(!restored.exists("/a") && !restored.exists("/b") && !restored.exists("/stale"));
    assert(restored.read_text("/c/x").value == "3");
    auto n = restored.stat("/c/x");
    assert(n.value.mode == 0700 && n.value.mtime == 123);
    assert(is_ok(restored.write("/next", {}, Create::May, false).err));
    assert(restored.read_text("/c/x").value == "3");
  }
  std::remove(path);
  assert(is_valid_utf8("café🌑"));
  for (const auto& invalid : {"\xc0\x80","\xe0\x80\x80","\xed\xa0\x80","\xf4\x90\x80\x80","\xf5\x80\x80\x80"})
    assert(!is_valid_utf8(invalid));
}
