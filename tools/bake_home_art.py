"""Bake the new HD neutral pose at native homepage size, preserving UI fonts."""

import argparse
import hashlib
from io import BytesIO
from pathlib import Path
import struct
import zlib

import numpy as np
from PIL import Image


def array(output, declaration, values, per_line=24):
    output.append(f"{declaration} = {{")
    line = []
    for value in values:
        line.append(str(value))
        if len(line) == per_line:
            output.append("    " + ", ".join(line) + ",")
            line = []
    if line:
        output.append("    " + ", ".join(line) + ",")
    output.append("};")


def rgb565_wire(r, g, b):
    r, g, b = int(r), int(g), int(b)
    value = (r & 248) << 8 | (g & 252) << 3 | b >> 3
    return (value >> 8) | (value & 255) << 8


def decode_alpha(data, side):
    offsets = struct.unpack_from(f"<{side + 1}H", data)
    body = data[2 * (side + 1):]
    output = []
    for y in range(side):
        row = []
        for token in body[offsets[y]:offsets[y + 1]]:
            if token < 128:
                row.extend([0] * (token + 1))
            elif token < 240:
                row.extend([255] * (token - 127))
            elif token < 254:
                row.append(17 * (token - 239))
            else:
                raise ValueError("Invalid alpha run")
        if len(row) != side:
            raise ValueError("Invalid alpha row width")
        output.extend(row)
    return Image.frombytes("L", (side, side), bytes(output))


def decode_blink(rgb, records):
    active = np.asarray(rgb).copy()
    start_y, rows = struct.unpack_from("<HH", records)
    for index in range(rows):
        x, run, offset = struct.unpack_from("<HHH", records, 4 + 6 * index)
        values = np.frombuffer(records, ">u2", run, 4 + 6 * rows + offset)
        active[start_y + index, x:x + run, 0] = ((values >> 11) * 255 + 15) // 31
        active[start_y + index, x:x + run, 1] = (((values >> 5) & 63) * 255 + 31) // 63
        active[start_y + index, x:x + run, 2] = ((values & 31) * 255 + 15) // 31
    return Image.fromarray(active)


def prep(data, side=236):
    magic, _, size, _, entry, total, crc, eye_offset, eye_size, _ = struct.unpack_from("<4sHHHHIIIII", data)
    if magic not in {b"OPH1", b"OPH2"} or total != len(data) or entry != 16 or zlib.crc32(data[32:]) != crc:
        raise ValueError("Invalid HD art package")
    jpeg_start, jpeg_size, mask_start, mask_size = struct.unpack_from("<4I", data, 32)
    src = Image.open(BytesIO(data[jpeg_start:jpeg_start + jpeg_size])).convert("RGB")
    if src.size != (size, size):
        raise ValueError("Invalid native art dimensions")
    alpha = decode_alpha(data[mask_start:mask_start + mask_size], size)
    shape = (side, side)
    neutral = src.resize(shape, Image.Resampling.LANCZOS)
    neutral_alpha = alpha.resize(shape, Image.Resampling.LANCZOS)
    blink = decode_blink(src, data[eye_offset:eye_offset + eye_size]).resize(shape, Image.Resampling.LANCZOS)
    palette = neutral.quantize(colors=240, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    colors = palette.getpalette()[:720]
    lut = [0, *(rgb565_wire(*colors[i:i + 3]) for i in range(0, len(colors), 3))]
    output = []
    array(output, "static const uint16_t ui_portrait_colors[241]", lut, 12)
    indices = np.asarray(palette)
    alpha_values = np.asarray(neutral_alpha)
    array(output, f"static const uint8_t ui_portrait_data[{side * side}]",
          (int(i) + 1 if a >= 128 else 0 for i, a in zip(indices.ravel(), alpha_values.ravel())))
    n = np.asarray(neutral).astype(np.int16)
    b = np.asarray(blink).astype(np.int16)
    changes = np.max(np.abs(n - b), axis=2) > 1
    y, x = changes.nonzero()
    left, right = int(x.min()), int(x.max()) + 1
    top, bottom = int(y.min()), int(y.max()) + 1
    array(output, "static const uint16_t ui_closed_eye[]",
          (rgb565_wire(*b[yy, xx]) if changes[yy, xx] else lut[int(indices[yy, xx]) + 1]
           for yy in range(top, bottom) for xx in range(left, right)), 16)
    output.extend((
        f"#define UI_PORTRAIT_SIZE {side}", f"#define UI_EYE_X {left}", f"#define UI_EYE_Y {top}",
        f"#define UI_EYE_W {right - left}", f"#define UI_EYE_H {bottom - top}",
    ))
    neutral.putalpha(neutral_alpha)
    return "\n".join(output) + "\n", neutral, (left, top, right, bottom)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("art", type=Path)
    parser.add_argument("asset_inc", type=Path)
    parser.add_argument("--preview", type=Path)
    args = parser.parse_args()
    rendered, preview, eye_bounds = prep(args.art.read_bytes())
    original = args.asset_inc.read_text(encoding="ascii")
    split = original.index("static const uint16_t ui_portrait_colors[")
    font = original[:split]
    args.asset_inc.write_text(font + rendered, encoding="ascii", newline="\n")
    if args.preview:
        preview.save(args.preview)
    print("Updated 236px home portrait from the HD pose, eye", eye_bounds,
          "font prefix SHA256", hashlib.sha256(font.encode("ascii")).hexdigest())


if __name__ == "__main__":
    main()
