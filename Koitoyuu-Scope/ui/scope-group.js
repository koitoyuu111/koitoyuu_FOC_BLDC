// One viewport coordinator for the scope page and the freely positioned workbench.
// Seconds cross the IPC boundary. Only presentation converts time to milliseconds.
(() => {
  const keyOf = ch => ch.id || "CH" + ch.index;
  const stored = key => {
    try { return JSON.parse(localStorage.getItem(key)) || {}; } catch { return {}; }
  };
  class ScopeGroup {
    constructor(api) {
      this.api = api;
      this.charts = new Map();
      this.viewTMin = this.fullTMin = this.cursorT1 = 0;
      this.viewTMax = this.fullTMax = this.cursorT2 = 1;
      this.epoch = 0;
      this.ranges = new Map();
      this.overviews = new Map();
      this.cursorSamples = new Map();
    }
    muted() {
      const key="flux3.muted."+this.api.profile().operating_mode;
      if(this.muteKey!==key){this.muteKey=key;this.mask=stored(key);}
      return this.mask;
    }
    mute(keys,on) {
      const mask=this.muted();
      for(const key of keys) if(on)mask[key]=true;else delete mask[key];
      localStorage.setItem(this.muteKey,JSON.stringify(mask));
      this.repaint();
      this.api.onMask?.();
    }
    configKey(tile, page) {
      return ["flux3.chart", this.api.profile().operating_mode, page, tile.id].join(".");
    }
    configure(tile, patch, page = "workbench") {
      const key = this.configKey(tile, page);
      localStorage.setItem(key, JSON.stringify({...stored(key), ...patch}));
    }
    mount(root, tile, page) {
      const key = this.configKey(tile, page);
      const settings = { sync:true, yMin:tile.yMin, yMax:tile.yMax, autoY:tile.autoY !== false, ...stored(key) };
      const link = {page, tile, key, root, sync:settings.sync, seq:0, shown:stored(key+'.channels')};
      const chart = new ScopeChart(root, {
        title: tile.title, settings, sync: settings.sync,
        readAt:t=>{
          if (!this.cursorSamples.has(t)) {
            if (this.cursorSamples.size >= 4) this.cursorSamples.delete(this.cursorSamples.keys().next().value);
            this.cursorSamples.set(t,this.api.invoke("get_readout_at",{inspectTime:t}).then(s=>s.channel_vals));
          }
          return this.cursorSamples.get(t);
        },
        onSettings: opts => {
          if (page === "workbench") Object.assign(tile,{autoY:opts.autoY,yMin:opts.yMin,yMax:opts.yMax});
          localStorage.setItem(key, JSON.stringify(opts));
        },
        onRange: (lo, hi, reason, _, commit) => {
          if (link.sync) {
            for (const [c, l] of this.charts) {
              if (!l.sync || l.page !== page || c === chart) continue;
              if (lo != null && hi != null) c.setRange(lo, hi);
            }
            this.api.range(lo, hi, reason, commit);
          } else {
            if (reason === "live") this.ranges.set(key,{live:true});
            else this.ranges.set(key, {lo, hi});
            this.requestLocal(chart, link);
          }
        },
        onSync: on => {
          link.sync = on;
          link.seq++;
          this.ranges.delete(key);
          if (!on) this.ranges.set(key, {lo:this.viewTMin, hi:this.viewTMax});
          this.draw(chart, this.vp);
        },
        onChannels: (anchor, close) => this.openChannels(chart, anchor, close),
        onVisibilities: changes => {
          const p = this.api.profile();
          const channels = [...p.channels,...p.math_channels];
          let changedProfile = false;
          link.hiddenRefs ||= new Set();
          for (const [k,v] of Object.entries(changes)) {
            if (k.startsWith("REF_")) {
              v ? link.hiddenRefs.delete(k) : link.hiddenRefs.add(k);
              continue;
            }
            const ch = channels.find(c=>keyOf(c)===k);
            // The profile's quick switches govern the assigned scope pane only.
            if (page === "scope" && ch?.plot_id === tile.id) {
              ch.visible = v;
              changedProfile = true;
            } else link.shown[k] = v;
          }
          localStorage.setItem(key+".channels",JSON.stringify(link.shown));
          if (changedProfile) this.api.save();
          this.draw(chart, this.vp);
        },
        onInspect: t => this.inspect(chart, t),
        onCursors: (t1,t2,enabled,commit,pins=[]) => {
          this.pins=pins;
          Object.assign(this,{cursorEnabled:enabled,cursorT1:t1,cursorT2:t2});
          for (const [c,l] of this.charts) if (c !== chart) {
            c.pins=pins;
            c.setCursors(enabled,t1,t2);
          }
          this.api.cursor(t1,t2,enabled,commit);
        }
      });
      chart.pins=this.pins||[];
      this.charts.set(chart, link);
      const activate=()=>{this.lastChart=chart;};
      chart.root.addEventListener("pointerenter",activate);
      chart.root.addEventListener("focusin",activate);
      return chart;
    }
    activeChart() {
      const visible=[...this.charts].filter(([c,l])=>l.page===this.api.page() && !c.dead && c.root.getClientRects().length).map(([c])=>c);
      return visible.find(c=>c.expanded) || visible.find(c=>c.root.matches(":hover"))
        || (visible.includes(this.lastChart) ? this.lastChart : visible[0]);
    }
    openChannels(chart, item, close) {
      const link = this.charts.get(chart);
      if (!link) return;
      const p = this.api.profile();
      const group = window.Foc4310.GROUPS.find(g=>g.key===p.operating_mode);
      const anchor = item || chart.channelButton;
      this.picker?.remove();
      const panel = this.picker = document.createElement("section");
      panel.className = "fs-channel-list";
      panel.setAttribute("popover",item?"manual":"auto");
      if(item) panel.classList.add("sc-channel-sub");
      panel.innerHTML = '<header><strong></strong><button title="关闭">完成</button></header><div class="fs-picks"></div><div class="fs-signals"></div><footer>仅调整本图显示 · 隐藏的通道仍采集，重新勾选可查看历史</footer>';
      panel.querySelector("strong").textContent = (group?.name || p.profile_name) + "  /  " + link.tile.title;
      panel.querySelector("header button").onclick = close || (()=>panel.hidePopover());
      const boxes = new Map();
      const selected = new Set(chart.traces.filter(t=>t.selected??t.visible!==false).map(t=>t.key));
      for (const ch of [...p.channels,...p.math_channels]) {
        const key = keyOf(ch);
        const label = document.createElement("label");
        label.innerHTML = '<input type="checkbox"><b></b><span></span><small></small>';
        const [box,num,name,alias] = label.children;
        box.value = key;
        box.checked = selected.has(key);
        if(this.muted()[key])label.classList.add("signal-off");
        box.onchange = ()=>chart.visibility({[key]:box.checked});
        boxes.set(key,box);
        num.textContent = key;
        num.style.color = ch.color;
        name.textContent = (this.muted()[key]?"[全局隐藏] ":"")+ ch.name + (ch.unit ? " ("+ch.unit+")" : "");
        alias.textContent = ch.alias;
        label.title = name.textContent + " · " + ch.alias;
        panel.querySelector(".fs-signals").append(label);
      }
      const preset = (name,check) => {
        const button = document.createElement("button");
        button.textContent = name;
        button.onclick = ()=>{
          const changes = {};
          for (const ch of [...p.channels,...p.math_channels]) {
            const key = keyOf(ch);
            changes[key] = boxes.get(key).checked = !!check(ch.index);
          }
          chart.visibility(changes);
        };
        panel.querySelector(".fs-picks").append(button);
      };
      preset("全选",()=>true);
      preset("全不选",()=>false);
      if (group) {
        const index = link.page==="scope" ? p.plots.findIndex(a=>a.id===link.tile.id) : Number(link.tile.id==="t_plot_cur");
        const plot = group.plots[index] || group.plots[0];
        preset("本图推荐",i=>group.channels[i]?.[3] && group.channels[i][4]===plot.id);
        for (const pane of group.plots) {
          preset(pane.title.split(/[（(]/)[0].trim(),i=>group.channels[i]?.[4]===pane.id);
        }
      }
      document.body.append(panel);
      panel.addEventListener("toggle",()=>{
        if (!panel.matches(":popover-open")) panel.remove();
      });
      panel.showPopover();
      const rect = anchor.getBoundingClientRect();
      if(item){
        const menu=item.parentElement.getBoundingClientRect();
        const right=innerWidth-menu.right-8, left=menu.left-8;
        const flip=right<panel.offsetWidth && left>right;
        panel.style.maxWidth=Math.max(left,right)+"px";
        panel.style.left=(flip?menu.left-panel.offsetWidth:menu.right)+"px";
        panel.style.top=Math.max(8,Math.min(rect.top-6,innerHeight-panel.offsetHeight-8))+"px";
        return panel;
      }
      panel.style.left = Math.max(8,Math.min(rect.left,innerWidth-panel.offsetWidth-8))+"px";
      panel.style.top = Math.max(8,Math.min(rect.bottom+5,innerHeight-panel.offsetHeight-8))+"px";
    }
    inspect(chart, t) {
      const seq = this.inspectSeq = (this.inspectSeq || 0)+1;
      this.api.hover(t);
      const targets = () => [...this.charts].filter(([c,l]) => l.page === this.api.page() &&
        (c === chart || (this.charts.get(chart)?.sync && l.sync)));
      for (const [c] of targets()) if (chart !== c) c.setInspect(t);
      if (t == null) return;
      cancelAnimationFrame(this.inspectFrame);
      this.inspectFrame = requestAnimationFrame(async () => {
        try {
          const snap = await this.api.invoke("get_readout_at", {inspectTime:t});
          if (seq === this.inspectSeq && snap.has_data)
            for (const [c] of targets()) c.setReadout(snap.channel_vals);
        } catch (error) { console.warn(error); }
      });
    }
    removePage(page) {
      this.picker?.remove();
      for (const [chart, link] of this.charts) {
        if (link.page !== page) continue;
        link.seq++;
        chart.destroy();
        if(this.lastChart===chart) this.lastChart=null;
        this.charts.delete(chart);
      }
    }
    setPanes(specs) {
      this.removePage("scope");
      for (const pane of specs) this.mount(pane.root, pane, "scope");
    }
    getPixelWidth() {
      return Math.max(320,...[...this.charts].filter(([,l]) => l.page === this.api.page())
        .map(([c]) => c.getPixelWidth()));
    }
    async requestLocal(chart, link) {
      if (!this.charts.has(chart)) return;
      const range = this.ranges.get(link.key);
      if (!range || !this.vp) { this.draw(chart,this.vp); return; }
      if (link.loading) { link.pending = true; return; }
      if (!range.live && range.lo != null && link.local && link.lastRange === range &&
          range.lo >= this.fullTMin && range.hi <= link.local.full_t_max &&
          link.local.data_seq === this.vp.data_seq) {
        this.draw(chart,link.local,true);
        return;
      }
      const seq = ++link.seq;
      link.loading = true;
      try {
        const vp = range.live ? await this.api.invoke("get_viewport",{
          pixelWidth:chart.getPixelWidth(),includeAll:true,followTailSec:this.api.profile().follow_span_sec || 5,
          followAnchorRatio:1
        }) : await this.query(chart.getPixelWidth(),range.lo,range.hi);
        if (link.seq === seq && range === this.ranges.get(link.key)) {
          link.local = vp;
          link.lastRange = range;
          this.draw(chart, vp, true);
        }
      } catch (e) { console.error(e); }
      finally {
        link.loading = false;
        if (link.pending) {
          link.pending = false;
          this.requestLocal(chart,link);
        }
      }
    }
    query(pixelWidth,tMin=null,tMax=null) {
      return this.api.invoke("get_viewport",{pixelWidth,tMin,tMax,includeAll:true});
    }
    async overview(vp) {
      const now = performance.now();
      if (!vp.buffered_frames || this.busy || (this.lastOverview && now - this.lastOverview < 1250)) return;
      const epoch = this.epoch;
      this.busy = true;
      this.lastOverview = now;
      try {
        const full = vp.view_t_min <= vp.full_t_min && vp.view_t_max >= vp.full_t_max
          ? vp : await this.query(390);
        if (epoch !== this.epoch) return;
        this.overviews = new Map(full.traces.map(t => [t.key,t]));
        if (!vp.is_streaming) this.repaint();
      } finally { this.busy = false; }
    }
    setData(vp) {
      this.vp = vp;
      Object.assign(this,{viewTMin:vp.view_t_min,viewTMax:vp.view_t_max,
        fullTMin:vp.full_t_min,fullTMax:vp.full_t_max,
        cursorEnabled:vp.cursor_enabled,cursorT1:vp.cursor_t1,cursorT2:vp.cursor_t2});
      if (["scope","workbench"].includes(this.api.page())) this.overview(vp).catch(console.warn);
      for (const [c,l] of this.charts) if (l.page === "scope") this.draw(c,vp);
    }
    draw(chart,vp,local=false) {
      const link = this.charts.get(chart);
      if (!link || !vp || link.page !== this.api.page()) return;
      if (!local && !link.sync && this.ranges.has(link.key)) {
        this.requestLocal(chart,link);
        return;
      }
      const {tile,page} = link;
      const p = this.api.profile();
      const channels = new Map([...p.channels,...p.math_channels].map(ch => [keyOf(ch),ch]));
      const selection = new Set(tile.channels || []);
      const hidden = new Set(tile.hiddenChannels || []);
      const traces = [];
      const available = new Map(vp.traces.map(t=>[t.key,t]));
      // Keep hidden legend entries selectable before the first packet and after a clear.
      for (const [key,ch] of channels) {
        if (!available.has(key)) available.set(key,{key, plot_id:ch.plot_id, color:ch.color,
          label:ch.name + (ch.unit ? " ("+ch.unit+")" : ""), t:[], y:[]});
      }
      for (const tr of available.values()) {
        const ch = channels.get(tr.key);
        const inPane = p.plots.some(x => x.id === tr.plot_id) ? tr.plot_id : p.plots[0]?.id;
        const assigned = page === "scope" ? inPane === tile.id : !!tile.autoChannels || selection.has(tr.key);
        if (!ch && !assigned && !tr.key.startsWith("CH")) continue;
        const prefer = page === "scope" ? ch?.visible !== false && ch?.plot_id !== "none" :
          !hidden.has(tr.key) && (!tile.autoChannels || tr.key.startsWith("CH") || !!ch?.visible || !!tile.mathShown?.includes(tr.key));
        const primary = page==="scope" && ch?.plot_id===tile.id;
        const visible = primary ? prefer : (link.shown[tr.key] ?? (assigned && prefer));
        traces.push({...tr, unit:ch?.unit||"", selected:visible,
          visible:visible && !this.muted()[tr.key],legend:visible && !this.muted()[tr.key]});
      }
      const btn = chart.channelButton;
      if (btn) {
        const count = traces.filter(t=>t.visible && t.key.startsWith("CH")).length;
        const text = "通道 " + count + "/" + p.channels.length;
        if (btn.textContent !== text) btn.textContent = text;
      }
      const overlay = this.api.overlay();
      for (const ref of overlay.traces || [])
        if (traces.some(tr => tr.visible && tr.key === ref.sourceKey)) traces.push({...ref,visible:!link.hiddenRefs?.has(ref.key)});
      const first = traces.find(t=>t.visible && this.overviews.has(t.key));
      chart.setData({...vp, traces, markers:overlay.markers, overview:this.overviews.get(first?.key),
        follow:local ? !!this.ranges.get(link.key)?.live : this.followEnabled,cursor_enabled:this.cursorEnabled,
        cursor_t1:this.cursorT1,cursor_t2:this.cursorT2});
    }
    repaint() {
      for (const [c,l] of this.charts) {
        if (!l.sync && l.local && this.ranges.has(l.key)) this.draw(c,l.local,true);
        else this.draw(c,this.vp);
      }
    }
    scheduleRender() {
      for (const [chart,link] of this.charts) {
        if (link.page !== this.api.page()) continue;
        chart.setCursors(this.cursorEnabled,this.cursorT1,this.cursorT2);
        chart.scheduleRender();
      }
    }
    resetZoomFull() {
      this.ranges.clear();
      for (const [c,l] of this.charts) if (l.page === this.api.page()) c.fit(false);
      this.api.range(null,null,"fit",true);
    }
    clearPins() {
      this.pins=[];
      for(const [chart] of this.charts) chart.pins=[];
    }
    clearAllTraces() {
      const hadProbes=this.pins?.length || this.cursorEnabled;
      this.clearPins();
      if(hadProbes){
        this.cursorEnabled=false;
        this.cursorT1=this.cursorT2=0;
        this.api.cursor(0,0,false,true);
      }
      this.epoch++;
      this.lastOverview = 0;
      this.overviews.clear();
      this.cursorSamples.clear();
      this.ranges.clear();
      this.vp = null;
      for (const [c,l] of this.charts) {
        l.seq++;
        l.local = null;
        c.cancelProbe?.();
        c.setData({traces:[],view_t_min:0,view_t_max:1,full_t_min:0,full_t_max:1,
          cursor_enabled:false,cursor_t1:0,cursor_t2:0});
      }
      this.api.reset();
    }
  }
  window.ScopeGroup = ScopeGroup;
})();

