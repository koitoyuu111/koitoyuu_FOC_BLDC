//! Only explicit calls from the local maintenance panel can enter this module.
use super::AppState;
use serde_json::{json, Value};
use std::{
    collections::BTreeMap,
    fs,
    io::{Read, Write},
    path::Path,
    sync::{atomic::Ordering, Mutex},
    thread,
    time::{Duration, Instant},
};
use tauri::{AppHandle, Emitter, State};
const BASE: u32 = 0x08000000;
const APP: u32 = BASE + 0x6000;
const PARAM: u32 = BASE + 0x1c000;
static BUSY: Mutex<()> = Mutex::new(());
struct Image {
    hex: Vec<u8>,
    app: Vec<u8>,
    boot: usize,
    crc: u32,
}
impl Image {
    fn token(&self) -> String {
        format!(
            "{:08X}-{:08X}-{}",
            crc32(&self.hex),
            self.crc,
            self.app.len()
        )
    }
}
fn crc32(data: &[u8]) -> u32 {
    let mut crc = u32::MAX;
    for &b in data {
        crc ^= b as u32;
        for _ in 0..8 {
            crc = (crc >> 1) ^ if crc & 1 != 0 { 0xedb88320 } else { 0 };
        }
    }
    !crc
}
fn word(v: &[u8], i: usize) -> u32 {
    u32::from_le_bytes(v[i..i + 4].try_into().unwrap())
}
fn extract(
    map: &BTreeMap<u32, u8>,
    base: u32,
    end: u32,
    product: &[u8],
) -> Result<Vec<u8>, String> {
    let mut v = vec![];
    for (&a, &b) in map.range(base..end) {
        if a != base + v.len() as u32 {
            return Err("固件不连续或链接地址错误".into());
        }
        v.push(b);
    }
    if v.len() < 256
        || !(0x20000008..=0x20008000).contains(&word(&v, 0))
        || word(&v, 0) % 8 != 0
        || word(&v, 4) & 1 == 0
        || !(base..base + v.len() as u32).contains(&word(&v, 4))
        || !v.windows(product.len()).any(|w| w == product)
    {
        return Err("未识别到有效的 4310 镜像、栈或复位向量".into());
    }
    Ok(v)
}
fn load(path: &str, mode: &str) -> Result<Image, String> {
    let mut hex = vec![];
    fs::File::open(path)
        .map_err(|e| e.to_string())?
        .take(524289)
        .read_to_end(&mut hex)
        .map_err(|e| e.to_string())?;
    if !matches!(mode, "dap" | "ota") || hex.len() > 524288 || !hex.is_ascii() {
        return Err("请选择 4310 Intel HEX 文件".into());
    }
    let mut map = BTreeMap::new();
    let mut high = 0;
    let mut eof = false;
    for line in std::str::from_utf8(&hex).unwrap().lines() {
        if eof || !line.starts_with(':') || line.len() % 2 != 1 || !(11..=521).contains(&line.len())
        {
            return Err("HEX 记录格式错误".into());
        }
        let b: Vec<u8> = (1..line.len())
            .step_by(2)
            .map(|i| u8::from_str_radix(&line[i..i + 2], 16))
            .collect::<Result<_, _>>()
            .map_err(|e| e.to_string())?;
        if b.len() != 5 + b[0] as usize || b.iter().fold(0u8, |a, x| a.wrapping_add(*x)) != 0 {
            return Err("HEX 行校验错误".into());
        }
        let off = u16::from_be_bytes([b[1], b[2]]) as u32;
        match (b[3], b[0], off) {
            (4, 2, 0) => high = (u16::from_be_bytes([b[4], b[5]]) as u32) << 16,
            (5, 4, 0) => {}
            (1, 0, 0) => eof = true,
            (0, n, _) if off + n as u32 <= 65536 => {
                for (i, x) in b[4..4 + n as usize].iter().enumerate() {
                    let a = high + off + i as u32;
                    if !(BASE..PARAM + 32).contains(&a) || map.insert(a, *x).is_some() {
                        return Err("HEX 地址重叠或越过固件分区".into());
                    }
                }
            }
            _ => return Err("不支持的 HEX 记录".into()),
        }
    }
    if !eof {
        return Err("缺少 HEX 结束记录".into());
    }
    let app = extract(&map, APP, PARAM, b"4310 App R")?;
    let crc = crc32(&app);
    let boot = if map.len() != app.len() || mode == "dap" {
        let boot = extract(&map, BASE, APP, b"4310 Bootloader R")?;
        let p: Vec<_> = map.range(PARAM..).map(|(_, b)| *b).collect();
        if p.len() != 32
            || word(&p, 0) != 0x4f544147
            || word(&p, 4) != app.len() as u32
            || word(&p, 8) != crc
            || word(&p, 12) != 0
            || word(&p, 16) != crc32(&p[..16])
        {
            return Err("联合 HEX 的参数页与 App 不匹配，请重新构建".into());
        }
        boot.len()
    } else {
        0
    };
    Ok(Image {
        hex,
        app,
        boot,
        crc,
    })
}

