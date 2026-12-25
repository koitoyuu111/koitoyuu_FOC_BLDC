use super::*;
use crate::models::create_default_profile;

struct Temp(PathBuf);
impl Temp {
    fn new() -> Self {
        static SEQ: AtomicU64 = AtomicU64::new(0);
        let dir = std::env::temp_dir().join(format!(
            "flux3-selftest-{}-{}-{}",
            SEQ.fetch_add(1, Ordering::Relaxed),
            std::process::id(),
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        fs::create_dir(&dir).unwrap();
        Self(dir)
    }
    fn engine(&self) -> Arc<TelemetryEngine> {
        let mut prof = create_default_profile();
        prof.channels[0].visible = false;
        prof.channels[0].show_card = false;
        prof.math_channels.clear();
        prof.status_decode.enabled = false;
        TelemetryEngine::with_recorder(prof, Recorder::at(self.0.join("recordings")))
    }
}
impl Drop for Temp {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}
fn req(eng: &TelemetryEngine, args: Value) -> Value {
    eng.record_action(&args).unwrap()
}

#[test]
fn hidden_channel_frozen_view_still_records_and_triggers() {
    let temp = Temp::new();
    let e = temp.engine();
    req(&e, json!({"action":"configure","fixed_hz":5000}));
    e.paused.store(true, Ordering::SeqCst);
    e.ingest_live_frames(&[vec![-1., 1.], vec![1., 2.]], None);
    e.ingest_live_frames(&[vec![0., 3.], vec![-1., 4.]], None);
    let raw = req(&e, json!({"action":"raw","key":"CH0","limit":3}));
    assert_eq!(raw["y"], json!([1., 0., -1.]));
    assert_eq!(raw["truncated"], true);
    let vp = e.query_viewport_ext(None, None, 600, None, None, true);
    assert_eq!(vp.traces[0].y, vec![-1., 1., 0., -1.]);
    assert_eq!(vp.traces[0].t[1], 0.0002);
    assert_eq!(e.query_readout_at(Some(0.0002)).channel_vals["CH0"], 1.);
    let hit = req(
        &e,
        json!({"action":"edge","key":"CH0","threshold":0,"direction":"rising"}),
    );
    assert_eq!(hit["time_s"], 0.0002);
    let down = req(
        &e,
        json!({"action":"edge","key":"CH0","threshold":0,"direction":"falling","t_min":hit["time_s"]}),
    );
    assert_eq!(down["time_s"], 0.0004);
    let next = req(&e, json!({"action":"step","time_s":0.0004,"delta":-1}));
    assert_eq!(next["time_s"], 0.0002);
    let stats = req(
        &e,
        json!({"action":"stats","key":"CH0","t_min":0.0,"t_max":0.0004}),
    );
    assert_eq!(stats["sample_count"], 3);
    assert_eq!(stats["stats"][0]["p2p"], 2.);
    req(
        &e,
        json!({"action":"mark","text":"Kp 改动","time_s":0.0002}),
    );
    let list = req(&e, json!({"action":"list"}));
    assert_eq!(list["records"][0]["frames"], 4);
    let id = &list["records"][0]["id"];
    req(
        &e,
        json!({"action":"note","id":id,"name":"实验 A","note":"步进"}),
    );
    req(&e, json!({"action":"segment","label":"速度"}));
    e.ingest_live_frames(&[vec![2., 5.]], None);
    assert_eq!(
        req(&e, json!({"action":"list"}))["records"]
            .as_array()
            .unwrap()
            .len(),
        2
    );
    let old = req(&e, json!({"action":"compare","id":id}));
    assert_eq!(old["markers"][0]["text"], "Kp 改动");
    assert_eq!(old["traces"][1]["y"], json!([1., 2., 3., 4.]));
    let bin = temp.0.join("sample.bin");
    let csv = temp.0.join("sample.csv");
    req(
        &e,
        json!({"action":"export","format":"bin","path":bin,"id":id}),
    );
    req(
        &e,
        json!({"action":"export","format":"csv","path":csv,"id":id}),
    );
    assert_eq!(fs::read_to_string(csv).unwrap().lines().count(), 5);
    let open = req(&e, json!({"action":"import","path":bin}));
    assert_eq!(open["frames"], 4);
    assert_eq!(open["markers"][0]["time_s"], 0.0002);
    assert_eq!(e.query_readout_at(Some(0.0004)).channel_vals["CH1"], 3.);
    assert!(e
        .record_action(&json!({"action":"load","id":"../bad"}))
        .is_err());
}

#[test]
fn recover_complete_rows_after_truncated_last_block() {
    let temp = Temp::new();
    let id = {
        let e = temp.engine();
        e.ingest_live_frames(&[vec![3.], vec![7.], vec![9.]], Some(0.02));
        let list = req(&e, json!({"action":"list"}));
        let id = list["records"][0]["id"].as_str().unwrap().to_string();
        let path = e.recorder.base(&id).unwrap().with_extension("rows");
        OpenOptions::new()
            .append(true)
            .open(path)
            .unwrap()
            .write_all(&[0xbb, 0xcc, 0xdd])
            .unwrap();
        id
    };
    let e = temp.engine();
    let recovered = req(&e, json!({"action":"load","id":id}));
    assert_eq!(recovered["frames"], 3);
    assert_eq!(recovered["t_max"], 0.04);
    assert_eq!(e.query_readout_at(None).channel_vals["CH0"], 9.);
}

#[test]
fn disabled_recording_keeps_previous_group_in_ram() {
    let temp = Temp::new();
    let e = temp.engine();
    req(&e, json!({"action":"configure","enabled":false}));
    e.ingest_live_frames(&[vec![1.], vec![2.]], Some(0.1));
    e.segment_recording("第二段".into());
    e.ingest_live_frames(&[vec![55.]], Some(0.1));
    let list = req(&e, json!({"action":"list"}));
    assert_eq!(list["records"][0]["temporary"], true);
    let id = &list["records"][0]["id"];
    req(&e, json!({"action":"load","id":id}));
    assert_eq!(e.query_readout_at(None).channel_vals["CH0"], 2.);
    assert_eq!(
        req(&e, json!({"action":"list"}))["records"]
            .as_array()
            .unwrap()
            .len(),
        2
    );
}

#[test]
fn group_switch_changes_profile_and_record_together_only_on_success() {
    use super::super::ActiveTx;
    use std::net::{TcpListener, TcpStream};
    let temp = Temp::new();
    let e = temp.engine();
    e.ingest_live_frames(&[vec![101.]], Some(0.0002));
    let mut next = e.profile.read().unwrap().clone();
    let old_name = next.channels[0].name.clone();
    next.operating_mode = "grp_2".into();
    next.channels[0].name = "Id".into();
    let args = json!({"action":"switch","group":2,"profile":next});
    let dest = temp.0.join("switched.json");
    assert!(e.switch_group(&args, Some(&dest)).is_err());
    assert!(!dest.exists());
    assert_eq!(e.query_readout_at(None).channel_vals["CH0"], 101.);
    assert_eq!(e.profile.read().unwrap().channels[0].name, old_name);
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let tx = TcpStream::connect(listener.local_addr().unwrap()).unwrap();
    let (mut rx, _) = listener.accept().unwrap();
    *e.active_tx.lock().unwrap() = Some(ActiveTx::Tcp(tx));
    let switched = e.switch_group(&args, Some(&dest)).unwrap();
    assert_eq!(switched["warning"], Value::Null);
    assert!(dest.exists());
    let mut command = [0; 7];
    rx.read_exact(&mut command).unwrap();
    assert_eq!(command, [0xff, 0xfe, 0x31, 0, 0, 0, 0x40]);
    assert!(e.store.read().unwrap().timestamps.is_empty());
    req(&e, json!({"action":"mark","text":"组 2"}));
    e.ingest_live_frames(&[vec![42.]], Some(0.0002));
    e.stop_streams();
    let records = e.recorder.list();
    assert_eq!(records.len(), 2);
    let new = &records.iter().find(|r| r.group == "VOFA 2").unwrap().id;
    let old = &records.iter().find(|r| r.id != *new).unwrap().id;
    assert_eq!(
        e.recorder.header(new).unwrap().profile.channels[0].name,
        "Id"
    );
    assert_eq!(
        e.recorder.header(old).unwrap().profile.channels[0].name,
        old_name
    );
    assert_eq!(e.recorder.read_wave(old).unwrap().y[0], vec![101.]);
    assert_eq!(e.recorder.read_wave(new).unwrap().y[0], vec![42.]);
    assert_eq!(e.recorder.read_wave(new).unwrap().markers[0].text, "组 2");
}

#[test]
fn derived_peak_index_follows_live_appends_and_formula_edits() {
    let temp = Temp::new();
    let e = temp.engine();
    req(&e, json!({"action":"configure","enabled":false}));
    let mut formula = create_default_profile().math_channels.remove(0);
    formula.expression = "CH0 * 2".into();
    e.profile.write().unwrap().math_channels.push(formula);
    let mut batch = vec![vec![1.]; 40000];
    batch[127][0] = 4000.;
    e.ingest_live_frames(&batch, Some(0.0002));
    let view = || e.query_viewport_ext(None, None, 350, None, None, true);
    assert!(view().traces[1].y.contains(&8000.));
    batch[127][0] = -3000.;
    e.ingest_live_frames(&batch, Some(0.0002));
    assert!(view().traces[1].y.contains(&-6000.));
    e.profile.write().unwrap().math_channels[0].expression = "CH0 * 3".into();
    e.bump_math_seq();
    let after = view();
    assert!(after.traces[1].y.contains(&12000.));
    assert!(after.traces[1].y.contains(&-9000.));
}

#[test]
fn disk_limit_preserves_memory_and_does_not_overwrite_earlier_records() {
    let temp = Temp::new();
    let e = temp.engine();
    req(&e, json!({"action":"configure","limit_mb":1}));
    let batch = vec![vec![0.; 12]; 20000];
    e.ingest_live_frames(&batch, Some(0.0002));
    let list = req(&e, json!({"action":"list"}));
    assert!(!list["error"].as_str().unwrap().is_empty());
    assert!(list["used_bytes"].as_u64().unwrap() <= MIB);
    assert!(list["dropped_frames"].as_u64().unwrap() > 0);
    assert_eq!(list["buffered_frames"], 20000);
    assert_eq!(list["records"].as_array().unwrap().len(), 1);
    let id = &list["records"][0]["id"];
    req(&e, json!({"action":"configure","limit_mb":5}));
    e.ingest_live_frames(&batch[..500], Some(0.0002));
    let new_list = req(&e, json!({"action":"list"}));
    assert_eq!(new_list["records"].as_array().unwrap().len(), 2);
    assert!(new_list["records"]
        .as_array()
        .unwrap()
        .iter()
        .any(|r| &r["id"] == id));
}

// Writes ~1 GiB to a dedicated temporary directory. Run explicitly with
// cargo test --lib hour_12ch -- --ignored --nocapture
#[test]
#[ignore]
fn hour_12ch_5khz_segment_rollover_and_stop() {
    let temp = Temp::new();
    let engine = temp.engine();
    let hz = 5000;
    let seconds = 3600;
    let frames = seconds * hz;
    let mut batch = vec![vec![0.0; 12]; hz];
    for (i, row) in batch.iter_mut().enumerate() {
        for (c, v) in row.iter_mut().enumerate() {
            *v = (i % 97 + c) as f32;
        }
    }
    batch[1023][0] = 10001.;
    batch[1024][0] = -10002.;
    let begin = Instant::now();
    let mut query_times = vec![];
    for second in 0..seconds {
        if engine.recorder.queued.load(Ordering::Relaxed) >= 8 * MIB {
            engine.recorder.finish();
        }
        batch[hz - 1][11] = second as f32;
        engine.ingest_live_frames(&batch, Some(1. / hz as f64));
        if second % 60 == 59 {
            let then = Instant::now();
            let vp = engine.query_viewport_ext(None, None, 1320, None, None, true);
            query_times.push(then.elapsed());
            assert_eq!(vp.traces.len(), 12);
            assert!(vp.traces[0].y.contains(&10001.));
            assert!(vp.traces[0].y.contains(&-10002.));
            assert!(vp.buffered_frames < DEFAULT_MAX_FRAMES + super::super::envelope::TRIM);
            assert!((vp.full_t_max - (second + 1) as f64 + 0.0002).abs() < 1e-5);
        }
    }
    // Same shutdown barrier as the desktop Exit event. Reopen from disk only.
    engine.stop_streams();
    let elapsed = begin.elapsed();
    let s = engine.recorder_status();
    assert_eq!(s["total_received"], frames);
    assert_eq!(s["dropped_frames"], 0);
    assert_eq!(s["pending_bytes"], 0);
    assert_eq!(s["error"], "");
    let restored = temp.engine();
    let mut parts = restored.recorder.list();
    parts.sort_by(|a, b| a.t_min.total_cmp(&b.t_min));
    assert_eq!(parts.len(), 4);
    assert_eq!(parts.iter().map(|r| r.frames).sum::<usize>(), frames);
    for pair in parts.windows(2) {
        assert!((pair[1].t_min - pair[0].t_max - 0.0002).abs() < 1e-9);
    }
    let last = parts.last().unwrap();
    let mut final_file = File::open(
        restored
            .recorder
            .base(&last.id)
            .unwrap()
            .with_extension("rows"),
    )
    .unwrap();
    final_file.seek(SeekFrom::End(-4)).unwrap();
    let mut buf = [0; 4];
    final_file.read_exact(&mut buf).unwrap();
    assert_eq!(f32::from_le_bytes(buf), 3599.);
    query_times.sort();
    println!("frames={frames}, bytes={}, segments={}, elapsed={elapsed:?}, full-view median={:?}, max={:?}",
        s["used_bytes"], parts.len(), query_times[30], query_times.last().unwrap());
}

#[test]
fn time_bounds_survive_ipc_rounding_at_both_endpoints() {
    let timestamps: Vec<f64> = (0..5000).map(|i| i as f64 / 5000.0).collect();
    let almost = timestamps[4999] - f64::EPSILON;
    let args = json!({"t_min":f64::EPSILON, "t_max":almost});
    assert_eq!(interval(&timestamps, &args), (0, 5000));
    let args = json!({"t_min":0.0002, "t_max":almost - 0.0002});
    assert_eq!(interval(&timestamps, &args), (1, 4999));
}

#[test]
fn journal_roundtrip_and_metadata_without_adc() {
    let temp=Temp::new();
    let e=temp.engine();
    let snap=json!({"id":"1788000000000-42","kind":"snapshot","values":{"cur_kp":1.25}});
    let save=json!({"action":"journal_save","item":snap});
    assert_eq!(req(&e,save.clone()),snap);
    assert!(e.record_action(&save).is_err());
    assert!(e.record_action(&json!({"action":"journal_delete","id":"../tamper"})).is_err());
    assert_eq!(req(&e,json!({"action":"journal_list"}))["items"][0],snap);
    req(&e,json!({"action":"journal_delete","id":snap["id"]}));
    let r=req(&e,json!({"action":"journal_save","item":{"id":"1788000000001-42","kind":"fault","name":"启动中断","report":{"group":3}},"epoch":1,"segment":0}));
    assert!(r["wave"].is_null());
    assert_eq!(r["wave_error"],"当前没有波形");
    assert_eq!(req(&temp.engine(),json!({"action":"journal_list"}))["items"][0],r);
}

#[test]
fn journal_captures_hidden_channels_and_stops_at_segment_boundary() {
    let temp=Temp::new();
    let e=temp.engine();
    let (ep,_)=e.begin_stream_session("offline test",Some(1000.));
    e.profile.write().unwrap().operating_mode="grp_3".into();
    e.ingest_live_frames(&vec![vec![1.;12];2100],Some(0.001));
    let status=e.recorder_status();
    let args=json!({"epoch":ep,"segment":status["segment_seq"],"at":status["full_t_max"]});
    let item=json!({"id":"1788000000000-1","report":{"group":3},"name":"保护"});
    e.ingest_live_frames(&vec![vec![2.;12];600],Some(0.001));
    let (sl,t)=e.fault_window(&args,&item).unwrap();
    assert!((t-1.5).abs()<0.002 && (sl.t_rel.last().unwrap()-t-0.5).abs()<0.002);
    assert_eq!(sl.data.len(),12);
    assert_eq!(sl.data["CH0"][0],1.);
    assert_eq!(*sl.data["CH11"].last().unwrap(),2.);
    e.segment_recording("new".into());
    assert!(e.fault_window(&args,&item).is_err());
}
