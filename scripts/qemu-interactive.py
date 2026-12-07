#!/usr/bin/env python3
import os
import sys
import time
import socket
import signal
import selectors
import subprocess
import termios
import tty
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_DIR = Path(os.environ.get("INFINOS_BUILD_DIR", "build"))
if not BUILD_DIR.is_absolute():
    BUILD_DIR = ROOT / BUILD_DIR
LOADER_IMAGE = BUILD_DIR / "loader.img"

disk_image = Path(os.environ.get(
    "INFINOS_DISK_IMAGE",
    "disk/infinos-data.qcow2",
))
if not disk_image.is_absolute():
    disk_image = ROOT / disk_image
disk_image = disk_image.resolve()

if not disk_image.is_file():
    raise RuntimeError(f"Disk image does not exist: {disk_image}")
SERIAL_PATH = f"/tmp/infinos-serial-{os.getpid()}.sock"
MONITOR_PATH = f"/tmp/infinos-monitor-{os.getpid()}.sock"
SHUTDOWN_TOKEN = b"INFINOS|SHUTDOWN_REQUEST"
DIAG_PREFIX = b"INFINOS|DIAG|"
DIAG_LOG_PATH = ROOT / "infinos-diagnostics.log"

qemu = None
old_terminal = None
monitor = None
serial = None
diag_log = None
diag_state = None

def connect_socket(path):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if qemu.poll() is not None:
            raise RuntimeError("QEMU exited before sockets connected")
        try:
            sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            sock.connect(path)
            return sock
        except (FileNotFoundError, ConnectionRefusedError):
            sock.close()
            time.sleep(0.05)
    raise RuntimeError(f"Timed out connecting to {path}")


def route_serial_output(data, log_file, state):
    console = bytearray()

    for byte in data:
        if state["diag"]:
            state["line"].append(byte)

            if byte == 0x0A:
                log_file.write(state["line"])
                state["line"].clear()
                state["diag"] = False
                state["line_start"] = True

        elif state["line_start"]:
            state["probe"].append(byte)
            probe = state["probe"]

            if DIAG_PREFIX.startswith(probe):
                if probe == DIAG_PREFIX:
                    state["line"].extend(probe)
                    probe.clear()
                    state["diag"] = True
            else:
                console.extend(probe)
                probe.clear()
                state["line_start"] = (byte == 0x0A)

        else:
            console.append(byte)

            if byte == 0x0A:
                state["line_start"] = True

    if console:
        os.write(sys.stdout.fileno(), console)


try:
    if not LOADER_IMAGE.is_file():
        raise RuntimeError(f"Loader image does not exist: {LOADER_IMAGE}")

    qemu = subprocess.Popen([
        "qemu-system-aarch64",
        "-machine", "virt,virtualization=on",
        "-cpu", "cortex-a53",
        "-device", "ramfb",
        "-device", "virtio-keyboard-device",
        "-drive",
        f"if=none,file={disk_image},format=qcow2,id=infinos_disk",
        "-device", "virtio-blk-device,drive=infinos_disk",
        "-m", "2G",
        "-display", "gtk",
        "-chardev",
        f"socket,id=serial,path={SERIAL_PATH},server=on,wait=off",
        "-serial", "chardev:serial",
        "-chardev",
        f"socket,id=monitor,path={MONITOR_PATH},server=on,wait=off",
        "-mon", "chardev=monitor,mode=readline",
        "-device",
        f"loader,file={LOADER_IMAGE},addr=0x70000000,cpu-num=0",
    ], cwd=ROOT)

    serial = connect_socket(SERIAL_PATH)
    monitor = connect_socket(MONITOR_PATH)

    selector = selectors.DefaultSelector()
    selector.register(serial, selectors.EVENT_READ, "serial")
    selector.register(monitor, selectors.EVENT_READ, "monitor")

    stdin_fd = sys.stdin.fileno()
    is_tty = os.isatty(stdin_fd)

    if is_tty:
        old_terminal = termios.tcgetattr(stdin_fd)
        tty.setraw(stdin_fd)

    selector.register(stdin_fd, selectors.EVENT_READ, "stdin")

    diag_log = DIAG_LOG_PATH.open("ab", buffering=0)
    diag_state = {
        "line_start": True,
        "probe": bytearray(),
        "line": bytearray(),
        "diag": False,
    }

    print("InfinOS running. Type shutdown to stop QEMU.", flush=True)
    print(f"Diagnostics log: {DIAG_LOG_PATH}", flush=True)

    recent = b""
    shutdown_sent = False

    while qemu.poll() is None:
        for key, _ in selector.select(timeout=0.2):
            source = key.data

            if source == "serial":
                data = serial.recv(4096)
                if not data:
                    break

                route_serial_output(data, diag_log, diag_state)

                combined = recent + data
                if not shutdown_sent and SHUTDOWN_TOKEN in combined:
                    shutdown_sent = True
                    os.write(
                        sys.stdout.fileno(),
                        b"\r\n[InfinOS requested shutdown; stopping QEMU]\r\n"
                    )
                    monitor.sendall(b"quit\n")

                recent = combined[-len(SHUTDOWN_TOKEN):]

            elif source == "monitor":
                data = monitor.recv(65536)
                if not data:
                    break
                os.write(sys.stdout.fileno(), data)

            elif source == "stdin":
                data = os.read(stdin_fd, 1024)
                if not data:
                    monitor.sendall(b"quit\n")
                    continue

                if b"\x03" in data or b"\x04" in data:
                    monitor.sendall(b"quit\n")
                elif data.strip() == b"qtree":
                    monitor.sendall(b"info qtree\n")
                else:
                    serial.sendall(data)

    selector.close()

except KeyboardInterrupt:
    if monitor:
        try:
            monitor.sendall(b"quit\n")
        except OSError:
            pass

except Exception as exc:
    print(f"\nLauncher error: {exc}", file=sys.stderr)
    if qemu and qemu.poll() is None:
        qemu.terminate()

finally:
    if diag_log is not None:
        if diag_state["diag"] and diag_state["line"]:
            diag_log.write(diag_state["line"])
        elif diag_state["probe"]:
            os.write(sys.stdout.fileno(), diag_state["probe"])
        diag_log.close()

    if old_terminal is not None:
        termios.tcsetattr(sys.stdin.fileno(), termios.TCSADRAIN,
                          old_terminal)

    for sock in (serial, monitor):
        if sock:
            sock.close()

    if qemu and qemu.poll() is None:
        qemu.terminate()
        try:
            qemu.wait(timeout=3)
        except subprocess.TimeoutExpired:
            qemu.kill()
            qemu.wait()

    for path in (SERIAL_PATH, MONITOR_PATH):
        try:
            os.unlink(path)
        except FileNotFoundError:
            pass
