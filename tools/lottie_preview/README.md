# Lottie真实浏览器验证

`check.cjs`使用工程内固定版本的lottie-web 5.13.0 SVG播放器，在本机已有Edge/Chromium中加载动画，逐帧定位并截图。它不安装Node依赖或浏览器。

```powershell
node tools/lottie_preview/check.cjs
```

默认输入为`assets/mascot/lottie/rem_idle.json`，输出为`build/lottie-check/report.json`和`frames/0000.png`等真实渲染帧。首次会读取JSON的帧数，默认导出全部帧。

可选择少量帧或其他动画：

```powershell
node tools/lottie_preview/check.cjs --input assets/mascot/lottie/rem_idle.json --frames 0,30,60,90,119
```

工具先查`--playwright`/`PLAYWRIGHT_MODULE`、普通Node模块和现有npm `_npx`缓存。浏览器可用`--browser`/`LOTTIE_BROWSER`指定。所有动画资源通过临时本地HTTP服务器加载，外部资源请求会使验证失败，因此预览不依赖CDN。

导出所有帧后，可用现有ComfyUI Python打包真实渲染预览：

```powershell
E:/ComfyUI/python/python.exe tools/lottie_preview/make_preview.py
```

输出`build/lottie-check/contact.png`、`preview.gif`和`preview.mp4`。GIF存在调色板和帧时长量化，MP4更适合核对动作；JSON与浏览器播放器才是实际Lottie文件。

雷姆两版最终视觉检查：

```powershell
node tools/lottie_preview/check.cjs --input assets/mascot/lottie/rem_idle_lite.json --output build/lottie-lite-check
E:/ComfyUI/python/python.exe tools/lottie_preview/check_rem.py
```

`check_rem.py`核对两版JSON与真实渲染帧的SHA256、120帧序列、闭眼区暗像素减少、睁眼恢复、全部动画属性在第0/120帧的姿势一致，以及第119帧与下一轮第0帧的像素差异。持久报告输出到`assets/mascot/lottie/preview_validation.json`；运行它之前需要对两版完整导出120帧。

检查报告包含实际播放器版本、SVG路径/位图数量、渲染帧哈希与控制台错误。截图来自真实lottie-web，没有自制替代渲染器。桌面验证不代表ESP32-S3/ThorVG兼容性或性能实测。

播放器许可见`assets/mascot/lottie/vendor/LICENSE-lottie-web.md`。上游文件来源：`https://cdn.jsdelivr.net/npm/lottie-web@5.13.0/build/player/lottie_light.min.js`。

检查实际交付的离线网页（直接file://打开，不需要本地HTTP服务）：

```powershell
node tools/lottie_preview/check_page.cjs
```

使用同一套既有Playwright/Edge，验证播放/暂停、重播、眨眼定位、版本切换、下载目标、时间轴首末、减少动态效果、390px窄屏布局以及0远程请求。报告和截图在`build/lottie-preview-browser/output/playwright/`。
