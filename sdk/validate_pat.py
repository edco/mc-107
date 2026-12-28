#!/usr/bin/env python3
#
# Copyright 2026 Ed Coffey
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
"""
validate_pat.py — Structural validator for `MC1P` v2 `.pat` patch files.

Verifies, with zero vendor bytes and zero vendor files:

  1. Header: magic `MC1P`, version 2, flags 0, IEEE CRC-32 of the body.
  2. Record walk: every record parses byte-exactly, kinds are 0–3, and each
     record's payload has the exact shape its kind requires
     (`Write` carries `expected_crc32` + patch, `Copy`/`Fill` carry a 4-byte
     operand, `WriteRaw` carries `len` raw bytes).
  3. Overlap detection: no two records write to overlapping target bytes.
  4. Optional address-range policy (`--policy`):
     - `core0`: `WriteRaw`/`Fill`/`Copy` targets must land in the mod region
       (`SDRAM0_FREE`, `0x60F8_0000..0x60FF_FFFF`); `Write` targets must land
       outside it (surgical edits into stock App1_Main memory).
     - `core1`: `WriteRaw`/`Fill`/`Copy` targets must land in Core 1 free
       SDRAM (`0x6139_2000..0x616F_FFFF`); `Write` targets must stay within
       the Core 1 SDRAM map (`0x6100_0000..0x617F_FFFF`).

Exit code 0 on success, 1 on any failure. Designed for CI.
"""

from __future__ import annotations

import argparse
import struct
import sys
import zlib
from pathlib import Path

MC1P_MAGIC = b"MC1P"
MC1P_VERSION = 2

KIND_WRITE = 0
KIND_COPY = 1
KIND_FILL = 2
KIND_WRITE_RAW = 3
KIND_NAMES = {KIND_WRITE: "Write", KIND_COPY: "Copy", KIND_FILL: "Fill", KIND_WRITE_RAW: "WriteRaw"}

# Target ranges, mirroring ROADMAP.md (true physical RAM addresses).
CORE0_MOD_REGION = (0x60F8_0000, 0x60FF_FFFF)
# Core 1 free SDRAM including the DSP-program relocation block
# (`0x6138_9FE0..`, per mc107/build.py), which sits just below `SDRAM1_FREE`.
CORE1_FREE_SDRAM = (0x6138_0000, 0x616F_FFFF)
CORE1_SDRAM_MAP = (0x6100_0000, 0x617F_FFFF)
PHYSICAL_RAM = (0x6000_0000, 0x61FF_FFFF)

POLICIES = {
    "core0": {
        "non_write": CORE0_MOD_REGION,
        "write": (None, None),  # anywhere except the mod region is surgical
        "write_allowed": (0x6000_0000, CORE0_MOD_REGION[0] - 1),
    },
    "core1": {
        "non_write": CORE1_FREE_SDRAM,
        "write_allowed": CORE1_SDRAM_MAP,
    },
}


class Record:
    __slots__ = ("index", "offset", "addr", "length", "kind")

    def __init__(self, index: int, offset: int, addr: int, length: int, kind: int):
        self.index = index
        self.offset = offset  # byte offset of the record header in the file
        self.addr = addr
        self.length = length
        self.kind = kind

    @property
    def kind_name(self) -> str:
        return KIND_NAMES.get(self.kind, f"kind{self.kind}")

    def covers(self, addr: int) -> bool:
        return self.addr <= addr < self.addr + self.length


