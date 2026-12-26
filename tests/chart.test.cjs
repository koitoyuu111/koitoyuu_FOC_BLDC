// Run with node --test tests/chart.test.cjs. All production paths use seconds.
const test = require("node:test");
const assert = require("node:assert/strict");
const {
  ScopeChart, zoom, constrain, ticks, fitExtent, nearest, visibleExtent, autoBounds
} = require("../Koitoyuu-Scope/ui/scopechart.js");

const equal = (actual, expected) => assert.ok(Math.abs(actual - expected) < 1e-9, actual + " != " + expected);
const tr = {key:"CH0", label:"Iq", t:[0,.1,.2,.3,.4], y:[-8, 0, 2, 0, 8]};
const rpm = {key:"CH1", label:"RPM", t:[0,.2,.4], y:[1000, 3000, 1200]};
const opts = {mode:"shared", style:"line", zero:false, autoY:true, sync:true, nav:true};
const vp = {
  traces:[tr,rpm], full_t_min:0, full_t_max:.4, view_t_min:.1, view_t_max:.3,
  cursor_t1:.14, cursor_t2:.24, cursor_enabled:false, follow:false
};
function pointer(x, y, extra = {}) {
  return {clientX:x, clientY:y, pointerId:1, button:0, preventDefault() {}, stopPropagation() {}, ...extra};
}
function fixture(settings = {}) {
  const calls = [];
  const chart = Object.create(ScopeChart.prototype);
  Object.assign(chart, {
    box: {x:60,y:10,w:400,h:200,nav:30},
    opts: {
      onRange(lo,hi,reason,c,commit) { assert.equal(c,chart); calls.push([reason,lo,hi,commit]); },
      onCursors(...args) { calls.push(["cursor", ...args]); },
      onSync(...args) { calls.push(["sync", ...args]); },
      onVisibilities(...args) { calls.push(["visible", ...args]); }
    },
    scheduleRender() {},
    colors: {},
    settings: {...opts, ...settings},
    axes:new Map(), past:[], future:[], trails:[], vp:{}, lastWheel:0,
    overlay: {
      style:{}, getBoundingClientRect:() => ({left:0,top:0}),
      setPointerCapture() {}, hasPointerCapture:() => false
    }
  });
  chart.setData(vp);
  chart.prepareAxes();
  return {chart, calls};
}
function drag(chart, x1, y1, x2, y2, modifiers={}) {
  chart.pointerDown(pointer(x1,y1,modifiers));
  chart.pointerMove(pointer(x2,y2,modifiers));
  chart.pointerEnd(pointer(x2,y2,modifiers),true);
}

test("visible bounds include true peaks, clipped edges, gains and constant signals", () => {
  assert.deepEqual(visibleExtent(tr,[.1,.3],"line"), [0,2]);
  assert.deepEqual(visibleExtent({...tr,gain:-3},[.1,.3],"line"), [-6,-0]);
  const [lo,hi] = visibleExtent(tr,[.15,.18],"line");
  equal(lo,1); equal(hi,1.6);
  assert.deepEqual(visibleExtent(tr,[.15,.18],"step"), [0,0]);
  const spike = {...tr,y:[0,0,1e9,0,0]};
  assert.ok(autoBounds([spike],[0,.4],opts).get("*")[1] > 1e9);
  assert.deepEqual(fitExtent([0,0],false),[-1,1]);
  assert.deepEqual(fitExtent([5,5],false),[4.75,5.25]);
  assert.ok(Number.isNaN(nearest(tr,-1)));
  assert.equal(nearest(tr,.151),2);
  assert.equal(nearest(tr,.4),8);
});

test("cursor readings use original samples and reject stale measurements", async () => {
  const {chart} = fixture();
  const requests = [];
  chart.opts.readAt = t => new Promise(resolve => requests.push({t,resolve}));
  chart.setCursors(true, .14, .24);
  const stale = chart.sampleCursors();
  chart.setCursors(true, .16, .23);
  const current = chart.sampleCursors();
  assert.deepEqual(requests.map(q=>q.t), [.14,.24,.16,.23]);
  requests[2].resolve({CH0:0});
  requests[3].resolve({CH0:9});
  await current;
  requests[0].resolve({CH0:99});
  requests[1].resolve({CH0:100});
  await stale;
  assert.deepEqual(chart.cursorValues(tr), [0,9]);
  assert.deepEqual(chart.cursorValues({...tr,key:"REF_CH0"}), [2,2]);
  chart.setData({...vp,traces:[]});
  assert.equal(chart.samples,null);
});

