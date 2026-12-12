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
import shlex
from pathlib import Path

INFINOS_FWCFG_UPLOAD = None

if "--upload" in sys.argv:
    index = sys.argv.index("--upload")
    if len(sys.argv) <= index + 2:
        raise SystemExit("Usage: qemu-interactive.py --upload LOCAL_FILE /guest/path")

    local_file = Path(sys.argv[index + 1]).expanduser().resolve()
    guest_path = sys.argv[index + 2]
    del sys.argv[index:index + 3]

    if not local_file.is_file():
        raise SystemExit(f"Upload file not found: {local_file}")

    if local_file.stat().st_size == 0 or local_file.stat().st_size > 4096:
        raise SystemExit("Upload size must be between 1 and 4096 bytes")

    encoded_path = guest_path.encode("utf-8")
    if (not guest_path.startswith("/") or len(encoded_path) >= 256
            or b"\0" in encoded_path):
        raise SystemExit("Guest path must be absolute and shorter than 256 bytes")

    INFINOS_FWCFG_UPLOAD = (local_file, guest_path)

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
DIAG_LOG_PATH = Path(os.environ.get(
    "INFINOS_DIAGNOSTICS_LOG",
    str(ROOT / "infinos-diagnostics.log"),
))
if not DIAG_LOG_PATH.is_absolute():
    DIAG_LOG_PATH = ROOT / DIAG_LOG_PATH

qemu = None
old_terminal = None
monitor = None
serial = None
diag_log = None
diag_state = None
upload_state = None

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


def wait_serial_for_any(tokens, timeout=30):
    selector = selectors.DefaultSelector()
    selector.register(serial, selectors.EVENT_READ)

    received = bytearray()
    deadline = time.monotonic() + timeout

    try:
        while time.monotonic() < deadline:
            remaining = deadline - time.monotonic()
            if not selector.select(timeout=min(remaining, 0.2)):
                continue

            data = serial.recv(4096)
            if not data:
                raise RuntimeError("Serial connection closed")

            route_serial_output(data, diag_log, diag_state)
            received.extend(data)

            for token in tokens:
                if token in received:
                    return token

            if len(received) > 8192:
                del received[:-4096]

        raise TimeoutError(
            "Timed out waiting for guest response: "
            + ", ".join(token.decode(errors="replace")
                        for token in tokens)
        )
    finally:
        selector.close()


def handle_upload_command(line):
    global upload_state

    try:
        if upload_state is not None:
            raise RuntimeError("An upload is already active")

        parts = shlex.split(line)
        if len(parts) != 3 or parts[0] != ":upload":
            raise ValueError("Usage: :upload <local-file> </guest/path>")

        source = Path(parts[1]).expanduser()
        destination = parts[2]

        if not destination.startswith("/") or any(
            ch.isspace() for ch in destination
        ):
            raise ValueError("Guest destination must be an absolute path")

        if not source.is_file():
            raise ValueError(f"File not found: {source}")

        payload = source.read_bytes()
        if not payload or len(payload) > 4096:
            raise ValueError("Upload size must be between 1 and 4096 bytes")

        upload_state = {
            "payload": payload,
            "offset": 0,
            "stage": "ready",
            "buffer": bytearray(),
            "deadline": time.monotonic() + 15,
            "next_send": 0,
        }

        print(
            f"\r\nUploading {source} ({len(payload)} bytes) "
            f"to {destination}...",
            flush=True
        )
        serial.sendall(
            f"upload {destination} {len(payload)}\n".encode()
        )

    except Exception as exc:
        upload_state = None
        print(f"\r\n[Host] Upload error: {exc}", flush=True)


def handle_upload_serial(data):
    global upload_state

    if upload_state is None:
        return

    state = upload_state
    state["buffer"].extend(data)

    if len(state["buffer"]) > 8192:
        del state["buffer"][:-4096]

    if state["stage"] == "ready":
        if b"UPLOAD READY" in state["buffer"]:
            state["stage"] = "sending"
            state["buffer"].clear()
            state["next_send"] = time.monotonic()

    elif state["stage"] == "result":
        if b"write: filesystem write failed" in state["buffer"]:
            print("\r\n[Host] Filesystem write failed.", flush=True)
            upload_state = None
        elif b"write: OK (" in state["buffer"]:
            print("\r\n[Host] Upload successful.", flush=True)
            upload_state = None


def advance_upload():
    global upload_state

    if upload_state is None:
        return

    state = upload_state
    now = time.monotonic()

    if state["stage"] in ("ready", "result"):
        if now >= state["deadline"]:
            print(
                f"\r\n[Host] Upload timed out ({state['stage']}).",
                flush=True
            )
            upload_state = None
        return

    if state["stage"] == "sending" and now >= state["next_send"]:
        try:
            payload = state["payload"]
            serial.sendall(payload[state["offset"]:state["offset"] + 1])
            state["offset"] += 1
            state["next_send"] = now + 0.020

            if state["offset"] % 64 == 0:
                print(
                    f"\\r\\n[Host] Sent "
                    f"{state['offset']}/{len(payload)} bytes",
                    flush=True
                )

            if state["offset"] == len(payload):
                state["stage"] = "result"
                state["buffer"].clear()
                state["deadline"] = now + 30

        except Exception as exc:
            print(f"\r\n[Host] Upload error: {exc}", flush=True)
            upload_state = None


try:
    if not LOADER_IMAGE.is_file():
        raise RuntimeError(f"Loader image does not exist: {LOADER_IMAGE}")

    qemu_args = [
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
    ]

    if INFINOS_FWCFG_UPLOAD is not None:
        local_file, guest_path = INFINOS_FWCFG_UPLOAD
        qemu_args.extend([
            "-fw_cfg",
            f"name=opt/infinos/upload-data,file={local_file}",
            "-fw_cfg",
            f"name=opt/infinos/upload-path,string={guest_path}",
        ])

    qemu = subprocess.Popen(qemu_args, cwd=ROOT)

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
    upload_command = bytearray()

    while qemu.poll() is None:
        timeout = 0.2
        if upload_state and upload_state["stage"] == "sending":
            timeout = min(
                timeout,
                max(0.0, upload_state["next_send"] - time.monotonic())
            )

        for key, _ in selector.select(timeout=timeout):
            source = key.data

            if source == "serial":
                data = serial.recv(4096)
                if not data:
                    break

                route_serial_output(data, diag_log, diag_state)
                if upload_state is not None:
                    print(
                        f"\\r\\n[UPLOAD DEBUG] stage={upload_state['stage']} "
                        f"serial={data[:100]!r}",
                        flush=True
                    )
                handle_upload_serial(data)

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
                data = data.replace(b"\x1b[200~", b"")
                data = data.replace(b"\x1b[201~", b"")
                if not data:
                    monitor.sendall(b"quit\n")
                    continue

                if not upload_command and (
                    b"\x03" in data or b"\x04" in data
                ):
                    monitor.sendall(b"quit\n")
                    continue

                if upload_command or data.startswith(b":"):
                    upload_command.extend(data)

                    if b"\n" in upload_command or b"\r" in upload_command:
                        line = bytes(upload_command).decode(
                            errors="replace"
                        ).strip()
                        upload_command.clear()

                        if line.startswith(":upload "):
                            handle_upload_command(line)
                        else:
                            serial.sendall((line + "\n").encode())
                elif data.strip() == b"qtree":
                    monitor.sendall(b"info qtree\n")
                else:
                    serial.sendall(data)

        advance_upload()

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