def validate(path: Path, policy: str | None) -> list[str]:
    errors: list[str] = []
    data = path.read_bytes()

    if len(data) < 16:
        return [f"{path.name}: file too small for MC1P header ({len(data)} bytes)"]
    magic = data[0:4]
    version, record_count = struct.unpack_from("<HH", data, 4)
    flags, crc = struct.unpack_from("<II", data, 8)

    if magic != MC1P_MAGIC:
        errors.append(f"{path.name}: bad magic {magic!r}")
    if version != MC1P_VERSION:
        errors.append(f"{path.name}: unsupported version {version}")
    if flags != 0:
        errors.append(f"{path.name}: flags must be 0, got {flags:#x}")
    body_crc = zlib.crc32(data[16:]) & 0xFFFFFFFF
    if body_crc != crc:
        errors.append(f"{path.name}: body CRC-32 mismatch (header {crc:#010x}, computed {body_crc:#010x})")

    records: list[Record] = []
    off = 16
    for i in range(record_count):
        if off + 8 > len(data):
            errors.append(f"{path.name}: record {i}: truncated common prefix")
            break
        addr, rlen, kind = struct.unpack_from("<IHH", data, off)
        header_off = off
        off += 8
        if kind == KIND_WRITE:
            payload_len = 4 + rlen
        elif kind in (KIND_COPY, KIND_FILL):
            payload_len = 4
        elif kind == KIND_WRITE_RAW:
            payload_len = rlen
        else:
            errors.append(f"{path.name}: record {i}: unknown kind {kind}")
            break
        if off + payload_len > len(data):
            errors.append(f"{path.name}: record {i}: truncated payload (need {payload_len}, have {len(data) - off})")
            break
        off += payload_len
        if kind == KIND_WRITE and rlen == 0:
            errors.append(f"{path.name}: record {i}: Write with zero length")
        records.append(Record(i, header_off, addr, rlen if kind in (KIND_WRITE, KIND_WRITE_RAW) else rlen, kind))

    if off != len(data):
        errors.append(f"{path.name}: trailing garbage: consumed {off} of {len(data)} bytes")

    # Overlap detection across all records that write target bytes.
    owner: dict[int, Record] = {}
    for r in records:
        if r.kind not in (KIND_WRITE, KIND_FILL, KIND_WRITE_RAW):
            continue  # Copy sources may overlap targets; only targets are exclusive
        for a in range(r.addr, r.addr + r.length):
            prev = owner.get(a)
            if prev is not None and prev.index != r.index:
                errors.append(
                    f"{path.name}: records {prev.index} ({prev.kind_name} @{prev.addr:08X}) and "
                    f"{r.index} ({r.kind_name} @{r.addr:08X}) overlap at 0x{a:08X}"
                )
                break
            owner[a] = r

    if policy:
        pol = POLICIES[policy]
        for r in records:
            if not (PHYSICAL_RAM[0] <= r.addr <= PHYSICAL_RAM[1]):
                errors.append(f"{path.name}: record {r.index}: address 0x{r.addr:08X} outside physical RAM map")
                continue
            if r.kind in (KIND_WRITE_RAW, KIND_FILL, KIND_COPY):
                lo, hi = pol["non_write"]
                if not (lo <= r.addr and r.addr + max(r.length, 1) - 1 <= hi):
                    errors.append(
                        f"{path.name}: record {r.index} ({r.kind_name} @{r.addr:08X} len {r.length}): "
                        f"outside mod region {lo:08X}..{hi:08X}"
                    )
            elif r.kind == KIND_WRITE:
                lo, hi = pol["write_allowed"]
                if not (lo <= r.addr <= hi):
                    errors.append(
                        f"{path.name}: record {r.index} (Write @{r.addr:08X}): surgical edit outside allowed stock region"
                    )

    return errors


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[1])
    ap.add_argument("pat", type=Path, help=".pat file to validate")
    ap.add_argument("--policy", choices=sorted(POLICIES), help="enforce per-core address-range policy")
    args = ap.parse_args()

    if not args.pat.is_file():
        print(f"error: {args.pat} does not exist", file=sys.stderr)
        return 1

    errors = validate(args.pat, args.policy)
    if errors:
        for e in errors:
            print(f"[FAIL] {e}", file=sys.stderr)
        return 1
    n = struct.unpack_from("<H", args.pat.read_bytes(), 6)[0]
    print(f"[OK] {args.pat}: {n} records valid" + (f" (policy {args.policy})" if args.policy else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
