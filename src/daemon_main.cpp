// bluebookd — loopback web shell and LLM proxy.
#include "core/log.hpp"
#include "fs/persist.hpp"
#include "fs/seed.hpp"
#include "fs/vfs.hpp"
#include "kernel/kernel.hpp"
#include "llm/client.hpp"
#include "platform/embed.hpp"
#include "platform/home.hpp"
#include "platform/serve.hpp"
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
  if (const char* r = getenv("BLUEBOOK_ROOT")) {
    cfg.www_root = std::string(r) + "/web";
    cfg.assets_root = std::string(r) + "/assets";
  } else {
    cfg.www_root = "./web";
    cfg.assets_root = "./assets";
  }

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--port" && i + 1 < argc) cfg.port = std::stoi(argv[++i]);
    else if (a == "--bind" && i + 1 < argc) cfg.bind = argv[++i];
    else if (a == "--www" && i + 1 < argc) cfg.www_root = argv[++i];
    else if (a == "--assets" && i + 1 < argc) cfg.assets_root = argv[++i];
    else if (a == "--llm" && i + 1 < argc) cfg.llm.base_url = argv[++i];
    else if (a == "--help") {
      std::cout << "bluebookd [--bind 127.0.0.1] [--port 9601] [--www DIR] [--assets DIR] [--llm URL]\n";
      return 0;
    }
  }

  mkdir_p(bluebook_home());

  Persist persist;
  VFS vfs;
  if (persist.open(bluebook_store_path()) != Err::Ok) {
    LOG_ERROR("failed to open store");
    return 1;
  }
  if (persist.load(vfs) != Err::Ok) {
    LOG_ERROR("failed to load VFS");
    return 1;
  }

  ByteVec raw;
  if (load_asset_bytes("bluebook.uni", raw) != Err::Ok) {
    LOG_ERROR("bluebook.uni not found");
    return 1;
  }
  Uni uni;
  if (uni_load_bytes(std::string(raw.begin(), raw.end()), uni) != Err::Ok) {
    LOG_ERROR("invalid bluebook.uni");
    return 1;
  }

  std::unique_ptr<ObjectStore> objects;
  std::unique_ptr<Index> index;
  std::unique_ptr<Refs> refs;
  std::unique_ptr<VcsOps> vcs;

  bool empty = !vfs.exists("/home");
  if (empty) {
    if (seed_apply(vfs, "bluebook", cfg.llm.seed_toml()) != Err::Ok) {
      LOG_ERROR("seed failed");
      return 1;
    }
    vfs.write("/sys/prompt/bluebook.uni", raw, Create::May, true);
  }
  objects = std::make_unique<ObjectStore>(persist.db());
  index = std::make_unique<Index>(persist.db());
  refs = std::make_unique<Refs>(persist.db());
  vcs = std::make_unique<VcsOps>(vfs, *objects, *index, *refs);
  if (empty) vcs->init();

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