test("fixed Y settings preserve zero and survive re-creation", () => {
  const {chart} = fixture({autoY:false, yMin:0, yMax:3});
  assert.deepEqual(chart.axes.get("*"), [0,3]);
  chart.setSettings({autoY:false,yMin:-4,yMax:0,axes:null});
  chart.prepareAxes();
  assert.deepEqual(chart.axes.get("*"),[-4,0]);
  chart.visibility({CH0:false, CH1:false});
  chart.prepareAxes();
  assert.equal(chart.axes.size, 0);
  chart.visibility({CH0:true, CH1:true});
  chart.prepareAxes();
  assert.deepEqual(chart.axes.get("*"),[-4,0]);
  assert.deepEqual(fixture(chart.getSettings()).chart.axes.get("*"),[-4,0]);
});

test("hidden histories stay available, separate scales retain original values", () => {
  const {chart, calls} = fixture();
  assert.ok(chart.axes.get("*")[1] > 3000);
  chart.visibility({CH1:false});
  chart.prepareAxes();
  assert.ok(chart.axes.get("*")[1] < 3);
  assert.deepEqual(calls.at(-1),["visible",{CH1:false}]);
  chart.visibility({CH1:true});
  chart.prepareAxes();
  assert.ok(chart.axes.get("*")[1] > 3000);
  assert.equal(chart.traces[1].y,rpm.y);
  chart.setSettings({mode:"stacked",zero:true});
  chart.prepareAxes();
  assert.equal(chart.lanes.get("CH0").h,100);
  assert.equal(chart.lanes.get("CH1").y,110);
  for (const pair of chart.axes.values()) equal(-pair[0],pair[1]);
  chart.setSettings({mode:"independent"});
  chart.prepareAxes();
  assert.equal(chart.lanes.get("CH1").y,10);
  assert.ok(chart.axes.get("CH0")[1] < 3);
  const ref = {...tr,key:"ref",baseKey:"CH0",dashed:true,gain:10};
  const axes = autoBounds([tr,ref,rpm],[.1,.3],chart.settings);
  assert.equal(axes.size,2);
  assert.ok(axes.get("CH0")[1] > 20);
});

test("wheel anchors time at cursor, shift only changes Y, ctrl does both", () => {
  const {chart,calls} = fixture();
  chart.wheel(pointer(160,112,{deltaY:-100}));
  const [lo,hi] = chart.range;
  equal(lo+.25*(hi-lo),.15);
  assert.ok(hi-lo < .2);
  assert.equal(chart.settings.autoY,true);
  assert.equal(calls[0][0],"zoom");
  const old = chart.axes.get("*");
  chart.wheel(pointer(160,112,{deltaY:-100,shiftKey:true}));
  assert.deepEqual(chart.range,[lo,hi]);
  assert.equal(chart.settings.autoY,false);
  assert.ok(chart.axes.get("*")[1] < old[1]);
  const y2 = chart.axes.get("*");
  chart.wheel(pointer(160,112,{deltaY:-100,ctrlKey:true}));
  assert.ok(chart.axes.get("*")[1] < y2[1]);
  assert.ok(chart.range[1]<hi);
  chart.undo();
  assert.deepEqual(chart.range,[.1,.3]);
  chart.undo(true);
  assert.ok(chart.range[1]<hi);
  chart.fit();
  assert.deepEqual(calls.at(-1),["fit",null,null,true]);
  assert.deepEqual(chart.range,[0,.4]);
  assert.equal(chart.settings.autoY,true);
  chart.live();
  assert.deepEqual(calls.at(-1),["live",null,null,true]);
});

test("background viewport cannot interrupt drag, pan ends with final fetch", () => {
  const {chart,calls} = fixture();
  chart.pointerDown(pointer(180,80));
  chart.pointerMove(pointer(280,80));
  equal(chart.range[0],.05);
  chart.setData({...vp,view_t_min:.2,view_t_max:.4,follow:true});
  equal(chart.range[0],.05);
  assert.equal(chart.follow,false);
  chart.pointerEnd(pointer(280,80),true);
  assert.equal(calls[0][3],false);
  assert.equal(calls[1][3],true);
  equal(calls[1][1],.05); equal(calls[1][2],.25);
  drag(chart,160,217,60,217);
  equal(chart.range[0],.1);
  const old = chart.axes.get("*");
  drag(chart,10,80,10,100);
  assert.ok(chart.axes.get("*")[0]>old[0]);
  equal(chart.range[0],.1);
  chart.action("sync");
  assert.deepEqual(calls.at(-1),["sync",false]);
});

