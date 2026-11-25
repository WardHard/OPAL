/* Verify the shipped offline preview with an existing Playwright/Edge install.
 * A single browser process is used; no daemon or dependency installation. */
'use strict';
const fs=require('fs'),path=require('path'),os=require('os');
const {pathToFileURL}=require('url');
const ROOT=path.resolve(__dirname,'../..');
function installed(){
  const candidates=[process.env.PLAYWRIGHT_MODULE,'playwright-core','playwright'];
  const cache=path.join(os.homedir(),'AppData/Local/npm-cache/_npx');
  if(fs.existsSync(cache))for(const entry of fs.readdirSync(cache))candidates.push(path.join(cache,entry,'node_modules/playwright-core'));
  for(const candidate of candidates){if(candidate)try{return require(candidate);}catch(_){}}
  throw Error('Existing Playwright installation not found; nothing was installed.');
}
const {chromium}=installed();
const out=path.join(ROOT,'build/lottie-preview-browser/output/playwright');
fs.mkdirSync(out,{recursive:true});
function requireCheck(value,name){if(!value)throw Error(name);}
(async()=>{
  const browser=await chromium.launch({executablePath:'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',headless:true,args:['--disable-background-networking','--no-first-run']});
  try{
    const page=await browser.newPage({viewport:{width:1180,height:850},reducedMotion:'reduce'});
    const errors=[],remote=[];
    page.on('pageerror',error=>errors.push(String(error)));
    page.on('console',message=>{if(message.type()==='error')errors.push(message.text());});
    await page.route('**/*',route=>{
      const url=new URL(route.request().url());
      if(url.protocol==='file:'||url.protocol==='data:')return route.continue();
      remote.push(url.href);return route.abort();
    });
    await page.goto(pathToFileURL(path.join(ROOT,'assets/mascot/lottie/preview.html')).href);
    await page.waitForFunction(()=>window.remAnimation?.isLoaded);
    requireCheck(await page.locator('#stage svg').count()===1,'Real SVG player missing');
    requireCheck(await page.getByRole('button',{name:'播放',exact:true}).count()===1,'Reduced-motion initial pause');
    await page.getByRole('button',{name:'播放',exact:true}).click();
    requireCheck(await page.evaluate(()=>!remAnimation.isPaused),'Play button');
    await page.getByRole('button',{name:'暂停',exact:true}).click();
    requireCheck(await page.evaluate(()=>remAnimation.isPaused),'Pause button');
    await page.getByRole('button',{name:'查看眨眼'}).click();
    requireCheck(await page.evaluate(()=>remAnimation.currentFrame===45&&remAnimation.isPaused),'Blink seek');
    await page.getByRole('button',{name:'精简版',exact:true}).click();
    await page.waitForFunction(()=>window.remAnimation?.isLoaded&&remAnimation.animationData.nm.includes('lite'));
    requireCheck(await page.locator('#download').getAttribute('href')==='rem_idle_lite.json','Lite JSON download');
    requireCheck(await page.getByRole('button',{name:'精简版',exact:true}).getAttribute('aria-pressed')==='true','Variant selection');
    const slider=page.getByRole('slider',{name:'动作时间轴'});
    await slider.focus();await slider.press('End');
    requireCheck(await page.evaluate(()=>remAnimation.currentFrame===119&&remAnimation.isPaused),'Slider reaches last frame');
    await page.getByRole('button',{name:'重新播放',exact:true}).click();
    requireCheck(await page.evaluate(()=>!remAnimation.isPaused&&remAnimation.currentFrame<30),'Replay restarts');
    await page.getByRole('button',{name:'标准版',exact:true}).click();
    await page.waitForFunction(()=>window.remAnimation?.isLoaded&&remAnimation.animationData.nm.includes('standard'));
    await page.getByRole('button',{name:'查看眨眼'}).click();
    await page.locator('#seek').focus();await page.locator('#seek').press('Home');
    requireCheck(await page.evaluate(()=>remAnimation.currentFrame===0),'Slider reaches first frame');
    await page.screenshot({path:path.join(out,'desktop.png'),fullPage:true});
    await page.setViewportSize({width:390,height:844});
    requireCheck(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),'Mobile horizontal overflow');
    await page.getByRole('button',{name:'播放',exact:true}).scrollIntoViewIfNeeded();
    requireCheck(await page.getByRole('button',{name:'播放',exact:true}).isVisible(),'Mobile controls');
    await page.screenshot({path:path.join(out,'mobile.png'),fullPage:true});
    requireCheck(errors.length===0,'Browser console errors: '+errors.join(';'));
    requireCheck(remote.length===0,'Preview requested remote resources');
    const report={status:'passed',protocol:'file:',desktop:[1180,850],mobile:[390,844],
      checks:['offline local scripts','reduced-motion pause','play/pause','blink seek','variant switch',
        'JSON download target','slider endpoints','replay','mobile overflow/controls'],console_errors:errors,remote_requests:remote};
    fs.writeFileSync(path.join(out,'report.json'),JSON.stringify(report,null,2)+'\n');
    console.log(JSON.stringify(report));
  }finally{await browser.close();}
})().catch(error=>{console.error(error);process.exitCode=1;});
