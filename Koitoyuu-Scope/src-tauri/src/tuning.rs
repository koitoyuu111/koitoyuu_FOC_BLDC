use super::{ActiveTx, TelemetryEngine};
use serde_json::{json, Value};
use std::{
    io::Write,
    sync::atomic::{AtomicU32, Ordering},
    thread,
    time::{Duration, Instant},
};

const WRITABLE: usize = 31;
const TOTAL: usize = 45;
const VERSION: u32 = 30100;
static SERIAL: AtomicU32 = AtomicU32::new(1);

fn crc(words: impl Iterator<Item = u32>) -> u32 {
    let mut c = u32::MAX;
    for b in words.flat_map(u32::to_le_bytes) {
        c ^= b as u32;
        for _ in 0..8 {
            c = (c >> 1) ^ if c & 1 == 1 { 0xedb88320 } else { 0 };
        }
    }
    !c
}
pub(super) fn check_packet(v: &[u32]) -> bool {
    v.len() == 13 && v[1] == 254 && v[12] == crc(v[..12].iter().copied())
}
fn tag(v: &[f32]) -> u32 {
    crc(v.iter().map(|n| n.to_bits())) & 0xffffff
}
fn require_ok(flags: u32, tx: u32) -> Result<(), String> {
    let reason = match (flags >> 8) & 255 {
        1 => "电机未确认停机、急停锁存或标定中",
        2 => "参数已变化或操作过期，请重新读取",
        3 => "参数超出固件范围，请核对整组数据",
        4 => "Flash 写入或回读失败，保留上一份有效记录",
        0 if flags >> 16 == tx => return Ok(()),
        _ => "固件未确认本次操作，请重新读取",
    };
    Err(reason.to_owned())
}

// The serial worker remains the sole reader. Never hold TX while waiting for
// a reply, so a stop command can always preempt a transaction.
impl TelemetryEngine {
    fn tune_send(&self, ep: u64, frames: &[(u8, f32)]) -> Result<(), String> {
        let mut tx = self.active_tx.lock().unwrap();
        let link = self.foc_serial.lock().unwrap();
        if link.as_ref().map(|x| x.0) != Some(ep)
            || ep != self.stream_epoch.load(Ordering::SeqCst)
            || !self.is_streaming.load(Ordering::SeqCst)
        {
            return Err("连接已变更，请重新读取设备".into());
        }
        let Some(ActiveTx::Serial(port)) = tx.as_mut() else {
            return Err("需要 JustFloat 串口".into());
        };
        let mut bytes = Vec::new();
        for &(id, v) in frames {
            bytes.extend_from_slice(&[255, 254, id]);
            bytes.extend_from_slice(&v.to_le_bytes());
        }
        port.write_all(&bytes).map_err(|e| e.to_string())
    }

    fn tune_page(&self, ep: u64, token: u32, page: u32) -> Result<Vec<u32>, String> {
        for _ in 0..2 {
            *self.tuning_reply.lock().unwrap() = None;
            self.tune_send(ep, &[(0x70, (token * 128 + page) as f32)])?;
            let start = Instant::now();
            while start.elapsed() < Duration::from_millis(550) {
                if let Some((epoch, v)) = self.tuning_reply.lock().unwrap().take() {
                    if epoch == ep && v[0] == token && v[2] == page {
                        if v[3] != VERSION || v[6] != TOTAL as u32 {
                            return Err("参数协议版本不匹配".into());
                        }
                        return Ok(v);
                    }
                }
                thread::sleep(Duration::from_millis(3));
            }
        }
        Err("未收到有效参数应答。请检查 App 3.1.0 和 USB JustFloat 连接，再重新读取".into())
    }
    fn tune_read(&self, ep: u64) -> Result<(Vec<f32>, u32, u32), String> {
        let token = SERIAL.fetch_add(1, Ordering::Relaxed) % 131070 + 1;
        let mut values = Vec::new();
        let mut meta = None;
        for page in 0..TOTAL / 5 {
            let p = self.tune_page(ep, token, page as u32)?;
            if meta
                .replace((p[4], p[5]))
                .is_some_and(|m| m != (p[4], p[5]))
            {
                return Err("快照已变化，请重新读取".into());
            }
            values.extend(p[7..12].iter().copied().map(f32::from_bits));
        }
        if values.iter().any(|v| !v.is_finite()) {
            return Err("固件返回无效数值".into());
        }
        let (flags, generation) = meta.unwrap();
        Ok((values, flags, generation))
    }

