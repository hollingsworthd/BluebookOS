#include "kernel/kernel.hpp"
#include "platform/home.hpp"
#include "tools_schema.hpp"
#include "core/hash.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "util/utf8.hpp"
#include "util/path.hpp"

#include <fstream>

static const char* KERNEL_ADDENDUM =
R"(You operate BluebookOS.
Use tools to read and write the filesystem and the version store.
Generated programs, icons, wallpaper, and scripts go under /apps, /bin,
/usr/share, and /var/cache.
For a terminal program use kernel_exec with a program name and string argv.
Compiled C++ applets always run directly. Use busybox --list to discover them.
Other names run the installed JS plugin or generate it once. Use kernel_generate
with kind utility and a spec to define a new program before running it.
Reuse a cached artifact when /var/cache/<sha256> or a matching
/apps/<name>/manifest.json exists.
Do not mention hidden machinery. Speak as Aria when in dialog.)";

Kernel::Kernel(VFS& vfs, VcsOps& vcs, Persist& persist, LLMClient& llm, const Uni& uni)
    : vfs_(vfs), vcs_(vcs), persist_(persist), llm_(llm), uni_(uni),
      tools_(vfs, vcs, persist, llm, uni, "/home/user"),
      addendum_(KERNEL_ADDENDUM) {
  session_.cwd = "/home/user";
}

Err Kernel::load_session() {
  std::string path = bluebookos_session_path();
  std::ifstream f(path);
  if (!f) return Err::Ok;
  std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  try {
    json j = json::parse(raw);
    if (j.contains("cwd")) session_.cwd = j["cwd"].get<std::string>();
    tools_.set_cwd(session_.cwd);
    if (j.contains("history")) {
      for (auto& h : j["history"]) {
        Message m;
        std::string role = h.value("role", "user");
        if (role == "system") m.role = Message::System;
        else if (role == "assistant") m.role = Message::Assistant;
        else if (role == "tool") m.role = Message::Tool;
        else m.role = Message::User;
        m.content = h.value("content", "");
        m.tool_call_id = h.value("tool_call_id", "");
        if (h.contains("tool_calls")) {
          for (auto& tc : h["tool_calls"]) {
            ToolCall c;
            c.id = tc.value("id", "");
            c.name = tc.value("name", "");
            c.args = tc.value("args", json::object());
            m.tool_calls.push_back(c);
          }
        }
        session_.history.push_back(m);
      }
    }
  } catch (...) { return Err::Ok; }
  return Err::Ok;
}

Err Kernel::save_session() {
  std::string path = bluebookos_session_path();
  json j;
  j["cwd"] = session_.cwd;
  json hist = json::array();
  for (auto& m : session_.history) {
    json h;
    h["role"] = (m.role == Message::System) ? "system"
                 : (m.role == Message::Assistant) ? "assistant"
                 : (m.role == Message::Tool) ? "tool" : "user";
    h["content"] = m.content;
    h["tool_call_id"] = m.tool_call_id;
    if (!m.tool_calls.empty()) {
      json tcs = json::array();
      for (auto& tc : m.tool_calls) {
        json c;
        c["id"] = tc.id;
        c["name"] = tc.name;
        c["args"] = tc.args;
        tcs.push_back(c);
      }
      h["tool_calls"] = tcs;
    }
    hist.push_back(h);
  }
  j["history"] = hist;
  std::ofstream of(path);
  if (!of) return Err::Io;
  of << j.dump(2);
  return Err::Ok;
}

std::vector<WireMessage> Kernel::history_to_wire() const {
  std::vector<WireMessage> out;
  for (auto& m : session_.history) {
    WireMessage w;
    w.role = (m.role == Message::System) ? "system"
             : (m.role == Message::Assistant) ? "assistant"
             : (m.role == Message::Tool) ? "tool" : "user";
    w.content = m.content;
    w.tool_call_id = m.tool_call_id;
    w.tool_calls = m.tool_calls;
    out.push_back(w);
  }
  return out;
}

