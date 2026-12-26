const test=require("node:test"),assert=require("node:assert/strict");
global.window={};
require("../Koitoyuu-Scope/ui/foc4310.js");
require("../Koitoyuu-Scope/ui/workbench-commands.js");
const p=require("../Koitoyuu-Scope/ui/project.js");
class Store{
  getItem(k){return this[k]??null;}
  setItem(k,v){this[k]=v;}
  removeItem(k){delete this[k];}
}
function fixture(){
  const store=new Store();
  const layout={plots:[{id:"plot_1"}],math_channels:[],channels:Array.from({length:12},(_,index)=>({index})),
    workbench_pages:[{id:"main",name:"速度环",tiles:[{id:"cmd",x:1,y:2,w:3,h:2,...window.WorkbenchCommands.seed(21,"目标","RPM")}]}]};
  store.setItem("flux3.layout.grp_0",JSON.stringify(layout));
  store.setItem("flux3.chart.grp_3.scope.plot_1.channels",'{"CH0":false}');
  store.setItem("flux3.activePage.grp_3","main");
  store.setItem("private","local only");
  const active={...layout,operating_mode:"grp_3",drawer_widgets:[],connection:{last_port:"COM9",tcp_remote_addr:"local",protocol:"justfloat"}};
  return {active,store,doc:p.collect(active,store)};
}
test("multi-group round trip keeps inactive layouts, views and local endpoint",async()=>{
  const {doc,store,active}=fixture();
  assert.equal(p.validate(doc).pages,2);
  assert.ok(!JSON.stringify(doc).includes("COM9"));
  doc.profile.workbench_pages[0].name="机械位置";
  const actions=[];
  await p.apply(doc,active,store,{offline:async()=>{},file:async a=>actions.push(a),save:async v=>{
    assert.equal(v.connection.last_port,"COM9");assert.equal(v.workbench_pages[0].name,"机械位置");
  }});
  assert.deepEqual(actions,["validate","backup"]);
  assert.equal(store.private,"local only");assert.equal(store["flux3.activePage.grp_3"],"main");
  assert.equal(store["flux3.chart.grp_3.scope.plot_1.channels"],'{"CH0":false}');
});
test("foreign settings and corrupt or unsafe projects are rejected",()=>{
  for(const mutate of [
    d=>d.views.random={},d=>d.groups.items={12:{}},d=>d.version=2,
    d=>d.layouts.grp_0.channels[1].index=7,d=>d.profile.connection.last_port="COM1",
    d=>d.profile.workbench_pages[0].name="<img>",d=>d.layouts.grp_0.workbench_pages[0].tiles[0].template="ZZ",
    d=>d.layouts.grp_0.workbench_pages[0].tiles[0].drag="idle"
  ]){const {doc}=fixture();mutate(doc);assert.throws(()=>p.validate(doc));}
});
test("offline gate, backup and storage rollback",async()=>{
  for(const stop of ["offline","backup","save"]){
    const {doc,store,active}=fixture(),orig={...store};
    doc.views={};doc.layouts={};
    const check=k=>{if(k===stop)throw Error(stop);};
    await assert.rejects(p.apply(doc,active,store,{file:check,offline:()=>check("offline"),save:()=>check("save")}));
    assert.deepEqual({...store},orig);
  }
});

test("3.0 local groups, chart visibility, active page and controls move together",async()=>{
  const {doc,store,active}=fixture();
  const entry=name=>({name,channels:[["rpm","rpm"]]});
  doc.groups.items={8:entry("old8"),9:entry("old9")};
  doc.profile.operating_mode="custom_8";
  doc.layouts.custom_9=doc.layouts.grp_0;
  doc.views["flux3.activePage.custom_8"]="main";
  doc.views["flux3.chart.custom_9.scope.plot_1.channels"]={CH0:false};
  const orig=structuredClone(doc), migrated=p.upgrade(doc);
  assert.deepEqual(doc,orig);assert.equal(p.upgrade(migrated),migrated);
  assert.equal(p.validate(doc).size,11);
  assert.equal(migrated.groups.items[9].name,"old8");
  assert.equal(migrated.groups.items[10].name,"old9");
  assert.deepEqual(migrated.layouts.custom_10,doc.layouts.custom_9);
  assert.equal(migrated.views["flux3.activePage.custom_9"],"main");
  assert.deepEqual(migrated.views["flux3.chart.custom_10.scope.plot_1.channels"],{CH0:false});
  let result;
  await p.apply(doc,active,store,{offline:async()=>{},file:async()=>{},save:async v=>{result=v}});
  assert.equal(result.operating_mode,"custom_9");
  assert.deepEqual(result.workbench_pages,doc.profile.workbench_pages);
  assert.equal(JSON.parse(store["flux3.signal-groups.v1"]).items[10].name,"old9");
  doc.layouts.grp_8=doc.layouts.grp_0;
  assert.throws(()=>p.validate(doc),/组 8/);
});
test("local upgrade is reversible on save failure and never shifts group 8 twice",async()=>{
  const {store,active}=fixture();
  active.operating_mode="custom_8";
  store["flux3.signal-groups.v1"]=JSON.stringify({items:{8:{name:"old",channels:[["a","A"]]}}});
  store["flux3.activePage.custom_8"]="main";
  const orig={...store};
  await assert.rejects(p.migrateLocal(active,store,async()=>{throw Error("disk")}));
  assert.deepEqual({...store},orig);
  assert.ok(await p.migrateLocal(active,store,async v=>{active.operating_mode=v.operating_mode}));
  assert.equal(active.operating_mode,"custom_9");
  assert.ok(!await p.migrateLocal(active,store,async()=>assert.fail()));
  const {doc}=fixture();
  doc.profile.operating_mode="grp_8";
  assert.equal(p.upgrade(doc),doc);
});
