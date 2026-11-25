#!/usr/bin/env python3
"""Build full-screen OPAL v4 animation: independent LZ4 RGB565BE stripes.

No environment is installed. Use an existing Python with Pillow and either
python-lz4, or llvmlite plus ESP-Clang. Video input also requires existing FFmpeg.
An existing v2 pack can be converted losslessly using --from-v2-pack PATH.
An existing v3/v4 pack can be repacked losslessly using --from-boot-pack PATH.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import zlib
from PIL import Image, ImageDraw
from lz4_codec import Lz4Codec
from boot_integrity import BLOCK, ENTRY, HEADER, RAW_FLAG, REFERENCE_FLAG, boot_payloads, write_integrity


def digest(data):
    return hashlib.sha256(data).hexdigest()


def rgb565_be(image):
    rgb = image.tobytes()
    out = bytearray(image.width * image.height * 2)
    for pixel in range(image.width * image.height):
        i = pixel * 3
        value = ((rgb[i] >> 3) << 11) | ((rgb[i + 1] >> 2) << 5) | (rgb[i + 2] >> 3)
        out[pixel * 2] = value >> 8
        out[pixel * 2 + 1] = value & 255
    return bytes(out)


def load_v2(path):
    data = path.read_bytes()
    if len(data) < HEADER.size:
        raise ValueError("Truncated v2 header")
    magic, version, w, h, _, count, num, den = HEADER.unpack_from(data)
    if magic != b"OPAL" or version != 2 or (w, h) != (460, 460):
        raise ValueError("Expected a 460x460 OPAL v2 pack")
    if not 1 <= count <= 600 or not num or not den or HEADER.size + ENTRY.size * count > len(data):
        raise ValueError("Invalid v2 timing or index")
    frames = []
    for i in range(count):
        offset, size = ENTRY.unpack_from(data, HEADER.size + i * ENTRY.size)
        if offset < HEADER.size + count * ENTRY.size or not size or offset + size > len(data):
            raise ValueError("Invalid v2 frame extent")
        raw = zlib.decompress(data[offset:offset + size])
        if len(raw) != w * h * 2:
            raise ValueError("Invalid v2 decoded frame size")
        be = bytearray(len(raw))
        be[::2] = raw[1::2]
        be[1::2] = raw[::2]
        frames.append(bytes(be))
    return frames, num, den, digest(data)


def unpack_boot(data, codec):
    header, stored_frames = boot_payloads(data, contiguous=True)
    _, _, w, h, rows, _, _, _ = header
    if (w, h) != (460, 460):
        raise ValueError("Expected a 460x460 OPAL boot pack")
    frames = []
    for strips in stored_frames:
        raw_frame = bytearray()
        for y, (uncompressed, stored) in zip(range(0, h, rows), strips):
            expected = w * min(rows, h - y) * 2
            raw_frame.extend(stored if uncompressed else codec.decompress(stored, expected))
        frames.append(bytes(raw_frame))
    return header, stored_frames, frames


def encode_frames(frames, codec, rows):
    result = []
    stripe = 460 * rows * 2
    for frame in frames:
        blocks = []
        for position in range(0, len(frame), stripe):
            raw = frame[position:position + stripe]
            compressed = codec.compress(raw)
            blocks.append((False, compressed) if len(compressed) < len(raw) else (True, raw))
        result.append(blocks)
    return result


def pack_frames(frames, version, rows, fps_num, fps_den):
    header = HEADER.pack(b"OPAL", version, 460, 460, rows, len(frames), fps_num, fps_den)
    index = bytearray()
    payload = bytearray()
    base = HEADER.size + ENTRY.size * len(frames)
    literals = {}
    aliases = 0
    for frame in frames:
        begin = len(payload)
        for uncompressed, data in frame:
            key = (uncompressed, data)
            if version == 4 and key in literals:
                payload.extend(BLOCK.pack(REFERENCE_FLAG | literals[key]))
                aliases += 1
            else:
                if version == 4:
                    literals[key] = base + len(payload)
                payload.extend(BLOCK.pack(len(data) | (RAW_FLAG if uncompressed else 0)))
                payload.extend(data)
        index.extend(ENTRY.pack(base + begin, len(payload) - begin))
    return header + index + payload, aliases


def preview(frame):
    rgb = bytearray()
    for i in range(0, len(frame), 2):
        color = (frame[i] << 8) | frame[i + 1]
        rgb.extend((((color >> 11) & 31) * 255 // 31, ((color >> 5) & 63) * 255 // 63, (color & 31) * 255 // 31))
    return Image.frombytes("RGB", (460, 460), bytes(rgb))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--video", type=Path)
    source.add_argument("--from-v2-pack", type=Path)
    source.add_argument("--from-boot-pack", type=Path, help="Repack an existing OPAL v3 or v4 resource")
    parser.add_argument("--output", type=Path, default=Path("main/assets"))
    parser.add_argument("--ffmpeg", default=shutil.which("ffmpeg"))
    parser.add_argument("--clang", help="Existing ESP-Clang for the optional llvmlite fallback")
    parser.add_argument("--size", type=int, default=460, choices=[460])
    parser.add_argument("--fps", type=int, default=30)
    parser.add_argument("--stripe-rows", type=int, help="Even stripe height, default 46 for new media")
    parser.add_argument("--format", type=int, choices=(3, 4), default=4)
    args = parser.parse_args()
    if (not 1 <= args.fps <= 60 or
            (args.stripe_rows is not None and (not 2 <= args.stripe_rows <= 128 or args.stripe_rows % 2))):
        parser.error("fps must be 1..60 and stripe rows must be even, 2..128")
    codec = Lz4Codec(args.clang)
    metadata = {}
    rows = args.stripe_rows or 46
    reusable = None
    if args.from_boot_pack:
        original = args.from_boot_pack.read_bytes()
        header, blocks, frames = unpack_boot(original, codec)
        _, _, _, _, old_rows, _, fps_num, fps_den = header
        rows = args.stripe_rows or old_rows
        if rows == old_rows:
            reusable = blocks
        reference_path = args.output / "manifest.json"
        if reference_path.exists():
            reference = json.loads(reference_path.read_text(encoding="utf-8"))
            if reference.get("pack_sha256") == digest(original):
                metadata.update({k: reference[k] for k in (
                    "source_video", "source_video_sha256", "filter", "conversion_v2_sha256") if k in reference})
        metadata["repacked_boot_sha256"] = digest(original)
    elif args.from_v2_pack:
        frames, fps_num, fps_den, baseline_hash = load_v2(args.from_v2_pack)
        reference_path = args.output / "manifest.json"
        if reference_path.exists():
            reference = json.loads(reference_path.read_text(encoding="utf-8"))
            if reference.get("pack_sha256") == baseline_hash:
                metadata.update({k: reference[k] for k in ("source_video", "source_video_sha256", "filter") if k in reference})
        metadata.update({"conversion_v2_sha256": baseline_hash})
    else:
        if not args.ffmpeg:
            parser.error("Pass --ffmpeg with an existing executable; no tools are installed")
        graph = f"fps={args.fps},scale=460:460:force_original_aspect_ratio=increase:flags=lanczos,crop=460:460:(iw-ow)/2:(ih-oh)/2"
        rgb = subprocess.run([args.ffmpeg, "-hide_banner", "-loglevel", "error", "-i", str(args.video), "-an", "-vf", graph,
                              "-pix_fmt", "rgb24", "-f", "rawvideo", "pipe:1"], check=True, stdout=subprocess.PIPE).stdout
        stride = 460 * 460 * 3
        if not rgb or len(rgb) % stride:
            raise ValueError("Invalid FFmpeg output")
        frames = [rgb565_be(Image.frombytes("RGB", (460, 460), rgb[i:i + stride])) for i in range(0, len(rgb), stride)]
        fps_num, fps_den = args.fps, 1
        metadata.update({"source_video": args.video.name, "source_video_sha256": digest(args.video.read_bytes()), "filter": graph})
    if not 1 <= len(frames) <= 600 or len(frames) * fps_den > fps_num * 10:
        raise ValueError("Boot clip must contain 1..600 frames and be at most 10 seconds")
    blocks = reusable if reusable is not None else encode_frames(frames, codec, rows)
    pack, aliases = pack_frames(blocks, args.format, rows, fps_num, fps_den)
    maximum = max(len(data) for frame in blocks for _, data in frame)
    raw_blocks = sum(uncompressed for frame in blocks for uncompressed, _ in frame)
    if len(pack) > 7 * 1024 * 1024:
        raise ValueError("Animation exceeds the 7MiB asset budget")
    _, _, reconstructed = unpack_boot(pack, codec)
    if reconstructed != frames:
        raise ValueError("Final pack reconstruction differs from source RGB565 pixels")
    hashes = [digest(frame) for frame in frames]
    metadata.update({"format": f"OPAL v{args.format}", "codec": "independent LZ4 HC stripes", "encoder": codec.backend,
                     "width": 460, "height": 460, "stripe_rows": rows,
                     "stripes_per_frame": (460 + rows - 1) // rows, "repeated_strip_references": aliases,
                     "frames": len(frames), "fps_num": fps_num, "fps_den": fps_den,
                     "duration_seconds": len(frames) * fps_den / fps_num,
                     "pixel_format": "RGB565 big endian, native panel wire order; no runtime swap",
                     "pack_bytes": len(pack), "pack_sha256": digest(pack),
                     "max_compressed_stripe_bytes": maximum, "raw_fallback_stripes": raw_blocks,
                     "rgb565_be_frame_sha256": hashes})
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "boot.opal").write_bytes(pack)
    write_integrity(pack, args.output / "boot_integrity.h")
    (args.output / "manifest.json").write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    report = {"passed": True, "frames_verified": len(frames), "bytes_per_frame": 460 * 460 * 2,
              "canonical_pixel_format": "RGB565 big endian", "reference_v2_pack_sha256": metadata.get("conversion_v2_sha256"),
              "pack_sha256": digest(pack), "frame_sha256": hashes,
              "checks": ["each LZ4 stripe decoded with official LZ4_decompress_safe", "all frame/stripe extents checked", "byte-exact comparison against every source RGB565 pixel"]}
    (args.output / "validation.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    sheet = Image.new("RGB", (640, 360), "#111827")
    draw = ImageDraw.Draw(sheet)
    for tile in range(8):
        i = round(tile * (len(frames) - 1) / 7)
        x, y = (tile % 4) * 160, (tile // 4) * 180
        sheet.paste(preview(frames[i]).resize((160, 160), Image.Resampling.LANCZOS), (x, y))
        draw.text((x + 5, y + 162), f"{i * fps_den / fps_num:.2f}s / {i}", fill="white")
    sheet.save(args.output / "boot_contact.jpg", quality=90)
    if len(frames) > 6:
        preview(frames[6]).save(args.output / "boot_entrance.png")
    print(json.dumps({k: v for k, v in metadata.items() if k != "rgb565_be_frame_sha256"}, indent=2))


if __name__ == "__main__":
    main()
