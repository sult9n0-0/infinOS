#!/usr/bin/env python3
import re
import sys
from pathlib import Path

if len(sys.argv) != 3:
    raise SystemExit("Usage: embed-wasm.py INPUT.wasm OUTPUT.h")

wasm_path = Path(sys.argv[1])
header_path = Path(sys.argv[2])

data = wasm_path.read_bytes()

if data[:8] != b"\x00asm\x01\x00\x00\x00":
    raise SystemExit("ERROR: invalid WASM module")

lines = ["/* Generated automatically. Do not edit. */",
         "unsigned char guest_module[] = {"]

for i in range(0, len(data), 12):
    chunk = data[i:i + 12]
    lines.append("    " + ", ".join(f"0x{x:02x}" for x in chunk) + ",")

lines.extend([
    "};",
    f"unsigned int guest_module_len = {len(data)};",
    ""
])

header_path.parent.mkdir(parents=True, exist_ok=True)
tmp = header_path.with_suffix(header_path.suffix + ".tmp")
tmp.write_text("\n".join(lines))
tmp.replace(header_path)

print(f"Generated {header_path}: {len(data)} bytes")