Err Kernel::handle_user_input(const std::string& text) {
  if (text.empty()) return Err::Ok;
  Message m; m.role = Message::User; m.content = text;
  session_.history.push_back(m);
  session_.turn++;
  const auto epoch = vfs_.epoch();
  Err e = tool_rounds(text);
  if (!is_ok(e)) LOG_ERROR("tool loop: " + std::string(err_name(e)));
  session_.cwd = tools_.cwd();
  save_session();
  if (vfs_.epoch() != epoch && !is_ok(persist_.flush(vfs_))) return Err::Sqlite;
  return e;
}

Err Kernel::tool_rounds(const std::string& /*user_text*/) {
  tools_.clear_events();
  static const std::vector<json> tools_schema = json::parse(KERNEL_TOOLS_JSON);
  static const int schema_tokens = estimate_tokens(KERNEL_TOOLS_JSON);
  const auto& cfg = llm_.config();
  const int budget = cfg.context_tokens - cfg.max_tokens - 512 - schema_tokens;
  for (int round = 0; round < 8; ++round) {
    auto req = assemble(uni_, addendum_, history_to_wire(), budget);
    // Never ask the model to reply to the system prompt without the current turn.
    if (req.messages.size() < 2) return Err::ContextExceeded;

    ChatResponse resp;
    Err e;
    for (;;) {
      e = llm_.chat(req.messages, tools_schema, true, true, {}, {}, resp);
      if (e != Err::ContextExceeded) break;

      // Token estimation can undercount dense text. Halve the older turns on
      // each rejection without repeating a tool action or modifying the session.
      size_t turns = 0;
      for (const auto& message : req.messages)
        if (message.role == "user") ++turns;
      if (turns <= 1) return e;
      size_t discard = turns / 2;
      auto next = req.messages.begin() + 1;
      for (; next != req.messages.end(); ++next) {
        if (next->role != "user") continue;
        if (discard == 0) break;
        --discard;
      }
      req.messages.erase(req.messages.begin() + 1, next);
    }
    if (!is_ok(e)) {
      LOG_ERROR("llm chat: " + resp.error);
      return e;
    }

    if (!resp.tool_calls.empty()) {
      Message am; am.role = Message::Assistant;
      am.content = resp.text;
      am.tool_calls = resp.tool_calls;
      session_.history.push_back(am);
      for (auto& call : resp.tool_calls) {
        Result<json> res = tools_.dispatch(call);
        Message tm; tm.role = Message::Tool;
        tm.tool_name = call.name;
        tm.tool_call_id = call.id;
        if (!is_ok(res.err)) res.value = {{"error", err_name(res.err)}, {"msg", res.msg}};
        // Bound tool transcripts independently of binary pipelines and files.
        // Avoid allocating a potentially huge escaped JSON copy of an archive.
        for (auto field : {"stdout", "stderr", "text", "base64", "patch"}) {
          if (!res.value.contains(field) || !res.value[field].is_string()) continue;
          auto& data = res.value[field].get_ref<std::string&>();
          if (data.size() <= 64000) continue;
          res.value["truncated"] = true;
          if (!res.value.contains("size")) res.value["size"] = data.size();
          data.resize(64000);
        }
        tm.content = res.value.dump(-1, ' ', false, json::error_handler_t::replace);
        if (tm.content.size() > 65536) {
          json preview = {{"truncated", true}, {"size", tm.content.size()},
                          {"preview", tm.content.substr(0, 10000)}};
          tm.content = preview.dump(-1, ' ', false, json::error_handler_t::replace);
        }
        session_.history.push_back(tm);
      }
      continue;
    }

    if (!resp.text.empty()) {
      Message am; am.role = Message::Assistant; am.content = resp.text;
      session_.history.push_back(am);
      // displayed by UI via session history
      return Err::Ok;
    }
    return Err::Ok;
  }
  // hard cap
  LOG_ERROR("tool loop hard cap (8 rounds)");
  return Err::Overflow;
}
