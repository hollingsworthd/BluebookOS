#include "fs/seed.hpp"
#include "fs/vfs.hpp"
#include "kernel/applets.hpp"

#include <cassert>
#include <iostream>

int main() {
  VFS fs;
  const std::string cwd = "/home/user";
  assert(is_ok(seed_apply(fs, "bluebookos", "")));
  auto run = [&](const std::vector<std::string>& args, std::string input = "", int code = 0) {
    auto result = misc_applets(args, fs, cwd, input);
    assert(result);
    if (result->code != code) {
      std::cerr << "Unexpected exit code " << result->code << " for";
      for (auto& arg : args) std::cerr << " " << arg;
      for (auto& line : result->output) std::cerr << "\n" << line;
      std::cerr << '\n';
      std::abort();
    }
    return result->output.empty() ? std::string{} : result->output.front();
  };
  auto invalid = [&](const std::vector<std::string>& args) { run(args, "", 2); };
  assert(!misc_applets({"unavailable", "--help"}, fs, cwd, ""));
  for (auto cmd : {"expr", "test", "printf", "echo", "base32", "seq", "printenv"})
    assert(run({cmd, "--help"}).starts_with(std::string("Usage: ") + cmd));
  assert(run({"echo", "-ne", "a\\tb", "c"}) == "a\tb c");
  assert(run({"echo", "-e", "a\\cb"}) == "a");
  assert(run({"printf", "%+05d%#x:%04o:%.2f", "-3", "255", "010", "3.125"}) == "-00030xff:0010:3.12");
  assert(run({"printf", "%-*.*s\\n", "5", "2", "hello"}) == "he   \n");
  assert(run({"printf", "%s=%d\\n", "a", "1", "b", "0x20"}) == "a=1\nb=32\n");
  assert(run({"printf", "%b:%d:%%", "\\0101\\x42", "'A"}) == "AB:65:%");
  assert(run({"printf", "%b", "hi\\cstop", "ignored"}) == "hi");
  assert(run({"printf", "\\045d"}) == "%d");
  assert(run({"printf", "%08.4d", "-21"}) == "   -0021");
  assert(run({"printf", "%u", "-1"}) == "18446744073709551615");
  invalid({"printf", "%n"});
  invalid({"printf", "%999999d"});
  invalid({"printf", "%f", "nan"});
  assert(run({"expr", "1", "+", "2", "*", "3"}) == "7\n");
  assert(run({"expr", "(", "1", "+", "2", ")", "*", "3"}) == "9\n");
  assert(run({"expr", "1000000000000000000", "+", "3"}) == "1000000000000000003\n");
  assert(run({"expr", "3", "-", "3"}, "", 1) == "0\n");
  assert(run({"expr", "abc", ":", "a\\(.*\\)"}) == "bc\n");
  assert(run({"expr", "index", "abbc", "cb"}) == "2\n");
  assert(run({"expr", "substr", "abcde", "2", "3"}) == "bcd\n");
  assert(run({"expr", "5", ">", "10"}, "", 1) == "0\n");
  assert(run({"expr", "yes", "|", "1", "/", "0"}) == "yes\n");
  invalid({"expr", "9223372036854775807", "+", "1"});
  invalid({"expr", "1", "/", "0"});
  invalid({"expr", "match", "input", "["});
  invalid({"expr", "(", "3", "*", "2"});
  std::vector<std::string> nested(1024, "(");
  nested.insert(nested.begin(), "expr");
  invalid(nested);
  run({"[", "-2", "-lt", "0", "]"});
  run({"[[", "text.txt", "==", "*.txt", "]]"});
  run({"test", "-e", "/etc/hostname", "-a", "!", "-d", "/etc/hostname"});
  run({"test", "(", "foo", "=", "bar", "-o", "2", "-gt", "1", ")"});
  run({"test", "-f", "missing"}, "", 1);
  run({"test", "-d", "/etc/hostname"}, "", 1);
  run({"test", "-n", ""}, "", 1);
  invalid({"[", "foo"});
  invalid({"test", "x", "-lt", "3"});
  invalid({"test", "1", "-eq"});
  assert(run({"seq", "-s", ",", "3", "-1", "1"}) == "3,2,1\n");
  assert(run({"seq", "0", "0.1", "0.3"}) == "0.0\n0.1\n0.2\n0.3\n");
  assert(run({"seq", "-w", "8", "11"}) == "08\n09\n10\n11\n");
  invalid({"seq", "1", "0", "3"});
  assert(run({"dc"}, "10 5 / 3 + p\n") == "5\n");
  assert(run({"dc", "-e", "2 d * 5 r - n"}) == "1");
  invalid({"dc", "-e", "1 0 / p"});
  assert(run({"factor", "12", "31"}) == "12: 2 2 3\n31: 31\n");
  invalid({"factor", "123456789123456789123456789"});
  assert(run({"base32", "-w0"}, "foo") == "MZXW6===");
  assert(run({"base64", "-w", "0"}, "foo") == "Zm9v");
  assert(run({"base64", "-d"}, "Zm9v\n") == "foo");
  std::string binary("\0\x01\xfe\xff", 4);
  for (auto cmd : {"base32", "base64"})
    assert(run({cmd, "-d"}, run({cmd}, binary)) == binary);
  run({"base64", "-d"}, "bad!", 2);
  run({"base64", "-d"}, "a", 2);
  invalid({"base32", "-w", "-1"});
  invalid({"base64", "-", "/etc/hostname"});
  auto encoded = run({"uuencode", "blob"}, binary);
  run({"uudecode"}, encoded);
  assert(fs.read(cwd + "/blob").value == ByteVec({0, 1, 254, 255}));
  assert(run({"uudecode", "-o", "-"}, run({"uuencode", "-m", "blob"}, binary)) == binary);
  assert(run({"date", "-u", "-d", "@0"}) == "1970-01-01T00:00:00Z\n");
  assert(run({"cal", "2", "2024"}).find("29") != std::string::npos);
  invalid({"cal", "13", "1999"});
  assert(run({"which", "echo", "pwd"}) == "/bin/echo\n/bin/pwd\n");
  assert(run({"printenv", "HOME", "PWD"}) == "/home/user\n/home/user\n");
  run({"printenv", "BLUEBOOKOS_HOME"}, "", 1);
  assert(run({"env", "-i", "KEY=value"}) == "KEY=value\n");
  assert(run({"env", "-u", "HOME"}).find("HOME=") == std::string::npos);
  assert(run({"hostname"}) == "bluebookos\n");
  run({"hostname", "virtual"});
  assert(run({"uname", "-sn"}) == "BluebookOS virtual\n");
  assert(run({"id", "-un"}) == "user\n");
  invalid({"id", "-q"});
  invalid({"uname", "-invalid"});
  run({"mountpoint", "-q", "/"});
  run({"mountpoint", "-q", "/proc"});
  run({"mountpoint", "-q", "."}, "", 1);
  run({"logger", "hello"});
  assert(run({"logread"}).find("hello") != std::string::npos);
  run({"sleep", "0s"});
  invalid({"usleep", "-1"});
  assert(run({"yes", "ok"}).starts_with("ok\nok\n"));
  run({"true"});
  run({"false"}, "", 1);
  assert(misc_applets({"clear"}, fs, cwd, "")->clear);
  std::cout << "test_misc_applets: PASS\n";
}
