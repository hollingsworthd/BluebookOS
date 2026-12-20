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
  emscripten_async_call([](void* data) {
    auto& ctx = *static_cast<UiContext*>(data);
    auto* db = ctx.persist.db().handle();
    const auto changes = sqlite3_total_changes64(db);
    const auto& session = ctx.kernel.session();
    const auto cwd = session.cwd;
    const auto messages = session.history.size();
    ctx.pending();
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
  if (task_.wait_for(0s) != std::future_status::ready) {
    if (!showing_busy_ && std::chrono::steady_clock::now() - started_ > 150ms) {
      sapp_set_window_title("BluebookOS — Working…");
      showing_busy_ = true;
    }
    return true;
  }
  if (showing_busy_) sapp_set_window_title("BluebookOS");
  showing_busy_ = false;
  task_.get();
  return false;
#endif
}

void Shell::init() {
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
}
