"""Execute the production animation parser/LZ4 decoder on an existing host JIT.

Requires an already installed ESP-Clang and Python with llvmlite; installs nothing.
This checks pixels, bounds and pacing arithmetic, not ESP32 throughput or hardware.
"""
from __future__ import annotations

import argparse
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import random
import re
import struct
import subprocess

import llvmlite.binding as llvm

ROOT = Path(__file__).resolve().parents[1]
GUARD = 128


class Animation(C.Structure):
    _fields_ = [("data", C.c_void_p), ("size", C.c_size_t),
                ("width", C.c_uint16), ("height", C.c_uint16), ("strip_rows", C.c_uint16),
                ("version", C.c_uint16),
                ("frame_count", C.c_uint32), ("fps_num", C.c_uint32), ("fps_den", C.c_uint32)]


class Frame(C.Structure):
    _fields_ = [("cursor", C.c_void_p), ("end", C.c_void_p), ("y", C.c_uint16)]


class Strip(C.Structure):
    _fields_ = [("data", C.c_void_p), ("size", C.c_uint32),
                ("y", C.c_uint16), ("rows", C.c_uint16), ("raw", C.c_bool)]


class GuardedOutput:
    def __init__(self, capacity):
        self.capacity = capacity
        self.storage = C.create_string_buffer(capacity + 2 * GUARD)
        self.base = C.addressof(self.storage)
        self.address = self.base + GUARD
        self.reset()

    def reset(self):
        C.memset(self.base, 0xA5, self.capacity + 2 * GUARD)

    def check(self):
        assert C.string_at(self.base, GUARD) == b"\xA5" * GUARD, "output underflow"
        assert C.string_at(self.address + self.capacity, GUARD) == b"\xA5" * GUARD, "output overflow"


class Production:
    def __init__(self, clang, output):
        output.mkdir(parents=True, exist_ok=True)
        (output / "string.h").write_text(
            "void *memcpy(void*,const void*,__SIZE_TYPE__);\n"
            "void *memmove(void*,const void*,__SIZE_TYPE__);\n"
            "void *memset(void*,int,__SIZE_TYPE__);\n"
            "int memcmp(const void*,const void*,__SIZE_TYPE__);\n", encoding="ascii")
        bridge = output / "bridge.c"
        bridge.write_text(
            '#include "string.h"\n#include "lz4.c"\n#include "opal_animation.c"\n'
            'size_t check_sizeof_animation(void) { return sizeof(opal_animation_t); }\n'
            'size_t check_sizeof_frame(void) { return sizeof(opal_frame_t); }\n'
            'size_t check_sizeof_strip(void) { return sizeof(opal_strip_t); }\n', encoding="ascii")
        ir_file = output / "animation.ll"
        subprocess.run([
            clang, "--target=riscv64-unknown-elf", "-march=rv64gc", "-mabi=lp64d",
            "-ffreestanding", "-nostdlibinc", "-S", "-emit-llvm", "-O1", "-DNDEBUG",
            "-fsanitize=undefined", "-DLZ4_FREESTANDING=1", "-DLZ4_memcpy=memcpy",
            "-DLZ4_memmove=memmove", "-DLZ4_memset=memset", "-DLZ4_FORCE_MEMORY_ACCESS=0",
            "-I", str(output), "-I", str(ROOT / "components/opal_lz4"),
            "-I", str(ROOT / "main/App"), "-I", str(ROOT / "main/assets"),
            str(bridge), "-o", str(ir_file)], check=True)
        ir = ir_file.read_text(encoding="utf-8")
        ir = re.sub(r'^target (?:datalayout|triple) = .*$', '', ir, flags=re.M)
        ir = re.sub(r'"target-(?:cpu|features|abi)"="[^"]*"', '', ir)
        llvm.initialize_native_target()
        llvm.initialize_native_asmprinter()
        self.crt = C.CDLL("ucrtbase" if os.name == "nt" else None)
        for name in ("memcpy", "memmove", "memset", "memcmp"):
            llvm.add_symbol(name, C.cast(getattr(self.crt, name), C.c_void_p).value)
        self.violations = []
        self.callbacks = []
        for name in sorted(set(re.findall(r'@(__ubsan_handle_\w+)', ir))):
            def violation(_data, name=name):
                self.violations.append(name)
            callback = C.CFUNCTYPE(None, C.c_void_p)(violation)
            self.callbacks.append(callback)
            llvm.add_symbol(name, C.cast(callback, C.c_void_p).value)
        machine = llvm.Target.from_default_triple().create_target_machine()
        module = llvm.parse_assembly(ir)
        module.triple = llvm.get_default_triple()
        module.data_layout = str(machine.target_data)
        module.verify()
        self.engine = llvm.create_mcjit_compiler(module, machine)
        self.engine.finalize_object()
        def bind(name, result, *args):
            return C.CFUNCTYPE(result, *args)(self.engine.get_function_address(name))
        self.open = bind("opal_animation_open", C.c_bool, C.POINTER(Animation), C.c_void_p, C.c_size_t)
        self.frame = bind("opal_animation_frame", C.c_bool, C.POINTER(Animation), C.c_uint32, C.POINTER(Frame))
        self.strip = bind("opal_animation_strip", C.c_bool, C.POINTER(Animation), C.POINTER(Frame), C.POINTER(Strip))
        self.decode = bind("opal_animation_decode", C.c_bool, C.POINTER(Animation), C.POINTER(Strip), C.c_void_p, C.c_size_t)
        self.deadline = bind("opal_animation_deadline", C.c_uint64, C.POINTER(Animation), C.c_uint64)
        self.fade = bind("opal_animation_fade_level", C.c_uint8, C.c_uint64, C.c_uint64, C.c_uint8)
        self.next = bind("opal_animation_next", C.c_uint64, C.POINTER(Animation), C.c_uint64, C.c_uint64)
        for name, kind in (("animation", Animation), ("frame", Frame), ("strip", Strip)):
            assert bind("check_sizeof_" + name, C.c_size_t)() == C.sizeof(kind), "Host ABI mismatch"

    def healthy(self):
        assert not self.violations, f"Undefined behavior: {self.violations[:5]}"


