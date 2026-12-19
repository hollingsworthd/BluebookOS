#pragma once

#include "core/json.hpp"
#include "core/types.hpp"
#include "fs/persist.hpp"
#include "fs/vfs.hpp"
#include "kernel/tools.hpp"
#include "llm/client.hpp"
#include "prompt/assemble.hpp"
#include "prompt/uni.hpp"
#include "vcs/ops.hpp"

#include <string>
#include <vector>

struct Message {
  enum Role { System, User, Assistant, Tool } role = User;
  std::string content;
  std::string tool_name;     // tool role
  std::string tool_call_id;  // tool role
  std::vector<ToolCall> tool_calls;  // assistant
};

struct Session {
  std::vector<Message> history;  // does not include the system prompt
  std::string cwd = "/home/user";
  uint64_t turn = 0;
};

class Kernel {
public:
  Kernel(VFS& vfs, VcsOps& vcs, Persist& persist, LLMClient& llm, const Uni& uni);

  // Entry point for a line of user input (terminal or chat). Runs the tool loop.
  Err handle_user_input(const std::string& text);
  static constexpr const char* context_error =
      "This turn exceeds the model context. Send a shorter request or read a smaller file.";

  Session& session() { return session_; }
  const Session& session() const { return session_; }
  Tools& tools() { return tools_; }

  Err save_session();
  Err load_session();

  const std::string& addendum() const { return addendum_; }

private:
  Err tool_rounds(const std::string& user_text);
  std::vector<WireMessage> history_to_wire() const;

  VFS& vfs_;
  VcsOps& vcs_;
  Persist& persist_;
  LLMClient& llm_;
  const Uni& uni_;
  Session session_;
  Tools tools_;
  std::string addendum_;
};
