// Pointer gestures preview the layout without mutating the saved profile.
(function () {
  const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));

  function gridRect(tile, edge, dx, dy, cols, rows) {
    let { x, y, w, h } = tile;
    const right = x + w, bottom = y + h;
    const minH = tile.type === "plot" ? 2 : 1;
    if (edge === "move") {
      x = clamp(x + dx, 0, cols - w);
      y = clamp(y + dy, 0, rows - h);
    } else {
      if (edge.includes("w")) {
        x = clamp(x + dx, 0, right - 2);
        w = right - x;
      }
      if (edge.includes("n")) {
        y = clamp(y + dy, 0, bottom - minH);
        h = bottom - y;
      }
      if (edge.includes("e")) w = clamp(w + dx, 2, cols - x);
      if (edge.includes("s")) h = clamp(h + dy, minH, rows - y);
    }
    return { x, y, w, h };
  }

  // Keep coordinates in the original 12 × 8 space, including fractional cells.
  function freeRect(tile, edge, dx, dy, cellW, cellH, peers, keys = {}, rows=8) {
    const move = edge === "move";
    function axis(start, size, delta, cell, limit, low, high, pos, span) {
      if (!move && !edge.includes(low) && !edge.includes(high) || !delta) return [0,null];
      if (keys.shiftKey) return [Math.round(delta / cell),null];
      const d = delta / cell;
      if (keys.altKey) return [d,null];
      const ends = move ? [start, start+size] : [edge.includes(low) ? start : start+size];
      let best = 5.01, result = d, guide = null;
      function consider(source, target) {
        const diff = Math.abs(source + d - target) * cell;
        if (diff < best) { best = diff; result = target-source; guide = target; }
      }
      for (const source of ends) {
        consider(source, Math.round(source+d));
        for (const peer of peers) {
          consider(source, peer[pos]);
          consider(source, peer[pos]+peer[span]);
        }
      }
      if (move) {
        consider(start+size/2, limit/2);
        for (const peer of peers) consider(start+size/2, peer[pos]+peer[span]/2);
      }
      return [result,guide];
    }
    const [x,gx]=axis(tile.x,tile.w,dx,cellW,12,"w","e","x","w");
    const [y,gy]=axis(tile.y,tile.h,dy,cellH,rows,"n","s","y","h");
    const rect=gridRect(tile,edge,x,y,12,rows);
    const matches=(g,a,b)=>g!=null && [a,a+b,a+b/2].some(v=>Math.abs(g-v)<1e-7);
    return {rect,gx:matches(gx,rect.x,rect.w)?gx:null,gy:matches(gy,rect.y,rect.h)?gy:null};
  }

  function drawerWidth(start, dx, width) {
    const pct = clamp(Math.round(start + dx * 100 / width), 30, 100);
    return [33, 50, 67, 100].find(s => Math.abs(pct - s) <= 2) ?? pct;
  }

  function track(e, preview, finish) {
    const target = e.currentTarget, id = e.pointerId;
    e.preventDefault();
    e.stopPropagation();
    target.setPointerCapture(id);
    const listeners = new AbortController();
    const options = { capture: true, signal: listeners.signal };
    function move(ev) {
      if (ev.pointerId === id) preview(ev.clientX - e.clientX, ev.clientY - e.clientY, ev);
    }
    function end(commit) {
      listeners.abort();
      if (target.hasPointerCapture(id)) target.releasePointerCapture(id);
      finish(commit && target.isConnected);
    }
    window.addEventListener("pointermove", move, options);
    window.addEventListener("pointerup", ev => {
      if (ev.pointerId !== id) return;
      move(ev);
      end(true);
    }, options);
    for (const event of ["pointercancel", "lostpointercapture"]) {
      window.addEventListener(event, ev => {
        if (ev.pointerId === id) end(false);
      }, options);
    }
    window.addEventListener("blur", () => end(false), options);
    window.addEventListener("keydown", ev => {
      if (ev.key !== "Escape") return;
      ev.preventDefault();
      ev.stopImmediatePropagation();
      end(false);
    }, options);
  }
  window.FluxLayout = { gridRect, freeRect, drawerWidth, track };
})();
