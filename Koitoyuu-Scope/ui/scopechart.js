/* Shared interactive time plot. All data and callbacks use seconds. Labels use ms. */
(function () {
  "use strict";
  const Probe = typeof window !== "undefined" ? window.CurveProbe : require("./measurement.js");
  const finite = Number.isFinite;
  const clamp = (n, lo, hi) => Math.max(lo, Math.min(hi, n));
  const valid = (a, b) => finite(a) && finite(b) && a < b;
  const gain = tr => finite(tr.gain) ? tr.gain : 1;
  const label = tr => tr.label || tr.key;
  // Ink on paper needs a darker variant of bright scope colours. Keep profiles untouched.
  const paperColors=new Map();
  function color(tr) {
    const raw=tr.color||"#3b82f6";
    if(typeof document==="undefined" || document.documentElement.dataset.theme!=="light") return raw;
    if(!paperColors.has(raw)){
      let ink=raw;
      if(/^#[0-9a-f]{6}$/i.test(raw)){
        const rgb=raw.slice(1).match(/../g).map(v=>parseInt(v,16));
        const luminance=.213*rgb[0]+.715*rgb[1]+.072*rgb[2];
        if(luminance>123) ink="rgb("+rgb.map(v=>Math.round(v*123/luminance)).join(",")+")";
      }
      paperColors.set(raw,ink);
    }
    return paperColors.get(raw);
  }
  const group = (tr, mode) => mode === "shared" ? "*" : (tr.baseKey || tr.key);
  const span = bounds => bounds[1] - bounds[0];
  const lerp = (bounds, f) => bounds[0] + f * span(bounds);
  const frac = (bounds, t) => (t - bounds[0]) / span(bounds);
  const fmt = x => Probe.fmt(x);
  const ms = t => finite(t) ? String(+(1000 * t).toFixed(3)) + " ms" : "—";
  const mono = '11px "Cascadia Mono", Consolas, "Microsoft YaHei UI", monospace';

  function zoom(bounds, ratio, factor) {
    const origin = lerp(bounds, ratio);
    return bounds.map(v => origin + (v - origin) * factor);
  }

  function constrain(bounds, full) {
    if (!valid(...full)) return bounds;
    const w = clamp(span(bounds), Math.min(span(full), 0.000001), span(full));
    const lo = clamp(bounds[0], full[0], full[1] - w);
    return [lo, lo + w];
  }

  function tickStep(range, count) {
    const raw = range / Math.max(1, count);
    if (!(raw > 0 && finite(raw))) return 1;
    const unit = Math.pow(10, Math.floor(Math.log10(raw)));
    return ([1, 2, 5].find(n => n * unit >= raw) || 10) * unit;
  }

  function ticks(bounds, count, fn) {
    const step = tickStep(span(bounds), count);
    const start = Math.ceil(bounds[0] / step - 1e-9);
    for (let k = 0; k < count + 2; k++) {
      const value = (start + k) * step;
      if (value > bounds[1] + step * 1e-9) break;
      fn(value, step);
    }
  }

  // The viewport includes one neighbour either side for clipping line segments.
  function lower(ts, t) {
    let a = 0, b = ts.length;
    while (a < b) {
      const mid = (a + b) >>> 1;
      if (ts[mid] < t) a = mid + 1;
      else b = mid;
    }
    return a;
  }

  function nearest(tr, time) {
    const ts = tr.t;
    if (!ts.length || !finite(time) || time < ts[0] || time > ts[ts.length - 1]) return NaN;
    const i = lower(ts, time);
    return tr.y[i > 0 && time - ts[i-1] < ts[i] - time ? i-1 : i];
  }

  function visibleExtent(tr, range, style) {
    const {t, y} = tr, g = gain(tr);
    let low = Infinity, high = -Infinity;
    const include = v => {
      if (finite(v)) { low = Math.min(low, v); high = Math.max(high, v); }
    };
    const first = lower(t, range[0]);
    let i = first;
    for (; i < t.length && t[i] <= range[1]; i++) include(g * y[i]);
    if (style !== "dots") {
      function edge(j, at) {
        if (j > 0 && j < t.length && t[j-1] < at && at < t[j]) {
          const f = style === "step" ? 0 : (at - t[j-1]) / (t[j] - t[j-1]);
          include(g * (y[j-1] * (1 - f) + y[j] * f));
        }
      }
      edge(first, range[0]);
      edge(i, range[1]);
    }
    return [low, high];
  }

  function fitExtent([lo, hi], zero) {
    if (!finite(lo) || !finite(hi)) return [-1, 1];
    if (zero) {
      const amplitude = Math.max(Math.abs(lo), Math.abs(hi)) * 1.0556 || 1;
      return [-amplitude, amplitude];
    }
    const pad = (hi - lo) / 18 || Math.abs(lo) * 0.05 || 1;
    return [lo - pad, hi + pad];
  }

  function autoBounds(traces, range, settings) {
    const values = new Map();
    for (const tr of traces) {
      if (tr.visible === false) continue;
      const key = group(tr, settings.mode);
      const [lo, hi] = visibleExtent(tr, range, settings.style);
      const prev = values.get(key) || [Infinity, -Infinity];
      values.set(key, [Math.min(prev[0], lo), Math.max(prev[1], hi)]);
    }
    for (const [key, pair] of values) values.set(key, fitExtent(pair, settings.zero));
    return values;
  }

  function palette() {
    const style = getComputedStyle(document.documentElement);
    const col = key => style.getPropertyValue("--" + key).trim();
    return {
      bg: col("bg-canvas"), major: col("bg-grid-major"), minor: col("bg-grid-minor"),
      line: col("border-strong"), text: col("text-secondary"), primary: col("text-primary"),
      t1: col("cursor-t1"), t2: col("cursor-t2"), cross: col("crosshair"),
      band: col("cursor-band"), accent: col("accent"), warn: col("warn")
    };
  }

  function line(ctx, x, y, x2, y2, stroke) {
    ctx.beginPath();
    ctx.strokeStyle = stroke;
    ctx.moveTo(x, y);
    ctx.lineTo(x2, y2);
    ctx.stroke();
  }

  function clip(ctx, x, y, w, h) {
    ctx.save();
    ctx.beginPath();
    ctx.rect(x, y, w, h);
    ctx.clip();
  }

  function drawTrace(ctx, tr, xr, yr, box, style) {
    const {x, y, w, h} = box, g = gain(tr);
    const sx = w / span(xr), sy = h / span(yr);
    const dots = style === "dots";
    const first = Math.max(0, lower(tr.t, xr[0]) - 1);
    const last = Math.min(tr.t.length, lower(tr.t, xr[1]) + 1);
    clip(ctx, x, y, w, h);
    ctx.strokeStyle = ctx.fillStyle = color(tr);
    ctx.lineWidth = clamp(tr.width || 1.5, 0.5, 8);
    ctx.lineJoin = "round";
    if (tr.dashed) ctx.setLineDash([5, 4]);
    ctx.beginPath();
    let prev = NaN;
    const size = Math.max(2, ctx.lineWidth + 0.8);
    for (let i = first; i < last; i++) {
      const px = x + (tr.t[i] - xr[0]) * sx;
      const py = y + (yr[1] - tr.y[i] * g) * sy;
      if (!finite(py) || !finite(px)) { prev = NaN; continue; }
      if (dots || last - first === 1) {
        ctx.fillRect(px - size / 2, py - size / 2, size, size);
      } else if (!finite(prev)) {
        ctx.moveTo(px, py);
      } else {
        if (style === "step") ctx.lineTo(px, prev);
        ctx.lineTo(px, py);
      }
      prev = py;
    }
    if (!dots) ctx.stroke();
    ctx.restore();
  }

  const controls = [
    ["live", "实时", "返回实时跟随（L）"],
    ["fit", "适应", "自适应（F）"],
    ["auto", "自动 Y", "切换自动量程 / 锁定纵轴"],
    ["sync", "同步 X", "同步多图时间轴"],
    ["box", "框选", "框选放大（B 或 Shift 拖动）"],
    ["cursor", "游标", "双游标测量（C）"],
    ["undo", "撤销缩放", "撤销视图变化（鼠标中键）"],
    ["redo", "重做缩放", "恢复上一次视图"],
    ["full", "全屏", "切换全屏（G，Esc 退出）"],
    ["menu", "更多", "图表设置（右键）"]
  ];
  const modes = {shared: "共享 Y 轴", independent: "独立 Y 轴", stacked: "分层排列"};
  const styles = {line: "折线", dots: "点状", step: "阶梯", persistence: "余辉"};
  const defaults = {mode: "shared", style: "line", sync: true, zero: false, autoY: true, nav: true, order: []};
  function button(text, tip) {
    const b = document.createElement("button");
    b.type = "button";
    b.textContent = text;
    b.title = tip || text;
    return b;
  }

  class ScopeChart {
    constructor(container, opts = {}) {
      this.host = container;
      this.opts = opts;
      this.settings = {...defaults, sync: opts.sync !== false, ...opts.settings};
      this.vp = {};
      this.range = [0, 1];
      this.full = [0, 1];
      this.axes = new Map();
      this.traces = [];
      this.chips = new Map();
      this.past = [];
      this.future = [];
      this.trails = [];
      this.t1 = 0;
      this.t2 = 1;
      this.inspect = null;
      this.root = document.createElement("section");
      this.root.className = "sc-chart";
      this.root.innerHTML =
        '<div class="sc-tools"><strong></strong><span class="sc-actions"></span></div>' +
        '<div class="sc-info"><div class="sc-legend"></div></div>' +
        '<div class="sc-plot"><canvas class="sc-base"></canvas><canvas class="sc-overlay" tabindex="0"></canvas><div class="sc-delta mono" hidden></div></div>';
      this.root.querySelector("strong").textContent = opts.title || "";
      this.canvas = this.root.querySelector(".sc-base");
      this.overlay = this.root.querySelector(".sc-overlay");
      this.overlay.setAttribute("aria-label", (opts.title || "示波") + "，拖动平移，滚轮缩放，左键双击吸附最近点，F 自适应，Ctrl + 左键双击空白清除，右键设置，按 ? 查看快捷键");
      this.legend = this.root.querySelector(".sc-legend");
      this.legend.addEventListener("wheel",event=>{
        if (this.legend.scrollWidth <= this.legend.clientWidth || !event.deltaY) return;
        event.preventDefault();
        this.legend.scrollLeft += event.deltaY;
      },{passive:false});
      this.delta = this.root.querySelector(".sc-delta");
      if (opts.onChannels) {
        const b = this.channelButton = button("通道", "单独选择本图的采集通道");
        b.className = "sc-channels";
        b.onclick = () => opts.onChannels();
        this.root.querySelector(".sc-actions").before(b);
      }
      this.buttons = {};
      for (const [key, name, hint] of controls) {
        const b = this.buttons[key] = button(name, hint);
        b.dataset.action = key;
        b.onclick = () => this.action(key);
        if (key === "full") b.innerHTML = '<svg class="svg-ic"><use href="#ic-maximize"/></svg>';
        if (key === "menu") b.textContent = "•••";
        b.setAttribute("aria-label", name);
        this.root.querySelector(".sc-actions").append(b);
      }
      this.bind();
      container.append(this.root);
      this.resize = new ResizeObserver(() => this.scheduleRender());
      this.resize.observe(this.canvas.parentElement);
      this.theme = new MutationObserver(() => { this.colors = null; this.scheduleRender(); });
      this.theme.observe(document.documentElement, {attributes: true, attributeFilter: ["data-theme", "class"]});
      this.scheduleRender();
    }

    destroy() {
      this.cancelProbe?.();
      this.dead = true;
      this.samples = null;
      this.closeMenu();
      this.resize.disconnect();
      this.theme.disconnect();
      if (this.frame) cancelAnimationFrame(this.frame);
      document.removeEventListener("keydown", this.escape, true);
      this.root.remove();
      this.vp = {};
      this.trails = [];
      this.traces = [];
    }

    getSettings() {
      const settings = {...this.settings, order: [...(this.settings.order || [])]};
      settings.axes = settings.autoY ? null : {...settings.axes, ...Object.fromEntries(this.axes)};
      if (!settings.autoY && this.axes.has("*")) [settings.yMin, settings.yMax] = this.axes.get("*");
      return settings;
    }
    getPixelWidth() { return Math.max(100, this.canvas.clientWidth - 72); }

    setSettings(patch) {
      const old = this.settings;
      this.settings = {...old, ...patch};
      if (old.mode !== this.settings.mode || old.zero !== this.settings.zero) {
        this.settings.autoY = patch.autoY ?? true;
        this.settings.axes = null;
        this.axes.clear();
      }
      if ("yMin" in patch || "yMax" in patch || "axes" in patch) {
        this.axes.clear();
        this.settings.axes = patch.axes || null;
      }
      if (old.style !== this.settings.style) this.trails = [];
      if (patch.order) this.sort();
      this.scheduleRender();
    }
    change(patch) {
      this.setSettings(patch);
      this.opts.onSettings?.(this.getSettings());
    }

    setData(vp) {
      const old = this.vp;
      if (this.settings.style === "persistence" && vp.follow && old.traces && old.data_seq !== vp.data_seq) {
        this.trails.unshift({traces: old.traces, range: this.range});
        this.trails.length = Math.min(4, this.trails.length);
      } else if (!vp.follow || this.settings.style !== "persistence") this.trails = [];
      this.vp = vp;
      this.traces = (vp.traces || []).slice();
      this.sort();
      const lo = vp.full_t_min ?? vp.t_min, hi = vp.full_t_max ?? vp.t_max;
      if (valid(lo, hi)) this.full = [lo, hi];
      else if (valid(vp.view_t_min, vp.view_t_max)) this.full = [vp.view_t_min, vp.view_t_max];
      if (!this.drag && valid(vp.view_t_min, vp.view_t_max)) {
        this.range = [vp.view_t_min, vp.view_t_max];
        this.follow = !!vp.follow;
      }
      if (!this.traces.length || (old.full_t_max > vp.full_t_max && vp.full_t_min <= old.full_t_min)) {
        this.pins = [];
        this.past = []; this.future = []; this.trails = [];
        this.samples = null;
        this.inspect = this.readout = null;
      }
      if (!this.drag && vp.cursor_enabled !== undefined) {
        this.setCursors(vp.cursor_enabled, vp.cursor_t1, vp.cursor_t2);
      }
      this.scheduleRender();
    }

    sort() {
      const order = this.settings.order || [];
      if (order.length) {
        const ranks = new Map(order.map((key, i) => [key, i]));
        this.traces.sort((a, b) => (ranks.get(a.key) ?? Infinity) - (ranks.get(b.key) ?? Infinity));
      }
    }

    setRange(lo, hi) {
      if (valid(lo, hi)) {
        this.range = [lo, hi];
        this.follow = false;
        this.scheduleRender();
      }
    }

    setInspect(time) {
      if (time !== this.inspect) this.readout = null;
      this.inspect = time;
      this.scheduleRender(false);
    }

    setReadout(values) {
      this.readout = values;
      this.scheduleRender(false);
    }

    setCursors(enabled, t1, t2) {
      this.cursors = !!enabled;
      if (finite(t1)) this.t1 = t1;
      if (finite(t2)) this.t2 = t2;
      this.sampleCursors();
      this.scheduleRender(false);
    }

    cursorsChanged(commit) {
      if (commit) this.sampleCursors();
      this.opts.onCursors?.(this.t1, this.t2, this.cursors, commit, this.pins || []);
      this.scheduleRender(false);
    }

    // Query original samples once per cursor position. A delayed IPC response must
    // never overwrite a later drag, or a new capture with the same timestamps.
    sampleCursors() {
      const {t1,t2,full,opts} = this;
      if (!this.cursors || !opts.readAt || this.dead || !this.traces.length ||
          Math.min(t1,t2) < full[0] || Math.max(t1,t2) > full[1]) {
        this.samples = null;
        return;
      }
      if (this.samples?.t1 === t1 && this.samples.t2 === t2) return this.samples.ready;
      const sample = this.samples = {t1,t2};
      const read = async t => opts.readAt(t);
      sample.ready = Promise.all([read(t1), read(t2)]).then(values => {
        if (this.samples !== sample || this.dead) return;
        sample.values = values;
        this.scheduleRender(false);
      }).catch(() => { /* Standalone charts still have the nearest plotted points. */ });
      return sample.ready;
    }

    cursorValues(tr) {
      const {t1,t2,samples} = this;
      const raw = samples?.t1 === t1 && samples.t2 === t2 ? samples.values : null;
      return [raw?.[0]?.[tr.key] ?? nearest(tr,t1), raw?.[1]?.[tr.key] ?? nearest(tr,t2)];
    }

    snapshot() {
      return {range: this.range, axes: new Map(this.axes), autoY: this.settings.autoY, mode: this.settings.mode};
    }

    remember(wheel = false) {
      const now = performance.now();
      if (!wheel || !this.lastWheel || now - this.lastWheel > 220) {
        this.past.push(this.snapshot());
        if (this.past.length > 60) this.past.shift();
        this.future = [];
      }
      this.lastWheel = wheel ? now : 0;
    }

    undo(redo = false) {
      const source = redo ? this.future : this.past;
      if (!source.length) return;
      (redo ? this.past : this.future).push(this.snapshot());
      const state = source.pop();
      this.lastWheel = 0;
      this.setSettings({mode: state.mode, autoY: state.autoY});
      this.axes = state.axes;
      this.opts.onSettings?.(this.getSettings());
      this.move(state.range, "undo");
    }

    move(range, reason, commit = true) {
      this.range = constrain(range, this.full);
      this.follow = false;
      this.opts.onRange?.(...this.range, reason, this, commit);
      this.scheduleRender();
    }

    fit(notify = true) {
      if (notify) this.remember();
      this.axes.clear();
      this.range = this.full;
      this.follow = false;
      this.change({autoY: true});
      if (notify) this.opts.onRange?.(null, null, "fit", this, true);
    }

    live() {
      this.follow = true;
      this.opts.onRange?.(null, null, "live", this, true);
      this.scheduleRender();
    }

    scheduleRender(base = true) {
      this.dirty ||= base;
      if (this.frame || this.dead) return;
      this.frame = requestAnimationFrame(() => {
        this.frame = 0;
        this.render();
      });
    }

    render() {
      const w = this.canvas.clientWidth, h = this.canvas.clientHeight;
      if (w < 50 || h < 28 || this.dead) return;
      const dpr = window.devicePixelRatio || 1;
      this.colors ||= palette();
      const getCtx = (canvas, alpha) => {
        if (canvas.width !== Math.round(w*dpr) || canvas.height !== Math.round(h*dpr)) {
          canvas.width = Math.round(w*dpr);
          canvas.height = Math.round(h*dpr);
          this.dirty = true;
        }
        const ctx = canvas.getContext("2d", {alpha});
        ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
        ctx.font = mono;
        ctx.textBaseline = "middle";
        return ctx;
      };
      const ctx = getCtx(this.canvas, false), overlay = getCtx(this.overlay, true);
      if (this.dirty) {
        const nav = this.settings.nav && h >= 116 ? Math.min(40, Math.floor(h * 0.17)) : 0;
        const left = w < 320 ? 56 : w < 540 ? 90 : 122;
        const top = h < 90 ? 5 : 10;
        this.box = {x: left, y: top, w: Math.max(2, w-left-12), h: Math.max(2, h-top-22-nav), nav};
        this.prepareAxes();
        this.paint(ctx, w, h);
        this.dirty = false;
      }
      overlay.clearRect(0, 0, w, h);
      this.paintOverlay(overlay);
      this.refreshControls();
      this.refreshLegend();
    }

    prepareAxes() {
      const now = performance.now();
      const shrink = 1 - Math.exp(-Math.min(0.1, (now - this.lastPaint) / 1000) * 4);
      const next = autoBounds(this.traces, this.range, this.settings);
      const smooth = this.follow && this.lastPaint && !this.drag && this.signature === [...next.keys()].join("|");
      for (const [key, limits] of next) {
        let prev = this.axes.get(key);
        if (!prev && !this.settings.autoY) {
          const {axes, yMin, yMax} = this.settings;
          if (Array.isArray(axes?.[key]) && valid(...axes[key])) prev = axes[key];
          else if (valid(yMin, yMax)) prev = [yMin, yMax];
        }
        if (!prev) continue;
        if (!this.settings.autoY) next.set(key, prev);
        else if (smooth) {
          limits[0] = Math.min(limits[0], prev[0] + (limits[0] - prev[0]) * shrink);
          limits[1] = Math.max(limits[1], prev[1] + (limits[1] - prev[1]) * shrink);
        }
      }
      // A temporarily hidden channel drops out of the layout, but must retain
      // its locked scale when the user shows it again.
      if (!this.settings.autoY) {
        this.settings.axes ||= {};
        for (const [key, pair] of next) this.settings.axes[key] = pair;
      }
      this.axes = next;
      this.lastPaint = now;
      this.signature = [...next.keys()].join("|");
      this.lanes = new Map();
      let ix = 0;
      for (const key of next.keys()) {
        const b = {...this.box};
        if (this.settings.mode === "stacked") {
          b.h /= this.axes.size;
          b.y += ix++ * b.h;
        }
        this.lanes.set(key, b);
      }
    }

    paint(ctx, w, h, exporting = false) {
      const {x, y, w: width, h: height, nav} = this.box;
      const bottom = y + height, c = this.colors;
      ctx.fillStyle = c.bg;
      ctx.fillRect(0, 0, w, h);
      const xr = this.range;
      const pixels = t => x + frac(xr, t) * width;
      const timeLabel = Math.max(ms(xr[0]).length, ms(xr[1]).length) * 7 + 14;
      const budget = Math.max(1, Math.floor(width / timeLabel));
      ctx.textAlign = "center";
      ticks([xr[0]*1000, xr[1]*1000], budget, (v, step) => {
        const tx = Math.round(pixels(v/1000)) + .5;
        line(ctx, tx, y, tx, bottom, c.major);
        ctx.fillStyle = c.text;
        const s = String(+v.toFixed(Math.max(0, Math.min(7, -Math.floor(Math.log10(step)))))) + " ms";
        const pad = ctx.measureText(s).width/2 + 3;
        ctx.fillText(s, clamp(tx, pad, w-pad), bottom + 12);
      });
      if (budget <= 1) {
        ctx.fillStyle = c.bg;
        ctx.fillRect(0, bottom + 1, w, 20);
        ctx.fillStyle = c.text;
        ctx.fillText(ms(xr[0]) + " – " + ms(xr[1]), w/2, bottom + 12, w-4);
      }
      const mode = this.settings.mode;
      const active = this.traces.filter(tr => tr.visible !== false);
      const focus = active.find(tr => tr.key === this.focusKey) || active[0];
      for (const [key, yr] of this.axes) {
        if (mode === "independent" && key !== group(focus, mode)) continue;
        const b = this.lanes.get(key);
        const tr = active.find(t => group(t, mode) === key);
        ctx.textAlign = "right";
        if (b.h >= 35) {
          ticks(yr, Math.floor(b.h / 30), v => {
            const ty = Math.round(b.y + (1 - frac(yr, v)) * b.h) + .5;
            line(ctx, x, ty, x + width, ty, v === 0 ? c.line : c.major);
            if (ty < 5 || (mode === "stacked" && (ty < b.y + 5 || ty > b.y + b.h - 5))) return;
            ctx.fillStyle = mode === "shared" ? c.text : color(tr);
            const ticksWidth=x>=120?40:x>=90?31:0;
            if(ticksWidth || !active.some(t=>t.t.length))
              ctx.fillText(fmt(v),ticksWidth || x-7,ty,ticksWidth || x-9);
          });
        } else {
          ctx.fillStyle = color(tr);
          ctx.fillText(tr.key, x-6, b.y+b.h/2, x-7);
        }
        if (mode === "stacked") line(ctx, x, b.y, x + width, b.y, c.line);
      }
      line(ctx, x-.5, y, x-.5, bottom, c.line);
      line(ctx, x, bottom+.5, x+width, bottom+.5, c.line);
      if (this.settings.style === "persistence") {
        ctx.save();
        this.trails.forEach((past, i) => {
          ctx.globalAlpha = .35/(i+1);
          for (const tr of past.traces) {
            const key = group(tr, mode);
            if (tr.visible !== false && active.some(t => t.key === tr.key) && this.axes.has(key))
              drawTrace(ctx, tr, past.range, this.axes.get(key), this.lanes.get(key), "line");
          }
        });
        ctx.restore();
      }
      for (const tr of active) {
        const key = group(tr, mode);
        drawTrace(ctx, tr, xr, this.axes.get(key), this.lanes.get(key), this.settings.style);
      }
      if (!active.some(tr => tr.t.length)) {
        ctx.textAlign = "center";
        ctx.fillStyle = c.text;
        ctx.fillText(this.traces.length && !active.length ? "右键选择通道 · 在关键遥测中恢复全局隐藏" : "等待数据", x+width/2, y+height/2, width);
      }
      if (this.vp.markers?.length) {
        ctx.textAlign = "left";
        let lastX = -Infinity;
        clip(ctx, x, y, width, height);
        const visibleMarkers = this.vp.markers
          .filter(m => finite(m.time_s) && m.time_s >= xr[0] && m.time_s <= xr[1])
          .sort((a,b) => a.time_s - b.time_s);
        for (const m of visibleMarkers) {
          const px = pixels(m.time_s), col = m.color || c.warn;
          if (px < lastX - 175) continue;
          ctx.setLineDash([3, 4]);
          line(ctx, px, y, px, bottom, col);
          if (px > lastX + 6) {
            const text = String(m.label || m.text || "标记");
            ctx.fillStyle = col;
            ctx.fillText(text, px+3, y+9, 175);
            lastX = px + Math.min(175, ctx.measureText(text).width);
          }
        }
        ctx.restore();
      }
      if (nav && !exporting) this.paintNav(ctx);
    }

    navBox() {
      const b = this.box;
      return {x:b.x, y:b.y+b.h+22, w:b.w, h:b.nav-3};
    }

    paintNav(ctx) {
      const box = this.navBox(), {x,y,w,h} = box, c = this.colors;
      ctx.textAlign = "right";
      ctx.fillStyle = c.text;
      ctx.fillText("概览", x-7, y+h/2);
      ctx.fillStyle = c.minor;
      ctx.fillRect(x, y, w, h);
      const data = this.vp.overview;
      const tr = data?.t?.length ? data : this.traces.find(t => t.visible !== false && t.t.length);
      if (tr) {
        const limits = fitExtent(visibleExtent(tr, this.full, "line"), false);
        drawTrace(ctx, {...tr, color: c.text, width:1}, this.full, limits, box, "line");
      }
      const start = x + clamp(frac(this.full, this.range[0]), 0, 1)*w;
      const end = x + clamp(frac(this.full, this.range[1]), 0, 1)*w;
      ctx.fillStyle = c.band;
      ctx.fillRect(start, y, end-start, h);
      ctx.strokeStyle = c.accent;
      ctx.strokeRect(start, y+.5, Math.max(1, end-start), h-1);
      ctx.fillStyle = c.accent;
      for (const pos of [start, end]) ctx.fillRect(pos-1.5, y, 3, h);
    }

    probeSeries(x) {
      const range=this.range;
      const series=[];
      for(const tr of this.traces) {
        if(tr.visible===false || !tr.t.length) continue;
        const k=group(tr,this.settings.mode), box=this.lanes.get(k), axis=this.axes.get(k);
        if(!box || !axis) continue;
        const timeAt=px=>lerp(range,(px-box.x)/box.w);
        series.push({...tr,box,style:this.settings.style,xUnit:"s",
          start:finite(x) ? Math.max(0,lower(tr.t,timeAt(x-12))-1) : 0,
          end:finite(x) ? Math.min(tr.t.length,lower(tr.t,timeAt(x+12))+1) : tr.t.length,
          xOf:t=>box.x+box.w*frac(range,t),
          yOf:v=>box.y+box.h*(1-frac(axis,v*gain(tr)))});
      }
      return series;
    }

    liveHit(e) {
      if (!this.follow || !this.vp.is_streaming || !this.box) return;
      const [x,y]=this.point(e);
      if (!Probe.inside(this.box,x,y)) return;
      const point=Probe.closest(this.probeSeries(),x,y);
      if (point) return {point,range:this.range};
    }

    probeAt(x,y,clear,first) {
      if(!this.box || this.drag || !Probe.inside(this.box,x,y)) return;
      const live=first && !clear && this.follow && this.vp.is_streaming &&
        this.traces.some(t=>t.key===first.point.key && t.visible!==false);
      const p=live ? first.point : clear ? Probe.hit(this.probeSeries(x),x,y) : Probe.closest(this.probeSeries(),x,y);
      if(clear && p) return;
      if(!clear && !p) return;
      if(clear) {
        this.pins=[];
      } else {
        if(this.follow && this.vp.is_streaming) this.move(live ? first.range : this.range,"freeze");
        this.pins=this.pins?.length===1 ? [this.pins[0],p] : [p];
        this.t1=this.pins[0].t;
        this.t2=p.t;
      }
      this.cursors=this.pins.length===2;
      this.inspectAt(null);
      this.cursorsChanged(true);
    }

    measureText() {
      const dt = Math.abs(this.t2-this.t1);
      const dy=this.pins?.some(p=>this.traces.some(t=>t.visible!==false && t.key===p.key))
        ? Probe.delta(this.pins) : "";
      return (dy ? dy+" · " : "")+"ΔT " + ms(dt) + (dt > 0 ? " · " + fmt(1/dt) + " Hz" : "");
    }

    paintAxisValues(ctx) {
      const {x,y,h}=this.box;
      const inspecting=finite(this.inspect) && this.inspect>=this.range[0] && this.inspect<=this.range[1];
      const tags=[];
      for(const tr of this.traces){
        if(tr.visible===false||!tr.t.length||tr.key.startsWith("REF_"))continue;
        const id=group(tr,this.settings.mode),lane=this.lanes.get(id),yr=this.axes.get(id);
        if(!lane||!yr)continue;
        const v=inspecting ? this.readout?.[tr.key]??nearest(tr,this.inspect) : nearest(tr,this.range[1]);
        const py=lane.y+lane.h*(1-frac(yr,v*gain(tr)));
        if(!finite(v)||py<lane.y||py>lane.y+lane.h)continue;
        tags.push({py,tr,v});
      }
      if(!tags.length)return;
      tags.sort((a,b)=>a.py-b.py);
      const rows=Math.max(1,Math.floor(h/15)),cols=Math.ceil(tags.length/rows);
      const gutter=x>=120?42:x>=90?33:0;
      const width=Math.min(x-gutter-4,cols>1?73:x-4);
      ctx.save();
      ctx.font=mono;ctx.textAlign="right";ctx.textBaseline="middle";
      for(let i=0;i<tags.length;i+=rows) {
        const end=Math.min(tags.length,i+rows),edge=x-4+Math.floor(i/rows)*(width+2);
        let prev=y-8;
        for(let j=i;j<end;j++){
          const {py,tr,v}=tags[j];
          const cy=clamp(py,prev+15,y+h-7-15*(end-1-j));
          prev=cy;
          const text=(width>48?tr.key+" ":"")+fmt(v);
          ctx.fillStyle=this.colors.bg;
          ctx.fillRect(edge-width,cy-7,width,14);
          ctx.fillStyle=color(tr);
          ctx.fillText(text,edge-5,cy,width-6);
          ctx.fillRect(edge-2,cy-5,2,10);
          if(i===0)line(ctx,edge,cy,x+2,py,color(tr));
        }
      }
      ctx.restore();
    }

    paintOverlay(ctx, exporting = false) {
      const {x,y,w,h} = this.box, c = this.colors;
      const px = t => x + w * frac(this.range, t);
      this.paintAxisValues(ctx);
      clip(ctx, x, y, w, h);
      if (this.cursors) {
        const a = px(this.t1), b = px(this.t2);
        ctx.fillStyle = c.band;
        ctx.fillRect(a, y, b-a, h);
        for (const [tx, text, col] of [[a,"T1",c.t1],[b,"T2",c.t2]]) {
          line(ctx, tx, y, tx, y+h, col);
          if (tx < x || tx > x+w) continue;
          const bx = tx > x+w-24 ? tx-22 : tx;
          ctx.fillStyle = col;
          ctx.fillRect(bx, y, 22, 16);
          ctx.fillStyle = c.bg;
          ctx.textAlign = "center";
          ctx.fillText(text, bx+11, y+8);
        }
      }
      if (!exporting && finite(this.inspect) && this.inspect >= this.range[0] && this.inspect <= this.range[1]) {
        const tx = px(this.inspect);
        ctx.setLineDash([4, 3]);
        line(ctx, tx, y, tx, y+h, c.cross);
        if (finite(this.hoverY)) line(ctx, x, this.hoverY, x+w, this.hoverY, c.cross);
        ctx.setLineDash([]);
        for (const tr of this.traces) {
          if (tr.visible === false) continue;
          const value = this.readout?.[tr.key] ?? nearest(tr, this.inspect);
          const key = group(tr, this.settings.mode);
          const lane = this.lanes.get(key);
          if (!lane || !finite(value)) continue;
          const ty = lane.y + lane.h * (1 - frac(this.axes.get(key), value * gain(tr)));
          if (ty < lane.y || ty > lane.y + lane.h) continue;
          ctx.fillStyle = color(tr);
          ctx.beginPath();
          ctx.arc(tx, ty, 2.6, 0, 2*Math.PI);
          ctx.fill();
        }
        const text = ms(this.inspect), tw = ctx.measureText(text).width + 14;
        const left = clamp(tx-tw/2, x, x+w-tw);
        ctx.fillStyle = c.primary;
        ctx.fillRect(left, y+h-18, tw, 18);
        ctx.textAlign = "center";
        ctx.fillStyle = c.bg;
        ctx.fillText(text, left+tw/2, y+h-9);
      }
      if(this.pins?.length) Probe.draw(ctx,this.pins,this.probeSeries(),this.box,c);
      else if(this.cursors){
        const series=this.probeSeries();
        const tr=series.find(t=>t.key===this.focusKey)||series[0];
        if(tr){
          const vals=this.cursorValues(tr);
          Probe.draw(ctx,[this.t1,this.t2].map((t,i)=>({key:tr.key,label:tr.label,unit:tr.unit,xUnit:"s",t,value:vals[i]})),series,this.box,c,false,false);
        }
      }
      if (!exporting && this.drag?.kind === "box") {
        const d = this.drag;
        ctx.fillStyle = c.band;
        ctx.fillRect(d.x, d.y, d.mx-d.x, d.my-d.y);
        ctx.strokeStyle = c.accent;
        ctx.strokeRect(d.x, d.y, d.mx-d.x, d.my-d.y);
      }
      ctx.restore();
    }

    refreshControls() {
      const active = {live:this.follow, auto:this.settings.autoY, sync:this.settings.sync,
        cursor:this.cursors, box:this.boxMode, full:this.expanded};
      for (const key in active) {
        const b = this.buttons[key];
        if (b.getAttribute("aria-pressed") !== String(!!active[key]))
          b.setAttribute("aria-pressed", String(!!active[key]));
      }
      if (this.buttons.undo.disabled !== !this.past.length) this.buttons.undo.disabled = !this.past.length;
      if (this.buttons.redo.disabled !== !this.future.length) this.buttons.redo.disabled = !this.future.length;
      const description=(this.pins||[]).map((p,i)=>this.traces.some(t=>t.key===p.key && t.visible!==false)
        ? "T"+(i+1)+" "+p.key+" X "+Probe.xLabel(p)+" Y "+Probe.yLabel(p) : "").filter(Boolean).join(" · ");
      if(this.overlay.getAttribute("aria-description")!==description) this.overlay.setAttribute("aria-description",description);
      const show = this.cursors && !this.pins?.length && this.box.h > 42 && this.box.w > 235;
      this.delta.hidden = !show;
      if (show) {
        const text = this.measureText();
        const b=this.box,tx=b.x+b.w*frac(this.range,this.t2);
        this.delta.style.left=clamp(tx+5,b.x,b.x+b.w-200)+"px";
        this.delta.style.top=(b.y+19)+"px";
        if (this.delta.textContent !== text) this.delta.textContent = text;
      }
    }

    refreshLegend() {
      const keys = this.traces.filter(tr=>tr.legend!==false).map(tr => tr.key);
      if (keys.length !== this.chips.size || keys.some((key, i) => this.lastKeys?.[i] !== key)) {
        this.lastKeys = keys;
        this.chips.clear();
        this.legend.replaceChildren();
        for (const key of keys) {
          const b = button(key);
          b.className = "sc-chip";
          b.dataset.signal=key;
          b.innerHTML = "<i></i><span></span><small></small>";
          let drag, reordered = false;
          b.onclick = e => {
            if (reordered || e.detail > 1) return;
            const tr = this.traces.find(t => t.key === key);
            const changes = {};
            if (e.ctrlKey || e.metaKey) {
              this.focusKey = key;
              this.scheduleRender();
              return;
            }
            changes[key] = tr.visible === false;
            this.visibility(changes);
          };
          b.ondblclick = () => {
            if (!reordered) this.visibility(Object.fromEntries(this.traces.map(t => [t.key, t.key === key])));
          };
          // Use pointer capture so the desktop WebView's file-drop handler
          // cannot consume an in-app reordering gesture.
          b.onpointerdown = e => {
            if (e.button !== 0) return;
            reordered = false;
            drag = {x:e.clientX,y:e.clientY};
            b.setPointerCapture(e.pointerId);
          };
          b.onpointermove = e => {
            if (!drag || (!reordered && Math.hypot(e.clientX-drag.x,e.clientY-drag.y) < 5)) return;
            reordered = true;
            const rect = this.legend.getBoundingClientRect();
            if (e.clientX < rect.left+15) this.legend.scrollLeft -= 20;
            if (e.clientX > rect.right-15) this.legend.scrollLeft += 20;
            drag.target?.classList.remove("sc-drop");
            const dest = document.elementFromPoint(e.clientX, e.clientY)?.closest(".sc-chip");
            drag.target = this.legend.contains(dest) ? dest : null;
            drag.target?.classList.add("sc-drop");
          };
          b.onpointerup = e => {
            if (!drag) return;
            const target = drag.target ? this.traces.findIndex(t=>this.chips.get(t.key)===drag.target) : -1;
            if (target !== -1) {
              const order = this.traces.map(t => t.key);
              order.splice(order.indexOf(key), 1);
              order.splice(target, 0, key);
              this.change({order});
            }
            if (b.hasPointerCapture(e.pointerId)) b.releasePointerCapture(e.pointerId);
          };
          b.onlostpointercapture = () => {
            drag?.target?.classList.remove("sc-drop");
            drag = null;
          };
          this.legend.append(b);
          this.chips.set(key, b);
        }
      }
      for (const tr of this.traces) {
        const b = this.chips.get(tr.key);
        if (!b) continue;
        const visible = tr.visible !== false;
        const [swatch, title, readout] = b.children;
        if (swatch.dataset.color !== color(tr)) {
          swatch.style.backgroundColor = color(tr);
          swatch.dataset.color = color(tr);
        }
        if (title.textContent !== label(tr)) title.textContent = label(tr);
        if (b.getAttribute("aria-pressed") !== String(visible)) b.setAttribute("aria-pressed", String(visible));
        const fields = [];
        if (gain(tr) !== 1) fields.push("×" + fmt(gain(tr)));
        const text = fields.join(" ");
        if (readout.textContent !== text) readout.textContent = text;
        const tip = label(tr) + "  " + text + "\n单击显隐 · 双击独显 · 拖动排序 · Ctrl 单击选为纵轴";
        if (b.title !== tip) { b.title = tip; b.setAttribute("aria-label",label(tr)); }
      }
    }

    visibility(changes) {
      this.traces = this.traces.map(tr => tr.key in changes ? {...tr, visible:changes[tr.key]} : tr);
      if (this.settings.autoY) this.axes.clear();
      this.scheduleRender();
      if (this.opts.onVisibilities) this.opts.onVisibilities(changes);
      else for (const [key, visible] of Object.entries(changes)) this.opts.onVisibility?.(key, visible, this, changes);
    }

    bind() {
      const canvas = this.overlay;
      canvas.onwheel = e => this.wheel(e);
      this.cancelProbe=Probe.bind(canvas,
        (e,first)=>this.probeAt(...this.point(e),e.ctrlKey,first),
        e=>this.openMenu(e.clientX,e.clientY),e=>this.liveHit(e));
      this.root.addEventListener("pointerdown",e=>{
        if(e.target!==canvas) this.cancelProbe();
      },true);
      canvas.onpointerdown = e => this.pointerDown(e);
      canvas.onpointermove = e => this.pointerMove(e);
      canvas.onpointerup = e => this.pointerEnd(e, true);
      canvas.onpointercancel = e => this.pointerEnd(e, false);
      canvas.onlostpointercapture = e => this.pointerEnd(e, false);
      canvas.onpointerleave = () => { if (!this.drag) this.inspectAt(null); };
      canvas.onauxclick = e => { if (e.button === 1) e.preventDefault(); };
      this.legend.onwheel = e => {
        if (this.legend.scrollWidth <= this.legend.clientWidth) return;
        this.legend.scrollLeft += e.deltaY || e.deltaX;
        e.preventDefault();
      };
      this.root.oncontextmenu = e => {
        e.preventDefault();
        e.stopPropagation();
        this.openMenu(e.clientX, e.clientY);
      };
      this.escape = e => {
        if (e.key !== "Escape" || document.querySelector("dialog[open], :popover-open")) return;
        this.cancelProbe();
        if (this.menu) this.closeMenu();
        else if (this.boxMode) { this.boxMode = false; this.scheduleRender(false); }
        else if (this.expanded) this.fullscreen();
        else return;
        e.preventDefault();
        e.stopPropagation();
      };
      document.addEventListener("keydown", this.escape, true);
    }

    point(e) {
      const rect = this.overlay.getBoundingClientRect();
      return [e.clientX - rect.left, e.clientY - rect.top];
    }

    axisTransform(source, fn) {
      for (const [key, pair] of source) {
        const lane = this.lanes.get(key);
        if (!lane) continue;
        const result = fn(pair, lane);
        if (result && valid(...result)) this.axes.set(key, result);
      }
      this.settings.autoY = false;
      this.scheduleRender();
    }

    wheel(e) {
      e.preventDefault();
      e.stopPropagation();
      if (!this.box || this.drag || !e.deltaY) return;
      const [x, y] = this.point(e), b = this.box;
      const factor = Math.exp(clamp(e.deltaY * (e.deltaMode ? 34 : 1), -200, 200) * .002);
      const yOnly = e.shiftKey || x < b.x;
      this.remember(true);
      if (yOnly || e.ctrlKey) {
        this.axisTransform(this.axes, (pair, lane) => {
          const f = 1 - (y - lane.y)/lane.h;
          if (this.settings.mode === "stacked" && (f < 0 || f > 1)) return null;
          return zoom(pair, clamp(f, 0, 1), factor);
        });
        this.opts.onSettings?.(this.getSettings());
      }
      if (!yOnly) {
        const ratio = clamp((x - b.x) / b.w, 0, 1);
        const min = Math.min(span(this.full), 0.000001);
        this.move(zoom(this.range, ratio, Math.max(factor, min / span(this.range))), "zoom");
      }
      this.inspectAt(null);
    }

    inspectAt(t, py) {
      this.hoverY = py;
      this.setInspect(t);
      this.opts.onInspect?.(t);
    }

    pointerDown(e) {
      if (this.drag || !this.box) return;
      if (e.button === 1) { e.preventDefault(); this.undo(); return; }
      if (e.button !== 0) return;
      const b = this.box, [x, y] = this.point(e);
      const d = {id:e.pointerId, x, y, mx:x, my:y, down:this.range, axes:new Map(this.axes), full:this.full, kind:"pan"};
      const dx1 = Math.abs(b.x + b.w*frac(this.range, this.t1) - x);
      const dx2 = Math.abs(b.x + b.w*frac(this.range, this.t2) - x);
      if (b.nav && y >= this.navBox().y) {
        const left = b.x + b.w*frac(this.full, this.range[0]), right = b.x + b.w*frac(this.full, this.range[1]);
        d.kind = "nav";
        if (Math.abs(x-left) <= 6 || Math.abs(x-right) <= 6)
          d.side = Math.abs(x-left) < Math.abs(x-right) ? "start" : "end";
        else if (x < left || x > right) {
          const center = lerp(this.full, (x-b.x)/b.w), half = span(this.range)/2;
          d.down = [center-half, center+half];
          this.remember();
          d.moved = true;
        }
      } else if (x < b.x) d.kind = "y";
      else if (y <= b.y+b.h && (this.boxMode || e.shiftKey)) d.kind = "box";
      else if (y <= b.y+b.h && this.cursors && Math.min(dx1, dx2) <= 7)
        d.kind = dx1 <= dx2 ? "t1" : "t2";
      this.drag = d;
      this.overlay.setPointerCapture(e.pointerId);
      this.overlay.style.cursor = d.kind === "pan" ? "grabbing" : "crosshair";
      this.inspectAt(null);
      if (d.moved) this.move(d.down, "pan", false);
    }

    pointerMove(e) {
      if (!this.box) return;
      const [x, y] = this.point(e), d = this.drag, b = this.box;
      if (!d) {
        const inPlot = x >= b.x && x <= b.x+b.w && y >= b.y && y <= b.y+b.h;
        const t = lerp(this.range, (x-b.x)/b.w);
        const near = this.cursors && Math.min(Math.abs(t-this.t1),Math.abs(t-this.t2))*b.w/span(this.range) < 7;
        this.overlay.style.cursor = x < b.x ? "ns-resize" : this.boxMode || e.shiftKey ? "crosshair"
          : near || !inPlot ? "ew-resize" : "grab";
        this.inspectAt(inPlot ? t : null, inPlot ? y : null);
        return;
      }
      if (d.id !== e.pointerId) return;
      if (!d.moved && Math.hypot(x-d.x,y-d.y) < 4) return;
      if (!d.moved && ["pan", "y", "nav"].includes(d.kind)) this.remember();
      d.moved = true;
      d.mx = clamp(x, b.x, b.x+b.w);
      d.my = clamp(y, b.y, b.y+b.h);
      switch (d.kind) {
        case "t1": case "t2":
          this[d.kind] = clamp(lerp(d.down, (d.mx-b.x)/b.w), ...this.full);
          if(this.pins?.length===2) {
            const index=d.kind==="t1"?0:1, p=this.pins[index];
            const tr=this.traces.find(t=>t.key===p.key);
            if(tr?.t.length) {
              const ix=lower(tr.t,this[d.kind]);
              const i=ix && (ix===tr.t.length || this[d.kind]-tr.t[ix-1]<tr.t[ix]-this[d.kind]) ? ix-1 : ix;
              this[d.kind]=tr.t[i];
              this.pins=this.pins.map((a,j)=>j===index ? {...p,t:tr.t[i],value:tr.y[i]} : a);
            } else this.pins=[];
          }
          this.cursorsChanged(false);
          break;
        case "box":
          this.scheduleRender(false);
          break;
        case "y":
          this.axisTransform(d.axes, (pair, lane) => {
            if (this.settings.mode === "stacked" && (d.y < lane.y || d.y > lane.y+lane.h)) return null;
            return pair.map(v => v + span(pair) * (y-d.y) / lane.h);
          });
          break;
        case "nav": {
          const t = lerp(d.full, (d.mx-b.x)/b.w);
          const range = d.side === "start" ? [Math.min(t,d.down[1]-.000001), d.down[1]]
            : d.side === "end" ? [d.down[0], Math.max(t,d.down[0]+.000001)]
            : d.down.map(v => v + span(d.full)*(x-d.x)/b.w);
          this.move(range, "pan", false);
          break;
        }
        default:
          this.move(d.down.map(v => v - span(d.down)*(x-d.x)/b.w), "pan", false);
      }
    }

    pointerEnd(e, commit) {
      const d = this.drag, b = this.box;
      if (!d || d.id !== e.pointerId) return;
      this.drag = null;
      this.overlay.style.cursor = "grab";
      if (this.overlay.hasPointerCapture(d.id)) this.overlay.releasePointerCapture(d.id);
      if (!d.moved) return;
      this.scheduleRender();
      switch (d.kind) {
        case "box":
          if (commit && Math.abs(d.mx-d.x) > 4) {
            this.remember();
            if (Math.abs(d.my-d.y) > 8) {
              this.axisTransform(d.axes, (pair, lane) => {
                const low = 1 - (Math.max(d.my,d.y)-lane.y)/lane.h;
                const high = 1 - (Math.min(d.my,d.y)-lane.y)/lane.h;
                return [lerp(pair, clamp(low,0,1)), lerp(pair, clamp(high,0,1))];
              });
              this.opts.onSettings?.(this.getSettings());
            }
            const interval = [d.x, d.mx].sort((a,b) => a-b).map(p => lerp(d.down, (p-b.x)/b.w));
            this.move(interval, "zoom");
          }
          this.boxMode = false;
          break;
        case "t1": case "t2": this.cursorsChanged(true); break;
        case "y": this.opts.onSettings?.(this.getSettings()); break;
        default: this.move(this.range, "pan");
      }
    }

    adjustTime(key) {
      if (!this.box || this.drag || !valid(...this.range)) return;
      const shift=key==="left" ? -.2 : key==="right" ? .2 : 0;
      const next=shift ? this.range.map(v=>v+span(this.range)*shift)
        : zoom(this.range,.5,key==="in" ? .5 : 2);
      this.remember(true);
      this.inspectAt(null);
      this.move(next,shift ? "pan" : "zoom");
    }

    action(key) {
      switch (key) {
        case "live": this.live(); break;
        case "fit": this.fit(); break;
        case "auto": this.change({autoY: !this.settings.autoY}); break;
        case "zero": this.change({zero: !this.settings.zero}); break;
        case "nav": this.change({nav: !this.settings.nav}); break;
        case "sync":
          this.change({sync: !this.settings.sync});
          this.opts.onSync?.(this.settings.sync);
          break;
        case "box":
          this.boxMode = !this.boxMode;
          this.scheduleRender(false);
          break;
        case "clear":
          this.pins=[];
          this.cursors=false;
          this.inspectAt(null);
          this.cursorsChanged(true);
          break;
        case "cursor":
          this.pins=[];
          this.cursors = !this.cursors;
          if (this.cursors) {
            this.t1 = lerp(this.range, .25);
            this.t2 = lerp(this.range, .75);
          }
          this.cursorsChanged(true);
          break;
        case "undo": this.undo(); break;
        case "redo": this.undo(true); break;
        case "full": this.fullscreen(); break;
        case "png": this.exportPng(); break;
        case "menu": {
          if (this.menu) this.closeMenu();
          else {
            const r = this.buttons.menu.getBoundingClientRect();
            this.openMenu(r.right-202, r.bottom+4);
          }
          break;
        }
      }
    }

    fullscreen() {
      this.expanded = !this.expanded;
      this.root.classList.toggle("sc-expanded", this.expanded);
      (this.expanded ? document.body : this.host).append(this.root);
      this.scheduleRender();
    }

    closeMenu() {
      if (!this.menu) return;
      document.removeEventListener("pointerdown", this.dismiss, true);
      this.menu.cleanup?.();
      this.menu.remove();
      this.menu = null;
    }

    openMenu(x, y) {
      this.closeMenu();
      const menu = this.menu = document.createElement("div");
      menu.className = "sc-menu";
      let sub, branch;
      const collapse=()=>{
        sub?.remove(); sub=null;
        branch?.setAttribute("aria-expanded","false");
      };
      const keys=e=>{
        if(e.key==="Escape"){e.preventDefault();this.closeMenu();}
        else if(sub && e.key==="ArrowLeft"){e.preventDefault();collapse();branch.focus();}
      };
      menu.cleanup=()=>{
        collapse();
        document.removeEventListener("keydown",keys,true);
        window.removeEventListener("resize",reposition);
      };
      const reposition=()=>this.closeMenu();
      window.addEventListener("resize",reposition);
      document.addEventListener("keydown",keys,true);
      menu.onscroll=collapse;
      const add = (text, checked, handler) => {
        const b = button(text);
        b.setAttribute("aria-pressed", String(!!checked));
        b.onclick = () => { this.closeMenu(); handler(); };
        menu.append(b);
      };
      const separator = () => menu.append(document.createElement("hr"));
      if(this.opts.onChannels){
        branch=button("选择显示通道…");
        branch.setAttribute("aria-haspopup","true");
        branch.setAttribute("aria-expanded","false");
        const expand=()=>{
          if(!sub?.isConnected) sub=this.opts.onChannels(branch,()=>this.closeMenu());
          branch.setAttribute("aria-expanded",String(!!sub));
        };
        branch.onclick=branch.onpointerenter=expand;
        branch.onkeydown=e=>{
          if(e.key==="ArrowRight"){
            e.preventDefault();expand();sub?.querySelector("input")?.focus();
          }
        };
        menu.append(branch);
        separator();
      }
      for (const [value, text] of Object.entries(modes))
        add(text, this.settings.mode === value, () => this.change({mode:value}));
      separator();
      for (const [value, text] of Object.entries(styles))
        add(text, this.settings.style === value, () => this.change({style:value}));
      separator();
      for (const [key, text] of [["zero","零点居中"],["nav","历史概览"],...controls.slice(0,8)])
        add(text, this.settings[key] ?? this.buttons[key]?.getAttribute("aria-pressed") === "true", () => this.action(key));
      separator();
      add("显示全部通道", false, () => this.visibility(Object.fromEntries(this.traces.map(t => [t.key,true]))));
      add("隐藏全部通道", false, () => this.visibility(Object.fromEntries(this.traces.map(t => [t.key,false]))));
      add("导出 PNG", false, () => this.exportPng());
      document.body.append(menu);
      menu.style.left = clamp(x, 6, window.innerWidth-menu.offsetWidth-6) + "px";
      menu.style.top = clamp(y, 6, window.innerHeight-menu.offsetHeight-6) + "px";
      this.dismiss = e => {
        if (!menu.contains(e.target) && !sub?.contains(e.target) && !this.buttons.menu.contains(e.target)) this.closeMenu();
      };
      document.addEventListener("pointerdown", this.dismiss, true);
    }

    async exportPng(filename) {
      await this.sampleCursors();
      if (this.dead) return;
      this.render();
      if (!this.box) return;
      const w = this.canvas.clientWidth, h = this.canvas.clientHeight;
      const output = document.createElement("canvas");
      const lines = [this.opts.title || "FluxScope", ms(this.range[0]) + " – " + ms(this.range[1])];
      if (this.cursors) lines.push("T1 " + ms(this.t1) + "   T2 " + ms(this.t2) + "   " + this.measureText());
      const active = this.traces.filter(t => t.visible !== false);
      const top = 12 + 19*(lines.length + active.length);
      const dpr = Math.max(2, window.devicePixelRatio || 1);
      output.width = Math.round(w*dpr);
      output.height = Math.round((h+top-this.box.nav)*dpr);
      const ctx = output.getContext("2d");
      ctx.scale(dpr,dpr);
      ctx.fillStyle = this.colors.bg;
      ctx.fillRect(0,0,w,top);
      ctx.font = mono;
      ctx.textBaseline = "middle";
      ctx.fillStyle = this.colors.primary;
      lines.forEach((text, i) => ctx.fillText(text, 14, 16+i*19, w-28));
      active.forEach((tr, i) => {
        const y = 16 + (i+lines.length)*19;
        ctx.fillStyle = color(tr);
        const axis = this.axes.get(group(tr,this.settings.mode));
        const fields = [label(tr)];
        if (gain(tr) !== 1) fields.push("×" + fmt(gain(tr)));
        if (this.settings.mode !== "shared") fields.push("[" + axis.map(fmt).join(", ") + "]");
        if (this.cursors) {
          const [a,b] = this.cursorValues(tr);
          fields.push("T1 " + fmt(a), "T2 " + fmt(b), "Δ " + fmt(b-a));
        }
        ctx.fillText(fields.join("  "), 14, y, w-28);
      });
      ctx.translate(0,top);
      this.paint(ctx,w,h,true);
      this.paintOverlay(ctx,true);
      const a = document.createElement("a");
      a.download = filename || ((this.opts.title || "FluxScope").replace(/[\\/:*?"<>|]/g,"_") + ".png");
      a.href = output.toDataURL("image/png");
      a.click();
    }
  }

  if (typeof window !== "undefined") window.ScopeChart = ScopeChart;
  if (typeof module !== "undefined") module.exports = {
    ScopeChart, zoom, constrain, ticks, fitExtent, nearest, visibleExtent, autoBounds
  };
})();
