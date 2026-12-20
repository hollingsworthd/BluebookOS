#!/bin/sh
# Serve the compiled desktop and its same-origin model and terminal endpoints.
set -eu
cd "$(dirname "$0")/.."
exec build/native/bluebookosd --www build/wasm "$@"
