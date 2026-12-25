const test = require("node:test");
const assert = require("node:assert/strict");
const lab = require("../Koitoyuu-Scope/ui/scope-lab.js");

const vp = {
  full_t_min: 1, full_t_max: 4, view_t_min: 1.5, view_t_max: 2.5,
  live_channel_count: 2, buffered_frames: 15001, is_streaming: false, bookmark_count: 0
};
const trace = {key:"CH1",label:"Iq",t:[1.5,2,2.5],y:[0,1,2],gain:1.5,plot_id:"p"};
const near = (v,expected) => assert.ok(Math.abs(v-expected)<1e-8,`${v} != ${expected}`);

test("time ranges use ms for labels, clamp to samples and honor reversed cursors", ()=>{
  assert.equal(lab.ms(0.0002),"0.2 ms");
  assert.deepEqual(lab.bounds(vp),[1.5,2.5]);
  assert.deepEqual(lab.bounds(vp,[2,0]),[1,2]);
  assert.throws(()=>lab.bounds(vp,[8,9]));
  assert.throws(()=>lab.bounds(null));
  assert.deepEqual(lab.playbackWindow(1.2,.5,1,4),[1,1.5]);
  assert.deepEqual(lab.playbackWindow(6,.5,1,4),[3.5,4]);
});

test("trigger capture waits for the post-trigger samples unless offline", ()=>{
  const a = lab.captureWindow(2,.2,25,1,2.11,true);
  assert.equal(a.waiting,true);
  near(a.lo,1.95);
  const b = lab.captureWindow(2,.2,25,1,2.15,false);
  near(b.hi,2.15);
  assert.equal(b.waiting,false);
  const c = lab.captureWindow(1,.2,30,1,2,true);
  assert.equal(c.lo,1);
  assert.equal(c.clipped,true);
  assert.equal(c.waiting,false);
});

test("references preserve the raw signal, physical gain and shared axis", ()=>{
  const ref = lab.alignReference(trace,-1,"A","p");
  assert.deepEqual(ref.t,[.5,1,1.5]);
  assert.deepEqual(trace.t,[1.5,2,2.5]);
  assert.equal(ref.gain,trace.gain);
  assert.equal(ref.baseKey,trace.key);
  assert.equal(ref.sourceKey,trace.key);
  assert.equal(ref.dashed,true);
});

test("mathematical channels and markers retain unique identifiers", ()=>{
  const profile = {math_channels:[{id:"M0"},{alias:"lab_1"}],plots:[{id:"p"}]};
  const m = lab.formula(profile,{plot_id:"none"},"lpf(CH0, 0.1)","I","A");
  assert.equal(m.id,"M2");
  assert.equal(m.plot_id,"p");
  assert.throws(()=>lab.formula(profile,null," ","",""));
  const a={text:"apply",time_s:1},b={text:"stop",time_s:3};
  assert.deepEqual(lab.mergeEvents([a,b],[a]),[b,a]);
  assert.equal(lab.escapeHtml("<name>"),"&lt;name&gt;");
  assert.equal(lab.subset([{name:"PI",group:"3",note:"Test Run"}],"test").length,1);
});

// Minimal event adapter. Buttons and inputs come from the actual production markup.
function rig(t, replies = {}) {
  const markup=lab.labMarkup();
  const element = dataset => ({
    dataset,style:{},value:"",options:[],children:[],selectedOptions:[{text:"上升沿"}],
    get valueAsNumber(){return Number(this.value);},
    checkValidity:()=>true, getAttribute(){},setAttribute(){}, removeAttribute(){},
    classList:{add(){},remove(){},toggle(){}},closest(){return this;}
  });
  const entries = kind => Object.fromEntries([...markup.matchAll(new RegExp(`data-${kind}="([^"]+)"`,"g"))]
    .map(m=>[m[1], element({[kind]:m[1]})]));
  const el=entries("el"),btn=entries("do"),tab=entries("tab"),page=entries("page");
  assert.ok(btn.arm && btn.mark && el.triggerKey && el.stats && page.history);
  const panel = {...element({}),
    append(){},querySelectorAll(q){return Object.values(q==="section"?page:q==="nav button"?tab:el);},
    querySelector(q){
      if(q===".sl-body") return {};
      const m=q.match(/data-(tab|page|do)="(\w+)"/);
      return ({tab,page,do:btn})[m[1]][m[2]];
    },addEventListener(type,cb){this[type]=cb;}
  };
  const click=key=>panel.click({target:btn[key]});
  const calls=[], windows=[], profile={channels:[{index:0},{index:1,name:"Iq",visible:false}],math_channels:[],plots:[]};
  t.mock.method(global,"setInterval",()=>0);
  const doc=global.document;
  global.document={createElement:()=>panel,body:{append(){}},addEventListener(){}};
  t.after(()=>global.document=doc);
  const invoke=async(cmd,{args,...other})=>{
    calls.push({cmd,args,...other});
    if (replies[args?.action || cmd]) return replies[args?.action || cmd](args || other);
    if(cmd==="cut_slice_cmd") return {sample_count:501};
    if(cmd==="get_viewport") return {traces:[trace]};
    if(cmd==="record_action") {
      switch(args.action) {
        case "edge":return {time_s:2,full_t_max:4};
        case "stats":return {sample_count:4,stats:[{min:1,rms:2,max:3}],t_start:1.5,t_end:2.5};
        case "mark":return {text:args.text,time_s:args.time_s??4};
        case "step":return {time_s:1.0002};
        case "list":return {records:[{name:"test",id:"1",channels:2,t_min:1.5,t_max:2.5,started_ms:1}]};
        case "compare":return {traces:[trace]};
      }
    }
    throw new Error("unexpected " + cmd);
  };
  const labUI = lab.create({invoke,getProfile:()=>profile,getCursors:()=>[2.5,1.5],
    onLoad:r=>labUI.update(r.viewport),
    onPersist(){},setRange:(...args)=>windows.push(args),redraw(){},showToast(){}});
  labUI.update(vp);
  for(const [key,value] of Object.entries({pre:30,duration:100,threshold:0,span:100,edge:"rising",triggerKey:"CH1",measureKey:"CH1"})) el[key].value=value;
  el.saveTrigger.checked=true;
  return {labUI,el,btn,click,calls,windows};
}

