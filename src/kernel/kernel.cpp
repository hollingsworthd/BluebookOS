#include "kernel/kernel.hpp"
#include "kernel/terminal.hpp"
#include "platform/home.hpp"
#include "tools_schema.hpp"
#include "core/hash.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "util/utf8.hpp"
#include "util/path.hpp"

#include <fstream>
#include <string_view>

namespace {

constexpr const char* KERNEL_ADDENDUM =
R"(You operate BluebookOS.
Use tools to read and write the filesystem and the version store.
Generated programs, icons, wallpaper, and scripts go under /apps, /bin,
/usr/share, and /var/cache.
For a terminal program use kernel_exec with a program name and string argv.
For command help, use kernel_exec with path "man" and argv [NAME].
Explain the documented usage. Do not run the program to guess how it works.
For the Linux reference use path "man" and argv ["--linux",NAME].
Linux references may include features unavailable in the virtual terminal.
Answer general terminal questions directly. Use help for a summary, man NAME
for usage, generate NAME DESCRIPTION to define a text utility, and ask for chat.
Show users only commands they can type at the prompt, such as ls, man grep
or git status. Keep API names and tool syntax out of replies.
Once you have a result, explain it without requesting the same operation again.
Compiled C++ applets always run directly. Use busybox --list to discover them.
Other names run the installed JS plugin or generate it once. Use kernel_generate
with kind utility and a spec to define a new program before running it.
Always use kernel_generate for programs. Never write a stub, pretend an action
succeeded, or bypass failed verification by writing a program yourself.
If the request is unclear, ask for the intended input and result.
Reuse a cached artifact when /var/cache/<sha256> or a matching
/apps/<name>/manifest.json exists.
Do not mention hidden machinery. Speak as Aria when in dialog.
Give a complete answer after the speaker label. Never print placeholder tags.)";

// The model sometimes emits the prompt's label template literally. Preserve
// any answer after it, but never display or retain the template as an answer.
std::string_view dialog_text(std::string_view reply) {
  constexpr std::string_view whitespace = " \t\r\n";
  constexpr std::string_view close = "</entity_name_in_bold>";
  const auto first = reply.find_first_not_of(whitespace);
  if (first == reply.npos) return {};
  auto body = reply.substr(first, reply.find_last_not_of(whitespace) - first + 1);
  if (body.starts_with("<entity_name_in_bold>")) {
    const auto end = body.find(close);
    if (end == body.npos) return {};
    const auto start = body.find_first_not_of(" :\t\r\n", end + close.size());
    if (start == body.npos) return {};
    body.remove_prefix(start);
    reply = body;
  }
  if (body == "Aria:" || body == "**Aria**" || body == "**Aria**:" || body == "**Aria:**")
    return {};
  return reply;
}
}  // namespace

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

Err Kernel::tool_rounds(const std::string& user_text) {
  tools_.clear_events();
  // Exact usage questions have a local answer even when the model is offline.
  // Retain the chat turn so follow-up questions can refer to the same manual.
  if (auto subject = usage_question(user_text); !subject.empty()) {
    auto result = tools_.run_program("man", {subject});
    if (!is_ok(result.err)) return result.err;
    auto answer = result.value.at(result.value.at("code") == 0 ? "stdout" : "stderr").get<std::string>();
    if (answer.ends_with('\n')) answer.pop_back();
    // A Linux reference can run to megabytes. Keep the session usable for
    // follow-ups while leaving the entire page available in the terminal.
    if (answer.size() > 4096) {
      answer.resize(4096);
      while (!is_valid_utf8(answer)) answer.pop_back();
      answer += "\n… Read the complete entry with man " + subject + ".";
    }
    session_.history.push_back({Message::Assistant, std::move(answer)});
    return Err::Ok;
  }
  static const std::vector<json> tools_schema = json::parse(KERNEL_TOOLS_JSON);
  static const int schema_tokens = estimate_tokens(KERNEL_TOOLS_JSON);
  const auto& cfg = llm_.config();
  const int budget = cfg.context_tokens - cfg.max_tokens - 512;
  static const std::vector<json> no_tools;
  constexpr int max_rounds = 8;
  bool retry_answer = false;
  for (int round = 0; round < max_rounds; ++round) {
    auto instructions = addendum_;
    // Leave room for a final answer when the model keeps looking for more
    // context. A label-only retry also reuses results without replaying tools.
    const bool answer_only = retry_answer || round + 1 == max_rounds;
    if (answer_only)
      instructions += "\nAnswer the current question directly using the available results, "
                      "without further tool calls. Say what is missing if you cannot finish.";
    auto req = assemble(uni_, instructions, history_to_wire(),
                        budget - (answer_only ? 0 : schema_tokens));
    // Never ask the model to reply to the system prompt without the current turn.
    if (req.messages.size() < 2) return Err::ContextExceeded;

    ChatResponse resp;
    Err e;
    for (;;) {
      e = llm_.chat(req.messages, answer_only ? no_tools : tools_schema,
                    true, !answer_only, {}, {}, resp);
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

    auto answer = dialog_text(resp.text);
    if (!answer_only && !resp.tool_calls.empty()) {
      Message am; am.role = Message::Assistant;
      am.content = answer;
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

    // Retry a bare label once within this turn. Reuse all tool results and
    // never dispatch another action, even if the provider ignores no_tools.
    if (answer.empty() || !resp.tool_calls.empty()) {
      if (!answer_only) {
        retry_answer = true;
        continue;
      }
      if (!retry_answer) break;
      answer = "I couldn't finish my answer. Try rephrasing the question or use man NAME for command help.";
    }
    session_.history.push_back({Message::Assistant, std::string(answer)});
    return Err::Ok;
  }
  // hard cap
  LOG_ERROR("tool loop hard cap (8 rounds)");
  session_.history.push_back({Message::Assistant,
      "I reached the tool limit. Check the results before retrying, or use man NAME for command help."});
  return Err::Overflow;
}
