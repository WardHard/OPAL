# 开屏动画流畅度优化（2026-11-08）

2026-11-09更新：当前已实现V0.1触屏调试工具，开屏一次后进入主页，设置页可重播/循环彩蛋。下文约30fps和内存数据属于此前纯动画实机基线，不等同新版外设服务并存后的实测。新版沿用原条带/DMA/PSRAM路径，没有整帧缓存；功能与验证范围见[docs/V0.1.md](docs/V0.1.md)。

## 弹出运动的预解码传输试验（已撤销）

用户进一步确认移动阶段仍有横向分段。之前每帧在条带间解码，约25ms准备工作被夹在GRAM写入过程中，实际整帧写屏约28.6ms。开始时等TE无法让这段窗口自动缩短。

试验曾改为core0预解码完整帧到双PSRAM缓存，core1仅在帧完整后等TE，再用内部双DMA缓冲集中发送；另一槽同时准备下一帧。增加846,400B PSRAM帧缓存和42,320B内部解码scratch。

新增burst_max只计TE之后的整帧传输窗口，prepare统计并行解码准备；TE_period来自真实TE边缘。理论80MHz纯颜色传输约10.58ms，但需看实际burst_max能否短于TE_period并观察视觉；不提前保证无撕裂。保留原方向/偏移及片尾全局亮度方案。[Espressif关于同步与读写速度的说明](https://docs.espressif.com/projects/esp-iot-solution/en/latest/display/lcd/lcd_screen_tearing.html)

实机结果不接受：仍有运动撕裂，帧率22~24fps，prepare平均33~34ms/峰值37ms；cache写入约7.9ms，源搬运约2.2ms，LZ4约23ms。整帧缓存新增搬运明确挤占了33.3ms预算。双核共享PSRAM/cache也可能增加访问开销；不能把这条路径约53.6MB/s的缓存写入吞吐直接当作芯片物理带宽上限。[Espressif外部RAM说明](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-guides/external-ram.html)

burst13.6~14.1ms短于TE16.6ms但仍撕裂，说明还需验证TE相位/扫描起点/方向。按用户要求已完整回退，恢复此前约30fps、无整帧缓存、片尾硬件淡出的代码；运动撕裂尚未解决。回退固件6,256,320B、SHA与此前基线相同，构建日志build_logs/build-20261108-080147.log。

## 片尾横向明暗带

用户已确认是横向明暗区域。即使30fps不丢帧，近30ms的条带写入仍可能跨越面板扫描周期；当整幅图每帧都在变暗时，旧/新帧的亮度差会形成明显横带。

当前针对本片改用全局亮度淡出：第0~52帧保持原像素，第53帧起停止像素更新，保留最后正常亮度画面；通过已启用BCTRL的0x51亮度寄存器，在VBlank统一渐暗至0。下一轮先在暗屏写完黑色第0帧，再恢复0x9F，避免旧画面闪回。资源本身未改，硬件淡出替代的是呈现方式。[CO5300亮度驱动参考](https://github.com/Infineon/display-amoled-co5300/blob/master/API_reference.md)

曲线端点、限幅和单调性已做主机验证，编译通过；横带是否消除和实际亮度响应仍需上板确认。日志中的present包含原片时间轴的淡出帧，pixel_frames/fade_frames/fade_updates分别统计像素帧、被硬件淡出替代的原帧和亮度命令次数。

保留460×460、从真实左下边缘进入、两秒循环和原RGB565像素。目标是稳定跟上30fps素材；目前完成代码、资源和主机验证，实际帧率等待实机日志。

## 显示路径

最初路径每帧先把zlib解压到PSRAM，再全帧交换字节序，最后通过LVGL复制到显示缓冲。当前恢复独立LZ4条带边解码边DMA，保留约30fps基线；移动阶段仍有分段，完整预解码试验因无改善且掉帧已撤销。

- DMA条带：460×46×2字节，两份合计84,640B。
- PSRAM整帧缓存：当前为0，双完整帧试验已撤销。
- 去掉每帧约1,269,600B的额外PSRAM访问（旧swap读写及LVGL读取）；不包含实际必要的屏幕数据传输。
- 初版关闭CONFIG_SPIRAM_RODATA以节省PSRAM；用户实机反馈及建议后，当前重新开启，将动画只读资源也映射到PSRAM以减少Flash读取。指令XIP保留。
- LZ4使用官方安全解码，条带独立、输出容量固定，raw回退也检查精确长度。无每帧堆分配。
- 图像解码/传输任务及SPI ISR位于core1；DMA等待通过信号量让出CPU，无额外core0预解码任务或LVGL任务。

没有采用帧间依赖：迟到时可直接跳整帧，不需要追赶解码历史。时间轴按绝对时间推进，跨循环仍呈现第0帧。

## QSPI与同步依据

同目录副屏工程`../Opal_ScrExtra/main/app_lcd_s3.c`采用`esp_lcd_panel_draw_bitmap`。其RGB565BE输出和直接显示思路可以复用，但不能据此推断总线可运行80MHz。

本机ESP-IDF5.5.4的`spi_ll_master_cal_clock`对80MHz源钟和60MHz请求会选到40MHz。用户随后明确要求提高QSPI速度，当前默认改为实际80MHz，menuconfig保留40MHz基线选项。CO5300原厂资料第107页列出写周期最小20ns，80MHz高于该版本资料的标称时序，需要实际面板验证；第170页说明TEON参数0仅包含VBlank，新实现按此设置垂直TE。[CO5300资料](https://files.waveshare.com/wiki/common/CO5300_Datasheet_V0.00.pdf)

80MHz四线理论颜色吞吐40MB/s，完整帧423,200B纯线上传输约10.58ms；40MHz基线为21.16ms。两者均未计命令、调度和解码。素材及播放时间轴仍是30fps，提速主要增加每帧处理余量，不会自动变成60fps。CPU仍240MHz，尚无实机吞吐或稳定性结论。

每条带沿用已验证的CASET/RASET/RAMWR路径。IDF发送命令前会等待前一事务完成；解码另一条带可与这段DMA重叠。所有SPI访问属于同一任务，缓冲在完成回调之前不能复用；DMA等待100ms超时会保留所有权，TE缺失20ms后降级且每秒重试。[Espressif SPI驱动文档](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/peripherals/spi_master.html)

TE并不能单独保证无撕裂，还需要写入速度和面板扫描时序匹配，因此仍须上板观察。[Espressif撕裂说明](https://docs.espressif.com/projects/esp-iot-solution/en/latest/display/lcd/lcd_screen_tearing.html)

精确RGB565变化区域也已测量：30fps按46行裁剪变化区域平均可少传35%，但需要额外状态或编码格式；60fps源的120帧中54帧仅颜色传输仍超16.67ms。本轮选择简单的独立条带路径，避免加入无法保障60fps的状态依赖。

## 验证

- 资源6,026,597B；600条带逐一解码，60帧RGB565哈希与旧v2基准完全一致。证据在main/assets/validation.json。
- tools/check_animation.py通过现有ESP-Clang/llvmlite执行生产C，涵盖容量、损坏包、随机变异、canary、UBSAN和12,013项时间轴检查。主机结果不代表S3耗时或真实DMA时序。
- ESP-IDF5.5.4构建通过：固件6,253,616B，8MiB应用分区剩余25%。静态D/IRAM75,247B；动态DMA缓冲和任务栈不计入此数。
- 未修改原视频，未安装新工具链，未烧录设备。第三方LZ4许可证保留在components/opal_lz4/LICENSE。

## 实机反馈

最新实验：用户在80MHz存储基线下报告24~25fps、decode汇总29~30ms，建议搬到PSRAM。当前开启CONFIG_SPIRAM_RODATA，由IDF启动时复制并重映射资源，三路时钟仍80MHz，LZ4算法不同时改动。rodata+指令占95个64KiB页，共6,225,920B；8MiB PSRAM仍余约2MiB。启动日志提示资源位置，运行日志拆分copy/crc/lz4耗时，搬迁收益待实机对比。该内存占用是一次性资源驻留。

2026-11-08用户日志：正常片段29.8～30.0fps、skip=0，解码平均约25ms；但间歇ESP_FAIL导致重新开始。TE/DMA超时和发送错误为0，内存读数稳定。旧错误没有阶段信息，尚不能确定根因。

当前增加内部压缩输入暂存16,472B和2,400B的条带CRC参考，先校验再解码；失败输出index_crc/strip_header/input_crc/lz4等阶段与具体帧/条带。输入校验只重读一次。LZ4负返回值和栈余量用于进一步区分读取与解码问题。CRC与拷贝耗时计入decode统计；新结果不能仅与旧纯解码指标机械比较。未更改QSPI80MHz或存储频率，需要再次实机确认。

随后诊断日志确认input_crc错误，且持续CRC将播放降至约22fps。离线对照两条错误CRC，分别与包偏移8001的0x01→0x11、811905的0x00→0x10完全吻合，均为bit4置位且包偏移模64为1。这强烈指向读取数据变化，不能直接证明Flash芯片或某根信号线损坏。

最新调整：存储Flash和PSRAM改80MHz稳定基线，屏幕QSPI仍80MHz；启动完整核验600条带，播放每帧抽检一条带，随循环轮换；解码错误强制CRC诊断。可用menuconfig OPAL_VERIFY_EVERY_STRIP恢复持续全量校验。正常不跳帧时10轮覆盖全部条带抽检。需完整烧录bootloader与应用，再提供实机日志，不能把这项改动预先声明为已修复。

串口每5秒输出`present`实际发送完成帧率、`skip`迟到跳帧、`decode_avg/max`、`frame_max`、TE/DMA等待与超时。屏幕无统计覆盖。请提供连续三段日志以及是否有撕裂、闪烁或方向变化，用于判断剩余瓶颈属于解码、TE相位还是线上传输。
