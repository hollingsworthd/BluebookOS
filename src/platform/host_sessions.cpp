#include "platform/host_sessions.hpp"
#include "platform/pty.hpp"
#include "platform/home.hpp"
#include "core/hash.hpp"
#include "core/json.hpp"
#include "core/log.hpp"

#include <httplib.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>
#include <unistd.h>

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

std::string ticket() {
  std::random_device random;
  std::array<unsigned, 6> bytes;
  for (auto& word : bytes) word = random();
  return hex_encode(reinterpret_cast<const uint8_t*>(bytes.data()), sizeof(bytes));
}

// Loopback requests can come from other accounts. Use a mode-0600 launcher
// in the owner's data directory. The browser removes the fragment before
// opening a PTY. This key is never sent on a LAN request or to the model.
bool write_launcher(int port, const std::string& secret) {
  const auto suffix = std::to_string(port);
  const auto file = bluebookos_home() + "/host-" + suffix + ".html";
  auto temp = file + ".XXXXXX";
  int fd = mkstemp(temp.data());
  if (fd < 0) return false;
  const std::string html =
    "<!doctype html><meta charset=utf-8><meta name=referrer content=no-referrer>"
    "<title>BluebookOS</title><meta http-equiv=refresh content=\"0; url=http://127.0.0.1:" +
    suffix + "/#owner=" + secret + "\">Opening BluebookOS…";
  bool ok = write(fd, html.data(), html.size()) == static_cast<ssize_t>(html.size());
  if (close(fd) || !ok || rename(temp.c_str(), file.c_str())) {
    unlink(temp.c_str());
    return false;
  }
  LOG_INFO("Open " + file + " for Host access and LAN approvals");
  return true;
}

void send(httplib::Response& res, int code, const json& body) {
  res.status = code;
  res.set_content(body.dump(), "application/json");
}

struct Session {
  Pty terminal;
  std::string address, origin, pending, token;
  int cols, rows;
  bool approved = false, reading = false;
  Clock::time_point expires;
};

class HostSessions {
  std::mutex mutex;
  std::condition_variable wake;
  std::unordered_map<std::string, Session> sessions;
  bool stopped = false;
  std::thread cleanup{[this] {
    std::unique_lock lock(mutex);
    while (!wake.wait_for(lock, 5s, [&] { return stopped; })) {
      auto now = Clock::now();
      std::erase_if(sessions, [&](const auto& pair) { return pair.second.expires < now; });
    }
  }};

public:
  ~HostSessions() {
    {
      std::lock_guard lock(mutex);
      stopped = true;
    }
    wake.notify_all();
    cleanup.join();
  }

