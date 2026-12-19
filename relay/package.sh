#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
wasm=${1:-"$here/../build-wasm"}
mkdir -p "$here/dist"
for f in Velix.wasm Velix.js qtloader.js; do
    [ -s "$wasm/$f" ] || { echo "缺少 $wasm/$f" >&2; exit 1; }
    cp "$wasm/$f" "$here/dist/"
done
cd "$here"
COPYFILE_DISABLE=1 tar -czf velix-relay.tar.gz Dockerfile compose.yaml Caddyfile .dockerignore deploy.sh \
    README.md package.json package-lock.json server.mjs index.html dist/Velix.wasm dist/Velix.js dist/qtloader.js
