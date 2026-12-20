#pragma once

#include "core/json.hpp"
#include "fs/vfs.hpp"
#include "kernel/kernel.hpp"
#include "llm/client.hpp"
#include "prompt/uni.hpp"
#include "vcs/ops.hpp"

#include <deque>
#include <functional>
#ifndef BLUEBOOKOS_WASM
#include <chrono>
#include <future>
#include <mutex>
#endif
#include <string>
#include <unordered_map>
#include <vector>

struct UiContext {
  VFS& vfs;
  Kernel& kernel;
  Tools& tools;
  LLMClient& llm;
  Persist& persist;
  const Uni& uni;

  // mutable UI state shared by panels
  std::deque<std::string> term_lines;
  void term_out(std::string text);
  bool term_clear = false;
  uint64_t listing_epoch = 0;
  std::unordered_map<std::string, Result<std::vector<DirEnt>>> listings;
  std::string files_dir;
  std::string file_edit_path;
  std::string file_edit_text;
  bool file_dirty = false;
  std::string chat_input;

  // Actions run between frames and must never call ImGui.
  std::function<void()> pending;
  void submit(std::function<void()> action);
#ifdef BLUEBOOKOS_WASM
  bool sync_failed = false;
#endif
};

class Shell {
public:
  explicit Shell(UiContext ctx);
  bool busy();
  void init();
  void frame();
  void shutdown();

private:
  UiContext ctx_;
#ifndef BLUEBOOKOS_WASM
  std::chrono::steady_clock::time_point started_;
  bool showing_busy_ = false;
  // Only the newest line crosses from the command worker to the UI thread.
  std::mutex progress_mutex_;
  std::string pending_progress_;
  std::string preview_;
  std::chrono::steady_clock::time_point preview_until_{};
  std::future<void> task_;
#endif
};
