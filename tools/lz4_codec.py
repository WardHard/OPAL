"""Offline LZ4 HC adapter; never downloads or installs tools.

Uses an existing python-lz4 package when available. Otherwise, uses an existing
ESP-Clang and llvmlite to JIT the vendored official LZ4 source on the host. That
fallback is for asset preparation only, never part of the ESP32 firmware.
"""
from __future__ import annotations

import ctypes as C
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]


class Lz4Codec:
    def __init__(self, clang: str | None = None, workdir: Path | None = None):
        self.engine = None
        if importlib.util.find_spec("lz4"):
            import lz4.block
            self.module = lz4.block
            self.backend = "existing python-lz4"
            return
        self.module = None
        try:
            import llvmlite.binding as llvm
        except ImportError as error:
            raise RuntimeError("Use an existing Python with lz4, or llvmlite plus ESP-Clang. No packages are installed automatically.") from error
        compiler = clang or shutil.which("clang")
        if not compiler:
            candidates = sorted(Path("C:/Espressif/tools/esp-clang").glob("esp-19*/esp-clang/bin/clang.exe"))
            if candidates:
                compiler = str(candidates[-1])
        if not compiler:
            raise RuntimeError("Pass --clang with an existing ESP-Clang executable.")
        workdir = workdir or ROOT / "build/asset-codec"
        workdir.mkdir(parents=True, exist_ok=True)
        (workdir / "string.h").write_text(
            "void *memcpy(void*,const void*,__SIZE_TYPE__);\n"
            "void *memmove(void*,const void*,__SIZE_TYPE__);\n"
            "void *memset(void*,int,__SIZE_TYPE__);\n", encoding="ascii")
        bridge = workdir / "bridge.c"
        bridge.write_text('#include "string.h"\n#include "lz4.c"\n#include "lz4hc.c"\n', encoding="ascii")
        ir_path = workdir / "lz4.ll"
        subprocess.run([
            compiler, "--target=riscv64-unknown-elf", "-march=rv64gc", "-mabi=lp64d",
            "-ffreestanding", "-nostdlibinc", "-S", "-emit-llvm", "-O2", "-DNDEBUG",
            "-DLZ4_FREESTANDING=1", "-DLZ4_memcpy=memcpy", "-DLZ4_memmove=memmove",
            "-DLZ4_memset=memset", "-DLZ4_FORCE_MEMORY_ACCESS=0", "-I", str(workdir),
            "-I", str(ROOT / "components/opal_lz4"), str(bridge), "-o", str(ir_path),
        ], check=True)
        ir = ir_path.read_text(encoding="utf-8")
        ir = re.sub(r'^target (?:datalayout|triple) = .*$', '', ir, flags=re.M)
        ir = re.sub(r'"target-(?:cpu|features|abi)"="[^"]*"', '', ir)
        llvm.initialize_native_target()
        llvm.initialize_native_asmprinter()
        self.crt = C.CDLL("ucrtbase" if os.name == "nt" else None)
        for name in ("memcpy", "memmove", "memset", "malloc", "calloc", "free"):
            llvm.add_symbol(name, C.cast(getattr(self.crt, name), C.c_void_p).value)
        machine = llvm.Target.from_default_triple().create_target_machine()
        module = llvm.parse_assembly(ir)
        module.triple = llvm.get_default_triple()
        module.data_layout = str(machine.target_data)
        module.verify()
        self.engine = llvm.create_mcjit_compiler(module, machine)
        self.engine.finalize_object()
        self._compress = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_void_p, C.c_int, C.c_int, C.c_int)(
            self.engine.get_function_address("LZ4_compress_HC"))
        self._decode = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_void_p, C.c_int, C.c_int)(
            self.engine.get_function_address("LZ4_decompress_safe"))
        self.backend = "vendored LZ4 v1.10.0 HC via existing ESP-Clang/llvmlite host JIT"

    def compress(self, raw: bytes) -> bytes:
        if self.module:
            return self.module.compress(raw, mode="high_compression", compression=12, store_size=False)
        source = C.create_string_buffer(raw)
        target = C.create_string_buffer(len(raw) + len(raw) // 255 + 16)
        count = self._compress(source, target, len(raw), len(target), 12)
        if count <= 0:
            raise ValueError("LZ4 HC compression failed")
        return target.raw[:count]

    def decompress(self, data: bytes, expected: int) -> bytes:
        if self.module:
            raw = self.module.decompress(data, uncompressed_size=expected)
        else:
            source = C.create_string_buffer(data)
            target = C.create_string_buffer(expected)
            count = self._decode(source, target, len(data), expected)
            if count != expected:
                raise ValueError("LZ4 block did not produce its exact expected length")
            raw = target.raw
        if len(raw) != expected:
            raise ValueError("LZ4 output size mismatch")
        return raw
