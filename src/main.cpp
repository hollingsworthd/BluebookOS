// BlueBook.os - sokol_app entry (native + WASM).
#define SOKOL_GFX_IMPL
#define SOKOL_APP_IMPL
#define SOKOL_GLUE_IMPL
#define SOKOL_IMGUI_IMPL
#define SOKOL_NO_ENTRY
#include <sokol_gfx.h>
#include <sokol_app.h>
#include <sokol_glue.h>
#include <imgui.h>
#include <sokol_imgui.h>

#include <memory>
#include <string>

#include "core/log.hpp"
#include "fs/persist.hpp"
#include "fs/seed.hpp"
#include "fs/vfs.hpp"
#include "kernel/kernel.hpp"
#include "llm/client.hpp"
#include "platform/embed.hpp"
#include "platform/home.hpp"
#include "prompt/uni.hpp"
#include "ui/shell.hpp"
#include "vcs/index.hpp"
#include "vcs/ops.hpp"

namespace {

struct Ctx {
  Persist persist;
  VFS vfs;
  std::unique_ptr<ObjectStore> objects;
  std::unique_ptr<Index> index;
  std::unique_ptr<Refs> refs;
  std::unique_ptr<VcsOps> vcs;
  Uni uni;
  LLMClient llm;
  std::unique_ptr<Kernel> kernel;
  bool ready = false;
};

Ctx* g_ctx = nullptr;
std::unique_ptr<Shell> g_shell;

void boot(const LLMClient::Config& cfg, bool reset) {
  g_ctx = new Ctx();
  Ctx& c = *g_ctx;

  // 1. open store + migrate
  if (c.persist.open(bluebook_store_path()) != Err::Ok) {
    LOG_ERROR("failed to open store");
    return;
  }

  // 2. load nodes into RAM
  if (c.persist.load(c.vfs) != Err::Ok) {
    LOG_ERROR("failed to load VFS");
    return;
  }
  bool empty = !c.vfs.exists("/home");

  // 3. load system prompt (raw bytes, never re-serialized)
  ByteVec raw;
  if (load_asset_bytes("bluebook.uni", raw) != Err::Ok) {
    LOG_ERROR("bluebook.uni not found");
    return;
  }
  std::string raw_s(raw.begin(), raw.end());
  if (uni_load_bytes(raw_s, c.uni) != Err::Ok) {
    LOG_ERROR("invalid bluebook.uni (missing bbos_system)");
    return;
  }

  // 4. seed + vcs init on first boot / reset
  if (empty || reset) {
    if (reset) {
      c.persist.db().exec("DELETE FROM nodes;");
      c.vfs.restore_begin();
    }
    if (seed_apply(c.vfs, "bluebook", cfg.seed_toml()) != Err::Ok) {
      LOG_ERROR("seed failed");
      return;
    }
    if (load_asset_bytes("bluebook.uni", raw) == Err::Ok) {
      c.vfs.write("/sys/prompt/bluebook.uni", raw, Create::May, true);
    }
    c.objects = std::make_unique<ObjectStore>(c.persist.db());
    c.index = std::make_unique<Index>(c.persist.db());
    c.refs = std::make_unique<Refs>(c.persist.db());
    c.vcs = std::make_unique<VcsOps>(c.vfs, *c.objects, *c.index, *c.refs);
    if (c.vcs->init() != Err::Ok) LOG_ERROR("vcs init failed");
  } else {
    c.objects = std::make_unique<ObjectStore>(c.persist.db());
    c.index = std::make_unique<Index>(c.persist.db());
    c.refs = std::make_unique<Refs>(c.persist.db());
    c.vcs = std::make_unique<VcsOps>(c.vfs, *c.objects, *c.index, *c.refs);
  }

  // 5. llm + kernel
  c.llm = LLMClient(cfg);
  c.kernel = std::make_unique<Kernel>(c.vfs, *c.vcs, c.persist, c.llm, c.uni);
  c.kernel->load_session();

  c.ready = true;
  LOG_INFO("BlueBook.os booted");
}

}  // namespace

static void init() {
  sg_desc sd = {};
  sg_setup(&sd);
  simgui_desc_t sid = {};
  simgui_setup(&sid);

  boot(LLMClient::Config::from_environment(), false);

  if (g_ctx && g_ctx->ready) {
    UiContext ui_ctx{
      g_ctx->vfs,
      *g_ctx->kernel,
      g_ctx->kernel->tools(),
      g_ctx->llm,
      g_ctx->persist,
      g_ctx->uni,
    };
    g_shell = std::make_unique<Shell>(ui_ctx);
    g_shell->init();
  }
}

static void frame() {
  if (!g_ctx || !g_ctx->ready || !g_shell) return;
  simgui_new_frame({(float)sapp_width(), (float)sapp_height(),
                    (float)sapp_frame_duration()});
  g_shell->frame();
}

static void cleanup() {
  g_shell.reset();
  simgui_shutdown();
  sg_shutdown();
  delete g_ctx;
  g_ctx = nullptr;
}

int main(int argc, char** argv) {
  (void)argc; (void)argv;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--reset") {
      // handled by boot flag; re-boot would be needed; note for now
    }
  }
  sapp_desc desc = {};
  desc.init_cb = init;
  desc.frame_cb = frame;
  desc.cleanup_cb = cleanup;
  desc.width = 1400;
  desc.height = 900;
  desc.window_title = "BlueBook.os";
  sapp_run(&desc);
  return 0;
}
