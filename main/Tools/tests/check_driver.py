"""Fault-inject IDF API results while executing production opal_tools.c on host JIT."""
from __future__ import annotations

import ctypes as C
import json
import os
from pathlib import Path
import re
import subprocess

import llvmlite.binding as llvm

ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / "build/tool-driver-check"
CLANG = "C:/Espressif/tools/esp-clang/esp-19.1.2_20250312/esp-clang/bin/clang.exe"

MOCK_HEADER = r"""
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
typedef int esp_err_t;
enum { ESP_OK = 0, ESP_FAIL = -1, ESP_ERR_INVALID_ARG = 0x102,
       ESP_ERR_INVALID_STATE = 0x103, ESP_ERR_NOT_FOUND = 0x105, ESP_ERR_TIMEOUT = 0x107, ESP_ERR_INVALID_RESPONSE = 0x108 };
const char *esp_err_to_name(esp_err_t);
typedef int gpio_num_t;
enum { GPIO_FLOATING, GPIO_MODE_INPUT, GPIO_MODE_OUTPUT, GPIO_MODE_INPUT_OUTPUT, GPIO_PULLUP_ONLY };
esp_err_t gpio_reset_pin(gpio_num_t);
esp_err_t gpio_set_pull_mode(gpio_num_t,int);
esp_err_t gpio_set_direction(gpio_num_t,int);
esp_err_t gpio_set_level(gpio_num_t,int);
int gpio_get_level(gpio_num_t);
typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
enum { I2C_NUM_1=1, I2C_CLK_SRC_DEFAULT=1, I2C_ADDR_BIT_LEN_7=0 };
typedef struct { int i2c_port,sda_io_num,scl_io_num,clk_source; unsigned glitch_ignore_cnt;
    struct { unsigned enable_internal_pullup:1; } flags; } i2c_master_bus_config_t;
typedef struct { int dev_addr_length; uint16_t device_address; uint32_t scl_speed_hz; } i2c_device_config_t;
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t*,i2c_master_bus_handle_t*);
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t);
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t);
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t,const i2c_device_config_t*,i2c_master_dev_handle_t*);
esp_err_t i2c_master_probe(i2c_master_bus_handle_t,uint16_t,int);
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t,const uint8_t*,size_t,uint8_t*,size_t,int);
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t,const uint8_t*,size_t,int);
typedef int ledc_timer_bit_t;
enum { LEDC_LOW_SPEED_MODE=0, LEDC_CHANNEL_1=1, LEDC_TIMER_1=1, LEDC_USE_APB_CLK=1 };
typedef struct { int speed_mode,duty_resolution,timer_num; uint32_t freq_hz; int clk_cfg; } ledc_timer_config_t;
typedef struct { int gpio_num,speed_mode,channel,timer_sel; uint32_t duty; int hpoint; } ledc_channel_config_t;
esp_err_t ledc_stop(int,int,int);
unsigned ledc_find_suitable_duty_resolution(uint32_t,uint32_t);
esp_err_t ledc_timer_config(const ledc_timer_config_t*);
esp_err_t ledc_channel_config(const ledc_channel_config_t*);
uint32_t ledc_get_freq(int,int);
typedef void *QueueHandle_t;
typedef struct { int type; } uart_event_t;
typedef struct { int baud_rate, data_bits, parity, stop_bits, flow_ctrl, source_clk; } uart_config_t;
enum { UART_NUM_1=1, UART_DATA_8_BITS, UART_PARITY_DISABLE, UART_STOP_BITS_1,
       UART_HW_FLOWCTRL_DISABLE, UART_SCLK_DEFAULT, UART_PIN_NO_CHANGE=-1 };
enum { UART_FIFO_OVF, UART_BUFFER_FULL, UART_FRAME_ERR, UART_PARITY_ERR, pdTRUE=1 };
bool uart_is_driver_installed(int);
esp_err_t uart_driver_install(int,int,int,int,QueueHandle_t*,int);
esp_err_t uart_driver_delete(int);
esp_err_t uart_param_config(int,const uart_config_t*);
esp_err_t uart_get_baudrate(int,uint32_t*);
esp_err_t uart_set_pin(int,int,int,int,int);
int uart_read_bytes(int,void*,uint32_t,int);
int uart_tx_chars(int,const char*,uint32_t);
int xQueueReceive(QueueHandle_t,uart_event_t*,int);
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
"""


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "driver").mkdir(exist_ok=True)
    (OUT / "freertos").mkdir(exist_ok=True)
    (OUT / "sdkconfig.h").write_text("#pragma once\n", encoding="ascii")
    (OUT / "mock_api.h").write_text(MOCK_HEADER + "\n" + "\n".join(
        f"#define GPIO_NUM_{i} {i}" for i in range(49)), encoding="ascii")
    for name in ("esp_err.h", "esp_log.h", "driver/gpio.h", "driver/i2c_master.h", "driver/ledc.h",
                 "driver/uart.h", "freertos/queue.h"):
        (OUT / name).write_text('#include "mock_api.h"\n', encoding="ascii")
    (OUT / "string.h").write_text("void *memset(void*,int,__SIZE_TYPE__);\n"
                                  "void *memcpy(void*,const void*,__SIZE_TYPE__);\n", encoding="ascii")
    bridge = OUT / "bridge.c"
    bridge.write_text('#include "opal_tools.c"\n#include "opal_pin_policy.c"\n'
                      '#define state uart_state\n#include "opal_uart.c"\n#undef state\n'
                      f'#include "{(ROOT / "main/Tools/tests/driver_cases.c").as_posix()}"\n', encoding="ascii")
    ir_path = OUT / "driver.ll"
    subprocess.run([
        CLANG, "--target=riscv64-unknown-elf", "-march=rv64gc", "-mabi=lp64d",
        "-ffreestanding", "-nostdlibinc", "-S", "-emit-llvm", "-O1", "-fsanitize=undefined",
        "-I", str(OUT), "-I", str(ROOT / "main/Tools"), "-I", str(ROOT / "main"),
        str(bridge), "-o", str(ir_path),
    ], check=True)
    ir = ir_path.read_text(encoding="utf-8")
    ir = re.sub(r'^target (?:datalayout|triple) = .*$', '', ir, flags=re.M)
    ir = re.sub(r'"target-(?:cpu|features|abi)"="[^"]*"', '', ir)
    llvm.initialize_native_target()
    llvm.initialize_native_asmprinter()
    crt = C.CDLL("ucrtbase" if os.name == "nt" else None)
    for name in ("memcpy", "memset", "memmove"):
        llvm.add_symbol(name, C.cast(getattr(crt, name), C.c_void_p).value)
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
    run = C.CFUNCTYPE(C.c_int)(engine.get_function_address("run_tools_cases"))
    failed_line = run()
    assert not failed_line, f"Production driver fault-injection failed at driver_cases.c:{failed_line}"
    assert not violations, violations
    report = {
        "status": "passed", "production_source": "main/Tools/opal_tools.c",
        "cases": ["remove-device failure", "delete-bus failure", "quarantine and retry",
                  "all I2C pads detached on failure", "manual SD ownership of FREE6..8, preserve FREE5",
                  "one-address-per-poll scan", "scan NACK versus timeout", "GPIO ownership conflict",
                  "raw and debounced insertion keep PWM active", "failed detach retains PWM ownership", "100 percent PWM DC",
                  "dedicated PWM release preserves unrelated pin ownership and is idempotent",
                  "UART two-pin ownership", "UART history roll-over", "UART partial TX and close cancellation",
                  "UART setup rollback and quarantined teardown retry"],
        "undefined_behavior_reports": violations,
        "limitation": "Mocked IDF API results; not physical hotplug, GPIO waveforms or I2C timing.",
    }
    (OUT / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
