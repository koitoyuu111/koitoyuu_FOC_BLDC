//! Capture all input columns before presentation filtering. The acquisition
//! thread only copies bounded blocks. File creation and writes run on one worker.
//! A JSON header and append-only fixed-width little-endian rows let a new process
//! recover complete frames even if the previous session never reached shutdown.
use super::{
    decimate_minmax, nearest_time_index, resolve_label, resolve_series, BookmarkEvent,
    DecimatedTrace, InnerStore, TelemetryEngine, DEFAULT_MAX_FRAMES, TRACE_PALETTE,
};
use crate::models::{app_data_dir, StudioProfile};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::VecDeque;
use std::fs::{self, File, OpenOptions};
use std::io::{BufRead, BufReader, BufWriter, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{
    mpsc::{self, SyncSender},
    Arc, Mutex,
};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const MIB: u64 = 1024 * 1024;
const SEGMENT_BYTES: usize = 256 * MIB as usize;
const QUEUE_BYTES: u64 = 16 * MIB;
#[path = "journal.rs"]
mod journal;
static NEXT_ID: AtomicU64 = AtomicU64::new(1);

#[derive(Clone, Serialize, Deserialize)]
struct Settings {
    enabled: bool,
    fixed_hz: f64,
    limit_mb: u64,
}
impl Default for Settings {
    fn default() -> Self {
        Self {
            enabled: true,
            fixed_hz: 0.,
            limit_mb: 4096,
        }
    }
}

fn key(args: &Value, field: &str) -> Result<String, String> {
    args[field]
        .as_str()
        .filter(|s| !s.trim().is_empty())
        .map(str::to_string)
        .ok_or_else(|| format!("缺少参数 {field}"))
}

impl Recorder {
    fn base(&self, id: &str) -> Result<PathBuf, String> {
        if id.is_empty() || id.len() > 90 || !id.bytes().all(|b| b.is_ascii_digit() || b == b'-') {
            return Err("记录编号无效".into());
        }
        Ok(self.root.join(id))
    }

    fn header(&self, id: &str) -> Result<Header, String> {
        let path = self.base(id)?;
        let mut h: Header =
            serde_json::from_slice(&fs::read(path.with_extension("json")).map_err(err)?)
                .map_err(err)?;
        let meta = &mut h.info;
        if meta.id != id || meta.temporary || meta.channels == 0 || meta.channels > 65536 {
            return Err("记录头无效".into());
        }
        let mut f = File::open(path.with_extension("rows")).map_err(err)?;
        let width = 8 + 4 * meta.channels;
        let len = f.metadata().map_err(err)?.len();
        let count = len / (width as u64);
        if count == 0 || count > DEFAULT_MAX_FRAMES as u64 || len > SEGMENT_BYTES as u64 {
            return Err("记录长度异常或尚未写入".into());
        }
        // Ignore any partially written last row without modifying the file.
        meta.frames = count as usize;
        meta.bytes = count * width as u64;
        let mut ts = [0u8; 8];
        f.read_exact(&mut ts).map_err(err)?;
        meta.t_min = f64::from_le_bytes(ts);
        f.seek(SeekFrom::Start(meta.bytes - width as u64))
            .map_err(err)?;
        f.read_exact(&mut ts).map_err(err)?;
        meta.t_max = f64::from_le_bytes(ts);
        Ok(h)
    }

    fn list(&self) -> Vec<Info> {
        let mut records = Vec::new();
        if let Ok(rd) = fs::read_dir(&self.root) {
            for e in rd.flatten() {
                let path = e.path();
                if path.extension().is_some_and(|s| s == "rows") {
                    if let Some(id) = path.file_stem().and_then(|s| s.to_str()) {
                        if let Ok(h) = self.header(id) {
                            records.push(h.info);
                        }
                    }
                }
            }
        }
        records.extend(self.ram.lock().unwrap().iter().map(|w| w.head.info.clone()));
        records.sort_by(|a, b| {
            b.started_ms
                .cmp(&a.started_ms)
                .then_with(|| b.id.cmp(&a.id))
        });
        records
    }

    fn read_wave(&self, id: &str) -> Result<Arc<Wave>, String> {
        if let Some(w) = self
            .ram
            .lock()
            .unwrap()
            .iter()
            .find(|w| w.head.info.id == id)
        {
            return Ok(w.clone());
        }
        let head = self.header(id)?;
        let path = self.base(id)?;
        let data = BufReader::with_capacity(
            1024 * 256,
            File::open(path.with_extension("rows")).map_err(err)?,
        );
        let mut markers = Vec::new();
        if let Ok(f) = File::open(path.with_extension("marks")) {
            for line in BufReader::new(f).lines().map_while(Result::ok) {
                if let Ok(m) = serde_json::from_str::<BookmarkEvent>(&line) {
                    markers.push(m);
                }
            }
        }
        Wave::decode(head, markers, data).map(Arc::new)
    }

    fn configure(&self, args: &Value) -> Result<(), String> {
        let _lock = self.edits.lock().unwrap();
        let mut cfg = self.status.lock().unwrap().options.clone();
        if let Some(on) = args["enabled"].as_bool() {
            cfg.enabled = on;
        }
        if let Some(limit) = args["limit_mb"].as_u64() {
            if !(1..=1048576).contains(&limit) {
                return Err("配额应为 1 至 1048576 MB".into());
            }
            cfg.limit_mb = limit;
        }
        if let Some(rate) = args["fixed_hz"].as_f64() {
            if rate != 0. && !(1.0..=1e7).contains(&rate) {
                return Err("采样率应为 0 或 1 至 10000000 Hz".into());
            }
            cfg.fixed_hz = rate;
        }
        fs::create_dir_all(&self.root).map_err(err)?;
        atomic_json(&self.root.join("settings.json"), &cfg)?;
        let used = dir_size(&self.root);
        let mut s = self.status.lock().unwrap();
        s.options = cfg;
        s.used_bytes = used;
        s.generation += 1;
        s.error.clear();
        if s.options.enabled && used >= s.options.limit_mb * MIB {
            s.error = "记录已达磁盘配额".into();
        }
        Ok(())
    }

    fn note(&self, id: &str, args: &Value) -> Result<(), String> {
        let _lock = self.edits.lock().unwrap();
        let update = |info: &mut Info| {
            if let Some(name) = args["name"].as_str() {
                info.name = name.chars().take(160).collect();
            }
            if let Some(note) = args["note"].as_str() {
                info.note = note.chars().take(4096).collect();
            }
        };
        let mut ram = self.ram.lock().unwrap();
        if let Some(w) = ram.iter_mut().find(|w| w.head.info.id == id) {
            let wave = Arc::get_mut(w).ok_or("记录正在读取中，请稍后再试")?;
            update(&mut wave.head.info);
            return Ok(());
        }
        drop(ram);
        let mut h = self.header(id)?;
        update(&mut h.info);
        let path = self.base(id)?.with_extension("json");
        let old = fs::metadata(&path).map_err(err)?.len();
        atomic_json(&path, &h)?;
        let new = fs::metadata(&path).map_err(err)?.len();
        let mut s = self.status.lock().unwrap();
        s.used_bytes = s.used_bytes.saturating_sub(old) + new;
        Ok(())
    }
}

fn interval(t: &[f64], args: &Value) -> (usize, usize) {
    let lo = args["t_min"].as_f64().unwrap_or(f64::NEG_INFINITY);
    let hi = args["t_max"].as_f64().unwrap_or(f64::INFINITY);
    super::sample_window(t, lo, hi)
}

fn raw(t: &[f64], y: &[f32], args: &Value) -> Value {
    let t = &t[..t.len().min(y.len())];
    let (a, b) = interval(t, args);
    let max = args["limit"].as_u64().unwrap_or(10000).clamp(1, 500000) as usize;
    let from = a.max(b.saturating_sub(max));
    json!({"t": &t[from..b], "y": &y[from..b], "truncated": from > a})
}

impl Wave {
    fn decode(
        mut head: Header,
        markers: Vec<BookmarkEvent>,
        mut data: impl Read,
    ) -> Result<Self, String> {
        let info = &mut head.info;
        if !(1..=65536).contains(&info.channels)
            || !(1..=DEFAULT_MAX_FRAMES).contains(&info.frames)
            || info.frames.saturating_mul(8 + 4 * info.channels) > SEGMENT_BYTES
        {
            return Err("记录尺寸无效".into());
        }
        let mut t = Vec::with_capacity(info.frames);
        let mut y = (0..info.channels)
            .map(|_| Vec::with_capacity(info.frames))
            .collect::<Vec<_>>();
        let mut buf = vec![0u8; 8 + 4 * info.channels];
        for _ in 0..info.frames {
            data.read_exact(&mut buf).map_err(err)?;
            let ts = f64::from_le_bytes(buf[..8].try_into().unwrap());
            if !ts.is_finite() || t.last().is_some_and(|last| *last > ts) {
                return Err("无效的记录时间戳".into());
            }
            t.push(ts);
            for (samples, v) in y.iter_mut().zip(buf[8..].chunks_exact(4)) {
                let value = f32::from_le_bytes(v.try_into().unwrap());
                if !value.is_finite() {
                    return Err("记录中包含无效数据".into());
                }
                samples.push(value);
            }
        }
        info.t_min = t[0];
        info.t_max = t[info.frames - 1];
        Ok(Self {
            head,
            markers,
            t,
            y,
        })
    }

    fn import(path: &Path) -> Result<Self, String> {
        #[derive(Deserialize)]
        struct Metadata {
            header: Header,
            markers: Vec<BookmarkEvent>,
        }
        let mut data = BufReader::new(File::open(path).map_err(err)?);
        let mut prefix = [0u8; 12];
        data.read_exact(&mut prefix).map_err(err)?;
        let n = u32::from_le_bytes(prefix[8..].try_into().unwrap()) as usize;
        if &prefix[..8] != b"FSCOPE03" || n > 32 * MIB as usize {
            return Err("无效的 FluxScope 记录".into());
        }
        let mut meta = vec![0; n];
        data.read_exact(&mut meta).map_err(err)?;
        let Metadata {
            mut header,
            markers,
        } = serde_json::from_slice(&meta).map_err(err)?;
        header.info.id = format!("bin:{}", header.info.id);
        for ch in &mut header.profile.channels {
            ch.decimals = ch.decimals.min(12);
        }
        for ch in &mut header.profile.math_channels {
            ch.decimals = ch.decimals.min(12);
        }
        Self::decode(header, markers, data)
    }

    fn compare(&self, args: &Value) -> Value {
        let (a, b) = interval(&self.t, args);
        let width = args["pixel_width"].as_u64().unwrap_or(1000).clamp(50, 3000) as usize;
        let p = &self.head.profile;
        let mut traces = Vec::new();
        for (i, col) in self.y.iter().enumerate() {
            let (t, y) = decimate_minmax(&self.t[a..b], &col[a..b], width);
            let key = format!("CH{i}");
            let ch = p.channels.iter().find(|c| c.index == i);
            traces.push(DecimatedTrace {
                label: resolve_label(p, &key),
                key,
                plot_id: ch.map_or("plot_1".to_string(), |c| c.plot_id.clone()),
                color: ch.map_or(TRACE_PALETTE[i % TRACE_PALETTE.len()].to_string(), |c| {
                    c.color.clone()
                }),
                width: ch.map_or(1.5, |c| c.width),
                gain: ch.map_or(1., |c| c.display_gain),
                t,
                y,
            });
        }
        json!({"traces":traces,"full_t_min":self.head.info.t_min,"full_t_max":self.head.info.t_max,"markers":self.markers})
    }

    fn export(&self, args: &Value, root: &Path) -> Result<Value, String> {
        let path = PathBuf::from(key(args, "path")?);
        let fmt = key(args, "format")?;
        if !matches!(fmt.as_str(), "csv" | "bin") {
            return Err("导出格式应为 csv 或 bin".into());
        }
        if !path
            .extension()
            .and_then(|s| s.to_str())
            .is_some_and(|ext| ext.eq_ignore_ascii_case(&fmt))
        {
            return Err(format!("请使用 .{fmt} 文件扩展名"));
        }
        if path
            .parent()
            .and_then(|p| p.canonicalize().ok())
            .is_some_and(|dir| dir == root)
        {
            return Err("请导出至记录目录之外".into());
        }
        let mut out = BufWriter::with_capacity(256 * 1024, File::create(&path).map_err(err)?);
        if fmt == "bin" {
            // FSCOPE03 + u32 JSON length + header/markers + rows (f64 seconds, N f32).
            let meta = serde_json::to_vec(&json!({"header": self.head, "markers": self.markers}))
                .map_err(err)?;
            out.write_all(b"FSCOPE03").map_err(err)?;
            out.write_all(&(meta.len() as u32).to_le_bytes())
                .map_err(err)?;
            out.write_all(&meta).map_err(err)?;
            for (i, t) in self.t.iter().enumerate() {
                out.write_all(&t.to_le_bytes()).map_err(err)?;
                for y in &self.y {
                    out.write_all(&y[i].to_le_bytes()).map_err(err)?;
                }
            }
        } else {
            write!(out, "time_s").map_err(err)?;
            for i in 0..self.y.len() {
                let label = resolve_label(&self.head.profile, &format!("CH{i}"))
                    .replace([',', '\n', '\r', '"'], "_");
                write!(out, ",{label}").map_err(err)?;
            }
            writeln!(out).map_err(err)?;
            for (i, t) in self.t.iter().enumerate() {
                write!(out, "{t}").map_err(err)?;
                for y in &self.y {
                    write!(out, ",{}", y[i]).map_err(err)?;
                }
                writeln!(out).map_err(err)?;
            }
        }
        out.flush().map_err(err)?;
        Ok(json!({"path":path,"samples":self.t.len(),"channels":self.y.len()}))
    }
}

#[derive(Default)]
struct Status {
    options: Settings,
    used_bytes: u64,
    error: String,
    dropped_frames: u64,
    generation: u64,
}

#[derive(Clone, Serialize, Deserialize)]
struct Info {
    id: String,
    source: String,
    group: String,
    name: String,
    note: String,
    started_ms: u64,
    channels: usize,
    frames: usize,
    t_min: f64,
    t_max: f64,
    bytes: u64,
    temporary: bool,
}
#[derive(Clone, Serialize, Deserialize)]
struct Header {
    info: Info,
    profile: StudioProfile,
}

fn new_header(st: &InnerStore, prof: &StudioProfile, temporary: bool) -> Header {
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default();
    let id = format!(
        "{}-{}-{}",
        now.as_nanos(),
        std::process::id(),
        NEXT_ID.fetch_add(1, Ordering::Relaxed)
    );
    let group = if st.capture.label.is_empty() {
        prof.operating_mode.clone()
    } else {
        st.capture.label.clone()
    };
    let frames = st.timestamps.len();
    Header {
        info: Info {
            id,
            source: st.source_label.clone(),
            group,
            name: prof.profile_name.clone(),
            note: String::new(),
            started_ms: now.as_millis() as u64,
            channels: st.columns.len(),
            frames,
            t_min: st.timestamps[0],
            t_max: st.timestamps[frames - 1],
            bytes: (frames * (8 + 4 * st.columns.len())) as u64,
            temporary,
        },
        profile: prof.clone(),
    }
}

#[derive(Default)]
pub(super) struct Capture {
    id: String,
    loaded: String,
    label: String,
    frames: usize,
    channels: usize,
    generation: u64,
    profile: Option<Box<StudioProfile>>,
    unsaved: bool,
}
struct Wave {
    head: Header,
    markers: Vec<BookmarkEvent>,
    t: Vec<f64>,
    y: Vec<Vec<f32>>,
}

struct Packet {
    header: Option<Box<Header>>,
    id: String,
    data: Vec<u8>,
    frames: usize,
    markers: Vec<BookmarkEvent>,
}

enum Job {
    Append(Packet),
    Flush(mpsc::Sender<()>),
}
struct Writer {
    id: String,
    file: BufWriter<File>,
    last_sync: Instant,
}

fn err(e: impl std::fmt::Display) -> String {
    e.to_string()
}

fn atomic_json(path: &Path, obj: &impl Serialize) -> Result<(), String> {
    let tmp = path.with_extension(format!("{}.tmp", NEXT_ID.fetch_add(1, Ordering::Relaxed)));
    let mut f = File::create(&tmp).map_err(err)?;
    serde_json::to_writer(&mut f, obj).map_err(err)?;
    f.sync_all().map_err(err)?;
    drop(f);
    fs::rename(tmp, path).map_err(err)
}
fn dir_size(root: &Path) -> u64 {
    fs::read_dir(root)
        .into_iter()
        .flatten()
        .flatten()
        .filter_map(|f| f.metadata().ok())
        .filter(|m| m.is_file())
        .map(|m| m.len())
        .sum()
}

fn flush(writer: &mut Option<Writer>) -> Result<(), String> {
    if let Some(w) = writer {
        w.file.flush().map_err(err)?;
        w.file.get_ref().sync_data().map_err(err)?;
        w.last_sync = Instant::now();
    }
    Ok(())
}

fn append(
    root: &Path,
    writer: &mut Option<Writer>,
    status: &Mutex<Status>,
    packet: &Packet,
) -> Result<(), String> {
    let meta = packet
        .header
        .as_ref()
        .map(serde_json::to_vec)
        .transpose()
        .map_err(err)?;
    let mut events = Vec::new();
    for mark in &packet.markers {
        serde_json::to_writer(&mut events, mark).map_err(err)?;
        events.push(b'\n');
    }
    let added = (meta.as_ref().map_or(0, Vec::len) + packet.data.len() + events.len()) as u64;
    {
        let s = status.lock().unwrap();
        if s.error.is_empty() && s.used_bytes.saturating_add(added) > s.options.limit_mb * MIB {
            return Err("记录已达磁盘配额，采集继续保存在内存中。调整配额后重新开启记录".into());
        }
        if !s.error.is_empty() {
            return Err(s.error.clone());
        }
    }
    let base = root.join(&packet.id);
    if let Some(metadata) = meta {
        flush(writer)?;
        let mut json = OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(base.with_extension("json"))
            .map_err(err)?;
        json.write_all(&metadata).map_err(err)?;
        json.sync_all().map_err(err)?;
        let file = OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(base.with_extension("rows"))
            .map_err(err)?;
        *writer = Some(Writer {
            id: packet.id.clone(),
            file: BufWriter::with_capacity(64 * 1024, file),
            last_sync: Instant::now(),
        });
    }
    if !packet.data.is_empty() {
        let w = writer
            .as_mut()
            .filter(|w| w.id == packet.id)
            .ok_or("记录分段未初始化")?;
        w.file.write_all(&packet.data).map_err(err)?;
        if w.last_sync.elapsed() >= Duration::from_secs(1) {
            flush(writer)?;
        }
    }
    if !events.is_empty() {
        let mut f = OpenOptions::new()
            .create(true)
            .append(true)
            .open(base.with_extension("marks"))
            .map_err(err)?;
        f.write_all(&events).map_err(err)?;
    }
    status.lock().unwrap().used_bytes += added;
    Ok(())
}

pub(super) struct Recorder {
    root: PathBuf,
    status: Arc<Mutex<Status>>,
    queued: Arc<AtomicU64>,
    tx: SyncSender<Job>,
    ram: Mutex<VecDeque<Arc<Wave>>>,
    edits: Mutex<()>,
}
impl Recorder {
    pub(super) fn new() -> Self {
        Self::at(app_data_dir().join("recordings"))
    }

    fn at(root: PathBuf) -> Self {
        let options = fs::read(root.join("settings.json"))
            .ok()
            .and_then(|b| serde_json::from_slice::<Settings>(&b).ok())
            .filter(|o| (1..=1_048_576).contains(&o.limit_mb) && (0.0..=1e7).contains(&o.fixed_hz))
            .unwrap_or_default();
        let status = Arc::new(Mutex::new(Status {
            options,
            used_bytes: dir_size(&root),
            error: fs::create_dir_all(&root).err().map(err).unwrap_or_default(),
            ..Status::default()
        }));
        let (tx, rx) = mpsc::sync_channel(4096);
        let queued = Arc::new(AtomicU64::new(0));
        let pending = queued.clone();
        let shared = status.clone();
        let folder = root.clone();
        std::thread::spawn(move || {
            let mut writer: Option<Writer> = None;
            loop {
                let mut answer = None;
                let mut lost = 0;
                let result = match rx.recv_timeout(Duration::from_millis(500)) {
                    Ok(Job::Append(p)) => {
                        pending.fetch_sub(p.data.len() as u64, Ordering::Relaxed);
                        lost = p.frames as u64;
                        append(&folder, &mut writer, &shared, &p)
                    }
                    Ok(Job::Flush(a)) => {
                        answer = Some(a);
                        flush(&mut writer)
                    }
                    Err(mpsc::RecvTimeoutError::Timeout) => {
                        if writer.as_ref().is_some_and(|w| !w.file.buffer().is_empty()) {
                            flush(&mut writer)
                        } else {
                            Ok(())
                        }
                    }
                    Err(mpsc::RecvTimeoutError::Disconnected) => {
                        let _ = flush(&mut writer);
                        break;
                    }
                };
                if let Err(e) = result {
                    let mut s = shared.lock().unwrap();
                    s.error = e;
                    s.dropped_frames += lost;
                }
                if let Some(a) = answer {
                    let _ = a.send(());
                }
            }
        });
        Self {
            root,
            status,
            queued,
            tx,
            ram: Mutex::new(VecDeque::new()),
            edits: Mutex::new(()),
        }
    }

    pub(super) fn sample_interval(&self) -> Option<f64> {
        let hz = self.status.lock().unwrap().options.fixed_hz;
        (hz > 0.).then(|| 1. / hz)
    }

    pub(super) fn finish(&self) {
        let (tx, rx) = mpsc::channel();
        if self.tx.send(Job::Flush(tx)).is_err()
            || rx.recv_timeout(Duration::from_secs(10)).is_err()
        {
            self.status.lock().unwrap().error = "记录线程未响应".into();
        }
    }

    fn submit(&self, packet: Packet) -> bool {
        let len = packet.data.len() as u64;
        let lost = packet.frames as u64;
        let before = self.queued.fetch_add(len, Ordering::Relaxed);
        if before + len <= QUEUE_BYTES && self.tx.try_send(Job::Append(packet)).is_ok() {
            return true;
        }
        self.queued.fetch_sub(len, Ordering::Relaxed);
        let mut s = self.status.lock().unwrap();
        s.error = "记录队列积压，请检查磁盘写入速度".into();
        s.dropped_frames += lost;
        false
    }

    pub(super) fn enqueue(
        &self,
        st: &mut InnerStore,
        profile: &StudioProfile,
        mut start: usize,
        mark_start: usize,
    ) {
        st.capture
            .profile
            .get_or_insert_with(|| Box::new(profile.clone()));
        let gen = {
            let mut s = self.status.lock().unwrap();
            if !s.options.enabled || !s.error.is_empty() {
                if s.options.enabled {
                    s.dropped_frames += (st.timestamps.len() - start) as u64;
                }
                st.capture.unsaved = true;
                st.capture.id.clear();
                return;
            }
            s.generation
        };
        let n = st.columns.len();
        let width = 8 + 4 * n;
        let max = DEFAULT_MAX_FRAMES.min(SEGMENT_BYTES / width).max(1);
        // Commands may be marked immediately after a group change, before
        // the first sample arrives and before the recording has an ID.
        let mut marks = if start == 0 { 0 } else { mark_start };
        while start < st.timestamps.len() {
            let header = if st.capture.id.is_empty()
                || st.capture.generation != gen
                || st.capture.frames >= max
                || st.capture.channels != n
            {
                let head = Box::new(new_header(st, profile, false));
                st.capture.id = head.info.id.clone();
                st.capture.generation = gen;
                st.capture.frames = 0;
                st.capture.channels = n;
                Some(head)
            } else {
                None
            };
            let count = (st.timestamps.len() - start)
                .min(max - st.capture.frames)
                .min((65536 / width).max(1));
            let end = start + count;
            let mut data = Vec::with_capacity(count * width);
            for i in start..end {
                data.extend_from_slice(&st.timestamps[i].to_le_bytes());
                for col in &st.columns {
                    data.extend_from_slice(&col[i].to_le_bytes());
                }
            }
            let a = marks;
            while marks < st.bookmarks.len() && st.bookmarks[marks].time_s <= st.timestamps[end - 1]
            {
                marks += 1;
            }
            let packet = Packet {
                header,
                id: st.capture.id.clone(),
                data,
                frames: count,
                markers: st.bookmarks[a..marks].to_vec(),
            };
            if !self.submit(packet) {
                st.capture.unsaved = true;
                return;
            }
            st.capture.frames += count;
            start = end;
        }
    }

    // Keep a bounded volatile copy when no durable recording exists. Moving the
    // original columns avoids copying millions of samples on a mode change.
    pub(super) fn preserve(&self, st: &mut InnerStore) {
        if st.timestamps.is_empty() || !st.capture.loaded.is_empty() {
            return;
        }
        let Some(prof) = &st.capture.profile else {
            return;
        };
        if !st.capture.unsaved && self.status.lock().unwrap().error.is_empty() {
            return;
        }
        let wave = Wave {
            head: new_header(st, prof, true),
            markers: std::mem::take(&mut st.bookmarks),
            t: std::mem::take(&mut st.timestamps),
            y: std::mem::take(&mut st.columns),
        };
        let mut ram = self.ram.lock().unwrap();
        ram.push_front(Arc::new(wave));
        while ram.len() > 1
            && (ram.len() > 32 || ram.iter().map(|w| w.head.info.bytes).sum::<u64>() > 320 * MIB)
        {
            ram.pop_back();
        }
    }
}

impl TelemetryEngine {
    pub fn recorder_status(&self) -> Value {
        let st = self.store.read().unwrap();
        let s = self.recorder.status.lock().unwrap();
        // Keep capture.id internally so that a stopped recording can still
        // receive a bookmark, but do not report a disconnected source as live.
        let recording = self.is_streaming.load(Ordering::Relaxed)
            && s.options.enabled
            && s.error.is_empty()
            && st.capture.generation == s.generation;
        json!({
            "enabled": s.options.enabled, "limit_mb": s.options.limit_mb, "fixed_hz": s.options.fixed_hz,
            "used_bytes": s.used_bytes, "dir": self.recorder.root,
            "error": s.error, "dropped_frames": s.dropped_frames,
            "active_id": if recording { st.capture.id.as_str() } else { "" },
            "loaded_id": st.capture.loaded,
            "segment_seq": st.segment_seq, "active_epoch": st.active_epoch,
            "full_t_min": st.timestamps.first(), "full_t_max": st.timestamps.last(),
            "total_received": st.total_received, "buffered_frames":st.timestamps.len(),
            "pending_bytes":self.recorder.queued.load(Ordering::Relaxed)
        })
    }

    pub(super) fn segment_recording(&self, label: String) {
        let mut st = self.store.write().unwrap();
        self.recorder.preserve(&mut st);
        st.clear_waveforms();
        st.capture.label = label;
        self.bump_data_seq();
    }

    // Ingestion takes a profile read lock before touching the sample store.
    // Keep that same lock order, so the first packet after a successful group
    // write starts a new segment with the new channel names. No device ACK is
    // available in JustFloat, so the boundary is the host's successful write.
    fn switch_group(&self, args: &Value, save_to: Option<&Path>) -> Result<Value, String> {
        let group = args["group"]
            .as_u64()
            .filter(|g| *g <= 7)
            .ok_or("无效的 VOFA 组")?;
        let mut profile: StudioProfile =
            serde_json::from_value(args["profile"].clone()).map_err(err)?;
        if profile.operating_mode != format!("grp_{group}") {
            return Err("VOFA 组与通道配置不匹配".into());
        }
        profile.status_decode.initialized = true;
        profile.sync_channels_with_status_decode();
        let mut current = self.profile.write().unwrap();
        self.send_foc_cmd(0x31, group as f32)?;
        *current = profile;
        self.bump_math_seq();
        self.bump_data_seq();
        // A save error cannot undo a command that was already sent.
        let warning = current.save(save_to).err();
        Ok(json!({"profile": &*current, "warning": warning}))
    }

    fn record_marker(&self, args: &Value) -> Result<Value, String> {
        let mut st = self.store.write().unwrap();
        let t = args["time_s"]
            .as_f64()
            .or_else(|| st.timestamps.last().copied())
            .unwrap_or(0.);
        let marker = BookmarkEvent {
            time_s: t,
            kind: "user".into(),
            text: key(args, "text")?.chars().take(1024).collect(),
        };
        st.bookmarks.push(marker.clone());
        let id = if !st.capture.loaded.is_empty() {
            &st.capture.loaded
        } else {
            &st.capture.id
        };
        if !id.is_empty() && !id.starts_with("bin:") {
            if let Some(w) = self
                .recorder
                .ram
                .lock()
                .unwrap()
                .iter_mut()
                .find(|w| w.head.info.id == *id)
            {
                if let Some(wave) = Arc::get_mut(w) {
                    wave.markers.push(marker.clone());
                }
            } else {
                self.recorder.submit(Packet {
                    id: id.clone(),
                    header: None,
                    data: Vec::new(),
                    frames: 0,
                    markers: vec![marker.clone()],
                });
            }
        }
        self.bump_data_seq();
        Ok(json!(marker))
    }

    fn inspect_record(&self, action: &str, args: &Value) -> Result<Value, String> {
        self.ensure_math_cache();
        let p = self.profile.read().unwrap();
        let st = self.store.read().unwrap();
        let t = &st.timestamps;
        if action == "step" {
            if t.is_empty() {
                return Err("暂无采样数据".into());
            }
            let at = args["time_s"].as_f64().unwrap_or(t[0]);
            let delta = args["delta"].as_i64().unwrap_or(1).clamp(-100000, 100000) as isize;
            let i = if delta > 0 {
                super::sample_window(t, at, at).1
                    .saturating_add_signed(delta - 1)
            } else if delta < 0 {
                super::sample_window(t, at, at).0.saturating_add_signed(delta)
            } else {
                nearest_time_index(t, at)
            };
            return Ok(json!({"time_s":t[i.min(t.len()-1)]}));
        }
        let name = key(args, "key")?;
        let y = resolve_series(&p, &st, &name).ok_or("通道尚无数据")?;
        if action == "raw" {
            return Ok(raw(t, y, args));
        }
        let threshold = args["threshold"].as_f64().unwrap_or(0.) as f32;
        let direction = args["direction"].as_str().unwrap_or("rising");
        let from = args["t_min"].as_f64().unwrap_or(f64::NEG_INFINITY);
        let start = super::sample_window(t, from, from).1;
        let end = t.len().min(y.len());
        let hit = (start..end).find(|&i| match direction {
            "above" => y[i] >= threshold,
            "below" => y[i] <= threshold,
            "falling" => i > 0 && y[i - 1] > threshold && y[i] <= threshold,
            _ => i > 0 && y[i - 1] < threshold && y[i] >= threshold,
        });
        Ok(
            json!({"time_s":hit.map(|i| t[i]), "full_t_min": t.first(), "full_t_max":t.get(..end).and_then(|s| s.last())}),
        )
    }

    fn load_wave(&self, wave: Arc<Wave>) -> Result<Value, String> {
        self.stop_streams();
        let mut p = self.profile.write().unwrap();
        let mut st = self.store.write().unwrap();
        self.recorder.preserve(&mut st);
        st.clear_waveforms();
        let w = Arc::try_unwrap(wave).unwrap_or_else(|w| Wave {
            head: w.head.clone(),
            t: w.t.clone(),
            y: w.y.clone(),
            markers: w.markers.clone(),
        });
        let info = w.head.info;
        let snapshot = w.head.profile;
        // Retain local port settings, window layout and saved workspace.
        p.profile_name = snapshot.profile_name;
        p.operating_mode = snapshot.operating_mode;
        p.channels = snapshot.channels;
        p.math_channels = snapshot.math_channels;
        p.plots = snapshot.plots;
        p.status_decode = snapshot.status_decode;
        p.ensure_channel_capacity(info.channels);
        st.capture.loaded = info.id.clone();
        st.timestamps = w.t;
        st.columns = w.y;
        st.bookmarks = w.markers;
        st.source_label = format!("记录 · {}", info.name);
        st.total_received = info.frames as u64;
        st.measured_hz = if info.t_max > info.t_min {
            (info.frames - 1) as f64 / (info.t_max - info.t_min)
        } else {
            p.nominal_sample_hz
        };
        st.cursor_t1 = info.t_min;
        st.cursor_t2 = info.t_max;
        st.col_peaks = st
            .columns
            .iter()
            .map(|col| {
                col.iter()
                    .copied()
                    .fold(0f32, |a, b| if b.abs() > a.abs() { b } else { a })
            })
            .collect();
        st.col_mins = st
            .columns
            .iter()
            .map(|col| col.iter().copied().fold(f32::INFINITY, f32::min))
            .collect();
        st.index_samples();
        self.paused.store(false, Ordering::SeqCst);
        self.bump_math_seq();
        self.bump_data_seq();
        Ok(
            json!({"profile":&*p,"id":info.id,"frames":info.frames,"t_min":info.t_min,"t_max":info.t_max,"markers":st.bookmarks,"sample_rate_hz":st.measured_hz}),
        )
    }

    pub fn record_action(&self, args: &Value) -> Result<Value, String> {
        let action = args["action"].as_str().unwrap_or("status");
        let rec = &self.recorder;
        match action {
            "status" => Ok(self.recorder_status()),
            "journal_list" | "journal_save" | "journal_delete" => self.journal(action, args),
            "switch" => self.switch_group(args, None),
            // Change only the receiving layout. Do not send anything to a generic device.
            "bind" => {
                let mut profile: StudioProfile = serde_json::from_value(args["profile"].clone()).map_err(err)?;
                if let Some(epoch) = args["epoch"].as_u64() {
                    if self.stream_epoch.load(std::sync::atomic::Ordering::SeqCst) != epoch {
                        return Err("连接已改变".into());
                    }
                }
                profile.status_decode.initialized = true;
                profile.sync_channels_with_status_decode();
                let mut current = self.profile.write().unwrap();
                profile.save(None).map_err(err)?;
                self.segment_recording(profile.operating_mode.clone());
                *current = profile;
                self.bump_math_seq();
                Ok(json!({"profile": &*current}))
            },
            "configure" => {
                rec.finish();
                rec.configure(args)?;
                Ok(self.recorder_status())
            }
            "segment" => {
                self.segment_recording(args["label"].as_str().unwrap_or_default().to_string());
                Ok(self.recorder_status())
            }
            "mark" => self.record_marker(args),
            "stats" => self.compute_window_stats(
                args["t_min"].as_f64(),
                args["t_max"].as_f64(),
                Some(&[key(args, "key")?]),
            ),
            "step" | "edge" => self.inspect_record(action, args),
            "raw" if args["id"].as_str().unwrap_or_default().is_empty() => {
                self.inspect_record(action, args)
            }
            "list" => {
                rec.finish();
                let mut v = self.recorder_status();
                v["records"] = json!(rec.list());
                Ok(v)
            }
            "note" => {
                rec.finish();
                rec.note(&key(args, "id")?, args)?;
                Ok(json!({"ok":true}))
            }
            "load" | "compare" | "export" | "raw" => {
                let id = key(args, "id")?;
                rec.finish();
                let wave = rec.read_wave(&id)?;
                match action {
                    "load" => self.load_wave(wave),
                    "compare" => Ok(wave.compare(args)),
                    "export" => wave.export(args, &rec.root),
                    _ => {
                        let name = key(args, "key")?;
                        let i = name
                            .strip_prefix("CH")
                            .and_then(|i| i.parse::<usize>().ok())
                            .ok_or("请指定原始通道")?;
                        let col = wave.y.get(i).ok_or("记录中无此通道")?;
                        Ok(raw(&wave.t, col, args))
                    }
                }
            }
            "import" => self.load_wave(Arc::new(Wave::import(Path::new(&key(args, "path")?))?)),
            _ => Err(format!("未知记录操作 {action}")),
        }
    }
}

#[cfg(test)]
#[path = "recording_tests.rs"]
mod tests;
