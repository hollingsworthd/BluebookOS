#include "fs/vfs.hpp"
#include "fs/seed.hpp"
#include "tools_schema.hpp"
#include "fs/persist.hpp"
#include "kernel/tools.hpp"
#include "kernel/kernel.hpp"
#include "kernel/terminal.hpp"
#include "llm/client.hpp"
#include "prompt/uni.hpp"
#include "vcs/index.hpp"
#include "vcs/ops.hpp"

#include <cassert>
#include <cstdlib>
#include <deque>
#include <iostream>

// Replay the OpenAI wire format offline, splitting JSON across network chunks.
class FakeTransport final : public HttpTransport {
public:
  json request;
  std::string response;
  std::deque<std::string> scripted;
  int attempts = 0;
  Err reject_once = Err::Ok;
  int last_status() const override { return 200; }
  Err post(const std::string& url,
           const std::vector<std::pair<std::string, std::string>>&,
           const std::string& body,
           std::function<void(const char*, size_t)> chunk) override {
    assert(url == "http://127.0.0.1:9931/v1/chat/completions");
    request = json::parse(body);
    ++attempts;
    if (!is_ok(reject_once)) {
      auto error = reject_once;
      reject_once = Err::Ok;
      return error;
    }
    for (char byte : scripted.empty() ? response : scripted.front()) chunk(&byte, 1);
    if (!scripted.empty()) scripted.pop_front();
    return Err::Ok;
  }
};

