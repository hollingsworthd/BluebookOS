#include "kernel/shell.hpp"
#include "fs/vfs.hpp"
#include "util/path.hpp"
#include <fnmatch.h>
#include <string_view>

namespace {
using namespace std;
using Args = vector<string>;
constexpr size_t max_chain = 128;
constexpr size_t max_input = 32 * 1024 * 1024;
string absolute(const string& cwd, const string& name) {
  return normalize_path(is_absolute(name) ? name : cwd + "/" + name);
}

Args expand(const Command& cmd, VFS& fs, const string& cwd) {
  Args args;
  for (size_t i = 0; i < cmd.args.size(); ++i) {
    const auto& word = cmd.args[i];
    if (cmd.quoted[i]) { args.push_back(word); continue; }
    auto slash = word.rfind('/');
    string dir = word.substr(0, slash+1);
    auto pattern = word.substr(slash+1);
    if (!args.empty() && pattern.find_first_of("*?[") != string::npos) {
      auto list = fs.list(absolute(cwd, dir));
      size_t before = args.size();
      for (const auto& ent : list.value)
        if (fnmatch(pattern.c_str(), ent.name.c_str(), FNM_PERIOD) == 0) args.push_back(dir+ent.name);
      if (before != args.size()) continue;
    }
    args.push_back(word);
  }
  return args;
}
}  // namespace

Result<vector<Command>> parse_commands(const string& line) {
  vector<Command> commands;
  Command cmd;
  string word;
  char quote = 0, redirect = 0;
  bool started = false, quoted = false, empty_redirect = false;
  auto finish = [&] {
    if (!started) return;
    if (redirect) {
      if (word.empty()) empty_redirect = true;
      (redirect == '<' ? cmd.input_file : cmd.output_file) = std::move(word);
      redirect = 0;
    } else {
      cmd.quoted.push_back(quoted);
      cmd.args.push_back(std::move(word));
    }
    word.clear();
    started = quoted = false;
  };
  if (line.find('\0') != string::npos || line.size() > 65536)
    return {Err::Tool, {}, "invalid or oversized command"};
  for (size_t i = 0; i < line.size(); ++i) {
    char c = line[i];
    if (!quote && (c == ' ' || c == '\t' || c == '\r')) { finish(); continue; }
    if (!quote && (c == '>' || c == '<')) {
      finish();
      if (redirect || !(c == '>' ? cmd.output_file : cmd.input_file).empty())
        return {Err::Tool, {}, "expected one redirection path"};
      redirect = c;
      if (c == '>' && i+1 < line.size() && line[i+1] == '>') { cmd.append = true; ++i; }
      continue;
    }
    if (!quote && (c == '|' || c == ';' || c == '\n' || (c == '&' && line[i+1] == '&'))) {
      finish();
      if (cmd.args.empty() && c == '\n' && !redirect) continue;
      if (cmd.args.empty() || redirect) return {Err::Tool, {}, "missing command or path"};
      cmd.next = c == '\n' ? ';' : c;
      if ((c == '|' || c == '&') && line[i+1] == c) { cmd.next += c; ++i; }
      commands.push_back(std::move(cmd));
      if (commands.size() >= max_chain) return {Err::Overflow, {}, "too many commands"};
      cmd = {};
      continue;
    }
    started = true;
    if (c == '\\' && quote != '\'') {
      if (++i == line.size()) return {Err::Tool, {}, "incomplete escape"};
      if (quote && string_view("\\\"$`").find(line[i]) == string::npos) word += '\\';
      word += line[i];
      quoted = true;
    } else if (c == quote) quote = 0;
    else if (!quote && (c == '"' || c == '\'')) { quote = c; quoted = true; }
    else word += c;
  }
  if (quote) return {Err::Tool, {}, "unclosed quote"};
  finish();
  if (redirect || empty_redirect) return {Err::Tool, {}, "missing path"};
  if (!cmd.args.empty()) commands.push_back(std::move(cmd));
  else if (commands.empty() || commands.back().next != ";") return {Err::Tool, {}, "missing command"};
  return {Err::Ok, std::move(commands)};
}

TerminalReply execute_commands(const vector<Command>& commands, VFS& fs, const string& cwd,
                               const string& input, const RunCommand& run) {
  TerminalReply reply;
  string data = input;
  size_t remaining = 64 * 1024 * 1024;
  bool skip = false;
  for (const auto& command : commands) {
    if (!skip) {
      TerminalReply part;
      const auto target = command.output_file.empty() ? string{} : absolute(cwd, command.output_file);
      if (!target.empty()) {
        if (fs.is_synthetic(target)) part = TerminalReply::error(target + ": read-only");
        else if (is_ok(fs.resolve_dir(target).err)) part = TerminalReply::error(target + ": is a directory");
        else if (!is_ok(fs.resolve_dir(parent_path(target)).err))
          part = TerminalReply::error(target + ": parent directory not found");
      }
      if (!part.code && !command.input_file.empty()) {
        auto path = absolute(cwd,command.input_file);
        auto file = fs.read(path);
        if (!is_ok(file.err)) part = TerminalReply::error(file.msg);
        else if (file.value.size() > max_input) part = TerminalReply::error("input data limit exceeded");
        else data.assign(file.value.begin(),file.value.end());
      }
      const bool ready = !part.code;
      if (ready) part = run(expand(command,fs,cwd), data);
      data.clear();
      reply.code = part.code;
      reply.sync |= part.sync;
      if (part.clear) { reply.output.clear(); reply.errors.clear(); reply.clear = true; }
      if (!part.assistant.empty()) reply.assistant = std::move(part.assistant);
      for (auto& error : part.errors) {
        if (error.size() > remaining) return TerminalReply::error("command output limit exceeded");
        remaining -= error.size();
        reply.errors.push_back(std::move(error));
      }
      if (ready && (command.next == "|" || !target.empty())) {
        if (part.output.size() == 1) {
          if (part.output[0].size() > max_input) return TerminalReply::error("pipeline data limit exceeded");
          data = std::move(part.output.front());
        } else {
          for (const auto& line : part.output) {
            if (line.size() > max_input - data.size()) return TerminalReply::error("pipeline data limit exceeded");
            data += line;
          }
        }
        if (!target.empty()) {
          ByteVec bytes;
          if (command.append && fs.exists(target)) {
            auto file = fs.read(target);
            if (!is_ok(file.err)) return TerminalReply::error(file.msg);
            bytes = std::move(file.value);
          }
          bytes.insert(bytes.end(),data.begin(),data.end());
          auto written = fs.write(target,bytes,Create::May,false);
          if (!is_ok(written.err)) return TerminalReply::error(written.msg);
          data.clear();
        }
      } else for (auto& line : part.output) {
        if (line.size() > remaining) return TerminalReply::error("command output limit exceeded");
        remaining -= line.size();
        reply.output.push_back(std::move(line));
      }
    }
    if (command.next != "|")
      skip = (command.next == "&&" && reply.code != 0) || (command.next == "||" && reply.code == 0);
  }
  return reply;
}
