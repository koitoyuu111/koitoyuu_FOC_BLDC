/* koitoyuu / 4310 — board values are always tied to one live USB session. */
window.createDevice=function({invoke,listen,switchPage,cancelReconnect,ports,queryHardware,openSlice,showToast}){
  const $=id=>document.getElementById(id), all=s=>document.querySelectorAll(s);
  const fields=window.TuneList, writable=fields.filter(f=>f.min!=null).length;
  const adjustable=fields.filter(f=>f.min!=null&&!f.reserved).length;
  const rawGroups=[...new Set(fields.map(p=>p.group))];
  const motorIdx=rawGroups.indexOf("电机参数");
  if(motorIdx>0)rawGroups.unshift(rawGroups.splice(motorIdx,1)[0]);
  const groups=["全部参数",...rawGroups,"已修改"];
  const idxOf=key=>fields.findIndex(f=>f.key===key);
  const iKp=idxOf("cur_kp"), iKi=idxOf("cur_ki"), iBw=idxOf("cur_bw"), iRs=idxOf("Rs"), iLs=idxOf("Ls"), iTs=idxOf("Ts");
  let epoch=null, streaming=false, busy=false, board=null, group=0;
  let mode="dap", image=null, flashing=false;
  const rows=[];
  function note(id,text,bad=false){$(id).textContent=text;$(id).classList.toggle("dev-bad",bad);}
  const msg=(text,bad)=>note("devMsg",text,bad);
  function ask(title,info,label){
    const d=$("devConfirm");
    d.querySelector("h3").textContent=title;
    d.querySelector("p").textContent=info;
    d.querySelector("[data-yes]").textContent=label;
    d.querySelector("[data-yes]").onclick=()=>d.close("yes");
    d.querySelector("[data-no]").onclick=()=>d.close("no");
    d.returnValue="";
    d.showModal();
    return new Promise(resolve=>{d.onclose=()=>resolve(d.returnValue==="yes");});
  }
  function tab(next){
    $("devJournal").hidden=next!=="journal";
    $("devParams").hidden=next!=="params";$("devFlash").hidden=next!=="flash";
    all("[data-devtab]").forEach(b=>b.setAttribute("aria-pressed",b.dataset.devtab===next));
  }
  all("[data-devtab]").forEach(b=>b.onclick=()=>tab(b.dataset.devtab));
  $("goFlash").onclick=()=>{switchPage("device");tab("flash");};
  $("devConn").onclick=()=>switchPage("conn");
  for(const [n,name] of groups.entries()){
    const b=document.createElement("button");
    b.className="btn";b.textContent=name;
    b.onclick=()=>{group=n;$("devSearch").value="";filter();};
    $("devGroups").append(b);
  }
  fields.forEach((f,i)=>{
    const tr=document.createElement("tr");
    const val=document.createElement("td");
    const input=document.createElement("input");
    const cell=(text)=>{const c=document.createElement("td");c.textContent=text;tr.append(c);return c;};
    const label=cell(f.name), sub=document.createElement("small");sub.textContent=f.group+"  /  "+f.key;label.append(sub);
    tr.append(val);
    const target=cell(f.reserved?"兼容保留 · 不参与控制":i<writable?"":"只读");
    if(i<writable&&!f.reserved){
      input.type="number";input.min=f.min;input.max=f.max;input.step=f.key.endsWith("_en")?1:"any";
      input.disabled=true;input.dataset.param=f.key;input.setAttribute("aria-label",f.name);
      input.oninput=()=>{
        if(board){
          const rs=rows[iRs]?.input.valueAsNumber, ls=rows[iLs]?.input.valueAsNumber, ts=board.values[iTs]||5e-5;
          if(f.key==="cur_bw" || f.key==="Rs" || f.key==="Ls"){
            const bw=rows[iBw]?.input.valueAsNumber;
            if(Number.isFinite(bw)&&bw>=20&&bw<=2000&&Number.isFinite(rs)&&rs>0&&Number.isFinite(ls)&&ls>0){
              if(iKp>=0)rows[iKp].input.value=fmt(Math.fround(2*Math.PI*bw*ls));
              if(iKi>=0)rows[iKi].input.value=fmt(Math.fround(2*Math.PI*bw*rs*ts));
            }
          }else if(f.key==="cur_kp" && iBw>=0){
            const kp=input.valueAsNumber;
            if(Number.isFinite(kp)&&Number.isFinite(ls)&&ls>1e-5){
              const bw=Math.max(20,Math.min(2000,kp/(2*Math.PI*ls)));
              rows[iBw].input.value=fmt(Math.fround(bw));
            }
          }
        }
        update();
      };
      target.append(input);
    }
    cell(f.unit||"—");cell(i<writable&&!f.reserved?f.min+" ～ "+f.max:"—");
    $("devRows").append(tr);rows.push({tr,val,input,f});
  });
  function filter(){
    const term=$("devSearch").value.trim().toLowerCase();
    Array.from($("devGroups").children).forEach((b,i)=>b.setAttribute("aria-pressed",i===group));
    for(const {tr,f} of rows){
      tr.hidden=!!((group && !(group===groups.length-1?tr.classList.contains("changed"):groups[group]===f.group))||
        !(f.name+f.key+f.group+f.unit).toLowerCase().includes(term));
    }
  }
  $("devSearch").oninput=()=>{group=0;filter();};
  function fmt(n){return String(+Number(n).toPrecision(8));}
  function render(){
    $("devVersion").textContent=board?"App "+board.version:"未读取";
    $("devStop").textContent=!board?"待确认":board.stopped?"已停机":"运行或受限";
    $("devStored").textContent=!board?"未读取":board.legacy?"已加载 3.0 记录 · 尚未另存":!board.stored?"暂无副本":("第 "+board.generation+" 版 · "+(board.matched?"一致":"与 RAM 不同"));
    rows.forEach(({val,input,f},i)=>{
      const n=board?.values[i];
      val.textContent=n==null?"—":window.CurveProbe.fmt(n);val.title=n==null?"":fmt(n);
      if(i<writable&&!f.reserved){
        // Preserve the original float on an untouched field.
        input.value=n==null?"":fmt(n);input.dataset.original=input.value;
      }
    });
    update();filter();
  }
  function edits(){
    const changed=[],values=[];
    let invalid=false;
    for(let i=0;i<writable;i++){
      const {input,tr}=rows[i];
      if(fields[i].reserved){values.push(board?.values[i]);continue;}
      const v=input.value===input.dataset.original?board?.values[i]:input.valueAsNumber;
      const dirty=!!board && Math.fround(v)!==Math.fround(board.values[i]);
      if(dirty)changed.push(i);
      const bad=dirty && (!Number.isFinite(v)||!input.validity.valid);
      if(bad)invalid=true;
      tr.classList.toggle("changed",dirty);tr.classList.toggle("invalid",bad);
      input.disabled=busy||!board;
      values.push(v);
    }
    return {changed,invalid,values};
  }
  function update(){
    const {changed,invalid}=edits();
    $("devCount").textContent=invalid?"有无效值":changed.length?changed.length+" 项待应用":adjustable+" 项可调 · "+(fields.length-adjustable)+" 项只读（含 2 项兼容保留）";
    $("devRead").disabled=busy;
    $("devSnapshot").disabled=busy||!board;
    journal.sync(board,busy);
    $("devReset").disabled=busy||!changed.length;
    $("devApply").disabled=busy||!board?.stopped||!changed.length||invalid;
    $("devSave").disabled=busy||!board?.stopped||!!changed.length||board.matched;
  }
  async function run(action){
    if(busy)return;
    if(epoch==null){msg("请先连接 4310 App 的 USB 串口，选择 JustFloat 协议。",true);return;}
    const ep=epoch, old=board;
    const {values,changed,invalid}=edits();
    if(action==="read" && changed.length && !await ask("重新读取","读取会替换尚未应用的修改。","重新读取"))return;
    if(action!=="read"){
      if(!old?.stopped||invalid)return;
      const ram=action==="ram";
      if(ram!==!!changed.length)return;
      const text=ram?changed.map(i=>fields[i].name+"    "+fmt(old.values[i])+" → "+values[i]+" "+fields[i].unit).join("\n")+
        "\n\n仅更新运行内存。请核对电机参数与增益后再使能。":
        "将当前 RAM 中的 "+adjustable+" 项整定值及 2 个兼容字段写入独立 Flash 页，下次上电自动加载。运动目标、使能状态、零点和齿槽表不写入此页。\n\n请保持停机和供电。";
      if(!await ask(ram?"应用 "+changed.length+" 项参数":"永久保存算法参数",text,ram?"确认应用到 RAM":"确认写入 Flash"))return;
    }
    if(ep!==epoch||old!==board)return;
    busy=true;update();msg("正在读取并核对板端数据…");
    try{
      const reply=await invoke("tune_board",{epoch:ep,action,before:old?.values.slice(0,writable)||[],values:action==="read"?[]:values,confirmed:action!=="read"});
      if(ep!==epoch)return;
      if(reply.values?.length!==fields.length||!reply.values.every(Number.isFinite))throw Error("应答数据不完整");
      board={...reply,readAt:Date.now()};render();
      for(const [id,i] of [["focInpCurBw",iBw],["focInpCurKp",iKp],["focInpCurKi",iKi]]){
        const input=$(id);
        if(input&&Number.isFinite(board.values[i]))input.value=fmt(board.values[i]);
      }
      const wbBw=$("wbCurBwInp");
      if(wbBw && iBw>=0 && Number.isFinite(board.values[iBw])) wbBw.value=fmt(Math.round(board.values[iBw]*10)/10);
      msg(action==="flash"?"已写入 Flash，板端回读一致。":action==="ram"?"RAM 已更新并回读。需要断电保留时，另点「永久写入 Flash」。":
        "读取成功 · "+new Date().toLocaleTimeString()+(reply.stopped?" · 保存前请核对全部参数。":" · 请停机后重新读取再修改。"));
    }catch(e){
      if(ep===epoch){board=null;render();msg(String(e),true);}
    }finally{busy=false;update();}
  }
  $("devReset").onclick=render;
  $("devRead").onclick=()=>run("read");
  $("devApply").onclick=()=>run("ram");
  $("devSave").onclick=()=>run("flash");
  function flashUpdate(){
    $("flashStart").disabled=flashing||streaming||!image||(mode==="ota"?!$("flashPort").value:!$("flashUv4").value);
  }
  function invalidate(){image=null;$("flashProgress").value=0;note("flashInfo","尚未检查镜像");flashUpdate();}
  function fillPorts(list){
    const last=$("flashPort").value;
    $("flashPort").replaceChildren(new Option("选择目标串口",""),...list.map(p=>new Option(p.port+" · "+p.description,p.port)));
    if(list.some(p=>p.port===last))$("flashPort").value=last;
    flashUpdate();
  }
  function method(next){
    mode=next;invalidate();
    $("flashKeil").hidden=mode!=="dap";$("flashSerial").hidden=mode!=="ota";
    $("flashHelp").textContent=mode==="dap"?"连接 CMSIS-DAP，选择 build_swd.py 生成的 4310_SWD.hex。将调用本机 Keil，更新引导区、App 和 OTA 记录。":"选择 App HEX 或联合 HEX。仅提取 App，握手确认现有 Bootloader 后分块更新。若设备更换 COM 号，请刷新并重新选择。";
    all("[data-flash-mode]").forEach(b=>b.setAttribute("aria-pressed",mode===b.dataset.flashMode));
  }
  async function check(){
    const path=$("flashPath").value.trim(), m=mode;
    invalidate();
    if(!path)return;
    try{
      const result=await invoke("firmware_inspect",{path,mode:m});
      if(path!==$("flashPath").value.trim()||m!==mode)return;
      image={...result,path};
      note("flashInfo","App "+image.app_bytes+" B"+(mode==="dap"?"  ·  Boot "+image.boot_bytes+" B":"")+"  ·  CRC32  "+image.crc32);
      flashUpdate();
    }catch(e){note("flashInfo",String(e),true);}
  }
  $("flashRefresh").onclick=async()=>fillPorts((await invoke("get_bootstrap")).ports);
  all("[data-flash-mode]").forEach(b=>b.onclick=()=>method(b.dataset.flashMode));
  $("flashPath").oninput=invalidate;
  $("flashUv4").oninput=$("flashPort").onchange=flashUpdate;
  $("checkHex").onclick=check;
  for(const [btn,out,filterType] of [["pickHex","flashPath","hex"],["pickUv4","flashUv4","exe"]]){
    $(btn).onclick=async()=>{
      const path=await invoke("pick_file_dialog",{mode:"open",filterType});
      if(path){$(out).value=path;if(filterType==="hex")await check();else flashUpdate();}
    };
  }
  listen("firmware-progress",({payload})=>{
    $("flashProgress").value=payload.percent;note("flashMsg",payload.message);
  });
  $("flashStart").onclick=async()=>{
    if(!image||streaming||flashing)return;
    const port=$("flashPort").value,uv4=$("flashUv4").value.trim();
    const req={path:image.path,mode,token:image.token,port,uv4,confirmed:true};
    if(!await ask("确认烧录 4310 固件",(mode==="dap"?"DAP · 将覆盖 Bootloader、App 和 OTA 记录":"USB "+port+" · 将复位设备并覆盖 App")+"\n"+image.path+"\nCRC32 "+image.crc32+"\n\n确认目标板已停机，负载已隔离，仅连接待更新设备。烧录中请勿断电或退出。","确认烧录"))return;
    if(streaming||flashing||req.token!==image?.token)return;
    cancelReconnect();
    flashing=true;flashUpdate();
    const panel=$("page-device");
    const lock=document.createElement("dialog");lock.className="dev-lock";lock.oncancel=e=>e.preventDefault();
    lock.innerHTML="<h3>正在烧录，请勿断电</h3>";
    const progress=$("flashProgress"),info=$("flashMsg");
    lock.append(progress,info);panel.append(lock);lock.showModal();
    note("flashMsg","正在重新核对文件…");progress.value=0;
    try{note("flashMsg",await invoke("firmware_flash",{request:req}));}
    catch(e){note("flashMsg",String(e),true);}
    finally{
      lock.close();panel.querySelector(".dev-end").before(progress,info);lock.remove();
      flashing=false;image=null;flashUpdate();
    }
  };
  const journal=window.ExperimentJournal.create({invoke,ask,tab,queryHardware,openSlice,showToast,
    stage:async saved=>{
      const current=board;
      if(!current||busy||saved.version!==current.version)return;
      const editable=fields.slice(0,writable).filter(f=>!f.reserved);
      const values=window.ExperimentJournal.draft(saved,editable);
      if(edits().changed.length && !await ask("覆盖拟修改值","当前未应用的编辑将替换为所选快照，板端保持不变。","替换草稿"))return;
      if(board!==current||busy)return;
      values.forEach((v,j)=>{
        const i=idxOf(editable[j].key);
        const input=rows[i].input;
        input.value=Math.fround(v)===Math.fround(current.values[i]) ? input.dataset.original : String(v);
      });
      group=groups.length-1;$("devSearch").value="";
      update();filter();tab("params");msg("已填入档案「"+saved.name+"」的可调参数，请核对差异。尚未发送。");
    }
  });
  $("devSnapshot").onclick=()=>{tab("journal");$("jrParams").click();$("jrName").focus();};
  method("dap");fillPorts(ports);render();
  return {hardware:journal.hardware,link(active,ep,recorder){
    journal.link(ep,recorder);
    if(active===streaming && ep===epoch)return;
    streaming=active;flashUpdate();
    if(ep!==epoch){epoch=ep;board=null;render();msg(ep==null?"连接已断开，板端读数已清除。":"串口已连接，请点击「读取版本与参数」。");}
    note("devLink",ep!=null?"JustFloat 串口已连接":active?"当前数据源不支持参数查询":"未连接 JustFloat 串口");
  }};
};
