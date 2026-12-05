#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

QEMU="${QEMU:-qemu-system-aarch64}"
TIMEOUT="${QEMU_TIMEOUT:-90}"
LOG="${QEMU_LOG:-build/qemu-regression.log}"
PIDFILE="build/qemu-regression.pid"

mkdir -p "$(dirname "$LOG")"

command -v "$QEMU" >/dev/null 2>&1 || {
    echo "INFINOS|QEMU: FAIL: QEMU not found"
    exit 1
}

[[ -f build/loader.img ]] || {
    echo "INFINOS|QEMU: FAIL: loader.img missing"
    exit 1
}

rm -f "$LOG" "$PIDFILE"

echo "INFINOS|QEMU: launching detached QEMU"

setsid "$QEMU" \
    -machine virt,virtualization=on \
    -cpu cortex-a53 -m 2G \
    -nographic -serial mon:stdio \
    -device loader,file=build/loader.img,addr=0x70000000,cpu-num=0 \
    </dev/null >"$LOG" 2>&1 &

QEMU_PID=$!
echo "$QEMU_PID" > "$PIDFILE"

cleanup() {
    if kill -0 "$QEMU_PID" 2>/dev/null; then
        kill -TERM "$QEMU_PID" 2>/dev/null || true
        sleep 1
        kill -KILL "$QEMU_PID" 2>/dev/null || true
    fi
    rm -f "$PIDFILE"
}
trap cleanup EXIT

required_markers=(
    "INFINOS|INFINFS_TEST: PASS: create/write/lookup/authorize/read"
    "INFINOS|TASK_QUEUE_IPC_TEST: PASS: 16 checks"
    "INFINOS|TASK_DAG_IPC_TEST: PASS: 21 checks"
    "INFINOS|IPC_TEST: PASS: 7 checks"
    "INFINOS|OBJECT_STORE_TEST: PASS: invalid label"
    "INFINOS|OBJECT_STORE_TEST: PASS: invalid version"
    "INFINOS|OBJECT_STORE_TEST: PASS: short PUT"
    "INFINOS|OBJECT_STORE_TEST: PASS: short GET"
    "INFINOS|OBJECT_STORE_TEST: PASS: oversized PUT"
    "INFINOS|OBJECT_STORE_TEST: PASS: unknown operation"
    "INFINOS|OBJECT_STORE_TEST: PASS: publish/get round-trip"
    "INFINOS|MONITOR_TEST: PASS: lease revoked"
    "INFINOS|MONITOR_TEST: PASS: lease expired"
    "INFINOS|WASM: guest object_get and payload verification passed"
    "INFINOS|WASM: execution returned 42"
    "INFINOS|WASM: invalid ID offset rejected"
)

all_markers_present() {
    local marker
    for marker in "${required_markers[@]}"; do
        grep -Fq -- "$marker" "$LOG" || return 1
    done
    return 0
}

echo "INFINOS|QEMU: waiting ${TIMEOUT}s (PID $QEMU_PID)"

for ((i=0; i<TIMEOUT; i++)); do
    if all_markers_present; then
        echo "INFINOS|QEMU: all runtime markers observed after ${i}s"
        break
    fi
    if ! kill -0 "$QEMU_PID" 2>/dev/null; then
        break
    fi
    sleep 1
done

if kill -0 "$QEMU_PID" 2>/dev/null; then
    if all_markers_present; then
        echo "INFINOS|QEMU: stopping after test completion"
    else
        echo "INFINOS|QEMU: stopping after timeout"
    fi
    kill -TERM "$QEMU_PID" 2>/dev/null || true
    for ((i=0; i<3; i++)); do
        kill -0 "$QEMU_PID" 2>/dev/null || break
        sleep 1
    done
    kill -KILL "$QEMU_PID" 2>/dev/null || true
fi

wait "$QEMU_PID" 2>/dev/null || true
trap - EXIT
rm -f "$PIDFILE"


failed=0
for marker in "${required_markers[@]}"; do
    if grep -Fq -- "$marker" "$LOG"; then
        echo "PASS: $marker"
    else
        echo "FAIL: missing runtime evidence: $marker"
        failed=1
    fi
done

if grep -Eq 'INFINOS\|[^[:cntrl:]]*FAIL' "$LOG"; then
    echo "FAIL: runtime failure marker detected"
    grep -E 'INFINOS\|[^[:cntrl:]]*FAIL' "$LOG"
    failed=1
fi

if (( failed )); then
    echo "INFINOS|QEMU: FAIL"
    tail -n 100 "$LOG"
    exit 1
fi

echo "INFINOS|QEMU: PASS"
echo "INFINOS|QEMU: log saved to $LOG"
