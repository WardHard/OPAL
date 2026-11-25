/* Render a real Lottie file with the vendored lottie-web SVG player.
 * Reuses an existing Playwright installation and Edge/Chromium; installs nothing.
 * Usage: node tools/lottie_preview/check.cjs [--input path] [--output path]
 *        [--frames all|0,30,60,90,119] [--browser path] [--playwright path]
 */
'use strict';
const fs = require('fs');
const path = require('path');
const os = require('os');
const http = require('http');
const crypto = require('crypto');
const ROOT = path.resolve(__dirname, '../..');
const args = {};
for (let i = 2; i < process.argv.length; i += 2) {
  if (!process.argv[i].startsWith('--') || process.argv[i + 1] === undefined) throw Error('Use --name value');
  args[process.argv[i].slice(2)] = process.argv[i + 1];
}
const input = path.resolve(ROOT, args.input || 'assets/mascot/lottie/rem_idle.json');
const out = path.resolve(ROOT, args.output || 'build/lottie-check');
const relative = path.relative(ROOT, input);
if (relative.startsWith('..') || path.isAbsolute(relative)) throw Error('Input must stay inside the project');
const inputBuffer = fs.readFileSync(input);
const animationData = JSON.parse(inputBuffer.toString('utf8'));
if (!(animationData.w > 0 && animationData.h > 0 && animationData.op > animationData.ip)) throw Error('Invalid animation bounds');
const complexity = { source_shape_paths: 0, source_vertices: 0, source_layers: 0 };
function inspect(value) {
  if (!value || typeof value !== 'object') return;
  if (Array.isArray(value)) { value.forEach(inspect); return; }
  if (value.ty === 'sh') ++complexity.source_shape_paths;
  if (value.v && value.i && value.o && Array.isArray(value.v)) {
    if (value.v.length !== value.i.length || value.v.length !== value.o.length) throw Error('Mismatched Bezier vertex/tangent arrays');
    complexity.source_vertices += value.v.length;
  }
  if (Array.isArray(value.layers)) complexity.source_layers += value.layers.length;
  Object.values(value).forEach(inspect);
}
inspect(animationData);
function installedPlaywright() {
  for (const candidate of [args.playwright, process.env.PLAYWRIGHT_MODULE, 'playwright-core', 'playwright']) {
    if (!candidate) continue;
    try { return require(candidate); } catch (_) { /* Existing installations only. */ }
  }
  const cache = path.join(os.homedir(), 'AppData/Local/npm-cache/_npx');
  if (fs.existsSync(cache)) for (const directory of fs.readdirSync(cache)) {
    const module = path.join(cache, directory, 'node_modules/playwright-core');
    if (fs.existsSync(path.join(module, 'package.json'))) return require(module);
  }
  throw Error('Existing Playwright not found; provide --playwright. No package was installed.');
}
const { chromium } = installedPlaywright();
const candidates = [args.browser, process.env.LOTTIE_BROWSER,
  'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',
  path.join(os.homedir(), 'AppData/Local/ms-playwright/chromium-1076/chrome-win/chrome.exe')];
