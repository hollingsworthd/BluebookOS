#include "kernel/terminal.hpp"
#include "kernel/applets.hpp"
#include "kernel/kernel.hpp"
#include "kernel/shell.hpp"
#include "util/path.hpp"
#include "util/utf8.hpp"

#include <sstream>

std::string usage_question(const std::string& text) {
  const auto start = text.find_first_not_of(" \t\r\n");
  if (text.size() > 256 || start == text.npos || (text[start] != 'h' && text[start] != 'H')) return {};
  std::istringstream words(text);
  std::vector<std::string> parts;
  for (std::string word; words >> word;) parts.push_back(std::move(word));
  if (parts.size() < 4) return {};
  auto name = std::move(parts.back());
  if (name.ends_with('?')) name.pop_back();
  if (name.starts_with("/bin/")) name.erase(0, 5);
  if (!valid_program_name(name)) return {};
  parts.pop_back();
  std::string phrase;
  for (auto& part : parts) {
    if (!phrase.empty()) phrase += ' ';
    for (char c : part) phrase += (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
  }
  for (auto prefix : {"how do i use", "how to use", "how do i run", "how to run"}) {
    if (phrase == prefix || phrase == std::string(prefix) + " command" ||
        phrase == std::string(prefix) + " the command") return name;
  }
  return {};
}

namespace {
using Args = std::vector<std::string>;
constexpr std::string_view whitespace = " \t\r\n";

TerminalReply failure(const std::string& message) {
  return {{message}, {}, false, 1};
}

TerminalReply chat(Kernel& kernel, const std::string& text) {
  const Err error = kernel.handle_user_input(text);
  if (error == Err::ContextExceeded) return failure(Kernel::context_error);
  if (error == Err::Llm) return failure("chat: incomplete model reply. Try again or use man NAME for command help.");
  if (!is_ok(error) && error != Err::Overflow) return failure(std::string("chat: ") + err_name(error));
  const auto& history = kernel.session().history;
  if (history.empty() || history.back().role != Message::Assistant) return {};
  const auto& content = history.back().content;
  return {{content}, content, false, is_ok(error) ? 0 : 1};
}

TerminalReply execute(const Args& args, VFS& vfs, Kernel& kernel, const std::string& input) {
  auto& cwd = kernel.session().cwd;
  auto failure = [](const std::string& message) { return TerminalReply::error(message); };
  const auto& cmd = args[0];
  TerminalReply reply;
  if (args.size() == 2 && (args[1] == "--help" || args[1] == "-h") && !builtin_usage(cmd).empty())
    return execute({"man", cmd}, vfs, kernel, "");
  if (cmd == "help" && args.size() == 1) {
    reply.output = {
      "Use man NAME for virtual help, man --linux NAME for a Linux reference, or man SECTION NAME.",
      "List compiled programs with busybox --list and installed utilities with ls /bin.",
      "Use cd, clear, info, git, vcs, ask TEXT or run NAME [args]. Use |, <, >, >>, && or ||.",
      "A new name generates a text utility. Use generate NAME DESCRIPTION to specify its behavior.",
      "Try tidelock for a puzzle game. Host opens an offline LAN guest or an authenticated local owner shell."
    };
  } else if (cmd == "generate") {
    if (args.size() < 3) return failure("Usage: generate NAME DESCRIPTION");
    std::string spec;
    for (size_t i = 2; i < args.size(); ++i) {
      if (!spec.empty()) spec += ' ';
      spec += args[i];
    }
    if (spec.find_first_not_of(whitespace) == spec.npos) return failure("Usage: generate NAME DESCRIPTION");
    auto result = kernel.tools().dispatch({"generate", "kernel_generate",
        {{"kind", "utility"}, {"name", args[1]}, {"spec", spec}}});
    if (!is_ok(result.err)) return failure("generate: " + result.msg);
    reply.output.push_back("Ready at /bin/" + args[1] + ". Use man " + args[1] + " for usage.\n");
  } else if (cmd == "cd") {
    std::string target = args.size() > 1 ? args[1] : "/home/user";
    auto path = normalize_path(is_absolute(target) ? target : cwd + "/" + target);
    auto dir = vfs.resolve_dir(path);
    if (!is_ok(dir.err)) return failure("cd: " + dir.msg);
    cwd = path;
    kernel.tools().set_cwd(path);
    if (!is_ok(kernel.save_session())) return failure("cd: failed to save session");
  } else if (cmd == "info" || cmd == "git" || cmd == "vcs") {
    ToolCall call{"info", "kernel_info", json::object()};
    if (cmd != "info") {
      if (args.size() < 2) return failure("vcs <status|log|branch|add|commit|diff>");
      const auto& sub = args[1];
      call = {sub, "vcs_" + sub, json::object()};
      if (sub == "add") call.args["path"] = args.size() > 2 ? args[2] : ".";
      else if (sub == "commit") {
        size_t first = args.size() > 2 && args[2] == "-m" ? 3 : 2;
        std::string message;
        for (size_t i = first; i < args.size(); ++i) {
          if (i > first) message += ' ';
          message += args[i];
        }
        call.args["message"] = message.empty() ? "commit" : message;
      } else if (sub != "status" && sub != "log" && sub != "branch" && sub != "diff") {
        return failure("vcs: unknown subcommand " + sub);
      }
    }
    auto result = kernel.tools().dispatch(call);
    if (!is_ok(result.err)) return failure(cmd + ": " + result.msg);
    reply.output.push_back(result.value.dump(2));
  } else {
    const size_t name = cmd == "run" ? 1 : 0;
    if (name >= args.size() || args[name].empty()) return failure("usage: run NAME [args]");
    auto result = kernel.tools().run_program(cmd == "help" ? "man" : args[name],
                                              {args.begin()+name+1, args.end()}, input);
    if (!is_ok(result.err))
      return failure(args[name] + ": " + (result.msg.empty() ? err_name(result.err) : result.msg));
    auto& output = result.value.at("stdout").get_ref<std::string&>();
    auto& errors = result.value.at("stderr").get_ref<std::string&>();
    if (!output.empty()) reply.output.push_back(std::move(output));
    if (!errors.empty()) reply.errors.push_back(std::move(errors));
    reply.clear = result.value.value("clear", false);
    reply.code = result.value.at("code");
    if (!result.value.value("installed", true))
      reply.errors.push_back(args[name] + " was not installed. Retry with example arguments or use generate " +
                             args[name] + " DESCRIPTION.");
    else if (reply.code && !result.value.contains("runtime"))
      reply.errors.push_back("exit code " + std::to_string(reply.code));
  }
  return reply;
}
}  // namespace

TerminalReply run_terminal(const std::string& line, VFS& vfs, Kernel& kernel,
                           Persist& persist, InputMode mode, TerminalSize size) {
  terminal_size = size;
  auto start = line.find_first_not_of(whitespace);
  if (start == std::string::npos) return {};
  if (line.find('\0') != std::string::npos) return failure("invalid input");
  if (!is_ok(persist.refresh(vfs))) return failure("could not refresh virtual filesystem");
  if (mode == InputMode::Chat) return chat(kernel, line);

  // Preserve apostrophes, quotes and spacing in dialog input.
  auto prefix = line.substr(start, line.find_first_of(whitespace,start)-start);
  if (prefix == "ask") {
    auto prompt = line.find_first_not_of(whitespace, start+3);
    if (prompt == std::string::npos) return failure("usage: ask TEXT");
    const auto query = line.substr(prompt);
    if (query != "-h" && query != "--help") return chat(kernel, query);
  }
  kernel.tools().clear_events();
  const auto subject = usage_question(line);
  auto parsed = parse_commands(subject.empty() ? line : "man " + subject);
  if (!is_ok(parsed.err)) return failure(parsed.msg);
  bool redirect = false;
  for (const auto& command : parsed.value) redirect |= !command.output_file.empty();
  auto result = execute_commands(parsed.value, vfs, kernel.session().cwd, "",
      [&](const Args& args, const std::string& input) { return execute(args, vfs, kernel, input); });
  if (redirect && !is_ok(persist.flush(vfs))) return failure("could not save redirected output");
  for (auto& error : result.errors) result.output.push_back(std::move(error));
  result.errors.clear();
  for (auto& text : result.output) {
    // Keep pipeline data byte-exact until it reaches a text display.
    if (!is_valid_utf8(text) || text.find('\0') != std::string::npos)
      text = "Binary output (" + std::to_string(text.size()) + " bytes). Redirect to a file or pipe to xxd.";
    else if (text.ends_with('\n')) text.pop_back();
  }
  return result;
}
