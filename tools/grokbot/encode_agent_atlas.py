#!/usr/bin/env python3
"""Encode the five Agent-page GrokBot clips as a compact GBZ1 atlas.

The format matches Ocean-lhy/Stopwatch-GrokBot, except that frames use raw
DEFLATE (no zlib wrapper) and dimensions are read from the baked PNGs.

Usage:
  python3 -I tools/grokbot/encode_agent_atlas.py FRAME_DIR OUTPUT_ATLAS \
      [OUTPUT_CPP] [OUTPUT_HEADER]
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import struct
import sys
import zlib

import numpy as np
from PIL import Image

EXPECTED_STATES = ("idle", "thinking", "working", "waiting", "finished")
START_FRAME = 2
MAX_ATLAS_BYTES = 1024 * 1024
GRAY_LEVELS = np.arange(16, dtype=np.uint16) * 17
GLOBAL_HEADER = struct.Struct("<4sHHHBBI")
CLIP_HEADER = struct.Struct("<16sHHIII")
FRAME_HEADER = struct.Struct("<IB3x")
FRAME_INDEX = struct.Struct("<II")


def raw_compress(payload: bytes) -> bytes:
    compressor = zlib.compressobj(level=9, wbits=-15)
    return compressor.compress(payload) + compressor.flush()


def pack_frame(path: Path, width: int, height: int) -> bytes:
    with Image.open(path) as source:
        image = np.asarray(source.convert("RGBA"))
    if image.shape[:2] != (height, width):
        raise ValueError(f"{path}: expected {width}x{height}, got {image.shape[1]}x{image.shape[0]}")
    alpha = image[:, :, 3:4].astype(np.uint16)
    rgb = image[:, :, :3].astype(np.uint16)
    gray = ((rgb * alpha + 127) // 255).max(axis=2).astype(np.uint8)
    indices = np.abs(
        gray[:, :, None].astype(np.int16) - GRAY_LEVELS[None, None, :].astype(np.int16)
    ).argmin(axis=2).astype(np.uint8)
    return ((indices[:, 0::2] << 4) | indices[:, 1::2]).tobytes()


def encode_entry(name: str, files: list[Path], width: int, height: int) -> dict:
    records = []
    previous = None
    for index, file in enumerate(files):
        packed = pack_frame(file, width, height)
        if index == 0:
            payload, flags = packed, 0
        else:
            payload = bytes(a ^ b for a, b in zip(packed, previous))
            flags = 1
        records.append((flags, raw_compress(payload)))
        previous = packed

    index_size = len(records) * FRAME_INDEX.size
    frame_offset = index_size
    index_data = bytearray()
    for flags, payload in records:
        index_data.extend(FRAME_INDEX.pack(frame_offset, len(payload) | (flags << 31)))
        frame_offset += FRAME_HEADER.size + len(payload)
    return {
        "name": name,
        "records": records,
        "index": bytes(index_data),
        "data_size": frame_offset,
    }


def read_u16(data: bytes, offset: int) -> int:
    return struct.unpack_from("<H", data, offset)[0]


def read_u32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]


def verify_atlas(data: bytes, expected_states: tuple[str, ...], width: int, height: int, fps: int) -> None:
    if len(data) < GLOBAL_HEADER.size or data[:4] != b"GBZ1":
        raise ValueError("invalid GBZ1 magic")
    if read_u16(data, 4) != 1:
        raise ValueError("unsupported GBZ1 version")
    if (read_u16(data, 6), read_u16(data, 8), data[10], data[11]) != (width, height, fps, len(expected_states)):
        raise ValueError("atlas metadata does not match the requested layout")
    table_end = GLOBAL_HEADER.size + len(expected_states) * CLIP_HEADER.size
    if table_end > len(data):
        raise ValueError("truncated clip table")

    for clip_index, expected_name in enumerate(expected_states):
        header = GLOBAL_HEADER.size + clip_index * CLIP_HEADER.size
        name = data[header:header + 16].split(b"\0", 1)[0].decode("ascii")
        frames = read_u16(data, header + 16)
        start = read_u16(data, header + 18)
        offset = read_u32(data, header + 20)
        size = read_u32(data, header + 24)
        packed_size = read_u32(data, header + 28)
        if name != expected_name or frames <= START_FRAME or start != START_FRAME:
            raise ValueError(f"invalid clip header: {name}")
        if packed_size != width * height // 2:
            raise ValueError(f"{name}: invalid packed frame size")
        if offset < table_end or offset + size > len(data) or frames * FRAME_INDEX.size > size:
            raise ValueError(f"{name}: invalid clip bounds")

        previous = None
        for frame_index in range(frames):
            entry = data[offset + frame_index * FRAME_INDEX.size:offset + (frame_index + 1) * FRAME_INDEX.size]
            record_offset, size_flags = FRAME_INDEX.unpack(entry)
            compressed_size = size_flags & 0x7FFFFFFF
            delta = bool(size_flags >> 31)
            record = offset + record_offset
            if record + FRAME_HEADER.size + compressed_size > offset + size:
                raise ValueError(f"{name}: frame {frame_index} is out of bounds")
            header_size, header_flags = FRAME_HEADER.unpack_from(data, record)
            if header_size != compressed_size or bool(header_flags) != delta:
                raise ValueError(f"{name}: frame {frame_index} header mismatch")
            if delta != (frame_index != 0):
                raise ValueError(f"{name}: frame {frame_index} delta flag mismatch")
            payload = data[record + FRAME_HEADER.size:record + FRAME_HEADER.size + compressed_size]
            unpacked = zlib.decompress(payload, wbits=-15)
            if len(unpacked) != packed_size:
                raise ValueError(f"{name}: frame {frame_index} unpacked to the wrong size")
            current = unpacked if previous is None else bytes(a ^ b for a, b in zip(unpacked, previous))
            if len(current) != packed_size:
                raise ValueError(f"{name}: frame {frame_index} reconstruction failed")
            previous = current


def write_cpp(data: bytes, cpp_path: Path, header_path: Path) -> None:
    header_path.write_text(
        "#pragma once\n\n"
        "#include <Arduino.h>\n"
        "#include <stddef.h>\n\n"
        "// Generated by tools/grokbot/encode_agent_atlas.py. Personal debugging only.\n"
        "extern const uint8_t kAgentFaceAtlas[] PROGMEM;\n"
        "extern const size_t kAgentFaceAtlasSize;\n",
        encoding="utf-8",
    )
    lines = [
        "// Generated by tools/grokbot/encode_agent_atlas.py. Personal debugging only.",
        '#include "agent_assets.h"',
        "",
        "const uint8_t kAgentFaceAtlas[] PROGMEM = {",
    ]
    for offset in range(0, len(data), 16):
        chunk = data[offset:offset + 16]
        lines.append("    " + ", ".join(f"0x{value:02x}" for value in chunk) + ",")
    lines.extend([
        "};",
        "const size_t kAgentFaceAtlasSize = sizeof(kAgentFaceAtlas);",
        "",
    ])
    cpp_path.write_text("\n".join(lines), encoding="utf-8")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("frame_dir", type=Path)
    parser.add_argument("output_atlas", type=Path)
    parser.add_argument("output_cpp", type=Path, nargs="?")
    parser.add_argument("output_header", type=Path, nargs="?")
    args = parser.parse_args()

    summary = json.loads((args.frame_dir / "summary.json").read_text(encoding="utf-8"))
    fps = int(summary["fps"])
    states = summary["states"]
    names = tuple(item["state"] for item in states)
    if names != EXPECTED_STATES:
        raise ValueError(f"expected states {EXPECTED_STATES}, got {names}")
    if fps <= 0 or fps > 60:
        raise ValueError("fps must be in 1..60")

    entries = []
    width = height = None
    for item in states:
        files = sorted((args.frame_dir / item["state"]).glob("*.png"))
        if len(files) != int(item["count"]):
            raise ValueError(f"{item['state']}: expected {item['count']} frames, got {len(files)}")
        if len(files) <= START_FRAME:
            raise ValueError(f"{item['state']}: at least three frames are required")
        with Image.open(files[0]) as image:
            if width is None:
                width, height = image.size
            elif image.size != (width, height):
                raise ValueError(f"{item['state']}: inconsistent frame dimensions")
        entries.append(encode_entry(item["state"], files, width, height))
    if width is None or height is None or width % 2 or height % 2:
        raise ValueError("frame dimensions must be even")

    offset = GLOBAL_HEADER.size + len(entries) * CLIP_HEADER.size
    headers = []
    packed_size = width * height // 2
    for entry in entries:
        headers.append(CLIP_HEADER.pack(
            entry["name"].encode("ascii")[:15],
            len(entry["records"]),
            START_FRAME,
            offset,
            entry["data_size"],
            packed_size,
        ))
        offset += entry["data_size"]

    output = bytearray(GLOBAL_HEADER.pack(b"GBZ1", 1, width, height, fps, len(entries), 0))
    output.extend(b"".join(headers))
    for entry in entries:
        output.extend(entry["index"])
        for flags, payload in entry["records"]:
            output.extend(FRAME_HEADER.pack(len(payload), flags))
            output.extend(payload)
    if len(output) > MAX_ATLAS_BYTES:
        raise ValueError(f"atlas is too large: {len(output)} bytes")

    verify_atlas(bytes(output), EXPECTED_STATES, width, height, fps)
    args.output_atlas.parent.mkdir(parents=True, exist_ok=True)
    args.output_atlas.write_bytes(output)
    if args.output_cpp or args.output_header:
        if not args.output_cpp or not args.output_header:
            raise ValueError("OUTPUT_CPP and OUTPUT_HEADER must be provided together")
        write_cpp(bytes(output), args.output_cpp, args.output_header)
    print(f"verified {len(entries)} clips, {width}x{height}, {fps} FPS, {len(output)} bytes")


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print(f"error: {error}", file=sys.stderr)
        raise SystemExit(1)
