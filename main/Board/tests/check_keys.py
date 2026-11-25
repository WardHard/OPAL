"""Run production GPIO key C through existing ESP-Clang/llvmlite; installs nothing.

Usage: E:/ComfyUI/python/python.exe main/Board/tests/check_keys.py
This checks event ordering and time boundaries, not real GPIO/PMIC timing.
"""
from __future__ import annotations

import argparse
import ctypes as C
import json
from pathlib import Path
import re
import subprocess

import llvmlite.binding as llvm

ROOT = Path(__file__).resolve().parents[3]


class Key(C.Structure):
    _fields_ = [("changed_us", C.c_int64), ("pressed_us", C.c_int64),
                ("click_deadline_us", C.c_int64), ("raw_down", C.c_bool),
                ("stable_down", C.c_bool), ("pending_click", C.c_bool),
                ("hold_sent", C.c_bool), ("press_in_counter", C.c_bool)]


CASES = {
    "bounce_and_debounce_boundary": [
        (0, 0, 0), (10000, 1, 0), (20000, 0, 0), (30000, 1, 0),
        (59999, 1, 0), (60000, 1, 0), (80000, 0, 0), (109999, 0, 0),
        (110000, 0, 0), (430000, 0, 0), (430001, 0, 1), (500000, 0, 0)],
    "double_without_delayed_single": [
        (10000, 1, 0), (40000, 1, 0), (80000, 0, 0), (110000, 0, 0),
        (160000, 1, 0), (190000, 1, 0), (240000, 0, 0), (270000, 0, 2),
        (900000, 0, 0)],
    "hold_exact_threshold_while_down_and_once": [
        (10000, 1, 0), (40000, 1, 0), (2009999, 1, 0), (2010000, 1, 3),
        (2120000, 1, 0), (2170000, 0, 0), (2200000, 0, 0), (3000000, 0, 0)],
    "release_at_threshold_with_late_poll": [
        (10000, 1, 0), (40000, 1, 0), (2010000, 0, 0), (2040000, 0, 3), (5000000, 0, 0)],
    "one_microsecond_under_hold_threshold": [
        (10000, 1, 0), (40000, 1, 0), (2009999, 0, 0), (2039999, 0, 0),
        (2360000, 0, 1)],
    "second_press_hold_cancels_pending_single": [
        (10000, 1, 0), (40000, 1, 0), (80000, 0, 0), (110000, 0, 0),
        (200000, 1, 0), (230000, 1, 0), (500000, 1, 0), (2199999, 1, 0),
        (2200000, 1, 3), (2220000, 0, 0), (2250000, 0, 0), (2900000, 0, 0)],
    "counter_short_releases_never_combine": [
        (10000, 1, 0, True), (40000, 1, 0, True), (80000, 0, 0, True), (110000, 0, 1, True),
        (155000, 1, 0, True), (185000, 1, 0, True), (230000, 0, 0, True), (260000, 0, 1, True),
        (1500000, 0, 0, True)],
    "counter_hold_never_increments_or_repeats": [
        (10000, 1, 0, True), (40000, 1, 0, True), (2009999, 1, 0, True),
        (2010000, 1, 3, True), (2100000, 1, 0, False), (2190000, 0, 0, False),
        (2220000, 0, 0, False), (2700000, 0, 0, False)],
    "counter_mode_change_discards_cross_page_presses": [
        (10000, 1, 0, True), (40000, 1, 0, True), (80000, 0, 0, False), (110000, 0, 0, False),
        (155000, 1, 0, False), (185000, 1, 0, False), (230000, 0, 0, True), (260000, 0, 0, True)],
}


def check(clang: str, output: Path) -> dict:
    bridge = output / "keys_bridge.c"
    bridge.write_text('#include "opal_keys.c"\n'
                      'unsigned check_state_size(void) { return sizeof(opal_key_state_t); }\n',
                      encoding="ascii")
    ir_file = output / "keys.ll"
    subprocess.run([
        clang, "--target=riscv64-unknown-elf", "-march=rv64gc", "-mabi=lp64d",
        "-ffreestanding", "-nostdlibinc", "-S", "-emit-llvm", "-O1",
        "-fsanitize=undefined", "-I", str(ROOT / "main/Board"),
        str(bridge), "-o", str(ir_file)], check=True)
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
    size = C.CFUNCTYPE(C.c_uint)(engine.get_function_address("check_state_size"))
    assert size() == C.sizeof(Key), "Host state ABI mismatch"
    update = C.CFUNCTYPE(C.c_int, C.POINTER(Key), C.c_bool, C.c_int64, C.c_bool)(
        engine.get_function_address("opal_key_update"))
    checks = 0
    results = {}
    for name, sequence in CASES.items():
        state = Key()
        for now, down, expected, *mode in sequence:
            counter = bool(mode and mode[0])
            got = update(C.byref(state), down, now, counter)
            assert got == expected, (name, now, down, counter, got, expected)
            checks += 1
        results[name] = {"checks": len(sequence), "status": "passed"}
    assert not violations, violations
    return {"status": "passed", "source": "main/Board/opal_keys.c",
            "checks": checks, "cases": results, "ubsan_events": violations,
            "limits": "Host C event logic only; hardware GPIO and PMIC unverified"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--clang", default="C:/Espressif/tools/esp-clang/esp-19.1.2_20250312/esp-clang/bin/clang.exe")
    parser.add_argument("--output", type=Path, default=ROOT / "build/board-check")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    try:
        report = check(args.clang, args.output)
    except Exception as error:
        (args.output / "report.json").write_text(
            json.dumps({"status": "failed", "error": str(error)}, indent=2), encoding="utf-8")
        raise
    (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Production GPIO key C: {report['checks']} checks passed; UBSAN 0")
    print(args.output / "report.json")


if __name__ == "__main__":
    main()
