"""Validate the enlarged pet archive against the installed 32 MB OPAL layout."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import zlib

from validate_hd_release import partition_entries


APP_START = 0x20000
EMBEDDED_ART_START = 0x7B0000
FALLBACK_START = 0x7D0000
FALLBACK_SIZE = 0x50000
PET_ART_ADDRESS = 0xDC0000
PET_ART_SIZE = 0x155000
PROBE_PREFIX_BYTES = 0x60000
PROBE_TAIL_BYTES = 0x200000


def archive_header(art, magic, version, minimum_poses, maximum_poses, capacity):
    if not 32 <= len(art) <= capacity:
        raise ValueError("Artwork exceeds the verified flash extent")
    tag, rev, size, poses, entry_size, total, crc = struct.unpack_from("<4sHHHHII", art)
    if (tag, rev, size, entry_size, total, crc) != (
        magic, version, 320, 16, len(art), zlib.crc32(art[32:])
    ) or not minimum_poses <= poses <= maximum_poses:
        raise ValueError(f"Invalid {magic!r} archive header or CRC")
    eye_offset, eye_size, directory = struct.unpack_from("<III", art, 20)
    if not 32 + 16 * poses <= eye_offset < eye_offset + eye_size <= total:
        raise ValueError("Invalid eye span")
    if version == 1:
        if directory or eye_offset + eye_size != total:
            raise ValueError("Invalid fallback layout")
        return poses, 1, art[eye_offset:eye_offset + eye_size]
    if not eye_offset + eye_size <= directory <= total - 4:
        raise ValueError("Invalid patch directory")
    patches, reserved = struct.unpack_from("<HH", art, directory)
    if reserved or not 5 <= patches <= 71 or directory + 4 + 8 * patches != total:
        raise ValueError("Invalid patch directory length")
    return poses, patches, art[eye_offset:eye_offset + eye_size]


def pose_payload(art, pose):
    jpeg, jpeg_size, alpha, alpha_size = struct.unpack_from("<4I", art, 32 + 16 * pose)
    return art[jpeg:jpeg + jpeg_size], art[alpha:alpha + alpha_size]


def validate(app, art, actual_table, target_table, app1_header, app1_prefix, app1_tail,
             *, fallback=None, previous_art=None, installed_window=None):
    if not actual_table.startswith(target_table) or list(partition_entries(target_table)) != [
        ("nvs", 1, 2, 0x9000, 0x10000, 0),
        ("otadata", 1, 0, 0x19000, 0x2000, 0),
        ("app0", 0, 0x10, APP_START, 0x800000, 0),
        ("app1", 0, 0x11, 0x820000, 0x800000, 0),
        ("storage", 1, 0x81, 0x1020000, 0xFE0000, 0),
    ]:
        raise ValueError("Installed and built partitions must match the stock OPAL layout")
    if len(app1_header) != 0x1000 or app1_header[0] == 0xE9:
        raise ValueError("The inactive slot has a bootable firmware header or an invalid backup")
    if len(app1_prefix) != PROBE_PREFIX_BYTES or len(app1_tail) != PROBE_TAIL_BYTES:
        raise ValueError("Unexpected inactive-slot backup sizes")
    erased_range = (app1_prefix + app1_tail)[:PET_ART_SIZE]
    if erased_range.count(255) != PET_ART_SIZE:
        raise ValueError("The reserved archive range was not completely erased")

    fallback_start = FALLBACK_START if fallback is not None else EMBEDDED_ART_START
    if not app or app[0] != 0xE9 or APP_START + len(app) > fallback_start:
        raise ValueError("Application is invalid or would overwrite fallback art")
    poses, patches, blink = archive_header(art, b"OPH3", 3, 14, 48, PET_ART_SIZE)
    if (previous_art is None) != (installed_window is None):
        raise ValueError("Check both the previous archive and the current device contents for an update")
    if previous_art is not None:
        archive_header(previous_art, b"OPH3", 3, 14, 48, PET_ART_SIZE)
        if installed_window != previous_art.ljust(PET_ART_SIZE, bytes((255,))):
            raise ValueError("The on-device archive range differs from the verified prior release")
    report = {
        "write_partition_table": False,
        "partition_table_sha256": hashlib.sha256(target_table).hexdigest(),
        "app_offset": hex(APP_START),
        "app_bytes": len(app),
        "app_sha256": hashlib.sha256(app).hexdigest(),
        "embedded_art_gap_bytes": fallback_start - APP_START - len(app),
        "art_offset": hex(PET_ART_ADDRESS),
        "art_bytes": len(art),
        "art_sha256": hashlib.sha256(art).hexdigest(),
        "art_erased_range_bytes": PET_ART_SIZE,
        "art_slot_free_bytes": PET_ART_SIZE - len(art),
        "poses": poses,
        "patches": patches,
    }
    if fallback is not None:
        _, _, fallback_blink = archive_header(fallback, b"OPH1", 1, 9, 9, FALLBACK_SIZE)
        if blink != fallback_blink or any(pose_payload(art, i) != pose_payload(fallback, i) for i in range(9)):
            raise ValueError("Expanded and fallback art must use the same drawings")
        report.update(
            fallback_offset=hex(FALLBACK_START), fallback_bytes=len(fallback),
            fallback_sha256=hashlib.sha256(fallback).hexdigest(),
        )
    return report


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    names = ("app", "art", "device_table", "target_table", "app1_header", "app1_prefix", "app1_tail")
    for name in names:
        cli.add_argument(name, type=Path)
    for name in ("fallback", "previous-art", "installed-window"):
        cli.add_argument("--" + name, type=Path)
    args = cli.parse_args()
    optional = {name: path.read_bytes() for name, path in vars(args).items() if name not in names and path is not None}
    print(json.dumps(validate(*(getattr(args, name).read_bytes() for name in names), **optional), indent=2))


if __name__ == "__main__":
    main()
