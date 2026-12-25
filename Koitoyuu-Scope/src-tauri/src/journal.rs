//! Host-side experiment records. Never issue a board command from this module.
use super::*;
use crate::models::{now_timestamp_label, SliceMeta, WaveformSlice};

fn archive_path(dir: &Path, id: &str) -> Result<PathBuf, String> {
    if !(8..=64).contains(&id.len()) || !id.bytes().all(|b| b.is_ascii_digit() || b == b'-') {
        return Err("无效档案编号".into());
    }
    Ok(dir.join(format!("{id}.json")))
}

impl TelemetryEngine {
    pub(super) fn journal(&self, action: &str, args: &Value) -> Result<Value, String> {
        let dir = self.recorder.root.join("journal");
        fs::create_dir_all(&dir).map_err(err)?;
        if action == "journal_list" {
            let mut items = Vec::new();
            let mut unreadable = 0;
            for entry in fs::read_dir(&dir).map_err(err)? {
                let path = entry.map_err(err)?.path();
                if path.extension().and_then(|v| v.to_str()) != Some("json") {
                    continue;
                }
                let item = fs::read(&path)
                    .ok()
                    .and_then(|b| serde_json::from_slice::<Value>(&b).ok());
                match item {
                    Some(v) if v["id"].as_str() == path.file_stem().and_then(|s| s.to_str()) => {
                        items.push(v)
                    }
                    _ => unreadable += 1,
                }
            }
            return Ok(json!({"items":items,"unreadable":unreadable}));
        }
        if action == "journal_delete" {
            fs::remove_file(archive_path(&dir, &key(args, "id")?)?).map_err(err)?;
            return Ok(Value::Null);
        }
        let mut item = args["item"].clone();
        let id = key(&item, "id")?;
        let path = archive_path(&dir, &id)?;
        if path.exists() || item.to_string().len() > 65536 {
            return Err("档案重复或过大".into());
        }
        let fault = match key(&item, "kind")?.as_str() {
            "snapshot" => false,
            "fault" => true,
            _ => return Err("未知档案类型".into()),
        };
        // Commit metadata first so a power loss or missing ADC samples cannot erase the diagnosis.
        if fault {
            item["wave_error"] = json!("采集未完成");
        }
        atomic_json(&path, &item)?;
        if fault {
            match self.fault_window(args, &item) {
                Ok((slice, trigger)) => {
                    let end = slice.t_rel.last().copied().unwrap_or(0.);
                    let result = slice.save_to_disk();
                    match result {
                        Ok(_) => {
                            item["wave"] = json!({"id":slice.meta.slice_id,"count":slice.meta.sample_count,
                                "before":trigger,"after":end-trigger});
                            item["wave_error"] = Value::Null;
                            self.store.write().unwrap().slices.push(slice);
                        }
                        Err(e) => item["wave_error"] = json!(e),
                    }
                }
                Err(e) => item["wave_error"] = json!(e),
            }
            atomic_json(&path, &item)?;
        }
        Ok(item)
    }

    pub(super) fn fault_window(
        &self,
        args: &Value,
        item: &Value,
    ) -> Result<(WaveformSlice, f64), String> {
        let epoch = args["epoch"].as_u64().ok_or("无有效连接")?;
        let segment = args["segment"].as_u64().ok_or("无采样段")?;
        let group = item["report"]["group"].as_u64().ok_or("无上报组")?;
        let at = args["at"].as_f64().ok_or("当前没有波形")?;
        let name = key(item, "name")?;
        let mut sl = {
            let prof = self.profile.read().unwrap();
            let st = self.store.read().unwrap();
            if st.active_epoch != epoch
                || st.segment_seq != segment
                || !self.is_streaming.load(Ordering::SeqCst)
            {
                return Err("连接或采样段已切换".into());
            }
            if prof.operating_mode != format!("grp_{group}") {
                return Err("板端组与上位机不一致".into());
            }
            if st.columns.len() != 12 {
                return Err("需要 12 路实时波形".into());
            }
            let start = st.timestamps.partition_point(|&t| t < at - 1.5);
            let end = st.timestamps.partition_point(|&t| t <= at);
            if start >= end {
                return Err("触发前无可用采样".into());
            }
            let keys: Vec<_> = (0..12).map(|i| format!("CH{i}")).collect();
            let labels = keys
                .iter()
                .enumerate()
                .map(|(i, k)| {
                    let label = prof
                        .channels
                        .iter()
                        .find(|c| c.index == i)
                        .map(|c| format!("{} {}", c.name, c.unit))
                        .unwrap_or_else(|| k.clone());
                    (k.clone(), label)
                })
                .collect();
            WaveformSlice {
                meta: SliceMeta {
                    slice_id: format!("F{}", key(item, "id")?),
                    name: format!("故障 · {name} · {}", now_timestamp_label()),
                    note: String::new(),
                    created_at: now_timestamp_label(),
                    sample_rate_hz: st.measured_hz,
                    sample_count: 0,
                    channel_keys: keys.clone(),
                    labels,
                    enabled: false,
                    selected_key: "CH0".into(),
                    scale_x: 1.,
                    offset_x: 0.,
                    scale_y: 1.,
                    offset_y: 0.,
                    color: TRACE_PALETTE[1].into(),
                    line_style: "solid".into(),
                    width: 1.7,
                },
                t_rel: st.timestamps[start..end].to_vec(),
                data: keys
                    .iter()
                    .zip(&st.columns)
                    .map(|(k, v)| (k.clone(), v[start..end].to_vec()))
                    .collect(),
            }
        };
        // Leave all engine locks free while waiting for post-trigger samples.
        std::thread::sleep(Duration::from_millis(550));
        {
            let prof = self.profile.read().unwrap();
            let st = self.store.read().unwrap();
            if st.active_epoch == epoch
                && st.segment_seq == segment
                && st.columns.len() == 12
                && prof.operating_mode == format!("grp_{group}")
            {
                let start = st.timestamps.partition_point(|&t| t <= at);
                let end = st.timestamps.partition_point(|&t| t <= at + 0.5);
                sl.t_rel.extend_from_slice(&st.timestamps[start..end]);
                for (k, col) in sl.meta.channel_keys.iter().zip(&st.columns) {
                    sl.data
                        .get_mut(k)
                        .unwrap()
                        .extend_from_slice(&col[start..end]);
                }
            }
        }
        let first = sl.t_rel[0];
        for t in &mut sl.t_rel {
            *t -= first;
        }
        let trigger = at - first;
        sl.meta.sample_count = sl.t_rel.len();
        sl.meta.note = format!(
            "组 {group} · 检测点 {:.1} ms · 档案 {}",
            trigger * 1000.,
            key(item, "id")?
        );
        Ok((sl, trigger))
    }
}
