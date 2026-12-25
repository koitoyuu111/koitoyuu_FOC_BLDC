// node --test tests/host_status.test.cjs
// RUSTC may point to a standalone rustc. No Tauri build or hardware needed.
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { readFileSync, mkdtempSync, rmSync } = require('node:fs');
const { join } = require('node:path');
const { tmpdir } = require('node:os');
const { execFileSync } = require('node:child_process');
const { runInNewContext } = require('node:vm');
const source = file => readFileSync(join(__dirname, '..', 'Koitoyuu-Scope', file), 'utf8');

function panel() {
  const timers = new Map(), calls = [];
  const nodes = {};
  for (const id of ['focTopStatePill', 'focCtrlStatePill', 'btnFocQueryStatus',
    'btnFocEnableTop', 'btnFocStopCtrl', 'btnFocEstopTop', 'speed']) {
    nodes[id] = {
      dataset: { focMode: id },
      classList: { toggle(name, on) { this[name] = on; } },
      addEventListener(name, fn) { this[name] = fn; }
    };
  }
  const context = {
    window: {},
    document: {
      getElementById: id => nodes[id],
      querySelectorAll: sel => sel === '[data-foc-mode]' ? [nodes.speed] : []
    },
    setTimeout(fn, ms) { timers.set(fn, ms); return fn; },
    clearTimeout(fn) { timers.delete(fn); }
  };
  runInNewContext(source('ui/foc4310.js'), context);
  const state = { result: { status: 'sent' } };
  const ctrl = context.window.Foc4310.createController({
    invoke: async (cmd, args) => { calls.push({ cmd, args }); return state.result; },
    getProfile:()=>({operating_mode:"grp_3"}),
    showToast() {}
  });
  ctrl.initDom();
  ctrl.updateLink([42, null]);
  return {
    ctrl, nodes, calls, timers, state,
    badge() {
      assert.equal(nodes.focTopStatePill.textContent, nodes.focCtrlStatePill.textContent);
      return nodes.focTopStatePill.textContent;
    },
    tick(ms) {
      const fn = [...timers.keys()].find(k => timers.get(k) === ms);
      assert.ok(fn, 'expected timer ' + ms);
      timers.delete(fn);
      fn();
    }
  };
}

test('Only a matching live query can confirm a state, independent of the command', async () => {
  const p = panel();
  assert.match(p.badge(), /未知/);
  assert.equal(p.calls.length, 0);
  await p.nodes.btnFocEnableTop.click();
  assert.match(p.badge(), /已请求使能/);
  p.tick(80);
  const { token, epoch } = p.calls.at(-1).args;
  assert.equal(epoch, 42);
  p.ctrl.updateLink([epoch, [0, 3, 2]]);
  p.ctrl.updateLink([epoch, [token, 7, 2]]);
  assert.match(p.badge(), /待反馈/);
  // The controller refused to start, the button must not override its STOP.
  p.ctrl.updateLink([epoch, [token, 3, 0]]);
  assert.match(p.badge(), /停止.*速度环/);
  assert.equal(p.nodes.speed.classList['is-active'], true);
  p.tick(500);
  p.ctrl.updateLink([epoch, [token, 3, 2]]);
  assert.match(p.badge(), /停止/);
  p.tick(1500);
  assert.match(p.badge(), /超时/);
  assert.equal(p.timers.size, 0);
});

test('Emergency and stop requests preempt stale replies, reset on link change and failure', async () => {
  const p = panel();
  await p.nodes.btnFocEnableTop.click();
  await p.nodes.btnFocStopCtrl.click();
  await p.nodes.btnFocEstopTop.click();
  assert.deepEqual(p.calls.map(x => x.args.args.cmd_id), [1, 2, 255]);
  assert.match(p.badge(), /已请求急停/);
  p.tick(80);
  const { token } = p.calls.at(-1).args;
  p.ctrl.updateLink([99, [token, 3, 0]]);
  assert.match(p.badge(), /未知/);
  p.nodes.btnFocQueryStatus.click();
  p.ctrl.updateLink([99, [p.calls.at(-1).args.token, 5, 2]]);
  assert.match(p.badge(), /运行中.*位置环/);
  p.ctrl.updateLink(null);
  assert.match(p.badge(), /未知/);
  assert.equal(p.timers.size, 0);
  p.state.result = { status: 'serial_not_connected' };
  await p.nodes.btnFocStopCtrl.click();
  assert.match(p.badge(), /未知.*失败/);
});

