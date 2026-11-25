"""Trace the supplied Rem illustration into a self-contained vector Lottie.

Uses existing OpenCV/NumPy/Pillow; does not install dependencies or touch firmware.
The eye is extracted before tracing and the face reconstructed in that region,
so closing the independent eye never leaves an old pupil underneath it.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path

import cv2
import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
SIZE = 460
FPS = 30
END = 120


def static(value):
    return {"a": 0, "k": value}


def animated(samples):
    keys = []
    for index, (time, value) in enumerate(samples):
        values = value if isinstance(value, list) else [value]
        item = {"t": time, "s": values}
        if index < len(samples) - 1:
            # Zero velocity at both ends of each short eased interval.
            item.update(o={"x": [0.333], "y": [0]}, i={"x": [0.667], "y": [1]})
        keys.append(item)
    return {"a": 1, "k": keys}


def transform(position=None, anchor=None):
    return {"o": static(100), "r": static(0), "p": static(position or [0, 0, 0]),
            "a": static(anchor or [0, 0, 0]), "s": static([100, 100, 100])}


def layer(index, name, kind=4, parent=None):
    obj = {"ddd": 0, "ind": index, "ty": kind, "nm": name, "sr": 1,
           "ks": transform(), "ao": 0, "ip": 0, "op": END, "st": 0, "bm": 0}
    if parent is not None:
        obj["parent"] = parent
    return obj


def path_from_contour(contour, epsilon=0.48):
    p = cv2.approxPolyDP(contour, epsilon, True).reshape(-1, 2).astype(float)
    if len(p) < 2:
        return None
    incoming, outgoing = [], []
    for index, point in enumerate(p):
        before, after = point - p[index - 1], p[(index + 1) % len(p)] - point
        nb, na = np.linalg.norm(before), np.linalg.norm(after)
        handle = (p[(index + 1) % len(p)] - p[index - 1]) * 0.11
        if not nb or not na or np.dot(before, after) / (nb * na) < 0.1:
            handle[:] = 0
        else:
            limit = min(nb, na) * 0.28
            length = np.linalg.norm(handle)
            if length > limit:
                handle *= limit / length
        outgoing.append(np.round(handle, 3).tolist())
        incoming.append(np.round(-handle, 3).tolist())
    return {"i": incoming, "o": outgoing, "v": np.round(p, 3).tolist(), "c": True}


def group(name, paths, color, seal_edges=False):
    shapes = [{"ty": "sh", "nm": f"Contour {n + 1}", "ks": static(path), "hd": False}
              for n, path in enumerate(paths)]
    if seal_edges:
        # OpenCV contours lie on pixel centers. A same-color hairline covers
        # the gap between adjacent traced regions without an extra dark outline.
        shapes.append({"ty": "st", "nm": "Seal adjacent color regions",
                       "c": static([round(v / 255, 5) for v in color]), "o": static(100),
                       "w": static(1.0 if max(color) < 150 else 1.35),
                       "lc": 2, "lj": 2, "ml": 4, "hd": False})
    shapes.append({"ty": "fl", "nm": "Solid fill", "c": static([round(v / 255, 5) for v in color]),
                   "o": static(100), "r": 2, "bm": 0, "hd": False})
    shapes.append({"ty": "tr", **transform()})
    return {"ty": "gr", "nm": name, "it": shapes, "hd": False}


def extract_eye(image):
    # Coordinates belong to this supplied illustration at 460x460, not a
    # generic face detector. Only the visible dark oval is a movable layer.
    roi = image[275:390, 220:305]
    dark = np.uint8((roi[:, :, 0] < 85) & (roi[:, :, 1] < 85) & (roi[:, :, 2] < 100)) * 255
    contours, _ = cv2.findContours(dark, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_NONE)
    eye = max(contours, key=cv2.contourArea) + np.array([[[220, 275]]])
    if not 2500 < cv2.contourArea(eye) < 4000:
        raise ValueError("The eye ROI does not match the supplied Rem artwork")
    mask = np.zeros((SIZE, SIZE), np.uint8)
    cv2.drawContours(mask, [eye], -1, 255, cv2.FILLED)
    mask = cv2.dilate(mask, np.ones((3, 3), np.uint8), iterations=1)
    ring = cv2.dilate(mask, np.ones((11, 11), np.uint8)) != 0
    ring &= mask == 0
    # Only nearby skin samples, excluding hair, blush and line art. A planar
    # RGB fit preserves the original gentle skin gradient behind the pupil.
    skin = (image[:, :, 0] > 230) & (image[:, :, 1] > 210) & (image[:, :, 2] > 205)
    y, x = np.where(ring & skin)
    if len(x) < 100:
        raise ValueError("Insufficient skin samples around the visible eye")
    design = np.stack([np.ones_like(x), x - 260, y - 330], axis=1)
    coefficients = np.linalg.lstsq(design, image[y, x].astype(float), rcond=None)[0]
    base = image.copy()
    ey, ex = np.where(mask != 0)
    prediction = np.stack([np.ones_like(ex), ex - 260, ey - 330], axis=1) @ coefficients
    base[ey, ex] = np.clip(prediction, 0, 255).astype(np.uint8)
    moment = cv2.moments(eye)
    center = [round(moment["m10"] / moment["m00"], 3), round(moment["m01"] / moment["m00"], 3), 0]
    return base, path_from_contour(eye, 0.42), center


def merge_small_regions(labels, minimum, ink_index=None):
    """Merge tiny categorical regions, rather than leaving unpainted black gaps."""
    for _ in range(2):
        for color in np.unique(labels):
            count, components, stats, _ = cv2.connectedComponentsWithStats(np.uint8(labels == color), 8)
            for component in range(1, count):
                x, y, w, h, area = stats[component]
                if area >= (3 if color == ink_index else minimum):
                    continue
                x0, y0, x1, y1 = max(0, x - 1), max(0, y - 1), min(SIZE, x + w + 1), min(SIZE, y + h + 1)
                mask = np.uint8(components[y0:y1, x0:x1] == component)
                border = (cv2.dilate(mask, np.ones((3, 3), np.uint8)) != 0) & (mask == 0)
                region = labels[y0:y1, x0:x1]
                neighbors = np.bincount(region[border], minlength=256)
                neighbors[color] = 0
                if neighbors.max():
                    region[mask != 0] = neighbors.argmax()
    return labels


def trace(image, colors, min_area, epsilon):
    # Bilateral smoothing before quantization removes anti-aliasing speckles
    # without removing the illustration's dark hair contours.
    trace_scale = 2 if colors <= 12 else 1
    if trace_scale != 1:
        image = cv2.resize(image, (SIZE // trace_scale, SIZE // trace_scale), interpolation=cv2.INTER_AREA)
    side = image.shape[0]
    filtered = cv2.bilateralFilter(image, 5, 24, 3)
    lab = cv2.cvtColor(filtered, cv2.COLOR_RGB2LAB)
    cv2.setRNGSeed(20261109)
    criteria = (cv2.TERM_CRITERIA_EPS | cv2.TERM_CRITERIA_MAX_ITER, 60, 0.08)
    if colors <= 12:
        # A curated small palette keeps the blush and pink ribbon distinct
        # from lavender flower shadows, which unrestricted k-means can merge.
        palette = np.array([[0, 0, 0], [56, 51, 73], [166, 199, 251], [137, 174, 232],
            [96, 132, 202], [214, 228, 253], [253, 235, 239], [250, 190, 216],
            [246, 155, 202], [246, 242, 252], [205, 193, 224], [181, 100, 155]], np.uint8)
        palette_lab = cv2.cvtColor(palette[None, :, :], cv2.COLOR_RGB2LAB)[0].astype(float)
        distances = ((lab.reshape(-1, 1, 3).astype(float) - palette_lab[None, :, :]) ** 2).sum(axis=2)
        labels = distances.argmin(axis=1)
    else:
        _, labels, centers = cv2.kmeans(lab.reshape(-1, 3).astype(np.float32), colors, None,
                                       criteria, 2, cv2.KMEANS_PP_CENTERS)
        palette = cv2.cvtColor(np.uint8(np.round(centers))[None, :, :], cv2.COLOR_LAB2RGB)[0]
    labels = labels.reshape(side, side).astype(np.uint8)
    # Anti-aliased ink otherwise gets split between several tiny palette
    # clusters. Unify those dark shades before cleanup to preserve fine lines.
    ink_colors = [n for n, c in enumerate(palette) if 20 <= max(c) < 135]
    ink_index = ink_colors[0] if ink_colors else None
    if ink_colors:
        ink_mask = np.isin(labels, ink_colors)
        palette[ink_index] = np.median(image[ink_mask], axis=0).astype(np.uint8)
        labels[ink_mask] = ink_index
    # Fine ink is restored separately from the original image. Color regions
    # can therefore merge their tiny pieces without duplicating all line work.
    labels = merge_small_regions(labels, min_area * 3)
    shapes, ink, paths_count, nodes = [], [], 0, 0
    # Every color region uses holes, so colors do not depend on overpainting.
    # Skip the black surround: the composition has a separate solid backing.
    order = sorted(range(colors), key=lambda n: int(np.count_nonzero(labels == n)), reverse=True)
    for index in order:
        color = palette[index].tolist()
        if max(color) < 20:
            continue
        binary = np.uint8(labels == index) * 255
        contours, hierarchy = cv2.findContours(binary, cv2.RETR_TREE, cv2.CHAIN_APPROX_NONE)
        paths = []
        for c in contours:
            if cv2.contourArea(c) < 0.5:
                continue
            path = path_from_contour(c, epsilon)
            if path:
                if trace_scale != 1:
                    for key in ("v", "i", "o"):
                        path[key] = [[round(v * trace_scale, 3) for v in point] for point in path[key]]
                paths.append(path)
                nodes += len(path["v"])
        if paths:
            shape = group(f"Palette {index:02d} / #{bytes(color).hex()}", paths, color, seal_edges=True)
            (ink if max(color) < 150 else shapes).append(shape)
            paths_count += len(paths)
    # The original dark line art stays in front of the slightly overlapping
    # fills; colored seam strokes must never eat away those fine contours.
    return list(reversed(shapes + ink)), paths_count, nodes


def build(base, eye, center, colors, min_area, epsilon, name):
    body = layer(10, "Rem / traced illustration", parent=1)
    body["shapes"], count, nodes = trace(base, colors, min_area, epsilon)
    # Preserve the original fine gray/purple line work independently from the
    # reduced color palette, including the flower's delicate internal strokes.
    maximum, minimum = base.max(axis=2), base.min(axis=2)
    ink_mask = np.uint8((maximum > 20) & (maximum < 185) &
                       (maximum.astype(int) - minimum.astype(int) < 65)) * 255
    ink_mask = cv2.dilate(ink_mask, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (3, 3)))
    contours, _ = cv2.findContours(ink_mask, cv2.RETR_TREE, cv2.CHAIN_APPROX_NONE)
    lite = colors <= 12
    ink_paths = [p for c in contours if cv2.contourArea(c) >= (4 if lite else 1)
                 for p in [path_from_contour(c, 1.1 if lite else epsilon)] if p]
    line_layer = layer(3, "Original line art", parent=1)
    line_layer["shapes"] = [group("Preserved gray-purple ink", ink_paths, [56, 51, 73])]
    eye_layer = layer(2, "Visible eye / blink", parent=1)
    eye_layer["shapes"] = [group("Eye", [eye], [40, 40, 50])]
    eye_layer["ks"] = transform(center, center)
    eye_layer["ks"]["s"] = animated([(0, [100, 100, 100]), (43, [100, 100, 100]),
        (45, [100, 4, 100]), (46, [100, 4, 100]), (49, [100, 100, 100]), (120, [100, 100, 100])])
    root = layer(1, "Breathing + gentle sway", kind=3)
    root["ks"] = transform([230, 430, 0], [230, 430, 0])
    root["ks"]["p"] = animated([(0, [230, 430, 0]), (30, [230.6, 428.6, 0]),
                                  (60, [230, 430, 0]), (90, [229.4, 430.6, 0]), (120, [230, 430, 0])])
    root["ks"]["r"] = animated([(0, -0.30), (30, 0), (60, 0.30), (90, 0), (120, -0.30)])
    root["ks"]["s"] = animated([(0, [100, 100, 100]), (30, [100.16, 100.4, 100]),
                                  (60, [100, 100, 100]), (90, [99.94, 99.9, 100]), (120, [100, 100, 100])])
    bg = layer(20, "AMOLED black", kind=1)
    bg.update(sw=SIZE, sh=SIZE, sc="#000000")
    obj = {"v": "5.7.4", "fr": FPS, "ip": 0, "op": END, "w": SIZE, "h": SIZE,
           "nm": name, "ddd": 0, "assets": [], "layers": [eye_layer, line_layer, body, root, bg],
           "markers": [{"tm": 0, "cm": "idle", "dr": END}, {"tm": 43, "cm": "blink", "dr": 6}]}
    return obj, {"palette_colors": colors, "paths": count + 1 + len(ink_paths),
                 "vertices": nodes + len(eye["v"]) + sum(len(p["v"]) for p in ink_paths),
                 "layers": 5, "embedded_images": 0, "expressions": 0}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path, default=ROOT.parents[1] / "UI/imgs/lemu.png")
    parser.add_argument("--output", type=Path, default=ROOT / "assets/mascot/lottie")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    source = args.source.read_bytes()
    image = np.array(Image.open(args.source).convert("RGB").resize((SIZE, SIZE), Image.Resampling.LANCZOS))
    base, eye, center = extract_eye(image)
    manifest = {"source": args.source.name, "source_sha256": hashlib.sha256(source).hexdigest(),
                "width": SIZE, "height": SIZE, "fps": FPS, "duration_seconds": END / FPS,
                "blink_frame_range": [43, 49], "eye_anchor": center,
                "background": "opaque black", "source_preserved": True, "variants": {}}
    preview = {}
    for filename, colors, area, epsilon, title in [
        ("rem_idle.json", 24, 7.0, 0.55, "OPAL / Rem idle / standard"),
        ("rem_idle_lite.json", 12, 5.0, 0.85, "OPAL / Rem idle / lite"),
    ]:
        animation, stats = build(base, eye, center, colors, area, epsilon, title)
        data = json.dumps(animation, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode("utf-8")
        (args.output / filename).write_bytes(data)
        preview["lite" if "lite" in filename else "standard"] = animation
        manifest["variants"][filename] = {**stats, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
    (args.output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    # A script data bundle lets preview.html work on file:// with no HTTP
    # server, CDN, module loader, XHR or browser security flags.
    (args.output / "preview_data.js").write_text("window.OPAL_LOTTIE=" +
        json.dumps(preview, ensure_ascii=False, separators=(",", ":"), allow_nan=False) + ";\n", encoding="utf-8")
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
