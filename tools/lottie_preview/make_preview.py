"""Package real browser-rendered PNGs into a contact sheet, GIF and MP4.

Uses the existing Pillow/imageio_ffmpeg installation. Installs nothing.
"""
from pathlib import Path
import argparse
import json
import math
import subprocess

from PIL import Image, ImageDraw
import imageio_ffmpeg

ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=ROOT / "build/lottie-check")
    parser.add_argument("--contact-frames", help="Comma-separated frame indices for the contact sheet")
    args = parser.parse_args()
    out = args.output.resolve()
    report = json.loads((out / "report.json").read_text(encoding="utf-8"))
    indices = sorted(map(int, report["frame_sha256"]))
    if not indices or indices != list(range(len(indices))):
        raise SystemExit("Preview packaging requires all consecutive frames starting at zero")
    rate = report["frameRate"]
    frames = [Image.open(out / "frames" / f"{n:04d}.png").convert("RGB") for n in indices]
    chosen = list(map(int, args.contact_frames.split(","))) if args.contact_frames else [round(i * (len(frames) - 1) / 7) for i in range(8)]
    if not chosen or len(chosen) > 16 or any(n < 0 or n >= len(frames) for n in chosen):
        raise SystemExit("Contact frames must be 1..16 valid frame indices")
    w, h = frames[0].size
    scale = min(1, 230 / w)
    tw, th = round(w * scale), round(h * scale)
    sheet = Image.new("RGB", (4 * tw, math.ceil(len(chosen) / 4) * (th + 24)), "#0c1018")
    draw = ImageDraw.Draw(sheet)
    for i, n in enumerate(chosen):
        x, y = (i % 4) * tw, (i // 4) * (th + 24)
        sheet.paste(frames[n].resize((tw, th), Image.Resampling.LANCZOS), (x, y + 24))
        draw.text((x + 8, y + 5), f"{n / rate:.2f}s / frame {n}", fill="#c8daef")
    sheet.save(out / "contact.png")
    # A shared palette reduces GIF flicker, while the MP4 remains the visual reference.
    palette = frames[0].quantize(colors=256)
    gif = [im.quantize(palette=palette, dither=Image.Dither.NONE) for im in frames]
    durations = [round((n + 1) * 100 / rate) * 10 - round(n * 100 / rate) * 10 for n in indices]
    gif[0].save(out / "preview.gif", save_all=True, append_images=gif[1:],
                loop=0, duration=durations, disposal=2, optimize=False)
    executable = imageio_ffmpeg.get_ffmpeg_exe()
    subprocess.run([executable, "-y", "-hide_banner", "-loglevel", "error", "-framerate", str(rate),
                    "-i", str(out / "frames/%04d.png"), "-c:v", "libx264", "-pix_fmt", "yuv420p",
                    "-crf", "17", "-movflags", "+faststart", str(out / "preview.mp4")], check=True)
    print(json.dumps({"frames": len(frames), "fps": rate, "duration_seconds": len(frames) / rate,
                      "outputs": [str(out / name) for name in ["contact.png", "preview.gif", "preview.mp4"]]}))


if __name__ == "__main__":
    main()
