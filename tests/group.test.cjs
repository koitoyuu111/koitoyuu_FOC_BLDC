const assert = require("node:assert/strict");
const test = require("node:test");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

function fixture(page) {
  const profile = { operating_mode:"grp_3", plots:[{id:"speed"}],
    channels:[{index:0, visible:true, plot_id:"speed"},{index:1, visible:false, plot_id:"none"}],
    math_channels:[{id:"M0",visible:false,plot_id:"speed"}] };
  class Chart {
    constructor(_,options) {
      this.options = options;
      this.root = {addEventListener:(k,fn)=>this[k]=fn,getClientRects:()=>this.hidden?[]:[{}],matches:()=>this.hover};
    }
    setData(view) { this.traces=view.traces; }
  }
  const context = {window:{},ScopeChart:Chart,localStorage:{getItem(k){return this[k]},setItem(k,v){this[k]=v}}};
  vm.runInNewContext(fs.readFileSync(path.join(__dirname,"../Koitoyuu-Scope/ui/scope-group.js"),"utf8"),context);
  const coordinator = new context.window.ScopeGroup({page:()=>page,profile:()=>profile,overlay:()=>({}),save:()=>{}});
  const tile = {id:"speed",autoChannels:true,hiddenChannels:["CH1"]};
  const chart = coordinator.mount({},tile,page);
  coordinator.vp = { traces:["CH0","CH1","M0"].map(key=>({key,plot_id:key==="CH1"?"none":"speed",t:[0,.001],y:[1,2]})) };
  coordinator.draw(chart,coordinator.vp);
  return Object.assign(chart,{coordinator,profile,tile});
}
for(const page of ["workbench","scope"]) {
  test(page+" legend applies visibility separately from raw and math samples",()=>{
    const chart=fixture(page);
    const shown=()=>Array.from(chart.traces.filter(t=>t.visible!==false),t=>t.key);
    assert.deepEqual(shown(),["CH0"]);
    chart.options.onVisibilities({CH0:false,CH1:true,M0:true});
    assert.deepEqual(shown(),["CH1","M0"]);
    chart.options.onVisibilities({CH0:true,M0:false});
    assert.deepEqual(shown(),["CH0","CH1"]);
    assert.deepEqual(chart.traces[0].y,[1,2]);
  });
}

for(const page of ["scope","workbench"]) {
  test(page+" supports independent duplicate channels and restores choices by group",()=>{
    const {coordinator:group,profile,tile}=fixture(page);
    const mount=id=>{
      const chart=group.mount({},{...tile,id},page);
      group.draw(chart,group.vp);
      return chart;
    };
    const show=c=>c.traces.find(tr=>tr.key==="CH1").visible;
    const a=mount("a"), b=mount("b");
    a.options.onVisibilities({CH1:true});
    assert.equal(show(a),true);
    assert.equal(show(b),false);
    b.options.onVisibilities({CH1:true});
    a.options.onVisibilities({CH1:false});
    assert.equal(show(b),true);
    assert.equal(show(mount("a")),false);
    assert.equal(show(mount("b")),true);
    profile.operating_mode="grp_4";
    assert.equal(show(mount("b")),false);
    profile.operating_mode="grp_3";
    assert.equal(show(mount("b")),true);
  });
}

test("keyboard follows the hovered, last selected or expanded chart",()=>{
  const one=fixture("scope"), group=one.coordinator;
  const two=group.mount({},{id:"second"},"scope");
  group.mount({},{id:"hidden"},"workbench").pointerenter();
  assert.equal(group.activeChart(),one);
  two.focusin();
  assert.equal(group.activeChart(),two);
  one.hover=true;
  assert.equal(group.activeChart(),one);
  two.expanded=true;
  assert.equal(group.activeChart(),two);
  two.hidden=true;
  assert.equal(group.activeChart(),one);
});

test("telemetry mask is reversible, isolated per group and independent of local checkboxes",()=>{
  const {coordinator:g,profile,options}=fixture("workbench");
  const a=g.mount({}, {id:"a",channels:["CH0","CH1"]},"workbench");
  const b=g.mount({}, {id:"b",channels:["CH1"]},"workbench");
  const active=c=>Array.from(c.traces.filter(t=>t.visible),t=>t.key);
  g.mute(["CH0","CH1"],true);
  assert.deepEqual(active(a),[]);
  assert.deepEqual(active(b),[]);
  assert.equal(a.traces[0].selected,true);
  assert.equal(b.traces[0].selected,false);
  assert.deepEqual(a.traces[0].y,[1,2]);
  profile.operating_mode="grp_4";assert.equal(g.muted().CH1,undefined);
  profile.operating_mode="grp_3";assert.equal(g.muted().CH1,true);
  g.mute(["CH0","CH1"],false);
  assert.deepEqual(active(a),["CH0","CH1"]);
  assert.deepEqual(active(b),["CH1"]);
});
