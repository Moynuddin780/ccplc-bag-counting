import { C, DISP, MONO } from "../theme.js";

/* ============================================================
   EDGE HEALTH — live CPU and DX-M1 NPU core gauges for the sidebar footer.
   system = /api/status .system  { cpuPercent, cpuTempC, memPercent, npuCores: [{core, usagePercent, temperatureC}] }
   ============================================================ */
const usageColor = (p) => (p == null ? C.faint : p >= 90 ? C.red : p >= 70 ? C.yellow : C.green);
const tempColor = (t, warn, hot) => (t == null ? C.faint : t >= hot ? C.red : t >= warn ? C.yellow : C.dim);

function Ring({ pct, size, label, temp, tempWarn, tempHot, compact }) {
  const sw = size >= 44 ? 4.5 : 3.5;
  const r = (size - sw) / 2 - 1;
  const circ = 2 * Math.PI * r;
  const known = pct != null;
  const col = usageColor(pct);
  return (
    <div title={`${label}: ${known ? `${pct.toFixed(0)}% busy` : "usage unknown"}${temp != null ? ` · ${temp}°C` : ""}`}
      style={{ display: "flex", flexDirection: "column", alignItems: "center", gap: 3, minWidth: 0 }}>
      <div style={{ position: "relative", width: size, height: size }}>
        <svg width={size} height={size}>
          <circle cx={size / 2} cy={size / 2} r={r} fill="none" stroke={C.line} strokeWidth={sw} />
          <circle cx={size / 2} cy={size / 2} r={r} fill="none" stroke={col} strokeWidth={sw} strokeLinecap="round"
            strokeDasharray={circ} strokeDashoffset={circ * (1 - (known ? Math.min(pct, 100) : 0) / 100)}
            transform={`rotate(-90 ${size / 2} ${size / 2})`} style={{ transition: "stroke-dashoffset .6s, stroke .3s" }} />
        </svg>
        <div style={{
          position: "absolute", inset: 0, display: "grid", placeItems: "center", fontFamily: DISP, fontWeight: 700,
          fontSize: size >= 44 ? 12 : 10, color: C.text, fontVariantNumeric: "tabular-nums",
        }}>
          <span style={{ display: "inline-flex", alignItems: "baseline" }}>
            {known ? Math.round(pct) : "–"}
            {known && <span style={{ fontSize: 7, marginLeft: 1, color: C.dim }}>%</span>}
          </span>
        </div>
      </div>
      <span style={{ fontSize: 8.5, letterSpacing: ".08em", color: C.dim, fontWeight: 600 }}>{label}</span>
      {!compact && (
        <span style={{ fontFamily: MONO, fontSize: 9.5, color: tempColor(temp, tempWarn, tempHot) }}>
          {temp != null ? `${Math.round(temp)}°C` : "—"}
        </span>
      )}
    </div>
  );
}

export default function SystemGauges({ system, open, backendOnline }) {
  const cores = system?.npuCores || [];
  const gauges = [
    { key: "cpu", label: "CPU", pct: system?.cpuPercent ?? null, temp: system?.cpuTempC ?? null, warn: 80, hot: 90 },
    ...[0, 1, 2].map((i) => {
      const c = cores.find((x) => x.core === i);
      return { key: `npu${i}`, label: `NPU${i}`, pct: c?.usagePercent ?? null, temp: c?.temperatureC ?? null, warn: 70, hot: 85 };
    }),
  ];

  if (!open) {
    return (
      <div style={{ display: "flex", flexDirection: "column", alignItems: "center", gap: 8, padding: "8px 0 12px" }}>
        {gauges.map((g) => <Ring key={g.key} pct={backendOnline ? g.pct : null} size={34} label={g.label} temp={g.temp} compact />)}
      </div>
    );
  }

  return (
    <div style={{ margin: 8, padding: "10px 8px 8px", borderRadius: 12, background: C.bg, border: `1px solid ${C.line}` }}>
      <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", padding: "0 4px 8px" }}>
        <span style={{ fontSize: 9, letterSpacing: ".16em", fontWeight: 700, color: C.dim }}>EDGE HEALTH</span>
        <span style={{ fontSize: 9, fontFamily: MONO, color: backendOnline ? C.green : C.red }}>
          {backendOnline ? "● LIVE" : "● OFFLINE"}
        </span>
      </div>
      <div style={{ display: "grid", gridTemplateColumns: "repeat(4, 1fr)", gap: 2 }}>
        {gauges.map((g) => (
          <Ring key={g.key} pct={backendOnline ? g.pct : null} size={44} label={g.label}
            temp={backendOnline ? g.temp : null} tempWarn={g.warn} tempHot={g.hot} />
        ))}
      </div>
      <div style={{
        display: "flex", justifyContent: "space-between", marginTop: 8, padding: "6px 4px 0", borderTop: `1px solid ${C.line}`,
        fontSize: 9, fontFamily: MONO, color: C.faint,
      }}>
        <span>MEM {backendOnline && system ? `${Math.round(system.memPercent)}%` : "—"}</span>
        <span>DX-M1 · 3 CORES</span>
      </div>
    </div>
  );
}