test('A late send cannot undo an emergency, and old firmware stays unknown', async () => {
  const p = panel();
  let resolveStart;
  p.state.result = new Promise(resolve => { resolveStart = resolve; });
  const pending = p.nodes.btnFocEnableTop.click();
  p.state.result = { status: 'sent' };
  await p.nodes.btnFocEstopTop.click();
  resolveStart({ status: 'sent' });
  await pending;
  assert.match(p.badge(), /急停/);
  p.tick(80);
  p.tick(1500);
  assert.match(p.badge(), /未知/);
  assert.equal(p.timers.size, 0);
  assert.equal(p.calls.filter(c => c.cmd === 'query_foc_status').length, 1);
});

test("R2 distinguishes boot rejection, control rate, latch and disconnect",()=>{
  const p=panel();
  p.ctrl.queryHardware();
  const rx=values=>p.ctrl.updateLink([42,[p.calls.at(-1).args.token,...values]]);
  assert.equal(p.calls.at(-1).args.detail,true);
  rx([255,0,5]);
  assert.match(p.ctrl.hardware().message,/Bootloader.*CRC/);
  assert.equal(p.timers.size,0);
  p.ctrl.queryHardware();
  rx([3,0,8191,0,0,2,128,2,3,4294966296,1000,1418]);
  assert.match(p.ctrl.hardware().message,/急停/);
  const report=p.ctrl.hardware();
  assert.equal(report.epoch,42);
  assert.equal(report.reason,2);
  assert.equal(report.flags,8191);
  assert.equal(report.group,3);
  assert.equal(report.driver,0);
  assert.equal(report.step,0);
  p.tick(500);
  rx([3,0,4095,0,0,2,128,2,3,9000,1500,1418]);
  const rows=Object.fromEntries(p.ctrl.hardware().rows);
  assert.equal(rows["控制中断"],"20.00 kHz");
  assert.equal(rows["母线估算"],"24.00 V");
  p.ctrl.updateLink(null);
  assert.equal(p.ctrl.hardware().rows.length,0);
});

