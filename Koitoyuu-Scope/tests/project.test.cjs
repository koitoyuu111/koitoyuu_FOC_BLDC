const test=require("node:test"),assert=require("node:assert/strict");
global.window={};
require("../ui/foc4310.js");
require("../ui/workbench-commands.js");
const p=require("../ui/project.js");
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
