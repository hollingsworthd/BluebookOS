#include "ui/shell.hpp"
#include "ui/terminal.hpp"
#include "ui/files.hpp"
#include "ui/inspector.hpp"
#include "ui/chat.hpp"
#include "ui/theme.hpp"

#include <sokol_gfx.h>
#include <sokol_app.h>
#include <sokol_glue.h>
#include <sokol_imgui.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <utility>

#ifdef BLUEBOOKOS_WASM
#include "platform/home.hpp"
#include <emscripten.h>
#endif

void UiContext::submit(std::function<void()> action) {
  if (pending) return;
  pending = [this, run = std::move(action)] {
    try { run(); }
    catch (const std::exception& e) { term_out(std::string("Command failed: ") + e.what()); }
  };
#ifdef BLUEBOOKOS_WASM
  // Asyncify may suspend for fetch and IDBFS. Keep the Sokol callback
  // synchronous and block further frame submissions until both complete.
  EM_ASM({ Module['bluebookosProgress']?.(""); });
  emscripten_async_call([](void* data) {
    auto& ctx = *static_cast<UiContext*>(data);
    auto* db = ctx.persist.db().handle();
    const auto changes = sqlite3_total_changes64(db);
    const auto& session = ctx.kernel.session();
    const auto cwd = session.cwd;
    const auto messages = session.history.size();
    ctx.pending();
    EM_ASM({ Module['bluebookosProgress']?.(null); });
    // Running a cached command touches neither SQLite nor session.json.
    if (ctx.sync_failed || sqlite3_total_changes64(db) != changes ||
        session.cwd != cwd || session.history.size() != messages) {
      ctx.sync_failed = !bluebookos_sync_home();
      if (ctx.sync_failed)
        ctx.term_out("Browser storage write failed. Changes may be lost on reload.");
    }
    ctx.pending = {};
  }, this, 0);
#endif
}

Shell::Shell(UiContext ctx) : ctx_(std::move(ctx)) {}

bool Shell::busy() {
#ifdef BLUEBOOKOS_WASM
  return static_cast<bool>(ctx_.pending);
#else
  if (!task_.valid()) return false;
  // Keep the last rendered frame on screen while the worker owns the VFS,
  // session and output. The native event loop continues to run.
  using namespace std::chrono_literals;
  const bool running = task_.wait_for(0s) != std::future_status::ready;
  std::string update;
  {
    std::lock_guard lock(progress_mutex_);
    update.swap(pending_progress_);
  }
  const bool changed = !update.empty();
  if (changed) preview_ = std::move(update);
  if (running) {
    if (changed) {
      // Sokol holds 127 bytes plus NUL. Keep the program and newest code
      // visible, clipping in the middle at UTF-8 character boundaries.
      std::string title = "BluebookOS — " + preview_;
      if (title.size() > 127) {
        size_t left = 54, right = title.size() - 70;
        while ((title[left] & 0xc0) == 0x80) --left;
        while ((title[right] & 0xc0) == 0x80) ++right;
        title.replace(left, right - left, "…");
      }
      sapp_set_window_title(title.c_str());
      showing_busy_ = true;
    } else if (!showing_busy_ && std::chrono::steady_clock::now() - started_ > 150ms) {
      sapp_set_window_title("BluebookOS — Working…");
      showing_busy_ = true;
    }
    return true;
  }
  if (showing_busy_) sapp_set_window_title("BluebookOS");
  showing_busy_ = false;
  task_.get();
  if (!preview_.empty()) preview_until_ = std::chrono::steady_clock::now() + 1500ms;
  return false;
#endif
}

void Shell::init() {
#ifdef BLUEBOOKOS_WASM
  // A suspended command cannot submit ImGui frames. The browser can still
  // paint a text-only status strip as response chunks arrive.
  ctx_.tools.set_progress([](const std::string& line) {
    if (line.empty()) return;
    EM_ASM({ Module['bluebookosProgress']?.(UTF8ToString($0)); }, line.c_str());
  });
#else
  ctx_.tools.set_progress([this](const std::string& line) {
    if (line.empty()) return;
    std::lock_guard lock(progress_mutex_);
    pending_progress_ = line;
  });
#endif
  auto& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  init_terminal();
  // Reuse the scalable typeface registered by init_terminal for desktop
  // controls. The terminal itself still has independent zoom controls.
  io.FontDefault = io.Fonts->Fonts.back();
  ImGui::GetStyle().FontSizeBase = 16.f;
  apply_theme();
}