int main() {
  // This process must never read or write a real user's session.
  assert(setenv("BLUEBOOKOS_HOME", "/dev/null", 1) == 0);
  assert(setenv("BLUEBOOKOS_LLM_CONTEXT", "32768", 1) == 0);
  assert(LLMClient::Config::from_environment().context_tokens == 32768);
  assert(setenv("BLUEBOOKOS_LLM_CONTEXT", "128K", 1) == 0);
  assert(LLMClient::Config::from_environment().context_tokens == 131072);
  unsetenv("BLUEBOOKOS_LLM_CONTEXT");
  Persist persist;
  if (persist.open(":memory:") != Err::Ok) return 1;
  DB& db = persist.db();

  VFS vfs;
  ObjectStore objects(db);
  Index index(db);
  Refs refs(db);
  VcsOps vcs(vfs, objects, index, refs);

  std::string raw = R"({"bluebookos_system":{"meta":{"observer_state":"sealed"}}})";
  Uni uni;
  assert(uni_load_bytes(raw, uni) == Err::Ok);

  auto transport = std::make_unique<FakeTransport>();
  FakeTransport* wire = transport.get();
  LLMClient llm(LLMClient::Config{}, std::move(transport));
  const std::string expected = "huihui-qwen3-omni-30b-a3b-instruct-abliterated";
  assert(llm.config().model == expected);
  if (seed_apply(vfs, "bluebookos", llm.config().seed_toml()) != Err::Ok) return 1;
  auto seed = vfs.read_text("/etc/bluebookos.toml");
  assert(is_ok(seed.err));
  assert(seed.value.find("model = \"" + expected + "\"") != std::string::npos);
  assert(seed.value.find("base_url = \"" + llm.config().base_url + "\"") != std::string::npos);
  Tools tools(vfs, vcs, persist, llm, uni, "/home/user");

  // Chat output and retained context have independent budgets. Exercise the
  // kernel itself, since a hardcoded limit at this call site clipped long turns.
  assert(seed.value.find("context_tokens = 131072") != std::string::npos);
  const auto info = tools.dispatch({"k", "kernel_info", json::object()});
  assert(info.value["context_tokens"] == 131072 && info.value["max_tokens"] == 4096);
  {
    Kernel kernel(vfs, vcs, persist, llm, uni);
    wire->response = "data: {\"choices\":[{\"delta\":{\"content\":\"Done\"}}]}\n\ndata: [DONE]\n\n";
    auto& history = kernel.session().history;
    for (int i = 0; i < 50; ++i) {
      history.push_back({Message::User, std::string(9600, 'a')});
      history.push_back({Message::Assistant, "Okay"});
    }
    assert(is_ok(kernel.handle_user_input("What did I ask first?")));
    const auto& sent = wire->request.at("messages");
    assert(sent.size() == 102);  // ~120k prompt, system and current user included.
    assert(sent.front()["role"] == "system" && sent.back()["content"] == "What did I ask first?");
    assert(wire->request["max_tokens"] == 4096);

    // Reserve space for output, tools and template overhead. Never send only
    // system text when the current request alone exceeds the input budget.
    int before = wire->attempts;
    assert(kernel.handle_user_input(std::string(504000, 'x')) == Err::ContextExceeded);
    assert(wire->attempts == before);

    // The model's real tokenizer can count more than the local approximation.
    // Retry the active turn, keeping the old tool pair intact on disk.
    history.clear();
    history.push_back({Message::User, "earlier"});
    history.push_back({Message::Assistant, "", "", "", {{"t", "fs_read", json::object()}}});
    history.push_back({Message::Tool, "{}", "fs_read", "t"});
    history.push_back({Message::Assistant, "Okay"});
    wire->reject_once = Err::ContextExceeded;
    assert(is_ok(kernel.handle_user_input("latest")));
    assert(wire->attempts == before + 2);
    assert(wire->request["messages"].size() == 2);
    assert(wire->request["messages"][1]["content"] == "latest");
    assert(history.size() == 6 && history[2].tool_call_id == "t");

    wire->reject_once = Err::Http;
    assert(kernel.handle_user_input("ordinary failure") == Err::Http);
    assert(wire->attempts == before + 3);
  }

  // A speaker label alone is not an answer. Recover without adding a turn,
  // passing the placeholder back to the model, or repeating a tool action.
  {
    Kernel kernel(vfs, vcs, persist, llm, uni);
    const auto& history = kernel.session().history;
    auto reply = [](const std::string& content) {
      return "data: {\"choices\":[{\"delta\":{\"content\":" + json(content).dump() +
             "}}]}\n\ndata: [DONE]\n\n";
    };
    const std::string label = "<entity_name_in_bold>entity Aria</entity_name_in_bold>";
    const auto before = wire->attempts;
    wire->scripted = {reply("  " + label + "\n"), reply("Here is the answer.")};
    auto result = run_terminal("ask what happened?", vfs, kernel, persist);
    assert(!result.code && result.assistant == "Here is the answer.");
    assert(wire->attempts == before + 2 && !wire->request.contains("tools"));
    assert(history.size() == 2 && history[0].content == "what happened?");
    assert(wire->request["messages"].size() == 2);
    assert(wire->request["messages"][0]["content"].get<std::string>().starts_with(raw));

    wire->response = reply(label + "\nA real answer");
    assert(is_ok(kernel.handle_user_input("again")));
    assert(wire->attempts == before + 3 && history.back().content == "A real answer");

    // A provider may emit a call even with tools disabled. Preserve the
    // earlier tool result but ignore that second action.
    const std::string action = R"(data: {"choices":[{"delta":{"tool_calls":[{"id":"call_A","function":{"name":"fs_cd","arguments":{"path":"/etc"}}}]}}]}

data: [DONE]

)";
    wire->scripted = {action, reply("**Aria**:"), action};
    assert(is_ok(kernel.handle_user_input("change directory")));
    assert(wire->attempts == before + 6 && !wire->request.contains("tools"));
    assert(wire->request["messages"].back()["tool_call_id"] == "call_A");
    assert(history.size() == 8 && history[6].role == Message::Tool);
    assert(history.back().role == Message::Assistant && history.back().content.find("man NAME") != std::string::npos);
    assert(kernel.tools().events().size() == 1);
    wire->response = reply(label);
    assert(is_ok(kernel.handle_user_input("try again")));
    assert(wire->attempts == before + 8 && history.size() == 10);
    assert(history.back().content.find("rephrasing") != std::string::npos);
    wire->scripted.assign(7, action);
    wire->scripted.push_back(reply("The results are ready."));
    assert(is_ok(kernel.handle_user_input("another request")));
    assert(history.back().content == "The results are ready." && !wire->request.contains("tools"));
    wire->response = action;
    auto capped = run_terminal("ask keep looking", vfs, kernel, persist);
    assert(capped.code && capped.assistant.find("tool limit") != std::string::npos);
    assert(wire->attempts == before + 24 && kernel.tools().events().size() == 7);
  }

  // Qwen can start a tool call in the same delta as a null content field.
  {
    std::vector<json> schema = json::parse(KERNEL_TOOLS_JSON);
    assert(schema.size() == 20);
    wire->response = R"(data: {"choices":[{"delta":{"content":null,"tool_calls":[{"index":0,"id":"call_A","function":{"name":"fs_read","arguments":"{\"path\":"}}]}}]}

