#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

echo "INFINOS|HOST_TESTS: starting"
make test
echo "INFINOS|HOST_TESTS: PASS"
