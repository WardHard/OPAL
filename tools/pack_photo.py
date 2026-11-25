"""Pack the 49 offline views of reimu.glb into a baseline JPEG view atlas."""

import argparse
from io import BytesIO
from pathlib import Path
import struct

from PIL import Image


SIDE = 460
GRID = 7


def encode_pose(path: Path, quality: int) -> bytes:
    with Image.open(path) as source:
        source = source.convert("RGBA").resize((410, 410), Image.Resampling.LANCZOS)
        canvas = Image.new("RGB", (SIDE, SIDE), (7, 8, 9))
        canvas.paste(source, (25, 47), source)
    output = BytesIO()
    canvas.save(output, "JPEG", quality=quality, subsampling=2, optimize=True)
    encoded = output.getvalue()
    with Image.open(BytesIO(encoded)) as verification:
        verification.load()
        if verification.size != (SIDE, SIDE) or verification.info.get("progressive"):
            raise ValueError(f"invalid baseline frame: {path}")
    return encoded


def pack(source: Path, output: Path, quality: int) -> None:
    blocks = [
        encode_pose(source / f"view_{row:02}_{col:02}.png", quality)
        for row in range(GRID)
        for col in range(GRID)
    ]
    table_offset = 24 + 8 * len(blocks)
    header = struct.pack(
        "<4s6H2I", b"OPJ1", 1, SIDE, SIDE, GRID, GRID, 0, len(blocks), table_offset
    )
    offset = 0
    with output.open("wb") as file:
        file.write(header)
        for block in blocks:
            file.write(struct.pack("<II", offset, len(block)))
            offset += len(block)
        for block in blocks:
            file.write(block)
    print(f"{output} ({output.stat().st_size:,} bytes, {len(blocks)} verified frames)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Directory containing the 7×7 GLB view PNGs")
    parser.add_argument("output", type=Path)
    parser.add_argument("--quality", type=int, default=77)
    arguments = parser.parse_args()
    pack(arguments.source, arguments.output, arguments.quality)
