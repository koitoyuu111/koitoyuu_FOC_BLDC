const test=require("node:test"),assert=require("node:assert/strict");
global.window={};
require("../Koitoyuu-Scope/ui/foc4310.js");
require("../Koitoyuu-Scope/ui/workbench-commands.js");
const c=window.WorkbenchCommands;

test("rate sender keeps one in flight, sends latest and drops stale sessions",async()=>{
  let now=0,timer,complete,active=true;
  const log=[];
  const tx=c.rateSender(10,v=>{log.push(v);return new Promise(done=>complete=done);},
    ()=>active,()=>now,(fn,ms)=>{timer={fn,ms};return 1;},()=>{timer=null;});
  tx.push(1);tx.push(2);tx.push(3);
  assert.deepEqual(log,[1]);
  now=25;complete(true);await Promise.resolve();
  assert.equal(timer.ms,75);
  tx.push(4);now=100;timer.fn();
  assert.deepEqual(log,[1,4]);
  now=160;tx.push(5);complete(true);await Promise.resolve();
  active=false;now=200;timer.fn();
  assert.deepEqual(log,[1,4]);
  active=true;tx.push(6);tx.push(7);tx.cancel();complete(true);await Promise.resolve();
  assert.deepEqual(log,[1,4,6]);
});
test("automatic control transfer rejects actions, variable IDs and flash",()=>{
  const auto=(str,v=1)=>{const p=c.parse(str);c.checkAuto(c.encode(p,{value:v}),p);};
  auto("A3 {value:u16le}");
  auto("FF FE 15 {value:f32le}");
  for(const pattern of ["FF FE 01 {value}","FF FE 57 {value}","FF FE {value:u8} 00 00 00 00",
    "FF FE 73 {value}","FF FE 74 {value}","4F 54 41 01","FF FE 15 {value:f32be}"])assert.throws(()=>auto(pattern,21));
});
test("factory command groups use editable, independent manual specs",()=>{
  for(let group=0;group<8;group++){
    const a=c.defaults("preset",group);
    assert.equal(a.length,c.panels[group].length);
    for(const spec of a){
      assert.equal(spec.type,"command");assert.equal(spec.drag,"manual");
      const b=c.encode(c.parse(spec.template),spec.values);
      assert.equal(b[2],spec.source);
      c.validate(spec.source,new DataView(b.buffer).getFloat32(3,true));
    }
    a[0].title="changed";assert.notEqual(c.defaults("preset",group)[0].title,"changed");
  }
});

test("viewport histogram counts endpoints, skips missing and out-of-range samples",()=>{
  const hist=c.histogram([null,-3,-2,-1.5,-1,0,1,2,NaN,Infinity],-2,2,4);
  assert.deepEqual([...hist.bins],[2,1,1,2]);
  assert.equal(hist.total,6);
});
