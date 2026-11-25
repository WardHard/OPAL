"""Check the authored Rem loop and blink against real lottie-web frame renders.

Run check.cjs for both rem_idle.json and rem_idle_lite.json first. This does not
replace browser rendering or claim any ESP32/ThorVG runtime measurement.
"""
from pathlib import Path
import hashlib
import json
import math

from PIL import Image, ImageChops, ImageStat

ROOT = Path(__file__).resolve().parents[2]
ASSETS = ROOT / "assets/mascot/lottie"
ROI = (220, 285, 300, 380)


def equal(a, b):
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return math.isclose(a, b, rel_tol=0, abs_tol=1e-8)
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(equal(x, y) for x, y in zip(a, b))
    if isinstance(a, dict) and isinstance(b, dict):
        return a.keys() == b.keys() and all(equal(a[k], b[k]) for k in a)
    return a == b


def animation_properties(value, location=""):
    if isinstance(value, dict):
        if value.get("a") == 1 and isinstance(value.get("k"), list):
            yield location, value["k"]
        for key, child in value.items():
            yield from animation_properties(child, location + "/" + key)
    elif isinstance(value, list):
        for key, child in enumerate(value):
            yield from animation_properties(child, location + "/" + str(key))


def check(filename, directory):
    source = ASSETS / filename
    data = json.loads(source.read_text(encoding="utf-8"))
    out = ROOT / "build" / directory
    report_file = out / "report.json"
    report = json.loads(report_file.read_text(encoding="utf-8"))
    digest = hashlib.sha256(source.read_bytes()).hexdigest()
    assert digest == report["animation_sha256"], "Frames belong to a different asset revision"
    assert report["renderer"] == "lottie-web SVG" and report["playerVersion"] == "5.13.0"
    assert report["frames_rendered"] == 120 and report["unique_frame_pngs"] >= 60
    assert report["images"] == 0 and not report["console_errors"] and not report["remote_requests"]
    loops = []
    for location, keys in animation_properties(data):
        assert keys and "s" in keys[0] and "s" in keys[-1], location
        assert equal(keys[0]["t"], data["ip"]), location
        assert equal(keys[-1]["t"], data["op"]), location
        assert equal(keys[0]["s"], keys[-1]["s"]), location
        loops.append({"property": location, "first_frame": keys[0]["t"], "end_frame": keys[-1]["t"], "endpoint_equal": True})
    assert loops, "No animated properties found"
    dark = {}
    images = {}
    for frame in [0, 43, 45, 46, 49, 119]:
        image = Image.open(out / "frames" / f"{frame:04d}.png").convert("RGB")
        images[frame] = image
        crop = image.crop(ROI)
        dark[frame] = sum(max(crop.getpixel((x, y))) < 90 for y in range(crop.height) for x in range(crop.width))
    assert dark[0] > 1000, "Open eye is missing"
    assert max(dark[45], dark[46]) < dark[0] * 0.25, "Closed eye leaves too much of the open eye"
    assert abs(dark[49] - dark[0]) < dark[0] * 0.1, "Eye did not return after blink"
    seam = sum(ImageStat.Stat(ImageChops.difference(images[0], images[119])).mean) / 3
    assert seam < 2, "Last displayed frame is too far from the next loop's first frame"
    checks = {"blink_roi_xyxy": ROI, "dark_pixel_threshold": "max(R,G,B) < 90", "dark_pixels_by_frame": dark,
              "closed_eye_dark_reduction_percent": round(100 * (1 - max(dark[45], dark[46]) / dark[0]), 2),
              "loop_keyframe_endpoints": loops, "last_to_first_rgb_mean_difference": round(seam, 6)}
    report["rem_visual_checks"] = checks
    report_file.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return {"input": report["input"], "animation_sha256": digest, "renderer": report["renderer"],
            "playerVersion": report["playerVersion"], "frames_rendered": report["frames_rendered"],
            "unique_frame_pngs": report["unique_frame_pngs"], "paths": report["paths"], "images": report["images"],
            **{k: report[k] for k in ["source_shape_paths", "source_vertices", "source_layers"]},
            "console_errors": report["console_errors"], **checks}


def main():
    result = {"status": "passed", "standard": check("rem_idle.json", "lottie-check"),
              "lite": check("rem_idle_lite.json", "lottie-lite-check"),
              "limitation": "Desktop lottie-web rendering and authored keyframe checks; ESP32/ThorVG acceptance and performance unverified."}
    target = ASSETS / "preview_validation.json"
    target.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"status": result["status"], "standard_blink_reduction": result["standard"]["closed_eye_dark_reduction_percent"],
                      "lite_blink_reduction": result["lite"]["closed_eye_dark_reduction_percent"], "report": str(target)}))


if __name__ == "__main__":
    main()
