#include "kernel/applets.hpp"
#include "core/hash.hpp"
#include "kernel/js_runtime.hpp"
#include "kernel/kernel.hpp"
#include "fs/seed.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <unistd.h>

namespace {
class Generator final : public HttpTransport {
public:
  int calls = 0;
  std::string source;
  json prompt;
  Err post(const std::string&, const std::vector<std::pair<std::string,std::string>>&,
           const std::string& body, std::function<void(const char*,size_t)> chunk) override {
    ++calls;
    const auto req = json::parse(body);
    assert(!req.at("stream").get<bool>() && !req.contains("tools"));
    assert(req.at("messages").at(0).at("content").get<std::string>().starts_with(R"({"bluebookos_system":{}})"));
    prompt = json::parse(req.at("messages").at(1).at("content").get<std::string>());
    if (source.empty()) return Err::Http;
    auto response = json{{"choices", json::array({{{"message", {{"content", source}}}}})}}.dump();
    chunk(response.data(),response.size());
    return Err::Ok;
  }
};

struct System {
  Persist store;
  VFS fs;
  ObjectStore objects{store.db()};
  Index index{store.db()};
  Refs refs{store.db()};
  VcsOps vcs{fs,objects,index,refs};
  Uni uni;
  Generator* model = new Generator;
  LLMClient llm{LLMClient::Config{}, std::unique_ptr<HttpTransport>(model)};
  std::unique_ptr<Kernel> kernel;

