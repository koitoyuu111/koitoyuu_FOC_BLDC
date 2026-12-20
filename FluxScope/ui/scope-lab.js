/* FluxScope · acquisition tools shared by every chart. */
(function () {
"use strict";
function scopeHelpers(){
  const finite = Number.isFinite;
  function number(v) {
    if (!finite(v)) return "—";
    return Math.abs(v) >= 1e6 || (Math.abs(v) > 0 && Math.abs(v) < 0.001)
      ? v.toExponential(3) : +v.toFixed(5) + "";
  }
  const ms = t => number(t * 1000) + " ms";
  const size = b => b >= 1024 ** 3 ? (b / 1024 ** 3).toFixed(2) + " GiB"
    : b >= 1024 ** 2 ? (b / 1024 ** 2).toFixed(1) + " MiB"
    : Math.ceil((b || 0) / 1024) + " KiB";
  function escapeHtml(text) {
    return String(text ?? "").replace(/[&<>"']/g, c => ({
      "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"
    }[c]));
  }
  // All backend and chart times stay in seconds. Conversion only happens in the UI.
  function bounds(view, cursors) {
    if (!view || !view.buffered_frames) throw new Error("请先连接数据源或打开记录");
    const [a, b] = cursors || [view.view_t_min, view.view_t_max];
    const lo = Math.max(view.full_t_min, Math.min(a, b));
    const hi = Math.min(view.full_t_max, Math.max(a, b));
    if (!(hi > lo)) throw new Error("时间范围内没有数据，请调整游标或视图");
    return [lo, hi];
  }
  function captureWindow(at, span, percent, min, max, live) {
    const start = at - span * percent / 100;
    const end = start + span;
    const lo = Math.max(min, start);
    const hi = Math.min(max, end);
    return {lo, hi, waiting: live && max < end, clipped: start < min || end > max};
  }
  function alignReference(trace, offset, label, plot) {
    return {
      key: "REF_" + trace.key, sourceKey: trace.key, baseKey: trace.key,
      label: `参考 · ${label} · ${trace.label || trace.key}`, color: "#e79a32",
      width: 1.5, gain: trace.gain ?? 1, dashed: true, visible: true, plot_id: plot,
      t: trace.t.map(v => v + offset), y: trace.y
    };
  }
  function mergeEvents(...lists) {
    const all = new Map();
    for (const list of lists) {
      for (const e of list || []) {
        if (!finite(e.time_s) || !e.text) continue;
        all.set(e.time_s + "\n" + e.text, e);
      }
    }
    return Array.from(all.values()).sort((a, b) => b.time_s - a.time_s);
  }
  function playbackWindow(pos, width, low, high) {
    const hi = Math.min(high, Math.max(low, pos));
    const span = Math.max(0.0005, Math.min(width, high - low));
    const left = Math.max(low, hi - span);
    return [left, left + span];
  }
  function formula(profile, ch, expression, name, unit) {
    const list = profile.math_channels || [];
    let k = 0;
    while (list.some(m => m.id === "M" + k || m.alias === "lab_" + k)) k++;
    if (!expression.trim()) throw new Error("请输入计算公式");
    return {
      id: "M" + k, alias: "lab_" + k, name: name.trim() || "计算 " + k,
      expression: expression.trim(), unit: unit.trim(), color: "#DB62C5", width: 1.5,
      visible: true, plot_id: (ch?.plot_id !== "none" && ch?.plot_id) || profile.plots?.[0]?.id || "plot_1",
      show_card: true, decimals: 3
    };
  }
  function subset(records, filter) {
    const text = filter.trim().toLowerCase();
    return records.filter(r => [r.name, r.note, r.group, r.source,
      new Date(r.started_ms).toLocaleDateString("zh-CN")].join(" ").toLowerCase().includes(text));
  }
  return {finite, number, ms, size, escapeHtml, bounds, captureWindow, alignReference, mergeEvents, playbackWindow, formula, subset};
}

function labMarkup() {
  return `
    <header>
      <div class="sl-brand"><svg viewBox="0 0 28 28" width="23" height="23" fill="none" stroke="currentColor" stroke-width="1.9"><rect x="1" y="1" width="26" height="26" rx="7"/><path d="M4 15h5l3-8 4 14 3-9 1 3h4" stroke-linejoin="round"/></svg>
        <strong>波形实验室</strong></div>
      <button data-do="dock" title="切换面板位置" aria-label="切换面板位置">⇆</button>
      <button data-do="close" aria-label="关闭实验室" title="关闭 (Esc)">×</button>
    </header>
    <nav aria-label="实验室工具">
      <button data-tab="trigger">触发</button><button data-tab="measure">测量</button>
      <button data-tab="history">实验</button><button data-tab="events">标记</button>
      <button data-tab="record">记录</button>
    </nav>
    <div class="sl-body">
    <section data-page="trigger">
      <h4>触发条件</h4>
      <label>信号源<select data-el="triggerKey"></select></label>
      <div class="sl-cols">
        <label>触发方式<select data-el="edge">
          <option value="rising">↗ 上升沿</option><option value="falling">↘ 下降沿</option>
          <option value="above">达到或高于阈值</option><option value="below">达到或低于阈值</option>
        </select></label>
        <label>阈值<input data-el="threshold" type="number" value="0" step="any" required></label>
      </div>
      <h4>捕获窗口 <span data-el="durationHint"></span></h4>
      <div class="sl-cols">
        <label>时长 (ms)<input data-el="duration" type="number" value="100" min="0.5" max="600000" step="any" required></label>
        <label>预触发 (%)<input data-el="pre" type="number" value="30" min="0" max="100" step="any" required></label>
      </div>
      <div class="sl-preview"><i data-el="preBar"></i></div>
      <label class="sl-line"><input type="checkbox" data-el="saveTrigger" checked>单次触发时自动保存选区至分析库</label>
      <div class="sl-row"><button class="sl-primary" data-do="arm">单次触发</button><button data-do="repeat">连续触发</button><button data-do="disarm" disabled>停止等待</button></div>
      <div class="sl-block" data-el="triggerStatus" role="status">实时采集时从最新帧开始等待。离线时从视图左边界开始搜索。</div>
      <p>单次触发后冻结图表，采集继续。连续模式仅限实时流，每次捕获后等待下一次越过阈值，只显示最近一次捕获，不累积分析切片。</p>
    </section>
    <section data-page="measure">
      <h4>区间分析 <span data-el="selection"></span></h4>
      <label>通道<select data-el="measureKey"></select></label>
      <div class="sl-row"><select aria-label="测量范围" data-el="measureRange"><option value="view">当前视图</option><option value="cursors">游标 T1 – T2</option></select>
        <button data-do="measure" class="sl-primary">测量与 FFT</button>
        <button data-do="rangeCsv">导出 CSV</button></div>
      <label class="sl-line"><input type="checkbox" data-el="autoMeasure">打开面板时每秒更新测量</label>
      <div data-el="stats"></div>
      <div data-el="spectrum" hidden>
        <h4>频谱 <span data-el="fftTitle"></span></h4>
        <canvas data-el="fft" width="660" height="280" aria-label="所选信号频谱"></canvas>
        <small data-el="bins"></small><div data-el="peaks"></div>
      </div>
      <h4>参考波形</h4>
      <div class="sl-row"><button data-do="pin">固定选区为参考</button><button data-do="unpin">移除参考</button></div>
      <div class="sl-row"><label>时间偏移 (ms)<input data-el="shift" type="number" value="0" step="any"></label>
        <button data-do="align">对齐当前视图左侧</button></div>
      <p data-el="reference">固定后，虚线将叠加在原通道上。</p>
      <details><summary>添加数学通道</summary>
        <label>快捷公式<select data-el="template">
          <option value="">自定义公式</option><option value="err">跟踪误差 · CH0 − CH1</option>
          <option value="lpf">低通滤波 · 当前通道</option><option value="avg">移动平均 · 当前通道</option>
          <option value="rms">滑动有效值 · 当前通道</option><option value="hypot">矢量模长 · CH0 / CH1</option>
        </select></label>
        <div class="sl-cols"><label>名称<input data-el="mathName" maxlength="50" placeholder="计算通道"></label>
        <label>单位<input data-el="mathUnit" maxlength="20" placeholder="A、V、rpm"></label></div>
        <label>公式<input data-el="expr" value="CH0 - CH1" maxlength="500"></label>
        <p>支持 + − * /、lpf(x, α)、movavg(x, n)、rms_win(x, n) 等函数。添加后可在通道页调整。</p>
        <button data-do="math">添加至示波器</button>
      </details>
    </section>
    <section data-page="history">
      <h4>回放 <span data-el="position"></span></h4>
      <input data-el="seek" type="range" min="0" max="10000" value="0" aria-label="回放进度">
      <div class="sl-row">
        <button data-do="back" title="上一帧">|‹</button><button class="sl-primary" data-do="play">播放</button>
        <button data-do="forward" title="下一帧">›|</button>
        <select data-el="speed" aria-label="回放速度">${[0.1, 0.25, 0.5, 1, 2, 5, 10].map(x =>
          `<option value="${x}" ${x === 1 ? "selected" : ""}>${x}×</option>`).join("")}</select>
        <input data-el="span" aria-label="回放窗口 (ms)" title="回放窗口 (ms)" type="number" value="100" min="0.5" step="any" required><small>ms</small>
      </div>
      <small data-el="replayLabel">打开记录后可逐帧查看或按倍速回放。</small>
      <h4>记录库 <span data-el="count"></span></h4>
      <div class="sl-row"><input type="search" placeholder="搜索名称、日期、组别或备注" data-el="filter"><button data-do="list">刷新</button><button data-do="import">打开 BIN</button></div>
      <div class="sl-list" data-el="records"></div>
      <div data-el="editor" hidden>
        <label>实验名称<input data-el="name" maxlength="100"></label>
        <label>参数与备注<textarea data-el="note" maxlength="4000" rows="3" placeholder="Kp、Ki、负载与试验条件…"></textarea></label>
        <div class="sl-row"><button data-do="note">保存备注</button><button data-do="load" class="sl-primary">打开记录</button></div>
        <div class="sl-row"><label>对比通道<select data-el="compareKey"></select></label>
          <button data-do="compare">叠加对比</button></div>
        <p data-el="compareLabel"></p>
        <div class="sl-row"><button data-do="csv">导出 CSV</button><button data-do="bin">导出原始 BIN</button></div>
      </div>
    </section>
    <section data-page="events">
      <h4>时间标记 <span data-el="eventCount"></span></h4>
      <label>标记内容<input data-el="text" type="text" maxlength="150" placeholder="输入事件或参数变化"></label>
      <div class="sl-row"><select aria-label="时间位置" data-el="at"><option value="latest">最新采样点</option><option value="center">视图中心</option><option value="t1">游标 T1</option><option value="t2">游标 T2</option></select>
      <button class="sl-primary" data-do="mark">添加标记</button></div>
      <p>命令标记表示上位机已发送，设备是否执行请结合实测波形判断。点击标记可定位。</p>
      <div data-el="events" class="sl-list"></div>
    </section>
    <section data-page="record">
      <h4>全通道录制 <span data-el="recordState"></span></h4>
      <div class="sl-block">
        <div class="sl-row"><strong data-el="usage"></strong><small data-el="quota"></small></div>
        <progress data-el="quotaBar" aria-label="记录容量" value="0" max="1"></progress>
        <div data-el="recordError" role="alert"></div>
        <small data-el="directory"></small>
      </div>
      <label class="sl-line"><input data-el="enabled" type="checkbox">采集时自动记录全部接收通道</label>
      <label>磁盘配额 (MiB)<input data-el="limit" type="number" min="1" max="1048576" step="1" required></label>
      <label>固定采样率 (Hz) · 填 0 使用接收时钟<input data-el="hz" type="number" min="0" max="10000000" step="any" required></label>
      <p>仅在采样周期已知且稳定时设定固定采样率。固定时基无法识别丢帧。</p>
      <div class="sl-row"><button data-do="configure" class="sl-primary">应用设置</button><button data-tab="history">查看实验记录</button></div>
      <h4>开始新记录段</h4>
      <label>段名称<input data-el="segment" type="text" maxlength="100" placeholder="例如 空载 · 第二次试验"></label>
      <button data-do="segment">分段记录</button>
    </section>
    </div>
    <div class="sl-info" role="status" hidden data-el="info"></div>`;
}

function create(options) {
  const {invoke, getProfile, getCursors, onPersist, setRange, onLoad, redraw, showToast} = options;
  const {finite, number, ms, size, escapeHtml:esc, bounds, captureWindow, alignReference,
    mergeEvents, playbackWindow, formula, subset} = scopeHelpers();
  const panel = document.createElement("aside");
  panel.className = "scope-lab";
  panel.setAttribute("aria-label","波形实验室");
  panel.hidden = true;
  panel.innerHTML = labMarkup();
  document.body.append(panel);
  const ui = Object.fromEntries(Array.from(panel.querySelectorAll("[data-el]"), el => [el.dataset.el, el]));
  const button = name => panel.querySelector(`[data-do="${name}"]`);
  const rec = (action, data) => invoke("record_action", {args: {action, ...data}});
  let view, recorder, tab, infoTimer, epoch = 0;
  let reference, localEvents = [], deviceEvents = [], markers = [], bookmarkCount = -1;
  let channelShape = "", triggers, replayTime, replayTimer, measuring = false;
  let records = [], selectedId, loadedName = "", markerCursor, measureVersion = 0;
  let latestTrigger, listVersion = 0, requestVersion = 0, nextPosition = 0;
  const active = name => !panel.hidden && tab === name;
  const selection = () => bounds(view, ui.measureRange.value === "cursors" ? getCursors() : null);
  const minTime = () => view?.full_t_min ?? 0;
  const maxTime = () => view?.full_t_max ?? 0;
  function notify(text, error = false) {
    if (panel.hidden) { showToast(text); return; }
    ui.info.hidden = false;
    ui.info.classList.toggle("sl-error", error);
    ui.info.textContent = String(text);
    clearTimeout(infoTimer);
    infoTimer = setTimeout(() => ui.info.hidden = true, error ? 7000 : 3200);
  }
  const fail = err => notify(err?.message || String(err), true);
  function numeric(el) {
    if (!el.checkValidity() || !finite(el.valueAsNumber)) {
      el.reportValidity();
      throw new Error("请检查数值范围");
    }
    return el.valueAsNumber;
  }
  function channel(el) {
    if (!el.value) throw new Error("暂无采样通道");
    return el.value;
  }
  function updateChannels() {
    const p = getProfile();
    const count = view?.live_channel_count || p?.channels?.length || 0;
    if (channelShape && channelShape.profile === p && channelShape.count === count) return;
    const list = Array.from({length: count}, (_,i) => {
      const ch = p?.channels?.find(v => v.index === i);
      return `<option value="CH${i}">CH${i}  ${esc(ch?.name)} ${esc(ch?.unit)}</option>`;
    });
    const hardware = list.join("");
    for (const m of p?.math_channels || []) list.push(`<option value="${esc(m.id)}">${esc(m.id)}  ${esc(m.name)}</option>`);
    const all = list.join("");
    const same = channelShape.html === all;
    channelShape = {profile:p,count,html:all};
    if (same) return;
    for (const [el,html] of [[ui.triggerKey, hardware], [ui.measureKey, all], [ui.compareKey, hardware]]) {
      const last = el.value;
      el.innerHTML = html;
      if (Array.from(el.options).some(o => o.value === last)) el.value = last;
    }
  }
  function refreshEvents() {
    markers = mergeEvents(localEvents, deviceEvents);
    if (!active("events")) return;
    ui.eventCount.textContent = `${markers.length} 条`;
    ui.events.innerHTML = markers.slice(0, 300).map((e, i) =>
      `<button data-index="${i}" data-do="event"><time>${ms(e.time_s)}</time><span>${esc(e.text)}</span></button>`).join("")
      || '<p>还没有标记</p>';
  }
  function readEvents(n) {
    const source = epoch;
    bookmarkCount = n;
    invoke("get_bookmarks_and_console").then(data => {
      if (source !== epoch || bookmarkCount !== n) return;
      deviceEvents = data.bookmarks || [];
      refreshEvents();
      redraw();
    }).catch(() => { if (source === epoch) bookmarkCount = -1; });
  }
  function addEvent(text, time_s, color) {
    localEvents.unshift({time_s, text, color});
    refreshEvents();
    redraw();
  }
  async function mark(text, at) {
    if (!text) return;
    const source = epoch;
    let when = finite(at) ? at : undefined;
    try {
      const marker = await rec("mark", {text, time_s:when});
      when = marker?.time_s ?? when;
    } catch (err) {
      if (source === epoch) fail("标记只保留在当前视图 · " + err);
    }
    if (source === epoch) addEvent(text, when ?? maxTime(), "#e5a03c");
  }
  function overlay() {
    const traces = reference?.trace ? [reference.trace] : [];
    const data = latestTrigger ? [...markers, latestTrigger] : markers;
    if (markerCursor != null) return {traces, markers: [...data, {time_s: markerCursor, label: "回放", color: "#429afa"}]};
    return {traces, markers: data};
  }
  function focusRegion(start, end) {
    if (end > start) return setRange(start, end);
    throw new Error("当前时间范围没有可显示的数据");
  }
  function update(vp) {
    if (!vp) return;
    view = vp;
    if (!panel.hidden && (tab === "trigger" || tab === "measure" || tab === "history")) {
      updateChannels();
      if (tab === "measure") hintRange();
      if (tab === "history" && !replayTimer && performance.now() >= nextPosition) updatePosition();
    }
    if (vp.bookmark_count && vp.bookmark_count !== bookmarkCount) readEvents(vp.bookmark_count);
    if (replayTime != null && replayTime < minTime()) pause();
  }
  function status(value, syncInputs = false) {
    if (!value) return;
    recorder = value;
    if (!active("record") && !syncInputs) return;
    if (syncInputs) {
      ui.enabled.checked = value.enabled;
      ui.limit.value = value.limit_mb;
      ui.hz.value = value.fixed_hz;
    }
    ui.directory.textContent = value.dir;
    ui.recordState.textContent = value.error ? "异常" : !value.enabled ? "未开启"
      : value.active_id && view?.is_streaming ? "写入中" : "等待数据";
    ui.usage.textContent = size(value.used_bytes);
    ui.quota.textContent = "配额 " + size(value.limit_mb * 1048576);
    ui.quotaBar.value = Math.min(1, value.used_bytes / Math.max(value.limit_mb * 1048576, 1));
    ui.recordError.textContent = [value.error, value.dropped_frames ? `未录制 ${value.dropped_frames} 帧` : ""].filter(Boolean).join(" · ");
  }
  function close() {
    pause();
    panel.hidden = true;
    tab = "";
  }
  async function open(name) {
    const next = panel.querySelector(`section[data-page="${name}"]`);
    if (!next) return;
    tab = name;
    panel.hidden = false;
    ui.info.hidden = true;
    panel.querySelector(".sl-body").scrollTop = 0;
    for (const el of panel.querySelectorAll("section")) el.hidden = el !== next;
    for (const el of panel.querySelectorAll("nav button")) el.setAttribute("aria-pressed", String(el.dataset.tab === name));
    channelShape = "";
    updateChannels();
    if (tab === "measure") hintRange();
    if (tab === "events") { refreshEvents(); readEvents(view?.bookmark_count || 0); }
    if (tab === "record") status(await rec("status"), true);
    if (tab === "history") {
      if (ui.measureKey.value.startsWith("CH")) ui.compareKey.value = ui.measureKey.value;
      updatePosition();
      await list();
    }
  }
  function toggle(name = "measure") {
    if (active(name)) close();
    else open(name).catch(fail);
  }
  function reset() {
    ++epoch;
    disarm();
    pause();
    markerCursor = replayTime = latestTrigger = undefined;
    ++requestVersion;
    reference = null;
    ui.reference.textContent = "固定后，虚线将叠加在原通道上。";
    ui.shift.value = "0";
    ui.triggerStatus.textContent = "实时采集时从最新帧开始等待。离线时从视图左边界开始搜索。";
    localEvents = []; deviceEvents = []; markers = [];
    bookmarkCount = -1; loadedName = ""; view = recorder = null; channelShape = "";
    refreshEvents();
    updatePosition();
    clearMeasure();
  }
  // Poll the native edge detector on original samples, independent of rendering and decimation.
  function preview() {
    const ratio = Math.min(100, Math.max(0, +ui.pre.value || 0));
    const span = +ui.duration.value;
    ui.durationHint.textContent = `前 ${number(span * ratio / 100)} · 后 ${number(span * (100-ratio) / 100)} ms`;
    ui.preBar.style.width = `${ratio}%`;
  }
  function disarm(text = "未触发") {
    if (triggers) {
      clearTimeout(triggers.timer);
      ui.triggerStatus.textContent = text;
    }
    triggers = null;
    button("arm").disabled = false;
    button("repeat").disabled = false;
    button("disarm").disabled = true;
    panel.querySelector('[data-tab="trigger"]').classList.remove("sl-armed");
  }
  async function poll(t) {
    try {
      if (triggers !== t) return;
      if (t.live && !view?.is_streaming) {
        disarm("采集已停止，已取消触发。");
        return;
      }
      if (t.live && !view.buffered_frames && !recorder?.buffered_frames) {
        t.timer = setTimeout(() => poll(t), 80);
        return;
      }
      const hit = !finite(t.at) ? await rec("edge", {
        key:t.key, t_min:t.after, threshold:t.threshold, direction:t.direction
      }) : await rec("status");
      if (triggers !== t) return;
      const latest = hit.full_t_max ?? maxTime();
      if (finite(hit.time_s)) t.at = hit.time_s;
      if (!finite(t.at)) {
        if (!t.live) { disarm("从视图起点到记录末尾没有符合条件的采样点。"); return; }
        t.after = latest;
      } else {
        const region = captureWindow(t.at, t.span, t.pre, hit.full_t_min ?? minTime(), latest, t.live);
        if (!region.waiting) {
          const title = `${t.key} ${t.label} ${number(t.threshold)} · ${ms(t.at)}`;
          if (!(region.hi > region.lo)) throw new Error("触发窗口已超出数据范围");
          const message = `已触发 · ${title}${region.clipped ? " · 可用窗口不足，已截至边界" : ""}`;
          if (t.repeat) {
            latestTrigger = {time_s: t.at, label:title, color:"#f79e44"};
            ui.triggerStatus.textContent = `${message} · 第 ${++t.count} 次`;
            // A held level counts once. Subsequent windows need a fresh crossing.
            if (t.direction === "above") t.direction = "rising";
            if (t.direction === "below") t.direction = "falling";
            t.after = latest;
            t.at = null;
            await focusRegion(region.lo, region.hi);
            if (triggers !== t) return;
            t.timer = setTimeout(() => poll(t), 80);
            return;
          }
          addEvent(title, t.at, "#f79e44");
          disarm(message);
          const saving = t.save && invoke("cut_slice_cmd", {t1:region.lo,t2:region.hi,name:title});
          rec("mark", {text:title, time_s:t.at}).catch(fail);
          const plot = focusRegion(region.lo, region.hi);
          const [slice] = await Promise.all([saving,plot]);
          if (t.epoch !== epoch || triggers) return;
          const result = message + (slice ? ` · 已保存 ${slice.sample_count} 点` : "");
          ui.triggerStatus.textContent = result;
          notify(result);
          return;
        }
        ui.triggerStatus.textContent = `命中 ${ms(t.at)} · 等待触发后样本`;
      }
      if (t.live && view && !view.is_streaming) {
        disarm("数据源已停止，未获得完整窗口。");
        return;
      }
      t.timer = setTimeout(() => poll(t), 80);
    } catch (e) {
      if (triggers === t) disarm(String(e));
      if (t.epoch === epoch && !triggers) fail(e);
    }
  }
  async function arm(repeat = false) {
    const live = !!view?.is_streaming;
    if (!live) bounds(view);
    if (repeat && !live) throw new Error("连续触发需要实时数据源");
    const t = {
      epoch, live, repeat, count:0, after:live ? recorder?.full_t_max ?? maxTime() : Math.max(view.view_t_min, minTime()) - 1e-9,
      key:channel(ui.triggerKey), direction:ui.edge.value, label:ui.edge.selectedOptions[0].text,
      threshold:numeric(ui.threshold), span:numeric(ui.duration)/1000,
      pre:numeric(ui.pre), save:ui.saveTrigger.checked
    };
    pause();
    disarm();
    latestTrigger = markerCursor = undefined;
    triggers = t;
    button("arm").disabled = true;
    button("repeat").disabled = true;
    button("disarm").disabled = false;
    panel.querySelector('[data-tab="trigger"]').classList.add("sl-armed");
    ui.triggerStatus.textContent = `${live ? "等待" : "搜索"} ${t.key} ${t.label} ${number(t.threshold)}`;
    try {
      if (live) {
        const state = await rec("status");
        // Empty stores report a synthetic X range for rendering only.
        t.after = state.full_t_max ?? -1e-9;
      }
      if (triggers === t) await poll(t);
    } catch (e) {
      if (triggers === t) disarm(String(e));
      throw e;
    }
  }
  preview();
  ui.pre.oninput = ui.duration.oninput = preview;

  function hintRange() {
    try { const [a,b] = selection(); ui.selection.textContent = `${ms(a)} – ${ms(b)}`; }
    catch { ui.selection.textContent = "—"; }
  }
  function clearMeasure() {
    measureVersion++;
    ui.stats.textContent = "";
    ui.spectrum.hidden = true;
    hintRange();
  }
  function drawFFT(data) {
    const {freqs, amps, sample_rate_hz, peaks, n_samples} = data;
    const fmax = freqs.at(-1);
    if (!freqs.length || !fmax) return;
    ui.spectrum.hidden = false;
    ui.fftTitle.textContent = `Hann · ${n_samples} 点`;
    ui.bins.textContent = `采样率 ${number(sample_rate_hz)} Hz · 分辨率 ${number(sample_rate_hz / n_samples)} Hz`;
    ui.peaks.innerHTML = peaks.slice(0,3).map((p,i) =>
      `<div class="sl-row"><small>峰值 ${i+1}</small><span>${number(p.freq_hz)} Hz</span><b>${number(p.amplitude)}</b></div>`).join("");
    const c = ui.fft.getContext("2d");
    const styles = getComputedStyle(panel);
    const ink = styles.getPropertyValue("--text-secondary");
    const grid = styles.getPropertyValue("--border");
    const blue = styles.getPropertyValue("--accent");
    const top = Math.max(...amps) || 1;
    c.clearRect(0,0,660,280);
    c.font = "20px Consolas,monospace";
    c.lineWidth = 1.5;
    c.strokeStyle = grid;
    c.fillStyle = ink;
    c.textAlign = "right";
    for (let i=0; i<=4; i++) {
      const y = 230 - i*50;
      c.beginPath(); c.moveTo(112,y); c.lineTo(630,y); c.stroke();
      c.fillText(number(top*i/4),100,y+7,94);
    }
    for (let i=0; i<=4; i++) {
      const x = 112 + i*129;
      c.beginPath(); c.moveTo(x,30); c.lineTo(x,230); c.stroke();
      c.fillText(number(fmax*i/4) + (i === 4 ? "Hz" : ""),x + 18,262,119);
    }
    c.strokeStyle = blue;
    c.beginPath();
    for (let i=0;i<freqs.length;i++) {
      const x = 112 + freqs[i]/fmax*516;
      c.moveTo(x,230);
      c.lineTo(x,230 - 200*amps[i]/top);
    }
    c.stroke();
  }
  async function measure() {
    if (measuring) return;
    const key = channel(ui.measureKey);
    const [a,b] = selection();
    const version = ++measureVersion;
    measuring = true;
    try {
      const result = await rec("stats", {key,t_min:a,t_max:b});
      if (version !== measureVersion) return;
      const stat = result.stats[0];
      if (!stat) throw new Error("通道在这个时间范围没有数据");
      ui.stats.innerHTML = `<h4>${esc(stat.label || key)}<span>${result.sample_count} 点</span></h4>
        <div class="sl-metrics">${[["最小",stat.min],["最大",stat.max],["峰峰值",stat.p2p],["均值",stat.mean],["有效值",stat.rms],["标准差",stat.std_dev]]
        .map(([l,v])=>`<div><small>${l}</small><strong>${number(v)}</strong></div>`).join("")}</div>
        <small>${ms(result.t_start)} – ${ms(result.t_end)}${result.sample_count < 8 ? " · FFT 至少需要 8 点" : result.sample_count > 65536 ? " · FFT 取前 65536 点" : ""}</small>`;
      ui.spectrum.hidden = true;
      if (result.sample_count >= 8) {
        const data = await invoke("compute_stats_and_fft", {fftChannel:key,t1:a,t2:b});
        if (version === measureVersion) drawFFT(data.fft);
      }
    } finally { measuring = false; }
  }
  async function pickFile(name, format) {
    const basename = name.replace(/[<>:"/\\|?*\x00-\x1F]/g, "_").slice(0,90) || "FluxScope";
    return invoke("pick_file_dialog", {mode:"save",filterType:format,defaultName:`${basename}.${format}`});
  }
  async function rangeCsv() {
    const [t1,t2] = selection();
    const token = epoch;
    const path = await pickFile(`选区_${ms(t1)}_${ms(t2)}`, "csv");
    if (!path || token !== epoch) return;
    const saved = await invoke("export_cursor_csv_cmd", {path,t1,t2});
    notify(`已导出 ${saved.samples} 点 · ${path}`);
  }
  function referenceShift(value) {
    if (!reference) return;
    const {source, label} = reference;
    const plot = view?.traces?.find(t => t.key === source.key)?.plot_id;
    const shifted = alignReference(source, value, label, plot);
    reference.trace = shifted;
    ui.reference.textContent = `${shifted.label} · ${ms(shifted.t[0])} – ${ms(shifted.t.at(-1))}`;
    ui.shift.value = +(value*1000).toFixed(6);
    redraw();
  }
  function setReference(source, label, alignTo) {
    if (!source || !source.t?.length) throw new Error("未找到同名通道");
    reference = {source, label};
    referenceShift(alignTo - source.t[0]);
  }
  function unpin() {
    ++requestVersion;
    reference = null;
    ui.reference.textContent = "参考已移除";
    ui.shift.value = "0";
    redraw();
  }
  async function pin() {
    const key = channel(ui.measureKey);
    const [tMin,tMax] = selection();
    const token = ++requestVersion;
    const snapshot = await invoke("get_viewport", {pixelWidth:2200,tMin,tMax,includeAll:true});
    if (token !== requestVersion) return;
    const source = snapshot.traces.find(t => t.key === key);
    if (!source?.t?.length) throw new Error("该通道暂无数据");
    setReference(source, loadedName || "当前选区", source.t[0]);
    notify("参考已固定 · 虚线显示当前选区的保峰快照");
  }
  function template() {
    const k = ui.measureKey.value || "CH0";
    const choice = {err:"CH0 - CH1",lpf:`lpf(${k}, 0.15)`,avg:`movavg(${k}, 10)`,rms:`rms_win(${k}, 20)`,hypot:"hypot(CH0, CH1)"};
    if (choice[ui.template.value]) {
      ui.expr.value = choice[ui.template.value];
      ui.mathName.value = ui.template.selectedOptions[0].text.split(" · ")[0];
    }
  }
  async function math() {
    const profile = getProfile();
    if (!profile) throw new Error("未加载通道配置");
    const ch = profile.channels.find(c => `CH${c.index}` === ui.measureKey.value);
    const entry = formula(profile,ch,ui.expr.value,ui.mathName.value,ui.mathUnit.value);
    profile.math_channels.push(entry);
    await onPersist();
    channelShape = "";
    updateChannels();
    if (view?.math_errors?.[entry.id]) throw new Error(view.math_errors[entry.id]);
    notify(`已添加 ${entry.id} · ${entry.name}`);
  }
  ui.template.onchange = template;
  ui.measureKey.onchange = () => {clearMeasure(); template();};
  ui.measureRange.onchange = clearMeasure;
  function periodicMeasure() {
    if (ui.autoMeasure.checked && active("measure") && view?.buffered_frames) {
      measure().catch(e => {ui.autoMeasure.checked = false; fail(e);});
    }
  }
  ui.autoMeasure.onchange = periodicMeasure;
  setInterval(periodicMeasure, 1000);

  function current() {
    const item = records.find(r => r.id === selectedId);
    if (!item) throw new Error("请先选择实验记录");
    return item;
  }
  function edit(id) {
    selectedId = id;
    ui.editor.hidden = !id;
    if (!id) return;
    const r = current();
    ui.name.value = r.name;
    ui.note.value = r.note;
    ui.compareLabel.textContent = "按相同 CH 编号叠加参考虚线。切组后请核对各通道的含义和单位。";
    for (const el of ui.records.children) el.setAttribute("aria-pressed", String(el.dataset.id === id));
  }
  function filter() {
    const filtered = subset(records,ui.filter.value);
    ui.count.textContent = `${filtered.length} / ${records.length} 段`;
    ui.records.innerHTML = filtered.map(r =>
      `<button data-do="edit" data-id="${esc(r.id)}" aria-pressed="${selectedId === r.id}">
        <div><b>${esc(r.name || r.source || "未命名实验")}</b><time>${new Date(r.started_ms).toLocaleString("zh-CN",{hour12:false})}</time></div>
        <small>${r.temporary ? "仅内存 · " : r.id === recorder?.active_id && view?.is_streaming ? "● 录制中 · " : ""}${esc(r.group)} · ${r.channels} 路 · ${ms(r.t_max-r.t_min)} · ${size(r.bytes)}</small>
      </button>`).join("") || "<p>未找到实验记录</p>";
    if (!filtered.some(r => r.id === selectedId)) edit(filtered[0]?.id);
  }
  async function list() {
    const version = ++listVersion;
    const data = await rec("list");
    if (version !== listVersion) return;
    status(data);
    records = data.records || [];
    records.sort((a,b) => b.started_ms - a.started_ms);
    filter();
  }
  async function note() {
    const item = current();
    const patch = {id:item.id,note:ui.note.value.trim(), name:ui.name.value.trim()};
    await rec("note", patch);
    Object.assign(item,patch);
    filter();
    notify("实验备注已保存");
  }
  function ask(message,title="确认切换数据源",accept="继续") {
    return new Promise(resolve => {
      const dialog = document.createElement("dialog");
      dialog.className = "scope-lab-confirm";
      dialog.innerHTML = `<form method="dialog"><strong>${esc(title)}</strong><p>${esc(message)}</p>
        <div><button value="cancel" autofocus>取消</button><button value="ok">${esc(accept)}</button></div></form>`;
      document.body.append(dialog);
      dialog.addEventListener("close", () => {
        resolve(dialog.returnValue === "ok");
        dialog.remove();
      });
      dialog.showModal();
    });
  }
  async function load(binary = false) {
    const path = binary ? await invoke("pick_file_dialog", {mode:"open", filterType:"bin"}) : null;
    if (binary && !path) return;
    const r = binary ? {name:path.split(/[\\/]/).pop()} : current();
    if (view?.buffered_frames || view?.is_streaming) {
      const msg = view.is_streaming ? "将断开当前采集连接。请先确认设备处于允许断开通信的状态。" : "";
      if (!await ask(`${msg}打开「${r.name}」将替换内存波形、标记和通道配置。尚未保存的数据请先导出。`)) return;
    }
    pause();
    disarm();
    await options.beforeLoad?.();
    const result = binary ? await rec("import",{path}) : await rec("load",{id:r.id});
    reset();
    await onLoad(result);
    channelShape = "";
    updateChannels();
    loadedName = r.name;
    localEvents = result.markers || [];
    refreshEvents();
    replayTime = result.t_min;
    updatePosition();
    redraw();
    notify(`已打开 ${r.name} · ${result.frames} 帧`);
  }
  async function exportFile(format) {
    const {name,id} = current();
    const path = await pickFile(name,format);
    if (!path) return;
    await rec("export", {id, path, format});
    notify(`已导出 ${path}`);
  }
  async function compare() {
    bounds(view);
    const key = channel(ui.compareKey);
    const item = current();
    if (!key.startsWith("CH") || +key.slice(2) >= item.channels) throw new Error("所选记录中没有该原始采样通道");
    const token = ++requestVersion;
    const data = await rec("compare", {id:item.id,pixel_width:1800});
    if (requestVersion !== token) return;
    const trace = data.traces.find(t => t.key === key);
    setReference(trace,item.name,view.view_t_min);
    ui.compareLabel.textContent = `${trace.label} · 参考快照已与当前视图左侧对齐，切至测量页可微调。`;
    notify(`已添加 ${key} 参考。请在图表中显示 ${key} 查看虚线`);
  }
  async function configure() {
    const settings = {enabled:ui.enabled.checked,limit_mb:numeric(ui.limit),fixed_hz:numeric(ui.hz)};
    status(await rec("configure",settings),true);
    notify("记录设置已保存");
  }
  async function segment() {
    if (!view?.is_streaming || view.source_label?.startsWith("CSV")) throw new Error("分段记录需要实时采集连接");
    const label = ui.segment.value.trim();
    if (!label) throw new Error("请输入新记录段的名称");
    if (view?.buffered_frames && !await ask("分段会归档当前数据并清空内存波形，之后用新名称继续采集。")) return;
    await rec("segment", {label});
    reset();
    ui.segment.value = "";
    notify("新记录段 · " + label);
    if (options.onSegment) await options.onSegment();
    else await options.refresh?.();
  }
  function updatePosition() {
    nextPosition = performance.now()+150;
    if (!view?.buffered_frames) {
      ui.seek.value = 0;
      ui.position.textContent = "—";
      ui.replayLabel.textContent = "打开记录后可逐帧查看或按倍速回放。";
      return;
    }
    const low = minTime(), high = maxTime();
    const pos = Math.min(high,Math.max(low,replayTime ?? low));
    ui.seek.value = Math.round(10000 * (pos-low) / Math.max(1e-12, high-low));
    ui.position.textContent = `${ms(pos)} / ${ms(high)}`;
    ui.replayLabel.textContent = loadedName ? `回放 · ${loadedName}` : "回放当前缓存 · 拖动进度条定位，左右按钮逐帧查看。";
  }
  function seekTo(when) {
    if (!view?.buffered_frames) throw new Error("先打开一段记录");
    disarm();
    markerCursor = replayTime = Math.max(minTime(),Math.min(maxTime(),when));
    const [a,b] = playbackWindow(replayTime,numeric(ui.span)/1000,minTime(),maxTime());
    updatePosition();
    return focusRegion(a,b);
  }
  function pause() {
    clearTimeout(replayTimer);
    replayTimer = null;
    button("play").textContent = "播放";
  }
  function play() {
    if (replayTimer != null) { pause(); return; }
    if (!view?.buffered_frames) throw new Error("先打开一段记录");
    disarm();
    if (replayTime == null || replayTime >= maxTime()) replayTime = minTime();
    button("play").textContent = "暂停";
    let last = performance.now();
    const tick = async () => {
      const now = performance.now();
      const run = replayTimer;
      try {
        await seekTo(replayTime + (now-last) * Number(ui.speed.value) / 1000);
        if (run !== replayTimer) return;
        if (replayTime >= maxTime()) { pause(); return; }
        last = now;
        replayTimer = setTimeout(tick, Math.max(8, 33-(performance.now()-now)));
      } catch (e) { if (run === replayTimer) { pause(); fail(e); } }
    };
    replayTimer = setTimeout(tick, 0);
  }
  async function step(delta) {
    pause();
    const source = epoch;
    const result = await rec("step", {time_s:replayTime ?? minTime(), delta});
    if (source === epoch) return seekTo(result.time_s);
  }
  ui.filter.oninput = filter;
  ui.seek.oninput = () => {
    pause();
    const pos = minTime() + (maxTime()-minTime())*Number(ui.seek.value)/10000;
    Promise.resolve().then(() => seekTo(pos)).catch(fail);
  };

  async function manualMark() {
    bounds(view);
    const text = ui.text.value.trim();
    if (!text) throw new Error("请输入标记内容");
    if (ui.at.value === "latest") {
      await mark(text);
      ui.text.value = "";
      return;
    }
    const at = {center:(view.view_t_min+view.view_t_max)/2,
      t1:getCursors()[0], t2:getCursors()[1]}[ui.at.value];
    if (!finite(at) || at < minTime() || at > Math.max(maxTime(),recorder?.full_t_max ?? maxTime())) {
      throw new Error("标记位置不在采样范围内");
    }
    await mark(text,at);
    ui.text.value = "";
  }
  async function focusEvent(el) {
    const hit = markers[Number(el.dataset.index)];
    if (!hit || !view) return;
    if (hit.time_s < minTime() || hit.time_s > maxTime()) throw new Error("请先从实验记录中打开对应时段");
    pause();
    disarm();
    markerCursor = latestTrigger = undefined;
    const span = Math.min(maxTime()-minTime(),Math.max(.0005,view.view_t_max - view.view_t_min));
    const start = Math.min(maxTime()-span,Math.max(minTime(),hit.time_s-span/2));
    return focusRegion(start,start+span);
  }
  const actions = {
    close, dock:()=>panel.classList.toggle("sl-left"), arm:()=>arm(), repeat:()=>arm(true), disarm:()=>disarm("已取消等待"),
    measure, math, pin, unpin, rangeCsv, align:()=>{
      if (!reference) throw new Error("请先固定参考波形");
      referenceShift(view.view_t_min - reference.source.t[0]);
    },
    mark:manualMark, event:focusEvent, edit:el=>edit(el.dataset.id), list, note, compare,
    load:()=>load(), import:()=>load(true), csv:()=>exportFile("csv"), bin:()=>exportFile("bin"),
    play, back:()=>step(-1), forward:()=>step(1), configure, segment
  };
  ui.shift.onchange = () => {
    try { referenceShift(numeric(ui.shift)/1000); } catch (e) { fail(e); }
  };
  panel.addEventListener("click", async event => {
    const el = event.target.closest("button");
    if (!el || el.disabled || el.getAttribute("aria-busy") === "true") return;
    el.setAttribute("aria-busy","true");
    try {
      if (el.dataset.tab) await open(el.dataset.tab);
      else await actions[el.dataset.do]?.(el);
    } catch (e) { fail(e); }
    finally { el.removeAttribute("aria-busy"); }
  });
  panel.addEventListener("keydown", e => {
    if (e.key === "Escape") close();
    e.stopPropagation();
  });
  document.addEventListener("keydown", e => {
    if (e.key === "Escape" && !panel.hidden && !document.querySelector(".scope-lab-confirm[open]")) close();
  });
  return {open, toggle, close, reset, status, mark, overlay, update, ask,
    pause() {
      pause();
      disarm();
      latestTrigger = markerCursor = undefined;
    }
  };
}

if (typeof module !== "undefined" && module.exports) module.exports = { ...scopeHelpers(), labMarkup, create };
if (typeof window !== "undefined") window.ScopeLab = { create };
})();

