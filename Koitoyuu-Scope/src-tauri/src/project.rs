//! Project files hold profiles and presentation settings only. No device I/O.
use super::{app_data_dir, fs, AppState, Path, PathBuf, State, StudioProfile, Value};
use std::io::{Read, Write};
use std::sync::atomic::Ordering;

const LIMIT: u64 = 8 * 1024 * 1024;

fn read_file(path: &Path) -> Result<Value, String> {
    let file = fs::File::open(path).map_err(|e| e.to_string())?;
    let mut buf = Vec::new();
    file.take(LIMIT + 1)
        .read_to_end(&mut buf)
        .map_err(|e| e.to_string())?;
    if buf.len() as u64 > LIMIT {
        return Err("工程文件超过 8 MiB".into());
    }
    serde_json::from_slice(&buf).map_err(|e| format!("无法解析工程文件，{}", e))
}

fn write_file(path: &Path, data: &Value) -> Result<(), String> {
    let bytes = serde_json::to_vec_pretty(data).map_err(|e| e.to_string())?;
    if bytes.len() as u64 > LIMIT {
        return Err("工程文件超过 8 MiB".into());
    }
    let tmp = path.with_extension(format!("kscope.{}.tmp", std::process::id()));
    let mut file = fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&tmp)
        .map_err(|e| e.to_string())?;
    let result = file.write_all(&bytes).and_then(|_| file.sync_all());
    drop(file);
    let result = result.and_then(|_| fs::rename(&tmp, path));
    if result.is_err() {
        let _ = fs::remove_file(tmp);
    }
    result.map_err(|e| e.to_string())
}

fn check_profiles(data: &Value) -> Result<(), String> {
    if data["format"] != "KoitoyuuScope" || data["version"] != 1 {
        return Err("工程格式或版本不受支持".into());
    }
    let mut profile: StudioProfile = serde_json::from_value(data["profile"].clone())
        .map_err(|e| format!("当前组配置无效，{}", e))?;
    let layouts = data["layouts"].as_object().ok_or("缺少分组布局")?;
    for (key, layout) in layouts {
        profile.channels = serde_json::from_value(layout["channels"].clone())
            .map_err(|e| format!("{} 通道配置无效，{}", key, e))?;
        profile.math_channels = serde_json::from_value(layout["math_channels"].clone())
            .map_err(|e| format!("{} 公式配置无效，{}", key, e))?;
        profile.plots = serde_json::from_value(layout["plots"].clone())
            .map_err(|e| format!("{} 图表配置无效，{}", key, e))?;
    }
    Ok(())
}

#[tauri::command]
pub(crate) fn project_file(
    state: State<'_, AppState>,
    action: String,
    path: Option<String>,
    data: Option<Value>,
) -> Result<Value, String> {
    let backup = app_data_dir().join("before-import.kscope");
    if action == "has_backup" {
        return Ok(Value::Bool(backup.is_file()));
    }
    if action == "restore" {
        return read_file(&backup);
    }
    if action == "validate" {
        check_profiles(data.as_ref().ok_or("缺少工程")?)?;
        return Ok(Value::Null);
    }
    if action == "commit" {
        let mut profile: StudioProfile =
            serde_json::from_value(data.ok_or("缺少配置")?).map_err(|e| e.to_string())?;
        profile.status_decode.initialized = true;
        profile.sync_channels_with_status_decode();
        let mut current = state.engine.profile.write().unwrap();
        if state.engine.is_streaming.load(Ordering::SeqCst) {
            return Err("采集中，已取消导入".into());
        }
        let dest = fluxscope_core::models::default_profile_path();
        let value = serde_json::to_value(&profile).map_err(|e| e.to_string())?;
        write_file(&dest, &value)?;
        *current = profile;
        state.engine.bump_math_seq();
        state.engine.bump_data_seq();
        return Ok(Value::Null);
    }
    let file = if action == "backup" {
        if state.engine.is_streaming.load(Ordering::Relaxed) {
            return Err("请先断开采集或停止回放".into());
        }
        fs::create_dir_all(app_data_dir()).map_err(|e| e.to_string())?;
        backup
    } else {
        let file = PathBuf::from(path.ok_or("未选择文件")?);
        if !file.is_absolute()
            || !file
                .extension()
                .is_some_and(|v| v.eq_ignore_ascii_case("kscope"))
        {
            return Err("请选择 .kscope 工程文件".into());
        }
        if action == "read" {
            return read_file(&file);
        }
        if action != "write" || file == backup {
            return Err("无效的工程保存位置".into());
        }
        file
    };
    let data = data.ok_or("缺少工程数据")?;
    check_profiles(&data)?;
    write_file(&file, &data)?;
    Ok(Value::Null)
}
