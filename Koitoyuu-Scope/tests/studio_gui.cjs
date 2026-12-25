// Windows WebView2 integration test. Runs an isolated copy of a locally built executable only.
// Usage: node tests/studio_gui.cjs <binary-directory> <screenshot-directory>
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
    const rightMute=page.locator('.wb-val-item[data-telemetry="CH0"]').first();
    await rightMute.click({button:"right"});
    await page.waitForSelector('.wb-val-item.signal-off[data-telemetry="CH0"]');
    assert.equal(await page.locator('.wb-tile .sc-chip[data-signal="CH0"]:visible').count(),0);
    await click("#signalMute");
    await snap("telemetry");
    await click('#signalList [data-telemetry="CH0"]');
    await page.keyboard.press("Escape");
    await page.waitForSelector('.wb-tile .sc-chip[data-signal="CH0"]:visible');
    await click("#editSignals");
    await page.fill('.signal-editor [name="groupName"]',"速度实验");
    await page.fill('.sg-list label:first-child input:first-of-type',"我的目标");
    await click('.signal-editor button[type=submit]');
    await page.waitForSelector('[data-group="grp_3"]:has-text("速度实验")');
    await click("#addSignals");
    await page.fill('.signal-editor [name="groupName"]',"电源采集");
    await page.fill('.signal-editor [name="size"]',"15");
    await click('.signal-editor [data-more]');
    await page.fill('.sg-list label:last-child input:first-of-type',"输入电压");
    await snap("signals");
    await click('.signal-editor button[type=submit]');
    await page.waitForSelector('[data-group="custom_8"][aria-pressed=true]');
    await click(".wb-tile .sc-channels");
    assert.equal(await page.locator('.fs-channel-list input[value^="CH"]').count(),16);
    assert.match(await page.innerText(".fs-signals"),/输入电压/);
    await click(".fs-channel-list header button");
    await click("#newWorkspace");
    await page.waitForSelector(".wb-page-tab:nth-child(2).active");
    await page.locator(".wb-page-tab.active").dblclick();
    await page.fill(".wb-rename","通用台");
    await page.keyboard.press("Enter");
    await click('[data-group="grp_3"]');
    await page.waitForSelector('.wb-val-item:has-text("我的目标")');
    await click('[data-group="custom_8"]');
    await page.waitForSelector('.wb-page-tab.active:has-text("通用台")');
    await click('[data-group="grp_3"]');
    await page.waitForSelector('.wb-val-item:has-text("我的目标")');
    await click("#editSignals");
    await page.fill('.signal-editor [name="groupName"]',"速度环");
    await page.fill('.sg-list label:first-child input:first-of-type',"目标转速");
    await click('.signal-editor button[type=submit]');
    await page.waitForSelector('.wb-val-item:has-text("目标转速")');
    console.log("PASS telemetry mute, group & channel edit, custom 16-channel group, workspace rename & restore");
    const dragGrip = async (grip,dx,dy,cancel=false,shot=null) => {
      await grip.scrollIntoViewIfNeeded();
      const box=await grip.boundingBox();
      const x=box.x+box.width/2, y=box.y+box.height/2;
      await page.mouse.move(x,y);
      await page.mouse.down();
      await page.mouse.move(x+dx,y+dy,{steps:6});
      if(shot) await snap(shot);
      if(cancel) await page.keyboard.press("Escape");
      await page.mouse.up();
      await sleep(120);
    };
    const savedProfile=()=>page.evaluate(async()=>(await window.__TAURI__.core.invoke("get_bootstrap")).profile);
    const cell=()=>page.locator("#wbGridCanvas").evaluate(el=>[el.clientWidth/12,el.clientHeight/8]);
    const gripOf=(tile,edge)=>tile.locator('.wb-tile-resize[data-edge="'+edge+'"]');
    const chartTile=page.locator(".wb-tile-plot").first();
    assert.equal(await page.locator(".wb-tile-resize:visible").count(),0);
    await click("#btnLockLayout");
    assert.equal(await page.locator(".wb-tile-resize:visible").count(),8*await page.locator(".wb-tile").count());
    const [cw,ch]=await cell(), beforeChart=await chartTile.boundingBox();
    const draft=page.locator(".wb-tile-preset .cmd-row input:visible").first();
    await draft.fill("123");
    await dragGrip(gripOf(chartTile,"se"),-35,-ch,true,"free");
    await dragGrip(gripOf(chartTile,"e"),-37,0);
    assert.ok(Math.abs((await chartTile.boundingBox()).width-beforeChart.width+37)<1);
    await dragGrip(gripOf(chartTile,"e"),37,0);
    await dragGrip(gripOf(chartTile,"nw"),cw,ch,true);
    assert.deepEqual(await chartTile.boundingBox(),beforeChart);
    await dragGrip(gripOf(chartTile,"se"),-cw,-ch,false,"resize");
    const changedChart=await chartTile.boundingBox();
    assert.ok(Math.abs(changedChart.width-beforeChart.width+cw)<1);
    assert.ok(Math.abs(changedChart.height-beforeChart.height+ch)<1);
    assert.equal(await draft.inputValue(),"123");
    const savedTiles=(await savedProfile()).workbench_pages.flatMap(pg=>pg.tiles);
    const chartTileId=await chartTile.getAttribute("data-tile-id");
    const savedChart=savedTiles.find(t=>t.id===chartTileId);
    assert.deepEqual([savedChart.w,savedChart.h],[7,3]);
    await dragGrip(gripOf(chartTile,"se"),cw,ch);
    assert.deepEqual(await chartTile.boundingBox(),beforeChart);
    await draft.fill("");
    await click("#btnToggleDrawer");
    const card=page.locator("#drawerWidgetsCanvas .dw-box").first();
    const originalCard=await card.boundingBox();
    await dragGrip(card.locator(".dw-grip-b"),0,46,true);
    assert.deepEqual(await card.boundingBox(),originalCard);
    await dragGrip(card.locator(".dw-grip-br"),-55,34);
    const resizedCard=await card.boundingBox();
    assert.ok(resizedCard.width<originalCard.width-25 && resizedCard.height>originalCard.height+24);
    const widgetId=await card.getAttribute("data-wid");
    const storedWidget=(await savedProfile()).drawer_widgets.find(w=>String(w.id)===widgetId);
    assert.equal(storedWidget.height,Math.round(resizedCard.height));
    await click("#btnToggleDrawer");
    await click("#btnLockLayout");
    assert.equal(await page.locator(".wb-tile-resize:visible").count(),0);
    console.log("PASS workbench resize, Esc rollback, unsent input, drawer resize, profile save and lock");

    assert.equal((await page.innerText("#btnClear")).trim(),"清除波形");
    await click("#btnClear");
    await page.waitForSelector(".scope-lab-confirm[open]");
    await click('.scope-lab-confirm button[value="cancel"]');
    assert.match(await page.innerText("#sbFrames"),/25,001/);
    console.log("PASS cancel offline waveform clear keeps CSV");
    const deviceTab='.rail-btn[data-page="device"]';
    await click(deviceTab);
    await click("#devRead");
    assert.match(await page.innerText("#devMsg"),/USB/);
    assert.ok(await page.isDisabled("#devApply") && await page.isDisabled("#devSave"));
    await click('[data-devtab="flash"]');
    const hex=process.env.KS_TEST_HEX || "";
    if(fs.existsSync(hex)){
      await page.fill("#flashPath",hex);
      await click("#checkHex");
      await page.waitForFunction(()=>document.querySelector("#flashInfo").innerText.includes("CRC32"),null,{timeout:5000});
      await snap("flash");
      await click("#flashStart");
      await page.waitForSelector("#devConfirm[open]");
      await click("#devConfirm [data-no]");
      await click('[data-flash-mode="ota"]');
      await click("#checkHex");
      await page.waitForFunction(()=>document.querySelector("#flashInfo").innerText.includes("CRC32"),null,{timeout:5000});
      assert.ok(await page.isDisabled("#flashStart"));
      await page.fill("#flashPath",csv);await click("#checkHex");
      assert.ok(await page.isDisabled("#flashStart"));
    }
    await click('[data-devtab="params"]');
    await click('.rail-btn[data-page="workbench"]');
    const cdp=await page.context().newCDPSession(page);
    await cdp.send("Emulation.setDeviceMetricsOverride",{width:1080,height:660,deviceScaleFactor:1,mobile:false});
    await snap("compact");
    for (const el of ["#btnQuickConnect","#btnFocEnableTop","#btnFocStopTop","#btnFocEstopTop","#btnToggleTheme","#wbWorkspace","#koToolsBtn"]){
      const b=await page.locator(el).boundingBox();
      assert.ok(b && b.x>=0 && b.x+b.width<=1081,el+" must remain accessible");
    }
    await cdp.send("Emulation.clearDeviceMetricsOverride");
    await cdp.detach();await sleep(300);
    await click("#koReplayBtn");await page.waitForSelector("#koReplay:popover-open #btnReplayCsv");
    await page.keyboard.press("Escape");
    await click("#koToolsBtn");await page.waitForSelector("#koTools:popover-open #btnWbAddPage");
    await page.keyboard.press("Escape");
    for (const section of ["about","control","conn","lab","config","terminal"]){
      await click('.rail-btn[data-page="'+section+'"]');
      await snap(section);
      if(section==="lab"){
        const lab=page.locator("#canvasOverlay"), rect=await lab.boundingBox();
        for(const ratio of [.25,.75]){
          const [dx,dy]=await lab.evaluate((el,f)=>{
            const s=el._probe.series[0];
            const i=Math.floor(s.t.length*f);
            return [s.xOf(s.t[i]),s.yOf(s.y[i])];
          },ratio);
          await page.mouse.dblclick(rect.x+dx,rect.y+dy,{button:"left",delay:25});
          await sleep(150);
        }
        const values=await lab.getAttribute("aria-description");
        console.log("Analysis",values);
        assert.match(values,/X .* ms Y .* · X .* ms Y /);
        await snap("lab-probe");
        await page.keyboard.down("Control");
        await page.mouse.dblclick(rect.x+rect.width*.4,rect.y+rect.height*.5,{button:"left"});
        await page.keyboard.up("Control");
        await sleep(180);
        assert.equal(await lab.getAttribute("aria-description"),"");
      }
    }
    for(const id of ["workbench","scope"]) {
      await click('[data-page="'+id+'"].rail-btn');
      const root="#page-"+id+" .sc-chart";
      const chart=page.locator(root).first();
      const chip=chart.locator(".sc-chip").first();
      await chip.waitFor();
      if (id==="scope") await snap("scope");
      if (id==="workbench") {
        const active = await chart.locator('.sc-chip[aria-pressed="true"]').count();
        assert.equal(active,3,"default workbench speed signals");
      }
      const initial=await chip.getAttribute("data-signal");
      await chip.click();await sleep(160);
      assert.equal(await chart.locator('.sc-chip[data-signal="'+initial+'"]:visible').count(),0);
      await chart.locator(".sc-overlay").click({button:"right"});
      await page.getByText("选择显示通道…",{exact:true}).click();
      await page.check('.fs-channel-list input[value="'+initial+'"]');
      await click(".fs-channel-list header button");
      await chart.locator('.sc-chip[data-signal="'+initial+'"]').waitFor();
      const surface=chart.locator(".sc-overlay");
      // Let the popover close and the chart finish its queued resize before sampling pixels.
      await surface.evaluate(()=>new Promise(done=>requestAnimationFrame(()=>requestAnimationFrame(()=>requestAnimationFrame(()=>done())))));
      const box=await surface.boundingBox(), x=box.x+box.width*.61,y=box.y+box.height*.4;
      const mouse=page.mouse;
      const [a,b,blank]=await chart.locator(".sc-base").evaluate(el=>{
        const {width:w,height:h}=el.getBoundingClientRect();
        const px=el.width/w,py=el.height/h,ctx=el.getContext("2d");
        const nav=h>=116?Math.min(40,Math.floor(h*.17)):0;
        const end=h-22-nav;
        const point=frac=>{
          const x=60+(w-72)*frac;
          const buf=ctx.getImageData(Math.round(x*px),0,1,el.height).data;
          let peak=0,y=0;
          for(let j=Math.round(12*py);j<(end-3)*py;j++) {
            const rgb=buf.slice(4*j,4*j+3),d=Math.max(...rgb)-Math.min(...rgb);
            if(d>peak){peak=d;y=j/py;}
          }
          return [x,y];
        };
        return [point(.258),point(.749),[60+(w-72)*.66,(10+end)*.5]];
      });
      const probe=async ([dx,dy])=>{await mouse.dblclick(box.x+dx,box.y+dy,{button:"left",delay:20});await sleep(170)};
      const read=()=>surface.getAttribute("aria-description");
      await probe(a);
      await page.waitForFunction(el=>el.getAttribute("aria-description")?.startsWith("T1 "),await surface.elementHandle());
      console.log(id,"point 1",a,await read());
      assert.match(await read(),/^T1 .+ X [\d.]+ ms Y /);
      await probe(b);
      await page.waitForFunction(el=>el.getAttribute("aria-description")?.includes("T2 "),await surface.elementHandle());
      console.log(id,"point 2",b,await read());
      assert.match(await read(),/T2 .+ X [\d.]+ ms Y /);
      assert.equal(await chart.locator(".sc-delta").isVisible(),false);
      assert.equal(await page.locator(".sc-menu").count(),0);
      await mouse.move(box.x-6,box.y-8);await snap(id+"-probe");
      assert.doesNotMatch(await page.locator(root+" .sc-delta").nth(1).innerText(),/RPM/);
      if(id==="workbench"){
        await click("#btnToggleTheme");
        await snap("glass-probe");
        await click("#btnToggleTheme");
        await sleep(300);
      }
      if(await page.innerText("#lblPause")==="冻结")await click("#btnPause");
      await sleep(120);
      const beforeBlank=await read();
      await probe(blank);
      assert.notEqual(await read(),beforeBlank);
      assert.match(await read(),/^T1 .* X .* ms Y /);
      assert.equal(await page.innerText("#lblPause"),"返回实时");
      console.log("PASS",id,"blank double click snaps to nearest sample in frozen viewport");
      await page.keyboard.down("Control");await probe(blank);await page.keyboard.up("Control");
      console.log("clear",blank,await read());
      assert.equal(await read(),"");
      assert.equal(await chart.locator(".sc-delta").isVisible(),false);
      await surface.evaluate(el=>el.addEventListener("contextmenu",()=>{
        const t=performance.now();
        requestAnimationFrame(()=>{if(document.querySelector(".sc-menu"))el.dataset.menuMs=String(performance.now()-t);});
      },{once:true,capture:true}));
      await mouse.click(x,y,{button:"right"});await page.waitForSelector(".sc-menu");
      assert.equal(await read(),"");
      await page.waitForFunction(()=>document.querySelector(".page-view.active .sc-overlay[data-menu-ms]"),null,{timeout:1200});
      console.log(id,"right click to frame with menu, ms",await surface.getAttribute("data-menu-ms"));
      await page.keyboard.press("Escape");
      await mouse.move(x,y);
      await chart.evaluate(el=>{
        const delta=el.querySelector(".sc-delta");
        window.addEventListener("keydown",()=>{
          const start=performance.now();
          const observer=new MutationObserver(()=>{
            if(!delta.hidden) {
              el.dataset.cursorMs=String(performance.now()-start);
              observer.disconnect();
            }
          });
          observer.observe(delta,{attributes:true,attributeFilter:["hidden"]});
        },{once:true,capture:true});
      });
      await page.keyboard.press("c");
      await chart.locator(".sc-delta").waitFor({state:"visible"});
      console.log(id,"C keydown to visible delta, ms",await chart.getAttribute("data-cursor-ms"));
      await page.keyboard.press("x");
      await chart.locator(".sc-delta").waitFor({state:"hidden"});
      await page.keyboard.press("=");
      assert.equal(await page.innerText("#lblPause"),"返回实时");
      await page.keyboard.press("ArrowRight");
      await page.keyboard.press("-");
      await page.keyboard.press("l");
      await page.keyboard.down("Space");
      await page.keyboard.down("Space");
      await page.keyboard.up("Space");
      assert.equal(await page.innerText("#lblPause"),"返回实时");
      await page.keyboard.press("Space");
      assert.equal(await page.innerText("#lblPause"),"冻结");
      await page.keyboard.press("Shift+/");
      await page.waitForSelector("#keysHelp[open]");
      await page.keyboard.press("g");
      assert.equal(await page.locator(".sc-expanded").count(),0);
      const centered=await page.evaluate(()=>{
        const r=document.getElementById("keysHelp").getBoundingClientRect();
        return Math.abs(r.left+r.width/2-innerWidth/2)<2 && Math.abs(r.top+r.height/2-innerHeight/2)<2;
      });
      assert.ok(centered,"shortcut dialog is centered");
      if(id==="scope")await snap("shortcuts");
      await page.keyboard.press("Escape");
      await page.waitForSelector("#keysHelp",{state:"hidden"});
      await page.keyboard.press("f");
      await sleep(200);
      await page.keyboard.press("b");
      await chart.locator('[data-action=box][aria-pressed=true]').waitFor({state:"attached"});
      await page.keyboard.press("Escape");
      await chart.locator('[data-action=box][aria-pressed=false]').waitFor({state:"attached"});
      await page.keyboard.press("m");
      await page.waitForSelector('.scope-lab section[data-page="measure"]');
      await page.keyboard.press("m");
      await page.waitForSelector('.scope-lab',{state:"hidden"});
      const collapsed=()=>page.locator("#rightDrawer").evaluate(el=>el.classList.contains("collapsed"));
      const old=await collapsed();
      await page.keyboard.press("Tab");
      assert.equal(await collapsed(),!old);
      await page.keyboard.press("Tab");
      assert.equal(await collapsed(),old);
      await sleep(240);
      console.log("PASS",id,"cursor, clear, zoom, pan, live, box, measure, drawer, repeat guard and shortcuts");
      await surface.evaluate(el=>{
        el.addEventListener("wheel",()=>{
          const start = performance.now();
          requestAnimationFrame(()=>el.dataset.wheelMs=(performance.now()-start).toFixed(2));
        }, {once:true});
      });
      await mouse.wheel(0,-140);await sleep(240);
      console.log(id,"wheel event to next animation frame, ms",await surface.getAttribute("data-wheel-ms"));
      assert.equal(await page.locator("#lblPause").innerText(),"返回实时");
      await mouse.down(); await mouse.move(x+90,y,{steps:8}); await mouse.up();
      await sleep(180);
      await page.keyboard.down("Shift");await mouse.move(x-170,y-20);await mouse.down();
      await mouse.move(x+20,y+45,{steps:8});await mouse.up();await page.keyboard.up("Shift");
      await snap(id+"-zoom");
      await page.keyboard.press("Control+z");
      await page.keyboard.press("Control+y");
      await page.keyboard.press("f");
      await sleep(300);
      assert.equal(await page.locator("#lblPause").innerText(),"冻结");
      await page.keyboard.press("g");
      await page.waitForSelector(".sc-expanded"); await page.keyboard.press("Escape");
      await page.waitForSelector(".sc-expanded",{state:"detached"});
      await chart.locator('[data-action="menu"]').click();
      await page.locator(".sc-menu button").filter({hasText:"分层排列"}).click();
      await sleep(200);
      await chart.locator('[data-action="menu"]').click();
      await page.locator(".sc-menu button").filter({hasText:"共享 Y 轴"}).click();
      console.log("PASS",id,"visibility, wheel, pan, selection, reset, fullscreen, stacked and shared axes");
    }
    await click('.rail-btn[data-page="workbench"]');
    await click("#wbHardware");
    await page.waitForSelector(".wb-read-hw");
    await click(".wb-read-hw");
    assert.match(await page.locator(".wb-startup").innerText(),/未连接/);
    await click(".wb-diag");
    await click(".wb-reinit");
    assert.match(await page.locator(".wb-hw-status").innerText(),/JustFloat/);
    assert.equal(await page.locator(".wb-tune-send:disabled").count(),3);
    await snap("hardware");
    await click('[data-wb-page="wb_main"]');
    console.log("PASS hardware workspace, disconnected query and parameter gating");
    const openPicker = async (index=0)=>{
      await page.locator(".page-view.active .sc-channels").nth(index).click();
      const panel = page.locator(".fs-channel-list:popover-open");
      await panel.waitFor();
      assert.equal(await panel.locator('input[value^="CH"]').count(),12);
      return panel;
    };
    const closePicker = ()=>click(".fs-channel-list header button");
    const pickGroup = async i=>{
      const sel = '#fsGroups [data-group="grp_'+i+'"]';
      await click(sel);
      await page.waitForSelector(sel+'[aria-pressed=true]:enabled');
      await page.waitForSelector(".page-view.active .sc-chip");
      assert.equal(await page.inputValue("#selMode"),"grp_"+i);
    };
    const ch11 = '.fs-channel-list input[value="CH11"]';
    for(const id of ["workbench","scope"]) {
      await click('[data-page="'+id+'"].rail-btn');
      await openPicker(1);
      await page.check(ch11);
      await closePicker();
      let panel=await openPicker();
      assert.equal(await page.isChecked(ch11),false);
      await page.check(ch11);
      if (id==="scope") await snap("channels");
      await closePicker();
      panel=await openPicker(1);
      assert.ok(await page.isChecked(ch11));
      await panel.getByText("全选",{exact:true}).click();
      assert.equal(await panel.locator('input[value^="CH"]:checked').count(),12);
      await panel.getByText("全不选",{exact:true}).click();
      assert.equal(await panel.locator("input:checked").count(),0);
      await panel.getByText("本图推荐",{exact:true}).click();
      await closePicker();
      await openPicker();
      assert.ok(await page.isChecked(ch11));
      await closePicker();
      console.log("PASS",id,"independent 12-channel selection, duplicate signals, presets");
    }
    for (const i of [0,1,2,4,5,6,7,3]) {
      await pickGroup(i);
      const panel = await openPicker();
      assert.match(await panel.locator("strong").textContent(),new RegExp("组 *"+i));
      if (i===3) assert.ok(await page.isChecked(ch11));
      await closePicker();
    }
    for(const id of ["workbench","scope"]) {
      await click('[data-page="'+id+'"].rail-btn');
      const panel=await openPicker();
      assert.ok(await page.isChecked(ch11));
      await panel.getByText("本图推荐",{exact:true}).click();
      await closePicker();
    }
    console.log("PASS 8 groups x 12 channels and per-chart layout restore");
    await click('[data-lab="measure"]');
    await click('.scope-lab [data-do="measure"]');
    await page.waitForSelector('[data-el="stats"] :first-child');
    console.log("Measurement",await page.locator('[data-el="stats"]').innerText());
    await snap("measure");
    await click('.scope-lab [data-do="close"]');
    await click("#btnPause"); await sleep(250);
    assert.equal(await page.locator("#lblPause").innerText(),"返回实时");
    await click("#btnLive");
    await page.selectOption("#timePreset","20");
    await sleep(230);
    assert.equal(await page.inputValue("#timePreset"),"20");
    await click("#btnToggleTheme");await snap("dark");
    const palette=await page.evaluate(()=>{
      const style=getComputedStyle(document.documentElement);
      return ["--bg-card","--text-primary"].map(name=>style.getPropertyValue(name).trim());
    });
    assert.deepEqual(palette,["#222d40","#f1f4f9"]);
    await click("#btnToggleTheme");await snap("light");
    await click('.rail-btn[data-page="workbench"]');
    const workspace=async i=>{
      await page.selectOption("#wbWorkspace",String(i));
      await page.waitForSelector('#fsGroups [data-group="grp_'+i+'"][aria-pressed=true]:enabled');
      await sleep(160);
      assert.equal(await page.inputValue("#wbWorkspace"),String(i));
    };
    for(const i of [0,1,2,5,6,7,4]){
      await workspace(i);
      assert.ok(await page.locator(".cmd-row").count()>=4);
    }
    const angle=page.locator('.cmd-row[data-cid="87"] input');
    await angle.fill("90");
    await page.selectOption('.cmd-row[data-cid="87"] select',"rad");
    assert.ok(Math.abs(Number(await angle.inputValue())-Math.PI/2)<1e-9);
    await click("#wbCmdLibrary");
    assert.equal(await page.locator(".cmd-list button").count(),65);
    await snap("command-library");
    await page.fill('.cmd-editor input[type="search"]',"POS_TGT");
    assert.equal(await page.locator(".cmd-list button").count(),1);
    await click(".cmd-list button");
    await click(".cmd-editor [data-save]");
    await page.waitForSelector(".cmd-tile");
    await sleep(220);
    await workspace(3);
    assert.equal(await page.locator(".cmd-tile").count(),0);
    await click("#wbCustom");
    await page.fill(".cmd-editor [data-title]","Loopback");
    await page.keyboard.press("g");
    assert.equal(await page.locator(".sc-expanded").count(),0);
    await page.keyboard.press("Backspace");
    await page.fill(".cmd-editor [data-template]","A5 {addr:u8} {value:i16be} {value:f32le} 5A");
    await page.fill('.cmd-editor input[data-key="addr"]',"300");
    assert.ok(await page.isDisabled(".cmd-editor [data-save]"));
    await page.fill('.cmd-editor input[data-key="addr"]',"12");
    await page.fill('.cmd-editor input[data-key="value"]',"-2");
    assert.equal(await page.innerText(".cmd-editor .cmd-preview"),"9 字节 A5 0C FF FE 00 00 00 C0 5A");
    await page.fill('.cmd-editor input[data-key="value"]',"258");
    await snap("template");
    await click(".cmd-editor [data-save]");
    await page.waitForSelector(".cmd-tile");
    await sleep(220);
    await workspace(4);
    assert.match(await page.innerText(".cmd-tile .cmd-preview"),/FF FE 57/);
    await workspace(3);
    assert.match(await page.innerText(".cmd-tile .cmd-preview"),/A5 0C 01 02/);
    for (const [kind,pattern] of [["slider","11 {value:u8}"],["toggle","12 {value:u8}"],["button","AA 55 77"]]) {
      await click("#wbCustom");
      await page.fill(".cmd-editor [data-template]",pattern);
      await page.selectOption(".cmd-editor [data-kind]",kind);
      if(kind==="toggle") await page.fill(".cmd-editor [data-max]","1");
      await click(".cmd-editor [data-save]");
      await sleep(240);
    }
    assert.equal(await page.locator(".cmd-tile").count(),4);
    assert.equal(await page.locator(".wb-page-tab.active").getAttribute("data-wb-page"),"wb_main");
    await page.locator('.cmd-tile input[type="range"]').press("ArrowRight");
    await page.locator('.cmd-tile input[type="checkbox"]').check();
    assert.equal(await page.locator(".cmd-tile .cmd-preview").nth(1).innerText(),"11 01");
    assert.equal(await page.locator(".cmd-tile .cmd-preview").nth(2).innerText(),"12 01");
    assert.equal(await page.locator(".cmd-tile .cmd-preview").nth(3).innerText(),"AA 55 77");
    await snap("custom-controls");
    console.log("PASS 8 workspace presets, angle conversion, 65 commands, field validation, group isolation and 4 widget types");
    await click('.rail-btn[data-page="scope"]');
    await click('[data-lab="record"]');
    await page.locator('[data-el="hz"]').fill("5000");
    await click('[data-do="configure"]');
    await sleep(200);await click('.scope-lab [data-do="close"]');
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
      await click(".cmd-tile .cmd-send");
      await sleep(200);
      assert.equal(commands.length,1);
      assert.equal(commands.shift().toString("hex"),"a50c0102000081435a");
      console.log("PASS exact 9-byte UDP custom frame, no automatic transmit");
      await click('.rail-btn[data-page="scope"]');
      await page.selectOption("#timePreset","100");
      const chip=page.locator('#page-scope .sc-chart .sc-chip[data-signal="CH0"]').first();
      await chip.click();await sleep(200);
      const live=page.locator("#page-scope .sc-base").first(), liveBox=await live.boundingBox();
      const [dx,dy]=await live.evaluate(el=>{
        const w=el.width,h=el.height,x=Math.round(w*.56);
        const buf=el.getContext("2d").getImageData(x,0,1,h).data;
        let peak=0,y=0;
        for(let j=14;j<h-66;j++){
          const rgb=buf.slice(4*j,4*j+3),d=Math.max(...rgb)-Math.min(...rgb);
          if(d>peak){peak=d;y=j;}
        }
        return [x*el.clientWidth/w,y*el.clientHeight/h];
      });
      await page.mouse.dblclick(liveBox.x+dx,liveBox.y+dy,{button:"left",delay:20});
      await sleep(220);
      const overlay=page.locator("#page-scope .sc-overlay").first();
      const beforeProbe=await overlay.getAttribute("aria-description");
      console.log("UDP probe",beforeProbe);
      assert.match(beforeProbe,/^T1 .* ms Y /);
      await stream(10);
      await sleep(220);
      assert.equal(await overlay.getAttribute("aria-description"),beforeProbe);
      await page.keyboard.down("Control");
      await page.mouse.dblclick(liveBox.x+120,liveBox.y+20,{button:"left"});
      await page.keyboard.up("Control");
      await sleep(300);
      assert.equal(await frames(),1500);
      assert.equal(await chip.isVisible(),false);
      assert.equal(await page.locator("#lblPause").innerText(),"返回实时");
      await click('[data-lab="trigger"]');
      await page.locator('[data-el="threshold"]').fill("600");
      await click('[data-do="arm"]');
      await stream(70);await sleep(450);
      const trigger = await page.locator('[data-el="triggerStatus"]').innerText();
      console.log("Live",trigger,"frames",await frames());
      assert.match(trigger,/已触发/);
      await snap("trigger");
      await click('.scope-lab [data-do="close"]');
      await openPicker();await page.check('.fs-channel-list input[value="CH0"]');await closePicker();
      await click("#btnFitAll");
      await sleep(300);
      assert.equal(await frames(),5000);
      assert.equal(await chip.getAttribute("aria-pressed"),"true");
      await click('[data-lab="measure"]');
      await click('[data-do="measure"]');
      await sleep(420);
      const stats = await page.locator('[data-el="stats"]').innerText();
      console.log("Restored",stats);
      assert.match(stats,/5000 点/);assert.match(stats,/300/);assert.match(stats,/900/);
      await click('.scope-lab [data-do="close"]');
      await pickGroup(2);await sleep(550);
      assert.equal(await page.inputValue("#selMode"),"grp_2");
      assert.equal(await frames(),0);
      // Pace the loopback source to 50 frames per 10 ms, independent of timer granularity.
      const before=performance.now();
      const rates=[];
      for(let i=0;i<500;i++){
        await stream(1,Math.max(0, Math.round(before+(i+1)*10-performance.now())));
        if ([150,270,370,480].includes(i)) rates.push(await page.locator("#sbFPS").textContent());
      }
      console.log("UDP 25000 frames elapsed ms",Math.round(performance.now()-before),"viewport updates",rates);
      await sleep(350);
      assert.equal(await frames(),25000);
      const ids=[2,0,1,3,4,5,6,7];
      for(const i of ids.slice(1)) {
        await pickGroup(i);
        if(i!==4) continue;
        await click('.rail-btn[data-page="workbench"]');
        await click('[data-wb-page="wb_main"]');
        const buf=Buffer.alloc(52*40);
        for(let j=0;j<60;j++){
          for(let k=0;k<40;k++) {
            const t=(j*40+k)/5000,tgt=t<0.08?0.2:Math.PI/2;
            const ref=0.2+(Math.PI/2-0.2)*Math.min(1,Math.max(0,(t-.08)*10));
            const actual=ref-(t>0.08?0.08*Math.sin((t-.08)*82)*Math.exp(-(t-.08)*6):0);
            const rpm=t>0.08 && t<0.18 ? 131 : 0;
            [tgt,ref,actual,tgt-actual,rpm,rpm+Math.sin(100*t),.1,3.0,80,300,5,0].forEach((v,q)=>buf.writeFloatLE(v,52*k+q*4));
            buf.writeUInt32LE(0x7f800000,52*k+48);
          }
          await new Promise((resolve,reject)=>udp.send(buf,udpPort,"127.0.0.1",e=>e?reject(e):resolve()));
          await sleep(2);
        }
        await click("#btnFitAll");
        await sleep(300);
        await angle.fill("1");
        await snap("position");
        page.once("dialog",dialog=>dialog.accept());
        await click('.cmd-row[data-cid="87"] .cmd-send');
        await sleep(250);
        const positionFrame=commands.pop();
        assert.equal(positionFrame.subarray(0,3).toString("hex"),"fffe57");
        assert.ok(Math.abs(positionFrame.readFloatLE(3)-Math.PI/180)<1e-8);
        console.log("PASS 1 degree sent as 0.01745329 rad via 0x57");
        await click('.rail-btn[data-page="scope"]');
      }
      await sleep(200);
      assert.equal(commands.length,ids.length);
      for (const [k,buf] of commands.entries()) {
        assert.equal(buf.length,7);
        assert.equal(buf.subarray(0,3).toString("hex"),"fffe31");
        assert.equal(buf.readFloatLE(3),ids[k]);
      }
      console.log("PASS 8 live UDP report commands, 0x31 only",ids.join(","));
      // Keep a non-empty last segment so loading an older recording exercises the confirmation.
      await stream(2);
      await sleep(320);
      assert.equal(await frames(),100);
      const recStatus=(action="status")=>page.evaluate(action=>window.__TAURI__.core.invoke("record_action",{args:{action}}),action);
      const firstId=(await recStatus()).active_id;
      assert.ok(firstId);
      await click("#btnPause");
      await click("#btnCursors");
      await click("#btnClear");
      await page.waitForFunction(()=>document.querySelector("#sbFrames").textContent.replace(/[^0-9]/g,"")==="0");
      assert.equal(await page.innerText("#lblQuickConn"),"已连接");
      assert.equal(await page.locator("#page-scope .sc-delta:visible").count(),0);
      await snap("clear");
      await stream(4);await sleep(250);
      const second=await recStatus();
      assert.equal(second.buffered_frames,200);
      assert.equal(second.full_t_min,0);
      assert.ok(second.active_id && second.active_id!==firstId);
      await click('.rail-btn[data-page="workbench"]');
      await page.keyboard.press("Control+Delete");
      await sleep(250);
      assert.equal(await frames(),0);
      await stream(2);await sleep(260);
      assert.equal(await frames(),100);
      const recordList=(await recStatus("list")).records;
      assert.ok(recordList.some(r=>r.id===firstId && r.frames===100));
      assert.ok(recordList.some(r=>r.id===second.active_id && r.frames===200));
      assert.equal(commands.length,ids.length);
      console.log("PASS clear during live capture: scope button, workbench Ctrl+Delete, 0 ms restart, saved history and no TX");
      await click('.rail-btn[data-page="terminal"]');
      await new Promise((resolve,reject)=>udp.send(Buffer.from("clear-print-fixture\n".repeat(36)),udpPort,"127.0.0.1",e=>e?reject(e):resolve()));
      await page.waitForFunction(()=>document.querySelector("#consoleOutput").textContent.includes("clear-print-fixture"));
      await page.keyboard.press("Control+Delete");
      await page.waitForFunction(()=>!document.querySelector("#consoleOutput").textContent.includes("clear-print-fixture"));
      assert.equal(await frames(),100);
      console.log("PASS terminal Ctrl+Delete clears only printed text");
      // Only the diagnostic event is a fixture. The 12 captured columns and slice file use live loopback input.
      const liveStatus=await recStatus(), currentProfile=await savedProfile();
      const faultEvent=page.evaluate(async({status,group})=>{
        const call=args=>window.__TAURI__.core.invoke("record_action",{args});
        const item={kind:"fault",id:Date.now()+"-4310",time:Date.now(),name:"测试 · 急停锁存",report:{group,rows:[]}};
        const result=await call({action:"journal_save",item,epoch:status.active_epoch,segment:status.segment_seq,at:status.full_t_max});
        await call({action:"journal_delete",id:item.id});
        return result;
      },{status:liveStatus,group:Number(currentProfile.operating_mode.split("_")[1])});
      await sleep(100);await stream(10);
      const archived=await faultEvent;
      assert.ok(archived.wave,JSON.stringify(archived));
      assert.ok(archived.wave.after>0 && archived.wave.before>0);
      assert.equal(archived.wave.count,600);
      const file=fs.readFileSync(path.join(scratch,"portable_data","slices",archived.wave.id+".fslice"));
      const size=file.readUInt32LE(8), meta=JSON.parse(file.subarray(12,12+size).toString());
      assert.equal(meta.channel_keys.length,12);
      assert.equal(file.length,12+size+600*(8+12*4));
      const bundle=await page.evaluate(sliceId=>window.__TAURI__.core.invoke("get_analysis_run_cmd",{sliceId,maxSamples:16384}),archived.wave.id);
      assert.equal(bundle.channels.length,12);
      assert.equal(bundle.channels.find(c=>c.key==="CH11").data.length,600);
      assert.equal(bundle.channels.find(c=>c.key==="CH11").data.at(-1),500);
      assert.equal(commands.length,ids.length);
      console.log("PASS loopback fault capture: 12 channels, 600 samples, before and after trigger, no TX");
      await click('.rail-btn[data-page="scope"]');
      await click('[data-group="custom_8"]');
      await page.waitForSelector('[data-group="custom_8"][aria-pressed=true]');
      const expanded=Buffer.alloc(68*50);
      for(let i=0;i<50;i++){
        for(let j=0;j<16;j++)expanded.writeFloatLE(j+.25,i*68+4*j);
        expanded.writeUInt32LE(0x7f800000,68*i+64);
      }
      await new Promise((resolve,reject)=>udp.send(expanded,udpPort,"127.0.0.1",e=>e?reject(e):resolve()));
      await sleep(350);
      const snap16=await page.evaluate(()=>window.__TAURI__.core.invoke("get_viewport",{pixelWidth:800,includeAll:true}));
      assert.equal(snap16.live_channel_count,16);
      assert.equal(snap16.buffered_frames,50);
      for(let i=0;i<16;i++)assert.equal(snap16.channel_vals["CH"+i],i+.25);
      assert.equal(commands.length,ids.length);
      console.log("PASS live switch 12 to 16, CH0..15 exact, no transmit on local bind");
      await click("#btnQuickConnect");await sleep(410);
      await click('[data-lab="history"]');
      const records=page.locator('[data-el="records"] [data-do="edit"]');
      await records.first().waitFor();
      assert.ok(await records.count() >=2);
      await snap("records");
      await records.last().click();
      await page.locator('[data-el="note"]').fill("loopback capture");
      await click('[data-do="note"]');await sleep(240);
      await click('[data-do="load"]');
      await click('.scope-lab-confirm button[value="ok"]');
      await sleep(550);
      assert.equal(await frames(),5000);
      await click('[data-do="forward"]');
      await sleep(250);
      assert.match(await page.locator('[data-el="position"]').innerText(),/0\.2\s*ms/);
      console.log("PASS live UDP, hidden capture, freeze, trigger, restored waveform, group split, reopen, frame step");
    } finally {udp.close();}
    await click('.scope-lab [data-do="close"]');
    await click('.rail-btn[data-page="workbench"]');
    await click("#koToolsBtn");
    await click("#btnWbAddPage");
    if(await page.isVisible("#koTools"))await click("#koToolsBtn");
    for(const kind of ["gauge","bar","toggle","slider","button","readout"]){
      await click("#wbCustom");
      await click('.cmd-editor [data-tool="'+kind+'"]');
      if(kind==="gauge"){
        await page.fill(".cmd-editor [data-cols]","5");
        await page.fill(".cmd-editor [data-rows]","4");
        await snap("gauge-editor");
      }
      await click(".cmd-editor [data-save]");
      await sleep(240);
    }
    await snap("instruments");
    await page.waitForSelector(".wb-tile-gauge canvas");
    await page.waitForSelector('.cmd-tile [role="switch"]');
    assert.ok((await page.locator('.cmd-tile input[type="range"]').count())>0);
    await click('.cmd-tile [role="switch"]');
    await click(".wb-tile-gauge .wb-tile-menu-btn");
    await page.getByText("设置尺寸…",{exact:true}).first().click();
    await page.fill("#wbCols","4");await page.fill("#wbRows","3");
    await click("#wbModalOk");
    await sleep(200);
    console.log("PASS editable controls, gauges and switch");
    await click("#btnLockLayout");
    const gaugeTile=page.locator(".wb-tile-gauge").first();
    const [gw,gh]=await cell();
    const initialGauge=await gaugeTile.boundingBox();
    for(const dir of ["w","n","e","s","nw","sw","ne","se"]){
      const dx=dir.includes("w")?gw:dir.includes("e")?-gw:0;
      const dy=dir.includes("n")?gh:dir.includes("s")?-gh:0;
      await dragGrip(gripOf(gaugeTile,dir),dx,dy);
      const b=await gaugeTile.boundingBox();
      assert.ok(Math.abs(initialGauge.width-b.width-Math.abs(dx))<1 && Math.abs(initialGauge.height-b.height-Math.abs(dy))<1,dir);
      await dragGrip(gripOf(gaugeTile,dir),-dx,-dy);
      assert.deepEqual(await gaugeTile.boundingBox(),initialGauge);
    }
    await click("#btnLockLayout");
    console.log("PASS gauge mouse resize from all eight handles");
    await click(deviceTab);
    // Offline board fixture exercises view/editor and confirmation flows only.
    await page.evaluate(()=>{
      const el=document.querySelector("#page-device");el.replaceWith(el.cloneNode(true));
      document.getElementById("devGroups").replaceChildren();document.getElementById("devRows").replaceChildren();
      const sim=window.TuneList.map(f=>({cur_kp:15.042,cur_ki:0.756,spd_kp:.0012,spd_ki:.036,spd_iq_max:Math.fround(.8),lp:500,ang_kp:480,ang_rpm_th:30,ang_spd_max:300,pos_kp:480,pos_vmax:60,pos_acc:900,DC:24,Rs:5.35,Ls:.00532,Pole:14,Ts:.00005})[f.key]??f.min??0);
      window.ops=[];
      window.fakeBoard=window.createDevice({invoke:async(cmd,args)=>{
        if(cmd==="record_action")return window.__TAURI__.core.invoke(cmd,args);
        if(cmd!=="tune_board")throw Error("unexpected command");
        window.ops.push(args.action);
        if(args.action==="ram")sim.splice(0,29,...args.values);
        return {version:"3.0.0",values:sim.slice(),stopped:true,stored:args.action==="flash",matched:args.action==="flash",generation:1};
      },listen:()=>{},switchPage:()=>{},cancelReconnect:()=>{},ports:[]});
      window.fakeBoard.link(true,99);
    });
    await click("#devRead");
    await click("#devSnapshot");
    await page.fill("#jrName","速度环 · 空载基线");
    await click("#jrSave");
    await page.waitForSelector("#jrList button");
    await click('[data-devtab="params"]');
    await page.fill('[data-param="spd_kp"]',"99");assert.ok(await page.isDisabled("#devApply"));
    await page.fill('[data-param="spd_kp"]',"0.002");assert.ok(await page.isDisabled("#devSave"));
    await snap("params-simulated");
    await click("#devApply");await click("#devConfirm [data-yes]");
    await click("#devSave");await click("#devConfirm [data-no]");
    assert.deepEqual(await page.evaluate(()=>window.ops),["read","ram"]);
    await click("#devSave");await click("#devConfirm [data-yes]");
    assert.deepEqual(await page.evaluate(()=>window.ops),["read","ram","flash"]);
    await click("#devSnapshot");
    await page.fill("#jrName","速度环 · 增益调整");
    await click("#jrSave");
    await page.waitForFunction(()=>document.querySelectorAll("#jrList button").length===2);
    await page.locator("#jrList button").last().click();
    await page.selectOption("#jrBase","live");
    assert.equal(await page.innerText("#jrCount"),"1 项不同");
    assert.equal(Number(await page.locator("#jrRows tr.changed td").nth(3).innerText()),-0.0008);
    await page.locator("#jrList button").last().hover();
    assert.ok(await page.locator('#jrList [aria-pressed=true]').evaluate(el=>{
      const rgb=s=>s.match(/\d+/g).slice(0,3).map(Number);
      const css=getComputedStyle(el), bg=rgb(css.backgroundColor);
      return rgb(css.color).reduce((n,c,i)=>n+Math.abs(c-bg[i]),0)>260;
    }));
    await snap("journal");
    await page.check("#jrDiff");
    assert.equal(await page.locator("#jrRows tr").count(),1);
    await click("#jrStage");
    assert.equal(await page.inputValue('[data-param="spd_kp"]'),"0.0012");
    assert.ok(await page.isDisabled("#devSave"));
    assert.deepEqual(await page.evaluate(()=>window.ops),["read","ram","flash"]);
    await click("#devReset");
    await page.evaluate(async()=>{
      const r={epoch:99,mode:0,state:0,group:3,step:1,driver:3,reason:10,flags:2,
        rows:[["启动","驱动配置"],["驱动配置","供电档位"],["PE14 READY","高"],["PE15 nFAULT","低"],["最近停机","初始化失败"],["板端组","3"]]};
      await window.fakeBoard.hardware(r);
      await window.fakeBoard.hardware(r);
    });
    await click('[data-devtab="journal"]');
    await click("#jrFaults");
    assert.equal(await page.locator("#jrList button").count(),1);
    assert.match(await page.innerText("#jrWave"),/仅保存状态/);
    await page.uncheck("#jrDiff");
    await snap("fault");
    await click("#jrDelete");await click("#devConfirm [data-yes]");
    await page.waitForFunction(()=>!document.querySelector("#jrList button"));
    await click('[data-devtab="params"]');
    console.log("PASS snapshot compare, draft-only restore, fault deduplication, no-wave metadata, archive deletion");
    await page.evaluate(()=>window.fakeBoard.link(false,null));
    assert.equal(await page.innerText("#devVersion"),"未读取");
    assert.ok(await page.isDisabled("#devSave"));
    console.log("PASS simulated parameter UI, read/edit/RAM/Flash, cancellation and disconnect");
    assert.deepEqual(errors,[]);
    console.log("PASS measurement, freeze, 20 ms, light theme");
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
