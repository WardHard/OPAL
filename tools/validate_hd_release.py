"""Check disjoint app0 image and high-resolution artwork extents before flashing."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import zlib


ART_SLOTS = {b"OPH1": 0x50000, b"OPH2": 0x70000}
ENTRY = struct.Struct("<HBBII16sI")


def partition_entries(data):
    for index in range(0, len(data) - ENTRY.size + 1, ENTRY.size):
        magic, kind, subtype, offset, size, label, flags = ENTRY.unpack_from(data, index)
        if magic in (0xEBEB, 0xFFFF):
            break
        if magic != 0x50AA:
            raise ValueError(f"Invalid partition table magic at {index}")
        yield label.rstrip(b"\0").decode("ascii"), kind, subtype, offset, size, flags


def validate(app, art, actual_table, expected_table):
    if not actual_table.startswith(expected_table):
        raise ValueError("Device partition table differs from build partition table")
    entries = list(partition_entries(expected_table))
    matching = [item for item in entries if item[0] == "app0"]
    if len(matching) != 1:
        raise ValueError("Expected one app0 partition")
    label, kind, subtype, address, size, flags = matching[0]
    if (kind, subtype, address, size, flags) != (0, 0x10, 0x20000, 0x800000, 0):
        raise ValueError(f"Unrecognized OPAL app0 layout: {matching[0]}")
    slot_size = ART_SLOTS.get(art[:4], 0)
    if not 32 <= len(art) <= slot_size:
        raise ValueError("Invalid pet art magic or slot size")
    slot_addr = address + size - slot_size
    if not app or app[0] != 0xE9 or len(app) > slot_addr - address:
        raise ValueError("Image format is invalid or application overlaps artwork slot")
    art_size, art_crc = struct.unpack_from("<II", art, 12)
    if art_size != len(art) or zlib.crc32(art[32:]) != art_crc:
        raise ValueError("Pet art length or CRC is invalid")
    return {
        "partition": label,
        "app_offset": hex(address),
        "app_bytes": len(app),
        "app_sha256": hashlib.sha256(app).hexdigest(),
        "art_offset": hex(slot_addr),
        "art_bytes": len(art),
        "art_sha256": hashlib.sha256(art).hexdigest(),
        "art_crc32": f"{art_crc:08x}",
        "gap_bytes": slot_addr - address - len(app),
        "art_slot_free_bytes": slot_size - len(art),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("app", "art", "device_table", "build_table"):
        parser.add_argument(name, type=Path)
    options = parser.parse_args()
    paths = options.app, options.art, options.device_table, options.build_table
    print(json.dumps(validate(*(path.read_bytes() for path in paths)), indent=2))


if __name__ == "__main__":
    main()