const executablePath = candidates.find(p => p && fs.existsSync(p));
if (!executablePath) throw Error('Existing Edge/Chromium not found; provide --browser');
fs.mkdirSync(path.join(out, 'frames'), { recursive: true });
const dataUrl = '/' + relative.split(path.sep).map(encodeURIComponent).join('/');
const playerUrl = '/assets/mascot/lottie/vendor/lottie_light.min.js';
const html = `<!doctype html><meta charset="utf-8"><style>
html,body{margin:0;width:${animationData.w}px;height:${animationData.h}px;overflow:hidden;background:#000}
#stage{width:${animationData.w}px;height:${animationData.h}px}</style><div id="stage"></div>
<script src="${playerUrl}"></script><script>
window.playerReady=false;window.playerError=null;
window.animation=lottie.loadAnimation({container:document.querySelector('#stage'),renderer:'svg',loop:false,autoplay:false,path:${JSON.stringify(dataUrl)},rendererSettings:{progressiveLoad:false}});
animation.addEventListener('DOMLoaded',()=>{animation.setSubframe(false);animation.goToAndStop(0,true);window.playerReady=true});
animation.addEventListener('data_failed',()=>window.playerError='data_failed');
animation.addEventListener('error',e=>window.playerError=String(e.message||e));
</script>`;
const mime = { '.json': 'application/json', '.js': 'application/javascript', '.png': 'image/png', '.svg': 'image/svg+xml', '.html': 'text/html', '.jpg': 'image/jpeg' };
const server = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://localhost');
  if (url.pathname === '/__lottie_check') { res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' }); res.end(html); return; }
  if (url.pathname === '/favicon.ico') { res.writeHead(204); res.end(); return; }
  let filename;
  try { filename = path.resolve(ROOT, '.' + decodeURIComponent(url.pathname)); } catch (_) { res.writeHead(400); res.end(); return; }
  if (!filename.startsWith(ROOT + path.sep)) { res.writeHead(403); res.end(); return; }
  // Render one immutable snapshot even while an author is saving a new revision.
  if (filename === input) { res.writeHead(200, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' }); res.end(inputBuffer); return; }
  fs.readFile(filename, (error, buffer) => {
    if (error) { res.writeHead(404); res.end('Not found'); return; }
    res.writeHead(200, { 'Content-Type': mime[path.extname(filename)] || 'application/octet-stream', 'Cache-Control': 'no-store' }); res.end(buffer);
  });
});
function sha(buffer) { return crypto.createHash('sha256').update(buffer).digest('hex'); }
(async () => {
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const url = `http://127.0.0.1:${server.address().port}/__lottie_check`;
  let browser;
  try {
    browser = await chromium.launch({ executablePath, headless: true, args: ['--no-first-run', '--disable-extensions', '--disable-background-networking'] });
    const page = await browser.newPage({ viewport: { width: animationData.w, height: animationData.h }, deviceScaleFactor: 1 });
    const errors = [];
    const blockedRequests = [];
    page.on('pageerror', error => errors.push(String(error)));
    page.on('console', msg => { if (msg.type() === 'error') errors.push(msg.text()); });
    await page.route('**/*', route => {
      if (new URL(route.request().url()).hostname === '127.0.0.1') return route.continue();
      blockedRequests.push(route.request().url()); return route.abort();
    });
    await page.goto(url, { waitUntil: 'networkidle' });
    await page.waitForFunction(() => window.playerReady || window.playerError, null, { timeout: 15000 });
    const info = await page.evaluate(() => ({ error: window.playerError, totalFrames: animation.totalFrames, frameRate: animation.frameRate,
      svg: document.querySelectorAll('#stage svg').length, paths: document.querySelectorAll('#stage svg path').length,
      images: document.querySelectorAll('#stage svg image').length, playerVersion: lottie.version }));
    if (info.error || !info.svg || info.playerVersion !== '5.13.0') throw Error(JSON.stringify(info));
    const count = Math.ceil(animationData.op - animationData.ip);
    const frames = !args.frames || args.frames === 'all' ? Array.from({ length: count }, (_, i) => i) : args.frames.split(',').map(Number);
    if (frames.some(i => !Number.isInteger(i) || i < 0 || i >= count)) throw Error('Frame index out of range');
    const hashes = {};
    for (const frame of frames) {
      await page.evaluate(frame => animation.goToAndStop(frame, true), frame);
      const png = await page.locator('#stage').screenshot({ path: path.join(out, 'frames', `${String(frame).padStart(4, '0')}.png`), animations: 'allow' });
      hashes[frame] = sha(png);
    }
    if (errors.length || blockedRequests.length) throw Error(JSON.stringify({ errors, blockedRequests }));
    const report = { status: 'passed', input: relative.split(path.sep).join('/'), animation_sha256: sha(inputBuffer),
      renderer: 'lottie-web SVG', ...info, ...complexity, width: animationData.w, height: animationData.h, frames_rendered: frames.length,
      unique_frame_pngs: new Set(Object.values(hashes)).size, frame_sha256: hashes, browser: executablePath, console_errors: errors,
      remote_requests: blockedRequests, limitation: 'Desktop playback and rendered pixels; not ESP32 runtime performance or ThorVG acceptance.' };
    fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2) + '\n');
    console.log(JSON.stringify({ status: report.status, renderer: report.renderer, frames: frames.length, unique_frame_pngs: report.unique_frame_pngs,
      paths: info.paths, images: info.images, report: path.relative(ROOT, path.join(out, 'report.json')) }));
  } finally {
    if (browser) await browser.close();
    await new Promise(resolve => server.close(resolve));
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