test("rectangle zoom, navigation handles, cursors and width preservation", () => {
  const {chart,calls} = fixture();
  drag(chart,360,160,160,60,{shiftKey:true});
  equal(chart.range[0],.15); equal(chart.range[1],.25);
  assert.equal(chart.settings.autoY,false);
  chart.undo();
  drag(chart,160,242,110,242);
  equal(chart.range[0],.05); equal(chart.range[1],.3);
  drag(chart,220,242,260,242);
  equal(chart.range[0],.09); equal(chart.range[1],.34);
  chart.action("cursor");
  const t2 = chart.t2;
  drag(chart,160,30,260,30);
  equal(chart.t1,.215); equal(chart.t2,t2);
  assert.equal(calls.at(-1)[4],true);
  assert.match(chart.measureText(),/ms .* Hz$/);
  assert.deepEqual(constrain([2,3],[0,2]),[1,2]);
  assert.deepEqual(constrain([-3,5],[0,2]),[0,2]);
  assert.deepEqual(zoom([0,4],.5,.5),[1,3]);
});

test("all modes draw millisecond axes, finite geometry and markers", () => {
  const {chart} = fixture();
  chart.setData({...vp,markers:[{time_s:.15,label:"Kp"}],overview:tr,cursor_enabled:true});
  chart.setInspect(.15);
  chart.setReadout({CH0:1.3,CH1:2400});
  const text = [];
  const ctx = new Proxy({
    fillText:s => text.push(s),
    measureText:s => ({width:s.length*7})
  }, {get(target,key) {
    return target[key] || ((...args) => {
      for (const arg of args) if (typeof arg === "number") assert.ok(Number.isFinite(arg),String(key));
    });
  }});
  for (const mode of ["shared","stacked","independent"]) {
    for (const style of ["line","step","dots","persistence"]) {
      chart.setSettings({mode,style});
      chart.prepareAxes();
      chart.paint(ctx,472,262);
      chart.paintOverlay(ctx);
    }
  }
  assert.ok(text.includes("100 ms") && text.includes("200 ms") && text.includes("300 ms"));
  assert.ok(text.includes("Kp") && text.includes("概览"));
  const marks = [];
  ticks([0,.1],5,t => marks.push(t));
  equal(marks[1],.02);
});

const probe=require("../Koitoyuu-Scope/ui/measurement.js");
test("probe hits visible samples in CSS pixels, preserves units and clears on blank only",()=>{
  for(const mode of ["shared","stacked","independent"]) {
    const {chart,calls}=fixture({mode});
    chart.setData({...vp,is_streaming:true,follow:true,traces:[{...tr,gain:5,unit:"A"},{...rpm,visible:false}]});
    chart.axes.clear();
    chart.prepareAxes();
    const [s]=chart.probeSeries(260);
    assert.equal(chart.probeSeries(260).length,1);
    chart.probeAt(260,s.yOf(2),false);
    assert.equal(chart.pins[0].value,2);
    assert.equal(chart.t1,.2);
    assert.equal(chart.cursors,false);
    assert.equal(chart.follow,false);
    assert.equal(calls.at(-2)[0],"freeze");
    chart.probeAt(260,s.yOf(2),true);
    assert.equal(chart.pins.length,1);
    chart.probeAt(60,s.yOf(0),false);
    assert.equal(chart.cursors,true);
    assert.match(chart.measureText(),/ΔY -2 A .*ΔT 100 ms .*10 Hz/);
    chart.probeAt(260,s.yOf(0),true);
    assert.deepEqual(chart.pins,[]);
    assert.equal(chart.cursors,false);
  }
});
test("sparse segments snap to data, not interpolation or invalid gaps",()=>{
  const s={t:[0,100],y:[5,85],xOf:x=>x,yOf:y=>y,box:{x:0,y:0,w:100,h:100}};
  assert.equal(probe.hit([s],40,37).value,5);
  assert.equal(probe.hit([{...s,style:"dots"}],40,37),null);
  assert.equal(probe.hit([{...s,style:"step"}],30,5).value,5);
  assert.equal(probe.hit([{...s,t:[0,45,100],y:[5,NaN,85]}],40,37),null);
  assert.equal(probe.delta([{unit:"RPM",value:10},{unit:"A",value:3}]),"");
});

