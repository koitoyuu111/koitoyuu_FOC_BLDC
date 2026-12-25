/* FluxScope 3 · Analysis overlay, X-Y and spectrum helpers */

(function () {
  const PAD_L = 58;
  const PAD_R = 14;
  const PAD_T = 26;
  const PAD_B = 22;

  function themeColors() {
    const cs = getComputedStyle(document.documentElement);
    const g = (k, fb) => cs.getPropertyValue(k).trim() || fb;
    return {
      canvas: g("--bg-canvas", "#141416"),
      gridMajor: g("--bg-grid-major", "#25262B"),
      gridMinor: g("--bg-grid-minor", "#1B1C20"),
      border: g("--border", "#2D2F36"),
      text: g("--text-primary", "#E6E7EB"),
      textSec: g("--text-secondary", "#989CA6"),
      t1: g("--cursor-t1", "#06B6D4"),
      t2: g("--cursor-t2", "#F59E0B"),
      band: g("--cursor-band", "rgba(6,182,212,0.07)"),
      crosshair: g("--crosshair", "rgba(230,231,235,0.32)"),
    };
  }

  function niceStep(span, targetTicks) {
    if (span <= 0 || !isFinite(span)) return 1;
    const raw = span / Math.max(1, targetTicks);
    const mag = Math.pow(10, Math.floor(Math.log10(raw)));
    const norm = raw / mag;
    let mult = 1;
    if (norm >= 5) mult = 5;
    else if (norm >= 2) mult = 2;
    return mult * mag;
  }

  function fmtAxisNum(v, step) {
    if (Math.abs(v) < 1e-11) return "0";
    if (Math.abs(v) >= 100000 || (Math.abs(v) > 0 && Math.abs(v) < 0.001)) {
      return v.toExponential(1);
    }
    const dec = step < 0.01 ? 4 : step < 0.1 ? 3 : step < 1 ? 2 : step < 10 ? 1 : 0;
    return Number(v.toFixed(dec)).toString();
  }

  function fitCanvasHiDPI(canvas) {
    const dpr = window.devicePixelRatio || 1;
    const w = Math.max(10, canvas.clientWidth || 10);
    const h = Math.max(10, canvas.clientHeight || 10);
    const pw = Math.floor(w * dpr);
    const ph = Math.floor(h * dpr);
    if (canvas.width !== pw || canvas.height !== ph) {
      canvas.width = pw;
      canvas.height = ph;
    }
    const ctx = canvas.getContext("2d", { alpha: false });
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    return { ctx, w, h, dpr };
  }

  function renderStandalonePlot(canvas, curves, opts) {
    if (!canvas || canvas.clientWidth < 20 || canvas.clientHeight < 20) return;
    const col = themeColors();
    const { ctx, w, h } = fitCanvasHiDPI(canvas);
    const pw = Math.max(10, w - PAD_L - PAD_R);
    const ph = Math.max(10, h - PAD_T - PAD_B);

    ctx.fillStyle = col.canvas;
    ctx.fillRect(0, 0, w, h);

    let xMin = Infinity,
      xMax = -Infinity,
      yMin = Infinity,
      yMax = -Infinity;

    for (const c of curves || []) {
      const tx = c.t || [];
      const vy = c.y || [];
      for (let i = 0; i < tx.length; i++) {
        if (tx[i] < xMin) xMin = tx[i];
        if (tx[i] > xMax) xMax = tx[i];
        if (vy[i] < yMin) yMin = vy[i];
        if (vy[i] > yMax) yMax = vy[i];
      }
    }

    if (!isFinite(xMin) || !isFinite(xMax)) {
      xMin = 0;
      xMax = 10;
      yMin = 0;
      yMax = 1;
    } else {
      if (Math.abs(xMax - xMin) < 1e-6) xMax = xMin + 1;
      if (opts && opts.zeroBaseline) yMin = 0;
      if (Math.abs(yMax - yMin) < 1e-6) {
        yMin -= 1;
        yMax += 1;
      } else {
        const pad = (yMax - yMin) * 0.09;
        if (!(opts && opts.zeroBaseline)) yMin -= pad;
        yMax += pad;
      }
    }

    const xOf = (x) => PAD_L + ((x - xMin) / (xMax - xMin)) * pw;
    const yOf = (y) => PAD_T + (1 - (y - yMin) / (yMax - yMin)) * ph;

    const xStep = niceStep(xMax - xMin, Math.floor(pw / 95));
    const yStep = niceStep(yMax - yMin, Math.floor(ph / 45));
    const xUnit = (opts && opts.xUnit) || "s";

    ctx.font = '10.5px "JetBrains Mono", Consolas, monospace';
    ctx.lineWidth = 1;
    ctx.strokeStyle = col.gridMajor;
    ctx.fillStyle = col.textSec;

    ctx.textAlign = "center";
    ctx.textBaseline = "top";
    for (let xv = Math.ceil(xMin / xStep) * xStep; xv <= xMax + xStep * 0.001; xv += xStep) {
      const px = Math.round(xOf(xv)) + 0.5;
      if (px < PAD_L || px > PAD_L + pw) continue;
      ctx.beginPath();
      ctx.moveTo(px, PAD_T);
      ctx.lineTo(px, PAD_T + ph);
      ctx.stroke();
      ctx.fillText(xUnit === "s" ? fmtAxisNum(xv * 1000, xStep * 1000) + " ms" : fmtAxisNum(xv, xStep) + xUnit, px, PAD_T + ph + 5);
    }

    ctx.textAlign = "right";
    ctx.textBaseline = "middle";
    for (let yv = Math.ceil(yMin / yStep) * yStep; yv <= yMax + yStep * 0.001; yv += yStep) {
      const py = Math.round(yOf(yv)) + 0.5;
      if (py < PAD_T || py > PAD_T + ph) continue;
      ctx.beginPath();
      ctx.moveTo(PAD_L, py);
      ctx.lineTo(PAD_L + pw, py);
      ctx.stroke();
      ctx.fillText(fmtAxisNum(yv, yStep), PAD_L - 6, py);
    }

    ctx.strokeStyle = col.border;
    ctx.strokeRect(PAD_L + 0.5, PAD_T + 0.5, pw, ph);

    ctx.save();
    ctx.beginPath();
    ctx.rect(PAD_L, PAD_T, pw, ph);
    ctx.clip();

    for (const c of curves || []) {
      const tx = c.t || [];
      const vy = c.y || [];
      if (!tx.length) continue;
      ctx.strokeStyle = c.color || "#0EA5E9";
      ctx.lineWidth = c.width || 1.7;
      if (c.line_style === "dash") ctx.setLineDash([7, 4]);
      else if (c.line_style === "dot") ctx.setLineDash([2, 3]);
      else ctx.setLineDash([]);

      ctx.beginPath();
      for (let i = 0; i < tx.length; i++) {
        const px = xOf(tx[i]);
        const py = yOf(vy[i]);
        if (i === 0) ctx.moveTo(px, py);
        else ctx.lineTo(px, py);
      }
      ctx.stroke();

      if (opts && opts.fillArea) {
        ctx.lineTo(xOf(tx[tx.length - 1]), PAD_T + ph);
        ctx.lineTo(xOf(tx[0]), PAD_T + ph);
        ctx.closePath();
        ctx.fillStyle = "rgba(59, 130, 246, 0.14)";
        ctx.fill();
      }
    }
    ctx.restore();
  }

  /**
   * 1:1 Aspect-Locked X-Y Vector Lissajous Renderer
   */
  function renderXYScope(canvas, xArr, yArr) {
    if (!canvas || canvas.clientWidth < 20 || canvas.clientHeight < 20) return;
    const col = themeColors();
    const { ctx, w, h } = fitCanvasHiDPI(canvas);
    ctx.fillStyle = col.canvas;
    ctx.fillRect(0, 0, w, h);

    const pad = 18;
    const side = Math.max(20, Math.min(w, h) - pad * 2);
    const ox = (w - side) * 0.5;
    const oy = (h - side) * 0.5;

    let maxAbs = 1;
    const n = Math.min((xArr || []).length, (yArr || []).length);
    for (let i = 0; i < n; i++) {
      maxAbs = Math.max(maxAbs, Math.abs(xArr[i]), Math.abs(yArr[i]));
    }
    maxAbs *= 1.12;

    const xOf = (v) => ox + ((v + maxAbs) / (2 * maxAbs)) * side;
    const yOf = (v) => oy + (1 - (v + maxAbs) / (2 * maxAbs)) * side;

    // Crosshair axes + reference circle
    ctx.strokeStyle = col.gridMajor;
    ctx.lineWidth = 1;
    ctx.strokeRect(ox + 0.5, oy + 0.5, side, side);
    ctx.beginPath();
    ctx.moveTo(ox, oy + side * 0.5);
    ctx.lineTo(ox + side, oy + side * 0.5);
    ctx.moveTo(ox + side * 0.5, oy);
    ctx.lineTo(ox + side * 0.5, oy + side);
    ctx.stroke();

    ctx.beginPath();
    ctx.arc(ox + side * 0.5, oy + side * 0.5, side * 0.42, 0, Math.PI * 2);
    ctx.setLineDash([3, 3]);
    ctx.stroke();
    ctx.setLineDash([]);

    if (n > 1) {
      ctx.strokeStyle = "#0EA5E9";
      ctx.lineWidth = 1.5;
      ctx.beginPath();
      for (let i = 0; i < n; i++) {
        const px = xOf(xArr[i]);
        const py = yOf(yArr[i]);
        if (i === 0) ctx.moveTo(px, py);
        else ctx.lineTo(px, py);
      }
      ctx.stroke();

      // Current vector tip dot
      ctx.fillStyle = "#F59E0B";
      ctx.beginPath();
      ctx.arc(xOf(xArr[n - 1]), yOf(yArr[n - 1]), 3.5, 0, Math.PI * 2);
      ctx.fill();
    }
  }

  window.OscEngine = {
    renderStandalonePlot,
    renderXYScope,
  };
})();