  void handle(const json& body, const std::string& address, const std::string& origin,
              httplib::Response& res) {
    auto fail = [&](int status, const std::string& error) { send(res, status, {{"error", error}}); };
    const auto type = body.at("type").get<std::string>();
    const bool local = address.empty();
    std::unique_lock lock(mutex);
    if (type == "visitors" || type == "allow" || type == "deny") {
      if (!local) return fail(403, "Only the host can approve connections");
      if (type == "visitors") {
        auto visitors = json::array();
        for (const auto& [id, s] : sessions) {
          if (!s.address.empty())
            visitors.push_back({{"id", id}, {"address", s.address}, {"active", s.approved}});
        }
        return send(res, 200, {{"visitors", visitors}});
      }
      auto it = sessions.find(body.at("id").get<std::string>());
      if (it == sessions.end() || it->second.address.empty()) return fail(410, "Request expired");
      if (type == "deny") sessions.erase(it);
      else it->second.approved = true;
      res.status = 204;
      return;
    }

    auto session = sessions.end();
    if (type == "open") {
      if (sessions.size() >= 20) return fail(429, "Too many requests");
      auto cols = body.at("cols").get<int>();
      auto rows = body.at("rows").get<int>();
      session = sessions.try_emplace(ticket()).first;
      auto& s = session->second;
      s.address = address;
      s.origin = origin;
      s.cols = cols;
      s.rows = rows;
      s.expires = Clock::now() + 90s;
      if (!local) s.pending = ticket();
      if (!local) return send(res, 202, {{"pending", s.pending}});
    } else {
      const auto pending = body.value("pending", "");
      const auto token = body.value("token", "");
      for (auto& [id, s] : sessions) {
        if (s.address != address || s.origin != origin || s.expires <= Clock::now()) continue;
        if ((!pending.empty() && (type == "status" || type == "close") && s.pending == pending) ||
            (!token.empty() && type != "status" && s.token == token)) {
          session = sessions.find(id);
          break;
        }
      }
      if (session == sessions.end()) return fail(410, "Host session ended or request expired");
    }

    auto& s = session->second;
    const auto id = session->first;
    if (type == "open" || type == "status") {
      if (!local && !s.approved) return send(res, 202, {{"pending", s.pending}});
      int active = 0;
      for (auto& [key, other] : sessions) active += other.terminal.running();
      if (active >= 4) {
        sessions.erase(id);
        return fail(429, "Four host terminals are already open");
      }
      auto started = s.terminal.start(s.cols, s.rows);
      if (!is_ok(started.err)) {
        sessions.erase(id);
        return fail(500, started.msg);
      }
      s.pending.clear();
      s.token = ticket();
      s.expires = Clock::now() + 60s;
      return send(res, 200, {{"token", s.token}});
    }
    res.status = 204;
    if (type == "close") {
      sessions.erase(id);
      return;
    }
    if (!s.terminal.running()) {
      sessions.erase(id);
      return fail(410, "Host session ended");
    }
    s.expires = Clock::now() + 60s;
    if (type == "resize") {
      if (!s.terminal.resize(body.at("cols").get<int>(), body.at("rows").get<int>()))
        return fail(400, "Terminal resize failed");
    } else if (type == "input") {
      std::string data;
      if (body.contains("bytes")) {
        if (!body["bytes"].is_array()) return fail(400, "Expected bytes");
        for (const auto& item : body["bytes"]) {
          if (!item.is_number_unsigned() || item > 255) return fail(400, "Invalid byte");
          data.push_back(static_cast<char>(item.get<unsigned>()));
        }
      } else data = body.at("data").get<std::string>();
      if (!s.terminal.write(data)) return fail(429, "Terminal input queue full");
    } else if (type == "read") {
      if (s.reading) return fail(409, "Read already pending");
      s.reading = true;
      // Never block input behind a long poll, including in another tab.
      const auto until = Clock::now() + 1s;
      for (;;) {
        auto it = sessions.find(id);
        if (it == sessions.end()) return fail(410, "Host session closed");
        auto& current = it->second;
        auto bytes = current.terminal.read();
        if (!bytes.empty()) {
          current.reading = false;
          res.status = 200;
          res.set_content(std::move(bytes), "application/octet-stream");
          return;
        }
        if (!current.terminal.running()) {
          sessions.erase(it);
          return fail(410, "Host session ended");
        }
        if (Clock::now() >= until) { current.reading = false; return; }
        wake.wait_for(lock, 8ms);
      }
    } else return fail(400, "Unknown terminal request");
    wake.notify_all();
  }
};
}  // namespace

void register_host_sessions(httplib::Server& server, int port) {
  const auto owner = ticket();
  if (!write_launcher(port, owner)) {
    LOG_ERROR("Could not create a private owner launcher. Host access disabled.");
    return;
  }
  auto pool = std::make_shared<HostSessions>();
  server.Post("/api/pty", [pool, port, owner](const httplib::Request& req, httplib::Response& res) {
    res.set_header("Cache-Control", "no-store");
    const auto host = req.get_header_value("Host");
    const auto origin = req.get_header_value("Origin");
    const auto visitor = req.get_header_value("X-BluebookOS-Client");
    const auto suffix = ":" + std::to_string(port);
    const bool allowed = visitor.empty()
        ? (host == "127.0.0.1" + suffix || host == "localhost" + suffix || host == "[::1]" + suffix)
            && origin == "http://" + host
        : host.ends_with(".local" + suffix) && origin == "https://" + host;
    if (!allowed || req.remote_addr != "127.0.0.1" ||
        req.get_header_value("Content-Type") != "application/json") {
      send(res, 403, {{"error", "Open BluebookOS on localhost or the configured HTTPS LAN address"}});
      return;
    }
    if (req.body.size() > 1024 * 1024) { res.status = 413; return; }
    if (visitor.empty() && req.get_header_value("X-BluebookOS-Owner") != owner) {
      send(res, 403, {{"error", "Open host-" + std::to_string(port) +
        ".html in the BluebookOS data directory to manage host access."}});
      return;
    }
    try {
      auto body = json::parse(req.body);
      pool->handle(body, visitor, origin, res);
    } catch (const json::exception&) {
      send(res, 400, {{"error", "Invalid terminal request"}});
    }
  });
}
