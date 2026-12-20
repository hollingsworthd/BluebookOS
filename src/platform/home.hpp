#pragma once

#include <string>

// Resolve BLUEBOOKOS_HOME (native: ~/.bluebookos or $BLUEBOOKOS_HOME; WASM: IDBFS /bluebookos).
std::string bluebookos_home();
std::string bluebookos_store_path();   // store.sqlite location
std::string bluebookos_session_path(); // session.json location

// Restore the home directory before opening SQLite and sync writes on WASM.
bool bluebookos_init_home();
bool bluebookos_sync_home();
