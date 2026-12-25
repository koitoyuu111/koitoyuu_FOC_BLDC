/* Shared canvas probe. All hit testing uses CSS pixels, including HiDPI. */
(function () {
  "use strict";
  const clamp = (v,a,b) => Math.max(a,Math.min(b,v));
  function fmt(n,dec=3) {
    if(!Number.isFinite(n))return "—";
    const v=Math.abs(n);
    if(v>=1e6 || (v && v<.001))return n.toExponential(2).replace(/\.?0+e/,"e");
    const digits=Math.min(3,Math.max(0,Number.isInteger(dec)?dec:3),v>=100?1:v>=10?2:3);
    return String(+n.toFixed(digits));
  }
  const inside = (box,x,y) => x>=box.x && x<=box.x+box.w && y>=box.y && y<=box.y+box.h;
  const xLabel = p => p.xUnit==="s" ? String(+(p.t*1000).toFixed(3))+" ms" : fmt(p.t)+(p.xUnit||"");
  const yLabel = p => fmt(p.value)+(p.unit ? " "+p.unit : "");
  function delta(points) {
    if (points?.length!==2) return "";
    const [a,b]=points;
    if (a.unit!==b.unit || (!a.unit && a.key!==b.key)) return "";
    return "ΔY "+yLabel({...b,value:b.value-a.value});
  }

  // WebView2 supplies the user's native left double-click interval. A context
  // menu is independent, so a right click never waits for a possible second click.
  function bind(canvas, onDouble, onContext, snapshot) {
    let first, down, dragged;
    const cancel=()=>{ first=down=null; dragged=false; };
    canvas.addEventListener("pointerdown",e=>{
      if(e.button!==0) return cancel();
      down={x:e.clientX,y:e.clientY};
      dragged=false;
    });
    canvas.addEventListener("pointermove",e=>{
      if(down && Math.hypot(e.clientX-down.x,e.clientY-down.y)>=4) dragged=true;
    });
    canvas.addEventListener("pointerup",()=>{down=null;});
    canvas.addEventListener("pointercancel",cancel);
    canvas.addEventListener("click",e=>{
      // In live mode the trace can move away between the two clicks.
      if(e.detail===1) first={dragged,hit:!dragged && !e.ctrlKey && snapshot?.(e)};
    });
    canvas.addEventListener("dblclick",e=>{
      if(e.button!==0) return;
      e.preventDefault();
      e.stopPropagation();
      if(!dragged && !first?.dragged && !e.shiftKey && !e.altKey && !e.metaKey)
        onDouble(e,first?.hit);
      cancel();
    });
    canvas.addEventListener("contextmenu",e=>{
      e.preventDefault();
      e.stopPropagation();
      cancel();
      onContext?.(e);
    });
    return cancel;
  }

  // Snap to a sampled vertex, even when a sparse trace is drawn as long segments.
  function hit(series,x,y) {
    let best=null, distance=11;
    for (const s of series) {
      if(!inside(s.box,x,y)) continue;
      let ax,ay;
      for(let i=s.start||0;i<(s.end??s.t.length);i++){
        const bx=s.xOf(s.t[i]), by=s.yOf(s.y[i]);
        if(!Number.isFinite(bx+by)){ax=undefined;continue;}
        const db=Math.hypot(x-bx,y-by);
        let d=db, j=i;
        if(ax!==undefined && s.style!=="dots"){
          const dx=bx-ax,dy=by-ay;
          const u=clamp(((x-ax)*dx+(y-ay)*dy)/(dx*dx+dy*dy||1),0,1);
          d=s.style==="step"
            ? Math.min(Math.hypot(x-clamp(x,ax,bx),y-ay),Math.hypot(x-bx,y-clamp(y,Math.min(ay,by),Math.max(ay,by))))
            : Math.hypot(x-ax-u*dx,y-ay-u*dy);
          if(Math.hypot(x-ax,y-ay)<db && inside(s.box,ax,ay)) j=i-1;
        }
        if(d<distance && (j!==i || inside(s.box,bx,by))){
          distance=d;
          best={index:j,key:s.key,label:s.label,unit:s.unit||"",xUnit:s.xUnit,t:s.t[j],value:s.y[j]};
        }
        ax=bx;ay=by;
      }
    }
    return best;
  }

  // Compare actual visible vertices in screen space, across units and stacked lanes.
  function closest(series,x,y) {
    let best=null,min=Infinity;
    for(const s of series){
      for(let i=s.start||0;i<(s.end??s.t.length);i++){
        const bx=s.xOf(s.t[i]),dx=bx-x;
        if(dx*dx>=min)continue;
        const by=s.yOf(s.y[i]),d=dx*dx+(by-y)*(by-y);
        if(d<min && inside(s.box,bx,by)){
          min=d;
          best={index:i,key:s.key,label:s.label,unit:s.unit||"",xUnit:s.xUnit,t:s.t[i],value:s.y[i]};
        }
      }
    }
    return best;
  }
  function draw(ctx,points,series,box,c,drawLines=false,withDelta=true) {
    if(!points?.length) return;
    ctx.save();
    ctx.font='600 11px Consolas, "Microsoft YaHei UI", monospace';
    ctx.textBaseline="middle";
    ctx.textAlign="left";
    const occupied=[];
    points.forEach((p,i)=>{
      const s=series.find(t=>t.key===p.key);
      if(!s) return;
      const px=s.xOf(p.t), py=s.yOf(p.value);
      if(!inside(s.box,px,py)) return;
      const col=i?c.t2:c.t1;
      const a=(i?"T2":"T1")+"  "+(p.label||p.key);
      const b="X "+xLabel(p)+"   Y "+yLabel(p);
      let diff="";
      if(i===1 && withDelta) {
        const dt=Math.abs(p.t-points[0].t);
        diff=(p.xUnit==="s"?"ΔT ":"ΔX ")+xLabel({...p,t:dt})+"  "+delta(points);
        if(p.xUnit==="s" && dt>0)diff+="  "+fmt(1/dt)+" Hz";
      }
      const w=Math.min(box.w-4,Math.ceil(Math.max(...[a,b,diff].map(t=>ctx.measureText(t).width)))+19);
      const h=diff?50:34;
      if(w<24) return;
      const x=clamp(px+w+12>box.x+box.w ? px-w-10 : px+10,box.x+1,box.x+box.w-w-1);
      let y=clamp(py-h-10<box.y+15 ? py+10 : py-h-10,box.y+1,box.y+box.h-h-1);
      const prev=occupied[0];
      if(prev && x<prev.x+prev.w && x+w>prev.x && y<prev.y+prev.h+2 && y+h+2>prev.y){
        y=prev.y+prev.h+h+3<=box.y+box.h ? prev.y+prev.h+2 : Math.max(box.y,prev.y-h-2);
      }
      occupied.push({x,y,w,h});
      ctx.strokeStyle=col;
      ctx.lineWidth=1;
      ctx.beginPath();
      if(drawLines){ctx.moveTo(px,box.y);ctx.lineTo(px,box.y+box.h);}
      ctx.moveTo(px,py);ctx.lineTo(clamp(px,x,x+w),clamp(py,y,y+h));
      ctx.stroke();
      ctx.fillStyle=c.bg;
      ctx.fillRect(x,y,w,h);ctx.strokeRect(x+.5,y+.5,w-1,h-1);
      ctx.fillStyle=col;
      ctx.fillRect(x,y,3,h);
      ctx.fillText(a,x+9,y+10,w-15);
      ctx.fillStyle=c.primary;
      ctx.fillText(b,x+9,y+24,w-15);
      if(diff)ctx.fillText(diff,x+9,y+40,w-15);
      ctx.beginPath();ctx.arc(px,py,4.5,0,Math.PI*2);
      ctx.fillStyle=c.bg;ctx.fill();ctx.lineWidth=2.5;ctx.stroke();
    });
    ctx.restore();
  }
  const api={hit,closest,fmt,bind,draw,inside,delta,xLabel,yLabel};
  if(typeof window!=="undefined") window.CurveProbe=api;
  if(typeof module!=="undefined") module.exports=api;
})();