test("third probe restarts, dragging follows the selected signal and other panes show time only",()=>{
  const {chart}=fixture();
  chart.setData({...vp,traces:[{...tr,unit:"A"}]});
  chart.prepareAxes();
  const [s]=chart.probeSeries();
  chart.probeAt(60,s.yOf(0),false);
  chart.probeAt(260,s.yOf(2),false);
  assert.match(chart.measureText(),/ΔY 2 A/);
  const other=fixture().chart;
  other.traces=[rpm];
  other.pins=chart.pins;
  other.setCursors(true,chart.t1,chart.t2);
  assert.equal(other.measureText(),"ΔT 100 ms · 10 Hz");
  drag(chart,260,80,449,80);
  equal(chart.t2,.3);
  equal(chart.pins[1].value,0);
  chart.probeAt(260,s.yOf(2),false);
  assert.equal(chart.pins.length,1);
  assert.equal(chart.cursors,false);
  equal(chart.t1,.2);
  chart.setData({...vp,traces:[]});
  assert.deepEqual(chart.pins,[]);
});

test("right menu is synchronous and a left double click ignores drags",()=>{
  const handlers={},calls=[];
  const cancel=probe.bind({addEventListener:(k,fn)=>handlers[k]=fn},(e,p)=>calls.push(p),()=>calls.push("menu"),()=>42);
  handlers.contextmenu(pointer(1,1,{button:2}));
  assert.deepEqual(calls,["menu"]);
  handlers.dblclick(pointer(1,1,{button:2}));
  handlers.click(pointer(2,2,{detail:1}));
  handlers.dblclick(pointer(2,2));
  handlers.pointerdown(pointer(0,0));
  handlers.pointermove(pointer(6,2));
  handlers.pointerup(pointer(6,2));
  handlers.click(pointer(6,2,{detail:1}));
  handlers.dblclick(pointer(6,2));
  cancel();
  assert.deepEqual(calls,["menu",42]);
});
test("keyboard pan and zoom, cursor clear and a blank double click",()=>{
  const {chart,calls}=fixture();
  chart.lanes=new Map();
  chart.adjustTime("in"); equal(chart.range[0],.15); equal(chart.range[1],.25);
  chart.adjustTime("right"); equal(chart.range[0],.17);
  chart.adjustTime("left"); equal(chart.range[0],.15);
  chart.adjustTime("out"); equal(chart.range[0],.1);
  chart.action("cursor");assert.ok(chart.cursors);
  chart.action("clear");assert.ok(!chart.cursors);
  const count=calls.length, before=chart.range.slice();
  chart.probeAt(170,50,false);
  assert.equal(calls.length,count);
  assert.deepEqual(chart.range,before);
  chart.action("fit");
  assert.equal(calls.at(-1)[0],"fit");
});
test("moving trace retains first click and freezes original time window",()=>{
  const {chart,calls}=fixture();
  chart.setData({...vp,follow:true,is_streaming:true,traces:[tr]});
  chart.lanes=new Map([["*",chart.box]]);
  chart.axes=new Map([["*",[-10,10]]]);
  const first=chart.liveHit(pointer(260,90));
  chart.range=[.2,.4];
  chart.probeAt(260,90,false,first);
  assert.deepEqual(chart.range,[.1,.3]);
  equal(chart.pins[0].t,.2);
  assert.equal(calls[0][0],"freeze");
});

test("off-curve double click picks nearest visible vertex in screen coordinates",()=>{
  const a={key:"CH1",t:[4,98],y:[70,80],xOf:x=>x,yOf:y=>y,box:{x:0,y:0,w:100,h:100}};
  const b={...a,key:"CH0",t:[1,56,101],y:[30,5,42]};
  const p=probe.closest([a,b],90,39);
  assert.equal(p.key,"CH1");
  assert.equal(p.t,98);
  assert.equal(probe.fmt(12.3456789),"12.35");
  assert.equal(probe.fmt(0.000002),"2e-6");
  assert.equal(probe.fmt(321.00002),"321");
});
