// Windows WebView2 integration test. Runs an isolated copy of a locally built executable only.
// Usage: node tests/ko_gui.cjs <binary-directory> <screenshot-directory>
const {chromium} = require("playwright-core");
const {spawn} = require("node:child_process");
const fs = require("node:fs"), os = require("node:os"), path = require("node:path");
const assert = require("node:assert/strict");
const net = require("node:net");
const sleep = ms => new Promise(resolve=>setTimeout(resolve,ms));

async function localPort() {
  const server = net.createServer();
  return new Promise((resolve,reject)=>{
    server.on("error",reject).listen(0,"127.0.0.1",()=>{
      const port=server.address().port;
      server.close(()=>resolve(port));
    });
  });
}

async function main() {
  const dir=path.resolve(process.argv[2]), output=path.resolve(process.argv[3]);
  fs.mkdirSync(output,{recursive:true});
  const scratch=fs.mkdtempSync(path.join(os.tmpdir(),"fluxscope-gui-"));
  const executable=fs.existsSync(path.join(dir,"Koitoyuu Scope.exe"))?"Koitoyuu Scope.exe":"FluxScope.exe";
  for (const name of [executable,"WebView2Loader.dll"]) fs.copyFileSync(path.join(dir,name),path.join(scratch,name));
  fs.mkdirSync(path.join(scratch,"portable_data"));
  const csv=path.join(scratch,"motor.csv"), data=["time_s,"+Array.from({length:12},(_,i)=>"CH"+i).join(",")];
  for(let i=0;i<25001;i++) {
    const t=i/5000, u=t%1, speed=u<.5?750:300, response=speed+450*(u<.5?-1:1)*Math.cos(52*u)*Math.exp(-22*(u%.5));
    const q=Math.sin(16*t);
    data.push([t,speed,response+6*Math.sin(153*t),speed, q, q+.06*Math.cos(92*t),0,.2,.03,6+3*Math.sin(9*t),1,1,500].join(","));
  }
  fs.writeFileSync(csv,data.join("\n"));
  const port=await localPort();
  const child=spawn(path.join(scratch,executable),["--csv",csv],{
    cwd:scratch,windowsHide:true,stdio:"ignore",env:{...process.env,
    WEBVIEW2_USER_DATA_FOLDER:path.join(scratch,"webview"),
    WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS:"--remote-debugging-address=127.0.0.1 --remote-debugging-port="+port}
  });
  let browser,page;
  try {
    const addr="http://127.0.0.1:"+port;
    for(let i=0;i<160;i++) {
      if(child.exitCode!=null) throw Error("App exited "+child.exitCode);
      try { if ((await fetch(addr+"/json/version")).ok) break; } catch {}
      await sleep(125);
    }
    browser=await chromium.connectOverCDP(addr,{timeout:10000});
    for(let i=0;i<60&&!page;i++){
      page=browser.contexts()[0].pages().find(p=>p.url().includes("tauri.localhost"));
      if (!page) await sleep(150);
    }
    if (!page) throw Error("No app window");
    const errors=[];
    page.on("pageerror",e=>{console.error(e.message);errors.push(e.message)});
    page.on("console",e=>{if(["warning","error"].includes(e.type())) console.warn(e.text().slice(0,300))});
    page.setDefaultTimeout(5000);
    const snap = async name=>{await sleep(300); await page.screenshot({path:path.join(output,name+".png")});};
    const click=sel=>page.locator(sel).first().click();
    await page.waitForSelector(".page-view.active .sc-chip",{timeout:10000});
    console.log("UI",await page.title(),await page.locator("#sbFrames").textContent());
    await snap("workbench");
    assert.equal(await page.title(),"Koitoyuu Scope");
    for(const side of [0.08,.96]){
      const box=await page.locator(".wb-tile-plot .sc-overlay").first().boundingBox();
      const x=side<.5?box.x+25:Math.min(box.x+box.width-10,side*1500);
      await page.mouse.click(x,box.y+55,{button:"right"});
      await page.locator(".sc-menu [aria-haspopup]").hover();
      const sub=await page.locator(".sc-channel-sub").boundingBox(), menu=await page.locator(".sc-menu").boundingBox();
      assert.ok(Math.abs(sub.x-menu.x-menu.width)<2||Math.abs(menu.x-sub.x-sub.width)<2);
      await snap("submenu"+side);
      await page.keyboard.press("Escape");
      assert.equal(await page.locator(".sc-menu,.sc-channel-sub").count(),0);
    }
    console.log("PASS adjacent chart submenu");
    await click('[data-page="conn"].rail-btn');
    await click('[data-iface="udp"]');
    const addrInput = page.locator("#inpUdpAddr");
    await addrInput.waitFor();
    const udp = require("node:dgram").createSocket("udp4");
    await new Promise((resolve,reject)=>udp.once("error",reject).bind(0,"127.0.0.1",resolve));
    const commands=[];
    udp.on("message",msg=>commands.push(msg));
    const udpPort = await localPort();
    try {
      await addrInput.fill("127.0.0.1:"+udpPort);
      await addrInput.press("Tab");await sleep(250);
      await click("#btnConnect");await sleep(450);
      assert.equal(await page.locator("#lblQuickConn").textContent(),"已连接");
      await click('.rail-btn[data-page="scope"]');
      let offset=0;
      async function stream(packets,delay=10) {
        for(let i=0;i<packets;i++) {
          const buf=Buffer.alloc(52*50);
          for(let j=0;j<50;j++,offset++) {
            const t=offset/5000, q=1.2*Math.sin(47*t), speed=offset < 2000 ? 300 : 900;
            const values=[speed,speed+12*Math.sin(t*215),speed,q,q+.05*Math.sin(t*352),0,.2,.05,8,1,1,500];
            values.forEach((v,k)=>buf.writeFloatLE(v,52*j+4*k));
            buf.writeUInt32LE(0x7f800000,52*j+48);
          }
          await new Promise((resolve,reject)=>udp.send(buf,udpPort,"127.0.0.1",e=>e?reject(e):resolve()));
          await sleep(delay);
        }
      }
      const frames = async()=>Number((await page.locator("#sbFrames").textContent()).replace(/[^0-9]/g,""));
      await stream(20);
      await sleep(350);
      assert.equal(await frames(),1000);
      await click('.rail-btn[data-page="workbench"]');
      assert.equal(commands.length,0);
      const row='.wb-tile-preset .cmd-row:nth-child(2)';
      const edit=async()=>{
        await page.locator(row).click({button:"right"});
        await page.locator(".wb-ctx-item").filter({hasText:"编辑控件"}).click();
        await page.waitForSelector(".cmd-editor");
      };
      await edit();
      await page.fill("[data-title]","拖动测试");
      await page.fill("[data-template]","A3 {value:u16le}");
      await page.selectOption("[data-kind]","slider");
      await page.fill("[data-min]","0");
      await page.fill("[data-max]","1000");
      await page.fill("[data-step]","5");
      await page.selectOption("[data-drag]","release");
      await click(".cmd-editor [data-save]");
      const range=page.locator(row+" input[type=range]");
      const start=async()=>{
        await range.scrollIntoViewIfNeeded();
        const box=await range.boundingBox();
        await page.mouse.move(box.x+8,box.y+box.height/2);
        await page.mouse.down();
        return {to:x=>page.mouse.move(box.x+box.width*x,box.y+box.height/2,{steps:4})};
      };
      const value=async()=>Number(await range.inputValue());
      const drag=await start();
      await drag.to(.4);await drag.to(.7);await sleep(100);
      assert.equal(commands.length,0);
      await page.mouse.up();await sleep(180);
      assert.equal(commands.length,1);
      const rel=commands.shift();
      assert.equal(rel[0],0xa3);assert.equal(rel.readUInt16LE(1),await value());
      const inc=page.locator(row+" .cmd-bump").last();
      await inc.click();await sleep(130);
      assert.equal(commands.length,0);
      await click(row+" .cmd-send");await sleep(100);
      assert.equal(commands.shift().readUInt16LE(1),await value());
      console.log("PASS preset editor, no automatic initial send, manual step and release-only 1 frame");
      await edit();
      await page.selectOption("[data-drag]","rate");
      await page.fill("[data-hz]","5");
      await page.selectOption("[data-spin]","step");
      await snap("policies");await click(".cmd-editor [data-save]");
      const stamps=[];udp.on("message",()=>stamps.push(performance.now()));
      const live=await start();
      for(let i=1;i<10;i++){await live.to(.1*i);await sleep(50);}
      await page.mouse.up();await sleep(310);
      const gaps=stamps.slice(1).map((t,i)=>Math.round(t-stamps[i]));
      console.log("5 Hz packets",commands.length,"gaps ms",gaps);
      assert.ok(gaps.length>=2&&Math.min(...gaps)>165);
      assert.equal(commands.at(-1).readUInt16LE(1),await value());
      commands.length=0;
      await inc.click();await sleep(150);
      assert.equal(commands.length,1);
      assert.equal(commands.shift().readUInt16LE(1),await value());
      await page.locator(row+" input[type=number]").press("ArrowDown");await sleep(150);
      assert.equal(commands.length,1);
      assert.equal(commands.shift().readUInt16LE(1),await value());
      await page.locator(row).click({button:"right"});
      await page.locator(".wb-ctx-item").filter({hasText:"拆为独立"}).click();
      await page.waitForSelector(".cmd-tile input[type=range]");
      assert.equal(await page.locator(row+" input[type=range]").count(),0);
      await page.locator(".cmd-tile .cmd-bump").first().click();await sleep(120);
      assert.equal(commands.length,1);
      console.log("PASS throttled drag, final sample, immediate arrow buttons, keyboard step, detached tile");
      await snap("detached");
      commands.length=0;
      await page.locator(".cmd-tile").first().click({button:"right"});
      await page.locator(".wb-ctx-item").filter({hasText:"配置控件属性"}).click();
      await page.selectOption("[data-drag]","idle");
      await page.fill("[data-idle]","300");
      await click(".cmd-editor [data-save]");
      const slider=page.locator(".cmd-tile input[type=range]").first();
      for(let j=0;j<3;j++)await slider.press("ArrowRight");
      await sleep(125);assert.equal(commands.length,0);
      await sleep(330);assert.equal(commands.length,1);
      assert.equal(commands.shift().readUInt16LE(1),Number(await slider.inputValue()));
      await slider.press("ArrowRight");
      await click('.rail-btn[data-page="scope"]');await sleep(430);
      assert.equal(commands.length,0);
      await click('.rail-btn[data-page="workbench"]');
      for(const kind of ["lamp","hist"]){
        await click("#wbCustom");await click('.cmd-editor [data-tool="'+kind+'"]');
        await click(".cmd-editor [data-save]");
      }
      await sleep(450);
      assert.equal(await page.locator(".wb-tile-gauge canvas").count(),2);
      assert.match(await page.locator(".wb-tile-gauge canvas").last().getAttribute("aria-label"),/视窗显示点 [1-9]/);
      assert.equal(commands.length,0);
      await snap("histogram");
      console.log("PASS idle debounce, cancel on navigation, light and histogram widgets");
      await click("#wbCustom");
      await page.fill(".cmd-editor [data-template]","D2 {value:u8}");
      await page.selectOption(".cmd-editor [data-kind]","toggle");
      await page.fill(".cmd-editor [data-max]","1");
      await page.selectOption(".cmd-editor [data-toggle]","change");
      await click(".cmd-editor [data-save]");
      await sleep(160);assert.equal(commands.length,0);
      const toggle=page.locator('.cmd-tile [role="switch"]').last();
      await toggle.click();await sleep(130);
      await toggle.click();await sleep(130);
      assert.deepEqual(commands.map(b=>b.toString("hex")),["d201","d200"]);
      await page.locator(".cmd-modes .cmd-action").first().click({button:"right"});
      await page.locator(".wb-ctx-item").filter({hasText:"编辑控件"}).click();
      await page.fill(".cmd-editor [data-title]","空闲 / IDLE");
      await click(".cmd-editor [data-save]");await sleep(360);
      assert.equal(await page.locator(".cmd-modes .cmd-action .cmd-send").first().innerText(),"空闲 / IDLE");
      const saved=await page.evaluate(async()=>(await window.__TAURI__.core.invoke("get_bootstrap")).profile.workbench_pages);
      assert.ok(saved.flatMap(p=>p.tiles).some(t=>t.members?.[0]?.title==="空闲 / IDLE"));
      assert.ok(saved.flatMap(p=>p.tiles).some(t=>t.drag==="idle"&&t.idle===300&&t.spin));
      assert.equal(commands.length,2);
      console.log("PASS toggle D2 01 / D2 00, mode edit and persistent policy, no save-time traffic");
    }finally{udp.close();}
    assert.deepEqual(errors,[]);
  } catch(error) {
    if (page) {
      console.error(await page.evaluate(()=>[document.title,document.body.dataset.page,document.querySelector("#toastBox").textContent,document.querySelector("#sbFrames").textContent]));
      await page.screenshot({path:path.join(output,"error.png")}).catch(()=>{});
    }
    throw error;
  } finally {
    if(browser) await browser.close().catch(()=>{});
    if(child.exitCode===null) child.kill();
    if (child.exitCode===null) await Promise.race([new Promise(resolve=>child.once("exit",resolve)),sleep(2000)]);
    await sleep(1100);
    if (path.dirname(path.resolve(scratch))!==path.resolve(os.tmpdir()) || !path.basename(scratch).startsWith("fluxscope-gui-")) throw Error("Unexpected test directory");
    await fs.promises.rm(scratch,{recursive:true,force:true,maxRetries:8,retryDelay:350});
  }
}
main().catch(e=>{console.error(e);process.exitCode=1});
