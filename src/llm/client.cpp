#include "llm/client.hpp"
#include "core/log.hpp"
#include "util/utf8.hpp"
#include "llm/sse.hpp"

#include <charconv>
#include <cstdlib>
#include <string_view>
#include <map>
#include <utility>

namespace {

std::string base_url_without_trailing_slash(const std::string& base) {
  std::string b = base;
  while (!b.empty() && b.back() == '/') b.pop_back();
  return b;
}

}  // namespace

LLMClient::Config LLMClient::Config::from_environment() {
  Config cfg;
  if (const char* url = std::getenv("BLUEBOOKOS_LLM_URL"); url && *url) cfg.base_url = url;
  if (const char* id = std::getenv("BLUEBOOKOS_LLM_MODEL"); id && *id) cfg.model = id;
  if (const char* raw = std::getenv("BLUEBOOKOS_LLM_CONTEXT"); raw && *raw) {
    std::string_view value(raw);
    int tokens = 0;
    const auto end = value.data() + value.size();
    auto parsed = std::from_chars(value.data(), end, tokens);
    if (parsed.ec == std::errc{} && parsed.ptr == end && tokens >= 8192 && tokens <= 131072)
      cfg.context_tokens = tokens;
    else
      LOG_WARN("BLUEBOOKOS_LLM_CONTEXT must be 8192 through 131072. Using the default.");
  }
  return cfg;
}

std::string LLMClient::Config::seed_toml() const {
  // The seed is visible to VFS tools. Never copy a private credential into it.
  return "[llm]\nbase_url = " + json(base_url).dump() + "\napi_key = \"local\"\n"
         "model = " + json(model).dump() + "\ntimeout_ms = " + std::to_string(timeout_ms) +
         "\ntemperature = " + json(temperature).dump() + "\nmax_tokens = " +
         std::to_string(max_tokens) + "\ncontext_tokens = " + std::to_string(context_tokens) +
         "\n\n[ui]\nwallpaper = \"/usr/share/wallpapers/Wallpaper1.png\"\ntheme = \"dark\"\n";
}

LLMClient::LLMClient(Config cfg, std::unique_ptr<HttpTransport> transport)
    : cfg_(std::move(cfg)), transport_(transport ? std::move(transport) : make_http_transport()) {}

Err LLMClient::probe() {
  // Best-effort; actual status is observed on the first real chat request.
  return Err::Ok;
}

Err LLMClient::chat(const std::vector<ChatMessage>& messages,
                    const std::vector<json>& tools, bool stream, bool tool_choice_auto,
                    std::function<void(const std::string&)> on_delta,
                    std::function<void(const ToolCall&)> on_tool_call,
                    ChatResponse& out) {
  out = {};

  json req;
  req["model"] = cfg_.model;
  req["temperature"] = cfg_.temperature;
  req["max_tokens"] = cfg_.max_tokens;
  req["stream"] = stream;
  json msgs = json::array();
  for (const auto& m : messages) {
    json jm;
    jm["role"] = m.role;
    jm["content"] = m.content;
    if (!m.tool_call_id.empty()) jm["tool_call_id"] = m.tool_call_id;
    for (const auto& call : m.tool_calls) {
      jm["tool_calls"].push_back({
          {"id", call.id}, {"type", "function"},
          {"function", {{"name", call.name}, {"arguments", call.args.dump()}}}});
    }
    msgs.push_back(jm);
  }
  req["messages"] = msgs;
  if (!tools.empty()) {
    req["tools"] = tools;
    req["tool_choice"] = tool_choice_auto ? "auto" : "none";
  }

  std::string body = req.dump();

  std::string url = base_url_without_trailing_slash(cfg_.base_url) + "/chat/completions";

  struct AccTool { std::string id; std::string name; std::string args; };
  std::map<int, AccTool> acc_tools;

  // A tool call may span multiple events, including events with null content.
  bool malformed = false;
  bool complete = !stream;
  auto consume = [&](const std::string& payload) {
    try {
      auto response = json::parse(payload);
      auto& choices = response.at("choices");
      if (choices.empty()) return;  // Optional usage event.
      auto& choice = choices.at(0);
      auto& message = choice.at(stream ? "delta" : "message");
      if (choice["finish_reason"].is_string()) {
        const auto& reason = choice["finish_reason"];
        if (reason != "stop" && reason != "tool_calls") malformed = true;
        complete = true;
      }
      if (message["content"].is_string()) {
        auto text = message["content"].get<std::string>();
        out.text += text;
        if (on_delta && !text.empty()) on_delta(text);
      }
      int position = 0;
      for (auto& call : message["tool_calls"]) {
        auto& acc = acc_tools[call.value("index", position++)];
        if (call["id"].is_string()) acc.id = call["id"].get<std::string>();
        auto& fn = call["function"];
        if (fn["name"].is_string()) acc.name += fn["name"].get<std::string>();
        if (fn["arguments"].is_string()) acc.args += fn["arguments"].get<std::string>();
        else if (fn["arguments"].is_object()) acc.args += fn["arguments"].dump();
        else if (!fn["arguments"].is_null()) malformed = true;
      }
    } catch (const json::exception&) {
      malformed = true;
    }
  };

  SSEParser parser(consume, [&] { complete = true; });
  std::string raw;
  Err e = transport_->post(
      url,
      {{"Authorization", "Bearer " + cfg_.api_key},
       {"Content-Type", "application/json"},
       {"Accept", stream ? "text/event-stream" : "application/json"}},
      body,
      [&](const char* data, size_t len) {
        if (stream) parser.feed(data, len);
        else raw.append(data, len);
      });
  out.http_status = transport_->last_status();
  if (!is_ok(e)) { out.error = "transport error"; return e; }
  if (stream) parser.flush();
  else consume(raw);

  if (malformed || !complete || (out.text.empty() && acc_tools.empty())) {
    out.error = "invalid or incomplete chat response";
    return Err::Llm;
  }
  for (const auto& [index, acc] : acc_tools) {
    auto args = acc.args.empty() ? json::object() : json::parse(acc.args, nullptr, false);
    if (!args.is_object() || acc.id.empty() || acc.name.empty()) {
      out.error = "invalid tool call";
      out.tool_calls.clear();
      return Err::Llm;
    }
    out.tool_calls.push_back({acc.id, acc.name, std::move(args)});
  }
  if (on_tool_call)
    for (const auto& call : out.tool_calls) on_tool_call(call);
  out.ok = true;
  return Err::Ok;
}
