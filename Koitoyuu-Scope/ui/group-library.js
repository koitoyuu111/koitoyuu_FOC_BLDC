// Wire positions are stable. User names and extra layouts are display metadata.
(() => {
  const storageKey="flux3.signal-groups.v1";
  const groups=window.Foc4310.GROUPS;
  const builtins=structuredClone(groups);
  const read=()=>{try{return JSON.parse(localStorage.getItem(storageKey))||{};}catch{return {};}};
  const config=read();
  const colors=["#079879","#4286cb","#d58c26","#ce5064","#8d63bc","#318b9f"];
  const channel=(index,name,unit="",color=colors[index%colors.length])=>({
    index,name:name||"通道 "+index,alias:"ch"+index,unit,color,width:1.5,
    display_gain:1,visible:index<4,plot_id:"plot_1",show_card:index<6,decimals:3,
    decoder_type:"float",enum_map:{},bitmask_map:{}
  });
  function install(id,entry) {
    if(!Number.isInteger(id)||!entry?.name||!Array.isArray(entry.channels))return;
    const local=id>=builtins.length,base=builtins[id];
    const g=local ? {id,key:"custom_"+id,local:true,
      plots:[{id:"plot_1",title:"信号波形",height_weight:1,y_label:""}]} : structuredClone(base);
    g.shortName=entry.name;g.name=(local?"本地组 ":"组 ")+id+" · "+entry.name;
    const specs=entry.channels.slice(0,64).map(([name,unit],i)=>{
      const c=base?.channels[i]?.slice()||["","ch"+i,"",local&&i<4,"plot_1",i<6,3];
      c[0]=name;c[2]=unit;return c;
    });
    if(!local && specs.length<12)return;
    g.channels=specs;
    groups[id]=g;
  }
  for(const [id,entry] of Object.entries(config.items||{})) install(Number(id),entry);
  function remember(p,name) {
    const g=groups.find(v=>v.key===p.operating_mode);
    if(!g) return;
    config.builtinCount=builtins.length;
    config.items||={};
    const entry={name:name||g.shortName,channels:p.channels.map(c=>[c.name,c.unit])};
    config.items[g.id]=entry;
    localStorage.setItem(storageKey,JSON.stringify(config));
    install(g.id,entry);
  }
  const auto=()=>config.auto===true;
  function editor(profile,create,onSave) {
    const g=groups.find(v=>v.key===profile.operating_mode);
    if(!create&&!g)return;
    const dlg=document.createElement("dialog");
    dlg.className="signal-editor";
    dlg.innerHTML='<form><header><strong></strong><button type="button" data-close aria-label="关闭">×</button></header>'+
      '<div class="sg-fields"><label>上报组名称<input name="groupName" maxlength="36" required></label>'+
      '<label>通道数<input name="size" type="number" max="64" step="1" required></label>'+
      '<button type="button" class="btn" data-more>＋ 通道</button></div>'+
      '<p></p><div class="sg-list"></div>'+
      '<footer><label><input type="checkbox" name="auto"> 4310 串口连接时读取并跟随板端组号</label>'+
      '<button class="btn btn-primary" type="submit">保存</button></footer></form>';
    const form=dlg.querySelector("form"),list=dlg.querySelector(".sg-list"),el=form.elements;
    const isLocal=create||g.local;
    const size=el.namedItem("size"),name=el.namedItem("groupName");
    const id=create ? groups.length : g.id;
    const original=create ? [] : structuredClone(profile.channels);
    dlg.querySelector("strong").textContent=create?"新建本地通道组":"编辑通道组 · "+g.shortName;
    dlg.querySelector("p").textContent=isLocal?
      "本地组只定义接收格式，切换时不下发电机命令。通道按数据帧顺序从 CH0 排列。":
      "4310 固件发送 CH0–CH11。别名标明原始字段，改名不会改变顺序。额外通道需数据源实际发送。";
    name.value=create ? "自定义 "+(id-builtins.length+1) : g.shortName;
    size.min=isLocal?1:12;size.value=create?12:original.length;
    el.auto.checked=auto();
    const rows=[];
    const refresh=()=>{
      if(!size.checkValidity())return;
      const n=size.valueAsNumber;
      for(let i=rows.length;i<n;i++){
        const row=document.createElement("label"),ch=original[i]||channel(i);
        row.innerHTML='<b></b><input maxlength="60" required aria-label="通道名称"><input maxlength="20" placeholder="单位" aria-label="单位"><small></small>';
        row.children[0].textContent="CH"+i;
        row.children[0].style.color=ch.color;
        row.children[1].value=ch.name;
        row.children[2].value=ch.unit||"";
        row.children[3].textContent=builtins[id]?.channels[i]?.[1]||ch.alias;
        rows.push(row);
      }
      list.replaceChildren(...rows.slice(0,n));
      dlg.querySelector("[data-more]").disabled=n>=64;
    };
    size.oninput=refresh;
    dlg.querySelector("[data-more]").onclick=()=>{size.stepUp();refresh();list.lastChild.children[1].select();};
    dlg.querySelector("[data-close]").onclick=()=>dlg.close();
    dlg.onclose=()=>dlg.remove();
    form.onsubmit=async event=>{
      event.preventDefault();
      if(!name.value.trim())return name.focus();
      const channels=rows.slice(0,size.valueAsNumber).map((r,i)=>({
        ...(original[i]||channel(i)),index:i,name:r.children[1].value.trim()||"CH"+i,unit:r.children[2].value.trim()
      }));
      const title=name.value.trim();
      config.auto=el.auto.checked;
      if(create)install(id,{name:title,channels:channels.map(c=>[c.name,c.unit])});
      const p=create ? {operating_mode:groups[id].key,channels} : {...profile,channels};
      remember(p,title);
      dlg.close();
      await onSave({id,channels,title,previous:g?.shortName,create});
    };
    refresh();document.body.append(dlg);dlg.showModal();name.select();
  }
  window.SignalGroups={editor,remember,auto,channel};
})();
