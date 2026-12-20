#pragma once

#include <string>
#include <vector>

class Kernel;
class Persist;
class VFS;

enum class InputMode { Terminal, Chat };

struct TerminalSize {
  int cols = 80;
  int rows = 24;
};
// Includes nested sh commands. Concurrent daemon clients have independent sizes.
inline thread_local TerminalSize terminal_size;

struct TerminalReply {
  // Keep streams separate while composing commands. run_terminal merges
  // them at the display boundary for existing native and web clients.
  std::vector<std::string> output;
  std::string assistant;
  bool clear = false;
  int code = 0;
  std::vector<std::string> errors;
  bool sync = false;

  static TerminalReply error(const std::string& message, int status = 1) {
    TerminalReply result;
    result.code = status;
    result.errors.push_back(message);
    return result;
  }
};

// Match a standalone question about a single command, without evaluating shell syntax.
std::string usage_question(const std::string& text);

TerminalReply run_terminal(const std::string& line, VFS& vfs, Kernel& kernel,
                           Persist& persist, InputMode mode = InputMode::Terminal,
                           TerminalSize size = {});
