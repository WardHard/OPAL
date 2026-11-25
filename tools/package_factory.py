"""Build a self-contained OPAL image for offline provisioning."""

import argparse
from hashlib import md5, sha256
import json
from pathlib import Path
import re
from struct import Struct, pack, unpack_from
import subprocess
import sys
from zlib import crc32


PARTITION = Struct("<HBBII16sI")
APP_START = 0x20000
FALLBACK_START = 0x7D0000
APP1_START = 0x820000
ART_START = 0x8C0000
ART_PROVISIONED_END = 0xF73000
STORAGE_START = 0x1020000
ART_SECTOR_BYTES = 4096
HALFWAY_BYTES = 279664
HALFWAY_CRC = 0x8D8DBF8B
HALFWAY_SHA = "5531fa556396817dc8ff80ec40c84f8b0ad93e0456454aeccb1bad371fa8bdec"
EXPECTED = {
    "nvs": (1, 2, 0x9000, 0x10000),
    "otadata": (1, 0, 0x19000, 0x2000),
    "app0": (0, 16, APP_START, 0x800000),
    "app1": (0, 17, APP1_START, 0x800000),
    "storage": (1, 129, STORAGE_START, 0xFE0000),
}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def partition_layout(payload):
    seen = {}
    for index in range(0, len(payload), PARTITION.size):
        block = payload[index:index + PARTITION.size]
        if block[:2] == b"\xeb\xeb":
            require(block[2:16] == b"\xff" * 14 and block[16:] == md5(payload[:index]).digest(),
                    "Partition MD5 mismatch")
            return seen
        tag, kind, subtype, offset, size, label, flags = PARTITION.unpack(block)
        require(tag == 0x50AA and not flags, "Unexpected partition entry")
        name = label.rstrip(b"\x00").decode("ascii")
        require(name not in seen, "Duplicate partition name")
        seen[name] = kind, subtype, offset, size
    raise ValueError("Missing partition MD5")


def package(build, assets, output, version):
    require(re.fullmatch(r"\d+\.\d+(?:\.\d+)?", version), "Expected a numeric release version")
    external_halfway = tuple(map(int, version.split(".")[:2])) >= (0, 8)
    art_fence = ART_PROVISIONED_END if external_halfway else STORAGE_START
    files = [
        ("bootloader", 0x0, build / "bootloader/bootloader.bin", 0x8000),
        ("partition table", 0x8000, build / "partition_table/partition-table.bin", 0x9000),
        ("OTA initialization", 0x19000, build / "ota_data_initial.bin", APP_START),
        ("application", APP_START, build / "Opal.bin", FALLBACK_START),
        ("fallback art", FALLBACK_START, assets / "pet-art.opj", APP1_START),
        ("extended art", ART_START, assets / "pet-art-expanded.opj", art_fence),
    ]
    payloads = [source.read_bytes() for _, _, source, _ in files]
    bootloader, partitions, ota, app, fallback, art = payloads
    require(bootloader[:1] == b"\xe9" and app[:1] == b"\xe9" and bootloader[2:4] == b"\x02\x5f",
            "Expected an ESP32-S3 factory image with 32 MB flash")
    require(partition_layout(partitions) == EXPECTED and ota == b"\xff" * 0x2000,
            "Existing OPAL partition layout is required")
    require(art[:4] == b"OPH3" and fallback[:4] == b"OPH1", "Missing OPAL artwork")
    total, crc = unpack_from("<II", art, 12)
    require(total == len(art) and crc == crc32(art[32:]), "Expanded art checksum mismatch")
    for name in ("boot.opal", "photo.opj"):
        require((assets / name).read_bytes() in app, f"Application is missing its embedded {name}")
    halfway_path = assets / "pet-art-halfway.opj"
    halfway = halfway_path.read_bytes()
    if external_halfway:
        require(halfway not in app and pack("<I", total) in app and pack("<I", crc) in app,
                "Application is not linked to the external atlas pair")
        require(len(halfway) == HALFWAY_BYTES and halfway[:4] == b"OPH3" and
                unpack_from("<II", halfway, 12) == (HALFWAY_BYTES, HALFWAY_CRC) and
                crc32(halfway[32:]) == HALFWAY_CRC and sha256(halfway).hexdigest() == HALFWAY_SHA,
                "Half-angle sidecar bytes do not match the approved artwork")
        halfway_start = (ART_START + total + ART_SECTOR_BYTES - 1) & ~(ART_SECTOR_BYTES - 1)
        files.append(("halfway art", halfway_start, halfway_path, ART_PROVISIONED_END))
        payloads.append(halfway)
    else:
        require(halfway in app, "Application is missing its embedded pet-art-halfway.opj")
    image = output / f"OPAL-{version}-32MB-0x0.bin"
    command = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "merge_bin", "--format", "raw",
               "--flash_mode", "keep", "--flash_freq", "keep", "--flash_size", "keep", "-o", str(image)]
    expected_end = 0
    manifest = []
    for (kind, offset, source, fence), data in zip(files, payloads):
        require(expected_end <= offset < offset + len(data) <= fence, f"{kind} crosses a reserved range")
        expected_end = offset + len(data)
        command.extend((hex(offset), str(source)))
        manifest.append({"name": kind, "address": hex(offset), "bytes": len(data),
                         "sha256": sha256(data).hexdigest()})
    output.mkdir()
    subprocess.run(command, check=True)
    merged = image.read_bytes()
    require(len(merged) == expected_end and merged[APP1_START:APP1_START + 16] == b"\xff" * 16,
            "Factory image would install an unexpected OTA boot header")
    cursor = 0
    for (_, offset, _, _), data in zip(files, payloads):
        require(merged[cursor:offset] == b"\xff" * (offset - cursor) and
                merged[offset:offset + len(data)] == data, "Factory image segment verification failed")
        cursor = offset + len(data)
    report = {"version": version, "filename": image.name, "start": "0x0", "bytes": len(merged),
              "sha256": sha256(merged).hexdigest(), "expanded_pose_count": unpack_from("<H", art, 8)[0],
              "segments": manifest}
    (output / "factory-manifest.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Verified offline image {image.name}, {len(merged):,} bytes, no serial operations.")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("build", type=Path)
    cli.add_argument("assets", type=Path)
    cli.add_argument("output", type=Path)
    cli.add_argument("version")
    args = cli.parse_args()
    package(args.build.resolve(strict=True), args.assets.resolve(strict=True), args.output.resolve(), args.version)
