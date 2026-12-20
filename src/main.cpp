// BluebookOS - sokol_app entry (native + WASM).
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
#ifndef BLUEBOOKOS_WASM
#include "platform/pty.hpp"
#endif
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

std::unique_ptr<Ctx> g_ctx;
std::unique_ptr<Shell> g_shell;

void boot(const LLMClient::Config& cfg, bool reset) {
  g_ctx = std::make_unique<Ctx>();
  Ctx& c = *g_ctx;

  // 1. open store and initialize the schema
  if (c.persist.open(bluebookos_store_path()) != Err::Ok) {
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
  if (uni_load_file(assets_directory() + "/bluebookos.uni", c.uni) != Err::Ok) return;

  // 4. seed + vcs init on first boot / reset
  if (empty || reset) {
    if (reset) {
      c.persist.db().exec("DELETE FROM nodes;");
      c.vfs.restore_begin();
    }
    if (seed_apply(c.vfs, "bluebookos", cfg.seed_toml()) != Err::Ok) {
      LOG_ERROR("seed failed");
      return;
    }
    const ByteVec raw(c.uni.raw.begin(), c.uni.raw.end());
    if (!is_ok(c.vfs.write("/sys/prompt/bluebookos.uni", raw, Create::May, true).err)) {
      LOG_ERROR("failed to seed system prompt");
      return;
    }
  }
  c.objects = std::make_unique<ObjectStore>(c.persist.db());
  c.index = std::make_unique<Index>(c.persist.db());
  c.refs = std::make_unique<Refs>(c.persist.db());
  c.vcs = std::make_unique<VcsOps>(c.vfs, *c.objects, *c.index, *c.refs);
  if (empty || reset) {
    if (!is_ok(c.vcs->init()) || !is_ok(c.persist.flush(c.vfs))) {
      LOG_ERROR("failed to persist first boot");
      return;
    }
  }

  // 5. llm + kernel
  c.llm = LLMClient(cfg);
  c.kernel = std::make_unique<Kernel>(c.vfs, *c.vcs, c.persist, c.llm, c.uni);
  c.kernel->load_session();
  if (!is_ok(c.persist.increment_boot_count())) LOG_WARN("failed to save boot count");

  c.ready = true;
  LOG_INFO("BluebookOS booted");
}

}  // namespace

static void init() {
  sg_desc sd = {};
  sd.environment = sglue_environment();
  sg_setup(&sd);
  simgui_desc_t sid = {};
  sid.no_default_font = true;
  simgui_setup(&sid);

  g_shell = std::make_unique<Shell>(UiContext{
      g_ctx->vfs,
      *g_ctx->kernel,
      g_ctx->kernel->tools(),
      g_ctx->llm,
      g_ctx->persist,
      g_ctx->uni,
  });
  g_shell->init();
#ifdef BLUEBOOKOS_WASM
  EM_ASM({ Module['bluebookosStatus']?.(""); });
#endif
}

static void frame() {
  if (!g_shell || g_shell->busy()) return;
  simgui_new_frame({sapp_width(), sapp_height(), sapp_frame_duration(), sapp_dpi_scale()});
  g_shell->frame();
}

static void cleanup() {
  if (g_shell) g_shell->shutdown();
  g_shell.reset();
  simgui_shutdown();
  sg_shutdown();
  g_ctx.reset();
}

int main(int argc, char** argv) {
  // IDBFS must finish restoring the store before the first SQLite open.
  if (!bluebookos_init_home()) {
    LOG_ERROR("failed to open BluebookOS home");
#ifdef BLUEBOOKOS_WASM
    EM_ASM({ Module['bluebookosStatus']?.('Cannot open browser storage. Check IndexedDB permissions.'); });
#endif
    return 1;
  }
  auto cfg = LLMClient::Config::from_environment();
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--llm" && i + 1 < argc) cfg.base_url = argv[++i];
#ifndef BLUEBOOKOS_WASM
    else if (std::string(argv[i]) == "--terminal" && i + 1 < argc) configure_terminal(argv[++i]);
#endif
  }
  boot(cfg, false);
  if (!g_ctx->ready || !bluebookos_sync_home()) {
    LOG_ERROR("failed to start BluebookOS or save its store");
#ifdef BLUEBOOKOS_WASM
    EM_ASM({ Module['bluebookosStatus']?.('Cannot start BluebookOS or save its store. See the browser console.'); });
#endif
    return 1;
  }
  sapp_desc desc = {};
  desc.init_cb = init;
  desc.frame_cb = frame;
  desc.event_cb = [](const sapp_event* event) {
    if (g_shell) simgui_handle_event(event);
  };
  desc.cleanup_cb = cleanup;
  desc.enable_clipboard = true;
  desc.clipboard_size = 65536;
  desc.width = 1400;
  desc.height = 900;
  desc.window_title = "BluebookOS";
  sapp_run(&desc);
  return 0;
}
