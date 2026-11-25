"""Run the production AXP2101 output sequences against a fake register bus."""
from __future__ import annotations

import ctypes as C
import re
import subprocess
from pathlib import Path

import llvmlite.binding as llvm

BOARD = Path(__file__).resolve().parents[1]
OUT = BOARD.parents[1] / "build" / "power-driver-check"
CLANG = "C:/Espressif/tools/esp-clang/esp-19.1.2_20250312/esp-clang/bin/clang.exe"


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "esp_err.h").write_text(
        "#pragma once\ntypedef int esp_err_t;\n"
        "enum { ESP_OK=0, ESP_FAIL=-1, ESP_ERR_INVALID_ARG=0x102, ESP_ERR_INVALID_STATE=0x103, "
        "ESP_ERR_NOT_SUPPORTED=0x106, ESP_ERR_TIMEOUT=0x107, ESP_ERR_INVALID_RESPONSE=0x108 };\n",
        encoding="ascii",
    )
    (OUT / "esp_log.h").write_text(
        "#define ESP_LOGI(tag, ...) (void)(tag)\n#define ESP_LOGE(tag, ...) (void)(tag)\n", encoding="ascii",
    )
    bridge = OUT / "bridge.c"
    bridge.write_text('#include "opal_board_power.c"\n#include "tests/power_cases.c"\n', encoding="ascii")
    ir_path = OUT / "power.ll"
    subprocess.run([
        CLANG, "--target=riscv64-unknown-elf", "-march=rv64gc", "-mabi=lp64d",
        "-ffreestanding", "-nostdlibinc", "-S", "-emit-llvm", "-O1", "-fsanitize=undefined",
        "-I", str(OUT), "-I", str(BOARD), str(bridge), "-o", str(ir_path),
    ], check=True)
    ir = ir_path.read_text(encoding="utf-8")
    ir = re.sub(r'^target (?:datalayout|triple) = .*$', '', ir, flags=re.M)
    ir = re.sub(r'"target-(?:cpu|features|abi)"="[^"]*"', '', ir)

    llvm.initialize_native_target()
    llvm.initialize_native_asmprinter()
    callbacks, violations = [], []
    for name in sorted(set(re.findall(r'@(__ubsan_handle_\w+)', ir))):
        def violation(_data, name=name):
            violations.append(name)
        callback = C.CFUNCTYPE(None, C.c_void_p)(violation)
        callbacks.append(callback)
        llvm.add_symbol(name, C.cast(callback, C.c_void_p).value)
    machine = llvm.Target.from_default_triple().create_target_machine()
    module = llvm.parse_assembly(ir)
    module.triple = llvm.get_default_triple()
    module.data_layout = str(machine.target_data)
    module.verify()
    engine = llvm.create_mcjit_compiler(module, machine)
    engine.finalize_object()
    failed_line = C.CFUNCTYPE(C.c_int)(engine.get_function_address("run_power_cases"))()
    assert not failed_line, f"AXP2101 programmable-output check failed at power_cases.c:{failed_line}"
    assert not violations, violations
    print("PASS: boot interlock, register masks and readback, voltage codes, channel independence, and failed-write recovery")


if __name__ == "__main__":
    main()
