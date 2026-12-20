// bluebookosd — loopback web shell and LLM proxy.
#include "core/log.hpp"
#include "fs/persist.hpp"
#include "fs/seed.hpp"
#include "fs/vfs.hpp"
#include "kernel/kernel.hpp"
#include "llm/client.hpp"
#include "platform/embed.hpp"
#include "platform/home.hpp"
#include "platform/serve.hpp"
#include "platform/pty.hpp"
#include "prompt/uni.hpp"
#include "vcs/index.hpp"
#include "vcs/ops.hpp"

#include <sys/stat.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

static void mkdir_p(const std::string& p) { ::mkdir(p.c_str(), 0755); }

int main(int argc, char** argv) {
  DaemonCfg cfg;
  cfg.assets_root = assets_directory();
  const auto directory = application_directory();
  if (!directory.empty()) cfg.www_root = directory + "web";
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--port" && i + 1 < argc) cfg.port = std::stoi(argv[++i]);
    else if (a == "--bind" && i + 1 < argc) cfg.bind = argv[++i];
    else if (a == "--www" && i + 1 < argc) cfg.www_root = argv[++i];
    else if (a == "--assets" && i + 1 < argc) cfg.assets_root = argv[++i];
    else if (a == "--terminal" && i + 1 < argc) configure_terminal(argv[++i]);
    else if (a == "--lan-terminal" && i + 1 < argc) cfg.lan_terminal = argv[++i];
    else if (a == "--llm" && i + 1 < argc) cfg.llm.base_url = argv[++i];
    else if (a == "--help") {
      std::cout << "bluebookosd [--bind 127.0.0.1] [--port 9601] [--www DIR] [--assets DIR] [--llm URL] [--terminal /path/to/cli] [--lan-terminal /path/to/isolated-gateway]\n";
      return 0;
    }
  }

  if (cfg.www_root.empty()) {
    LOG_ERROR("Cannot locate the web terminal. Specify --www DIR.");
    return 1;
  }
  mkdir_p(bluebookos_home());

  Persist persist;
  VFS vfs;
  if (persist.open(bluebookos_store_path()) != Err::Ok) {
    LOG_ERROR("failed to open store");
    return 1;
  }
  if (persist.load(vfs) != Err::Ok) {
    LOG_ERROR("failed to load VFS");
    return 1;
  }

  Uni uni;
  if (uni_load_file(cfg.assets_root + "/bluebookos.uni", uni) != Err::Ok) return 1;

  std::unique_ptr<ObjectStore> objects;
  std::unique_ptr<Index> index;
  std::unique_ptr<Refs> refs;
  std::unique_ptr<VcsOps> vcs;

  bool empty = !vfs.exists("/home");
  if (empty) {
    if (seed_apply(vfs, "bluebookos", cfg.llm.seed_toml()) != Err::Ok) {
      LOG_ERROR("seed failed");
      return 1;
    }
    const ByteVec raw(uni.raw.begin(), uni.raw.end());
    if (!is_ok(vfs.write("/sys/prompt/bluebookos.uni", raw, Create::May, true).err)) {
      LOG_ERROR("failed to seed system prompt");
      return 1;
    }
  }
  objects = std::make_unique<ObjectStore>(persist.db());
  index = std::make_unique<Index>(persist.db());
  refs = std::make_unique<Refs>(persist.db());
  vcs = std::make_unique<VcsOps>(vfs, *objects, *index, *refs);
  if (empty && (!is_ok(vcs->init()) || !is_ok(persist.flush(vfs)))) {
    LOG_ERROR("failed to save initial filesystem");
    return 1;
  }

  LLMClient llm(cfg.llm);
  Kernel kernel(vfs, *vcs, persist, llm, uni);
  kernel.load_session();

  cfg.vfs = &vfs;
  cfg.kernel = &kernel;
  cfg.persist = &persist;

  Daemon d;
  if (d.start(cfg) != Err::Ok) return 1;
  return 0;
}
