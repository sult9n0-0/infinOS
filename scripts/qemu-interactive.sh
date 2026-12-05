#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

test -f build/loader.img || {
    echo "Build first with: make"
    exit 1
}

exec python3 scripts/qemu-interactive.py
