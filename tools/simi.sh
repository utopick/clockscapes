#!/bin/sh
# Copies the simirythm engine (TP/simirythm/web: its WebAssembly, worker, style cards and CC0 samples) into simi/,
# where the page's ?simi music test loads it from. Run it again after rebuilding simirythm (bash tools/build.sh there).
set -e
cd "$(dirname "$0")/.."
src=../simirythm/web
rm -rf simi
mkdir -p simi
cp "$src/simi.wasm" "$src/simi-core.js" "$src/worker.js" "$src/styles.json" simi/
cp -R "$src/samples" simi/samples
du -sh simi
