// Windows WebView2 integration test. Runs an isolated copy of a locally built executable only.
// Usage: node tests/project_gui.cjs <binary-directory> <screenshot-directory>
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
    const project=path.join(scratch,"速度环试验.kscope");
    // Only emulate the native file chooser. Use the production project module and Rust command layer.
    const linkFile=async()=>page.evaluate(async filename=>{
      const invoke=window.__TAURI__.core.invoke;
      const profile=(await invoke("get_bootstrap")).profile;
      document.querySelector(".ks-project").remove();
      window.testTraffic=[];
      window.KScopeProject.mount({
        profile:()=>profile,drainSettings:async()=>{},cancelReconnect(){},cancelDrag(){},connecting:()=>false,showToast(){},
        invoke:(cmd,args)=>{
          if(cmd==="pick_file_dialog"&&args.filterType==="kscope")return Promise.resolve(filename);
          if(cmd==="serial_action")window.testTraffic.push(args);
          return invoke(cmd,args);
        }
      });
    },project);
    await click("#addSignals");
    await page.fill('.signal-editor [name="groupName"]',"台架试验");
    await page.fill('.signal-editor [name="size"]',"16");
    await page.fill('.sg-list label:last-child input:first-of-type',"实际电压");
    await click('.signal-editor button[type=submit]');
    await page.waitForSelector('[data-group="custom_9"][aria-pressed=true]');
    await click("#newWorkspace");
    await page.waitForSelector(".wb-page-tab:nth-child(2).active");
    await page.locator(".wb-page-tab.active").dblclick();
    await page.fill(".wb-rename","验证页");
    await page.keyboard.press("Enter");
    await click("#wbCustom");await page.fill(".cmd-editor [data-template]","A5 {value:u8}");
    await page.selectOption(".cmd-editor [data-spin]","step");
    await click(".cmd-editor [data-save]");
    await click('[data-group="grp_3"]');
    await page.waitForSelector('.wb-tile-preset');
    await page.locator('.wb-val-item[data-telemetry="CH0"]').first().click({button:"right"});
    await sleep(320);await linkFile();
    await click("#ksProject");await click(".ks-project [data-export]");
    const status=page.locator(".ks-project [role=status]");
    await sleep(400);console.log("export",await status.textContent());
    assert.ok(fs.existsSync(project));
    assert.equal(await page.locator('input[data-param="low_gain"],input[data-param="vlow_gain"]').count(),0);
    assert.equal(await page.locator('#devRows input[data-param]').count(),29);
    const exported=JSON.parse(fs.readFileSync(project,"utf8"));
    assert.equal(exported.layouts.custom_9.channels[15].name,"实际电压");
    assert.equal(exported.layouts.custom_9.workbench_pages.at(-1).tiles.at(-1).spin,true);
    assert.equal(exported.views["flux3.muted.grp_3"].CH0,true);
    assert.equal(exported.profile.connection.last_port,undefined);
    await click(".ks-project [data-close]");
    await click("#editSignals");await page.fill('.signal-editor [name="groupName"]',"待恢复");
    await click('.signal-editor button[type=submit]');
    await page.waitForSelector('[data-group="grp_3"]:has-text("待恢复")');
    await sleep(300);await linkFile();
    await click("#ksProject");
    for(const broken of ["{",JSON.stringify({...exported,version:89}),JSON.stringify({...exported,layouts:{custom_9:{}}})]){
      fs.writeFileSync(project,broken);
      await click(".ks-project [data-import]");await sleep(180);
      assert.ok(await status.textContent());assert.ok(!await page.locator(".ks-project [data-apply]").isVisible());
    }
    console.log("PASS invalid JSON, version and inactive layout refused");
    // Recreate a pre-3.1 saved project, including the first local group and its views.
    const legacy=JSON.parse(JSON.stringify(exported).replaceAll("custom_9","custom_8"));
    delete legacy.groups.builtinCount;
    legacy.groups.items[8]=legacy.groups.items[9];delete legacy.groups.items[9];
    fs.writeFileSync(project,JSON.stringify(legacy));
    await click(".ks-project [data-import]");await sleep(250);
    assert.match(await status.textContent(),/顺延/);
    assert.equal(await page.locator('[data-group="grp_8"]').count()>0,true);
    await page.waitForSelector(".ks-project [data-apply]");await snap("project");
    await click(".ks-project [data-close]");
    assert.match(await page.innerText('[data-group="grp_3"]'),/待恢复/);
    await click("#ksProject");await click(".ks-project [data-import]");
    assert.deepEqual(await page.evaluate(()=>window.testTraffic),[]);
    const apply=async()=>{
      await Promise.all([page.waitForEvent("domcontentloaded",{timeout:8000}),click(".ks-project [data-apply]")]);
      await page.waitForSelector('.wb-tile-preset');
    };
    await apply();
    assert.doesNotMatch(await page.innerText('[data-group="grp_3"]'),/待恢复/);
    await page.waitForSelector('.wb-val-item.signal-off[data-telemetry="CH0"]');
    await click('[data-group="custom_9"]');
    await page.waitForSelector('.wb-page-tab.active:has-text("验证页")');
    await page.waitForSelector('.cmd-tile .cmd-auto');
    await click("#ksProject");await click(".ks-project [data-restore]");
    await apply();
    assert.match(await page.innerText('[data-group="grp_3"]'),/待恢复/);
    assert.deepEqual(errors,[]);
    console.log("PASS export, preview, cancel, reload, 16 channels, custom control, mask, restore");
  } catch(error) {
    if (page) {
      console.error(await page.locator(".ks-project").textContent().catch(()=>"-"));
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
