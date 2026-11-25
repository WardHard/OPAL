"""Verify a completed motion-demo capture from the running OPAL monitor."""

import argparse
import json
from pathlib import Path
import re

NAMES = (
    "crown-smile", "eye-avoid", "left-shy", "right-puff", "nod", "tilt", "ribbon-look",
    "wave", "finger-heart", "fist", "point", "clap", "look-up", "look-down",
)
LIVE = {"eye-avoid", "look-up", "look-down"}
EXPANDED = {"wave", "finger-heart", "fist", "point", "clap"}
LINE = re.compile(r"motion demo: ([\w-]+) (PASS|FAIL) mode=(baked|live|none) gesture=(\d+) "
                  r"region=(\d+) selected=(\d+) cels=([\da-f]+) neutral=(\d+)")
ANSI = re.compile(r"\x1b\[[\d;]*m")


def parse(content, legacy=False):
    _, queued, session = ANSI.sub("", content).rpartition("motion demo: queued")
    if not queued:
        raise ValueError("No motion diagnostic was queued")
    if "motion demo: interrupted" in session:
        raise ValueError("Motion diagnostic interrupted")
    summary = re.search(r"motion demo: complete pass=(\d+)/(\d+)", session)
    if not summary:
        raise ValueError("Motion diagnostic has no completion marker yet")
    lines = LINE.findall(session[:summary.start()])
    if tuple(row[0] for row in lines) != NAMES:
        raise ValueError("Expected one result for each of the 14 gestures in order")
    results = []
    for index, (name, status, mode, gesture, region, chosen, cels, neutral) in enumerate(lines, 1):
        expected_gesture = {1} if index <= 8 else {3} if index <= 12 else {4, 5}
        expected_cels = "7fff" if not legacy and name in EXPANDED else "7ff"
        if (status != "PASS" or int(chosen) != index or int(gesture) not in expected_gesture or
                neutral != "1" or (mode == "baked" and cels != expected_cels) or
                (mode == "live" and (name not in LIVE or cels != "000")) or mode == "none"):
            raise ValueError(f"{name} failed validation: {status}, mode={mode}, "
                             f"gesture={gesture}, selected={chosen}, cels={cels}, neutral={neutral}")
        results.append({"name": name, "mode": mode, "gesture": int(gesture), "region": int(region),
                        "cel_mask": cels, "neutral_confirmed": True})
    if summary.groups() != ("14", "14"):
        raise ValueError(f"Unexpected totals: {summary[0]}")
    return results


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("console_log", type=Path)
    cli.add_argument("--legacy", action="store_true", help="verify a 0.6 capture with 11 cels per clip")
    args = cli.parse_args()
    rows = parse(args.console_log.read_text(encoding="utf-8", errors="replace"), legacy=args.legacy)
    print(json.dumps({"passed": len(rows), "routes": rows}, indent=2))


if __name__ == "__main__":
    main()
