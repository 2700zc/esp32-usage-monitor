#!/usr/bin/env python3
"""Validate a generated Agent-face GBZ1 atlas using only the standard library."""
from __future__ import annotations

import argparse
from pathlib import Path
import struct
import sys
import zlib

EXPECTED = ("idle", "thinking", "working", "waiting", "finished")
GLOBAL = struct.Struct("<4sHHHBBI")
CLIP = struct.Struct("<16sHHIII")
INDEX = struct.Struct("<II")
FRAME = struct.Struct("<IB3x")


def u16(data: bytes, offset: int) -> int:
    return struct.unpack_from("<H", data, offset)[0]


def u32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("atlas", type=Path)
    args = parser.parse_args()
    data = args.atlas.read_bytes()
    if len(data) < GLOBAL.size or data[:4] != b"GBZ1" or u16(data, 4) != 1:
        raise ValueError("invalid GBZ1 header")
    width, height, fps, count = u16(data, 6), u16(data, 8), data[10], data[11]
    if (width, height, fps, count) != (160, 160, 15, 5):
        raise ValueError(f"unexpected metadata: {width}x{height} {fps}fps {count} clips")

    table_end = GLOBAL.size + count * CLIP.size
    total_frames = 0
    for clip_index, expected in enumerate(EXPECTED):
        header = GLOBAL.size + clip_index * CLIP.size
        name = data[header:header + 16].split(b"\0", 1)[0].decode("ascii")
        frames, start = u16(data, header + 16), u16(data, header + 18)
        offset, size, packed = u32(data, header + 20), u32(data, header + 24), u32(data, header + 28)
        if name != expected or frames <= 2 or start != 2 or packed != width * height // 2:
            raise ValueError(f"invalid clip header: {name}")
        if offset < table_end or offset + size > len(data) or frames * INDEX.size > size:
            raise ValueError(f"invalid clip bounds: {name}")

        previous = None
        saw_visible = False
        for frame_index in range(frames):
            entry = offset + frame_index * INDEX.size
            record_offset, size_flags = INDEX.unpack_from(data, entry)
            compressed = size_flags & 0x7FFFFFFF
            delta = bool(size_flags >> 31)
            record = offset + record_offset
            if record + FRAME.size + compressed > offset + size:
                raise ValueError(f"out-of-bounds frame: {name}/{frame_index}")
            header_size, header_flags = FRAME.unpack_from(data, record)
            if header_size != compressed or bool(header_flags) != delta or delta != (frame_index != 0):
                raise ValueError(f"invalid frame header: {name}/{frame_index}")
            payload = data[record + FRAME.size:record + FRAME.size + compressed]
            unpacked = zlib.decompress(payload, wbits=-15)
            if len(unpacked) != packed:
                raise ValueError(f"wrong unpacked size: {name}/{frame_index}")
            previous = unpacked if previous is None else bytes(a ^ b for a, b in zip(unpacked, previous))
            saw_visible = saw_visible or any(previous)
        if not saw_visible:
            raise ValueError(f"clip has no visible pixels: {name}")
        total_frames += frames
        print(f"{name:10} {frames:3} frames")
    print(f"OK: {count} clips, {total_frames} frames, {len(data)} bytes")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