  explicit System(const std::string& path) {
    assert(is_ok(store.open(path)) && is_ok(store.load(fs)));
    assert(is_ok(uni_load_bytes(R"({"bluebookos_system":{}})", uni)));
    if (!fs.exists("/home")) {
      assert(is_ok(seed_apply(fs, "bluebookos", llm.config().seed_toml())));
      assert(is_ok(vcs.init()) && is_ok(store.flush(fs)));
    }
    kernel = std::make_unique<Kernel>(fs,vcs,store,llm,uni);
  }
  TerminalReply run(const std::string& line) { return run_terminal(line,fs,*kernel,store); }
  Tools& tools() { return kernel->tools(); }
  void expect(const std::string& line, const std::string& expected) {
    auto r = run(line);
    if (r.code || r.output.size() != 1 || r.output[0] != expected) {
      std::cerr << line << " expected " << expected << ", got " << json(r.output).dump() << "\n";
      std::abort();
    }
  }
};

void commands(System& s) {
  for (const auto& name : applet_names()) {
    assert(!host_only_applet(name));
    auto r = s.tools().run_program("/bin/" + name, {"--help"});
    auto bare = s.tools().run_program(name, {"--help"});
    assert(is_ok(bare.err) && bare.value == r.value);
    if (name != "busybox") {
      auto multi = s.tools().run_program("busybox", {name, "--help"});
      assert(is_ok(multi.err) && multi.value["stdout"] == r.value["stdout"]);
    }
    // A registered command has its own help and never reaches JS or the generator.
    if (name != "busybox") assert(r.value["stdout"].get<std::string>().starts_with("Usage: " + name));
    if (!is_ok(r.err) || r.value["runtime"] != "cpp" || r.value["code"] == 127) {
      std::cerr << "Unrouted applet: " << name << "\n";
      std::abort();
    }
  }
  auto host = s.run("busybox --list-host");
  assert(!host.code && host.output.size() == 1 && host.output.front().find("\nmount\n") != std::string::npos);
  assert(!s.run("mkdir -p examples").code);
  assert(!s.run("echo 'hello from BluebookOS' > hello.txt").code);
  s.expect("gzip -c hello.txt | gunzip -c | tr a-z A-Z", "HELLO FROM BLUEBOOKOS");
  s.expect("busybox echo 'a > b'", "a > b");
  s.expect("run /bin/printf '%s %d' ok 42","ok 42");
  s.expect("printf 'pear\\napple\\npear\\n' | sort | uniq -c | wc -l","2");
  assert(!s.run("echo 'one' > examples/a && echo two >> examples/a").code);
  s.expect("cat < examples/a | grep two | tr a-z A-Z", "TWO");
  s.expect("head -n 1 examples/*", "one");
  s.expect("cat examples/a | base64 | base64 -d", "one\ntwo");
  s.expect("sh -c 'cd examples; pwd'", "/home/user/examples");
  s.expect("printf xyz | busybox sh -c 'cat | tr x X'", "Xyz");
  s.expect("printf xyz | sh -c 'busybox cat' | wc -c", "3");
  for (std::string name : {"sh", "ash", "hush", "xargs", "time", "dpkg-deb", "rpm2cpio"}) {
    auto usage = s.run("busybox --help " + name);
    assert(!usage.code && usage.output.size() == 1 && usage.output[0].starts_with("Usage: " + name));
  }
  s.expect("/bin/echo BluebookOS", "BluebookOS");
  assert(s.run("echo missing > ''").code);
  assert(s.run("cat < ''").code);
  assert(s.run("touch should-not-run > /proc/kernel").code);
  assert(!s.fs.exists("/home/user/should-not-run") && !s.fs.exists("/proc/kernel"));
  s.expect("cat < /proc/mounts | head -n 1", "root / vfs rw 0 0");
  auto recovered = s.run("cat < missing || echo recovered");
  assert(!recovered.code && recovered.output.size() == 2 &&
         std::find(recovered.output.begin(), recovered.output.end(), "recovered") != recovered.output.end());
  assert(!s.run("echo updated > examples/b").code);
  auto diff = s.tools().run_program("busybox", {"diff", "-u", "examples/a", "examples/b"});
  assert(is_ok(diff.err) && diff.value["code"] == 1 && diff.value["stderr"] == "");
  assert(diff.value["stdout"].get<std::string>().starts_with("--- examples/a\n"));
  assert(s.run("diff -u examples/a examples/b > changes").code == 1);
  assert(s.fs.read_text("/home/user/changes").value == diff.value["stdout"].get<std::string>());
  s.expect("busybox cmp examples/a examples/b | wc -l", "1");
  s.expect("expr 0 | cat", "0");
  assert(s.run("expr 0 > zero").code == 1);
  assert(s.fs.read_text("/home/user/zero").value == "0\n");
  auto timed = s.tools().run_program("sh", {"-c", "time busybox echo ok | cat"});
  assert(is_ok(timed.err) && timed.value["stdout"] == "ok\n");
  assert(timed.value["stderr"].get<std::string>().starts_with("real "));
  auto shell = s.tools().run_program("busybox", {"sh", "-c", "cat missing; echo ok"});
  assert(is_ok(shell.err) && shell.value["stdout"] == "ok\n" && shell.value["code"] == 0);
  assert(shell.value["stderr"].get<std::string>().starts_with("cat:"));
  auto error = s.run("cat missing | wc -c > byte-count");
  assert(error.output.size() == 1 && error.output.front().starts_with("cat:"));
  assert(s.fs.read_text("/home/user/byte-count").value == "0\n");
  assert(s.run("man grep").output == s.run("grep --help").output);
  assert(s.run("man missing").code != 0);
  assert(!s.run("mkdir jobs; printf '#!/bin/sh\\necho first\\n' > jobs/01-first; "
                "echo 'echo second' > jobs/02_second; echo 'echo skipped' > jobs/inactive; "
                "echo 'echo skipped' > jobs/file.bak; chmod +x jobs/01-first jobs/02_second jobs/file.bak").code);
  s.expect("run-parts --test jobs", "jobs/01-first\njobs/02_second");
  s.expect("run-parts --list jobs", "jobs/01-first\njobs/02_second\njobs/inactive");
  s.expect("run-parts --reverse jobs", "second\nfirst");
  s.expect("run-parts --verbose --stdout jobs | head -n 1", "run-parts: jobs/01-first");
  assert(!s.run("echo 'false' > jobs/00-stop; chmod +x jobs/00-stop").code);
  auto stopped = s.run("run-parts --exit-on-error jobs");
  assert(stopped.code && stopped.output.empty());
  assert(!s.run("printf '0.1 2\\n0.2 1\\n' > times; "
                "printf 'Script started on Friday\\nabcTRAILER' > typescript").code);
  s.expect("scriptreplay times", "abc");
  s.expect("scriptreplay --summary times", "2 events, 3 bytes, 0.300000 seconds");
  assert(s.run("echo '0 99999' > times; scriptreplay times").code);
  auto huge = s.tools().run_program("xargs", {"-0", "echo"}, std::string(65537, '\0'));
  assert(is_ok(huge.err) && huge.value["code"] != 0 && huge.value["stdout"] == "");
  assert(s.run("echo 'sh loop' > loop; sh loop").code);
  s.expect("printf 'foo bar' | xargs -n 1 echo", "foo\nbar");
  s.expect("which grep", "/bin/grep");
  assert(s.run("mount /dev/test").code != 0 && s.run("../hello").code != 0);
  assert(s.run("echo missing >").code != 0);
  assert(s.run("bad 'quote").code != 0);
  auto exec = s.tools().dispatch({"x", "kernel_exec", {{"path","/bin/cat"},{"argv",{"examples/a"}}}});
  assert(is_ok(exec.err) && exec.value["stdout"] == "one\ntwo\n" && exec.value["runtime"] == "cpp");
  assert(s.model->calls == 0);
  std::cout << applet_names().size() << " compiled commands dispatched offline\n";
}
}  // namespace