test("single trigger uses hidden CH1, archives the exact window and overlays an event",async t=>{
  t.mock.method(global,"setTimeout",()=>0);
  const {labUI,click,calls,windows}=rig(t);
  await labUI.open("trigger");
  await click("arm");
  assert.equal(calls[0].args.key,"CH1");
  assert.equal(calls[0].args.action,"edge");
  const slice=calls.find(c=>c.cmd==="cut_slice_cmd");
  near(slice.t1,1.97);
  near(slice.t2,2.07);
  assert.deepEqual(windows,[[slice.t1,slice.t2]]);
  assert.equal(labUI.overlay().markers[0].time_s,2);
  await labUI.mark("Kp 0.03");
  assert.equal(labUI.overlay().markers[0].time_s,4);
  labUI.reset();
  assert.deepEqual(labUI.overlay(),{traces:[],markers:[]});
});

test("continuous live threshold starts on an empty source, waits for post-trigger data and rearms",async t=>{
  const queue=[];
  t.mock.method(global,"setTimeout",(cb,ms)=>{if (ms===80) queue.push(cb);return 1;});
  t.mock.method(global,"clearTimeout",()=>{});
  let end = null;
  const {labUI,el,btn,click,calls,windows}=rig(t,{
    status:()=>({full_t_max:end,full_t_min:0}),
    edge:({direction})=>({time_s: direction==="above"?1:2,full_t_min:0, full_t_max:end})
  });
  labUI.update({...vp,buffered_frames:0,full_t_min:0,full_t_max:5,is_streaming:true});
  await labUI.open("trigger");
  el.edge.value = "above";
  await click("repeat");
  assert.equal(btn.repeat.disabled,true);
  assert.equal(calls.length,1);
  end=1.02;
  labUI.update({...vp,full_t_min:0,full_t_max:end,is_streaming:true});
  await queue.shift()();
  assert.equal(windows.length,0);
  assert.ok(calls.at(-1).args.t_min<0);
  end=1.1;
  await queue.shift()();
  assert.equal(windows.length,1);
  near(windows[0][1],1.07);
  end=2.2;
  await queue.shift()();
  assert.equal(windows.length,2);
  assert.equal(calls.at(-1).args.direction,"rising");
  assert.equal(calls.at(-1).args.t_min,1.1);
  assert.equal(labUI.overlay().markers.length,1);
  assert.ok(calls.every(v=>v.cmd!=="cut_slice_cmd"));
  labUI.pause();
  await queue.shift()();
  assert.equal(windows.length,2);
  assert.equal(btn.repeat.disabled,false);
});

test("loading a recording replaces stale events and repositions playback even after empty data",async t=>{
  t.mock.method(global,"setTimeout",()=>0);
  const {labUI,el,click,calls}=rig(t,{
    load:()=>({t_min:1,t_max:4,frames:15001,viewport:vp,markers:[{time_s:2,text:"Ki 4"}]})
  });
  labUI.reset();
  await labUI.open("history");
  await click("play");
  assert.match(el.info.textContent,/先打开/);
  await click("load");
  assert.equal(calls.at(-1).args.id,"1");
  assert.deepEqual(labUI.overlay().markers,[{time_s:2,text:"Ki 4"}]);
  assert.match(el.position.textContent,/1000 ms/);
  await click("compare");
  assert.equal(labUI.overlay().traces[0].sourceKey,"CH1");
  el.compareKey.value="CH3";
  await click("compare");
  assert.match(el.info.textContent,/原始采样/);
  labUI.reset();
  assert.deepEqual(labUI.overlay(),{traces:[],markers:[]});
  assert.equal(el.position.textContent,"—");
});

test("source changes discard in-flight reference requests", async t=>{
  t.mock.method(global,"setTimeout",()=>0);
  let finish;
  const {labUI,click}=rig(t,{compare:()=>new Promise(resolve=>{finish=resolve;})});
  await labUI.open("history");
  const pending=click("compare");
  labUI.reset();
  finish({traces:[trace]});
  await pending;
  assert.equal(labUI.overlay().traces.length,0);
});

test("measurement avoids undersampled FFT, reference pinning, replay stepping and comparison",async t=>{
  t.mock.method(global,"setTimeout",()=>0);
  const {labUI,click,el,calls,windows}=rig(t);
  await labUI.open("measure");
  await click("measure");
  assert.match(el.stats.innerHTML,/有效值/);
  assert.equal(calls.length,1);
  await click("pin");
  assert.equal(labUI.overlay().traces[0].key,"REF_CH1");
  await click("unpin");
  assert.equal(labUI.overlay().traces.length,0);
  await labUI.open("history");
  await click("forward");
  near(windows[0][0],1);
  near(labUI.overlay().markers[0].time_s,1.0002);
  await click("compare");
  assert.equal(labUI.overlay().traces[0].sourceKey,"CH1");
});