test('Real Rust parser accepts arbitrary split points without adding or changing samples', () => {
  const engine = source('src-tauri/src/engine.rs');
  const parser = engine.slice(engine.indexOf('pub struct HybridJustFloatParser'), engine.indexOf('/// VOFA+ FireWater'));
  const query = engine.slice(engine.indexOf('pub fn query_foc_status'), engine.indexOf('pub fn send_raw_bytes'));
  const tuning=source('src-tauri/src/tuning.rs');
  const packet='mod tuning {'+tuning.slice(tuning.indexOf('fn crc('),tuning.indexOf('fn tag('))+'}';
  const rust = packet + engine.match(/const JUSTFLOAT_TAIL: .+;/)[0] + '\n' + parser + String.raw`
use std::io::Write;
use std::sync::{Mutex, atomic::{AtomicBool, AtomicU64, Ordering}};
enum ActiveTx { Serial(Vec<u8>), Tcp }
struct Engine {
    stream_epoch: AtomicU64,
    is_streaming: AtomicBool,
    active_tx: Mutex<Option<ActiveTx>>,
    foc_serial: Mutex<Option<(u64, Option<Vec<u32>>)>>,
}
impl Engine { ${query} }
fn main() {
    let eng = Engine {
        stream_epoch: AtomicU64::new(7),
        is_streaming: AtomicBool::new(true),
        active_tx: Mutex::new(Some(ActiveTx::Serial(Vec::new()))),
        foc_serial: Mutex::new(Some((7,Some(vec![1,3,2])))),
    };
    assert!(eng.query_foc_status(6,1,false).is_err());
    assert!(eng.query_foc_status(7,0,false).is_err());
    assert!(eng.query_foc_status(7,1000000,false).is_err());
    eng.query_foc_status(7,1,false).unwrap();
    assert_eq!(*eng.foc_serial.lock().unwrap(), Some((7,None)));
    if let Some(ActiveTx::Serial(data)) = eng.active_tx.lock().unwrap().as_ref() {
        assert_eq!(data.as_slice(), &[255,254,110,0,0,128,63]);
    }
    eng.query_foc_status(7,2,true).unwrap();
    if let Some(ActiveTx::Serial(data)) = eng.active_tx.lock().unwrap().as_ref() {
        assert_eq!(&data[7..], &[255,254,111,0,0,0,64]);
    }
    *eng.active_tx.lock().unwrap() = Some(ActiveTx::Tcp);
    assert!(eng.query_foc_status(7,1,false).is_err());
    let values = (0..12).map(|v| v as f32 + 0.125).collect::<Vec<_>>();
    let mut frame = values.iter().flat_map(|v| v.to_le_bytes()).collect::<Vec<_>>();
    frame.extend_from_slice(&JUSTFLOAT_TAIL);
    let mut boot=HybridJustFloatParser::new(Some(12));
    boot.foc_enabled=true;
    for b in b"\n@4310,88,255,0,5\n" { boot.feed(&[*b]); }
    assert_eq!(boot.foc_status,Some(vec![88,255,0,5]));
    let diagnostic = b"\n@4310,999999,3,0,8191,0,0,2,128,2,3,4294967295,87522,1418\n";
    for width in 1..=diagnostic.len() {
        for hint in [None,Some(12)] {
            let mut p = HybridJustFloatParser::new(hint);
            p.foc_enabled = true;
            let mut input = diagnostic.to_vec();
            input.extend_from_slice(&frame);
            let mut samples = Vec::new();
            for c in input.chunks(width) {
                let (frames, lines) = p.feed(c);
                samples.extend(frames);
                assert!(lines.is_empty());
            }
            assert_eq!(samples, vec![values.clone()]);
            assert_eq!(p.foc_status, Some(vec![999999,3,0,8191,0,0,2,128,2,3,u32::MAX,87522,1418]));
        }
    }
    let tune = b"\n@4310,1,254,0,30000,1,0,40,1084227584,1048576000,981668463,0,1008981770,2638392384\n";
    for width in 1..=tune.len() {
        let mut p = HybridJustFloatParser::new(Some(12));
        p.foc_enabled = true;
        let mut samples = Vec::new();
        for c in [frame.as_slice(),tune,frame.as_slice()].concat().chunks(width) {
            let (frames, lines) = p.feed(c);
            samples.extend(frames);
            assert!(lines.is_empty());
        }
        assert_eq!(p.tuning_reply.unwrap()[7], 5f32.to_bits());
        assert_eq!(samples, vec![values.clone();2]);
    }
    let reply = b"\n@4310,999999,3,2\n";
    for hint in [None, Some(12)] {
        for before in [false, true] {
            let mut input = Vec::new();
            if before { input.extend_from_slice(&frame); }
            input.extend_from_slice(reply);
            input.extend_from_slice(&frame);
            for width in 1..=input.len() {
                let mut p = HybridJustFloatParser::new(hint);
                p.foc_enabled = true;
                let mut samples = Vec::new();
                for c in input.chunks(width) {
                    let (frames, lines) = p.feed(c);
                    samples.extend(frames);
                    assert!(lines.is_empty(), "width={width}, hint={hint:?}, before={before}: {lines:?}");
                }
                assert_eq!(samples, vec![values.clone(); if before {2} else {1}]);
                assert_eq!(p.foc_status, Some(vec![999999,3,2]));
            }
        }
    }
    let mut p = HybridJustFloatParser::new(Some(12));
    p.feed(reply);
    let (_, terminal) = p.feed(&frame);
    assert_eq!(terminal, vec!["@4310,999999,3,2"]);
    assert_eq!(p.foc_status, None);
    p.foc_enabled = true;
    p.feed(b"\n@4310,10,3,4\n");
    assert_eq!(p.foc_status, None);
    let (frames, lines) = p.feed(&frame);
    assert_eq!(frames, vec![values]);
    assert_eq!(lines, vec!["@4310,10,3,4"]);
}`;
  const scratch = mkdtempSync(join(tmpdir(), 'flux-test-'));
  const exe = join(scratch, process.platform === 'win32' ? 'parser.exe' : 'parser');
  try {
    const version = execFileSync(process.env.RUSTC || 'rustc', ['-vV'], { encoding: 'utf8' });
    const flags = version.includes('windows-gnu') ? ['-C', 'link-self-contained=yes'] : [];
    execFileSync(process.env.RUSTC || 'rustc', ['--edition=2021', ...flags, '-o', exe, '-'], { input: rust });
    execFileSync(exe);
  } finally {
    rmSync(scratch, { recursive: true, force: true });
  }
});
