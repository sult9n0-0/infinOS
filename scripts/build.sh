#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

echo "INFINOS|BUILD: starting"
make -j"${JOBS:-2}"
echo "INFINOS|BUILD: PASS"
