#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
# The page starts the threaded engine where the browser allows it, else the single-threaded one.
rm -rf .cache/client/export
mkdir -p client/dist .cache/client/export/threads .cache/client/export/single
.tools/bin/godot --headless --path client --export-release Web \
  "$PWD/.cache/client/export/threads/index.html"
.tools/bin/godot --headless --path client --export-release "Web single-threaded" \
  "$PWD/.cache/client/export/single/index.html"
python3 client/package_web.py
