/* ─── UI KIT ──────────────────────────────────────────────────────────────
   Presentational atoms in the VisionX style (cards, chips, buttons, fields, modal, icons).
   They read colours from the CSS custom properties App sets from the active theme
   (--panel, --line, --ink, --acc, …), so they follow dark / light automatically.
   ────────────────────────────────────────────────────────────────────────── */
import React, { useEffect } from "react";
import { DISP, FONT, MONO } from "../theme.js";

export function Ic({ k, s = 18, c = "currentColor", sw = 1.7 }) {
  const p = { fill: "none", stroke: c, strokeWidth: sw, strokeLinecap: "round", strokeLinejoin: "round" };
  const P = {
    cam: <><path d="M3 7h11v10H3z" {...p} /><path d="M14 10l6-3v10l-6-3" {...p} /></>,
    settings: <><circle cx="12" cy="12" r="3" {...p} /><path d="M12 2v3M12 19v3M2 12h3M19 12h3M5 5l2 2M17 17l2 2M19 5l-2 2M7 17l-2 2" {...p} /></>,
    plus: <path d="M12 5v14M5 12h14" {...p} />,
    x: <path d="M6 6l12 12M18 6L6 18" {...p} />,
    check: <path d="M5 12l4 4 10-10" {...p} />,
    trash: <path d="M4 7h16M9 7V5a1 1 0 011-1h4a1 1 0 011 1v2M6 7l1 13a1 1 0 001 1h8a1 1 0 001-1l1-13" {...p} />,
    wifi: <><path d="M2 8a15 15 0 0120 0M5 12a10 10 0 0114 0M8 16a5 5 0 018 0" {...p} /><circle cx="12" cy="20" r="1" fill={c} stroke="none" /></>,
    refresh: <><path d="M4 4v5h5M20 20v-5h-5" {...p} /><path d="M4.6 9A8 8 0 0119 7.5M19.4 15A8 8 0 015 16.5" {...p} /></>,
    perim: <path d="M12 3l8 5v8l-8 5-8-5V8z" {...p} />,
    trip: <><path d="M4 20L20 4" {...p} strokeDasharray="3 3" /><circle cx="9" cy="15" r="2.2" {...p} /></>,
    cpu: <><rect x="6" y="6" width="12" height="12" rx="2" {...p} /><path d="M9 3v3M15 3v3M9 18v3M15 18v3M3 9h3M3 15h3M18 9h3M18 15h3" {...p} /></>,
    chip: <><rect x="5" y="5" width="14" height="14" rx="2" {...p} /><rect x="9" y="9" width="6" height="6" rx="1" {...p} /><path d="M9 2v3M15 2v3M9 19v3M15 19v3M2 9h3M2 15h3M19 9h3M19 15h3" {...p} /></>,
    temp: <><path d="M10 14V5a2 2 0 014 0v9a4 4 0 11-4 0z" {...p} /><path d="M12 10v7" {...p} /></>,
    link: <><path d="M9 12a3 3 0 013-3h3a3 3 0 010 6h-1" {...p} /><path d="M15 12a3 3 0 01-3 3H9a3 3 0 010-6h1" {...p} /></>,
    swap: <><path d="M7 4L3 8l4 4" {...p} /><path d="M3 8h14" {...p} /><path d="M17 20l4-4-4-4" {...p} /><path d="M21 16H7" {...p} /></>,
    power: <><path d="M12 3v8" {...p} /><path d="M6.3 7.3a8 8 0 1011.4 0" {...p} /></>,
    video: <><rect x="3" y="6" width="13" height="12" rx="2" {...p} /><path d="M16 10l5-3v10l-5-3" {...p} /></>,
    pin: <><path d="M12 21s-6-5.5-6-11a6 6 0 0112 0c0 5.5-6 11-6 11z" {...p} /><circle cx="12" cy="10" r="2.2" {...p} /></>,
    alert: <><path d="M12 2L2 20h20L12 2z" {...p} /><path d="M12 9v4M12 16h.01" {...p} /></>,
    dot: <circle cx="12" cy="12" r="4" fill={c} stroke="none" />,
  };
  return <svg width={s} height={s} viewBox="0 0 24 24" style={{ display: "block", flexShrink: 0 }}>{P[k] || P.dot}</svg>;
}

