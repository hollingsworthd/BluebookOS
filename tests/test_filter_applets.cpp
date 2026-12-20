#include "kernel/applets.hpp"
#include "fs/vfs.hpp"

#include <cassert>
#include <iostream>
#include <string>

int main() {
  using std::string;
  using Args = std::vector<string>;
  VFS fs;
  const string cwd = "/home/user";
  assert(is_ok(fs.mkdir(cwd + "/out", true).err));
  auto run = [&](const Args& args, const string& input = "", int code = 0) {
    auto reply = filter_applets(args, fs, cwd, input);
    assert(reply);
    if (reply->code != code) {
      std::cerr << "Unexpected exit code " << reply->code << " for " << args.front() << '\n';
      for (const auto& line : reply->errors) std::cerr << line << '\n';
      std::abort();
    }
    if (code == 2) assert(!reply->errors.empty() && reply->output.empty());
    return reply->output.empty() ? string{} : reply->output.front();
  };
  assert(!filter_applets({"missing"}, fs, cwd, ""));
  for (auto name : {"ipcalc", "makemime", "reformime", "pipe_progress"})
    assert(run({name, "--help"}).starts_with(string("Usage: ") + name));
  assert(run({"ipcalc", "-bnmp", "192.168.1.129/25"}) ==
         "NETMASK=255.255.255.128\nBROADCAST=192.168.1.255\nNETWORK=192.168.1.128\nPREFIX=25\n");
  assert(run({"ipcalc", "-p", "10.23.4.5", "255.255.240.0"}) == "PREFIX=20\n");
  assert(run({"ipcalc", "-m", "10.1.2.3"}) == "NETMASK=255.0.0.0\n");
  assert(run({"ipcalc", "--network", "172.31.255.12"}) == "NETWORK=172.31.0.0\n");
  assert(run({"ipcalc", "-n", "203.0.113.42/0"}) == "NETWORK=0.0.0.0\n");
  assert(run({"ipcalc", "-b", "203.0.113.42/32"}) == "BROADCAST=203.0.113.42\n");
  for (const auto& ip : {"localhost", "1.2.3", "1.2.3.4.5", "1.2.3.4/33", "1..3.4", "256.1.2.3"})
    run({"ipcalc", "-n", ip}, "", 2);
  run({"ipcalc", "-m", "10.0.0.1", "255.0.255.0"}, "", 2);
  run({"ipcalc", "-h", "127.0.0.1"}, "", 2);
  auto silent = filter_applets({"ipcalc", "-sn", "invalid"}, fs, cwd, "");
  assert(silent && silent->code && silent->errors.empty());
  const string binary("\0A\xff\nB", 5);
  auto progress = filter_applets({"pipe_progress"}, fs, cwd, binary);
  assert(progress && progress->code == 0 && progress->output.at(0) == binary);
  assert(progress->errors.size() == 1 && progress->errors[0] == ".\n");
  run({"pipe_progress", "file"}, "", 2);

  const string text = "first\nsecond\n";
  assert(is_ok(fs.write(cwd + "/note; 1.txt", ByteVec(text.begin(), text.end()), Create::May, false).err));
  assert(is_ok(fs.write(cwd + "/blank", {}, Create::May, false).err));
  auto message = run({"makemime", "-a", "Subject: offline", "-c", "text/plain", "-C", "utf-8",
                      "note; 1.txt", "blank", "-"}, binary);
  assert(message.starts_with("Subject: offline\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed"));
  assert(message.find("charset=\"utf-8\"") != string::npos);
  assert(message.find("Content-Transfer-Encoding: base64\r\n") != string::npos);
  assert(run({"reformime", "-X", "cat"}, message) == text + binary);
  assert(run({"reformime", "-X", "wc", "-c"}, message) == "13\n0\n5\n");
  assert(run({"reformime", "-x", "out/"}, message).empty());
  assert(fs.read_text(cwd + "/out/note; 1.txt").value == text);
  assert(fs.read(cwd + "/out/stdin").value == ByteVec(binary.begin(), binary.end()));
  assert(fs.exists(cwd + "/out/blank") && fs.read(cwd + "/out/blank").value.empty());
  run({"makemime", "-o", "message.mime"}, binary);
  auto saved = fs.read_text(cwd + "/message.mime");
  assert(is_ok(saved.err) && run({"reformime", "-X", "cat"}, saved.value) == binary);

  const string nested = "Content-Type: multipart/alternative;\n boundary=outer\n\npreamble\n--outer\n"
      "Content-Type: multipart/mixed; boundary=inner\n\n--inner\nContent-Type: text/plain\n"
      "Content-Disposition: inline; filename=\"q.txt\"\nContent-Transfer-Encoding: Quoted-Printable\n\n"
      "A=20B=\nC=0A\n--inner--\n--outer--\nepilogue";
  run({"reformime", "-xout/p-"}, nested);
  assert(fs.read_text(cwd + "/out/p-q.txt").value == "A BC\n");
  assert(run({"reformime", "-X", "cat"}, "Content-Type: text/plain\n\nbody\n") == "body\n");

  const auto epoch = fs.epoch();
  run({"makemime", "-a", "Subject: x\nBad: y"}, text, 2);
  run({"makemime", "unknown"}, "", 2);
  run({"reformime", "-x", "out/"}, message, 2); // Pre-existing destination.
  run({"reformime", "-x", "../"}, message, 2);
  run({"reformime", "-X", "sh"}, message, 2);
  run({"reformime", "-X", "reformime"}, message, 2);
  run({"reformime", "-X", "tee", "file"}, message, 2);
  run({"reformime"}, "Content-Transfer-Encoding: base64\n\nbad!", 2);
  run({"reformime"}, "Content-Transfer-Encoding: quoted-printable\n\nbad=ZZ", 2);
  run({"reformime"}, "Content-Type: multipart/mixed; boundary=x\n\n--x\n\nmissing end", 2);
  const auto duplicate = run({"makemime", "blank", "blank"});
  run({"reformime", "-xnew-"}, duplicate, 2);
  string deep = "Content-Type: text/plain\n\ntext";
  for (int i = 0; i < 9; ++i) {
    auto name = "boundary-" + std::to_string(i);
    deep = "Content-Type: multipart/mixed; boundary=" + name + "\n\n--" + name + "\n" +
           deep + "\n--" + name + "--";
  }
  run({"reformime"}, deep, 2);
  for (const auto& name : {"../escape", "/absolute", ".", "..", "sub/file", "..\\escape"}) {
    auto unsafe = message;
    auto i = unsafe.find("filename=\"stdin\"");
    assert(i != string::npos);
    unsafe.replace(i + 10, 5, name);
    run({"reformime", "-x", "before-"}, unsafe, 2);
    assert(!fs.exists(cwd + "/before-note; 1.txt"));
  }
  assert(fs.epoch() == epoch);
  std::cout << "test_filter_applets: PASS\n";
}
