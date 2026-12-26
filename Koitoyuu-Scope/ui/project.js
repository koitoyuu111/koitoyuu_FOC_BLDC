// Koitoyuu Scope project v1. Only project-owned keys cross the machine boundary.
(function(root){
  "use strict";
  const lib="flux3.signal-groups.v1", layout="flux3.layout.";
  const group=/^(?:grp_[0-8]|custom_(?:9|[1-9]\d+))$/;
  const view=/^flux3\.(?:activePage|muted|chart)\.(?:grp_[0-8]|custom_\d+)(?:\.(?:scope|workbench)\.[\w.-]+)?$/;
  const fields=["channels","math_channels","plots","workbench_pages"];
  const conn=["protocol","interface_type","baudrate","data_bits","stop_bits","parity","flow_control","raw_hex_display"];
  const obj=x=>x!==null&&typeof x==="object"&&!Array.isArray(x);
  function requireOk(ok,why){if(!ok)throw Error(why);}
  const checkId=x=>typeof x==="string"&&/^[a-zA-Z0-9_.-]{1,150}$/.test(x);
  function inspect(x,depth=0){
    requireOk(depth<32,"配置嵌套过深");
    if(typeof x==="string"){
      requireOk(x.length<=32768&&!/[\u0000]|<[a-z!/?]|["']\s*(?:on\w+|style|src)\s*=/i.test(x),"存在不支持的文本或标记");
      return;
    }
    if(!obj(x)&&!Array.isArray(x))return;
    for(const [key,v] of Object.entries(x)){
      requireOk(!["__proto__","prototype","constructor"].includes(key)&&!/[<>"\0]/.test(key),"无效字段");
      inspect(v,depth+1);
    }
  }
  // v1 files before 3.1 assigned custom_8 to the first local group.
  // Renumber all local groups together, never channel indexes or command payloads.
  function upgrade(doc){
    if(!obj(doc?.groups)||!obj(doc.layouts)||!obj(doc.views)||!obj(doc.profile))return doc;
    const items=doc.groups.items||{};
    const refs=[doc.profile.operating_mode,...Object.keys(doc.layouts),
      ...Object.keys(doc.views).map(key=>key.split(".")[2])];
    const legacy=refs.includes("custom_8")||
      (Array.isArray(items[8]?.channels)&&items[8].channels.length<12);
    if(!legacy)return doc;
    inspect(doc);
    requireOk(!refs.includes("grp_8")&&doc.groups.builtinCount!==9,"组 8 同时指向辨识和旧自定义组，请核对工程");
    const out=structuredClone(doc);
    const move=k=>typeof k==="string"?k.replace(/^custom_(\d+)$/,(_,id)=>{
      const n=Number(id);
      requireOk(String(n)===id&&n>=8&&n<1023,"自定义组编号无法迁移");
      return "custom_"+(n+1);
    }):k;
    out.groups.items=Object.fromEntries(Object.entries(items).map(([id,g])=>{
      requireOk(String(Number(id))===id&&Number.isInteger(+id)&&+id>=0&&+id<1023,"自定义组编号无法迁移");
      return [+id>=8?+id+1:id,g];
    }));
    out.groups.builtinCount=9;
    out.profile.operating_mode=move(out.profile.operating_mode);
    out.layouts=Object.fromEntries(Object.entries(doc.layouts).map(([k,v])=>[move(k),v]));
    out.views=Object.fromEntries(Object.entries(doc.views).map(([key,v])=>{
      const parts=key.split(".");
      if(parts.length>=3)parts[2]=move(parts[2]);
      return [parts.join("."),v];
    }));
    return out;
  }
  function validate(doc){
    doc=upgrade(doc);
    requireOk(doc?.format==="KoitoyuuScope"&&doc.version===1,"仅支持 Koitoyuu Scope 工程版本 1");
    requireOk(obj(doc.profile)&&obj(doc.layouts)&&obj(doc.views)&&obj(doc.groups),"缺少配置或分组信息");
    inspect(doc);
    const items=doc.groups.items||{};
    requireOk(obj(items),"组列表无效");
    let size=9;
    for(const [key,g] of Object.entries(items)){
      const i=Number(key);
      requireOk(Number.isInteger(i)&&String(i)===key&&i>=0&&i<=1023&&(i<9||i===size++),"组编号不连续");
      requireOk(typeof g?.name==="string"&&g.name.trim()&&Array.isArray(g.channels)&&g.channels.length>=(i<9?12:1)&&
        g.channels.length<=64&&g.channels.every(v=>Array.isArray(v)&&v.length===2&&v.every(s=>typeof s==="string")),"组名或通道表无效");
    }
    const known=k=>group.test(k)&&Number(k.split("_")[1])<size;
    const p=doc.profile;
    requireOk(known(p.operating_mode)&&obj(p.connection)&&Object.keys(p.connection).every(k=>conn.includes(k)),"当前组或通信配置无效");
    requireOk(Array.isArray(p.drawer_widgets)&&p.drawer_widgets.every(w=>checkId(w?.id)&&typeof w.type==="string"),"侧栏配置无效");
    let pages=0,tiles=0,auto=0,commands=0;
    function control(t){
      requireOk(typeof t.template==="string"&&obj(t.values)&&["number","slider","toggle","button"].includes(t.kind),"发送控件配置无效");
      const c=root.WorkbenchCommands,plan=c.parse(t.template);
      const bytes=c.encode(plan,t.values);
      commands++;
      requireOk(["manual","idle","rate","release"].includes(t.drag??"manual"),"未知的发送方式");
      if(t.angle)requireOk(t.source===0x57&&t.template===c.catalog.find(v=>v.id===0x57).template,"角度控件绑定无效");
      if(t.kind==="slider"||t.kind==="toggle")requireOk(plan.names.length===1&&Number.isFinite(t.min)&&Number.isFinite(t.max)&&t.min<t.max,"开关或滑块范围无效");
      if(t.drag==="rate")requireOk(Number.isInteger(t.hz)&&t.hz>=1&&t.hz<=100,"限频设置无效");
      if(t.drag==="idle")requireOk(Number.isInteger(t.idle)&&t.idle>=50&&t.idle<=3000,"停顿时间无效");
      if(t.drag&&t.drag!=="manual"||t.spin||t.immediate){c.checkAuto(bytes,plan);auto++;}
    }
    function grid(key,l){
      requireOk(known(key)&&obj(l)&&fields.every(f=>Array.isArray(l[f]))&&l.plots.length>0,"分组布局无效 "+key);
      requireOk(l.channels.length>=1&&l.channels.length<=64&&l.channels.every((ch,i)=>ch?.index===i),"通道顺序或数量无效 "+key);
      requireOk(l.plots.every(t=>checkId(t?.id))&&l.math_channels.every(t=>checkId(t?.id)),"图表或公式编号无效");
      requireOk(new Set(l.plots.map(t=>t.id)).size===l.plots.length,"图表编号重复");
      const ids=new Set();
      for(const pg of l.workbench_pages){
        requireOk(checkId(pg?.id)&&!ids.has(pg.id)&&typeof pg.name==="string"&&Array.isArray(pg.tiles),"工作页配置无效");
        ids.add(pg.id);pages++;
        const seen=new Set();
        for(const t of pg.tiles){
          requireOk(checkId(t?.id)&&!seen.has(t.id)&&["plot","value","command","gauge","preset","mode_bar","hardware","tuning","terminal","button","slider"].includes(t.type),"控件编号或类型无效");
          requireOk([t.x,t.y,t.w,t.h].every(Number.isFinite)&&t.w>0&&t.h>0&&t.w<=12.01&&t.h<=8.01&&Math.abs(t.y)<50000,"控件尺寸无效");
          if(t.channels!=null)requireOk(Array.isArray(t.channels)&&t.channels.every(checkId),"控件通道无效");
          if(t.type==="gauge"&&t.kind==="hist")requireOk(Number.isInteger(t.bins)&&t.bins>=3&&t.bins<=100,"直方图区间无效");
          if(t.type==="command")control(t);
          if(t.members!=null){
            requireOk(Array.isArray(t.members),"控件组无效");
            for(const m of t.members)control(m);
          }
          seen.add(t.id);tiles++;
        }
      }
    }
    grid(p.operating_mode,p);
    for(const [key,l] of Object.entries(doc.layouts)){
      requireOk(key!==p.operating_mode&&obj(l)&&Object.keys(l).every(f=>fields.includes(f)),"分组包含重复或未知配置");
      grid(key,l);
    }
    for(const [key,v] of Object.entries(doc.views)){
      requireOk(view.test(key)&&known(key.split(".")[2])&&(key.startsWith("flux3.activePage.")?checkId(v):obj(v)),"无效的视图设置");
    }
    return {size,pages,tiles,auto,commands};
  }
  function collect(profile,store){
    const p=structuredClone(profile);
    p.connection=Object.fromEntries(conn.filter(k=>Object.hasOwn(p.connection,k)).map(k=>[k,p.connection[k]]));
    const doc={format:"KoitoyuuScope",version:1,savedAt:new Date().toISOString(),profile:p,
      groups:JSON.parse(store.getItem(lib)||"{}"),layouts:{},views:{}};
    for(const key of Object.keys(store)){
      if(key.startsWith(layout)&&(group.test(key.slice(layout.length))||key===layout+"custom_8")){
        const name=key.slice(layout.length);
        if(name!==p.operating_mode)doc.layouts[name]=JSON.parse(store.getItem(key));
      }else if(view.test(key)){
        const v=store.getItem(key);
        doc.views[key]=key.startsWith("flux3.activePage.")?v:JSON.parse(v);
      }
    }
    const result=upgrade(doc);
    validate(result);return result;
  }
  function entries(doc){
    const rows=[[lib,JSON.stringify(doc.groups)]];
    for(const [name,l] of Object.entries(doc.layouts))rows.push([layout+name,JSON.stringify(l)]);
    for(const [key,v] of Object.entries(doc.views))rows.push([key,typeof v==="string"?v:JSON.stringify(v)]);
    return rows;
  }
  const owned=key=>key===lib||key===layout+"custom_8"||view.test(key)||key.startsWith(layout)&&group.test(key.slice(layout.length));
  function replaceStore(store,rows){
    for(const key of Object.keys(store)){
      if(owned(key))store.removeItem(key);
    }
    for(const [k,v] of rows)store.setItem(k,v);
  }
  async function migrateLocal(profile,store,save){
    const config=JSON.parse(store.getItem(lib)||"{}");
    if(config.builtinCount===9)return false;
    if(profile.operating_mode!=="custom_8"&&!Object.keys(store).some(k=>owned(k)&&k.split(".")[2]==="custom_8")&&
       !(config.items?.[8]?.channels?.length<12))return false;
    const current=collect(profile,store);
    const prev=Object.keys(store).filter(owned).map(k=>[k,store.getItem(k)]);
    const updated={...profile,operating_mode:current.profile.operating_mode};
    try{
      replaceStore(store,entries(current));
      if(updated.operating_mode!==profile.operating_mode)await save(updated);
    }catch(error){
      replaceStore(store,prev);throw error;
    }
    return true;
  }
  async function apply(doc,current,store,api){
    doc=upgrade(doc);
    validate(doc);
    const old=collect(current,store);
    const original=Object.keys(store).filter(owned).map(k=>[k,store.getItem(k)]);
    await api.file("validate",{data:doc});
    await api.offline();
    await api.file("backup",{data:old});
    const profile=structuredClone(doc.profile);
    profile.connection={...current.connection,...profile.connection};
    try{
      replaceStore(store,entries(doc));
      await api.offline();
      await api.save(profile);
    }catch(e){
      replaceStore(store,original);
      throw e;
    }
  }
  function mount({invoke,profile,drainSettings,cancelReconnect,cancelDrag,connecting,showToast}){
    const dialog=document.createElement("dialog");
    dialog.className="ks-project";
    dialog.innerHTML='<header><strong>工程文件</strong><button class="btn" data-close>关闭</button></header>'+
      '<p>保存分组、通道、公式、图表、工作区和发送控件。波形请另存 CSV。串口号、网络地址、实验档案和板端参数留在本机或设备。</p>'+
      '<div class="ks-actions"><button class="btn btn-primary" data-export>导出工程…</button><button class="btn" data-import>导入工程…</button><button class="btn" data-restore>恢复上次导入前的配置</button></div>'+
      '<section hidden><strong></strong><p></p><p>确认后替换全部分组并重新加载界面。请核对来源及发送模板。操作不会连接设备或发送指令。</p>'+
      '<button class="btn btn-primary" data-apply>备份当前配置并应用</button></section><div role="status"></div>';
    document.body.append(dialog);
    const q=s=>dialog.querySelector(s),report=q('[role="status"]'),box=q("section");
    const file=(action,args={})=>invoke("project_file",{action,...args});
    let staged=null,busy=false;
    function reset(){staged=null;box.hidden=true;report.textContent="";}
    async function offline(){
      requireOk(!connecting()&&!(await invoke("check_data_seq")).is_streaming,"请先断开实时连接或停止回放，再导入工程");
    }
    function handle(selector,job){
      q(selector).onclick=async()=>{
        if(busy)return;
        busy=true;report.textContent="";
        try{await job();}
        catch(e){report.textContent=String(e?.message||e);}
        finally{busy=false;}
      };
    }
    document.getElementById("ksProject").onclick=async()=>{
      reset();dialog.showModal();
      q("[data-restore]").disabled=true;
      try{q("[data-restore]").disabled=!await file("has_backup");}catch(e){report.textContent=String(e);}
    };
    dialog.oncancel=e=>{if(busy)e.preventDefault();};
    dialog.onkeydown=e=>e.stopPropagation();
    handle("[data-close]",()=>dialog.close());
    const pick=mode=>invoke("pick_file_dialog",{mode,filterType:"kscope",defaultName:mode==="save"?"Koitoyuu Scope.kscope":null});
    handle("[data-export]",async()=>{
      reset();
      const path=await pick("save");if(!path)return;
      const data=collect(profile(),localStorage);
      await file("write",{path,data});
      report.textContent="已导出  "+path;
    });
    async function preview(restore){
      reset();await offline();
      const path=restore?null:await pick("open");if(!restore&&!path)return;
      const input=await file(restore?"restore":"read",{path});
      const data=upgrade(input);
      const info=validate(data);
      await file("validate",{data});
      q("section strong").textContent=restore?"恢复导入前的配置":path.split(/[\\/]/).pop();
      const p=data.profile;
      q("section p").textContent=info.size+" 组，已保存 "+info.pages+" 个工作页、"+info.tiles+" 个控件。当前组 "+p.operating_mode+"，"+p.channels.length+" 路。已保存 "+info.commands+" 个发送项，其中 "+info.auto+" 个设置了自动发送。";
      if(input!==data)report.textContent="旧工程的自定义组已顺延一位，组 8 留给参数辨识。原文件不变。";
      box.hidden=false;staged=data;
    }
    handle("[data-import]",()=>preview(false));
    handle("[data-restore]",()=>preview(true));
    handle("[data-apply]",async()=>{
      if(!staged)return;
      await offline();cancelReconnect();cancelDrag();await drainSettings();
      await apply(staged,profile(),localStorage,{file,offline,save:p=>file("commit",{data:p})});
      try{
        sessionStorage.setItem("foc_active_page","workbench");
        sessionStorage.setItem("ks.imported","1");
      }catch{/* The committed profile must still be reloaded if session storage is full. */}
      location.reload();
    });
    if(sessionStorage.getItem("ks.imported")){
      sessionStorage.removeItem("ks.imported");showToast("工程已载入，请核对通道和控件后手动连接");
    }
  }
  const api={mount,validate,collect,apply,entries,upgrade,migrateLocal};
  if(typeof module!=="undefined")module.exports=api;
  else root.KScopeProject=api;
})(typeof window==="undefined"?globalThis:window);
