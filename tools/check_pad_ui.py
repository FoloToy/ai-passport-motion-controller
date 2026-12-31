#!/usr/bin/env python3
"""Host-only UI checks. Optional --preview DIR saves both sets of RGB565 frames as PNG."""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import zlib


ROOT = Path(__file__).resolve().parents[1]


def validate_font():
    """Check the exact generated lookup tables that will be linked into flash."""
    source = (ROOT / "main/pad_font.inc").read_text()
    table, source = source.split("static const face_t faces[] = {")
    faces, bitmap = source.split("static const uint8_t bitmap[] = {")
    data = bytes(map(int, re.findall(r"\d+", bitmap)))
    glyphs = [tuple(map(int, line.split(","))) for line in re.findall(r"\{([\d,-]+)\}", table)]
    visible = set(range(32, 127))
    for filename in ("pad_ui.c", "passport_pad_zh.c"):
        for literal in re.findall(r'"(?:\\.|[^"\\])*"', (ROOT / "main" / filename).read_text()):
            visible.update(ord(c) for c in json.loads(literal) if ord(c) >= 32)
    sizes = []
    cursor = index = 0
    for row in re.findall(r"\{([\d,]+)\}", faces):
        start, count, px = map(int, row.split(","))
        assert start == index
        sizes.append(px)
        actual = []
        for offset, cp, advance, left, top, width, height in glyphs[start:start+count]:
            assert cursor == offset and advance > 0 and -128 <= left < 128 and -128 <= top < 128
            cursor += (width * height + 3) // 4
            assert cp == 32 or any(data[offset:cursor]), (px, cp)
            actual.append(cp)
        assert len(actual) == count and sorted(set(actual)) == actual
        required = set(map(ord, "0123456789 .:/-")) if px == 44 else visible
        assert not required.difference(actual), (px, sorted(required.difference(actual)))
        index += count
    assert sizes == [14, 16, 19, 22, 26, 44] and index == len(glyphs) and cursor == len(data)
    print(f"UI font: {len(visible)} codepoints, {index} packed glyphs checked.", flush=True)


def write_png(raw, destination):
    """Lossless serialization of exact physical pixels, with no scaling or overlays."""
    rgb = raw.read_bytes()
    w, h = (320, 240) if raw.stem.endswith(("-1", "-3")) else (240, 320)
    assert len(rgb) == w * h * 3
    rows = b"".join(b"\x00" + rgb[i:i+w*3] for i in range(0, len(rgb), w * 3))

    def chunk(kind, payload):
        return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))

    destination.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">2I5B", w, h, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--preview", type=Path)
    parser.add_argument("--sanitize", action="store_true", help="enable ASan and UBSan")
    args = parser.parse_args()
    validate_font()
    for locale in ("cn", "intl"):
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp) / "preview"
            opts = ["-DPASSPORT_INTL=1"] if locale == "intl" else []
            if args.sanitize:
                opts += ["-fsanitize=undefined,address", "-fno-sanitize-recover=all"]
            subprocess.run([
                "cc", "-Wall", "-Wextra", "-Werror", "-std=c11", "-O1", "-Imain", *opts,
                "tools/ui_preview.c", "main/pad_ui.c", "main/passport_pad_zh.c", "-o", exe
            ], check=True, cwd=ROOT)
            subprocess.run([exe, temp], check=True)
            if args.preview:
                out = args.preview / locale
                out.mkdir(exist_ok=True, parents=True)
                for raw in Path(temp).glob("*.rgb"):
                    write_png(raw, out / (raw.stem + ".png"))


if __name__ == "__main__":
    main()
