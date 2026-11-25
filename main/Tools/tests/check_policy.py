"""Run the production FREE-pin policy through the existing ESP-Clang/host JIT.

Tests ownership/card-insertion decisions, not physical GPIO timing or voltages.
No packages or toolchains are installed by this script.
"""
from __future__ import annotations

import argparse
import ctypes as C
import json
from pathlib import Path
import random
import re
import subprocess

import llvmlite.binding as llvm

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--clang", default="C:/Espressif/tools/esp-clang/esp-19.1.2_20250312/esp-clang/bin/clang.exe")
    parser.add_argument("--output", type=Path, default=ROOT / "build/tool-policy-check")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    ir_file = args.output / "policy.ll"
    subprocess.run([
        args.clang, "--target=riscv64-unknown-elf", "-march=rv64gc", "-mabi=lp64d",
        "-ffreestanding", "-nostdlibinc", "-S", "-emit-llvm", "-O1",
        "-fsanitize=undefined", str(ROOT / "main/Tools/opal_pin_policy.c"),
        "-o", str(ir_file),
    ], check=True)
    ir = ir_file.read_text(encoding="utf-8")
    ir = re.sub(r'^target (?:datalayout|triple) = .*$', '', ir, flags=re.M)
    ir = re.sub(r'"target-(?:cpu|features|abi)"="[^"]*"', '', ir)
    llvm.initialize_native_target()
    llvm.initialize_native_asmprinter()
    callbacks = []
    violations = []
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

    def bind(name, result, *signature):
        return C.CFUNCTYPE(result, *signature)(engine.get_function_address(name))

    valid = bind("opal_pin_valid", C.c_bool, C.c_uint)
    blocked = bind("opal_pin_blocked", C.c_bool, C.c_uint, C.c_bool)
    gpio = bind("opal_pin_can_gpio", C.c_bool, C.c_uint, C.c_bool, C.POINTER(C.c_uint8))
    i2c = bind("opal_pin_can_i2c", C.c_bool, C.c_uint, C.c_uint, C.c_bool, C.POINTER(C.c_uint8))
    checks = 0
    for pin in [0, *range(1, 10), 255, 65535, 0xFFFFFFFF]:
        assert valid(pin) == (1 <= pin <= 8)
        checks += 1
        for tf_in_use in (False, True):
            assert blocked(pin, tf_in_use) == (not 1 <= pin <= 8 or (tf_in_use and pin >= 6))
            assert not gpio(pin, tf_in_use, None)
            checks += 2

    # Exhaust ownership conflicts for each possible SDA/SCL pairing, both manual SD states.
    for tf_in_use in (False, True):
        for sda in range(10):
            for scl in range(10):
                for owner_a in range(6):
                    for owner_b in range(6):
                        owners = (C.c_uint8 * 8)()
                        if 1 <= sda <= 8:
                            owners[sda - 1] = owner_a
                        if 1 <= scl <= 8:
                            owners[scl - 1] = owner_b
                        expected = (1 <= sda <= 8 and 1 <= scl <= 8 and sda != scl
                                    and not (tf_in_use and (sda >= 6 or scl >= 6))
                                    and owners[sda - 1] in (0, 1)
                                    and owners[scl - 1] in (0, 1))
                        assert i2c(sda, scl, tf_in_use, owners) == expected, (sda, scl, tf_in_use, list(owners))
                        checks += 1

    randomizer = random.Random(0x0A1)
    for _ in range(2000):
        owners = (C.c_uint8 * 8)(*(randomizer.randrange(6) for _ in range(8)))
        for pin in range(1, 9):
            for tf_in_use in (False, True):
                expected = not (tf_in_use and pin >= 6) and owners[pin - 1] not in (1, 5)
                assert gpio(pin, tf_in_use, owners) == expected
                checks += 1

    # An explicitly started SD session reserves all three shared pins.
    owners = (C.c_uint8 * 8)(1, 1, 0, 0, 3, 4, 3, 2)
    assert gpio(5, True, owners)  # GPIO18 is explicitly independent of TF.
    assert i2c(1, 2, True, owners)
    for pin in (6, 7, 8):
        assert not gpio(pin, True, owners)
        assert not i2c(3, pin, True, owners)
    checks += 8
    assert not violations, violations
    report = {
        "status": "passed", "checks": checks,
        "production_source": "main/Tools/opal_pin_policy.c",
        "undefined_behavior_reports": violations,
        "limitations": "Host ownership policy only; physical hotplug and peripheral timing require hardware.",
    }
    (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
