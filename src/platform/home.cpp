#include "platform/home.hpp"

#ifdef BLUEBOOKOS_WASM
#include <emscripten.h>
#else
#include <filesystem>
#endif

#include <cstdlib>
#include <string>

std::string bluebookos_home() {
#ifdef BLUEBOOKOS_WASM
  return "/bluebookos";
#else
  if (const char* h = getenv("BLUEBOOKOS_HOME")) return h;
  const char* home = getenv("HOME");
  return (home ? std::string(home) : std::string(".")) + "/.bluebookos";
#endif
}

std::string bluebookos_store_path() { return bluebookos_home() + "/store.sqlite"; }
std::string bluebookos_session_path() { return bluebookos_home() + "/session.json"; }

#ifdef BLUEBOOKOS_WASM
EM_ASYNC_JS(int, sync_idbfs, (int load), {
  try {
    if (load) {
      FS.mkdir('/bluebookos');
      FS.mount(IDBFS, {}, '/bluebookos');
    }
    await new Promise((resolve, reject) => {
      FS.syncfs(!!load, error => error ? reject(error) : resolve());
    });
    return 1;
  } catch (error) {
    console.error('BluebookOS storage sync failed', error);
    return 0;
  }
});
#endif

bool bluebookos_init_home() {
#ifdef BLUEBOOKOS_WASM
  return sync_idbfs(1);
#else
  std::error_code error;
  std::filesystem::create_directories(bluebookos_home(), error);
  return !error;
#endif
}

bool bluebookos_sync_home() {
#ifdef BLUEBOOKOS_WASM
  return sync_idbfs(0);
#else
  return true;
#endif
}
