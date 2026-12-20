#pragma once

#include "core/types.hpp"
#include "kernel/terminal.hpp"
#include <functional>

struct Command {
  std::vector<std::string> args;
  std::vector<bool> quoted;
  std::string input_file, output_file;
  bool append = false;
  std::string next;
};

Result<std::vector<Command>> parse_commands(const std::string& line);
using RunCommand = std::function<TerminalReply(const std::vector<std::string>&, const std::string&)>;
TerminalReply execute_commands(const std::vector<Command>& commands, VFS& fs, const std::string& cwd,
                               const std::string& input, const RunCommand& run);
