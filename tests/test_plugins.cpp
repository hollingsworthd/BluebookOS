#include "kernel/applets.hpp"
#include "core/hash.hpp"
#include "kernel/js_runtime.hpp"
#include "kernel/generation.hpp"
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
    assert(req.at("stream").get<bool>() && !req.contains("tools"));
    assert(req.at("messages").at(0).at("content").get<std::string>().starts_with(R"({"bluebookos_system":{}})"));
    prompt = json::parse(req.at("messages").at(1).at("content").get<std::string>(), nullptr, false);
    if (source.empty()) return Err::Http;
    for (size_t start = 0; start < source.size();) {
      size_t end = std::min(source.size(), start + 13);
      while (end < source.size() && (source[end] & 0xc0) == 0x80) ++end;
      auto event = json{{"choices", json::array({{{"delta", {{"content", source.substr(start, end-start)}}}}})}};
      auto response = "data: " + event.dump() + "\n\n";
      chunk(response.data(), 4);
      chunk(response.data()+4, response.size()-4);
      start = end;
    }
    const std::string done = "data: [DONE]\n\n";
    chunk(done.data(),done.size());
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

void generation_checks(System& s) {
  // A JS function returning status zero after announcing work isn't a program.
  // Even self-consistent examples of those announcements must fail.
  const std::string stub = R"(function main(argv) {
    if (argv[0] === "export") return "File created successfully.";
    if (argv[0] === "preview") return "Generating preview...";
    return {stderr: "Unknown format", code: 1};
  }
// Check: {"argv":["export"],"stdin":"","stdout":"File created successfully."}
// Check: {"argv":["preview"],"stdin":"","stdout":"Generating preview..."})";
  const auto epoch = s.fs.epoch();
  const auto staged = s.index.entries().size();
  const auto writes = sqlite3_total_changes64(s.store.db().handle());
  s.model->source = stub;
  for (auto command : {"reportfmt export", "reportfmt preview", "generate reportfmt 'Format a report'"}) {
    auto failed = s.run(command);
    assert(failed.code && failed.output.front().find("Nothing installed") != std::string::npos);
    assert(failed.output.front().find("File created successfully") == std::string::npos);
  }
  for (auto kind : {"plugin", "script", "other"})
    assert(!is_ok(s.tools().dispatch({"g","kernel_generate",{{"kind",kind},{"name","reportfmt"},{"spec","x"}}}).err));
  assert(!is_ok(s.tools().dispatch({"w","fs_write",{{"path","/tmp/../bin/reportfmt"},{"text",stub}}}).err));
  for (const std::string& invalid : {
      "function main(){return 'OK'}",
      "function main(a){return a[0]}\n// Check: [3,4,5]",
      "function main(a){return a[0]}\n// Check: {\"argv\":[\"a\"],\"stdin\":\"\",\"stdout\":\"a\"}\n// Check: {\"argv\":[\"a\"],\"stdin\":\"\",\"stdout\":\"a\"}",
      "function main(a){return 'OK'}\n// Check: {\"argv\":[\"a\"],\"stdin\":\"\",\"stdout\":\"OK\"}\n// Check: {\"argv\":[\"b\"],\"stdin\":\"\",\"stdout\":\"no\"}",
      "function main(a){return 'Usage: '+a}\n// Check: {\"argv\":[\"a\"],\"stdin\":\"\",\"stdout\":\"Usage: a\"}\n// Check: {\"argv\":[\"b\"],\"stdin\":\"\",\"stdout\":\"Usage: b\"}",
      "function main(a){return a[0] || 'Coming soon'}\n// Check: {\"argv\":[\"a\"],\"stdin\":\"\",\"stdout\":\"a\"}\n// Check: {\"argv\":[\"b\"],\"stdin\":\"\",\"stdout\":\"b\"}"}) {
    s.model->source = invalid;
    assert(s.run("generate reportfmt x").code && !s.fs.exists("/bin/reportfmt"));
  }
  assert(s.fs.epoch() == epoch && s.index.entries().size() == staged);
  assert(sqlite3_total_changes64(s.store.db().handle()) == writes);

  const auto cache = "/var/cache/" + sha256_hex("utility\nreportfmt\n\n" + sha256_hex(s.uni.raw));
  const auto envelope = json{{"files",{{"main.js",stub}}}}.dump();
  assert(is_ok(s.fs.write(cache, ByteVec(envelope.begin(),envelope.end()), Create::Never, true).err));
  assert(is_ok(s.store.flush(s.fs)));
  auto calls = s.model->calls;
  assert(s.run("reportfmt export").code && !s.fs.exists("/bin/reportfmt") && s.model->calls == calls);
  assert(s.fs.read_text(cache).value == envelope);
  assert(is_ok(s.fs.write("/home/user/.saved-utilities/reportfmt.js",
                          ByteVec(stub.begin(),stub.end()), Create::Never, true).err));
  assert(is_ok(s.store.flush(s.fs)));
  auto archived = s.run("reportfmt");
  assert(archived.code && archived.output.front().find("generate reportfmt") != std::string::npos);
  assert(s.model->calls == calls && !s.fs.exists("/bin/reportfmt"));

  std::vector<std::string> updates;
  s.tools().set_progress([&](const auto& line) { updates.push_back(line); });
  s.model->source = R"(// Check: {"argv":["alpha"],"stdin":"","stdout":"ALPHA"}
