"""Validate the authored Rem Lottie assets and their provenance manifest.

Uses only Python's standard library. This is a conservative project-specific
check of basic vector animation logic, not a full Lottie/ThorVG validator and
not evidence of ESP32 performance or device acceptance.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, f"duplicate JSON object key: {key}")
        result[key] = value
    return result


def read_json(path):
    def reject_constant(value):
        raise ValueError(f"non-finite JSON constant: {value}")
    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_object,
                      parse_constant=reject_constant)


def validate_animation(animation, expected, manifest):
    require(animation.get("assets") == [], "asset must be self-contained vectors, with no image/precomp assets")
    require(animation.get("ddd", 0) == 0, "only 2D animation is allowed")
    require(animation.get("w") == manifest["width"] and animation.get("h") == manifest["height"],
            "composition dimensions differ from manifest")
    require(animation.get("fr") == manifest["fps"], "composition frame rate differs from manifest")
    start, end = animation.get("ip"), animation.get("op")
    require(isinstance(start, (int, float)) and isinstance(end, (int, float)) and end > start,
            "invalid composition frame range")
    require(end - start == manifest["duration_seconds"] * animation["fr"],
            "composition duration differs from manifest")
    require(not animation.get("fonts") and not animation.get("chars"), "font/text assets are not allowed")
    layers = animation.get("layers")
    require(isinstance(layers, list) and layers, "missing layer array")
    indices = [layer.get("ind") for layer in layers]
    require(all(isinstance(index, int) and not isinstance(index, bool) for index in indices), "layer ind must be integers")
    require(len(indices) == len(set(indices)), "layer ind values must be unique")
    parents = {}
    for layer in layers:
        require(layer.get("ty") in (1, 3, 4), "only solid, null, and vector-shape layers are allowed")
        require(layer.get("ddd", 0) == 0, "3D layer is not allowed")
        require(layer.get("ip") == start and layer.get("op") == end, "layer visibility must cover the full loop")
        require(layer.get("sr", 1) == 1 and layer.get("st", 0) == 0, "time stretch/remapping is not allowed")
        require(layer.get("bm", 0) == 0, "non-normal blend mode is not allowed")
        require(not layer.get("masksProperties") and not layer.get("ef") and "tm" not in layer,
                "masks, effects, and time remapping are not part of this asset profile")
        if "parent" in layer:
            require(layer["parent"] in indices, "layer parent does not exist")
            parents[layer["ind"]] = layer["parent"]
    for index in indices:
        seen = set()
        while index in parents:
            require(index not in seen, "cyclic layer parenting")
            seen.add(index)
            index = parents[index]

    counts = {"layers": len(layers), "paths": 0, "vertices": 0, "groups": 0,
              "two_vertex_paths": 0, "animated_properties": 0, "keyframes": 0,
              "embedded_images": 0, "expressions": 0}

    def walk(value, location="root"):
        if isinstance(value, dict):
            require("refId" not in value, f"external/precomp reference at {location}")
            require(not isinstance(value.get("x"), str), f"expression at {location}")
            shape_type = value.get("ty")
            if isinstance(shape_type, str):
                require(shape_type in ("gr", "sh", "fl", "st", "tr"), f"unsupported shape type at {location}")
            if shape_type == "gr":
                counts["groups"] += 1
                children = value.get("it")
                require(isinstance(children, list) and children and children[-1].get("ty") == "tr",
                        f"group transform must be the last item at {location}")
                require(any(child.get("ty") in ("fl", "st") for child in children),
                        f"group has no fill/stroke at {location}")
            if shape_type == "fl":
                require(value.get("r") in (1, 2), f"invalid fill rule at {location}")
                color = value.get("c", {}).get("k")
                require(isinstance(color, list) and len(color) in (3, 4) and
                        all(isinstance(channel, (int, float)) and 0 <= channel <= 1 for channel in color),
                        f"invalid static fill color at {location}")
            if shape_type == "sh":
                counts["paths"] += 1
                shape = value.get("ks", {}).get("k")
                require(isinstance(shape, dict), f"expected static Bezier path at {location}")
                vertices, incoming, outgoing = shape.get("v"), shape.get("i"), shape.get("o")
                require(all(isinstance(points, list) for points in (vertices, incoming, outgoing)),
                        f"missing Bezier arrays at {location}")
                require(len(vertices) >= 2 and len(vertices) == len(incoming) == len(outgoing),
                        f"mismatched/undersized Bezier arrays at {location}")
                require(all(isinstance(point, list) and len(point) == 2 and
                            all(isinstance(number, (int, float)) and not isinstance(number, bool) for number in point)
                            for points in (vertices, incoming, outgoing) for point in points),
                        f"invalid 2D Bezier coordinate at {location}")
                require(shape.get("c") is True, f"open path at {location}")
                counts["vertices"] += len(vertices)
                counts["two_vertex_paths"] += len(vertices) == 2
            if value.get("a") == 1 and "k" in value:
                keys = value["k"]
                require(isinstance(keys, list) and len(keys) >= 2, f"invalid keyframe sequence at {location}")
                times = [key.get("t") for key in keys]
                require(all(isinstance(time, (int, float)) for time in times), f"missing keyframe time at {location}")
                require(all(left < right for left, right in zip(times, times[1:])),
                        f"keyframe times must increase at {location}")
                require(times[0] == start and times[-1] == end,
                        f"animated property must define both loop endpoints at {location}")
                require(all(isinstance(key.get("s"), list) and key["s"] for key in keys),
                        f"keyframe start values must be arrays at {location}")
                require(all(len(key["s"]) == len(keys[0]["s"]) for key in keys),
                        f"keyframe dimensions differ at {location}")
                require(keys[0]["s"] == keys[-1]["s"], f"loop endpoint values differ at {location}")
                for key in keys[:-1]:
                    if key.get("h") == 1:
                        continue
                    for handle in ("i", "o"):
                        require(isinstance(key.get(handle), dict), f"missing easing handle at {location}")
                        for axis in ("x", "y"):
                            values = key[handle].get(axis)
                            values = values if isinstance(values, list) else [values]
                            require(len(values) in (1, len(key["s"])) and
                                    all(isinstance(number, (int, float)) for number in values),
                                    f"invalid easing dimensions at {location}")
                            if axis == "x":
                                require(all(0 <= number <= 1 for number in values),
                                        f"easing time handle outside [0,1] at {location}")
                counts["animated_properties"] += 1
                counts["keyframes"] += len(keys)
            for key, child in value.items():
                walk(child, location + "." + key)
        elif isinstance(value, list):
            for index, child in enumerate(value):
                walk(child, f"{location}[{index}]")
        elif isinstance(value, float):
            require(math.isfinite(value), f"non-finite value at {location}")

    walk(animation)
    for key in ("layers", "paths", "vertices", "embedded_images", "expressions"):
        require(counts[key] == expected[key], f"manifest {key} count differs from the asset")
    for marker in animation.get("markers", []):
        require(isinstance(marker.get("cm"), str) and marker.get("dr", -1) >= 0 and
                start <= marker.get("tm", -1) <= end and marker["tm"] + marker["dr"] <= end,
                "invalid timeline marker")
    return counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--assets", type=Path, default=ROOT / "assets/mascot/lottie")
    parser.add_argument("--source", type=Path, default=None, help="Original illustration for provenance hash verification")
    parser.add_argument("--output", type=Path, default=ROOT / "build/lottie-schema-check")
    args = parser.parse_args()
    manifest = read_json(args.assets / "manifest.json")
    source = args.source or ROOT.parents[1] / "UI/imgs" / manifest["source"]
    source_hash = hashlib.sha256(source.read_bytes()).hexdigest()
    require(source_hash == manifest["source_sha256"], "original source image SHA256 differs from manifest")
    results = {}
    for filename, expected in manifest["variants"].items():
        require(Path(filename).name == filename, "variant filename must not contain a directory")
        path = args.assets / filename
        data = path.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        require(digest == expected["sha256"] and len(data) == expected["bytes"],
                f"asset content/size differs from manifest: {filename}")
        counts = validate_animation(read_json(path), expected, manifest)
        results[filename] = {"status": "passed", "sha256": digest, "bytes": len(data), **counts}
    report = {"status": "passed", "source_sha256": source_hash, "variants": results,
              "limitation": "Static project-specific vector/profile and loop checks only; not full schema, renderer, ThorVG or ESP32 performance validation."}
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
