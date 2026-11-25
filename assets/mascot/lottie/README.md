# 雷姆 Lottie 待机动画

根据用户提供的 `UI/imgs/lemu.png` 制作。原图文件没有被覆盖；本目录独立保存新动画，不参与当前固件编译，也没有替换现有开屏或UI。

双击 **preview.html** 即可离线查看：可播放/暂停、重播、拖动时间轴、定位闭眼和切换两种版本。播放器与动画数据都在本目录，无需CDN或本地服务器。系统开启“减少动态效果”时默认暂停，点击播放即可。

## 文件

| 文件 | 用途 |
| --- | --- |
| `rem_idle.json` | 标准版Lottie：388,645B，24色，保留较多颜色与轮廓 |
| `rem_idle_lite.json` | 精简版Lottie：122,248B，12色，路径顶点比标准版少约71% |
| `rem_idle_preview.mp4` | 标准版真实播放器导出的460×460视频，30fps、4秒 |
| `rem_idle_preview.gif` | 标准版循环GIF预览；体积较大，仅供桌面查看 |
| `poster.png` / `rem_idle_lite_poster.png` | 两版第0帧截图 |
| `contact.png` | 待机、闭眼、睁眼关键帧联系表 |
| `preview.html` / `preview_data.js` | 可直接离线打开的交互预览及其数据副本 |
| `manifest.json` | 原素材SHA、动画大小、图层/路径/顶点统计与两版SHA |
| `preview_validation.json` | 最终真实Lottie逐帧检查摘要，与当前JSON SHA对应 |
| `vendor/` | 固定版lottie-web 5.13.0 light SVG播放器及MIT许可证 |

## 动作设计

画布460×460，30fps时间轴，0～119帧可见，第120帧作为循环端点，完整4秒。使用黑底近景构图，没有将人物放进内嵌卡片。轻微呼吸起伏、左右轻摆贯穿全段；第43～49帧完成一次闭眼和睁眼。

两版均为真正的矢量形状/路径动画：`assets: []`、0位图、0表达式、0字体、5层。图层为独立眼睛、原画细线、角色色块、呼吸/摇摆父级及黑背景。原眼睛区域先用周围肤色拟合补底，再由独立眼睛层完成闭合，避免闭眼时残留原黑瞳。所有动画属性的第0/120帧姿势一致，便于无缝循环。

这是对原画的减色矢量重绘，不是原始PNG的逐像素无损转换。标准版保留更多色阶；精简版减少渐变和细部，适合后续优先评估嵌入式开销。当前仅实现整体呼吸/摆动与独立眨眼，没有宣称发丝骨骼、网格变形或Live2D。

## 再生成

使用机器已有的OpenCV、NumPy与Pillow；不安装环境：

```powershell
E:/ComfyUI/python/python.exe tools/create_rem_lottie.py
```

默认从工程外的原始 `UI/imgs/lemu.png` 读取。也可传 `--source <原素材路径>` 与 `--output <输出目录>`，但本版的眼睛ROI及精简调色板是为当前雷姆原画校准的，更换人物需要重新定位/调整，不能直接当通用头像处理器。

脚本同时输出标准版、精简版、manifest和离线预览数据；修改JSON后请同步更新 `preview_data.js`，否则HTML仍会显示旧版本。修改动作可编辑 `tools/create_rem_lottie.py` 中的 `build()`：父级 `p/r/s` 控制呼吸/摇摆，眼睛 `s` 控制眨眼。

## 验证

```powershell
E:/ComfyUI/python/python.exe tools/lottie_preview/validate.py
node tools/lottie_preview/check.cjs
node tools/lottie_preview/check.cjs --input assets/mascot/lottie/rem_idle_lite.json --output build/lottie-lite-check --frames all
node tools/lottie_preview/check_page.cjs
```

静态检查涵盖有限数值、唯一图层索引、父子无环、闭合路径与控制柄、关键帧递增和缓动、循环端点以及manifest和原图SHA；12项损坏变异均被拒绝。两版分别用真实lottie-web SVG播放器完整渲染120帧，均117种帧图，控制台错误与远程资源请求为0。标准/精简版闭眼ROI暗像素分别减少94.51%/92.68%，第49帧恢复，闭眼没有原瞳残留。

预览页已通过 `file://` 离线直接打开验证：播放/暂停、重播、版本切换、下载链接、时间轴首末、闭眼定位、减少动态效果，以及1180px桌面和390px窄屏无横向溢出。截图和报告保存在 `build/lottie-preview-browser/output/playwright/`。

这些是桌面播放器与素材逻辑验证；尚未将ThorVG接入固件，不能把30fps时间轴当作ESP32实测帧率，也没有宣称嵌入式解析内存或QSPI撕裂已经验收。后续接入应先测试精简版，保留当前开屏稳定链路作对照。

本轮没有修改固件源码，因此不需要为查看素材重新烧录；接入固件后请尝试编译并返回日志信息，用以辅助诊断。