static void dock_panels() {
  auto* viewport = ImGui::GetMainViewport();
  const ImGuiID dock = ImGui::GetID("BluebookOSDesktop");
  if (!ImGui::DockBuilderGetNode(dock)) {
    ImGui::DockBuilderAddNode(dock, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dock, viewport->WorkSize);
    ImGuiID left = dock, right = dock;
    if (viewport->WorkSize.x >= 900)
      ImGui::DockBuilderSplitNode(dock, ImGuiDir_Right, 0.38f, &right, &left);
    ImGuiID chat = left, inspector = right;
    if (viewport->WorkSize.y >= 600 && left != right) {
      ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.36f, &chat, &left);
      ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.36f, &inspector, &right);
    }
    ImGui::DockBuilderDockWindow("Terminal", left);
    ImGui::DockBuilderDockWindow("Files", right);
    ImGui::DockBuilderDockWindow("Inspector", inspector);
    ImGui::DockBuilderDockWindow("Chat", chat);
    ImGui::DockBuilderFinish(dock);
  }
  ImGui::DockSpaceOverViewport(dock, viewport, ImGuiDockNodeFlags_PassthruCentralNode);
}

void Shell::frame() {
  if (ImGui::BeginMainMenuBar()) {
    if (terminal_expanded() || ImGui::GetContentRegionAvail().x > 560.f) {
      ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "BluebookOS");
      if (!terminal_expanded()) ImGui::Separator();
    }
#ifndef BLUEBOOKOS_WASM
    if (ImGui::BeginMenu("System")) {
      if (ImGui::MenuItem("Quit")) sapp_request_quit();
      ImGui::EndMenu();
    }
#endif
    if (!terminal_expanded()) {
      for (const char* name : {"Terminal", "Files", "Inspector", "Chat"})
        if (ImGui::MenuItem(name)) ImGui::SetWindowFocus(name);
    }
    ImGui::EndMainMenuBar();
  }

  if (ImGui::BeginViewportSideBar("statusbar", ImGui::GetMainViewport(), ImGuiDir_Down,
                                  ImGui::GetFrameHeight(), ImGuiWindowFlags_MenuBar)) {
    if (ImGui::BeginMenuBar()) {
      ImGui::Text("BluebookOS:%s", ctx_.kernel.session().cwd.c_str());
      ImGui::Separator();
      ImGui::TextDisabled("%s", ctx_.llm.config().model.c_str());
      ImGui::EndMenuBar();
    }
  }
  ImGui::End();

  dock_panels();
  render_terminal(ctx_);
  if (!terminal_expanded()) {
    render_files(ctx_);
    render_inspector(ctx_);
    render_chat(ctx_);
  }

#ifndef BLUEBOOKOS_WASM
  // Keep the last line briefly, including generations that fit in a frame.
  // Draw over the status bar so it never enters scrollback or the next task.
  if (!preview_.empty() && (ctx_.pending || std::chrono::steady_clock::now() >= preview_until_))
    preview_.clear();
  if (!preview_.empty()) {
    const auto* viewport = ImGui::GetMainViewport();
    const auto corner = ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y);
    const auto start = ImVec2(viewport->Pos.x, corner.y - ImGui::GetFrameHeight());
    auto* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(start, corner, ImGui::GetColorU32(ImGuiCol_MenuBarBg));
    draw->AddRectFilled(start, {start.x + 3, corner.y}, ImGui::GetColorU32(ImGuiCol_CheckMark));
    draw->AddText({start.x + 10, start.y + ImGui::GetStyle().FramePadding.y},
                  ImGui::GetColorU32(ImGuiCol_Text), preview_.c_str());
  }
#endif

  simgui_flush();
  sg_pass pass_desc = {};
  pass_desc.action.colors[0].load_action = SG_LOADACTION_CLEAR;
  pass_desc.action.colors[0].clear_value = { 0.05f, 0.05f, 0.07f, 1.0f };
  pass_desc.swapchain = sglue_swapchain();
  sg_begin_pass(&pass_desc);
  simgui_draw();

  sg_end_pass();
  sg_commit();

#ifndef BLUEBOOKOS_WASM
  if (ctx_.pending) {
    started_ = std::chrono::steady_clock::now();
    task_ = std::async(std::launch::async, std::exchange(ctx_.pending, {}));
  }
#endif
}

void Shell::shutdown() {
#ifndef BLUEBOOKOS_WASM
  // Interrupt a pending HTTP read before destroying the referenced UI state.
  if (task_.valid()) {
    do {
      ctx_.llm.stop();
    } while (task_.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready);
    task_.get();
  }
#endif
  ctx_.tools.set_progress({});
}