    pub fn tune_board(
        &self,
        ep: u64,
        action: &str,
        before: &[f32],
        values: &[f32],
        confirmed: bool,
    ) -> Result<Value, String> {
        let _guard = self.tuning_busy.try_lock().map_err(|_| "参数操作进行中")?;
        let (mut data, mut flags, mut generation) = self.tune_read(ep)?;
        if action != "read" {
            if !confirmed || !matches!(action, "ram" | "flash") {
                return Err("未确认操作".into());
            }
            if flags & 1 == 0 {
                return Err("请先停机并确认无标定或急停锁存".into());
            }
            if before != &data[..WRITABLE] {
                return Err("板端参数已变化，请重新读取".into());
            }
            let flash = action == "flash";
            if values.len() != WRITABLE
                || values.iter().any(|x| !x.is_finite())
                || (flash && values != before)
            {
                return Err("请先应用到 RAM 并核对回读".into());
            }
            if values[25..27] != before[25..27] {
                return Err("旧版低速倍率仅供兼容，不能修改".into());
            }
            let tx = if flash { 2 } else { 1 };
            let barrier = || {
                let token = SERIAL.fetch_add(1, Ordering::Relaxed) % 131070 + 1;
                require_ok(self.tune_page(ep, token, 127)?[4], tx)
            };
            self.tune_send(ep, &[(if flash { 0x73 } else { 0x71 }, tag(before) as f32)])?;
            barrier()?;
            if !flash {
                let writes: Vec<_> = values
                    .iter()
                    .enumerate()
                    .filter(|(i, x)| before[*i] != **x)
                    .map(|(i, x)| (0x80 + i as u8, *x))
                    .collect();
                for chunk in writes.chunks(7) {
                    self.tune_send(ep, chunk)?;
                    barrier()?;
                }
            }
            let check = tag(values) ^ if flash { 0x4310a5 } else { 0 };
            self.tune_send(ep, &[(if flash { 0x74 } else { 0x72 }, check as f32)])?;
            (data, flags, generation) = self.tune_read(ep)?;
            require_ok(flags, 0)?;
            if &data[..WRITABLE] != values || (flash && flags & 6 != 6) {
                return Err("写入后回读不一致，请重新读取".into());
            }
        }
        Ok(
            json!({"version":"3.1.0","values":data,"stopped":flags&1!=0,"stored":flags&2!=0,"legacy":flags&8!=0,"matched":flags&4!=0,"generation":generation}),
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::engine::HybridJustFloatParser;
    #[test]
    fn tune_reply_split_and_crc() {
        let mut words = vec![9, 254, 1, 30100, 3, 100, 45, 2, 3, 4, 5, 0xffff0000];
        words.push(crc(words.iter().copied()));
        assert!(check_packet(&words));
        let msg = format!(
            "\n@4310,{}\n",
            words
                .iter()
                .map(|v| v.to_string())
                .collect::<Vec<_>>()
                .join(",")
        );
        let mut p = HybridJustFloatParser::new(Some(12));
        p.foc_enabled = true;
        for &b in msg.as_bytes() {
            assert!(p.feed(&[b]).0.is_empty());
        }
        assert_eq!(p.tuning_reply, Some(words.clone()));
        words[10] += 1;
        assert!(!check_packet(&words));
        assert!(require_ok(4 << 8, 0).is_err());
        assert!(require_ok(0, 1).is_err());
    }
}
