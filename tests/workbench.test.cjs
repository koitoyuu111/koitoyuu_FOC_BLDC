const test=require("node:test"),assert=require("node:assert/strict");
const path=require("node:path"),fs=require("node:fs");
global.window={};
require("../Koitoyuu-Scope/ui/foc4310.js");
require("../Koitoyuu-Scope/ui/workbench-commands.js");
const c=window.WorkbenchCommands;
const hw=path.join(__dirname,"../4310-完整固件工程-R2/koitoyuu_FOC_4310/MDK-ARM/Hardware");
const source=f=>fs.readFileSync(path.join(hw,f),"utf8");
const frame=(s,v)=>c.fmt(c.encode(c.parse(s),v));
test("catalog matches every R2 command symbol, dispatcher and default frame",()=>{
  const defines=Object.fromEntries([...source("vofa_proto.h").matchAll(/#define\s+(VOFA_\w+_ID)\s+(0x\w\w)u/g)].map(m=>[m[1],m[2]]));
  const pairs=[...source("vofa.h").matchAll(/\b(CMD_\w+)\s*=\s*(\w+)/g)].map(([,k,v])=>[k,Number(defines[v]||v)]);
  assert.equal(pairs.length,65);
  assert.deepEqual(Object.fromEntries(c.catalog.map(item=>[item.symbol,item.id])),Object.fromEntries(pairs));
  const code=source("vofa_cmd.c").replace(/\/\*[^]*?\*\//g,"");
  for(const item of c.catalog){
    assert.match(code,new RegExp("\\b"+item.symbol+"\\b"));
    assert.ok(item.category);
    c.validate(item.id,item.defVal);
    assert.equal(frame(item.template,{value:item.defVal}),window.Foc4310.buildFrameHex(item.id,item.defVal));
  }
  assert.equal(c.panels.length,9);
  for(const group of c.panels){
    for(const [id] of group)assert.ok(c.catalog.some(it=>it.id===id));
    assert.ok(group.some(([id])=>id===0x44),"every workspace group should expose 0x44 bandwidth");
  }
  for(const id of [0x57,0x58,0x59,0x5a])assert.ok(c.panels[4].some(([cmd])=>cmd===id));
});
test("fixed bytes, adjacent fields, repeats, Unicode and all integer widths",()=>{
  assert.equal(frame("aafe 0x10, 11",{}),"AA FE 10 11");
  assert.equal(frame("FFFE57{value}",{value:1}),"FF FE 57 00 00 80 3F");
  assert.equal(frame("{值:i8}{值:i16be}{值:i32le}",{"值":-2}),"FE FF FE FE FF FF FF");
  assert.equal(frame("{i:u8}{x:u16}{y:u32be}",{i:255,x:256,y:4294967295}),"FF 00 01 FF FF FF FF");
  assert.equal(frame("{v:f32be} {v:f64le}",{v:1}),"3F 80 00 00 00 00 00 00 00 00 F0 3F");
});
test("invalid templates and numeric overflow block transmission",()=>{
  for(const t of ["","F","GG","AAA","{a:f8}","{x","{constructor}","{value:u64}","FF".repeat(1025)])assert.throws(()=>c.parse(t));
  for(const [t,v] of [["u8",-1],["u16le",65536],["i16",1.1],["f32",1e100],["f32",""],["f64",Infinity]])assert.throws(()=>frame("{a:"+t+"}",{a:v}));
  for(const [id,v] of [[0x31,9],[0x64,1500],[0x5E,5],[0x69,150],[0x58,2],[0x57,10000]])assert.throws(()=>c.validate(id,v));
});
test("mechanical target is normalized before f32 encoding, including small degree values",()=>{
  for(const x of [-90,0,1,5,90,360,450]) {
    const rad=c.position(x,"°");
    assert.ok(Math.abs(rad-((x%360+360)%360)*Math.PI/180)<1e-10);
    assert.ok(Math.abs(rad-c.position(x*Math.PI/180,"rad"))<1e-10);
  }
});
test("custom bytes preserve HEX and standard switch uses group-aware dispatch",()=>{
  const log=[];
  const api={send:(id,v)=>log.push([id,v]),diag:{sendHex:s=>log.push(s)},toast:e=>assert.fail(e)};
  c.transmit(c.encode(c.parse("FF FE 31 {x}"),{x:4}),api);
  c.transmit(c.encode(c.parse("AA {id:u8} DD"),{id:16}),api);
  window.confirm=()=>false;
  c.transmit(c.encode(c.parse("FF FE 51 {x}"),{x:1}),api);
  assert.deepEqual(log,[[49,4],"AA 10 DD"]);
});


test("App 3.1 key parameter order, access and limits match the firmware",()=>{
  require("../Koitoyuu-Scope/ui/tune-list.js");
  const list=window.TuneList;
  const rows=source("tune.def").trim().split(/\r?\n/);
  assert.equal(rows.length,45);
  assert.equal(list.length,rows.length);
  rows.forEach((line,i)=>{
    const [id,key,min,max]=line.match(/\(([^)]+)\)/)[1].split(/,\s*/);
    assert.equal(+id,i);
    assert.equal(list[i].key,key.replace(/^M0_Param\.|^g_smo_|^tune_/,"").replace(/^lpf$/,"lp"));
    assert.equal(line.startsWith("RW"),i<31);
    assert.equal(list[i].min,i<31?+min:undefined);
    assert.equal(list[i].max,i<31?+max:undefined);
  });
});

require("../Koitoyuu-Scope/ui/layout.js");
const {gridRect, drawerWidth}=window.FluxLayout;
test("workbench eight resize directions anchor the opposite edges, clamp and preserve the original",()=>{
  for(const type of ["plot","command","hardware","tuning","preset","mode_bar","value","gauge","slider","button","terminal"]) {
    const tile=Object.freeze({x:3,y:2,w:5,h:4,type});
    for(const edge of ["n","s","e","w","ne","sw","nw","se"]) {
      for(const dx of [-12,0,1,12]) for(const dy of [-8,0,1,8]) {
        const {x,y,w,h}=gridRect(tile,edge,dx,dy,12,8);
        assert.ok(x>=0&&y>=0&&x+w<=12&&y+h<=8);
        assert.ok(w>=2&&h>=(type==="plot"?2:1));
        if(!edge.includes("w"))assert.equal(x,3);
        if(!edge.includes("n"))assert.equal(y,2);
        if(!edge.includes("e"))assert.equal(x+w,8);
        if(!edge.includes("s"))assert.equal(y+h,6);
      }
    }
    assert.deepEqual(gridRect(tile,"nw",1,1,12,8),{x:4,y:3,w:4,h:3});
    assert.deepEqual(gridRect(tile,"se",15,15,12,8),{x:3,y:2,w:9,h:6});
    assert.deepEqual(gridRect(tile,"move",-10,20,12,8),{x:0,y:4,w:5,h:4});
  }
});
test("drawer percentage uses relative movement and snaps to common widths",()=>{
  assert.equal(drawerWidth(100,-149,300),50);
  assert.equal(drawerWidth(50,49,300),67);
  assert.equal(drawerWidth(80,-300,300),30);
  assert.equal(drawerWidth(33,300,300),100);
  assert.equal(drawerWidth(60,-3,300),59);
});

const {freeRect}=window.FluxLayout;
test("fractional layout, 5px magnet, guides and modifier keys",()=>{
  const t={type:"gauge",x:2,y:1,w:3,h:2},peers=[{x:5.4,y:2,w:2,h:3}];
  const drag=(dx,dy,keys)=>freeRect(t,"se",dx,dy,100,80,peers,keys);
  assert.deepEqual(drag(24,20).rect,{x:2,y:1,w:3.24,h:2.25});
  assert.equal(drag(38,0).gx,5.4);
  assert.equal(drag(38,0,{altKey:true}).rect.w,3.38);
  assert.equal(drag(60,0,{shiftKey:true}).rect.w,4);
  assert.equal(drag(500,-500).rect.h,1);
  assert.equal(freeRect(t,"move",-400,20,100,80,peers).rect.x,0);
});
require("../Koitoyuu-Scope/ui/journal.js");
const {faults,snapshot,differences}=window.ExperimentJournal;
test("fault edges ignore ordinary stops, a historical reason and an unchanged latch",()=>{
  const normal={flags:6,driver:0,step:0,reason:8};
  let p=faults(normal); assert.deepEqual(p.entered,[]);
  for(const reason of [1,3,4,5,6]){p=faults({...normal,reason},p);assert.deepEqual(p.entered,[]);}
  p=faults(normal,p);assert.deepEqual(p.entered,["编码器失效"]);
  const estop={...normal,flags:4102,reason:2};
  p=faults(estop,p);assert.deepEqual(p.entered,["急停锁存"]);
  assert.deepEqual(faults(estop,p).entered,[]);
  assert.deepEqual(faults({...normal,flags:2,driver:3,step:1}).entered,["启动中断","驱动配置异常","nFAULT 低"]);
});
test("snapshots are detached, keyed by field and compare at MCU precision",()=>{
  const f=[{key:"x"},{key:"y"}],board={version:"3",values:[0.1,10]};
  const a=snapshot(board,f);
  board.values[1]=30;
  const b=snapshot(board,f);
  assert.equal(a.values.y,10);
  b.values.x=Math.fround(0.1);
  assert.deepEqual(differences([...f].reverse(),a,b).map(v=>v.delta),[-20,0]);
  assert.ok(differences(f,a,null).every(v=>v.delta===null));
});

test("real f32 range endpoints survive snapshot staging while actual overflow is rejected",()=>{
  const {draft}=window.ExperimentJournal;
  const fields=[{key:"spd_iq_max",min:0.01,max:0.8}];
  const stage=v=>draft({values:{spd_iq_max:Math.fround(v)}},fields);
  assert.deepEqual(stage(.8),[.8]);
  assert.deepEqual(stage(.01),[.01]);
  assert.throws(()=>stage(.801));
  assert.throws(()=>stage(.009));
});

test("current PI command defaults track the firmware bandwidth and motor constants",()=>{
  const param=key=>Number(source("Moto.h").match(new RegExp("#define\\s+"+key+"\\s+\\(([\\d.]+)f\\)"))[1]);
  const w=2*Math.PI*param("CUR_BW_DEF_HZ");
  for(const [id,value] of [[0x40,w*param("M_4310_Ls")],[0x41,w*param("M_4310_Rs")/param("Cur_Loop_Fre")]]){
    assert.ok(Math.abs(c.catalog.find(x=>x.id===id).defVal-value)<1e-6);
  }
  assert.deepEqual(window.TuneList.filter(x=>x.reserved).map(x=>x.key),["low_gain","vlow_gain"]);
});
