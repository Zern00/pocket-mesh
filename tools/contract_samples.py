"""Deterministic binary fixtures for local development. No renderer or inference needed."""

import hashlib
import json
from pathlib import Path
import struct
import zlib


VIEWS = ("front", "back", "left", "right", "angled")


def triangle_glb() -> bytes:
    positions = struct.pack("<9f", -1, -1, 0, 1, -1, 0, 0, 1, 0)
    model = {
        "asset": {"version": "2.0"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0}}]}],
        "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3,
                       "type": "VEC3", "min": [-1, -1, 0], "max": [1, 1, 0]}],
        "bufferViews": [{"buffer": 0, "byteLength": len(positions)}],
        "buffers": [{"byteLength": len(positions)}],
    }
    header = json.dumps(model, separators=(",", ":")).encode("ascii")
    header += b" " * (-len(header) % 4)
    return (struct.pack("<4sII", b"glTF", 2, 28 + len(header) + len(positions))
            + struct.pack("<I4s", len(header), b"JSON") + header
            + struct.pack("<I4s", len(positions), b"BIN\0") + positions)


def preview_png(index: int) -> bytes:
    # Distinct constant RGB test patterns catch missing parts and swapped view names.
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    row = b"\0" + bytes([40 * (index + 1), 88, 110]) * 256
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", 256, 256, 8, 2, 0, 0, 0))
            + chunk(b"sRGB", b"\0") + chunk(b"IDAT", zlib.compress(row * 256))
            + chunk(b"IEND", b""))


def samples() -> dict[str, bytes]:
    return {"triangle.glb": triangle_glb(),
            **{f"{name}.png": preview_png(i) for i, name in enumerate(VIEWS)}}


if __name__ == "__main__":
    folder = Path(__file__).resolve().parents[1] / "build" / "contract-samples"
    folder.mkdir(parents=True, exist_ok=True)
    for name, data in samples().items():
        (folder / name).write_bytes(data)
        print(name, len(data), hashlib.sha256(data).hexdigest())
    print(folder)