export const Card = ({ children, style, pad = 16, className = "", onClick }) => (
  <div className={className} onClick={onClick} style={{
    background: "var(--panel)", border: "1px solid var(--line)", borderRadius: 14, padding: pad,
    cursor: onClick ? "pointer" : undefined, ...style,
  }}>{children}</div>
);

const CHIP = {
  ok: ["--green", "47,191,113"], warn: ["--gold", "245,179,1"], bad: ["--red", "229,72,77"],
  info: ["--acc", "63,193,232"], idle: ["--mut", "124,143,163"], opc: ["--opc", "242,169,59"],
};
export const Chip = ({ kind = "ok", children, sm, title }) => {
  const [v, rgb] = CHIP[kind] || CHIP.ok;
  return (
    <span title={title} style={{
      fontSize: sm ? 9.5 : 10.5, fontWeight: 600, letterSpacing: ".3px", padding: sm ? "2px 6px" : "3px 8px",
      borderRadius: 6, color: `var(${v})`, background: `rgba(${rgb},.14)`, border: `1px solid rgba(${rgb},.32)`,
      whiteSpace: "nowrap", display: "inline-flex", alignItems: "center", gap: 5,
    }}>{children}</span>
  );
};

export const Label = ({ children }) => (
  <span style={{ display: "block", fontSize: 10.5, fontWeight: 600, color: "var(--mut)", letterSpacing: ".4px", textTransform: "uppercase", marginBottom: 5 }}>
    {children}
  </span>
);

const inputStyle = (mono, disabled) => ({
  width: "100%", padding: "9px 11px", borderRadius: 9, background: disabled ? "var(--panel)" : "var(--panel2)",
  border: "1px solid var(--line)", color: disabled ? "var(--dim)" : "var(--ink)", fontSize: 12.5,
  fontFamily: mono ? MONO : FONT, outline: "none",
});

export const Field = ({ label, value, onChange, placeholder, type = "text", mono, disabled, hint, error }) => (
  <label style={{ display: "block", minWidth: 0 }}>
    {label && <Label>{label}</Label>}
    <input type={type} value={value ?? ""} onChange={(e) => onChange(e.target.value)} placeholder={placeholder}
      disabled={disabled} spellCheck={false} aria-invalid={!!error}
      style={{ ...inputStyle(mono, disabled), ...(error ? { borderColor: "var(--red)" } : {}) }} />
    {error && <span style={{ display: "block", fontSize: 10.5, color: "var(--red)", marginTop: 4 }}>{error}</span>}
    {!error && hint && <span style={{ display: "block", fontSize: 10.5, color: "var(--dim)", marginTop: 4 }}>{hint}</span>}
  </label>
);

export const Select = ({ label, value, onChange, options }) => (
  <label style={{ display: "block", minWidth: 0 }}>
    {label && <Label>{label}</Label>}
    <select value={value} onChange={(e) => onChange(e.target.value)} style={inputStyle(false, false)}>
      {options.map((o) => <option key={o.value ?? o} value={o.value ?? o}>{o.label ?? o}</option>)}
    </select>
  </label>
);

export const Btn = ({ children, onClick, kind = "ghost", icon, disabled, wide, title, sm }) => {
  const base = {
    display: "inline-flex", alignItems: "center", justifyContent: "center", gap: 7, padding: sm ? "6px 11px" : "9px 15px",
    borderRadius: 10, fontSize: sm ? 11.5 : 12.5, fontWeight: 600, cursor: disabled ? "not-allowed" : "pointer",
    fontFamily: FONT, border: "1px solid var(--line)", opacity: disabled ? 0.5 : 1, width: wide ? "100%" : "auto",
    whiteSpace: "nowrap",
  };
  const st = {
    primary: { ...base, background: "linear-gradient(135deg,var(--acc),var(--green))", color: "#04140B", border: "none", boxShadow: "0 4px 16px rgba(63,193,232,.25)" },
    ghost: { ...base, background: "var(--panelHi)", color: "var(--ink)" },
    danger: { ...base, background: "rgba(229,72,77,.12)", color: "var(--red)", border: "1px solid rgba(229,72,77,.32)" },
    soft: { ...base, background: "transparent", color: "var(--mut)" },
  };
  return (
    <button className="kbtn" onClick={onClick} disabled={disabled} title={title} style={st[kind]}>
      {icon && <Ic k={icon} s={sm ? 13 : 15} />}{children}
    </button>
  );
};

