#include "platform/serve.hpp"
#include "platform/host_sessions.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "kernel/terminal.hpp"
#include "util/path.hpp"

#include <httplib.h>

#include <cstdlib>
#include <fstream>
#include <mutex>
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

bool read_file(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return false;
  const auto n = f.tellg();
  if (n < 0 || n > 128 * 1024 * 1024) return false;
  out.resize(static_cast<size_t>(n));
  return bool(f.seekg(0).read(out.data(), n));
}

std::string abs_in(const std::string& cwd, const std::string& p) {
  if (p.empty()) return cwd;
  if (p[0] == '/') return normalize_path(p);
  if (cwd == "/") return normalize_path("/" + p);
  return normalize_path(cwd + "/" + p);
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

  // cpp-httplib dispatches requests concurrently. The VFS, kernel and session are shared.
  std::mutex state_mutex;
  httplib::Server svr;
  if (!svr.bind_to_port(cfg.bind, cfg.port)) {
    LOG_ERROR("Could not bind daemon port");
    return Err::Io;
  }
  if (cfg.bind == "127.0.0.1") register_host_sessions(svr, cfg.port, cfg.lan_terminal);
  svr.set_default_headers({{"X-Frame-Options", "DENY"}, {"X-Content-Type-Options", "nosniff"}});
  svr.set_read_timeout(600, 0);
  svr.set_write_timeout(600, 0);
  svr.set_payload_max_length(16 * 1024 * 1024);

  // Only the LAN proxy forwards a visitor identity, exclusively on /api/pty.
  // The PTY endpoint validates its own HTTPS origin and owner credentials.
  svr.set_pre_routing_handler([&](const httplib::Request& req, httplib::Response& res) {
    using Decision = httplib::Server::HandlerResponse;
    if (req.path == "/api/pty") return Decision::Unhandled;
    const auto host = req.get_header_value("Host");
    const auto origin = req.get_header_value("Origin");
    const auto suffix = ":" + std::to_string(cfg.port);
    if ((cfg.bind == "127.0.0.1" && host != "127.0.0.1" + suffix && host != "localhost" + suffix &&
         host != "[::1]" + suffix) || (!origin.empty() && origin != "http://" + host)) {
      res.status = 403;
      return Decision::Handled;
    }
    return Decision::Unhandled;
  });

  svr.Get("/health", [&](const httplib::Request&, httplib::Response& res) {
    res.set_content("{\"ok\":true}", "application/json");
  });

  svr.Get("/api/state", [&](const httplib::Request&, httplib::Response& res) {
    std::lock_guard lock(state_mutex);
    json j;
    j["cwd"] = cfg.kernel->session().cwd;
    j["epoch"] = cfg.vfs->epoch();
    j["history"] = history_json(cfg.kernel->session());
    j["files"] = files_json(*cfg.vfs, cfg.kernel->session().cwd);
    j["events"] = cfg.kernel->tools().events();
    res.set_content(j.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
  });

  svr.Get("/api/ls", [&](const httplib::Request& req, httplib::Response& res) {
    std::lock_guard lock(state_mutex);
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
    res.set_content(j.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
  });

  svr.Get("/api/read", [&](const httplib::Request& req, httplib::Response& res) {
    std::lock_guard lock(state_mutex);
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
    res.set_content(j.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
  });

  svr.Post("/api/input", [&](const httplib::Request& req, httplib::Response& res) {
    json body;
    try { body = json::parse(req.body.empty() ? "{}" : req.body); }
    catch (...) { res.status = 400; res.set_content("{\"error\":\"json\"}", "application/json"); return; }
    if (!body.is_object() || (body.contains("text") && !body["text"].is_string()) ||
        (body.contains("mode") && !body["mode"].is_string())) {
      res.status = 400;
      res.set_content(R"({"error":"expected text and mode strings"})", "application/json");
      return;
    }
    const auto requested = body.value("mode", "terminal");
    if (requested != "terminal" && requested != "chat") {
      res.status = 400;
      res.set_content(R"({"error":"expected terminal or chat mode"})", "application/json");
      return;
    }
    const auto mode = requested == "chat" ? InputMode::Chat : InputMode::Terminal;

    std::lock_guard lock(state_mutex);
    auto dimension = [&](const char* key, int fallback, int limit) {
      if (!body.contains(key) || !body[key].is_number_integer() || body[key] < 2 || body[key] > limit)
        return fallback;
      return body[key].get<int>();
    };
    auto reply = run_terminal(body.value("text", ""), *cfg.vfs, *cfg.kernel, *cfg.persist, mode,
                              {dimension("cols", 80, 500), dimension("rows", 24, 300)});
    json j;
    j["cwd"] = cfg.kernel->session().cwd;
    j["epoch"] = cfg.vfs->epoch();
    j["output"] = reply.output;
    j["assistant"] = reply.assistant;
    j["clear"] = reply.clear;
    j["code"] = reply.code;
    // The shell loads history once via /api/state and appends only fresh output.
    if (mode == InputMode::Chat)
      j["history"] = history_json(cfg.kernel->session());
    if (mode == InputMode::Chat || body["cwd"] != j["cwd"] || body["epoch"] != j["epoch"])
      j["files"] = files_json(*cfg.vfs, cfg.kernel->session().cwd);
    j["events"] = cfg.kernel->tools().events();
    res.set_content(j.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
  });

  auto proxy_v1 = [&](const httplib::Request& req, httplib::Response& res) {
    std::string upstream_path = req.path;
    httplib::Headers headers;
    if (req.has_header("Authorization"))
      headers.emplace("Authorization", req.get_header_value("Authorization"));
    httplib::Client cli(lhost, lport);
    cli.set_connection_timeout(5, 0);
    cli.set_read_timeout(600, 0);
    if (req.method == "GET") {
      auto up = cli.Get(upstream_path, headers);
      if (!up) { res.status = 502; res.set_content("bad gateway", "text/plain"); return; }
      res.status = up->status;
      res.set_content(up->body, up->get_header_value("Content-Type").empty()
                                    ? "application/json" : up->get_header_value("Content-Type"));
      return;
    }
    auto up = cli.Post(upstream_path, headers, req.body, "application/json");
    if (!up) { res.status = 502; res.set_content("bad gateway", "text/plain"); return; }
    res.status = up->status;
    auto content_type = up->get_header_value("Content-Type");
    res.set_content(up->body, content_type.empty() ? "application/json" : content_type);
  };
  svr.Get("/v1/(.*)", proxy_v1);
  svr.Post("/v1/(.*)", proxy_v1);

  auto serve_static = [&](const httplib::Request& req, httplib::Response& res) {
    std::string path = req.path;
    if (path.empty() || path == "/") path = "/index.html";
    if (path.find("..") != std::string::npos) { res.status = 400; return; }
    if (path.find("/host-") != std::string::npos || path.find('\0') != std::string::npos) {
      res.status = 404;
      return;
    }
    if (path == "/index.html") {
      res.set_header("Content-Security-Policy",
                     "frame-ancestors 'none'; base-uri 'none'; object-src 'none'; script-src 'self' 'wasm-unsafe-eval'");
    }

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

  LOG_INFO("bluebookosd listening on " + cfg.bind + ":" + std::to_string(cfg.port));
  running_ = true;
  if (!svr.listen_after_bind()) {
    running_ = false;
    LOG_ERROR("listen failed");
    return Err::Io;
  }
  running_ = false;
  return Err::Ok;
}

void Daemon::stop() { running_ = false; }
