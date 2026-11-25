# OPAL V0.1

ESP32-S3R8 + 32 MB Flash、460×460 QSPI AMOLED 便携触屏调试工具。

上电播放原雷姆开屏，随后进入蓝调主页。工具台提供外部 I²C 扫描和单字节寄存器读写、GPIO 输入与电平输出、单通道 PWM。写寄存器和应用输出需在设备上确认。设备页查看电量、RTC 和板载器件，设置页可调亮度、切换音效和重播开屏。

点主页的雷姆立绘进入待机看板。亮屏时，离线循环网络每约 33 毫秒输出眼神、头部、发梢、眼睑和笑容，可在同一帧叠加。点按、连点、长按、慢滑、快划和画圈进入互动动作，眼睛先跟手，随后转头，发梢滞后并回弹。雷姆的首页与 320×320 姿势从同一张主图制作。字符级模型在 Core 0 生成触摸情境短句，以气泡显示。交互总数存入本机设置。[宠物和烧录说明](docs/OPAL-Pet.md)。

点看板右上角「3D 照片」进入独立模式，BMI270 跟踪设备左右及前后倾斜并选取 49 个拍摄视角，范围各 ±9°。初次进入时保持静止以捕捉中立姿态，可点「居中」重新采样。传感器暂不可用时显示正视图。

第一颗 WS2812 以蓝色双拍显示心跳，节奏随模型的活动和回复变化。第二颗继续报告应用状态。工具页支持 GPIO 取样、确认输出、单通道 PWM 和 I²C，外部工具共享引脚按实际用途占用。

「设备 → 运行诊断」可查看宠物待机帧率、单帧绘制时间、最大连续 PSRAM、绘制失败次数和屏幕超时。「设备 → 板载器件 → BMI270」显示实时三轴加速度，在接近静止时另外显示俯仰和横滚。打开 IMU 仪表或 3D 照片时按需启用传感器。

设置中提供蜂鸣器试听、音量、音调、心跳亮度和按键指南。亮度设置限制心跳灯峰值。自动息屏默认关闭，可选择 30、60、120 秒，仅在主页或雷姆待机且无占用引脚时生效。按键与触摸可唤醒屏幕。声光和息屏设置使用延迟合并写入 NVS。

插卡后从「设置 → TF 卡通讯」手动开启。SDMMC 完成握手后显示容量和 FAT 根目录条目数（只读）。通讯开启期间使用 FREE6～8（GPIO17/16/15），关闭后释放。GPIO46 读值仅用于串口诊断。

「工具台 → 实验室」可打开两路可编程电源，DCDC3 是 H8.12，DCDC4 是 H8.11。默认关闭，需在屏幕确认设定值才开启。页面读回的是 PMIC 寄存器设定值。外接设备共地可用 H8.3。
 
「工具台 → UART 串口」使用 UART1，FREE1/GPIO42 发送，FREE2/GPIO41 接收，3.3 V TTL、8N1。支持选择波特率、查看最近的 HEX 和 ASCII 字节、发送预设或最多 16 字节的自定义 HEX。USB Serial/JTAG 用作 OPAL 自身诊断。

## UART1 SWD 探针

当前板的构建编入了实验性的 CMSIS-DAP SWD。原生 USB 的 COM7 可查询 `opal dap status`，上电时报告 `off`。独立连接 3.3 V USB 转 TTL 时，H7.12/GPIO42 接其 RX，H7.11/GPIO41 接其 TX。连接外部 SWD 目标时，H7.10/GPIO40 是 SWCLK，H7.9/GPIO39 是 SWDIO，H7.5 或 H7.6 可用作共地，目标独立供电。

四路 FREE 引脚空闲时可通过原生诊断串口显式启动 `opal dap arm`。电脑侧使用 `tools/opal_uart_dap.py --serial <独立的 COM 号>`，并把 OpenOCD 的 CMSIS-DAP TCP 后端指向 `127.0.0.1:4441`。OpenOCD 经 UART1 通讯，COM7 用于 OPAL 日志。退出、`opal dap stop` 或通信超时会释放引脚。主机协议和固件清理路径均已模拟验证，外部目标板读写与时序待实测。 [本机桥接脚本](tools/opal_uart_dap.py)

使用 ESP-IDF 5.5.6 构建。

```powershell
pwsh -File tools/build.ps1 -IdfPath C:\esp\v5.5.6\esp-idf -BuildDir build-ui
```

产物为 `build-ui/Opal.bin`，应用位于 `app0@0x20000`。本机采用原分区表，同源备用素材 `main/assets/pet-art.opj` 在 `0x7D0000`，扩展高清素材 `main/assets/pet-art-expanded.opj` 在 `app1` 的 `0xDC0000`。这些地址只适用于已核对的设备。烧录与 OTA 注意事项见 [宠物和烧录说明](docs/OPAL-Pet.md)。

显示由单个应用任务和两块 46 行内部 DMA 条带驱动。3D 照片使用一个 PSRAM 解码帧，开屏继续使用 LZ4 条带。应用与交互在 `main/App`，蓝调界面在 `main/UI`，3D 照片在 `main/Photo`，外设与引脚仲裁在 `main/Board` 和 `main/Tools`。照片图集可由 `tools/pack_photo.py` 从已烘焙视角重新生成。

历史测试及显示优化见 [V0.1 使用与验收记录](docs/V0.1.md) 和 [PERFORMANCE.md](PERFORMANCE.md)。原始需求保存在 [软件思维导图](docs/OPAL_Software_Tree.svg)。独立的 [雷姆 Lottie 预览](assets/mascot/lottie/preview.html) 仍可离线查看。