def opened(api, blob):
    storage = C.create_string_buffer(bytes(blob))
    animation = Animation()
    valid = api.open(C.byref(animation), C.addressof(storage), len(blob))
    api.healthy()
    return valid, animation, storage


def decode_frame(api, animation, index, capacity_check=False):
    frame, strip = Frame(), Strip()
    assert api.frame(C.byref(animation), index, C.byref(frame))
    result = bytearray()
    count = 0
    while frame.y < animation.height:
        if not api.strip(C.byref(animation), C.byref(frame), C.byref(strip)):
            return None, count
        length = animation.width * strip.rows * 2
        output = GuardedOutput(length)
        if capacity_check:
            assert not api.decode(C.byref(animation), C.byref(strip), output.address, length - 1)
            output.check()
            assert C.string_at(output.address, length) == b"\xA5" * length
        valid = api.decode(C.byref(animation), C.byref(strip), output.address, length)
        output.check()
        api.healthy()
        if not valid:
            return None, count
        result.extend(C.string_at(output.address, length))
        count += 1
    assert frame.cursor == frame.end
    return bytes(result), count


def malformed_checks(api, original):
    tests = {}
    def invalid(name, blob):
        accepted, _, _keepalive = opened(api, blob)
        assert not accepted, f"Malformed pack accepted: {name}"
        tests[name] = "rejected"
    def altered(offset, value, fmt="<I"):
        data = bytearray(original)
        struct.pack_into(fmt, data, offset, value)
        return data
    first_offset, first_size = struct.unpack_from("<II", original, 24)
    for length in (0, 1, 23, 24, first_offset - 1, len(original) - 1):
        invalid(f"truncate_{length}", original[:length])
    for name, offset, value, fmt in (
        ("zero_frame_offset", 24, 0, "<I"), ("frame_offset_overflow", 24, 0xFFFFFFFF, "<I"),
        ("frame_length_overflow", 28, 0xFFFFFFFF, "<I"), ("zero_frame_length", 28, 0, "<I"),
        ("zero_strip_length", first_offset, 0, "<I"),
        ("strip_length_overflow", first_offset, 0x7FFFFFFF, "<I"),
        ("wrong_raw_length", first_offset, 0x80000001, "<I"),
        ("zero_strip_rows", 10, 0, "<H"), ("odd_strip_rows", 10, 45, "<H"),
        ("frame_count_overflow", 12, 0xFFFFFFFF, "<I"),
        ("zero_fps", 16, 0, "<I"), ("zero_denominator", 20, 0, "<I"),
    ):
        invalid(name, altered(offset, value, fmt))
    # This is structurally valid but contains a truncated LZ4 token, not a full stripe.
    tiny = struct.pack("<4sHHHHIII", b"OPAL", 3, 460, 46, 46, 1, 30, 1)
    tiny += struct.pack("<II", 32, 5) + struct.pack("<I", 1) + b"\xFF"
    accepted, animation, keepalive = opened(api, tiny)
    assert accepted
    raw, _ = decode_frame(api, animation, 0)
    assert raw is None
    tests["truncated_lz4_token"] = "decode rejected"
    # Valid raw fallback must work, despite this asset using only compressed blocks.
    pixels = bytes(range(8))
    tiny = struct.pack("<4sHHHHIII", b"OPAL", 3, 2, 2, 2, 1, 30, 1)
    tiny += struct.pack("<II", 32, 12) + struct.pack("<I", 0x80000008) + pixels
    accepted, animation, keepalive = opened(api, tiny)
    assert accepted and decode_frame(api, animation, 0, True)[0] == pixels
    tests["raw_fallback"] = "exact pixels"

    # Three tiny v4 frames. The second and third both refer directly to frame one's literal.
    tiny = bytearray(struct.pack("<4sHHHHIII", b"OPAL", 4, 2, 2, 2, 3, 30, 1))
    tiny += struct.pack("<IIIIII", 48, 12, 60, 4, 64, 4)
    tiny += struct.pack("<I", 0x80000008) + pixels + struct.pack("<II", 0x40000030, 0x40000030)
    accepted, animation, keepalive = opened(api, tiny)
    assert accepted and decode_frame(api, animation, 2, True)[0] == pixels
    tests["raw_reference"] = "exact pixels from frame selected out of order"
    for name, value in (
        ("reference_to_index", 0x40000018), ("reference_to_self", 0x40000040),
        ("reference_past_resource", 0x7FFFFFFF), ("reference_to_reference", 0x4000003C),
        ("reference_and_raw_flags", 0xC0000030),
    ):
        broken = bytearray(tiny)
        struct.pack_into("<I", broken, 64, value)
        invalid(name, broken)
    return tests