// Segmented control: one value out of a few options.
export const Segmented = ({ value, onChange, options, sm }) => (
  <div style={{ display: "inline-flex", padding: 3, gap: 3, borderRadius: 10, background: "var(--panel2)", border: "1px solid var(--line)" }}>
    {options.map((o) => {
      const on = value === o.value;
      return (
        <button key={o.value} onClick={() => onChange(o.value)} title={o.title} style={{
          display: "inline-flex", alignItems: "center", gap: 6, padding: sm ? "5px 10px" : "7px 12px", borderRadius: 8,
          fontSize: sm ? 11 : 12, fontWeight: 600, fontFamily: FONT, cursor: "pointer", border: "none",
          background: on ? "var(--panelHi)" : "transparent", color: on ? "var(--acc)" : "var(--mut)",
          boxShadow: on ? "0 1px 4px var(--shadow)" : "none",
        }}>
          {o.icon && <Ic k={o.icon} s={14} />}{o.label}
        </button>
      );
    })}
  </div>
);

export const Toggle = ({ on, onChange, title }) => (
  <button onClick={() => onChange(!on)} title={title} aria-pressed={on} style={{
    width: 38, height: 22, borderRadius: 11, border: "1px solid var(--line)", cursor: "pointer", position: "relative",
    background: on ? "var(--green)" : "var(--panelHi)", transition: "background .15s", flexShrink: 0,
  }}>
    <span style={{
      position: "absolute", top: 2, left: on ? 18 : 2, width: 16, height: 16, borderRadius: "50%",
      background: "#fff", boxShadow: "0 1px 3px rgba(0,0,0,.35)", transition: "left .15s",
    }} />
  </button>
);

export function Modal({ title, sub, onClose, children, w = 560, footer }) {
  useEffect(() => {
    const h = (e) => e.key === "Escape" && onClose();
    window.addEventListener("keydown", h);
    return () => window.removeEventListener("keydown", h);
  }, [onClose]);
  return (
    <div onMouseDown={onClose} style={{
      position: "fixed", inset: 0, zIndex: 100, background: "rgba(4,8,14,.6)", backdropFilter: "blur(4px)",
      display: "grid", placeItems: "center", padding: 20, animation: "kfade .18s ease",
    }}>
      <div onMouseDown={(e) => e.stopPropagation()} className="kscroll" style={{
        width: "100%", maxWidth: w, maxHeight: "90vh", overflow: "auto", background: "var(--panel)",
        border: "1px solid var(--lineHi)", borderRadius: 16, boxShadow: "0 24px 70px var(--shadow)", animation: "kpop .2s ease",
        display: "flex", flexDirection: "column",
      }}>
        <div style={{
          display: "flex", alignItems: "flex-start", justifyContent: "space-between", padding: "16px 18px",
          borderBottom: "1px solid var(--line)", position: "sticky", top: 0, background: "var(--panel)", zIndex: 2,
        }}>
          <div>
            <div style={{ fontFamily: DISP, fontWeight: 700, fontSize: 16 }}>{title}</div>
            {sub && <div style={{ fontSize: 11.5, color: "var(--mut)", marginTop: 2 }}>{sub}</div>}
          </div>
          <button className="kicon" onClick={onClose} aria-label="Close"><Ic k="x" s={17} c="var(--mut)" /></button>
        </div>
        <div style={{ padding: 18 }}>{children}</div>
        {footer && (
          <div style={{
            position: "sticky", bottom: 0, background: "var(--panel)", borderTop: "1px solid var(--line)",
            padding: "12px 18px", display: "flex", justifyContent: "flex-end", gap: 10,
          }}>{footer}</div>
        )}
      </div>
    </div>
  );
}

// Styles the kit relies on; injected once by App.
export const KIT_CSS = `
@keyframes kfade{from{opacity:0}to{opacity:1}}
@keyframes kpop{from{transform:scale(.96);opacity:0}to{transform:scale(1);opacity:1}}
.kbtn{transition:all .15s}
.kbtn:hover:not(:disabled){filter:brightness(1.07);transform:translateY(-1px)}
.kicon{background:none;border:none;cursor:pointer;display:flex;align-items:center;justify-content:center;padding:7px;border-radius:8px;transition:background .15s}
.kicon:hover{background:var(--panelHi)}
.kcard{transition:border-color .18s, box-shadow .18s}
.kcard:hover{border-color:var(--lineHi)!important;box-shadow:0 6px 22px var(--shadow)}
.kscroll{scrollbar-width:thin;scrollbar-color:var(--dim) transparent}
`;
