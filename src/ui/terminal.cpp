#include "ui/terminal.hpp"
#include "core/hash.hpp"
#include "core/time.hpp"
#include "fs/vfs.hpp"
#include "kernel/kernel.hpp"
#include "util/path.hpp"

#include <imgui.h>
#include <sstream>

namespace {

void term_out(UiContext& ctx, const std::string& line) {
  ctx.term_lines.push_back(line);
  while (ctx.term_lines.size() > 2000) ctx.term_lines.erase(ctx.term_lines.begin());
  ctx.term_auto_scroll = true;
}

std::vector<std::string> shell_split(const std::string& line) {
  std::vector<std::string> args;
  std::string cur;
  bool in_q = false;
  for (char c : line) {
    if (c == '"') { in_q = !in_q; continue; }
    if (c == ' ' && !in_q) {
      if (!cur.empty()) { args.push_back(cur); cur.clear(); }
    } else cur.push_back(c);
  }
  if (!cur.empty()) args.push_back(cur);
  return args;
}

}  // namespace

void render_terminal(UiContext& ctx) {
  if (!ImGui::Begin("Terminal")) { ImGui::End(); return; }
  ImGui::TextWrapped("BlueBook.os  type 'help'  (unknown lines go to the kernel)");
  ImGui::Separator();

  // output area
  ImGui::BeginChild("term_out", ImVec2(0, -120), true);
  for (const auto& l : ctx.term_lines) ImGui::TextUnformatted(l.c_str());
  if (ctx.term_auto_scroll) ImGui::SetScrollHereY(1.0f);
  ctx.term_auto_scroll = false;
  ImGui::EndChild();

  static char buf[512] = {};
  if (ImGui::InputText("##term_input", buf, sizeof(buf),
                       ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_EscapeClearsAll,
                       nullptr, nullptr)) {
    std::string line = buf;
    buf[0] = '\0';
    if (!line.empty()) {
      term_out(ctx, "bbos:" + ctx.kernel.session().cwd + "$ " + line);
      std::vector<std::string> args = shell_split(line);
      if (args.empty()) { ImGui::End(); return; }
      const std::string& cmd = args[0];

      auto rest = [&](size_t from = 1) -> std::string {
        std::string out;
        for (size_t i = from; i < args.size(); ++i) {
          if (i > from) out.push_back(' ');
          out += args[i];
        }
        return out;
      };

      if (cmd == "help") {
        term_out(ctx, "builtins: help ls cd pwd cat touch rm mkdir echo date clear git vcs info reboot");
        term_out(ctx, "anything else is sent to the kernel (Aria).");
      } else if (cmd == "pwd") {
        term_out(ctx, ctx.kernel.session().cwd);
      } else if (cmd == "cd") {
        std::string target = args.size() > 1 ? args[1] : "/home/user";
        std::string np = normalize_path((target[0] == '/') ? target
                           : (ctx.kernel.session().cwd == "/" ? "/" + target
                           : ctx.kernel.session().cwd + "/" + target));
        auto s = ctx.vfs.stat(np);
        if (is_ok(s.err) && s.value.kind == NodeKind::Dir) {
          ctx.kernel.session().cwd = np;
          ctx.tools.set_cwd(np);
        } else {
          term_out(ctx, "cd: no such directory: " + target);
        }
      } else if (cmd == "ls") {
        std::string target = args.size() > 1 ? args[1] : ctx.kernel.session().cwd;
        std::string np = normalize_path((target[0] == '/') ? target
                           : (ctx.kernel.session().cwd == "/" ? "/" + target
                           : ctx.kernel.session().cwd + "/" + target));
        auto l = ctx.vfs.list(np);
        if (!is_ok(l.err)) { term_out(ctx, "ls: " + l.msg); }
        else {
          for (const auto& d : l.value) {
            term_out(ctx, std::string(d.kind == NodeKind::Dir ? "d" : "-") +
                             "  " + d.name);
          }
        }
      } else if (cmd == "cat") {
        if (args.size() < 2) { term_out(ctx, "cat: missing operand"); }
        else {
          std::string np = normalize_path((args[1][0] == '/') ? args[1]
                             : (ctx.kernel.session().cwd == "/" ? "/" + args[1]
                             : ctx.kernel.session().cwd + "/" + args[1]));
          auto rd = ctx.vfs.read_text(np);
          if (!is_ok(rd.err)) term_out(ctx, "cat: " + rd.msg);
          else term_out(ctx, rd.value);
        }
      } else if (cmd == "touch") {
        if (args.size() < 2) { term_out(ctx, "touch: missing operand"); }
        else {
          std::string np = normalize_path((args[1][0] == '/') ? args[1]
                             : (ctx.kernel.session().cwd == "/" ? "/" + args[1]
                             : ctx.kernel.session().cwd + "/" + args[1]));
          if (!ctx.vfs.exists(np)) {
            auto w = ctx.vfs.write(np, ByteVec{}, Create::May, true);
            if (!is_ok(w.err)) term_out(ctx, "touch: " + w.msg);
          }
        }
      } else if (cmd == "mkdir") {
        if (args.size() < 2) { term_out(ctx, "mkdir: missing operand"); }
        else {
          std::string np = normalize_path((args[1][0] == '/') ? args[1]
                             : (ctx.kernel.session().cwd == "/" ? "/" + args[1]
                             : ctx.kernel.session().cwd + "/" + args[1]));
          auto m = ctx.vfs.mkdir(np, true);
          if (!is_ok(m.err)) term_out(ctx, "mkdir: " + m.msg);
        }
      } else if (cmd == "rm") {
        if (args.size() < 2) { term_out(ctx, "rm: missing operand"); }
        else {
          std::string np = normalize_path((args[1][0] == '/') ? args[1]
                             : (ctx.kernel.session().cwd == "/" ? "/" + args[1]
                             : ctx.kernel.session().cwd + "/" + args[1]));
          auto rm = ctx.vfs.remove(np, true);
          if (!is_ok(rm.err)) term_out(ctx, "rm: " + rm.msg);
        }
      } else if (cmd == "echo") {
        std::string out = rest(1);
        // redirect: echo ... > path
        size_t gt = out.find('>');
        if (gt != std::string::npos) {
          std::string val = out.substr(0, gt);
          std::string path = out.substr(gt + 1);
          // trim
          while (!val.empty() && val.back() == ' ') val.pop_back();
          while (!path.empty() && path[0] == ' ') path.erase(path.begin());
          std::string np = normalize_path((path[0] == '/') ? path
                                 : (ctx.kernel.session().cwd == "/" ? "/" + path
                                 : ctx.kernel.session().cwd + "/" + path));
          auto w = ctx.vfs.write(np, ByteVec(val.begin(), val.end()), Create::May, true);
          if (!is_ok(w.err)) term_out(ctx, "echo: " + w.msg);
        } else {
          term_out(ctx, out);
        }
      } else if (cmd == "date") {
        term_out(ctx, now_iso8601());
      } else if (cmd == "clear") {
        ctx.term_lines.clear();
      } else if (cmd == "info") {
        auto r = ctx.tools.dispatch(ToolCall{"info", "kernel_info", json::object()});
        term_out(ctx, r.value.dump());
      } else if (cmd == "git" || cmd == "vcs") {
        if (args.size() < 2) { term_out(ctx, "vcs <subcommand>"); }
        else {
          std::string sub = args[1];
          ToolCall tc{sub, sub, json::object()};
          if (sub == "status") tc.name = "vcs_status";
          else if (sub == "log") tc.name = "vcs_log";
          else if (sub == "branch") tc.name = "vcs_branch";
          else { term_out(ctx, "vcs: unknown subcommand " + sub); ImGui::End(); return; }
          auto r = ctx.tools.dispatch(tc);
          term_out(ctx, r.value.dump());
        }
      } else if (cmd == "reboot") {
        term_out(ctx, "reboot: use --reset flag to reseed.");
      } else {
        // send to kernel
        if (ctx.kernel.handle_user_input(line) == Err::ContextExceeded)
          term_out(ctx, Kernel::context_error);
        // append assistant replies from history
        auto& hist = ctx.kernel.session().history;
        if (!hist.empty()) {
          auto& last = hist.back();
          if (last.role == Message::Assistant && !last.content.empty())
            term_out(ctx, last.content);
        }
      }
    }
  }
  ImGui::End();
}