def mutation_checks(api, original, iterations):
    rng = random.Random(0x4F50414C)
    accepted = rejected = decode_rejected = 0
    count = struct.unpack_from("<I", original, 12)[0]
    for i in range(iterations):
        data = bytearray(original)
        frame_index = rng.randrange(count)
        offset, size = struct.unpack_from("<II", data, 24 + frame_index * 8)
        if i % 4 == 0:
            choices = list(range(24 + count * 8))
        else:
            choices = range(offset, offset + size)
        for _ in range(1 + i % 5):
            position = rng.choice(choices)
            data[position] ^= 1 << rng.randrange(8)
        valid, animation, keepalive = opened(api, data)
        if not valid:
            rejected += 1
            continue
        accepted += 1
        raw, _ = decode_frame(api, animation, min(frame_index, animation.frame_count - 1))
        if raw is None:
            decode_rejected += 1
        api.healthy()
    return {"iterations": iterations, "structurally_rejected": rejected,
            "structurally_accepted": accepted, "decode_rejected": decode_rejected,
            "note": "Some valid bit mutations reach the decoder; startup separately checks payload CRCs."}


def timeline_checks(api, animation):
    checks = 0
    for peak in (0, 1, 159, 255):
        for duration in (1, 16667, 250000, 10000000):
            assert api.fade(0, duration, peak) == peak
            assert api.fade(duration, duration, peak) == 0
            assert api.fade(duration + 100000, duration, peak) == 0
            levels = [api.fade(duration * i // 1000, duration, peak) for i in range(1001)]
            assert all(0 <= value <= peak for value in levels)
            assert all(a >= b for a, b in zip(levels, levels[1:])), "Fade must be monotone"
            checks += len(levels) + 3
    assert api.fade(0, 0, 159) == 0
    unit = animation.fps_den * 1000000
    for frame in list(range(2000)) + [1000000, 1000000000]:
        assert api.deadline(C.byref(animation), frame) == frame * unit // animation.fps_num
        checks += 1
    cases = [(0, 0, 1), (0, 33332, 1), (0, 33333, 1), (0, 33334, 1),
             (0, 66666, 1), (0, 66667, 2), (58, 1999999, 59),
             (59, 2000000, 60), (59, 2150000, 60), (59, 10150000, 300),
             (300, 10150000, 304)]
    if (animation.fps_num, animation.fps_den, animation.frame_count) == (30, 1, 60):
        for previous, elapsed, expected in cases:
            assert api.next(C.byref(animation), previous, elapsed) == expected
            checks += 1
    rng = random.Random(20261108)
    previous = elapsed = 0
    for _ in range(10000):
        elapsed += rng.randrange(1, 250000) if rng.random() < .96 else rng.randrange(2000000, 12000000)
        nxt = api.next(C.byref(animation), previous, elapsed)
        due = elapsed * animation.fps_num // unit
        assert nxt > previous
        if nxt // animation.frame_count > previous // animation.frame_count:
            assert nxt % animation.frame_count == 0, "Skipped opening frame at loop boundary"
            assert due - nxt < animation.frame_count or nxt == previous + 1
        else:
            assert nxt == max(previous + 1, due), "Backlog was queued"
        previous = nxt
        checks += 1
    api.healthy()
    return checks


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--clang", default="C:/Espressif/tools/esp-clang/esp-19.1.2_20250312/esp-clang/bin/clang.exe")
    parser.add_argument("--pack", type=Path, default=ROOT / "main/assets/boot.opal")
    parser.add_argument("--reference", type=Path, default=ROOT / "tools/testdata/boot_reference_hashes.json")
    parser.add_argument("--output", type=Path, default=ROOT / "build/animation-check")
    parser.add_argument("--mutations", type=int, default=256)
    args = parser.parse_args()
    api = Production(args.clang, args.output)
    original = args.pack.read_bytes()
    valid, animation, keepalive = opened(api, original)
    assert valid, "Production parser rejected animation"
    baseline = json.loads(args.reference.read_text(encoding="utf-8"))
    assert len(baseline["frame_sha256"]) == animation.frame_count
    strips = 0
    for index, expected in enumerate(baseline["frame_sha256"]):
        pixels, count = decode_frame(api, animation, index, True)
        assert pixels is not None
        native = bytearray(len(pixels))
        native[0::2], native[1::2] = pixels[1::2], pixels[0::2]
        assert hashlib.sha256(native).hexdigest() == expected, f"Changed pixels in frame {index}"
        strips += count
    invalid = malformed_checks(api, original)
    mutations = mutation_checks(api, original, args.mutations)
    timeline = timeline_checks(api, animation)
    result = {"production_sources": ["main/App/opal_animation.c", "components/opal_lz4/lz4.c"],
              "method": "Existing ESP-Clang LP64 LLVM IR retargeted to native llvmlite JIT, UBSAN",
              "limitation": "Host logic/canary checks, not ESP32 performance, DMA or physical display validation",
              "pack_sha256": hashlib.sha256(original).hexdigest(),
              "pack_version": animation.version,
              "reference_pack_sha256": baseline["source_pack_sha256"],
              "exact_frames": animation.frame_count, "stripes": strips,
              "capacity_rejections": strips, "malformed": invalid, "mutations": mutations,
              "timeline_checks": timeline, "undefined_behavior_reports": api.violations,
              "status": "passed"}
    (args.output / "report.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
