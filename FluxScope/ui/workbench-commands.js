// R2 command metadata is shared by the palette, workspace presets and HEX encoder.
(() => {
  "use strict";
  const byte = v => v.toString(16).padStart(2,"0").toUpperCase();
  const fmt = bytes => Array.from(bytes,byte).join(" ");
  const esc = s => String(s??"").replaceAll("&","&amp;").replaceAll("<","&lt;").replaceAll(">","&gt;").replaceAll('"',"&quot;");
  const categories = {
    "启停与模式":[1,2,3,4,7,8,9,0x63,0x65,0x66,255],
    "开环与强拖":[6,0x10,0x11,0x12,0x13,0x14,0x15,0x64,0x68,0x69],
    "电流环":[0x20,0x21,0x40,0x41,0x42,0x43,0x44],
    "转速与位置":[0x32,0x33,0x34,0x35,0x36,0x46,0x47,0x57,0x58,0x59,0x5A],
    "无感 SMO":[0x5B,0x5C,0x67,0x6A,0x6B,0x6C],
    "校准与齿槽":[5,0x30,0x37,0x38,0x39,0x50,0x51,0x54,0x56,0x5D,0x5F],
    "通信与驱动":[0x31,0x5E,0x60,0x61,0x6D,0x6E,0x6F]
  };
  const limits = {
    0x10:[-500,500],0x11:[0.1,200],0x12:[0,1],0x13:[0,4],0x14:[0,0.5],0x15:[-1500,1500],
    0x20:[-1.5,1.5],0x21:[-1.5,1.5],0x33:[50,2000],0x34:[0,5000],0x35:[0,500],0x36:[5,2000],
    0x40:[0,200],0x41:[0,50],0x44:[20,2000],0x46:[0,1],0x47:[0,5],0x56:[-10000,10000],
    0x57:[-10000,10000,true],0x59:[10,5000],0x5A:[5,2000],0x5E:[5,60,true],
    0x64:[-1500,1500,true],0x68:[0.1,1.2],0x69:[1,100],0x6A:[1,500],0x6B:[100,30000]
  };
  const choices = {0x31:[0,1,2,3,4,5,6,7],0x5F:[-1,0,1,2],0x61:[1],0x6D:[0,1,2],0x38:[1],0x39:[1]};
  for(const id of [0x30,0x32,0x37,0x42,0x58,0x5B,0x6C]) choices[id]=[0,1];
  const hints={
    1:"需要已选择模式及有效采样，闭环还需反馈与标定。",2:"停止，不解除急停锁存。",3:"回到空闲，解除软件急停锁。",5:"停机时重新测量电流零偏。",
    9:"进入位置模式并停止，目标锚定到当前位置。",0x15:"按当前模式解释。V/F 按极对数换算电频率，速度、I/F 和无感使用转速。",
    0x30:"停机且标定空闲时切换。",0x31:"切换 12 路上报组，不改变电机控制模式。",0x32:"切换时清速度积分。",
    0x33:"有效截止频率 50～2000 Hz。",0x34:"0 关闭角度环。",0x35:"小于 1 表示禁用阈值。",
    0x38:"需要停机、编码器与有效校准。电机会旋转并保存齿槽表。",0x39:"擦除齿槽数据并关闭补偿。",
    0x40:"同时清积分。",0x41:"发送的是离散增量 Ki × Ts，同时清积分。",0x42:"仅空闲或电流模式，停机后选择角度源。",
    0x5C:"编码器闭环恒速下触发，累计约 2 秒角度差。",0x44:"按带宽计算 Kp 和 Ki，清积分。",0x47:"修改后清速度积分。",
    0x50:"停止并将有效标定写入 Flash。",0x51:"停止并擦除校准页。",0x54:"停机后启动，电机会旋转。",
    0x56:"停机设置，角度归一到单圈。",0x57:"单圈机械角。固件将绝对值大于 2π + 0.01 的参数解释为度，其他值解释为弧度。非位置模式时会切入位置模式。",
    0x58:"切换时停机。1 进入位置模式，0 返回速度模式。启动另用 0x01。",0x5B:"无感闭环运行时不能直接关闭。",0x5D:"启动参数辨识，会驱动电机。",
    0x5E:"参与占空比计算，请使用实际母线电压。",0x5F:"停机操作。0 翻转，±1 指定方向，2 恢复自动判定。",
    0x60:"更新固件内部状态字，不单独回传。读取启动状态用 0x6F。",0x61:"停止确认后仅接受 1，不解除急停锁。",
    0x63:"选择 I/F 并重置目标，不自动启动。",0x64:"用于 I/F 和无感速度。",0x65:"停止并回空闲。",0x67:"仅满足固件条件时切入闭环。",
    0x6D:"协议有 UART、USB、双路三个选项。当前 R2 仅编译 USB。",0x6E:"自动生成查询号，返回模式与状态。",0x6F:"自动生成查询号，区分 R2 App 和 Bootloader。",255:"急停并锁存，排除故障后用 0x03 解锁。"
  };
  const catalog=window.Foc4310.CMD_CATALOG.map(c=>{
    const id=c.id, range=limits[id], values=choices[id], query=id===110||id===111;
    const unit=range ? (range[2]?"("+range[0]+", "+range[1]+")":range[0]+" ～ "+range[1]) :
      query?"整数 1 ～ 999999":values?values.join(" / "):"固定动作";
    const kind=range?"number":values?.length===2?"toggle":values?.length>2?"number":"button";
    return {...c,query,kind,range,values,unit,category:Object.keys(categories).find(k=>categories[k].includes(id)),
      hex:"0x"+byte(id),hint:hints[id]||"",template:"FF FE "+byte(id)+" {value:f32le}"};
  });
  const lookup=id=>catalog.find(c=>c.id===id);
  const caution=new Set([1,3,0x38,0x39,0x50,0x51,0x54,0x56,0x5D,0x5F,0x61,0x67]);
  function validate(id,value) {
    const c=lookup(id);
    if(!Number.isInteger(id)||id<0||id>255||!Number.isFinite(Math.fround(value))) throw Error("命令号或参数无效");
    if(!c) return;
    const v=Math.fround(value);
    if(c.values && !c.values.includes(v)) throw Error(c.hex+" 可用值为 "+c.unit);
    if(c.query && (!Number.isInteger(v)||v<1||v>999999)) throw Error("查询号应为 1～999999 的整数");
    if(c.range) {
      const [a,b]=c.range.map(Math.fround), open=c.range[2];
      if(open ? v<=a||v>=b : v<a||v>b) throw Error(c.hex+" 参数范围为 "+c.unit);
    }
  }
  function dispatch(id,value,api) {
    try { validate(id,value); } catch(e) {api.toast(e.message);return false;}
    const c=lookup(id);
    if(id===0x57){
      const wire=Math.fround(value);
      const v=position(wire,Math.abs(wire)>Math.fround(Math.fround(2*Math.PI)+0.01)?"°":"rad");
      if(!window.confirm("目标机械角 "+(v*180/Math.PI).toFixed(3)+"°（"+v.toFixed(6)+" rad）\n0x57 可切入位置模式，运行中可能立即运动。确认发送？")) return false;
    }
    if(caution.has(id) && !window.confirm(c.name+" · "+c.hex+"\n"+c.hint+"\n确认发送？")) return false;
    if (c?.query && api.diag) return id===110?api.diag.queryBasic():api.diag.queryHardware();
    return api.send(id,value,c?.name || "0x"+byte(id));
  }
  const types={u8:"Uint8",i8:"Int8",u16:"Uint16",i16:"Int16",u32:"Uint32",i32:"Int32",f32:"Float32",f64:"Float64"};
  function parse(text) {
    const parts=[], names=new Set();
    let size=0;
    if(typeof text!=="string" || text.length>8192) throw Error("请使用 8192 字符以内的模板");
    for(const chunk of text.split(/(\{[^{}]*\})/)) {
      if(!chunk) continue;
      if(chunk.startsWith("{")){
        const m=chunk.match(/^\{([a-zA-Z_\u4e00-\u9fff][\w\u4e00-\u9fff]{0,31})(?::([uif]\d+)(le|be)?)?\}$/);
        if(!m||["__proto__","constructor","prototype"].includes(m[1])) throw Error("占位符格式错误 "+chunk);
        const [,name,type="f32",order="le"]=m;
        if(!Object.hasOwn(types,type)) throw Error("未知类型 "+type);
        const width=Number(type.slice(1))/8;
        names.add(name); parts.push({name,type,width,le:order==="le"});size+=width;
      }else{
        for(const token of chunk.split(/[\s,，]+/).filter(Boolean)){
          const literal=token.replace(/^0x/i,"");
          if(!/^(?:[a-fA-F0-9]{2})+$/.test(literal)) throw Error("HEX 应按完整字节填写 · "+token.slice(0,18));
          for(let i=0;i<literal.length;i+=2){parts.push(parseInt(literal.slice(i,i+2),16));size++;}
        }
      }
    }
    if(!size||size>1024||names.size>12) throw Error("允许 1～1024 字节，最多 12 个不同参数");
    return {size,parts,names:[...names]};
  }
  function encode(plan,fields) {
    const bytes=new Uint8Array(plan.size), view=new DataView(bytes.buffer);
    let pos=0;
    for(const part of plan.parts) {
      if(typeof part==="number"){bytes[pos++]=part;continue;}
      const {name,type,width,le}=part, input=fields[name];
      const n=Number(input);
      if(input==null||!String(input).trim()||!Number.isFinite(n)) throw Error("请填写有效数值 · "+name);
      if(type[0]!=="f"){
        const signed=type[0]==="i", top=2**(width*8-Number(signed));
        if(!Number.isInteger(n)||n<(signed?-top:0)||n>=top) throw Error(name+" 超出 "+type+" 整数范围");
      }else if(type==="f32"&&!Number.isFinite(Math.fround(n))) throw Error(name+" 超出 f32 范围");
      view["set"+types[type]](pos,n,le);pos+=width;
    }
    return bytes;
  }
  function transmit(bytes,api,label,managed=false){
    const hex=fmt(bytes);
    if(/FF FE (73|74) /.test(hex)){api.toast("永久保存请使用设备页的独立 Flash 按钮");return false;}
    if(bytes.length===7&&bytes[0]===255&&bytes[1]===254&&lookup(bytes[2])){
      const c=lookup(bytes[2]), val=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength).getFloat32(3,true);
      if(!c.query||managed) return dispatch(c.id,val,api);
    }
    if((hex.includes("FF FE")||hex.includes("4F 54 41 01"))&&!window.confirm("原始字节包含控制帧标记，可能触发多条指令或升级。\n"+hex+"\n确认发送？")) return false;
    return api.diag.sendHex(hex,label);
  }
  function position(value,unit) {
    if(!Number.isFinite(value)) throw Error("请输入有效机械角");
    const span=unit==="°"?360:2*Math.PI;
    const x=value%span;
    return (x<0?x+span:x)*(2*Math.PI/span);
  }

  function inputs(container,plan,values) {
    container.replaceChildren();
    for(const name of plan.names) {
      const label=document.createElement("label"), input=document.createElement("input");
      label.textContent=name;
      Object.assign(input,{type:"number",step:"any",required:true,value:values[name]??0});
      input.dataset.key=name;
      label.append(input);container.append(label);
    }
  }
  const valuesOf=container=>Object.fromEntries(Array.from(container.querySelectorAll("[data-key]"),x=>[x.dataset.key,x.value]));
  function editor(tile,start,save,kindHint,channels=[]) {
    const el=document.createElement("dialog");
    el.className="cmd-editor";
    el.innerHTML='<header><strong>控件与指令库</strong><span>4310 · '+catalog.length+' 条指令</span><button class="btn" data-close>关闭</button></header>'+
      '<div class="cmd-columns"><aside><input type="search" placeholder="搜索位置、0x57、POS_TGT…" aria-label="搜索指令">'+
      '<select aria-label="指令分类"><option value="">全部分类</option>'+Object.keys(categories).map(c=>'<option>'+c+'</option>').join("")+'</select>'+
      '<button class="btn cmd-raw">＋ 自定义字节</button><div class="cmd-list"></div></aside>'+
      '<section><div class="cmd-tools">'+[["gauge","转速表"],["bar","条形表"],["readout","数显"],["toggle","开关"],["button","按钮"],["slider","滑块"],["number","数值输入"]].map(([k,n])=>'<button class="btn" data-tool="'+k+'">'+n+'</button>').join("")+'</div>'+
      '<strong data-meta></strong><p data-help></p>'+
      '<div class="cmd-pair"><label>控件标题<input data-title maxlength="72"></label><label>控件类型<select data-kind><option value="gauge">转速表</option><option value="bar">条形表</option><option value="readout">数显</option><option value="number">数值输入</option><option value="button">固定按钮</option><option value="slider">滑条</option><option value="toggle">开关</option></select></label></div>'+
      '<div class="cmd-instrument"><label>绑定通道<select data-channel></select></label><label>单位<input data-unit maxlength="14"></label><label>小数位<input type="number" min="0" max="6" step="1" data-decimals></label></div>'+
      '<label data-tx>发送字节模板<textarea data-template rows="2" spellcheck="false" maxlength="8192"></textarea></label>'+
      '<p data-tx>十六进制字节可空格分隔。{value} 默认 f32le，可重复使用或添加 {id:u8}、{目标:i16be} 等参数。支持 i/u 8、16、32 位和 f32、f64，le 小端，be 大端。</p>'+
      '<div class="cmd-limit"><label>下限<input type="number" step="any" data-min></label><label>上限<input type="number" step="any" data-max></label><label>步长<input type="number" step="any" data-step></label></div>'+
      '<div data-caption>参数初值</div><div class="cmd-fields"></div><div class="cmd-preview"></div>'+
      '<div class="cmd-dims"><label>宽度 · 格<input type="number" data-cols step="any" min="2" max="12"></label><label>高度 · 格<input type="number" data-rows step="any" min="1" max="8"></label><label>强调色<input type="color" data-color></label></div>'+
      '<footer><span>保存和切换工作区都不会发送控件值</span><button class="btn btn-primary" data-save></button></footer></section></div>';
    const $=s=>el.querySelector(s), search=$("aside input"), category=$("aside select"), title=$("[data-title]"),
      kind=$("[data-kind]"), pattern=$("[data-template]"), list=$(".cmd-list"), fields=$(".cmd-fields"), preview=$(".cmd-preview");
    let selected, cache={}, keys, autoKind=false;
    const confirm=$("[data-save]");
    confirm.textContent=tile?"保存控件":"添加到工作区";
    const channel=$("[data-channel]"),cols=$("[data-cols]"),height=$("[data-rows]"),paint=$("[data-color]");
    const gauges=["gauge","bar","readout"];
    const rpm=channels.find(c=>/实测转速|实际转速/.test(c.name))||channels.find(c=>/rpm/i.test(c.unit))||channels[0];
    for(const c of channels) channel.add(new Option(c.key+" · "+c.name,c.key));
    channel.value=tile?.channel||rpm?.key||"";
    $("[data-unit]").value=tile?.unit??rpm?.unit??"";
    $("[data-decimals]").value=tile?.decimals??1;
    cols.value=tile?.w??4;height.value=tile?.h??2;
    paint.value=tile?.color||"#1b907f";
    function renderList(){
      const key=search.value.trim().toLowerCase();
      const entries=catalog.filter(c=>(!category.value||c.category===category.value)&&
        (c.hex+" "+c.name+" "+c.symbol+" "+c.category).toLowerCase().includes(key));
      list.innerHTML=entries.map(c=>'<button data-id="'+c.id+'" aria-pressed="'+(selected?.id===c.id)+'"><b>'+c.hex+'</b><span>'+esc(c.name)+'</span></button>').join("")||'<p>未找到指令</p>';
      $(".cmd-raw").classList.toggle("selected",!selected);
    }
    function previewFrame() {
      confirm.disabled=true;
      const display=gauges.includes(kind.value);
      for(const b of el.querySelectorAll("[data-tool]")) b.setAttribute("aria-pressed",b.dataset.tool===kind.value);
      $(".cmd-instrument").hidden=!display;
      for(const n of el.querySelectorAll("[data-tx]"))n.hidden=display;
      fields.hidden=$("[data-caption]").hidden=display||!!selected?.query;
      const single=["slider","toggle"].includes(kind.value)||(display&&kind.value!=="readout");
      $(".cmd-limit").hidden=!single;
      $("[data-step]").parentElement.hidden=kind.value!=="slider";
      try{
        const w=cols.valueAsNumber,h=height.valueAsNumber,color=paint.value;
        if(!Number.isFinite(w)||!Number.isFinite(h)||w<2||w>12||h<1||h>8)throw Error("工作台为 12 × 8 格，请检查宽高");
        if(display){
          const min=$("[data-min]").valueAsNumber,max=$("[data-max]").valueAsNumber, decimals=$("[data-decimals]").valueAsNumber;
          if(!channel.value||!title.value.trim())throw Error("请填写标题并选择通道");
          if(!Number.isInteger(decimals)||decimals<0||decimals>6)throw Error("小数位为 0～6");
          if(single&&(!(min<max)||!Number.isFinite(max-min)))throw Error("请设置有效量程");
          const unit=$("[data-unit]").value.trim();
          preview.classList.remove("bad");
          preview.textContent=channel.selectedOptions[0].textContent+"  /  "+(single?min+" ～ "+max+" ":"")+unit+"  ·  仅显示";
          confirm.disabled=false;
          return {type:"gauge",title:title.value.trim(),channel:channel.value,kind:kind.value,min,max,decimals,unit,w,h,color};
        }
        const plan=parse(pattern.value);
        if(keys!==plan.names.join(",")){
          Object.assign(cache,valuesOf(fields));
          keys=plan.names.join(",");
          inputs(fields,plan,cache);
        }
        const values=valuesOf(fields);
        const bytes=encode(plan,values);
        const lo=$("[data-min]").valueAsNumber,hi=$("[data-max]").valueAsNumber,step=$("[data-step]").valueAsNumber;
        if(!plan.names.length&&kind.value!=="button"){kind.value="button"; autoKind=true;return previewFrame();}
        if(plan.names.length&&autoKind){kind.value="number";autoKind=false;return previewFrame();}
        if(single) {
          if(plan.names.length!==1) throw Error("滑条或开关需要一个参数");
          if(!(lo<hi)||!Number.isFinite(hi-lo)) throw Error("请设置有效的下限和上限");
          if(kind.value==="slider"&&(!(step>0)||step>hi-lo)) throw Error("请设置有效步长");
          const name=plan.names[0], v=Number(values[name]);
          for(const limit of [lo,hi]) encode(plan,{[name]:limit});
          if(v<lo||v>hi||(kind.value==="toggle"&&v!==lo&&v!==hi)) throw Error("初值超出范围，开关初值须为上限或下限");
        }
        if(bytes.length===7 && bytes[0]===255 && bytes[1]===254)validate(bytes[2],new DataView(bytes.buffer).getFloat32(3,true));
        const managed=!!selected?.query && pattern.value===selected.template;
        preview.textContent=managed?"发送时自动分配查询号":bytes.length+" 字节   "+fmt(bytes);
        preview.classList.remove("bad");
        if(!title.value.trim()) throw Error("请填写控件标题");
        confirm.disabled=false;
        return {type:"command",w,h,color,title:title.value.trim(),kind:kind.value,template:pattern.value.trim(),values,
          min:lo,max:hi,step,managed,source:selected?.id??null};
      }catch(e){preview.textContent=e.message;preview.classList.add("bad");}
    }
    function select(c,old){
      selected=c; autoKind=false; keys=null; fields.replaceChildren();
      cache={...(old?.values||{value:c?.defVal??0})};
      title.value=old?.title??c?.name??"自定义发送";
      kind.value=old?.kind??c?.kind??"number";
      pattern.value=old?.template??c?.template??"FF FE 57 {value:f32le}";
      $("[data-min]").value=old?.min??c?.range?.[0]??0;
      $("[data-max]").value=old?.max??c?.range?.[1]??(c?.kind==="toggle"?1:100);
      $("[data-step]").value=old?.step??(c?.range?.[1]<=5?0.01:1);
      $("[data-meta]").textContent=c?c.hex+"  ·  "+c.symbol+"  /  "+c.unit:"自定义字节模板";
      $("[data-help]").textContent=c?.hint||"选择控件类型，修改模板和初值，核对发送预览后添加。";
      fields.hidden=!!c?.query; $("[data-caption]").hidden=!!c?.query;
      pattern.readOnly=kind.disabled=!!c?.query;
      previewFrame();renderList();
    }
    search.oninput=category.onchange=renderList;
    list.onclick=e=>{const b=e.target.closest("[data-id]");if(b)select(lookup(Number(b.dataset.id)));};
    $(".cmd-raw").onclick=()=>select(null);
    $("[data-close]").onclick=()=>el.close();
    channel.onchange=()=>{
      const c=channels.find(o=>o.key===channel.value);
      if(c){$("[data-unit]").value=c.unit;title.value=c.name;paint.value=c.color;}
      previewFrame();
    };
    function choose(k){
      const prev=kind.value;
      autoKind=false;
      if(gauges.includes(k)){
        selected=null;kind.disabled=pattern.readOnly=false;
        if(!gauges.includes(prev)){
          title.value=channels.find(c=>c.key===channel.value)?.name||"转速";
          $("[data-min]").value=-1500;$("[data-max]").value=1500;
          if(!tile)height.value=k==="gauge"?3:2;
        }
        $("[data-meta]").textContent="实时仪表";
        $("[data-help]").textContent="绑定当前组的信号，支持双向量程。显示值不会下发到电机。";
        renderList();
      }else if(gauges.includes(prev)||selected?.query||(!tile&&!selected&&pattern.value==="FF FE 57 {value:f32le}")){
        select(lookup(({slider:0x15,toggle:0x32,button:2,number:0x46})[k]));
      }else if(k==="toggle"){
        $("[data-min]").value=0;$("[data-max]").value=1;
      }
      kind.value=k; previewFrame();
    }
    el.querySelector(".cmd-tools").onclick=e=>{if(e.target.dataset.tool)choose(e.target.dataset.tool);};
    kind.oninput=()=>{autoKind=false;};
    kind.onchange=()=>{
      if(gauges.includes(kind.value)){
        $("[data-meta]").textContent="实时仪表";
        $("[data-help]").textContent="绑定通道，仪表仅读取数据。";
        channel.onchange();
      }else if(!selected){$("[data-meta]").textContent="自定义字节模板";$("[data-help]").textContent="核对发送字节和参数范围。";}
      previewFrame();
    };
    $("section").oninput=previewFrame;
    confirm.onclick=()=>{const t=previewFrame();if(t){save(t);el.close();}};
    el.addEventListener("keydown",e=>e.stopPropagation());
    el.onclose=()=>el.remove();
    document.body.append(el);
    select(lookup(tile?.source??start),tile);
    if(tile?.type==="gauge")choose(tile.kind||"gauge");
    if(kindHint)choose(kindHint);
    el.showModal();
    list.querySelector('[aria-pressed="true"]')?.scrollIntoView({block:"nearest"});
    if(start!=null) search.focus();else pattern.focus();
  }

  function attach(body,tile,api) {
    body.classList.add("cmd-tile");
    let plan;
    try{plan=parse(tile.template);}catch(e){body.textContent=e.message;return;}
    const fields=document.createElement("div"), preview=document.createElement("div"), send=document.createElement("button");
    fields.className="cmd-fields";preview.className="cmd-preview";send.className="btn btn-primary cmd-send";
    send.textContent=tile.kind==="button"?tile.title:"发送";
    inputs(fields,plan,tile.values);
    fields.hidden=tile.kind==="button";
    body.append(fields);
    if(tile.kind==="slider"||tile.kind==="toggle"){
      const input=fields.querySelector("input"), pick=document.createElement("input");
      if(!input||plan.names.length!==1){body.textContent="请重新配置占位符";return;}
      Object.assign(input,{min:tile.min,max:tile.max});
      Object.assign(pick,{type:tile.kind==="slider"?"range":"checkbox",min:tile.min,max:tile.max,step:tile.step,
        value:input.value,checked:Number(input.value)===tile.max});
      pick.setAttribute("aria-label",tile.title);
      if(tile.kind==="toggle"){input.readOnly=true;pick.setAttribute("role","switch");}
      pick.style.accentColor=tile.color||"var(--accent)";
      pick.oninput=()=>{input.value=pick.type==="range"?pick.value:(pick.checked?tile.max:tile.min);refresh();};
      input.oninput=()=>{pick.value=input.value;};
      fields.append(pick);
    }
    function refresh(){
      try {
        const values=valuesOf(fields);
        if(!fields.hidden&&Array.from(fields.querySelectorAll("[data-key]")).some(x=>!x.validity.valid)) throw Error("参数为空或超出范围");
        const b=encode(plan,values);
        if(b.length===7&&b[0]===255&&b[1]===254)validate(b[2],new DataView(b.buffer).getFloat32(3,true));
        preview.textContent=tile.managed?"查询号自动分配":fmt(b);
        preview.classList.remove("bad");send.disabled=false;return b;
      }catch(e){preview.textContent=e.message;preview.classList.add("bad");send.disabled=true;}
    }
    fields.oninput=refresh;
    send.onclick=()=>{const b=refresh();if(b) transmit(b,api,tile.title,tile.managed);};
    if(tile.color)send.style.borderLeft="5px solid "+tile.color;
    if(tile.h<=1.25)body.classList.add("cmd-short");
    if(tile.kind==="button")send.classList.add("cmd-fixed");
    body.append(preview,send);refresh();
  }

  const panels=[
    [[0x10,"电频率","Hz"],[0x11,"升频斜率","Hz/s"],[0x12,"对齐电流","A"],[0x13,"补偿电压","V"],[0x14,"V/F 斜率","V/Hz"],[0x15,"目标转速","RPM"]],
    [[0x64,"目标转速","RPM"],[0x68,"强拖 Iq","A"],[0x69,"升频斜率","RPM/s"],[0x12,"对齐电流","A"],[0x67,"切入 SMO"],[0x65,"退出强拖"]],
    [[0x20,"Id 目标","A"],[0x21,"Iq 目标","A"],[0x44,"电流带宽","Hz"],[0x40,"电流 Kp","V/A"],[0x41,"Ki × Ts","V/A"],[0x42,"角度源"],[0x43,"清积分"]],
    [[0x15,"目标转速","RPM"],[0x46,"速度 Kp","A/rpm"],[0x47,"速度 Ki","A/(rpm·s)"],[0x32,"速度外环"],[0x33,"测速低通","Hz"],[0x36,"角度环限幅","RPM"]],
    [[0x57,"目标机械角","°"],[0x59,"位置 Kp","rpm/rad"],[0x5A,"位置限速","RPM"],[0x58,"控制模式"],[0x34,"角度环 Kp","rpm/rad"],[0x35,"启用阈值","RPM"],[0x36,"输出限幅","RPM"]],
    [[0x64,"目标转速","RPM"],[0x6A,"PLL Kp"],[0x6B,"PLL Ki"],[0x6C,"自动切换"],[0x5B,"观测器"],[0x67,"切入闭环"],[0x65,"退出无感"]],
    [[5,"电流校零"],[0x54,"自动标定"],[0x56,"电角度零点","rad"],[0x5F,"编码器方向"],[0x5D,"参数辨识"],[0x50,"保存标定"],[0x51,"擦除校准"]],
    [[0x37,"齿槽补偿"],[0x38,"启动齿槽标定"],[0x39,"擦除齿槽表"],[0x6F,"读取硬件"],[2,"停止"]]
  ];
  const monitors=[[1,2,8,11],[0,1,2,3],[0,1,2,3],[0,1,3,4],[0,2,3,5],[3,4,7,11],[0,1,2,3],[0,1,5,6]];
  function preset(body,group,api) {
    body.classList.add("cmd-preset");
    const note=document.createElement("div");
    note.className="cmd-note";
    note.textContent="切换上报组不改变控制模式，发送前核对模式";
    body.append(note);
    for(const [id,label,unit] of panels[group.id]){
      const c=lookup(id);
      const row=document.createElement("div");
      row.className="cmd-row";
      row.dataset.cid=id;
      row.title=c.hex+" · "+c.name+" · "+c.unit+" "+c.hint;
      const lbl=document.createElement("span");
      lbl.innerHTML='<small>'+c.hex+'</small> '+label;
      const control=document.createElement("div");
      let get=()=>c.defVal;
      if(c.kind==="number" && !c.values){
        const input=document.createElement("input");
        input.type="number";input.step="any";input.required=true;
        input.setAttribute("aria-label",label);input.placeholder=c.unit;
        get=()=>input.valueAsNumber;
        control.append(input);
        if(id===0x57){
          input.placeholder="单圈角度";
          const sel=document.createElement("select");
          sel.setAttribute("aria-label","角度单位");sel.innerHTML="<option>°</option><option>rad</option>";
          control.append(sel);
          let last="°";
          sel.onchange=()=>{
            if(Number.isFinite(input.valueAsNumber)) input.value=String(Number((input.valueAsNumber*(last==="°"?Math.PI/180:180/Math.PI)).toPrecision(12)));
            last=sel.value;
          };
          get=()=>position(input.valueAsNumber,sel.value);
        }else if(unit){
          const u=document.createElement("small");u.textContent=unit;control.append(u);
        }
      }else if(c.values?.length>1){
        const pick=document.createElement("select");
        pick.setAttribute("aria-label",label);
        const names=({0x58:["速度模式","位置模式"],0x42:["开环","编码器"],0x5F:["反向","翻转","正向","自动"]})[id]||["关闭","开启"];
        c.values.forEach((v,i)=>pick.add(new Option(names[i],String(v))));
        pick.value=c.defVal;control.append(pick);get=()=>Number(pick.value);
      }else control.textContent=c.query?"读取反馈":"固定动作";
      const send=document.createElement("button");send.className="btn";send.textContent=c.query?"查询":"发送";
      send.onclick=()=>{
        try {
          const v=get();validate(id,v);
          dispatch(id,v,api);
        }catch(e){api.toast(e.message);}
      };
      row.append(lbl,control,send);body.append(row);
    }
  }
  window.WorkbenchCommands={catalog,parse,encode,fmt,validate,dispatch,transmit,position,editor,attach,preset,monitors,panels};
})();

