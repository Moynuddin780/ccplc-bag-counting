import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { C, MONO, VIDEO } from "../theme.js";
import { DEFAULT_LINE, ZONE_MAX_POINTS, defaultRoof, roofFits } from "./geometry.js";
import { Btn, Chip } from "./kit.jsx";

/* ─── ZONE EDITOR (VisionX geometry editor, adapted) ─────────────────────
   tool "polygon": a 3-D counting box standing on the belt.
     1. click the FLOOR corners on the belt; the shape stays an open polyline until you click the
        gold first corner (≥ 3 corners) to close it — the box then rises from the floor.
     2. drag the ↕ handle to set the box height, drag a ◆ roof corner to fit the camera's
        perspective, drag a ● floor corner to move it together with its post.
     Right-click or double-click a floor corner to delete it (right-click on empty space while
     drawing = undo). onChange(floor, roof) — roof is [] for a flat zone.
   tool "line": a counting line (tripwire). Drag either end; the arrow shows the direction a bag
     must travel to be counted — "Flip" reverses it. onChange(line).
   Geometry is stored as 0–1 fractions of the frame, so it is resolution independent.
   ─────────────────────────────────────────────────────────────────────── */

const cl = (v, lo, hi) => Math.max(lo, Math.min(hi, v));
const dist = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1]);
const r4 = (v) => Number(v.toFixed(4));
const hexA = (hex, a) => {
  const h = hex.replace("#", "");
  const n = parseInt(h.length === 3 ? h.split("").map((c) => c + c).join("") : h, 16);
  return `rgba(${(n >> 16) & 255},${(n >> 8) & 255},${n & 255},${a})`;
};
const centroid = (pts) => [pts.reduce((s, p) => s + p[0], 0) / pts.length, pts.reduce((s, p) => s + p[1], 0) / pts.length];

