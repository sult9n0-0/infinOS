#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

echo "========== INFINOS BUILD =========="
./scripts/build.sh

echo
echo "========== INFINOS HOST TESTS =========="
./scripts/test.sh

echo
echo "========== INFINOS QEMU REGRESSION =========="
./scripts/qemu-regression.sh

echo
echo "INFINOS|DEMO: ALL CHECKS PASSED"
