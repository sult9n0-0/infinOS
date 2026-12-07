#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

BUILD_DIR="${INFINOS_BUILD_DIR:-build}"
test -f "$BUILD_DIR/loader.img" || {
    echo "Build first with: make"
    exit 1
}

exec python3 scripts/qemu-interactive.py