int main() {
  char db[] = "/tmp/bluebookos-apps-XXXXXX";
  int fd = mkstemp(db);
  assert(fd >= 0);
  close(fd);
  {
    System s(db);
    commands(s);
    s.model->source = json{{"files",{{"main.js",R"(function main(argv,cwd) {
      if (globalThis.ran) throw Error("realm reused");
      globalThis.ran = true;
      return [cwd, ...argv].join("|");
    })"}}}}.dump();
    s.expect("joinargs 'two words' \"\" é","/home/user|two words||é");
    assert(s.model->prompt["program"] == "joinargs" && s.model->prompt["example_argv"].size() == 3);
    assert(s.fs.exists("/bin/joinargs") && s.index.entries().size() == 1);
    auto changes = sqlite3_total_changes64(s.store.db().handle());
    s.model->source.clear();
    s.expect("joinargs 'x);throw (1)'","/home/user|x);throw (1)");
    auto r = s.tools().run_program("joinargs", {"new"});
    assert(is_ok(r.err) && r.value["cached"] && !r.value["compiled"].get<bool>());
    assert(changes == sqlite3_total_changes64(s.store.db().handle()));
    assert(s.model->calls == 1 && s.kernel->session().history.empty());
    auto row = s.store.db().prepare("SELECT length(bytecode),abi FROM plugin_bytecode");
    assert(is_ok(row.step()) && row.has_row() && row.column_int(0) > 0 && row.column_text(1) == js_runtime::abi());
  }
  {
    System s(db);
    s.expect("/bin/joinargs restart","/home/user|restart");
    assert(s.tools().events()[0] == "bytecode.hit /bin/joinargs");
    assert(!s.run("rm /bin/joinargs").code);
    s.expect("joinargs restored","/home/user|restored");
    assert(s.model->calls == 0);
    assert(is_ok(s.store.db().exec("UPDATE plugin_bytecode SET bytecode=x'ff';")));
  }
  {
    System s(db);
    auto r = s.tools().run_program("joinargs", {"repair"});
    assert(is_ok(r.err) && r.value["compiled"] && !s.model->calls);
    assert(is_ok(s.store.db().exec("UPDATE plugin_bytecode SET abi='obsolete';")));
  }
  {
    System s(db);
    auto r = s.tools().run_program("joinargs", {"rebuilt"});
    assert(is_ok(r.err) && r.value["compiled"] && !s.model->calls);
    assert(!s.run("echo 'function main(a){ return a.length }' > /bin/joinargs").code);
    s.expect("joinargs new code","2");
    assert(!s.model->calls);
    assert(s.run("offline").code && !s.fs.exists("/bin/offline"));
    for (const std::string& invalid : {"{}", "function main() {", "function no_main(){}",
          "function main(){ throw Error('bad') }", "function main(){while(true){}}",
          "function main(){return 'x'.repeat(65537)}"}) {
      s.model->source = invalid;
      assert(s.run("badprogram").code != 0 && !s.fs.exists("/bin/badprogram"));
    }
    s.model->source = R"(function main(argv) {
      console.log(typeof window,typeof require,typeof process,typeof fetch);
      return {stdout:argv[0],stderr:"note",code:3};
    })";
    auto gen = s.tools().dispatch({"g","kernel_generate",{{"kind","utility"},{"name","testutil"},{"spec","test"}}});
    assert(is_ok(gen.err) && gen.value["path"] == "/bin/testutil");
    int calls = s.model->calls;
    auto again = s.tools().dispatch({"g","kernel_generate",{{"kind","utility"},{"name","testutil"},{"spec","test"}}});
    assert(is_ok(again.err) && again.value["cached"] && again.value["hash"] == gen.value["hash"]);
    auto conflict = s.tools().dispatch({"g","kernel_generate",{{"kind","utility"},{"name","testutil"},{"spec","another"}}});
    assert(conflict.err == Err::Conflict && s.model->calls == calls);
    auto reply = s.tools().dispatch({"r","kernel_exec",{{"path","testutil"},{"argv",{"new value"}}}});
    assert(is_ok(reply.err) && reply.value["stdout"] == "undefined undefined undefined undefined\nnew value");
    assert(reply.value["stderr"] == "note" && reply.value["code"] == 3);
    assert(reply.value["hash"] == sha256_hex(s.fs.read("/bin/testutil").value));
    auto piped = s.run("testutil sample | tail -n 1 > plugin-output");
    assert(!piped.code && s.fs.read_text("/home/user/plugin-output").value == "sample");
    assert(std::find(piped.output.begin(), piped.output.end(), "note") != piped.output.end());
    auto redirected = s.run("testutil direct > plugin-output");
    assert(redirected.code == 3 && s.fs.read_text("/home/user/plugin-output").value ==
           "undefined undefined undefined undefined\ndirect");
    assert(!s.run("echo 'function main(){ return 42 }' > /bin/testutil").code);
    auto edited = s.tools().dispatch({"g","kernel_generate",{{"kind","utility"},{"name","testutil"},{"spec","test"}}});
    assert(edited.err == Err::Conflict && s.model->calls == calls);
    s.expect("testutil", "42");
    s.model->source = "function main(argv, cwd, stdin){return stdin.toUpperCase()+argv[0]}";
    s.expect("printf private | capitalize done | cat", "PRIVATEdone");
    assert(s.model->prompt.dump().find("private") == std::string::npos);
    s.expect("printf hello | capitalize again", "HELLOagain");
    assert(s.model->calls == calls+1);
    s.model->source = R"(function main(argv) {
      return argv.join(' ').toLowerCase().replace(/\s+/g, '-');
    })";
    s.expect("slugify 'My first document'", "my-first-document");
    s.expect("slugify One more heading", "one-more-heading");
    assert(s.model->calls == calls+2);
    auto bad = s.tools().dispatch({"r","kernel_exec",{{"path","oops"},{"argv",{12}}}});
    assert(!is_ok(bad.err));
    auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000; ++i) s.expect("joinargs hi","1");
    std::cout << "1000 cached commands in "
              << std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()
              << " ms\n";
  }
  std::remove(db);
}