// Check: {"argv":[],"stdin":"café","stdout":"CAFÉ"}
// Usage: raised [TEXT]
// Convert to uppercase.
function main(argv, cwd, stdin) {
  return (argv[0] || stdin).toUpperCase();
})";
  auto script = s.tools().dispatch({"g","kernel_generate",{{"kind","script"},{"name","raised"},{"spec","upper"}}});
  assert(is_ok(script.err) && script.value["hash"] == sha256_hex("script\nraised\nupper\n" + sha256_hex(s.uni.raw)));
  assert(updates.size() > 7 && updates.back().ends_with("line 7  }"));
  const auto count = updates.size();
  s.expect("man raised","Usage: raised [TEXT]\nConvert to uppercase.");
  s.expect("printf hello | raised","HELLO");
  assert(updates.size() == count);
  s.expect("generate reportfmt 'Convert to uppercase'", "Ready at /bin/reportfmt. Use man reportfmt for usage.");
  s.expect("reportfmt work", "WORK");
  assert(s.fs.read_text("/home/user/.saved-utilities/reportfmt.js").value == stub);
  assert(updates.size() > count);
  s.tools().set_progress({});

  auto app = [&]() { return s.tools().dispatch({"a","kernel_generate",{{"kind","app"},{"name","empty"},{"spec","test"}}}); };
  s.model->source = R"({"files":{"manifest.json":"{}","ui.json":"{}","../../bin/unverified":"x"}})";
  assert(!is_ok(app().err) && !s.fs.exists("/apps/empty") && !s.fs.exists("/bin/unverified"));
  const auto manifest = R"({"name":"empty","entry":"ui.json","type":"json-ui","version":1})";
  const auto ui = R"({"widgets":[{"type":"label","id":"tip","text":"Enter a title"},{"type":"input","id":"title"}]})";
  s.model->source = json{{"files",{{"manifest.json",manifest},{"ui.json",ui}}}}.dump();
  assert(is_ok(app().err) && s.fs.read_text("/apps/empty/ui.json").value == ui);
}

void preview_checks() {
  std::vector<std::string> updates;
  generation::Preview preview("tool", [&](const auto& line) {
    assert(line.find_first_of("\r\n\t\x1b") == line.npos);
    updates.push_back(line);
  });
  preview.feed(R"({"files":{"icon.png":"secret","main.js":"function ma)");
  assert(updates.size() == 1 && updates[0] == "Writing tool · line 1  function ma");
  preview.feed(R"(in(){\r\n  return \"caf\u00)");
  preview.feed(R"(e9 \ud83c)");
  preview.feed(R"(\udf0e\";\n}"}})");
  assert(updates[updates.size()-2].ends_with("line 2    return \"café 🌎\";"));
  assert(updates.back().ends_with("line 3  }"));
  generation::Preview direct("direct", [&](const auto& line) { updates.push_back(line); });
  direct.feed(std::string(500,'x') + "é\x1b\n");
  assert(updates.back().size()<370 && updates.back().ends_with("é"));
}

