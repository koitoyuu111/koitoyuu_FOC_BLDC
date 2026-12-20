// koitoyuu / 4310 — local snapshots and fault records. No parameter or motor writes.
(function(){
  function faults(r, previous) {
    const active=[];
    if (r.flags & 4096) active.push("急停锁存");
    if (r.step) active.push("启动中断");
    if (r.driver) active.push("驱动配置异常");
    if (!(r.flags & 2)) active.push("READY 低");
    if (!(r.flags & 4)) active.push("nFAULT 低");
    // The last stop code is latched. A historical value at first read is not a new stop.
    const entered=active.filter(label=>!previous?.active.includes(label));
    const stops={7:"状态保护",8:"编码器失效",9:"零偏无效",10:"初始化失败"};
    if (previous && previous.reason!==r.reason && stops[r.reason]) entered.push(stops[r.reason]);
    return {active,entered,reason:r.reason};
  }
  function snapshot(board,fields) {
    if(!board)return null;
    return {version:board.version,readAt:board.readAt,
      values:Object.fromEntries(fields.map((f,i)=>[f.key,board.values[i]]))};
  }
  function draft(saved,fields) {
    return fields.map(({key,min,max})=>{
      const value=saved.values[key];
      // Numeric inputs use decimal limits. A real f32 at the limit can be slightly outside.
      if(!Number.isFinite(value)||Math.fround(value)<Math.fround(min)||Math.fround(value)>Math.fround(max)||
        (key.endsWith("_en")&&!Number.isInteger(value)))throw Error("参数不完整或超出允许范围 · "+key);
      return Math.min(max,Math.max(min,value));
    });
  }
  function differences(fields,item,base) {
    return fields.map(f=>{
      const v=item?.values?.[f.key],b=base?.values?.[f.key];
      const delta=Number.isFinite(v)&&Number.isFinite(b) ? Math.fround(v)-Math.fround(b) : null;
      return {f,v,b,delta};
    });
  }
  function create({invoke,ask,tab,queryHardware,openSlice,showToast,stage}) {
    const $=id=>document.getElementById("jr"+id), fields=window.TuneList;
    const api=(action,data={})=>invoke("record_action",{args:{action:"journal_"+action,...data}});
    const fmt=n=>Number.isFinite(n)?String(+n.toPrecision(8)):"—";
    const date=t=>new Date(t).toLocaleString("zh-CN",{hour12:false});
    const text=(tag,value)=>{const el=document.createElement(tag);el.textContent=value;return el;};
    const id=()=>Date.now()+"-"+crypto.getRandomValues(new Uint32Array(1))[0];
    let records=[],selected=null,kind="snapshot",latest=null,busy=false,saving=false;
    let epoch=null,stream=null,previous=null,liveBoard=null,lastAlarm=0;
    const message=(value,bad=false)=>{
      $("Msg").textContent=String(value);
      $("Msg").classList.toggle("dev-bad",bad);
    };
    const fail=e=>{message(e,true);showToast?.("实验档案 · "+String(e));};
    function renderTable(){
      const base=$("Base").value==="live"?latest:records.find(r=>r.id===$("Base").value);
      const rows=differences(fields,selected,base);
      const changes=rows.filter(r=>r.delta!=null&&r.delta!==0);
      $("Rows").replaceChildren();
      $("Diff").disabled=!base;
      $("Count").textContent=base&&selected?.values?changes.length+" 项不同":"";
      $("Stage").disabled=busy||!latest||!selected?.values||latest.version!==selected.version;
      $("Stage").title=latest&&selected?.values&&latest.version!==selected.version?
        "固件版本不一致，仅可比较":"仅填入拟修改值，不会发送";
      $("Compare").hidden=!selected?.values;
      if(selected?.values)for(const {f,v,b,delta} of rows){
        const changed=delta!=null&&delta!==0;
        if(base&&$("Diff").checked&&!changed)continue;
        const tr=document.createElement("tr");
        tr.classList.toggle("changed",changed);
        const label=text("td",f.name);
        label.append(text("small",f.group+" / "+f.key));
        tr.append(label,text("td",fmt(v)),text("td",fmt(b)),text("td",delta==null?"—":(delta>0?"+":"")+String(+delta.toPrecision(6))),text("td",f.unit||"—"));
        $("Rows").append(tr);
      }
      $("Empty").hidden=!!$("Rows").childElementCount;
      $("Empty").textContent=!selected?(kind==="snapshot"?"在算法参数页读取版本与参数后，可在这里命名并保存。":"连接 JustFloat 串口，点击下方「读取硬件并监测」。普通停机不会触发存档。"):
        !selected.values?"故障发生前，本次连接尚无参数读数。":"参数一致";
    }
    function render(){
      const visible=records.filter(r=>r.kind===kind);
      if(!visible.includes(selected))selected=visible[0]||null;
      $("Params").setAttribute("aria-pressed",kind==="snapshot");
      $("Faults").setAttribute("aria-pressed",kind==="fault");
      $("List").replaceChildren();
      if(!visible.length)$("List").append(text("p",kind==="snapshot"?"暂无参数快照":"暂无故障档案"));
      for(const r of visible){
        const b=text("button",r.name);
        b.append(text("small",date(r.time)));
        b.setAttribute("aria-pressed",r===selected);
        b.onclick=()=>{selected=r;render();};
        $("List").append(b);
      }
      const r=selected;
      $("Title").textContent=r?r.name+(r.version?" · App "+r.version+" · 读取于 "+date(r.readAt):""):"实验记录";
      $("Delete").hidden=!r;
      $("Detail").hidden=!r?.report;
      if(r?.report){
        $("Report").replaceChildren();
        for(const [key,value] of [["模式 / 状态",r.report.mode+" / "+r.report.state],...r.report.rows]){
          const box=text("div",key);box.append(text("strong",value));$("Report").append(box);
        }
        $("Open").hidden=!r.wave;
        $("Wave").textContent=r.wave?"12 路 · "+r.wave.count+" 点 · 检测前 "+Math.round(r.wave.before*1000)+" ms / 后 "+
          Math.round(r.wave.after*1000)+" ms":"仅保存状态 · "+r.wave_error;
      }
      const old=$("Base").value,options=[];
      if(latest)options.push(new Option("最近板端读数","live"));
      for(const e of records)if(e!==selected&&e.values)options.push(new Option(e.name+" · "+date(e.time),e.id));
      $("Base").replaceChildren(...options);
      if(options.some(o=>o.value===old))$("Base").value=old;
      if(!options.length)$("Base").append(new Option("暂无其他读数",""));
      renderTable();
    }
    function choose(next){kind=next;selected=null;$("Diff").checked=false;render();}
    $("Params").onclick=()=>choose("snapshot");
    $("Faults").onclick=()=>choose("fault");
    $("Base").onchange=$("Diff").onchange=renderTable;
    $("Stage").onclick=()=>stage(selected).catch(fail);
    $("Open").onclick=()=>openSlice(selected.wave.id).catch(fail);
    $("Delete").onclick=async()=>{
      const item=selected;
      if(!item||!await ask("删除本地档案","将删除「"+item.name+"」。独立保存在分析页的波形切片会保留，板端参数不受影响。","删除档案"))return;
      try{await api("delete",{id:item.id});records=records.filter(r=>r!==item);render();message("已删除档案");}
      catch(e){fail(e);}
    };
    function insert(r){
      records=records.filter(x=>x.id!==r.id);
      records.push(r);records.sort((a,b)=>b.time-a.time);
    }
    function updateSave(){
      $("Save").disabled=!latest||busy||saving;
      $("Source").textContent=latest?"App "+latest.version+" · "+date(latest.readAt)+" · 不含未应用的编辑":"请先读取版本与参数";
    }
    $("Save").onclick=async()=>{
      if(!latest||busy||saving)return;
      saving=true;updateSave();
      try{
        const time=Date.now(), name=$("Name").value.trim()||"参数 · "+date(time);
        const r=await api("save",{item:{kind:"snapshot",id:id(),name,time,...latest}});
        insert(r);kind="snapshot";selected=r;$("Name").value="";$("Diff").checked=false;
        render();message("已保存本地快照 · "+name);
      }catch(e){fail(e);}finally{saving=false;updateSave();}
    };
    $("Start").onclick=()=>{
      if(epoch==null){message("先连接 4310 App 的 JustFloat 串口，再读取硬件。",true);return;}
      message("等待 0x6F 硬件应答 · 检测点按收到应答时的最近采样定位");
      queryHardware?.();
    };
    $("Auto").onchange=()=>{
      previous=null;
      message($("Auto").checked?"收到硬件故障应答时自动存档":"已暂停故障存档，硬件状态查询保持原设置");
    };
    async function capture(report,signal){
      const time=Date.now(),name=signal.entered.join(" · ");
      const item={kind:"fault",time,id:id(),name,report,...latest};
      message("正在保存故障前后波形 · "+name);
      try{
        const r=await api("save",{item,epoch,segment:stream?.segment_seq,at:stream?.full_t_max});
        insert(r);
        if(kind==="fault")selected=r;
        render();message(r.wave?"已保存故障波形 · "+name:"已保存诊断 · "+r.wave_error);
        showToast?.("故障黑匣子 · "+name+" · "+(r.wave?"已保存波形":"仅保存状态"));
      }catch(e){fail(e);}
    }
    function hardware(report){
      if(epoch==null||report.epoch!==epoch||!Number.isInteger(report.flags)){
        $("Monitor").textContent=epoch==null?"等待 JustFloat 串口":report.message;
        return;
      }
      const signal=faults(report,previous);
      previous=signal;
      $("Monitor").textContent="组 "+report.group+" · "+(signal.active.join(" / ")||"监测中")+" · "+new Date().toLocaleTimeString();
      if(!$("Auto").checked||!signal.entered.length)return;
      // Coalesce identical flapping faults without hiding a new type of fault.
      const signature=signal.entered.join("|");
      if(lastAlarm?.key===signature&&Date.now()-lastAlarm.time<3000)return;
      lastAlarm={time:Date.now(),key:signature};
      return capture(report,signal);
    }
    const ready=api("list").then(({items,unreadable})=>{
      for(const r of items)if(!records.some(x=>x.id===r.id))records.push(r);
      records.sort((a,b)=>b.time-a.time);
      render();if(unreadable)message(unreadable+" 个档案无法读取，原文件已保留",true);
    }).catch(fail);
    render();
    return {hardware,ready,link(ep,rec){
      stream=rec;
      if(epoch===ep)return;
      epoch=ep;previous=null;lastAlarm=null;
      $("Monitor").textContent=ep==null?"等待 JustFloat 串口":"点击右侧按钮读取硬件";
    },sync(board,waiting){
      if(liveBoard===board&&busy===waiting)return;
      liveBoard=board;latest=snapshot(board,fields);busy=waiting;
      updateSave();render();
    }};
  }
  window.ExperimentJournal={create,faults,differences,snapshot,draft};
})();
