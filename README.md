# InfinOS

InfinOS is a small, security-focused operating system built on the [seL4](https://sel4.systems/) microkernel with Microkit 2.4.0. It targets AArch64 and runs in QEMU's `virt` machine.

Each service runs in its own protection domain and talks to the others only over declared channels. Files are stored as immutable, content-addressed objects on a virtual disk, and reading an object requires a time-limited lease.

> **Status:** development build. It runs in QEMU only and has not been formally verified. seL4's own proofs do not extend to the InfinOS components. See [Status and evidence](#status-and-evidence) and [Known limitations](#known-limitations).

## Contents

- [What it includes](#what-it-includes)
- [Architecture](#architecture)
- [Components](#components)
- [Build](#build)
- [Run](#run)
- [Shell](#shell)
- [Test](#test)
- [Status and evidence](#status-and-evidence)
- [Known limitations](#known-limitations)
- [Repository layout](#repository-layout)
- [Development history](#development-history)

## What it includes

- **Isolated services:** seven protection domains with a fixed domain schedule.
- **Validated IPC:** versioned protocols that check message shape, version, operation and arguments.
- **Persistent storage:** a VirtIO block driver, the InfinFS filesystem and a disk-backed object store.
- **Leases:** read access that can be granted, validated, revoked and allowed to expire.
- **Disk protection and recovery:** storage starts read-only, and a damaged disk is never erased without two key presses.
- **Task handling:** an eight-entry FIFO queue, a two-stage dependency workflow and a result table.
- **WebAssembly:** a guest running in the WAMR interpreter, with one bounds-checked host call.
- **Two consoles:** a 1024×768 framebuffer with a VirtIO keyboard, and a serial console.
- **Shell tools:** file commands, a text editor, file upload, and `ps` and `top` process views.

## Architecture

```mermaid
flowchart LR
    User([Keyboard, display, serial]) <--> Control
    Control -->|tasks| Worker
    Control -->|files| FS[InfinFS]
    Control -->|objects| Store[Object store]
    Control -->|grant / check / revoke| Monitor[InfinOS monitor]
    Wasm[WASM runtime] -->|object_get| Control
    FS -->|file contents| Store
    FS -->|metadata, write mode| Storage
    Store -->|object data| Storage
    Store -->|check lease| Monitor
    Storage <--> Disk[(VirtIO disk)]
```

Arrows between services show who makes the protected procedure call. The definition is in [`system/infinos.system`](system/infinos.system).

| Protection domain | Schedule domain | Priority | Passive | Role |
|---|---|---:|:---:|---|
| `control` | `control` | 99 | No | Consoles, shell, boot tests and coordination |
| `worker` | `worker` | 100 | Yes | Task queue, workflow and result table |
| `infinfs` | `infinfs` | 100 | Yes | Filesystem namespace and disk metadata |
| `object_store` | `object_store` | 101 | Yes | Object storage and lease enforcement |
| `storage` | `storage` | 102 | No | VirtIO block driver and disk write policy |
| `infinos_monitor` | `observer` | 110 | No | Leases and CPU statistics |
| `wasm` | `wasm` | 90 | No | WebAssembly runtime |

### How a file is read

1. Control asks InfinFS for the file's size and object ID.
2. Control asks the monitor for a lease on that exact object.
3. Control sends the path, object ID and lease to InfinFS, which forwards the lease and ID to the object store.
4. The object store validates the lease with the monitor before it reads the object.
5. The data returns through shared staging buffers, and Control revokes the lease.

## Components

### Control: `components/control/`

Runs the boot tests, both consoles, the shell and the editor. It also drives the framebuffer and QEMU's FW_CFG interface, and serves object requests from the WASM domain.

### Storage: `components/storage/`

Reads and writes 512-byte sectors, singly or in batches. Only InfinFS can change the write mode:

| Mode | InfinFS can write | Object store can write |
|---|:---:|:---:|
| Read-only (at start) | No | No |
| Format | Yes | No |
| Normal | Yes | Yes |

### InfinFS: `components/filesystem/`

A hierarchical filesystem with checksummed metadata. File contents live in the object store; InfinFS stores each file's object ID.

| Limit | Value |
|---|---|
| Disk size | Exactly 256 MiB (524,288 sectors) |
| Files and directories | 64 nodes, including the root |
| File size | 4,096 bytes |
| Name length | 31 characters |
| Path length | 255 characters |

At startup, InfinFS checks the disk:

| Disk state | Result |
|---|---|
| Valid InfinFS volume | Mounted for normal use |
| Completely blank | Formatted automatically, after checking that every sector is zero |
| Corrupt | Left unchanged. Recovery offers **P** to keep the data, or **W** then **Y** to erase the disk |
| I/O error | Left unchanged. Only **P** is offered |
| Missing or wrong size | Left unchanged. The disk is not used |

### Object store: `components/object_store/`

Stores immutable objects of up to 64 KiB, identified by their SHA-256 digest. The default disk layout has 16 slots, or 1 MiB of payload.

Two on-disk layouts are supported: fixed slots (version 1, used by the formatter) and variable-size extents with two bitmap copies (version 2). When a write runs out of space, InfinFS asks the store to remove objects no file uses, then retries once.

### Monitor: `components/monitor/`

Holds up to 32 read-only leases, each tied to one object and lasting at most 60 seconds. It also reports per-service CPU use when built with Microkit's `benchmark` configuration.

### Worker: `components/worker/`

Tracks tasks through queued, running, completed and failed states. In the two-stage workflow, Stage B stays blocked until Stage A succeeds, and fails if Stage A fails. A 16-entry table links completed tasks to result objects and rejects duplicate commits.

### WASM runtime: `components/wasm/`

Runs WAMR in interpreter mode, with AOT, JIT and WASI disabled. At boot, an embedded guest checks that a wrong object ID is denied, reads the correct object, and passes an out-of-bounds address that must be rejected.

### Cache: `components/cache/`

A 16-entry result cache keyed by principal and input object ID. It is a tested library that is not yet linked into the OS image.

### Protocols

Message formats and status codes are in [`interfaces/`](interfaces/). [`interfaces/PROTOCOL.md`](interfaces/PROTOCOL.md) documents the basic task request; the other protocols are defined in their headers.

## Build

The build runs on Linux. Development uses WSL2 Ubuntu on Windows.

### Requirements

- Microkit SDK 2.4.0, expected at `~/opt/microkit/2.4.0`
- Clang with AArch64 and WebAssembly targets, and LLD (including `wasm-ld`)
- GCC for host tests, plus the AArch64 cross `libgcc`
- picolibc for AArch64
- CMake, GNU Make and Python 3
- `qemu-system-aarch64` with GTK support, and `qemu-img`

### Steps

```bash
git clone --recurse-submodules https://github.com/sult9n0-0/infinOS.git
cd infinOS
chmod +x scripts/*.sh
./scripts/build.sh
```

The `chmod` is needed because the scripts are not marked executable in Git. The submodule is a WAMR fork that adds an `infinos` platform; the Makefile configures and builds it.

The build creates `build/loader.img` and the Microkit report `build/report.txt`. Override these variables if your setup differs:

| Variable | Default |
|---|---|
| `MICROKIT_SDK` | `~/opt/microkit/2.4.0` |
| `MICROKIT_CONFIG` | `debug` |
| `BUILD_DIR` | `build` |
| `PICOLIBC_LIB_DIR` | `/usr/lib/picolibc/aarch64-linux-gnu/lib` |
| `LIBGCC` | `/usr/lib/gcc-cross/aarch64-linux-gnu/15/libgcc.a` |

To get CPU figures in `ps` and `top`, make a separate benchmark build:

```bash
make BUILD_DIR=build-benchmark MICROKIT_CONFIG=benchmark
```

## Run

Create a blank disk once. It must be exactly 256 MiB:

```bash
mkdir -p disk
qemu-img create -f qcow2 disk/infinos-data.qcow2 256M
```

Then start InfinOS:

```bash
./scripts/qemu-interactive.sh
```

The first start formats the blank disk. The graphical console opens in a window and your terminal becomes the serial console. Type `shutdown` in either console, or press `Ctrl+C` in the terminal, to stop.

| Environment variable | Purpose | Default |
|---|---|---|
| `INFINOS_BUILD_DIR` | Build to run | `build` |
| `INFINOS_DISK_IMAGE` | Disk image | `disk/infinos-data.qcow2` |
| `INFINOS_DIAGNOSTICS_LOG` | Diagnostics log | `infinos-diagnostics.log` |

### Copy a file into InfinOS

Files must be between 1 and 4,096 bytes. Either import one at startup:

```bash
python3 scripts/qemu-interactive.py --upload ./notes.txt /notes.txt
```

or type this in the serial console while InfinOS is running:

```text
:upload ./notes.txt /notes.txt
```

## Shell

| Command | Action |
|---|---|
| `ls [path]` | List a directory |
| `mkdir /path`, `rmdir /path` | Create or remove a directory |
| `touch /path`, `rm /path` | Create or remove a file |
| `write /path "text"` | Write text to a file |
| `cat /path` | Print a file |
| `edit /path` | Edit an existing file: `Ctrl+O` saves, `Ctrl+X` exits |
| `run /path` | Submit a WebAssembly file (see [Known limitations](#known-limitations)) |
| `ps` | Show service and task statistics |
| `top` | Live process view, graphical console only: `R` refreshes, `Q` exits |
| `storage` | Show disk, filesystem and object store usage |
| `mem`, `sysinfo`, `version` | Show configuration details |
| `clear`, `help` | Clear the screen or list commands |
| `shutdown`, `exit` | Ask the launcher to stop QEMU |

`uptime` and `reboot` are recognised but only report that they are not available.

## Test

```bash
./scripts/test.sh             # host tests; build the image first
./scripts/qemu-regression.sh  # boot in QEMU and check the output
./scripts/demo.sh             # build, host tests and QEMU regression
```

The host tests need `build/report.txt`, because the capability-isolation check reads it.

| Area | Covered by |
|---|---|
| Filesystem, disk format, bitmap, I/O, mount, commit and formatter | Host unit tests |
| Object store, both disk layouts and SHA-256 | Host unit tests |
| Task queue, workflow, results, validation and cache | Host unit tests |
| Which domains can call the worker | Capability-isolation test |
| Malformed messages; lease capacity, revocation, expiry and forgery | Boot tests in QEMU |
| File create, write, look up, authorize and read | Boot test in QEMU |
| Guest object access and invalid addresses | WASM guest in QEMU |

## Status and evidence

| Area | Status | Evidence |
|---|---|---|
| Host unit tests | Passing | All 17 test programs passed on 28 December 2026, on commit `cad066d` |
| Capability-isolation test | Not rerun | It needs a fresh image build |
| IPC, leases, queue, workflow and WASM object access | Observed in QEMU on an earlier version | Local regression log, 15 November 2026 |
| Storage, InfinFS, recovery, graphical console and process views | Implemented | No QEMU log is kept in the repository |
| Full QEMU regression on the current version | **Needs attention** | The script does not attach a disk, which the current boot tests need |

## Known limitations

- **`run` does not execute files yet.** Control reads and submits the module, but the WASM domain ignores the notification. Later `run` commands then report that staging is busy until restart.
- **The QEMU regression script is out of date.** It starts QEMU without a disk, so the storage, filesystem and object store tests are expected to fail. `demo.sh` runs the same script.
- **An interrupted metadata update can make the disk unmountable.** InfinFS clears the superblock before updating metadata and has no journal. The data is not erased, but there is no repair tool.
- **Files need a working disk.** Without one, InfinFS keeps names in memory but cannot store file contents.
- **Capacity is small.** The default layout holds 16 different non-empty objects, shared by files and the boot tests.
- **Tasks are simulated.** The worker accepts only an echo task and does not run WebAssembly. Workflows are limited to two stages.
- **The cache is not integrated.** Its key also omits the module, entry point, arguments and runtime profile required by the design in `AGENTS.md`.
- **`shutdown` depends on the launcher.** The OS prints a request and the script stops QEMU.
- **`sysinfo` prints fixed text.** It reports six protection domains; the system file defines seven.

## Repository layout

```text
components/     Service code, one folder per component
interfaces/     Shared headers and the task protocol document
scripts/        Build, test, demo and QEMU launch scripts
system/         Microkit system description
tests/          Host unit tests and the capability-isolation test
tools/          InfinFS staging-image tool
third_party/    WAMR submodule
AGENTS.md       Development rules and project milestones
DEPENDENCIES.md Pinned dependency versions
```

## Development history

| Date (2026) | Work |
|---|---|
| 8–9 November | Microkit foundation, task protocol, WAMR, SHA-256 and object store, protected object access from WebAssembly |
| 10 November | Monitor leases with revocation and expiry, enforced on object reads |
| 13–15 November | Task queue, two-stage workflow, task results, cache library, reproducible guest build |
| 5 December | Framebuffer, InfinFS with leased object access, VirtIO disk reads and writes |
| 6 December | On-disk filesystem format, persistent object store, live storage statistics |
| 7 December | Batch formatting, disk recovery, write authorization, per-service CPU monitoring |
| 8 December | File upload from the host |
| 9 December | Scalable object store layout and faster garbage collection |
| 12 December | Object store recovery and persistence fixes, configurable diagnostics log |

## Licence

No project licence has been added yet. WAMR has its own licence in `third_party/wasm-micro-runtime`, and the console font's licence is in [`components/control/CONSOLE_FONT_LICENSE.txt`](components/control/CONSOLE_FONT_LICENSE.txt).
