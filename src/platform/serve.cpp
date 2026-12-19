#include "platform/serve.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "util/path.hpp"

#include <httplib.h>

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <vector>

namespace {

std::string mime_of(const std::string& path) {
  auto ends = [&](const char* s) {
    size_t n = std::char_traits<char>::length(s);
    return path.size() >= n && path.compare(path.size() - n, n, s) == 0;
  };
  if (ends(".html") || ends(".htm")) return "text/html; charset=utf-8";
  if (ends(".js")) return "application/javascript; charset=utf-8";
  if (ends(".css")) return "text/css; charset=utf-8";
  if (ends(".json") || ends(".uni")) return "application/json; charset=utf-8";
  if (ends(".wasm")) return "application/wasm";
  if (ends(".png")) return "image/png";
  if (ends(".jpg") || ends(".jpeg")) return "image/jpeg";
  if (ends(".svg")) return "image/svg+xml";
  if (ends(".txt") || ends(".toml")) return "text/plain; charset=utf-8";
  return "application/octet-stream";
}

void cors(httplib::Response& res) {
  res.set_header("Access-Control-Allow-Origin", "*");
  res.set_header("Access-Control-Allow-Headers", "Content-Type, Authorization");
  res.set_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
}

bool read_file(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

std::string abs_in(const std::string& cwd, const std::string& p) {
  if (p.empty()) return cwd;
  if (p[0] == '/') return normalize_path(p);
  if (cwd == "/") return normalize_path("/" + p);
  return normalize_path(cwd + "/" + p);
}

std::vector<std::string> split_line(const std::string& line) {
  std::vector<std::string> args;
  std::string cur;
  bool in_q = false;
  for (char c : line) {
    if (c == '"') { in_q = !in_q; continue; }
    if (c == ' ' && !in_q) {
      if (!cur.empty()) { args.push_back(cur); cur.clear(); }
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty()) args.push_back(cur);
  return args;
}

json files_json(VFS& vfs, const std::string& path) {
  json arr = json::array();
  auto l = vfs.list(path);
  if (!is_ok(l.err)) return arr;
  for (const auto& d : l.value) {
    arr.push_back({
      {"name", d.name},
      {"kind", d.kind == NodeKind::Dir ? "dir" : "file"},
      {"size", d.size},
      {"mtime", d.mtime},
    });
  }
  return arr;
}

json history_json(const Session& s) {
  json arr = json::array();
  for (const auto& m : s.history) {
    if (m.role == Message::Tool) continue;
    if (m.role == Message::Assistant && m.content.empty()) continue;
    json h;
    h["role"] = (m.role == Message::Assistant) ? "assistant"
              : (m.role == Message::System) ? "system" : "user";
    h["content"] = m.content;
    arr.push_back(h);
  }
  return arr;
}

// Builtins return true if consumed. output lines go into `out`.
bool run_builtin(const std::string& line, VFS& vfs, Kernel& kernel,
                 Persist& persist, std::vector<std::string>& out) {
  auto args = split_line(line);
  if (args.empty()) return true;
  const std::string& cmd = args[0];
  auto rest = [&](size_t from) {
    std::string s;
    for (size_t i = from; i < args.size(); ++i) {
      if (i > from) s.push_back(' ');
      s += args[i];
    }
    return s;
  };
  auto flush = [&](const Node& n) { persist.flush_node(n); persist.flush_meta(vfs.epoch()); };

  if (cmd == "help") {
    out.push_back("builtins: help ls cd pwd cat touch rm mkdir echo date clear git vcs info");
    out.push_back("anything else is sent to the kernel.");
    return true;
  }
  if (cmd == "pwd") { out.push_back(kernel.session().cwd); return true; }
  if (cmd == "clear") { return true; }
  if (cmd == "date") { out.push_back(now_iso8601()); return true; }
  if (cmd == "cd") {
    std::string target = args.size() > 1 ? args[1] : "/home/user";
    std::string np = abs_in(kernel.session().cwd, target);
    auto s = vfs.stat(np);
    if (is_ok(s.err) && s.value.kind == NodeKind::Dir) {
      kernel.session().cwd = np;
      kernel.tools().set_cwd(np);
    } else {
      out.push_back("cd: no such directory: " + target);
    }
    return true;
  }
  if (cmd == "ls") {
    std::string np = abs_in(kernel.session().cwd, args.size() > 1 ? args[1] : kernel.session().cwd);
    auto l = vfs.list(np);
    if (!is_ok(l.err)) out.push_back("ls: " + l.msg);
    else {
      std::ostringstream oss;
      for (size_t i = 0; i < l.value.size(); ++i) {
        if (i) oss << "  ";
        oss << l.value[i].name;
        if (l.value[i].kind == NodeKind::Dir) oss << "/";
      }
      out.push_back(oss.str());
    }
    return true;
  }
  if (cmd == "cat") {
    if (args.size() < 2) { out.push_back("cat: missing operand"); return true; }
    auto rd = vfs.read_text(abs_in(kernel.session().cwd, args[1]));
    if (!is_ok(rd.err)) out.push_back("cat: " + rd.msg);
    else out.push_back(rd.value);
    return true;
  }
  if (cmd == "touch") {
    if (args.size() < 2) { out.push_back("touch: missing operand"); return true; }
    std::string np = abs_in(kernel.session().cwd, args[1]);
    if (!vfs.exists(np)) {
      auto w = vfs.write(np, ByteVec{}, Create::May, true);
      if (!is_ok(w.err)) out.push_back("touch: " + w.msg);
      else flush(w.value);
    }
    return true;
  }
  if (cmd == "mkdir") {
    if (args.size() < 2) { out.push_back("mkdir: missing operand"); return true; }
    auto m = vfs.mkdir(abs_in(kernel.session().cwd, args[1]), true);
    if (!is_ok(m.err)) out.push_back("mkdir: " + m.msg);
    else flush(m.value);
    return true;
  }
  if (cmd == "rm") {
    if (args.size() < 2) { out.push_back("rm: missing operand"); return true; }
    auto rm = vfs.remove(abs_in(kernel.session().cwd, args[1]), true);
    if (!is_ok(rm.err)) out.push_back("rm: " + rm.msg);
    return true;
  }
  if (cmd == "echo") {
    std::string body = rest(1);
    size_t gt = body.find('>');
    if (gt != std::string::npos) {
      std::string val = body.substr(0, gt);
      std::string path = body.substr(gt + 1);
      while (!val.empty() && val.back() == ' ') val.pop_back();
      while (!path.empty() && path[0] == ' ') path.erase(path.begin());
      auto w = vfs.write(abs_in(kernel.session().cwd, path),
                         ByteVec(val.begin(), val.end()), Create::May, true);
      if (!is_ok(w.err)) out.push_back("echo: " + w.msg);
      else flush(w.value);
    } else {
      out.push_back(body);
    }
    return true;
  }
  if (cmd == "info") {
    auto r = kernel.tools().dispatch(ToolCall{"info", "kernel_info", json::object()});
    out.push_back(r.value.dump(2));
    return true;
  }
  if (cmd == "git" || cmd == "vcs") {
    if (args.size() < 2) { out.push_back("vcs <status|log|branch|add|commit|diff>"); return true; }
    std::string sub = args[1];
    ToolCall tc{sub, sub, json::object()};
    if (sub == "status") tc.name = "vcs_status";
    else if (sub == "log") tc.name = "vcs_log";
    else if (sub == "branch") tc.name = "vcs_branch";
    else if (sub == "diff") tc.name = "vcs_diff";
    else if (sub == "add") {
      tc.name = "vcs_add";
      tc.args = {{"path", args.size() > 2 ? args[2] : "."}};
    } else if (sub == "commit") {
      tc.name = "vcs_commit";
      std::string msg = args.size() > 2 ? rest(2) : "commit";
      if (msg.rfind("-m ", 0) == 0) msg = msg.substr(3);
      tc.args = {{"message", msg}};
    } else {
      out.push_back("vcs: unknown subcommand " + sub);
      return true;
    }
    auto r = kernel.tools().dispatch(tc);
    out.push_back(is_ok(r.err) ? r.value.dump(2) : r.msg);
    return true;
  }
  return false;
}

}  // namespace

Err Daemon::start(const DaemonCfg& cfg) {
  if (!cfg.vfs || !cfg.kernel || !cfg.persist) {
    LOG_ERROR("daemon missing kernel/vfs");
    return Err::Io;
  }

  std::string lhost = "127.0.0.1";
  int lport = 9931;
  {
    size_t s = cfg.llm.base_url.find("://");
    std::string rest = (s == std::string::npos) ? cfg.llm.base_url : cfg.llm.base_url.substr(s + 3);
    size_t slash = rest.find('/');
    std::string authority = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    size_t colon = authority.find(':');
    if (colon != std::string::npos) {
      lhost = authority.substr(0, colon);
      lport = std::atoi(authority.substr(colon + 1).c_str());
    } else {
      lhost = authority;
    }
  }

  httplib::Server svr;
  svr.set_read_timeout(600, 0);
  svr.set_write_timeout(600, 0);
  svr.set_payload_max_length(16 * 1024 * 1024);

  svr.Options("/.*", [&](const httplib::Request&, httplib::Response& res) {
    cors(res);
    res.status = 204;
  });

  svr.Get("/health", [&](const httplib::Request&, httplib::Response& res) {
    cors(res);
    res.set_content("{\"ok\":true}", "application/json");
  });

  svr.Get("/api/state", [&](const httplib::Request&, httplib::Response& res) {
    cors(res);
    json j;
    j["cwd"] = cfg.kernel->session().cwd;
    j["history"] = history_json(cfg.kernel->session());
    j["files"] = files_json(*cfg.vfs, cfg.kernel->session().cwd);
    j["events"] = cfg.kernel->tools().events();
    res.set_content(j.dump(), "application/json");
  });

  svr.Get("/api/ls", [&](const httplib::Request& req, httplib::Response& res) {
    cors(res);
    std::string path = req.has_param("path") ? req.get_param_value("path")
                                             : cfg.kernel->session().cwd;
    path = abs_in(cfg.kernel->session().cwd, path);
    json j;
    j["path"] = path;
    auto st = cfg.vfs->stat(path);
    if (!is_ok(st.err)) {
      j["error"] = st.msg.empty() ? err_name(st.err) : st.msg;
      res.status = 404;
    } else {
      j["files"] = files_json(*cfg.vfs, path);
    }
    res.set_content(j.dump(), "application/json");
  });

  svr.Get("/api/read", [&](const httplib::Request& req, httplib::Response& res) {
    cors(res);
    if (!req.has_param("path")) { res.status = 400; res.set_content("{\"error\":\"path\"}", "application/json"); return; }
    std::string path = abs_in(cfg.kernel->session().cwd, req.get_param_value("path"));
    auto rd = cfg.vfs->read_text(path);
    json j;
    j["path"] = path;
    if (!is_ok(rd.err)) {
      j["error"] = rd.msg.empty() ? err_name(rd.err) : rd.msg;
      res.status = 404;
    } else {
      j["text"] = rd.value;
    }
    res.set_content(j.dump(), "application/json");
  });

  svr.Post("/api/input", [&](const httplib::Request& req, httplib::Response& res) {
    cors(res);
    json body;
    try { body = json::parse(req.body.empty() ? "{}" : req.body); }
    catch (...) { res.status = 400; res.set_content("{\"error\":\"json\"}", "application/json"); return; }
    std::string text = body.value("text", "");
    std::vector<std::string> output;
    std::string assistant;
    if (!text.empty()) {
      if (!run_builtin(text, *cfg.vfs, *cfg.kernel, *cfg.persist, output)) {
        if (cfg.kernel->handle_user_input(text) == Err::ContextExceeded)
          output.push_back(Kernel::context_error);
        auto& hist = cfg.kernel->session().history;
        if (!hist.empty() && hist.back().role == Message::Assistant)
          assistant = hist.back().content;
        if (!assistant.empty()) output.push_back(assistant);
      }
      cfg.kernel->save_session();
    }
    json j;
    j["cwd"] = cfg.kernel->session().cwd;
    j["output"] = output;
    j["assistant"] = assistant;
    j["files"] = files_json(*cfg.vfs, cfg.kernel->session().cwd);
    j["history"] = history_json(cfg.kernel->session());
    j["events"] = cfg.kernel->tools().events();
    res.set_content(j.dump(), "application/json");
  });

  auto proxy_v1 = [&](const httplib::Request& req, httplib::Response& res) {
    cors(res);
    std::string upstream_path = req.path;
    httplib::Client cli(lhost, lport);
    cli.set_connection_timeout(5, 0);
    cli.set_read_timeout(600, 0);
    if (req.method == "GET") {
      auto up = cli.Get(upstream_path, req.headers);
      if (!up) { res.status = 502; res.set_content("bad gateway", "text/plain"); return; }
      res.status = up->status;
      res.set_content(up->body, up->get_header_value("Content-Type").empty()
                                    ? "application/json" : up->get_header_value("Content-Type"));
      return;
    }
    auto up = cli.Post(upstream_path, req.headers, req.body, "application/json");
    if (!up) { res.status = 502; res.set_content("bad gateway", "text/plain"); return; }
    res.status = up->status;
    auto content_type = up->get_header_value("Content-Type");
    res.set_content(up->body, content_type.empty() ? "application/json" : content_type);
  };
  svr.Get("/v1/(.*)", proxy_v1);
  svr.Post("/v1/(.*)", proxy_v1);

  auto serve_static = [&](const httplib::Request& req, httplib::Response& res) {
    cors(res);
    std::string path = req.path;
    if (path.empty() || path == "/") path = "/index.html";
    if (path.find("..") != std::string::npos) { res.status = 400; return; }

    std::string body;
    std::string fs_path;
    if (path.rfind("/assets/", 0) == 0 && !cfg.assets_root.empty()) {
      fs_path = cfg.assets_root + path.substr(std::string("/assets").size());
    } else {
      fs_path = cfg.www_root + path;
    }
    if (!read_file(fs_path, body)) {
      // wallpaper aliases
      if (path == "/Wallpaper1.png" || path == "/wallpaper.png") {
        fs_path = cfg.assets_root + "/Wallpaper1.png";
        if (!read_file(fs_path, body)) { res.status = 404; return; }
      } else {
        res.status = 404;
        res.set_content("not found", "text/plain");
        return;
      }
    }
    res.set_content(body, mime_of(fs_path));
  };
  svr.Get("/", serve_static);
  svr.Get("/(.*)", serve_static);

  LOG_INFO("bluebookd listening on " + cfg.bind + ":" + std::to_string(cfg.port));
  running_ = true;
  if (!svr.listen(cfg.bind, cfg.port)) {
    running_ = false;
    LOG_ERROR("listen failed");
    return Err::Io;
  }
  running_ = false;
  return Err::Ok;
}

void Daemon::stop() { running_ = false; }