export default function ZoneEditor({ tool, value, top, onChange, bg, vw = 1920, vh = 1080, maxW = 760 }) {
  const wrapRef = useRef(null);
  const cRef = useRef(null);
  const imgRef = useRef(null);
  const dragRef = useRef(null);
  const [loaded, setLoaded] = useState(false);
  const [width, setWidth] = useState(maxW);
  const poly = useMemo(() => (tool === "polygon" && Array.isArray(value) ? value : []), [tool, value]);
  const roof = useMemo(() => (tool === "polygon" && roofFits(poly, top) ? top : []), [tool, poly, top]);
  const line = useMemo(() => (tool === "line" ? value || DEFAULT_LINE : null), [tool, value]);
  const [closed, setClosed] = useState(poly.length >= 3);
  const box3d = closed && roof.length > 0;

  useEffect(() => {
    if (tool === "polygon") setClosed(poly.length >= 3);
  }, [tool]); // eslint-disable-line react-hooks/exhaustive-deps
  useEffect(() => {
    if (tool === "polygon" && poly.length === 0) setClosed(false);
  }, [tool, poly.length]);

  // Fit the container width.
  useLayoutEffect(() => {
    const el = wrapRef.current;
    if (!el) return undefined;
    const ro = new ResizeObserver(([e]) => setWidth(Math.max(240, Math.min(maxW, Math.floor(e.contentRect.width)))));
    ro.observe(el);
    return () => ro.disconnect();
  }, [maxW]);
  const dw = width;
  const dh = Math.round((vh / vw) * dw);

  useEffect(() => {
    if (!bg) {
      setLoaded(false);
      return;
    }
    const img = new window.Image();
    img.onload = () => {
      imgRef.current = img;
      setLoaded(true);
    };
    img.onerror = () => setLoaded(false);
    img.src = bg;
  }, [bg]);

  // ↕ handle: above the middle of the roof (or of the floor while the zone is flat).
  const heightHandle = useMemo(() => {
    if (!closed || poly.length < 3) return null;
    const [x, y] = centroid(roof.length ? roof : poly);
    return [x * dw, y * dh];
  }, [closed, poly, roof, dw, dh]);

  const draw = useCallback(() => {
    const cvs = cRef.current;
    if (!cvs) return;
    const dpr = window.devicePixelRatio || 1;
    cvs.width = dw * dpr;
    cvs.height = dh * dpr;
    const ctx = cvs.getContext("2d");
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, dw, dh);
    if (imgRef.current && loaded) {
      ctx.drawImage(imgRef.current, 0, 0, dw, dh);
    } else {
      const g = ctx.createLinearGradient(0, 0, 0, dh);
      g.addColorStop(0, "#101a26");
      g.addColorStop(1, "#0a0f16");
      ctx.fillStyle = g;
      ctx.fillRect(0, 0, dw, dh);
      ctx.strokeStyle = "rgba(90,120,160,.12)";
      for (let i = 1; i < 10; i++) {
        ctx.beginPath();
        ctx.moveTo(0, (dh / 10) * i);
        ctx.lineTo(dw, (dh / 10) * i);
        ctx.stroke();
      }
      ctx.fillStyle = "rgba(150,170,200,.45)";
      ctx.font = `11px ${MONO}`;
      ctx.fillText("no picture yet — press TEST, or save the camera and refresh", 14, dh - 14);
    }

    const acc = VIDEO.zone;
    const gold = C.opc;
    const roofCol = C.pcc;
    const handle = (x, y, col, label, shape = "circle") => {
      ctx.beginPath();
      if (shape === "diamond") {
        ctx.moveTo(x, y - 7);
        ctx.lineTo(x + 7, y);
        ctx.lineTo(x, y + 7);
        ctx.lineTo(x - 7, y);
        ctx.closePath();
      } else {
        ctx.arc(x, y, shape === "big" ? 10 : 7, 0, 7);
      }
      ctx.fillStyle = "#0b1119";
      ctx.fill();
      ctx.lineWidth = 2.4;
      ctx.strokeStyle = col;
      ctx.stroke();
      if (label) {
        ctx.fillStyle = col;
        ctx.font = `700 ${shape === "big" ? 12 : 9}px ${MONO}`;
        ctx.textAlign = "center";
        ctx.textBaseline = "middle";
        ctx.fillText(label, x, y + 0.5);
        ctx.textAlign = "start";
        ctx.textBaseline = "alphabetic";
      }
    };
    const path = (pts, close) => {
      ctx.beginPath();
      pts.forEach((p, i) => (i ? ctx.lineTo(...p) : ctx.moveTo(...p)));
      if (close) ctx.closePath();
    };

    if (tool === "line" && line) {
      const p1 = [line.x1 * dw, line.y1 * dh];
      const p2 = [line.x2 * dw, line.y2 * dh];
      ctx.save();
      ctx.shadowColor = hexA(acc, 0.55);
      ctx.shadowBlur = 10;
      ctx.strokeStyle = acc;
      ctx.lineWidth = 3;
      ctx.beginPath();
      ctx.moveTo(...p1);
      ctx.lineTo(...p2);
      ctx.stroke();
      ctx.restore();
      const mx = (p1[0] + p2[0]) / 2, my = (p1[1] + p2[1]) / 2;
      const dx = p2[0] - p1[0], dy = p2[1] - p1[1], len = Math.hypot(dx, dy) || 1;
      const nx = -dy / len, ny = dx / len;  // counting side (left-hand normal, y down)
      ctx.strokeStyle = acc;
      ctx.fillStyle = acc;
      ctx.lineWidth = 2.5;
      ctx.beginPath();
      ctx.moveTo(mx, my);
      ctx.lineTo(mx + nx * 28, my + ny * 28);
      ctx.stroke();
      ctx.beginPath();
      ctx.moveTo(mx + nx * 30, my + ny * 30);
      ctx.lineTo(mx + nx * 20 - ny * 7, my + ny * 20 + nx * 7);
      ctx.lineTo(mx + nx * 20 + ny * 7, my + ny * 20 - nx * 7);
      ctx.closePath();
      ctx.fill();
      ctx.font = `700 11px ${MONO}`;
      ctx.fillText("IN", mx + nx * 40 - 8, my + ny * 40 + 4);
      handle(...p1, acc, "A");
      handle(...p2, acc, "B");
    }

    if (tool === "polygon") {
      const pts = poly.map(([x, y]) => [x * dw, y * dh]);
      const rpts = box3d ? roof.map(([x, y]) => [x * dw, y * dh]) : [];
      if (pts.length) {
        if (closed) {
          // faces: walls and roof lightly, the floor stronger
          if (box3d) {
            ctx.fillStyle = hexA(acc, 0.1);
            pts.forEach((p, i) => {
              const j = (i + 1) % pts.length;
              path([p, pts[j], rpts[j], rpts[i]], true);
              ctx.fill();
            });
            path(rpts, true);
            ctx.fillStyle = hexA(acc, 0.12);
            ctx.fill();
          }
          path(pts, true);
          const ys = pts.map((p) => p[1]);
          const minY = Math.min(...ys), maxY = Math.max(...ys);
          const g = ctx.createLinearGradient(0, minY, 0, maxY > minY ? maxY : minY + 1);
          g.addColorStop(0, hexA(acc, 0.16));
          g.addColorStop(1, hexA(acc, 0.38));
          ctx.fillStyle = g;
          ctx.fill();
        }
        ctx.save();
        ctx.shadowColor = hexA(acc, 0.55);
        ctx.shadowBlur = 10;
        ctx.strokeStyle = acc;
        ctx.lineWidth = 2.5;
        if (!closed) ctx.setLineDash([7, 5]);
        path(pts, closed);
        ctx.stroke();
        if (box3d) {
          path(rpts, true);
          ctx.stroke();
          pts.forEach((p, i) => {
            ctx.beginPath();
            ctx.moveTo(...p);
            ctx.lineTo(...rpts[i]);
            ctx.stroke();
          });
        }
        ctx.restore();
        pts.forEach((p, i) => handle(...p, !closed && i === 0 && pts.length >= 3 ? gold : acc, String(i + 1)));
        rpts.forEach((p) => handle(...p, roofCol, "", "diamond"));
        if (heightHandle) handle(...heightHandle, gold, "↕", "big");
      }
    }
  }, [tool, poly, roof, box3d, line, dw, dh, loaded, closed, heightHandle]);

  useEffect(() => {
    draw();
  }, [draw]);

  const pos = (e) => {
    const r = cRef.current.getBoundingClientRect();
    return [e.clientX - r.left, e.clientY - r.top];
  };
  const toNorm = ([x, y]) => [r4(cl(x / dw, 0, 1)), r4(cl(y / dh, 0, 1))];
  // Hit test order: height handle, roof corners (when apart from their floor corner), floor corners.
  const hitAt = (m) => {
    if (tool === "line") {
      return [["a", line.x1 * dw, line.y1 * dh], ["b", line.x2 * dw, line.y2 * dh]].find((h) => dist(m, [h[1], h[2]]) <= 14);
    }
    if (heightHandle && dist(m, heightHandle) <= 15) return ["h", ...heightHandle];
    if (box3d) {
      const i = roof.findIndex((p, k) => dist(m, [p[0] * dw, p[1] * dh]) <= 12 &&
        dist([p[0] * dw, p[1] * dh], [poly[k][0] * dw, poly[k][1] * dh]) > 10);
      if (i >= 0) return [`r${i}`, roof[i][0] * dw, roof[i][1] * dh];
    }
    const i = poly.findIndex((p) => dist(m, [p[0] * dw, p[1] * dh]) <= 14);
    return i >= 0 ? [i, poly[i][0] * dw, poly[i][1] * dh] : undefined;
  };

  const emit = (floor, nextRoof) => onChange(floor, roofFits(floor, nextRoof) ? nextRoof : []);
  const removeCorner = (i) => emit(poly.filter((_, k) => k !== i), roof.filter((_, k) => k !== i));

  const down = (e) => {
    const m = pos(e);
    if (e.button === 2) {
      if (tool !== "polygon") return;
      const hit = hitAt(m);
      if (hit != null && typeof hit[0] === "number" && (!closed || poly.length > 3)) removeCorner(hit[0]);
      else if (hit == null && !closed && poly.length > 0) emit(poly.slice(0, -1), []);
      return;
    }
    if (e.button !== 0) return;
    const hit = hitAt(m);
    if (hit) {
      if (tool === "polygon" && !closed && hit[0] === 0 && poly.length >= 3) {
        setClosed(true);
        emit(poly, defaultRoof(poly));  // the box rises from the floor; adjust with ↕ and the ◆ corners
        return;
      }
      dragRef.current = { key: hit[0], start: m, floor: poly, roof: roof.length ? roof : poly };
      e.target.setPointerCapture(e.pointerId);
      return;
    }
    if (tool === "polygon" && poly.length < ZONE_MAX_POINTS) {
      const p = toNorm(m);
      if (!box3d) emit([...poly, p], []);
      else {  // a new floor corner gets a post as tall as the others on average
        const h = poly.reduce((s, q, i) => s + (q[1] - roof[i][1]), 0) / poly.length;
        emit([...poly, p], [...roof, [p[0], r4(cl(p[1] - h, 0, 1))]]);
      }
    }
  };
  const move = (e) => {
    const d = dragRef.current;
    if (d == null) return;
    const m = pos(e);
    const [x, y] = toNorm(m);
    if (tool === "line") {
      onChange(d.key === "a" ? { ...line, x1: x, y1: y } : { ...line, x2: x, y2: y });
      return;
    }
    if (d.key === "h") {  // raise / lower the whole roof
      const dy = (m[1] - d.start[1]) / dh;
      emit(poly, d.roof.map(([rx, ry], i) => [rx, r4(cl(Math.min(ry + dy, poly[i][1]), 0, 1))]));
      return;
    }
    if (typeof d.key === "string") {  // one roof corner
      const i = Number(d.key.slice(1));
      emit(poly, roof.map((p, k) => (k === i ? [x, y] : p)));
      return;
    }
    // a floor corner drags its post (roof corner) along
    const i = d.key;
    const dx = x - d.floor[i][0], dy = y - d.floor[i][1];
    emit(poly.map((p, k) => (k === i ? [x, y] : p)),
      box3d ? roof.map((p, k) => (k === i ? [r4(cl(d.roof[i][0] + dx, 0, 1)), r4(cl(d.roof[i][1] + dy, 0, 1))] : p)) : []);
  };
  const up = (e) => {
    dragRef.current = null;
    try {
      e.target.releasePointerCapture(e.pointerId);
    } catch {
      // pointer already released
    }
  };
  const dbl = (e) => {
    if (tool !== "polygon" || poly.length <= 3) return;
    const hit = hitAt(pos(e));
    if (hit != null && typeof hit[0] === "number") removeCorner(hit[0]);
  };

  const reset = () => (tool === "polygon" ? emit([], []) : onChange({ ...DEFAULT_LINE }));
  const flip = () => onChange({ x1: line.x2, y1: line.y2, x2: line.x1, y2: line.y1 });

  const heightPct = box3d ? Math.round((poly.reduce((s, q, i) => s + (q[1] - roof[i][1]), 0) / poly.length) * 100) : 0;
  const hint = tool === "line"
    ? "Drag A / B to place the line across the belt · the arrow points the way bags travel when counted"
    : closed
      ? box3d
        ? "Drag ↕ to set the box height · ◆ roof corners fit the perspective · ● floor corners move with their post · right-click a floor corner to delete it"
        : "Flat zone — drag the ↕ handle up to raise it into a 3-D box"
      : poly.length === 0
        ? "Click the floor corners of the counting box on the belt"
        : poly.length < 3
          ? "Keep clicking floor corners · right-click undoes the last one"
          : "Click the gold first corner to close the floor — the box rises from it";

  return (
    <div ref={wrapRef} style={{ width: "100%" }}>
      <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", marginBottom: 8, gap: 8, flexWrap: "wrap" }}>
        <span style={{ fontSize: 11, color: "var(--mut)", minWidth: 0, flex: "1 1 260px" }}>{hint}</span>
        <div style={{ display: "flex", gap: 6, alignItems: "center", flexShrink: 0 }}>
          {tool === "polygon" && <Chip kind={poly.length >= 3 ? "ok" : "warn"} sm>{poly.length}/{ZONE_MAX_POINTS} corners</Chip>}
          {tool === "polygon" && closed && <Chip kind={box3d ? "ok" : "warn"} sm>{box3d ? `3-D · height ${heightPct}%` : "flat"}</Chip>}
          {tool === "line" && <Btn sm kind="ghost" icon="swap" onClick={flip} title="Reverse the counting direction">Flip</Btn>}
          <Btn sm kind="ghost" icon="refresh" onClick={reset} title="Clear and start again">Reset</Btn>
          <Chip kind="info" sm>{vw}×{vh}</Chip>
        </div>
      </div>
      <canvas
        ref={cRef}
        onPointerDown={down}
        onPointerMove={move}
        onPointerUp={up}
        onDoubleClick={dbl}
        onContextMenu={(e) => e.preventDefault()}
        style={{ width: dw, height: dh, maxWidth: "100%", borderRadius: 10, border: "1px solid var(--lineHi)", cursor: "crosshair", touchAction: "none", display: "block" }}
      />
    </div>
  );
}