data: {"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"\"/etc/bluebookos.toml\"}"}}]},"finish_reason":"tool_calls"}]}

data: [DONE]

)";
    ChatResponse reply;
    int callbacks = 0;
    std::vector<ChatMessage> messages = {{"user", "Check the model in /etc/bluebookos.toml"}};
    auto err = llm.chat(messages, schema, true, true, {}, [&](const ToolCall&) { ++callbacks; }, reply);
    if (!is_ok(err) || reply.tool_calls.size() != 1) return 1;
    assert(reply.ok && reply.http_status == 200 && callbacks == 1);
    assert(wire->request["model"] == expected);
    assert(wire->request["tool_choice"] == "auto");
    assert(!wire->request.contains("chat_template_kwargs"));
    assert(!wire->request.contains("think"));
    const auto& call = reply.tool_calls.front();
    assert(call.name == "fs_read" && call.id == "call_A");
    auto result = tools.dispatch(call);
    assert(is_ok(result.err) && result.value["text"] == seed.value);
    messages.push_back({"assistant", "", "", reply.tool_calls});
    messages.push_back({"tool", result.value.dump(), call.id});
    wire->response = "data: {\"choices\":[{\"delta\":{\"content\":\"Done\"}}]}\r\n\r\ndata: [DONE]";
    err = llm.chat(messages, schema, true, true, {}, {}, reply);
    assert(is_ok(err) && reply.text == "Done" && reply.tool_calls.empty());
    auto& history = wire->request["messages"];
    assert(history[1]["tool_calls"][0]["id"] == history[2]["tool_call_id"]);
    assert(history[1]["tool_calls"][0]["function"]["arguments"].is_string());

    // A truncated stream must never dispatch a partial tool call.
    wire->response = "data: {\"choices\":[{\"delta\":{\"content\":\"partial\"}}]}\n";
    err = llm.chat(messages, schema, true, true, {}, {}, reply);
    assert(!is_ok(err) && !reply.ok);
  }

  // fs_write then fs_read through dispatch
  {
    ToolCall c{"w1", "fs_write", json::object()};
    c.args["path"] = "/home/user/note.txt";
    c.args["text"] = "hello tools";
    c.args["mkdirs"] = true;
    auto r = tools.dispatch(c);
    assert(is_ok(r.err));
    assert(r.value.contains("id"));
    std::cout << "write: " << r.value.dump() << "\n";
  }
  {
    ToolCall c{"r1", "fs_read", json::object()};
    c.args["path"] = "/home/user/note.txt";
    auto r = tools.dispatch(c);
    assert(is_ok(r.err));
    assert(r.value["text"] == "hello tools");
    std::cout << "read: " << r.value.dump() << "\n";
  }
  // cd
  {
    ToolCall c{"cd1", "fs_cd", json::object()};
    c.args["path"] = "/home/user";
    auto r = tools.dispatch(c);
    assert(is_ok(r.err));
    assert(r.value["cwd"] == "/home/user");
    assert(tools.cwd() == "/home/user");
  }

  std::cout << "test_tools: PASS\n";
  return 0;
}