#[tauri::command]
pub fn firmware_inspect(path: String, mode: String) -> Result<Value, String> {
    let img = load(&path, &mode)?;
    Ok(
        json!({"app_bytes":img.app.len(),"boot_bytes":img.boot,"crc32":format!("{:08X}",img.crc),"token":img.token()}),
    )
}
#[cfg(windows)]
fn dap(img: &Image, uv4: &str) -> Result<String, String> {
    use std::os::windows::process::CommandExt;
    let exe = Path::new(uv4);
    if !exe.is_absolute()
        || !exe.is_file()
        || !exe
            .file_name()
            .unwrap()
            .to_string_lossy()
            .eq_ignore_ascii_case("UV4.exe")
    {
        return Err("请选择 Keil 的 UV4.exe".into());
    }
    // Isolate the checked image from user project hooks or changes to the input file.
    let dir = std::env::temp_dir().join(format!(
        "koitoyuu-4310-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    let run = || -> std::io::Result<_> {
        fs::create_dir(&dir)?;
        fs::write(dir.join("4310_SWD.hex"), &img.hex)?;
        fs::write(
            dir.join("4310_DAP_Download.uvprojx"),
            include_bytes!("4310_DAP_Download.uvprojx"),
        )?;
        fs::write(
            dir.join("4310_DAP_Download.uvoptx"),
            include_bytes!("4310_DAP_Download.uvoptx"),
        )?;
        let status = std::process::Command::new(exe)
            .current_dir(&dir)
            .args([
                "-f",
                "4310_DAP_Download.uvprojx",
                "-j0",
                "-o",
                "download.log",
            ])
            .creation_flags(0x08000000)
            .status()?;
        Ok((status, fs::read(dir.join("download.log"))?))
    };
    let (status, bytes) =
        run().map_err(|e| format!("Keil 操作未确认 · {e} · {}", dir.display()))?;
    let log = String::from_utf8_lossy(&bytes).to_ascii_lowercase();
    if !status.success()
        || log.contains("failed")
        || !log.contains("verify ok") && !log.contains("verify done")
    {
        return Err(format!(
            "Keil 未确认校验通过，请检查 DAP 和日志 {}",
            dir.join("download.log").display()
        ));
    }
    Ok(format!(
        "Keil 校验通过，请复位并重新读取版本。日志 {}",
        dir.join("download.log").display()
    ))
}
#[cfg(not(windows))]
fn dap(_: &Image, _: &str) -> Result<String, String> {
    Err("Keil 下载需要 Windows".into())
}

fn block(seq: u16, data: &[u8]) -> Vec<u8> {
    let mut v = vec![0xaa, 0x55];
    v.extend_from_slice(&seq.to_le_bytes());
    v.extend_from_slice(&(data.len() as u16).to_le_bytes());
    v.extend_from_slice(data);
    let mut crc = 0xffffu16;
    for &b in &v[2..] {
        crc ^= (b as u16) << 8;
        for _ in 0..8 {
            crc = (crc << 1) ^ if crc & 0x8000 != 0 { 0x1021 } else { 0 };
        }
    }
    v.extend_from_slice(&crc.to_le_bytes());
    v
}
fn ack(port: &mut dyn serialport::SerialPort, frame: &[u8]) -> Result<(), String> {
    port.write_all(frame).map_err(|e| e.to_string())?;
    let start = Instant::now();
    while start.elapsed() < Duration::from_secs(5) {
        let mut b = [0];
        match port.read(&mut b) {
            Ok(1) => match b[0] {
                6 => return Ok(()),
                19 => continue,
                21 => return Err("引导程序拒绝数据，请检查固件并重新开始".into()),
                _ => return Err("升级应答异常，已停止发送".into()),
            },
            Err(e) if e.kind() != std::io::ErrorKind::TimedOut => return Err(e.to_string()),
            _ => {}
        }
    }
    Err("等待升级应答超时，请检查连接并重新开始".into())
}
fn open_port(name: &str) -> Result<Box<dyn serialport::SerialPort>, String> {
    if !serialport::available_ports()
        .map_err(|e| e.to_string())?
        .iter()
        .any(|p| p.port_name == name)
    {
        return Err("指定串口未枚举".into());
    }
    let mut p = serialport::new(name, 2000000)
        .timeout(Duration::from_millis(150))
        .open()
        .map_err(|e| e.to_string())?;
    let _ = p.write_data_terminal_ready(true);
    p.clear(serialport::ClearBuffer::Input)
        .map_err(|e| e.to_string())?;
    Ok(p)
}
fn identify(p: &mut dyn serialport::SerialPort) -> Result<bool, String> {
    let nonce = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap()
        .subsec_nanos()
        % 900000
        + 10000;
    let mut q = vec![255, 254, 0x6f];
    q.extend_from_slice(&(nonce as f32).to_le_bytes());
    p.write_all(&q).map_err(|e| e.to_string())?;
    let prefix = format!("\n@4310,{nonce},");
    let start = Instant::now();
    let mut buf = Vec::new();
    while start.elapsed() < Duration::from_millis(850) {
        let mut bytes = [0; 4096];
        if let Ok(n) = p.read(&mut bytes) {
            buf.extend_from_slice(&bytes[..n]);
            if let Some(at) = buf
                .windows(prefix.len())
                .position(|w| w == prefix.as_bytes())
            {
                let tail = &buf[at + prefix.len()..];
                if let Some(end) = tail.iter().position(|&b| b == 10) {
                    let line = std::str::from_utf8(&tail[..end]).map_err(|_| "无效握手")?;
                    let fields: Vec<_> = line
                        .split(',')
                        .map(str::parse::<u32>)
                        .collect::<Result<_, _>>()
                        .map_err(|_| "无效握手")?;
                    if matches!(fields.as_slice(), [255, 0, 0..=5]) {
                        return Ok(true);
                    }
                    if fields.len() == 12 && fields[1] == 0 && matches!(fields[0],0..=5 | 8 | 9) {
                        return Ok(false);
                    }
                    return Err("设备没有确认停机，请先停机".into());
                }
            }
            if buf.len() > 8192 {
                buf.drain(..4096);
            }
        }
    }
    Err("未收到 4310 引导握手，请核对串口或使用 DAP".into())
}
fn ota(img: &Image, name: &str, progress: &dyn Fn(usize, &str)) -> Result<String, String> {
    let mut port = open_port(name)?;
    if !identify(&mut *port)? {
        progress(3, "已确认 App 停机，等待同一串口重新枚举");
        port.write_all(b"OTA\x01").map_err(|e| e.to_string())?;
        drop(port);
        thread::sleep(Duration::from_millis(850));
        let start = Instant::now();
        port = loop {
            if start.elapsed() > Duration::from_secs(10) {
                return Err("未找到同端口 Bootloader。若 COM 有变化，请刷新端口后重试".into());
            }
            if let Ok(mut p) = open_port(name) {
                if matches!(identify(&mut *p), Ok(true)) {
                    break p;
                }
            }
            thread::sleep(Duration::from_millis(250));
        };
    }
    progress(6, "Bootloader 已确认，准备 App 分区");
    let mut header = b"OTA\x01".to_vec();
    header.extend_from_slice(&(img.app.len() as u32).to_le_bytes());
    header.extend_from_slice(&img.crc.to_le_bytes());
    ack(&mut *port, &header)?;
    thread::sleep(Duration::from_millis(150));
    for (i, chunk) in img.app.chunks(1024).enumerate() {
        ack(&mut *port, &block(i as u16, chunk))?;
        progress(
            10 + 85 * (i + 1) / img.app.len().div_ceil(1024),
            "正在写入 App",
        );
    }
    progress(97, "等待板端回读和 CRC32 校验");
    ack(&mut *port, b"OTA\x02")?;
    Ok("Bootloader 已确认校验和提交。等待重启后请重新连接并读取版本".into())
}

#[derive(serde::Deserialize)]
pub struct Request {
    path: String,
    mode: String,
    token: String,
    port: String,
    uv4: String,
    confirmed: bool,
}
#[tauri::command]
pub async fn firmware_flash(
    app: AppHandle,
    state: State<'_, AppState>,
    request: Request,
) -> Result<String, String> {
    let eng = state.engine.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let _guard = BUSY.try_lock().map_err(|_| "正在烧录")?;
        if !request.confirmed || eng.is_streaming.load(Ordering::SeqCst) {
            return Err("请断开采集并确认烧录".into());
        }
        let img = load(&request.path, &request.mode)?;
        if request.token != img.token() {
            return Err("文件已变化，请重新检查镜像".into());
        }
        let progress = |percent: usize, message: &str| {
            let _ = app.emit(
                "firmware-progress",
                json!({"percent":percent,"message":message}),
            );
        };
        let result = if request.mode == "dap" {
            progress(10, "正在调用 Keil，请等待下载和校验完成");
            dap(&img, &request.uv4)
        } else {
            ota(&img, &request.port, &progress)
        }?;
        progress(100, &result);
        Ok(result)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn protocol() {
        assert_eq!(crc32(b"123456789"), 0xcbf43926);
        assert_eq!(block(0x3231, b"abc")[..6], [170, 85, 49, 50, 3, 0]);
        if let Ok(path) = std::env::var("TEST_4310_HEX") {
            let img = load(&path, "dap").unwrap();
            assert!(img.boot > 0 && img.app.len() > 256);
            let mut bytes = img.hex;
            bytes[10] = if bytes[10] == b'0' { b'1' } else { b'0' };
            let p = std::env::temp_dir().join(format!("bad-4310-{}.hex", std::process::id()));
            fs::write(&p, bytes).unwrap();
            assert!(load(p.to_str().unwrap(), "ota").is_err());
            fs::remove_file(p).unwrap();
        }
    }
}