void utility_help(System& s) {
  // A nonzero exit is a failed first run, even if the JavaScript executed.
  const auto before = s.fs.epoch();
  const auto staged = s.index.entries().size();
  const auto writes = sqlite3_total_changes64(s.store.db().handle());
  s.model->source = R"(function main() { return {stderr:"Missing argument.",code:2}; })";
  auto failed = s.run("greet");
  assert(failed.code == 2 && failed.output.front() == "Missing argument.");
  assert(!s.fs.exists("/bin/greet") && s.fs.epoch() == before);
  assert(s.index.entries().size() == staged && sqlite3_total_changes64(s.store.db().handle()) == writes);
  assert(s.run("man greet").code && !s.fs.exists("/bin/greet") && s.model->calls == 1);

  s.model->source = R"(// Usage: greet [NAME]
// Greet a person.
// Example: greet Casey
function main(argv) {
  if (argv[0]?.startsWith("-")) return {stderr:"Unknown option",code:1};
  return "Hello, " + (argv[0] || "world") + "!";
}
// Check: {"argv":[],"stdin":"","stdout":"Hello, world!"}
// Check: {"argv":["Ada"],"stdin":"","stdout":"Hello, Ada!"})";
  s.expect("greet", "Hello, world!");
  s.expect("greet Casey", "Hello, Casey!");
  s.model->source.clear();
  const auto calls = s.model->calls;
  assert(calls == 2);
  const std::string manual = "Usage: greet [NAME]\nGreet a person.\nExample: greet Casey";
  for (auto line : {"man greet", "help greet", "greet --help", "run greet -h", "/bin/greet -h",
                    "man /bin/greet", "how do i use command greet", "How do I use greet?"})
    s.expect(line, manual);
  auto answer = s.run("ask how do i use command greet");
  assert(!answer.code && answer.assistant == manual);
  assert(s.kernel->session().history.back().content == manual && !s.fs.exists("/bin/how"));
  s.expect("man greet | head -n 1", "Usage: greet [NAME]");
  auto doc = s.tools().dispatch({"m","kernel_exec",{{"path","man"},{"argv",{"greet"}}}});
  assert(is_ok(doc.err) && doc.value["stdout"] == manual + "\n");
  assert(s.run("greet --bad").code && s.fs.exists("/bin/greet"));
  assert(!s.run("echo 'function main(){throw Error(42)}' > /bin/greet").code);
  auto edited = s.run("man greet");
  assert(!edited.code && edited.output[0].find("cat /bin/greet") != std::string::npos);
  assert(s.run("greet --help").output == edited.output);
  assert(s.run("man ../etc/hostname").code);
  assert(s.run("man vi").output.front().find("Host") != std::string::npos);
  for (auto name : {"vi", "wall", "codex", "opencode", "zork"})
    assert(s.run(name).code && !s.fs.exists(std::string("/bin/") + name));
  assert(!s.run("man git").code && !s.run("git status").code);
  assert(s.run("git --help").output == s.run("man git").output);
  assert(s.run("ask -h").output == s.run("man ask").output);
  assert(s.model->calls == calls);
  assert(s.run("generate ls something").code && s.run("generate demo").code);
  s.model->source = "NEEDS_SPEC\n";
  assert(s.run("undecided").code && !s.fs.exists("/bin/undecided"));
  s.model->source = R"(// Usage: demo TEXT
// Echo the first argument.
function main(a){return a[0]}
// Check: {"argv":["one"],"stdin":"","stdout":"one"}
// Check: {"argv":["two"],"stdin":"","stdout":"two"})";
  assert(!s.run("generate demo 'Echo the first argument.'").code);
  assert(s.model->prompt["spec"] == "Echo the first argument." && !s.model->prompt.contains("example_argv"));
  s.expect("demo Hi", "Hi");
  s.expect("man demo", "Usage: demo TEXT\nEcho the first argument.");
  assert(s.run("generate demo 'Change my code.'").code && s.model->calls == calls + 2);
}
}  // namespace

int main() {
  assert(setenv("BLUEBOOKOS_HOME", "/dev/null", 1) == 0);
  preview_checks();
  {
    System s(":memory:");
    generation_checks(s);
  }
  {
    System s(":memory:");
    utility_help(s);
  }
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
    }
// Check: {"argv":["one"],"stdin":"","stdout":"/home/user|one"}
// Check: {"argv":["two"],"stdin":"","stdout":"/home/user|two"})"}}}}.dump();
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
      if (argv.length === 2) return argv.join(" ");
      console.log(typeof window,typeof require,typeof process,typeof fetch);
      return {stdout:argv[0],stderr:"note",code:3};
    }
// Check: {"argv":["a","b"],"stdin":"","stdout":"a b"}
// Check: {"argv":["c","d"],"stdin":"","stdout":"c d"})";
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
    s.model->source = R"(function main(argv, cwd, stdin){return stdin.toUpperCase()+argv[0]}
// Check: {"argv":["."],"stdin":"a","stdout":"A."}
// Check: {"argv":["!"],"stdin":"b","stdout":"B!"})";
    s.expect("printf private | capitalize done | cat", "PRIVATEdone");
    assert(s.model->prompt.dump().find("private") == std::string::npos);
    s.expect("printf hello | capitalize again", "HELLOagain");
    assert(s.model->calls == calls+1);
    s.model->source = R"(function main(argv) {
      return argv.join(' ').toLowerCase().replace(/\s+/g, '-');
    }
// Check: {"argv":["Some text"],"stdin":"","stdout":"some-text"}
// Check: {"argv":["A","B"],"stdin":"","stdout":"a-b"})";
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
