#include "kernel/applets.hpp"
#include "fs/vfs.hpp"

#include <cassert>
#include <iostream>

int main() {
  VFS fs;
  const std::string cwd = "/home/user";
  assert(is_ok(fs.mkdir(cwd, true).err));
  auto run = [&](std::vector<std::string> args, std::string input = "", bool success = true) {
    auto result = file_applets(args, fs, cwd, input);
    assert(result);
    if ((result->code == 0) != success) {
      std::cerr << "Unexpected exit " << result->code << " for";
      for (auto& arg : args) std::cerr << " " << arg;
      for (auto& line : result->output) std::cerr << "\n" << line;
      std::cerr << "\n";
      std::exit(1);
    }
    assert(result->output.size() <= 1);
    return result->output.empty() ? std::string{} : result->output.front();
  };
  auto fail = [&](std::vector<std::string> args) { run(args, "", false); };

  assert(!file_applets({"other"}, fs, cwd, ""));
  assert(run({"pwd"}) == "/home/user\n");
  assert(run({"dirname", "a/b/c///", "foo", "/"}) == "a/b\n.\n/\n");
  assert(run({"basename", "./a/hi.txt/", ".txt"}) == "hi\n");
  assert(run({"basename", "-s", ".txt", "a/hi.txt", "/b.txt"}) == "hi\nb\n");

  fail({"mkdir", "work/sub"});
  run({"mkdir", "-pm750", "work/sub", "empty"});
  run({"mkdir", "-p", "work/sub"});
  run({"touch", "work/.dot", "work/sub/empty"});
  run({"touch", "-c", "absent"});
  assert(!fs.exists(cwd + "/absent"));
  run({"dd", "of=work/test.txt", "status=none"}, "hello");
  run({"touch", "-d", "@1234", "work/test.txt"});
  run({"touch", "-r", "work/test.txt", "work/sub"});
  assert(run({"stat", "-c", "%a %A %Y", "work/sub"}) == "750 drwxr-x--- 1234\n");
  assert(run({"stat", "-c", "%s %n", "work/test.txt"}) == "5 work/test.txt\n");
  assert(run({"realpath", "work/../work/sub"}) == "/home/user/work/sub\n");
  assert(run({"readlink", "-fn", "work/test.txt"}) == "/home/user/work/test.txt");
  fail({"readlink", "work/test.txt"});

  assert(run({"ls", "-1p", "work"}) == "sub/\ntest.txt\n");
  assert(run({"ls", "-A", "work"}) == ".dot\nsub\ntest.txt\n");
  assert(run({"ls", "-lR", "work"}).find("work/sub:") != std::string::npos);
  assert(run({"ls", "-d", "work"}) == "work\n");
  assert(run({"find", "work", "-type", "f", "-iname", "*.TXT"}) == "work/test.txt\n");
  assert(run({"find", "work", "-maxdepth", "1", "-type", "d"}) == "work\nwork/sub\n");
  assert(run({"find", "work", "(", "-name", "*.txt", "-o", "-size", "+3c", ")", "-print0"}) ==
         std::string("work/test.txt\0", 14));
  assert(run({"du", "-sb", "work"}) == "5\twork\n");
  assert(run({"df", "-h"}).find("vfs") != std::string::npos);
  assert(run({"find", "work", "-name", "sub", "-prune", "-o", "-type", "f", "-print"}) ==
         "work/.dot\nwork/test.txt\n");
  fail({"find", "work", "-delete", "-invalid"});
  assert(fs.exists(cwd + "/work/test.txt"));
  run({"chmod", "-R", "go-rwx,u+X", "work"});
  assert(run({"stat", "-c", "%a", "work/sub", "work/test.txt"}) == "700\n600\n");
  fail({"chmod", "999", "work"});
  fail({"cp", "work", "backup"});
  fail({"cp", "-R", "work", "work/sub/same"});
  fail({"mv", "work/test.txt", "work/test.txt"});
  run({"cp", "-a", "work", "backup"});
  assert(run({"stat", "-c", "%a %Y", "backup/test.txt"}) == "600 1234\n");
  run({"mv", "backup/test.txt", "empty"});
  assert(!fs.exists(cwd + "/backup/test.txt"));
  assert(fs.read_text(cwd + "/empty/test.txt").value == "hello");
  run({"install", "-Dm755", "empty/test.txt", "bin/hi"});
  assert(run({"stat", "-c", "%a %s", "bin/hi"}) == "755 5\n");
  run({"install", "-d", "-m", "700", "bin/dir"});
  run({"truncate", "-s", "2", "bin/hi"});
  run({"truncate", "-s", "+2", "bin/hi"});
  assert(fs.read(cwd + "/bin/hi").value == ByteVec({'h', 'e', 0, 0}));
  run({"dd", "of=bin/hi", "bs=1", "skip=1", "seek=1", "count=2", "conv=notrunc"}, "abc");
  assert(run({"dd", "if=bin/hi", "bs=3", "count=1"}) == "hbc");
  fail({"dd", "of=bin/hi", "seek=999999999999999"});
  fail({"truncate", "-s", "99999999999999999999", "bin/hi"});
  assert(fs.read(cwd + "/bin/hi").value == ByteVec({'h', 'b', 'c', 0}));
  run({"fsync", "-d", "bin/hi"});
  fail({"fsync", "bin/missing"});
  assert(run({"getopt", "-o", "ab:", "-l", "file:,dry-run", "--", "-ab", "hi there",
              "--file=note", "--dry-run", "other"}) == " -a -b 'hi there' --file 'note' --dry-run -- 'other'\n");
  fail({"getopt", "-o", "a:", "--", "-a"});
  assert(run({"ed", "-s", "bin/text"}, "a\none\ntwo\n.\n1i\nzero\n.\n2d\n,s/two/2/\n,p\nwq\n") ==
         "zero\n2\n");
  assert(fs.read_text(cwd + "/bin/text").value == "zero\n2\n");
  run({"ed", "-s", "bin/text"}, "!echo denied\n", false);
  run({"dd", "of=bin/target"}, "zero\nnumber two");
  auto diff = text_applets({"diff", "-u", "bin/text", "bin/target"}, fs, cwd, "");
  assert(diff && diff->code == 1 && diff->output.size() == 1);
  auto changes = diff->output[0];
  run({"patch", "--dry-run", "-p0"}, changes);
  assert(fs.read_text(cwd + "/bin/text").value == "zero\n2\n");
  run({"patch", "-p0"}, changes + "--- a\n+++ b\n@@ -1 +1 @@\n-x\n+y\n", false);
  assert(fs.read_text(cwd + "/bin/text").value == "zero\n2\n");
  run({"patch", "-p0"}, changes);
  assert(fs.read_text(cwd + "/bin/text").value == "zero\nnumber two");
  run({"patch", "-R", "bin/text"}, changes);
  assert(fs.read_text(cwd + "/bin/text").value == "zero\n2\n");
  run({"patch", "-p1"}, "--- /dev/null\n+++ b/bin/created\n@@ -0,0 +1 @@\n+ok\n");
  assert(fs.read_text(cwd + "/bin/created").value == "ok\n");
  run({"patch", "-p1"}, "--- a/bin/created\n+++ /dev/null\n@@ -1 +0,0 @@\n-ok\n");
  assert(!fs.exists(cwd + "/bin/created"));

  auto tmp = run({"mktemp"});
  assert(tmp.starts_with("/tmp/") && tmp.back() == '\n');
  tmp.pop_back();
  assert(fs.stat(tmp).value.mode == 0600);
  auto tmpdir = run({"mktemp", "-d", "-p", "bin", "dir.XXXXXX"});
  assert(tmpdir.starts_with("bin/dir."));
  tmpdir.pop_back();
  assert(fs.stat(cwd + "/" + tmpdir).value.mode == 0700);
  fail({"unlink", "bin/dir"});
  run({"unlink", tmp});
  assert(!fs.exists(tmp));
  fail({"rmdir", "bin/hi"});
  fail({"rmdir", "bin"});
  fail({"rm", "empty"});
  fail({"rm", "-rf", "/"});
  fail({"rm", "-rf", ""});
  fail({"rm", "-rf", "."});
  fail({"rm", "--unknown", "bin/hi"});
  assert(fs.exists(cwd + "/bin/hi"));
  run({"rmdir", tmpdir, "bin/dir"});
  run({"rm", "-rf", "bin", "absent", "empty", "backup"});
  run({"find", "work", "-name", "*.txt", "-delete", "-type", "f"});
  assert(!fs.exists(cwd + "/work/test.txt") && fs.exists(cwd + "/work/sub"));
  run({"rm", "-r", "work"});
  assert(fs.list(cwd).value.empty());
  std::cout << "test_file_applets: PASS\n";
}
