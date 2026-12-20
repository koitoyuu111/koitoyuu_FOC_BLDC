/* FluxScope — Synex-Style Free-Grid Personal Workbench
 *
 * 特性：
 * - 12 x 8 栅格自由排版：拖动标题栏移动，拖动右下角缩放，支持多页签与自动保存
 * - 右键空白处添加控件：实时波形图 / 数值卡 / 圆弧表盘 / 参数滑条 / 指令按钮 / 模式切换 / 终端
 * - 波形图使用 ScopeChart，共享示波页的交互、缩放、测量和截图。
 *   左侧 ⋮ 提供工作台控件配置及手动通道选择。
 */

(function () {
  const commands = window.WorkbenchCommands;
  const GRID_COLS = 12;
  const GRID_ROWS = 8;

  function uid(prefix) {
    return `${prefix}_${Date.now().toString(36)}_${Math.random().toString(36).slice(2, 6)}`;
  }

  function esc(s) {
    return String(s ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  function clamp(v, lo, hi) {
    return Math.max(lo, Math.min(hi, v));
  }

  function themeColors() {
    const cs = getComputedStyle(document.documentElement);
    const g = (k, fb) => cs.getPropertyValue(k).trim() || fb;
    return {
      canvas: g("--bg-canvas", "#141416"),
      gridMajor: g("--bg-grid-major", "#25262B"),
      border: g("--border", "#2D2F36"),
      text: g("--text-primary", "#E6E7EB"),
      textSec: g("--text-secondary", "#989CA6"),
      accent: g("--accent", "#38BDF8"),
    };
  }

  function fmtNum(v, dec) {
    if (!Number.isFinite(v)) return "--";
    if (Math.abs(v) >= 100000) return v.toExponential(1);
    return Number(v.toFixed(dec ?? 2)).toString();
  }

  function createDefaultPages(profile) {
    const plot = index => profile.plots[index] || profile.plots[0];
    const visibleKeys = index => profile.channels
      .filter(c => c.visible && c.plot_id === plot(index)?.id).map(c => "CH" + c.index);
    // Keep the first legend complete, while leaving signals with different units in their own pane.
    const primary = visibleKeys(0);
    const secondary = visibleKeys(1);
    const g = window.Foc4310.GROUPS.find(g=>g.key===profile.operating_mode)||window.Foc4310.GROUPS[3];
    return [
      {
        id: "wb_main", presetGroup:g.id,
        name: g.shortName+"调试",
        tiles: [
          {
            id: "t_plot_main",
            type: "plot",
            title: plot(0)?.title || "全通道概览",
            x: 0,
            y: 0,
            w: 8,
            h: 4,
            z: 1,
            autoChannels: true,
            autoY: true,
            channels: primary,
            hiddenChannels: profile.channels.map(c=>"CH"+c.index).filter(key=>!primary.includes(key)),
            plotStyle: "line",
            yMin: -100,
            yMax: 100,
          },
          {
            id: "t_plot_cur",
            type: "plot",
            title: plot(1)?.title || "电流与电压矢量",
            x: 0,
            y: 4,
            w: 8,
            h: 4,
            z: 2,
            autoChannels: false,
            autoY: true,
            channels: secondary,
            plotStyle: "line",
            yMin: -2,
            yMax: 15,
          },
          {
            id: "t_modes",
            type: "mode_bar",
            title: "模式切换（切模式必失能）",
            x: 8,
            y: 0,
            w: 4,
            h: 2,
            z: 3,
          },
          {id:"t_group_controls",type:"preset",title:g.shortName+"参数",x:8,y:2,w:4,h:4,z:4},
          {id:"t_group_values",type:"value",title:"关键遥测",x:8,y:6,w:4,h:2,z:5,
            channels:commands.monitors[g.id].map(i=>"CH"+i)},
        ],
      },
    ];
  }

  function createWorkbenchController(deps) {
    const { getProfile, onPersist, showToast, sendFocCmd, switchVofaGroup, exportAllCsv } = deps;

    const cmdApi={send:sendFocCmd,toast:showToast,diag:deps.diagnostics};
    let lastGroup=null, lastPageKey="";
    let activePageId = null;
    let lastViewport = null;
    let topZ = 20;
    let ctxMenuEl = null;
    let modalEl = null;
    // Report groups do not select a motor mode. Only write from an explicit Send click.
    const tuning = [
      [[0x10,"电频率","Hz",-500,500],[0x11,"升频斜率","Hz/s",0.1,200],[0x13,"低频补偿","V",0,4]],
      [[0x64,"强拖目标","RPM",-1499,1499],[0x68,"强拖 Iq","A",0.1,1.2],[0x69,"升频斜率","RPM/s",1,100]],
      [[0x20,"Id 目标","A",-1.5,1.5],[0x21,"Iq 目标","A",-1.5,1.5],[0x44,"电流带宽","Hz",20,2000]],
      [[0x15,"目标转速","RPM",-1500,1500],[0x46,"速度 Kp","A/rpm",0,1],[0x47,"速度 Ki","A/(rpm·s)",0,5]],
      [[0x59,"位置 Kp","rpm/rad",10,5000],[0x5A,"限速","RPM",5,2000]],
      [[0x64,"无感目标","RPM",-1499,1499],[0x6A,"PLL Kp","",1,500],[0x6B,"PLL Ki","",100,30000]],
      [],[]
    ];
    const currentGroup = ()=>window.Foc4310.GROUPS.find(g=>g.key===getProfile().operating_mode);
    function openDiagnostics() {
      const pages=ensurePages();
      let page=pages.find(p=>p.id==="wb_4310");
      if (!page) {
        page={id:"wb_4310",name:"硬件调试",tiles:[
          ...[0,1].map(i=>({type:"plot",id:"diag_plot_"+i,x:0,y:i*4,w:7,h:4,z:i+1,
            title:i?"辅助信号":"主要信号",autoY:true,autoChannels:false,channels:[]})),
          {type:"hardware",id:"diag_hw",x:7,y:0,w:5,h:5,z:3,title:"启动与外设"},
          {type:"tuning",id:"diag_tuning",x:7,y:5,w:5,h:3,z:4,title:"分组调试"}
        ]};
        pages.push(page);
      }
      activePageId=page.id;
      render();
      save();
    }
    function updateHardware(report) {
      const r=report || deps.diagnostics.hardware();
      for (const el of document.querySelectorAll(".wb-hw-status")) {
        el.textContent=r.message;
        el.classList.toggle("warn",!!r.warning);
      }
      for (const el of document.querySelectorAll(".wb-hw-help")) {
        el.hidden=r.rows.length>0 && !r.boot;
        el.textContent=r.boot ? "板端尚未进入 App，暂时没有波形。先核对联合工程和校验记录，再重新连接 App 端口。" :
          "① 连接 JustFloat 串口，点击「读取硬件」。即使当前没有波形也能查询 R2。\n② 查看启动步骤、供电档位与中断频率。旧 App 可点「基础状态」。";
      }
      for (const el of document.querySelectorAll(".wb-hw-values")) {
        const items=r.rows.length ? r.rows : ["启动","驱动配置","板端组","PE7 WAKE","PE14 READY","PE15 nFAULT","TIM1 / MOE","ADC1 / 2","控制中断","VCC 设定","母线估算","编码器"].map(k=>[k,"—"]);
        el.innerHTML=items.map(([name,value])=>'<div><span>'+esc(name)+'</span><b>'+esc(value)+'</b></div>').join("");
      }
      const group=currentGroup();
      for (const btn of document.querySelectorAll(".wb-tune-send")) {
        btn.disabled = !group || r.group!==group.id || (r.flags&4096)!==0 || (r.flags&1023)!==1023 || r.warning || r.state===1 ||
          r.mode!==[1,8,2,3,5,9][group.id];
      }
    }
    function setupTuning(body) {
      const group=currentGroup();
      if (!group) return;
      body.classList.add("wb-board");
      const list=tuning[group.id];
      const hint = list.length ? "读取硬件后，板端组号与控制模式均匹配时可发送" : "标定组只读监视 · 启动与保存请使用控制页";
      body.innerHTML='<div class="wb-hw-line"><b>'+esc(group.name)+'</b><span>'+hint+'</span></div>';
      for (const [cmd,name,unit,min,max] of list) {
        const row=document.createElement("div");
        row.className="wb-tune-row";
        row.innerHTML='<label>'+esc(name)+' <small>'+esc(unit)+'</small></label><input type="number" step="any"><button class="btn wb-tune-send" disabled>发送</button>';
        const input=row.querySelector("input");
        Object.assign(input,{min,max,required:true,placeholder:min+" … "+max});
        input.setAttribute("aria-label",name);
        const b=row.querySelector("button");
        b.title="0x"+cmd.toString(16).toUpperCase();
        b.onclick=async()=>{
          updateHardware();
          if (b.disabled || !input.reportValidity()) return;
          const value=input.valueAsNumber;
          if (!Number.isFinite(value) || value<min || value>max) return;
          await sendFocCmd(cmd,value,name);
        };
        body.append(row);
      }
      if (!list.length) {
        const values=document.createElement("div");
        values.className="wb-val-grid";
        body.append(values);
      }
    }
    function ensurePages() {
      const prof = getProfile();
      if (!prof) return [];
      if (!Array.isArray(prof.workbench_pages) || prof.workbench_pages.length === 0) {
        prof.workbench_pages = createDefaultPages(prof);
      }
      const g=currentGroup();
      if (g && lastGroup!==g.key) {
        lastGroup=g.key;
        const pages=prof.workbench_pages;
        // Preserve R2 dashboards, including user edits, under their existing IDs.
        if(!pages.some(p=>p.presetGroup===g.id) && !pages.some(p=>p.id==="wb_group_"+g.id)){
          const page=createDefaultPages(prof)[0];
          page.id="wb_group_"+g.id;
          for(const t of page.tiles) t.id="preset_"+g.id+"_"+t.id;
          pages.unshift(page);
        }
        activePageId=localStorage.getItem("flux3.activePage."+g.key);
        lastViewport=null;
      }
      if (!activePageId || !prof.workbench_pages.some((p) => p.id === activePageId)) {
        activePageId = prof.workbench_pages[0].id;
      }
      if(g && lastPageKey!==g.key+"."+activePageId) {
        lastPageKey=g.key+"."+activePageId;
        localStorage.setItem("flux3.activePage."+g.key,activePageId);
      }
      return prof.workbench_pages;
    }

    function getActivePage() {
      const pages = ensurePages();
      return pages.find((p) => p.id === activePageId) || pages[0] || null;
    }

    function save() {
      if (onPersist) onPersist(false);
    }

    function closeContextMenu() {
      if (ctxMenuEl) {
        ctxMenuEl.style.display = "none";
        ctxMenuEl.innerHTML = "";
      }
    }

    function ensureContextMenu() {
      if (ctxMenuEl) return ctxMenuEl;
      ctxMenuEl = document.createElement("div");
      ctxMenuEl.className = "wb-ctx-menu";
      ctxMenuEl.style.display = "none";
      document.body.appendChild(ctxMenuEl);
      window.addEventListener("click", (e) => {
        if (ctxMenuEl && !ctxMenuEl.contains(e.target)) closeContextMenu();
      });
      window.addEventListener("keydown", (e) => {
        if (e.key === "Escape") {
          closeContextMenu();
          closeModal();
        }
      });
      return ctxMenuEl;
    }

    function showContextMenu(x, y, items) {
      const menu = ensureContextMenu();
      menu.innerHTML = "";
      items.forEach((it) => {
        if (it.sep) {
          const hr = document.createElement("div");
          hr.className = "wb-ctx-sep";
          menu.appendChild(hr);
          return;
        }
        const btn = document.createElement("button");
        btn.className = "wb-ctx-item" + (it.danger ? " danger" : "");
        const checkMark =
          it.checked === true ? "☑ " : it.checked === false ? "☐ " : "";
        btn.textContent = checkMark + it.label;
        btn.addEventListener("click", (e) => {
          e.stopPropagation();
          closeContextMenu();
          if (it.action) it.action();
        });
        menu.appendChild(btn);
      });
      menu.style.display = "flex";
      const mw = menu.offsetWidth || 210;
      const mh = menu.offsetHeight || 220;
      const left = Math.min(window.innerWidth - mw - 8, Math.max(8, x));
      const top = Math.min(window.innerHeight - mh - 8, Math.max(8, y));
      menu.style.left = left + "px";
      menu.style.top = top + "px";
    }

    function closeModal() {
      if (modalEl) modalEl.style.display = "none";
    }

    function openModal(title, bodyHtml, onSave) {
      if (!modalEl) {
        modalEl = document.createElement("div");
        modalEl.className = "modal-backdrop";
        modalEl.innerHTML = `
          <div class="modal-box" style="width:460px;max-width:92vw">
            <div class="modal-hdr">
              <span id="wbModalTitle">配置控件</span>
              <button class="btn btn-icon" id="wbModalClose">✕</button>
            </div>
            <div class="modal-body" id="wbModalBody" style="padding:12px;display:flex;flex-direction:column;gap:10px"></div>
            <div style="padding:10px 12px;border-top:1px solid var(--border);display:flex;justify-content:flex-end;gap:8px">
              <button class="btn" id="wbModalCancel">取消</button>
              <button class="btn btn-primary" id="wbModalOk">保存</button>
            </div>
          </div>`;
        document.body.appendChild(modalEl);
        modalEl.querySelector("#wbModalClose").onclick = closeModal;
        modalEl.querySelector("#wbModalCancel").onclick = closeModal;
      }
      modalEl.querySelector("#wbModalTitle").textContent = title;
      const body = modalEl.querySelector("#wbModalBody");
      body.innerHTML = bodyHtml;
      modalEl.querySelector("#wbModalOk").onclick = () => {
        if (onSave && onSave(body) === false) return;
        closeModal();
      };
      modalEl.style.display = "flex";
    }

    function getAllAvailableChannels() {
      const prof = getProfile();
      const map = new Map();
      if (prof && Array.isArray(prof.channels)) {
        prof.channels.forEach((c) => {
          map.set(`CH${c.index}`, {
            key: `CH${c.index}`,
            name: c.name || `CH${c.index}`,
            unit: c.unit || "",
            color: c.color || "#38BDF8",
          });
        });
      }
      if (lastViewport && Array.isArray(lastViewport.traces)) {
        lastViewport.traces.forEach((tr) => {
          if (!map.has(tr.key)) {
            map.set(tr.key, {
              key: tr.key,
              name: tr.label || tr.key,
              unit: "",
              color: tr.color || "#38BDF8",
            });
          }
        });
      }
      if (prof && Array.isArray(prof.math_channels)) {
        prof.math_channels.forEach((m) => {
          map.set(m.id, {
            key: m.id,
            name: `∑ ${m.name}`,
            unit: m.unit || "",
            color: m.color || "#EC4899",
          });
        });
      }
      return Array.from(map.values());
    }

    function editCommand(tile,start=null,kindHint) {
      const target=getActivePage();
      commands.editor(tile,start,spec=>{
        if(tile) {
          Object.assign(tile,spec);
          tile.x=Math.min(tile.x,GRID_COLS-tile.w);tile.y=Math.min(tile.y,GRID_ROWS-tile.h);
          tile.z=++topZ;
        }
        else {
          let page=target;
          const w=spec.w,h=spec.h;
          let free=null;
          for(let y=0;y<=GRID_ROWS-h&&!free;y++) for(let x=0;x<=GRID_COLS-w;x++){
            if(page.tiles.every(t=>x+w<=t.x||x>=t.x+t.w||y+h<=t.y||y>=t.y+t.h)){
              free={x,y}; break;
            }
          }
          if(!free){
            const pages=ensurePages();
            page={id:uid("wb"),name:"自定义 "+(pages.length+1),tiles:[]};
            pages.push(page);
            activePageId=page.id;
            free={x:0,y:0};
            showToast("当前页已满，已为控件新建工作页");
          }
          page.tiles.push({...spec,...free,w,h,id:uid("t"),z:++topZ});
        }
        render(); save();
      },kindHint,getAllAvailableChannels());
    }
    function addTile(type, gx, gy) {
      const page = getActivePage();
      if (!page) return;
      topZ += 1;
      const base = {
        id: uid("t"),
        type,
        x: clamp(Math.round(gx ?? 0), 0, GRID_COLS - 2),
        y: clamp(Math.round(gy ?? 0), 0, GRID_ROWS - 2),
        z: topZ,
      };
      let tile;
      if (type === "plot") {
        tile = {
          ...base,
          title: "自定义波形图",
          w: 6,
          h: 4,
          autoChannels: true,
          autoY: true,
          channels: ["CH0", "CH1"],
          plotStyle: "line",
          yMin: -10,
          yMax: 10,
        };
      } else if (type === "value") {
        tile = {
          ...base,
          title: "数值监视卡",
          w: 3,
          h: 2,
          channels: ["CH0", "CH1", "CH2", "CH3"],
        };
      } else if (type === "gauge") {
        tile = {
          ...base,
          title: "圆弧表盘",
          w: 2,
          h: 2,
          channel: "CH1",
          min: -1500,
          max: 1500,
          unit: "RPM",
          decimals: 1,
        };
      } else if (type === "slider") {
        tile = {
          ...base,
          title: "自定义滑条 (0x15)",
          w: 4,
          h: 2,
          cmdId: 0x15,
          min: -1000,
          max: 1000,
          step: 10,
          value: 0,
          unit: "",
        };
      } else if (type === "button") {
        tile = {
          ...base,
          title: "快捷指令按钮",
          w: 2,
          h: 1,
          cmdId: 0x05,
          value: 0,
          btnLabel: "电流零点校准 (0x05)",
          variant: "primary",
        };
      } else if (type === "mode_bar") {
        tile = {
          ...base,
          title: "模式切换（切模式必失能）",
          w: 4,
          h: 2,
        };
      } else if(type==="preset"){
        tile={...base,title:currentGroup().shortName+"参数",w:4,h:4};
      } else if (type==="hardware" || type==="tuning") {
        tile={...base,title:type==="hardware"?"启动与外设":"分组调试",w:5,h:type==="hardware"?5:3};
      } else if (type === "terminal") {
        tile = {
          ...base,
          title: "串口指令日志",
          w: 4,
          h: 3,
        };
      } else {
        return;
      }
      tile.x = clamp(tile.x, 0, GRID_COLS - tile.w);
      tile.y = clamp(tile.y, 0, GRID_ROWS - tile.h);
      page.tiles.push(tile);
      render();
      save();
      showToast(`已添加控件: ${tile.title}`);
    }

    function openChannelPickerModal(tile) {
      const all = getAllAvailableChannels();
      const hiddenSet = new Set(tile.hiddenChannels || []);
      const enabledMath = new Set([...(tile.mathShown || []),
        ...(getProfile().math_channels || []).filter(m => m.visible).map(m => m.id)]);
      const candidates = tile.autoChannels ? all.map(c => c.key)
        .filter(k => k.startsWith("CH") || enabledMath.has(k)) : tile.channels || [];
      const curSet = new Set(candidates.filter(k => !hiddenSet.has(k)));
      const html = `
        <div style="display:flex;align-items:center;justify-content:space-between;gap:8px">
          <span class="tb-label">勾选要显示的通道（不勾选的隐藏，且不参与居中缩放）：</span>
          <div style="display:flex;gap:4px">
            <button type="button" class="btn" id="wbChSelAll" style="height:22px;padding:0 7px;font-size:11px">全选</button>
            <button type="button" class="btn" id="wbChSelNone" style="height:22px;padding:0 7px;font-size:11px">全不选</button>
          </div>
        </div>
        <div style="display:grid;grid-template-columns:repeat(2,1fr);gap:6px;max-height:280px;overflow-y:auto;padding:4px">
          ${all
            .map(
              (c) => `<label style="display:flex;align-items:center;gap:6px;padding:4px 6px;border:1px solid var(--border);border-radius:4px;cursor:pointer">
                <input type="checkbox" value="${esc(c.key)}" ${curSet.has(c.key) ? "checked" : ""} />
                <span style="width:10px;height:10px;border-radius:50%;background:${esc(c.color)};flex-shrink:0"></span>
                <span class="mono" style="font-size:11px;color:var(--text-secondary)">${esc(c.key)}</span>
                <span style="font-size:12px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap">${esc(c.name)}</span>
              </label>`
            )
            .join("")}
        </div>`;
      openModal(`通道显示选择 — ${tile.title}`, html, (body) => {
        const picked = Array.from(body.querySelectorAll("input:checked")).map((i) => i.value);
        const pickedSet = new Set(picked);
        if (tile.type === "plot" && tile.autoChannels) {
          tile.hiddenChannels = all.map((c) => c.key).filter((k) => !pickedSet.has(k));
          tile.mathShown = picked.filter(k => !k.startsWith("CH"));
        } else {
          tile.channels = picked;
          tile.hiddenChannels = [];
        }
        render();
        save();
      });
      if (modalEl) {
        const bAll = modalEl.querySelector("#wbChSelAll");
        const bNone = modalEl.querySelector("#wbChSelNone");
        if (bAll) {
          bAll.onclick = () =>
            modalEl.querySelectorAll('#wbModalBody input[type="checkbox"]').forEach((c) => (c.checked = true));
        }
        if (bNone) {
          bNone.onclick = () =>
            modalEl.querySelectorAll('#wbModalBody input[type="checkbox"]').forEach((c) => (c.checked = false));
        }
      }
    }

    function openTileConfigModal(tile, chart) {
      if (tile.type==="command" || tile.type==="gauge") return editCommand(tile);
      if (tile.type === "plot") {
        const settings = chart.getSettings();
        tile.autoY = settings.autoY;
        tile.yMin = settings.yMin ?? tile.yMin;
        tile.yMax = settings.yMax ?? tile.yMax;
        const html = `
          <div class="field-col"><span class="tb-label">标题</span><input type="text" id="wbcTitle" value="${esc(tile.title)}" /></div>
          <label style="display:flex;align-items:center;gap:6px"><input type="checkbox" id="wbcAutoCh" ${tile.autoChannels ? "checked" : ""} /><span>在图例中列出全部采集通道</span></label>
          <label style="display:flex;align-items:center;gap:6px"><input type="checkbox" id="wbcAutoY" ${tile.autoY ? "checked" : ""} /><span>自适应波形（动态 Y 轴）</span></label>
          <div class="form-grid-2">
            <div class="field-col"><span class="tb-label">固定 Y 下限</span><input type="number" id="wbcYmin" class="mono" step="any" value="${tile.yMin ?? -10}" /></div>
            <div class="field-col"><span class="tb-label">固定 Y 上限</span><input type="number" id="wbcYmax" class="mono" step="any" value="${tile.yMax ?? 10}" /></div>
          </div>`;
        openModal("配置波形图", html, (b) => {
          const autoY = b.querySelector("#wbcAutoY").checked;
          const lo = b.querySelector("#wbcYmin").valueAsNumber;
          const hi = b.querySelector("#wbcYmax").valueAsNumber;
          if (!autoY && !(Number.isFinite(lo) && Number.isFinite(hi) && lo < hi)) {
            showToast("固定范围需要两个数值，且下限必须小于上限");
            return false;
          }
          tile.title = b.querySelector("#wbcTitle").value.trim() || "波形图";
          tile.autoChannels = b.querySelector("#wbcAutoCh").checked;
          const changed = autoY !== tile.autoY || lo !== tile.yMin || hi !== tile.yMax;
          tile.autoY = autoY;
          if (lo < hi) {
            tile.yMin = lo;
            tile.yMax = hi;
          }
          if (changed) deps.scopeGroup.configure(tile, {
            autoY, yMin:tile.yMin, yMax:tile.yMax, axes:null
          });
          render();
          save();
        });
      } else if (tile.type === "slider") {
        const html = `
          <div class="field-col"><span class="tb-label">标题</span><input type="text" id="wbcTitle" value="${esc(tile.title)}" /></div>
          <div class="form-grid-2">
            <div class="field-col"><span class="tb-label">命令号 (HEX, 如 0x15)</span><input type="text" id="wbcCmd" class="mono" value="0x${(tile.cmdId || 0x15).toString(16).toUpperCase().padStart(2, "0")}" /></div>
            <div class="field-col"><span class="tb-label">单位</span><input type="text" id="wbcUnit" value="${esc(tile.unit || "")}" /></div>
            <div class="field-col"><span class="tb-label">最小值</span><input type="number" id="wbcMin" class="mono" step="any" value="${tile.min ?? 0}" /></div>
            <div class="field-col"><span class="tb-label">最大值</span><input type="number" id="wbcMax" class="mono" step="any" value="${tile.max ?? 100}" /></div>
            <div class="field-col"><span class="tb-label">步进 Step</span><input type="number" id="wbcStep" class="mono" step="any" value="${tile.step ?? 1}" /></div>
          </div>`;
        openModal("配置参数滑条", html, (b) => {
          tile.title = b.querySelector("#wbcTitle").value.trim() || "参数滑条";
          tile.cmdId = parseInt(b.querySelector("#wbcCmd").value.trim(), 16) || 0x15;
          tile.unit = b.querySelector("#wbcUnit").value.trim();
          tile.min = parseFloat(b.querySelector("#wbcMin").value) || 0;
          tile.max = parseFloat(b.querySelector("#wbcMax").value) || 100;
          tile.step = parseFloat(b.querySelector("#wbcStep").value) || 1;
          render();
          save();
        });
      } else if (tile.type === "button") {
        const html = `
          <div class="field-col"><span class="tb-label">按钮文字</span><input type="text" id="wbcLbl" value="${esc(tile.btnLabel || tile.title)}" /></div>
          <div class="form-grid-2">
            <div class="field-col"><span class="tb-label">命令号 (HEX, 如 0x54)</span><input type="text" id="wbcCmd" class="mono" value="0x${(tile.cmdId || 0x05).toString(16).toUpperCase().padStart(2, "0")}" /></div>
            <div class="field-col"><span class="tb-label">发送浮点值</span><input type="number" id="wbcVal" class="mono" step="any" value="${tile.value ?? 0}" /></div>
          </div>`;
        openModal("配置指令按钮", html, (b) => {
          const lbl = b.querySelector("#wbcLbl").value.trim() || "发送指令";
          tile.btnLabel = lbl;
          tile.title = lbl;
          tile.cmdId = parseInt(b.querySelector("#wbcCmd").value.trim(), 16) || 0x05;
          tile.value = parseFloat(b.querySelector("#wbcVal").value) || 0;
          render();
          save();
        });
      } else if (tile.type === "value") {
        openChannelPickerModal(tile);
      } else {
        const name = window.prompt("重命名控件:", tile.title);
        if (name && name.trim()) {
          tile.title = name.trim();
          render();
          save();
        }
      }
    }

    function openTileContextMenu(tile, x, y, tileEl) {
      const page = getActivePage();
      const items = [];
      if (tile.type === "plot") {
        items.push({
          label: "图例列出全部采集通道",
          checked: !!tile.autoChannels,
          action: () => {
            tile.autoChannels = !tile.autoChannels;
            render();
            save();
            showToast(tile.autoChannels ? "图例已展开" : "图例仅保留已绑定或选过的通道");
          },
        });
        items.push(
          { label: "选择通道…", action: () => deps.scopeGroup.openChannels(tileEl.chart) },
          { label: "全部适应", action: () => tileEl.chart.fit() },
          { label: "保存全部通道 CSV…", action: exportAllCsv },
          { label: "导出本图 PNG", action: () => tileEl.chart.exportPng() },
          { sep: true }
        );
      }
      items.push({
        label: "配置控件属性…",
        action: () => openTileConfigModal(tile, tileEl.chart),
      });
      items.push({label:"设置尺寸…",action:()=>{
        const minH=tile.type==="plot"?2:1;
        openModal("设置尺寸 · 工作台 12 × 8 格",'<div class="form-grid-2"><label>宽度<input id="wbCols" step="any" type="number" min="2" max="12" value="'+tile.w+'"></label><label>高度<input id="wbRows" step="any" type="number" min="'+minH+'" max="8" value="'+tile.h+'"></label></div>',body=>{
          const w=body.querySelector("#wbCols").valueAsNumber,h=body.querySelector("#wbRows").valueAsNumber;
          if(!Number.isFinite(w)||!Number.isFinite(h)||w<2||w>12||h<minH||h>8){showToast("请检查宽高范围");return false;}
          Object.assign(tile,{w,h,x:Math.min(tile.x,12-w),y:Math.min(tile.y,8-h),z:++topZ});
          render();save();
        });
      }});
      items.push({
        label: "复制控件",
        action: () => {
          topZ += 1;
          const copy = JSON.parse(JSON.stringify(tile));
          copy.id = uid("t");
          copy.x = clamp(tile.x + 1, 0, GRID_COLS - tile.w);
          copy.y = clamp(tile.y + 1, 0, GRID_ROWS - tile.h);
          copy.z = topZ;
          page.tiles.push(copy);
          render();
          save();
        },
      });
      items.push({
        label: "删除控件",
        danger: true,
        action: () => {
          page.tiles = page.tiles.filter((t) => t.id !== tile.id);
          render();
          save();
        },
      });

      showContextMenu(x, y, items);
    }

    function openBlankContextMenu(e, gridEl) {
      const rect = gridEl.getBoundingClientRect();
      const gx = ((e.clientX - rect.left) / Math.max(1, rect.width)) * GRID_COLS;
      const gy = ((e.clientY - rect.top) / Math.max(1, rect.height)) * GRID_ROWS;
      showContextMenu(e.clientX, e.clientY, [
        { label: "+ 自定义发送字节",action:()=>editCommand(null) },
        { label: "+ 从固件指令库添加",action:()=>editCommand(null,0x57) },
        { label: "+ 当前组参数面板",action:()=>addTile("preset",gx,gy) },
        { label: "+ 4310 启动与外设", action: () => addTile("hardware",gx,gy) },
        { label: "+ 4310 分组调试", action: () => addTile("tuning",gx,gy) },
        { label: "+ 添加实时波形图 (Plot)", action: () => addTile("plot", gx, gy) },
        { label: "+ 添加数值监视卡 (Value)", action: () => addTile("value", gx, gy) },
        { label: "+ 添加圆弧表盘 (Gauge)", action: () => editCommand(null,null,"gauge") },
        { sep: true },
        { label: "+ 添加开关",action:()=>editCommand(null,0x32,"toggle") },
        { label: "+ 添加参数滑条 (Slider)", action: () => editCommand(null,0x15,"slider") },
        { label: "+ 添加快捷指令按钮 (Button)", action: () => editCommand(null,0x02,"button") },
        { label: "+ 添加模式切换组 (Mode Bar)", action: () => addTile("mode_bar", gx, gy) },
        { label: "+ 添加串口日志窗 (Terminal)", action: () => addTile("terminal", gx, gy) },
        { sep: true },
        {
          label: "重置为 4310 默认工作台",
          danger: true,
          action: () => {
            if (!window.confirm("重置本组所有工作页及自定义控件？")) return;
            const prof = getProfile();
            prof.workbench_pages = createDefaultPages(prof);
            activePageId = prof.workbench_pages[0].id;
            render();
            save();
          },
        },
      ]);
    }

    function bindDragAndResize(tile, tileEl, gridEl) {
      const hdr = tileEl.querySelector(".wb-tile-hdr, .sc-tools");

      tileEl.addEventListener("mousedown", (e) => {
        if (getProfile().layout_locked || e.button !== 0) return;
        tile.z = ++topZ;
        tileEl.style.zIndex = String(tile.z);
      });

      function begin(e) {
        if (getProfile().layout_locked || tileEl.chart?.expanded || e.button !== 0 || !e.isPrimary) return;
        if (e.target.closest("button,input,select,textarea,label,[contenteditable]")) return;
        const edge = e.currentTarget.dataset.edge || "move";
        const cellW = gridEl.clientWidth / GRID_COLS, cellH = gridEl.clientHeight / GRID_ROWS;
        const hud = tileEl.querySelector(".wb-size-hud");
        const pending = { ...tile, z: topZ + 1 };
        const peers=getActivePage().tiles.filter(t=>t!==tile);
        const guides=["x","y"].map(axis=>{
          const line=document.createElement("div");
          line.className="wb-guide wb-guide-"+axis;
          line.hidden=true;
          gridEl.append(line);
          return line;
        });
        gridEl.classList.add("is-editing");
        tileEl.classList.add("is-adjusting");
        function draw(rect) {
          applyTileGeom(rect, tileEl);
          hud.textContent = Math.round(rect.w*cellW-6)+" × "+Math.round(rect.h*cellH-6)+" px";
          if (tile.type==="command") {
            const body=tileEl.querySelector(".cmd-tile");
            body?.classList.toggle("cmd-short",rect.h<=1.25);
          }
          if (edge !== "move") {
            tileEl.chart?.scheduleRender();
            if (tile.type === "gauge") renderGaugeTile(tile, tileEl);
          }
        }
        draw(pending);
        window.FluxLayout.track(e, (dx, dy, keys) => {
          const {rect:next,gx,gy} = window.FluxLayout.freeRect(tile,edge,dx,dy,cellW,cellH,peers,keys);
          guides[0].hidden=gx==null;
          guides[1].hidden=gy==null;
          if (gx!=null) guides[0].style.left=gx*cellW+"px";
          if (gy!=null) guides[1].style.top=gy*cellH+"px";
          if (Object.keys(next).every(k => next[k] === pending[k])) return;
          Object.assign(pending, next);
          draw(pending);
        }, commit => {
          guides.forEach(line=>line.remove());
          gridEl.classList.remove("is-editing");
          tileEl.classList.remove("is-adjusting");
          if (commit && !getProfile().layout_locked) {
            const { x, y, w, h } = pending;
            const changed = x !== tile.x || y !== tile.y || w !== tile.w || h !== tile.h;
            Object.assign(tile, { x, y, w, h, z: ++topZ });
            if (changed) deps.saveLayout();
          }
          if (tileEl.isConnected) draw(tile);
        });
      }
      hdr?.addEventListener("pointerdown", begin);
      for (const grip of tileEl.querySelectorAll(".wb-tile-resize")) {
        grip.addEventListener("pointerdown", begin);
      }
    }

    function applyTileGeom(tile, el) {
      el.style.left = `calc(${(tile.x / GRID_COLS) * 100}% + 3px)`;
      el.style.top = `calc(${(tile.y / GRID_ROWS) * 100}% + 3px)`;
      el.style.width = `calc(${(tile.w / GRID_COLS) * 100}% - 6px)`;
      el.style.height = `calc(${(tile.h / GRID_ROWS) * 100}% - 6px)`;
      el.style.zIndex = String(tile.z || 1);
    }

    function renderGaugeTile(tile, tileEl) {
      const cvs = tileEl.querySelector("canvas");
      if (!cvs) return;
      const dpr = window.devicePixelRatio || 1;
      const w = Math.max(40, cvs.clientWidth || 40);
      const h = Math.max(40, cvs.clientHeight || 40);
      if (cvs.width !== Math.floor(w * dpr) || cvs.height !== Math.floor(h * dpr)) {
        cvs.width = Math.floor(w * dpr);
        cvs.height = Math.floor(h * dpr);
      }
      const ctx = cvs.getContext("2d");
      ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
      ctx.clearRect(0, 0, w, h);

      const tc = themeColors();
      const val =
        lastViewport && lastViewport.channel_vals
          ? Number(lastViewport.channel_vals[tile.channel])
          : NaN;
      const min = Number(tile.min ?? 0);
      const max = Number(tile.max ?? 100);
      const ratio = Number.isFinite(val) ? clamp((val - min) / Math.max(1e-6, max - min), 0, 1) : 0;

      const ink=tile.color||tc.accent,reading=Number.isFinite(val)?val.toFixed(tile.decimals??1):"—";
      cvs.setAttribute("aria-label",tile.title+" "+reading+" "+(tile.unit||""));
      if(tile.kind==="bar"||tile.kind==="readout"||h<72){
        ctx.font="bold "+Math.max(12,Math.min(52,h*.36))+"px Consolas";
        ctx.textAlign="center";ctx.textBaseline="middle";ctx.fillStyle=ink;
        ctx.fillText(reading+" "+(tile.unit||""),w/2,h*(tile.kind==="bar"?.38:.5),w-10);
        if(tile.kind==="bar"){
          ctx.fillStyle=tc.gridMajor;ctx.fillRect(12,h*.73,w-24,7);
          ctx.fillStyle=ink;ctx.fillRect(12,h*.73,(w-24)*ratio,7);
        }
        return;
      }
      const cx = w / 2;
      const cy = h * 0.54;
      const r = Math.max(18, Math.min(w * 0.42, h * 0.46));
      const a0 = Math.PI * 0.75;
      const a1 = Math.PI * 2.25;

      ctx.lineWidth = Math.max(6, r * 0.16);
      ctx.lineCap = "round";
      ctx.strokeStyle = tc.gridMajor;
      ctx.beginPath();
      ctx.arc(cx, cy, r, a0, a1);
      ctx.stroke();

      ctx.strokeStyle = ink;
      ctx.beginPath();
      ctx.arc(cx, cy, r, a0, a0 + (a1 - a0) * ratio);
      ctx.stroke();

      ctx.lineWidth=1;ctx.strokeStyle=tc.textSec;
      for(let i=0;i<=40;i++){
        const a=a0+(a1-a0)*i/40, len=(i%5?.78:.7)*r;
        ctx.beginPath();ctx.moveTo(cx+len*Math.cos(a),cy+len*Math.sin(a));ctx.lineTo(cx+r*.86*Math.cos(a),cy+r*.86*Math.sin(a));ctx.stroke();
      }
      ctx.textAlign="center";ctx.fillStyle=tc.textSec;ctx.font="11px Consolas";
      ctx.fillText(String(min),cx-r*.7,cy+r*.88,w*.29);
      ctx.fillText(String(max),cx+r*.7,cy+r*.88,w*.29);
      ctx.fillStyle = tc.text;
      ctx.font = `700 ${Math.max(13, Math.round(r * 0.36))}px "JetBrains Mono", Consolas, monospace`;
      ctx.textAlign = "center";
      ctx.textBaseline = "middle";
      ctx.fillText(reading,cx,cy,r*1.3);

      ctx.fillStyle = tc.textSec;
      ctx.font = '11px "Segoe UI", sans-serif';
      ctx.fillText(tile.unit || tile.channel || "", cx, cy + r * 0.45);
    }

    function renderValueTile(tile, tileEl) {
      const box = tileEl.querySelector(".wb-val-grid");
      if (!box) return;
      const prof = getProfile();
      const vals = (lastViewport && lastViewport.channel_vals) || {};
      const chMap = new Map();
      if (prof && Array.isArray(prof.channels)) {
        prof.channels.forEach((c) => chMap.set(`CH${c.index}`, c));
      }
      box.innerHTML = (tile.channels || [])
        .map((k) => {
          const meta = chMap.get(k);
          const name = meta ? meta.name : k;
          const unit = meta ? meta.unit : "";
          const col = meta ? meta.color : "#38BDF8";
          const v = vals[k];
          const vs = Number.isFinite(v) ? esc(meta?.enum_map?.[v]?.label??v.toFixed(meta?.decimals??2)) : "--";
          return `<div class="wb-val-item">
            <div class="wb-val-lbl"><i style="background:${esc(col)}"></i><span>${esc(name)}</span></div>
            <div class="wb-val-num mono">${vs}<small>${esc(unit)}</small></div>
          </div>`;
        })
        .join("");
    }

    function buildTileElement(tile, gridEl) {
      const el = document.createElement("div");
      el.className = `wb-tile wb-tile-${tile.type}`;
      el.dataset.tileId = tile.id;
      applyTileGeom(tile, el);

      el.innerHTML = `
        <div class="wb-tile-hdr">
          <span class="wb-tile-title">${esc(tile.title)}</span>
          <button class="wb-tile-menu-btn" title="右键或点击打开配置菜单">⋮</button>
        </div>
        <div class="wb-tile-body"></div>
        <div class="wb-size-hud mono" aria-hidden="true"></div>
        ${["n","e","s","w","nw","ne","sw","se"].map(edge =>
          '<div class="wb-tile-resize" data-edge="' + edge + '" title="拖动调大小 · Alt 关闭吸附 · Shift 按格 · Esc 取消"></div>'
        ).join("")}`;

      const body = el.querySelector(".wb-tile-body");

      if (tile.type === "plot") {
        if (tile.id.startsWith("diag_plot_")) {
          const i=Number(tile.id.endsWith("_1"));
          const g=currentGroup();
          const plot=g?.plots[i] || g?.plots[0];
          if (plot) {
            tile.title=plot.title;
            tile.channels=g.channels.flatMap((c,k)=>c[3] && c[4]===plot.id ? ["CH"+k] : []);
          }
        }
        el.chart = deps.scopeGroup.mount(body, tile, "workbench");
        // Let the shared chart's toolbar double as the workbench drag handle.
        const menu = el.querySelector(".wb-tile-menu-btn");
        menu.title = "工作台控件设置 · " + (tile.autoChannels ? "自动接入通道" : "手动选择通道");
        menu.setAttribute("aria-label", "工作台控件设置");
        body.querySelector(".sc-tools").prepend(menu);
        el.querySelector(".wb-tile-hdr").remove();
      } else if (tile.type === "command") {
        commands.attach(body,tile,cmdApi);
      } else if (tile.type === "preset") {
        commands.preset(body,currentGroup()||window.Foc4310.GROUPS[3],cmdApi);
      } else if (tile.type === "hardware") {
        body.classList.add("wb-board");
        body.innerHTML='<div class="wb-hw-line"><button class="btn btn-primary wb-read-hw">读取硬件</button><button class="btn wb-base-status">基础状态</button><button class="btn wb-idle">IDLE / 解锁</button></div><strong class="wb-hw-status"></strong><div class="wb-hw-values"></div><div class="wb-hw-help"></div><small>R2 固件 · VCC 为寄存器档位，母线值由 ADC 换算。基础状态兼容上一版。</small>';
        body.querySelector(".wb-read-hw").onclick=()=>deps.diagnostics.queryHardware();
        body.querySelector(".wb-base-status").onclick=()=>document.getElementById("btnFocQueryStatus").click();
        body.querySelector(".wb-idle").onclick=()=>{
          if(window.confirm("已排除故障并确认可以解除急停锁存？将切回 IDLE，不启动电机。")) sendFocCmd(0x03,0,"IDLE");
        };
      } else if (tile.type === "tuning") {
        setupTuning(body);
      } else if (tile.type === "value") {
        body.innerHTML = `<div class="wb-val-grid"></div>`;
      } else if (tile.type === "gauge") {
        body.innerHTML = `<div class="wb-gauge-wrap"><canvas></canvas></div>`;
      } else if (tile.type === "slider") {
        const min = tile.min ?? 0;
        const max = tile.max ?? 100;
        const step = tile.step ?? 1;
        const val = tile.value ?? 0;
        body.innerHTML = `
          <div class="wb-slider-box">
            <div style="display:flex;align-items:center;justify-content:space-between;gap:6px">
              <span class="mono tb-label">CMD 0x${(tile.cmdId || 0x15).toString(16).toUpperCase().padStart(2, "0")}</span>
              <div style="display:flex;align-items:center;gap:5px">
                <input type="number" class="mono wb-sl-num" value="${val}" min="${min}" max="${max}" step="${step}" style="width:74px" />
                <span class="tb-label">${esc(tile.unit || "")}</span>
                <button class="btn wb-sl-zero" style="height:22px;padding:0 7px;font-size:11px">归零</button>
              </div>
            </div>
            <input type="range" class="wb-sl-rng" min="${min}" max="${max}" step="${step}" value="${val}" style="width:100%;accent-color:var(--accent)" />
          </div>`;
        const rng = body.querySelector(".wb-sl-rng");
        const num = body.querySelector(".wb-sl-num");
        const btnZero = body.querySelector(".wb-sl-zero");
        const commit = (v) => {
          if (!Number.isFinite(parseFloat(v))) return showToast("参数不能为空");
          let n = clamp(parseFloat(v), min, max);
          if (tile.cmdId === 0x20 || tile.cmdId === 0x21 || tile.cmdId === 0x68) {
            n = clamp(n, -1.5, 1.5);
          }
          tile.value = n;
          rng.value = String(n);
          num.value = String(n);
          commands.dispatch(tile.cmdId,n,cmdApi);
        };
        rng.addEventListener("input", () => (num.value = rng.value));
        rng.addEventListener("change", () => commit(rng.value));
        num.addEventListener("keydown", (e) => {
          if (e.key === "Enter") commit(num.value);
        });
        btnZero.addEventListener("click", () => commit(0));
      } else if (tile.type === "button") {
        body.innerHTML = `
          <div style="padding:6px;height:100%;display:flex;align-items:center">
            <button class="btn btn-primary wb-cmd-btn" style="width:100%;height:100%;font-size:12.5px">${esc(tile.btnLabel || tile.title)}</button>
          </div>`;
        body.querySelector(".wb-cmd-btn").addEventListener("click", () => {
          commands.dispatch(tile.cmdId ?? 0x05, tile.value ?? 0, cmdApi);
        });
      } else if (tile.type === "mode_bar") {
        const modes = [
          { cmd: 0x03, lbl: "IDLE", grp: null },
          { cmd: 0x04, lbl: "V/F", grp: 0 },
          { cmd: 0x63, lbl: "I/F", grp: 1 },
          { cmd: 0x07, lbl: "电流环", grp: 2 },
          { cmd: 0x08, lbl: "速度环", grp: 3 },
          { cmd: 0x09, lbl: "位置环", grp: 4 },
          { cmd: 0x66, lbl: "无感", grp: 5 },
          { cmd: 0x54, lbl: "一键标定", grp: 6 },
        ];
        body.innerHTML = `<div class="wb-mode-grid">
          ${modes
            .map(
              (m) =>
                `<button class="btn wb-mode-item" data-cmd="${m.cmd}" data-grp="${m.grp ?? ""}">${m.lbl}</button>`
            )
            .join("")}
        </div>`;
        body.querySelectorAll(".wb-mode-item").forEach((b) => {
          b.addEventListener("click", async () => {
            const cmd = parseInt(b.dataset.cmd, 10);
            const grp = b.dataset.grp !== "" ? parseInt(b.dataset.grp, 10) : null;
            if (cmd === 0x54 && !window.confirm("一键标定会驱动电机旋转，请确认空载安全！继续？")) return;
            if (!sendFocCmd || !await sendFocCmd(cmd, cmd === 0x54 ? 1 : 0, b.textContent)) return;
            if (grp !== null && document.getElementById("focChkAutoGrp")?.checked && switchVofaGroup) await switchVofaGroup(grp, true);
          });
        });
      } else if (tile.type === "terminal") {
        body.innerHTML = `<div class="wb-term-box mono">实时指令与串口文本将显示在「终端」页，此处可右键快速添加指令控件。</div>`;
      }

      // Context menu trigger (right-click anywhere on tile OR click ⋮ button)
      el.addEventListener("contextmenu", (e) => {
        if (e.target.closest(".sc-chart")) return;
        e.preventDefault();
        e.stopPropagation();
        openTileContextMenu(tile, e.clientX, e.clientY, el);
      });
      el.querySelector(".wb-tile-menu-btn").addEventListener("click", (e) => {
        e.stopPropagation();
        const r = e.currentTarget.getBoundingClientRect();
        openTileContextMenu(tile, r.left, r.bottom + 4, el);
      });

      bindDragAndResize(tile, el, gridEl);
      return el;
    }

    function renderTabs() {
      const sel=document.getElementById("wbWorkspace");
      if(sel) {
        if (!sel.options.length) for(const g of window.Foc4310.GROUPS)sel.add(new Option(g.id+" · "+g.shortName,g.id));
        sel.value=currentGroup()?.id??"";
      }
      const bar = document.getElementById("wbPageTabs");
      if (!bar) return;
      const pages = ensurePages();
      bar.innerHTML = pages
        .map(
          (p) =>
            `<button class="wb-page-tab ${p.id === activePageId ? "active" : ""}" data-wb-page="${esc(p.id)}">${esc(p.name)}</button>`
        )
        .join("");
      const activeTab=bar.querySelector(".active");
      if(activeTab) bar.scrollLeft=Math.max(0,activeTab.offsetLeft-bar.firstElementChild.offsetLeft+activeTab.offsetWidth-bar.clientWidth);
      bar.querySelectorAll("[data-wb-page]").forEach((btn) => {
        btn.addEventListener("click", () => {
          activePageId = btn.dataset.wbPage;
          render();
        });
        btn.addEventListener("dblclick", () => {
          const pg = pages.find((x) => x.id === btn.dataset.wbPage);
          if (!pg) return;
          const nn = window.prompt("重命名工作台页面:", pg.name);
          if (nn && nn.trim()) {
            pg.name = nn.trim();
            renderTabs();
            save();
          }
        });
      });
    }

    function render() {
      renderTabs();
      const gridEl = document.getElementById("wbGridCanvas");
      if (!gridEl) return;
      const page = getActivePage();
      deps.scopeGroup.removePage("workbench");
      gridEl.innerHTML = "";
      if (!page) return;
      page.tiles.forEach((tile) => {
        topZ = Math.max(topZ, tile.z || 1);
        const el = buildTileElement(tile, gridEl);
        gridEl.appendChild(el);
      });
      updateHardware();
      refreshData(lastViewport);
    }

    function refreshData(vp) {
      if (vp) lastViewport = vp;
      const gridEl = document.getElementById("wbGridCanvas");
      if (!gridEl) return;
      const page = getActivePage();
      if (!page) return;
      for (const tile of page.tiles) {
        const el = gridEl.querySelector(`[data-tile-id="${tile.id}"]`);
        if (!el) continue;
        if (tile.type === "plot") deps.scopeGroup.draw(el.chart, lastViewport);
        else if (tile.type === "gauge") renderGaugeTile(tile, el);
        else if (tile.type === "value") renderValueTile(tile, el);
        else if (tile.type==="tuning" && el.querySelector(".wb-val-grid")) {
          renderValueTile({channels:currentGroup().id===6 ? ["CH0","CH1","CH2","CH3"] : ["CH0","CH1","CH5","CH6"]},el);
        }
      }
    }

    function initDom() {
      const gridEl = document.getElementById("wbGridCanvas");
      if (gridEl) {
        gridEl.addEventListener("contextmenu", (e) => {
          if (e.target.closest(".wb-tile")) return;
          e.preventDefault();
          openBlankContextMenu(e, gridEl);
        });
      }

      document.getElementById("wbWorkspace").onchange=async e=>{
        const select=e.target;
        await switchVofaGroup(Number(select.value),true);
        select.value=currentGroup()?.id??"";
      };
      document.getElementById("wbCmdLibrary").onclick=()=>editCommand(null,0x57);
      document.getElementById("wbCustom").onclick=()=>editCommand(null);
      document.getElementById("wbHardware").onclick=openDiagnostics;
      const btnAddPage = document.getElementById("btnWbAddPage");
      if (btnAddPage) {
        btnAddPage.addEventListener("click", () => {
          const pages = ensurePages();
          const p = {
            id: uid("wb"),
            name: `工作台 ${pages.length + 1}`,
            tiles: [
              {
                id: uid("t"),
                type: "plot",
                title: "实时波形图",
                x: 0,
                y: 0,
                w: 8,
                h: 6,
                z: 1,
                autoChannels: true,
                autoY: true,
                channels: [],
                plotStyle: "line",
                yMin: -10,
                yMax: 10,
              },
            ],
          };
          pages.push(p);
          activePageId = p.id;
          render();
          save();
        });
      }

      const btnDelPage = document.getElementById("btnWbDelPage");
      if (btnDelPage) {
        btnDelPage.addEventListener("click", () => {
          const pages = ensurePages();
          if(getActivePage()?.presetGroup!=null) return showToast("保留本组调试首页，可在页面内编辑控件");
          if (pages.length <= 1) {
            showToast("至少保留 1 个工作台页面");
            return;
          }
          if (!window.confirm("确定删除当前工作台页面？")) return;
          const prof = getProfile();
          prof.workbench_pages = pages.filter((p) => p.id !== activePageId);
          activePageId = prof.workbench_pages[0].id;
          render();
          save();
        });
      }

      const btnAddPlot = document.getElementById("btnWbQuickAddPlot");
      if (btnAddPlot) btnAddPlot.addEventListener("click", () => addTile("plot", 0, 0));

      const btnAddSlider = document.getElementById("btnWbQuickAddSlider");
      if (btnAddSlider) btnAddSlider.addEventListener("click", () => editCommand(null,0x15,"slider"));

      const btnAddBtn = document.getElementById("btnWbQuickAddBtn");
      if (btnAddBtn) btnAddBtn.addEventListener("click", () => editCommand(null,0x02,"button"));

      const btnSaveAll = document.getElementById("btnWbSaveAllCsv");
      if (btnSaveAll && exportAllCsv) btnSaveAll.addEventListener("click", () => exportAllCsv());

      const btnPrint = document.getElementById("btnWbPrint");
      if (btnPrint) btnPrint.addEventListener("click", () => window.print());

      window.addEventListener("resize", () => refreshData(lastViewport));
    }

    return {
      initDom,
      render,
      refreshData, updateHardware,
    };
  }

  window.SynexWorkbench = {
    createWorkbenchController,
  };
})();
