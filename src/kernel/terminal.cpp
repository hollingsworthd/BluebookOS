#include "kernel/terminal.hpp"
#include "kernel/applets.hpp"
#include "kernel/kernel.hpp"
#include "kernel/shell.hpp"
#include "util/path.hpp"
#include "util/utf8.hpp"

namespace {
using Args = std::vector<std::string>;
constexpr std::string_view whitespace = " \t\r\n";

TerminalReply failure(const std::string& message) {
  return {{message}, {}, false, 1};
}

TerminalReply chat(Kernel& kernel, const std::string& text) {
  const Err error = kernel.handle_user_input(text);
  if (error == Err::ContextExceeded) return failure(Kernel::context_error);
  if (!is_ok(error)) return failure(std::string("chat: ") + err_name(error));
  const auto& history = kernel.session().history;
  if (history.empty() || history.back().role != Message::Assistant) return {};
  const auto& content = history.back().content;
  return {{content}, content};
}

TerminalReply execute(const Args& args, VFS& vfs, Kernel& kernel, const std::string& input) {
  auto& cwd = kernel.session().cwd;
  auto failure = [](const std::string& message) { return TerminalReply::error(message); };
  const auto& cmd = args[0];
  TerminalReply reply;
  if (cmd == "help") {
    reply.output = {
      "busybox --list shows the compiled commands. Use NAME --help for options.",
      "Shell: cd, clear, help, info, vcs, ask TEXT, run NAME [args]. Use |, <, >, >>, && or ||.",
      "Other program names generate a JavaScript plugin once. Use quotes for arguments with spaces.",
      "Choose Host for an interactive host terminal."
    };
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
    auto result = kernel.tools().run_program(args[name], {args.begin()+name+1, args.end()}, input);
    if (!is_ok(result.err))
      return failure(args[name] + ": " + (result.msg.empty() ? err_name(result.err) : result.msg));
    auto& output = result.value.at("stdout").get_ref<std::string&>();
    auto& errors = result.value.at("stderr").get_ref<std::string&>();
    if (!output.empty()) reply.output.push_back(std::move(output));
    if (!errors.empty()) reply.errors.push_back(std::move(errors));
    reply.clear = result.value.value("clear", false);
    reply.code = result.value.at("code");
    if (reply.code && !result.value.contains("runtime"))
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
    return chat(kernel, line.substr(prompt));
  }
  kernel.tools().clear_events();
  auto parsed = parse_commands(line);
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
