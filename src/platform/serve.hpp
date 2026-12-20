#pragma once

#include "core/types.hpp"
#include "fs/persist.hpp"
#include "fs/vfs.hpp"
#include "kernel/kernel.hpp"

#include <string>

struct DaemonCfg {
  std::string bind = "127.0.0.1";
  int port = 9601;
  LLMClient::Config llm = LLMClient::Config::from_environment();
  std::string www_root;
  std::string assets_root;
  std::string lan_terminal;
  VFS* vfs = nullptr;
  Kernel* kernel = nullptr;
  Persist* persist = nullptr;
};

// bluebookosd: local web shell, static assets, /v1 LLM proxy.
class Daemon {
public:
  Err start(const DaemonCfg& cfg);
  void stop();
  bool running() const { return running_; }

private:
  bool running_ = false;
};
