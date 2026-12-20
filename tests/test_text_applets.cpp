#include "fs/vfs.hpp"
#include "kernel/applets.hpp"

#include <cassert>
#include <iostream>
#include <string>
#include <vector>

using std::string;
using Args = std::vector<string>;

int main() {
  VFS fs;
  assert(is_ok(fs.mkdir("/work", false).err));
  auto put = [&](const string& file, const string& text) {
    auto result = fs.write("/work/" + file, ByteVec(text.begin(), text.end()), Create::May, true);
    assert(is_ok(result.err));
  };
  auto run = [&](Args args, string input = "", int status = 0) {
    auto reply = text_applets(args, fs, "/work", input);
    assert(reply && reply->output.size() <= 1);
    string output = reply->output.empty() ? "" : reply->output[0];
    if (reply->code != status) {
      std::cerr << args[0] << ": expected " << status << ", got " << reply->code << ": " << output << '\n';
      std::abort();
    }
    return output;
  };
  assert(!text_applets({"unknown"}, fs, "/", ""));
  const string data = "apple,10\nberry,2\nApple,5\n";
  put("data", data);
  put("last", "last");
  put("dir/file", "needle\n");
  assert(run({"cat", "data", "-", "/work/last"}, "mid\n") == data + "mid\nlast");
  assert(run({"cat", "-n", "last"}) == "     1\tlast");
  assert(run({"catv", "-te"}, "\ta\1\n") == "^Ia^A$\n");
  assert(run({"nl", "-ba", "-w2", "-s.", "-v3"}, "a\n\n") == " 3.a\n 4.\n");
  assert(run({"less", "data"}) == data);
  assert(run({"more", "last"}) == "last");
  assert(run({"head", "-2", "data"}) == "apple,10\nberry,2\n");
  assert(run({"head", "-n", "-1"}, "a\nb\nc") == "a\nb\n");
  assert(run({"tail", "-n+2", "data"}) == "berry,2\nApple,5\n");
  assert(run({"tail", "-n", "2"}, "a\nb\nc") == "b\nc");
  assert(run({"tail", "-c2", "last"}) == "st");
  assert(run({"tail", "-n0"}, "a\nb\n").empty());
  assert(run({"wc", "data"}) == "3 3 25 data\n");
  assert(run({"wc", "-clmw"}, "a β\nhello") == "1 3 9 10\n");
  assert(run({"rev"}, "é🙂a\n") == "a🙂é\n");
  assert(run({"tac"}, "a\nb\nc\n") == "c\nb\na\n");
  assert(run({"cut", "-d,", "-f2", "data"}) == "10\n2\n5\n");
  assert(run({"cut", "-c", "1,3-4"}, "éabc\n") == "ébc\n");
  assert(run({"cut", "-s", "-d:", "-f2-"}, "a:b::c\npass\n") == "b::c\n");
  assert(run({"paste", "-d:", "data", "last"}) == "apple,10:last\nberry,2:\nApple,5:\n");
  assert(run({"paste", "-sd,", "data"}) == "apple,10,berry,2,Apple,5\n");
  assert(run({"paste", "-", "-"}, "1\n2\n3\n") == "1\t2\n3\t\n");
  assert(run({"expand", "-t4"}, "a\tb\n") == "a   b\n");
  assert(run({"unexpand", "-t4"}, "    a\n") == "\ta\n");
  assert(run({"fold", "-sw5"}, "cat dog\n") == "cat \ndog\n");
  assert(run({"tr", "a-z", "A-Z"}, "ab12c\n") == "AB12C\n");
  assert(run({"tr", "-s", "[:space:]", " "}, "a \t\n b") == "a b");
  assert(run({"tr", "-dc", "[:digit:]"}, "a.49b") == "49");
  assert(run({"ts", "-s"}, "x\n") == "00:00:00 x\n");
  assert(run({"tsort"}, "build test\ncompile build\n") == "compile\nbuild\ntest\n");
  assert(!run({"tsort"}, "x y y x\n", 2).empty());

  assert(run({"sort", "-t,", "-k2,2n", "data"}) == "berry,2\nApple,5\napple,10\n");
  assert(run({"sort", "-nru"}, "3\n1\n2\n2\n10\n") == "10\n3\n2\n1\n");
  assert(run({"sort", "-o", "sorted", "data"}).empty());
  assert(run({"sort", "-c", "sorted"}).empty());
  assert(run({"uniq", "-ci"}, "A\na\nb\n") == "      2 A\n      1 b\n");
  assert(run({"uniq", "-d"}, "a\na\nb\n") == "a\n");
  assert(run({"sort"}, run({"shuf", "-i1-5"})) == "1\n2\n3\n4\n5\n");

  assert(run({"grep", "-in", "^apple", "data"}) == "1:apple,10\n3:Apple,5\n");
  assert(run({"grep", "-rc", "needle", "dir"}) == "dir/file:1\n");
  assert(run({"grep", "-nC1", "x"}, "a\nx\nb\nc\nd\nx\n") == "1-a\n2:x\n3-b\n--\n5-d\n6:x\n");
  assert(run({"grep", "-nA2", "x"}, "x\nx\na\nb\nc\n") == "1:x\n2:x\n3-a\n4-b\n");
  assert(run({"grep", "-q", "missing", "data"}, "", 1).empty());
  assert(run({"grep", "-vn", "-e", "berry", "-e", "Apple", "data"}) == "1:apple,10\n");
  assert(run({"egrep", "-o", "[0-9]+", "data"}) == "10\n2\n5\n");
  assert(run({"fgrep", "a.b"}, "a.b\naxb\n") == "a.b\n");
  assert(run({"sed", "-n", "2,$p", "data"}) == "berry,2\nApple,5\n");
  assert(run({"sed", "-E", "s/([a-z]+)/[\\1]/gi"}, "hello world\n") == "[hello] [world]\n");
  assert(run({"sed", "-e", "/berry/d", "-e", "s/,/:/g", "data"}) == "apple:10\nApple:5\n");
  assert(run({"sed", "-i", "s|a|i|", "last"}).empty());
  assert(run({"cat", "last"}) == "list");
  assert(run({"awk", "-F,", "$2 > 4 {print NR, $1, $NF}", "data"}) == "1 apple 10\n3 Apple 5\n");
  assert(run({"awk", "-F,", "BEGIN {sum=0} {sum += $2} END {print sum}", "data"}) == "17\n");
  assert(run({"awk", "-F,", "-v", "k=3", "$1 ~ /berry/ {print toupper($1) \":\" $2 * k}", "data"}) == "BERRY:6\n");
  assert(run({"awk", "NR % 2 == 1", "data"}) == "apple,10\nApple,5\n");
  assert(run({"awk", "/^berry/", "data"}) == "berry,2\n");

  assert(run({"tee", "copy"}, data) == data);
  assert(run({"tee", "-a", "copy"}, "!" ) == "!");
  assert(run({"cat", "copy"}) == data + "!");
  assert(run({"split", "-l", "2", "data", "part"}).empty());
  assert(run({"cat", "partaa", "partab"}) == data);
  assert(run({"unix2dos", "partab"}).empty());
  assert(run({"cat", "partab"}) == "Apple,5\r\n");
  assert(run({"dos2unix", "partab"}).empty());
  assert(run({"cat", "partab"}) == "Apple,5\n");
  assert(run({"dos2unix"}, "\r\nA\r\n") == "\nA\n");
  put("a", "a\nb\n");
  put("b", "a\nc\n");
  assert(run({"cmp", "a", "a"}).empty());
  assert(run({"cmp", "-s", "a", "b"}, "", 1).empty());
  assert(run({"comm", "a", "b"}) == "\t\ta\nb\n\tc\n");
  assert(run({"diff", "-u", "a", "b"}, "", 1) ==
         "--- a\n+++ b\n@@ -1,2 +1,2 @@\n a\n-b\n+c\n");
  assert(run({"diff", "-U0", "a", "b"}, "", 1) ==
         "--- a\n+++ b\n@@ -2 +2 @@\n-b\n+c\n");
  const string binary("Hi\0\xff!\nhello", 11);
  put("binary", binary);
  assert(run({"strings", "binary"}) == "hello\n");
  assert(run({"xxd", "-p", "binary"}) == "486900ff210a68656c6c6f\n");
  assert(run({"xxd", "-r"}, run({"xxd", "binary"})) == binary);
  assert(run({"xxd", "-rp"}, run({"xxd", "-p", "binary"})) == binary);
  assert(run({"od", "-An", "-tx1", "binary"}) == " 48 69 00 ff 21 0a 68 65 6c 6c 6f\n");
  assert(run({"hd", "binary"}) == run({"hexdump", "-C", "binary"}));
  assert(run({"hd", "binary"}).find("|Hi..!.hello|") != string::npos);

  for (Args args : std::vector<Args>{{"cat", "missing"}, {"cat", "dir"}, {"grep", "["},
      {"cut", "-c0"}, {"sed", "s/unfinished"}, {"sed", "-i", "p"},
      {"awk", "{system(\"echo bad\")}"}, {"tr", "z-a", "x"}, {"xxd", "-c0"},
      {"expand", "-t0"}, {"fold", "-w0"}, {"split", "-l0"}, {"tail", "-n"},
      {"head", "-c", "999999999999999999999"}, {"sort", "-k0"}, {"tee", "../missing/name"}})
    assert(!run(args, "a\n", 2).empty());
  std::cout << "test_text_applets: PASS\n";
}
