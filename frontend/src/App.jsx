import React, { useState, useEffect, useRef, useMemo, useCallback } from "react";
import {
  ResponsiveContainer, BarChart, Bar, XAxis, YAxis, Tooltip,
  LineChart, Line, CartesianGrid, Legend,
} from "recharts";
import { api, query } from "./api.js";
import CameraTile from "./components/CameraTile.jsx";
import CameraConfigPage from "./components/CameraConfigPage.jsx";
import { KIT_CSS } from "./components/kit.jsx";
import { AddBeltModal, RemoveBeltModal, VesselManager } from "./components/MasterData.jsx";
import SystemGauges from "./components/SystemGauges.jsx";
import { C, DARK_THEME, DISP, FONT, LIGHT_THEME, MONO, THEME_KEY, cssVars } from "./theme.js";
import { DEFAULT_SLOTS, fmt, pad2, fmtDate, fmtDuration, fmtTime, localDate, pad, resolutionLabel, shiftOf } from "./util.js";

/* ============================================================
   CEMENT BAG COUNTING & MANAGEMENT SYSTEM (HMI) · v2.1
   v1 core preserved: sessions / activeBelt / grid / report logic
   v2 additions preserved: Nav / Profile / Configs / Charts
   v2.1 additions:
     [G] Dynamic Alarm System (Settings wire-up, Runtime stop, Siren types, Duration)
   ============================================================ */



const newSession = () => ({
  vessel: "",
  shipment: "",
  destination: "",
  pccTarget: 0,
  opcTarget: 0,
  warnThreshold: 100,
  state: "stopped", // running | paused | stopped
  forceStopped: false,
  pcc: 0,
  opc: 0,
  repPcc: 0,
  repOpc: 0,
  alarmAck: false,
});

/* [C][D] per-belt device configuration */
const defaultDeviceConfig = () =>
  DEFAULT_SLOTS.reduce((acc, b) => {
    acc[b] = {
      added: false,     // camera slot in use (cameras are added / removed on the Camera Configuration page)
      rtsp: "",
      substream: "",
      aspect: "auto",   // auto | native | 16:9 | 4:3
      rotate: 0,        // clockwise degrees: 0 | 90 | 180 | 270
      source: "rtsp",   // rtsp | video
      video: "",        // recorded video played on this belt (source === "video")
      camUser: "admin",
      camNote: "",
      displayIp: "",
      displayPort: "8899",
      displayProto: "TCP",
      displayContent: "TOTAL+REPLACED",
      refreshMs: "500",
    };
    return acc;
  }, {});


/* ---------- small helpers ---------- */

function useClock() {
  const [now, setNow] = useState(() => new Date());
  useEffect(() => {
    const t = setInterval(() => setNow(new Date()), 1000);
    return () => clearInterval(t);
  }, []);
  return now;
}

/* ---------- report grouping (Reports page) ---------- */
const GROUP_LABEL = { vessel: "VESSEL", date: "DATE", belt: "BELT", shift: "SHIFT" };

function groupReport(rows, type) {
  if (type === "session") return [];
  const keyOf = {
    vessel: (r) => r.vessel || "—",
    date: (r) => r.date,
    belt: (r) => `Belt ${r.belt}`,
    shift: (r) => `Shift ${r.shift}`,
  }[type];
  const map = new Map();
  for (const r of rows) {
    const key = keyOf(r);
    const g = map.get(key) || { key, label: type === "date" ? fmtDate(key) : key, sessions: 0, pcc: 0, opc: 0, replaced: 0, total: 0 };
    g.sessions += 1;
    g.pcc += r.pcc;
    g.opc += r.opc;
    g.replaced += r.replaced;
    g.total += r.total;
    map.set(key, g);
  }
  return [...map.values()].sort((a, b) => (type === "date" ? b.key.localeCompare(a.key) : b.total - a.total));
}

/* ============================================================
   [G] DYNAMIC ALARM AUDIO ENGINE
   Manages synthesis, runtime stopping, and multiple siren types
   ============================================================ */
function useDynamicAlarm(config) {
  const ctxRef = useRef(null);
  const activeOscRef = useRef(null);
  const activeGainRef = useRef(null);

  // Expose a method to kill the audio mid-flight
  const stopBeep = useCallback(() => {
    if (activeOscRef.current && activeGainRef.current && ctxRef.current) {
      try {
        const now = ctxRef.current.currentTime;
        // Cancel scheduled future values and fade out rapidly to prevent speaker pop
        activeGainRef.current.gain.cancelScheduledValues(now);
        activeGainRef.current.gain.setValueAtTime(activeGainRef.current.gain.value, now);
        activeGainRef.current.gain.linearRampToValueAtTime(0.0001, now + 0.1);
        activeOscRef.current.stop(now + 0.15);
      } catch {
        // oscillator already stopped
      }
      activeOscRef.current = null;
      activeGainRef.current = null;
    }
  }, []);

  const playBeep = useCallback(() => {
    if (!config.enabled) return;
    stopBeep(); // Clear any currently playing sound first

    try {
      if (!ctxRef.current) ctxRef.current = new (window.AudioContext || window.webkitAudioContext)();
      const ctx = ctxRef.current;
      const o = ctx.createOscillator();
      const g = ctx.createGain();

      activeOscRef.current = o;
      activeGainRef.current = g;

      const now = ctx.currentTime;
      const dur = Number(config.duration) || 2.5;

      switch (config.type) {
        case "beep":
          // Standard classic Beep (Square wave)
          o.type = "square";
          o.frequency.value = 880;
          g.gain.setValueAtTime(0.08, now);
          // Pulse the beep
          for (let i = 0; i < dur * 2; i++) {
            g.gain.setValueAtTime(0.08, now + i * 0.5);
            g.gain.setValueAtTime(0.0001, now + i * 0.5 + 0.25);
          }
          break;

        case "high-pitch":
          // High-Pitch Alert (Sine wave, fast pulse)
          o.type = "sine";
          o.frequency.value = 2500;
          g.gain.setValueAtTime(0, now);
          for (let i = 0; i < dur * 4; i++) {
            g.gain.linearRampToValueAtTime(0.15, now + i * 0.25 + 0.05);
            g.gain.linearRampToValueAtTime(0, now + i * 0.25 + 0.2);
          }
          break;

        case "siren":
        default:
          // Industrial Siren (Sawtooth wave, wailing pitch)
          o.type = "sawtooth";
          o.frequency.setValueAtTime(400, now);
          for (let i = 0; i < dur * 2; i++) {
            o.frequency.linearRampToValueAtTime(1200, now + (i * 0.5) + 0.25);
            o.frequency.linearRampToValueAtTime(400, now + (i * 0.5) + 0.5);
          }
          g.gain.setValueAtTime(0.2, now);
          g.gain.setValueAtTime(0.2, now + dur - 0.2);
          g.gain.linearRampToValueAtTime(0.0001, now + dur);
          break;
      }

      o.connect(g).connect(ctx.destination);
      o.start(now);
      o.stop(now + dur + 0.1);
    } catch {
      // audio unavailable (no user gesture yet or no output device)
    }
  }, [config, stopBeep]);

  return { playBeep, stopBeep };
}

/* ============================================================
   LED COUNTER  (signature element — mirrors on-site LED boards)
   ============================================================ */
function LedCount({ value, color, size = 44 }) {
  return (
    <span
      className="led"
      style={{
        fontSize: size,
        color,
        textShadow: `0 0 14px ${color}55, 0 0 3px ${color}88`,
        letterSpacing: "0.06em",
        lineHeight: 1,
      }}
    >
      {pad(value)}
    </span>
  );
}

/* ---------- circular total progress ---------- */
function ProgressRing({ pct, over, open }) {
  const R = 52, CIRC = 2 * Math.PI * R;
  const clamped = Math.min(pct, 1);
  const col = over ? C.opc : pct >= 1 ? C.green : C.pcc;
  return (
    <svg width="132" height="132" viewBox="0 0 132 132" aria-label="Total progress">
      <circle cx="66" cy="66" r={R} fill="none" stroke={C.line} strokeWidth="10" />
      <circle
        cx="66" cy="66" r={R} fill="none" stroke={col} strokeWidth="10" strokeLinecap="round"
        strokeDasharray={CIRC} strokeDashoffset={CIRC * (1 - clamped)}
        transform="rotate(-90 66 66)"
        style={{ transition: "stroke-dashoffset .5s ease, stroke .3s" }}
      />
      <text x="66" y="61" textAnchor="middle" className="led" fontSize="24" fill={C.text}>
        {open ? "∞" : `${Math.round(pct * 100)}%`}
      </text>
      <text x="66" y="82" textAnchor="middle" fontSize="10" fill={C.dim} style={{ fontFamily: FONT, letterSpacing: "0.15em" }}>
        {open ? "NO TARGET" : "OF TARGET"}
      </text>
    </svg>
  );
}

/* ============================================================
   [A] LEFT NAVIGATION SIDEBAR
   ============================================================ */
const NAV_ITEMS = [
  { id: "dashboard", label: "Dashboard", icon: "▦" },
  { id: "reports", label: "Generate Report", icon: "🗎" },
  { id: "cameraConfig", label: "Camera Configuration", icon: "📷" },
  { id: "iotConfig", label: "IoT Display Configuration", icon: "🔢" },
  { id: "analytics", label: "Analytics", icon: "📈" },
  { id: "deviceStatus", label: "Device Status", icon: "🖧" },
  { id: "settings", label: "Settings", icon: "⚙" },
];

// `theme` is not used directly: it makes the memoised sidebar repaint when the palette changes.
const NavSidebar = React.memo(function NavSidebar({ open, setOpen, view, setView, system, backendOnline, beltCount, theme: _theme }) {
  return (
    <nav
      style={{
        width: open ? 224 : 56,
        transition: "width .22s ease",
        background: C.panel,
        borderRight: `1px solid ${C.line}`,
        display: "flex",
        flexDirection: "column",
        flexShrink: 0,
        position: "sticky",
        top: 61,
        alignSelf: "flex-start",
        height: "calc(100vh - 61px)",
        overflow: "hidden",
        zIndex: 15,
      }}
    >
      <button
        className="hmiBtn"
        onClick={() => setOpen(!open)}
        aria-label={open ? "Collapse sidebar" : "Expand sidebar"}
        style={{
          margin: 8, padding: "8px 0", background: C.bg, color: C.dim,
          border: `1px solid ${C.line}`, fontSize: 14,
        }}
      >
        {open ? "◀" : "▶"}
      </button>

      {NAV_ITEMS.map((item) => {
        const active = view === item.id;
        return (
          <button
            key={item.id}
            className="hmiBtn"
            onClick={() => setView(item.id)}
            title={item.label}
            style={{
              display: "flex", alignItems: "center", gap: 12,
              margin: "2px 8px", padding: open ? "10px 12px" : "10px 0",
              justifyContent: open ? "flex-start" : "center",
              background: active ? C.panelHi : "transparent",
              borderLeft: `3px solid ${active ? C.pcc : "transparent"}`,
              color: active ? C.text : C.dim,
              fontSize: 12, letterSpacing: "0.04em", fontWeight: active ? 700 : 400,
              borderRadius: 6, textAlign: "left", whiteSpace: "nowrap",
            }}
          >
            <span style={{ fontSize: 15, width: 18, textAlign: "center" }}>{item.icon}</span>
            {open && item.label}
          </button>
        );
      })}

      <div style={{ flex: 1 }} />
      <SystemGauges system={system} open={open} backendOnline={backendOnline} />
      {open && (
        <div style={{ padding: "0 14px 10px", fontSize: 9, color: C.faint, letterSpacing: "0.1em" }}>
          CCPLC HMI v1.0 · {beltCount} CAMERAS
        </div>
      )}
    </nav>
  );
});

/* ============================================================
   [B] PROFILE DROPDOWN
   ============================================================ */
function ProfileMenu({ open, setOpen, setView, flash }) {
  const ref = useRef(null);
  useEffect(() => {
    const h = (e) => { if (ref.current && !ref.current.contains(e.target)) setOpen(false); };
    document.addEventListener("mousedown", h);
    return () => document.removeEventListener("mousedown", h);
  }, [setOpen]);

  const items = [
    ["👤", "Profile", () => flash("Profile page — coming with RBAC module")],
    ["▦", "Dashboard", () => setView("dashboard")],
    ["⚙", "Settings", () => setView("settings")],
    ["🛠", "Configuration", () => setView("cameraConfig")],
    ["⏻", "Logout", () => flash("Logged out (demo)")],
  ];

  return (
    <div ref={ref} style={{ position: "relative" }}>
      <button
        onClick={() => setOpen(!open)}
        aria-label="Profile menu"
        style={{
          width: 40, height: 40, borderRadius: "50%", cursor: "pointer",
          border: `2px solid ${open ? C.pcc : C.lineHi}`,
          background: `linear-gradient(135deg,${C.pcc}33,${C.opc}33)`,
          display: "grid", placeItems: "center", fontSize: 15,
          color: C.text, fontWeight: 700, fontFamily: FONT,
        }}
      >
        AH
      </button>
      {open && (
        <div style={{
          position: "absolute", right: 0, top: 48, width: 210, zIndex: 40,
          background: C.panelHi, border: `1px solid ${C.lineHi}`, borderRadius: 10,
          boxShadow: "0 12px 40px rgba(0,0,0,.55)", overflow: "hidden",
        }}>
          <div style={{ padding: "12px 14px", borderBottom: `1px solid ${C.line}` }}>
            <div style={{ fontWeight: 700, fontSize: 13 }}>Operator · Aslam H.</div>
            <div style={{ fontSize: 10, color: C.dim, letterSpacing: "0.08em" }}>Control Room · Shift Access</div>
          </div>
          {items.map(([icon, label, fn]) => (
            <button
              key={label}
              onClick={() => { fn(); setOpen(false); }}
              style={{
                display: "flex", alignItems: "center", gap: 10, width: "100%",
                padding: "10px 14px", background: "transparent", border: "none",
                color: label === "Logout" ? C.red : C.text, fontSize: 12, cursor: "pointer",
                fontFamily: FONT, textAlign: "left",
              }}
              onMouseEnter={(e) => (e.currentTarget.style.background = C.panel)}
              onMouseLeave={(e) => (e.currentTarget.style.background = "transparent")}
            >
              <span style={{ width: 16 }}>{icon}</span>{label}
            </button>
          ))}
        </div>
      )}
    </div>
  );
}

/* ============================================================
   [F] ANALYTICS CHARTS
   ============================================================ */
const chartTooltip = {
  contentStyle: {
    background: C.panelHi, border: `1px solid ${C.lineHi}`, borderRadius: 6,
    fontSize: 11, fontFamily: FONT, color: C.text,
  },
  labelStyle: { color: C.dim },
  cursor: { fill: "#FFFFFF08" },
};

const ShiftBarChart = React.memo(function ShiftBarChart({ data, height = 190 }) {
  return (
    <ResponsiveContainer width="100%" height={height}>
      <BarChart data={data} barGap={3} margin={{ top: 4, right: 8, left: -18, bottom: 0 }}>
        <CartesianGrid stroke={C.line} strokeDasharray="3 3" vertical={false} />
        <XAxis dataKey="belt" tick={{ fill: C.dim, fontSize: 10 }} axisLine={{ stroke: C.line }} tickLine={false} />
        <YAxis tick={{ fill: C.dim, fontSize: 10 }} axisLine={{ stroke: C.line }} tickLine={false} />
        <Tooltip {...chartTooltip} />
        <Legend wrapperStyle={{ fontSize: 10, letterSpacing: "0.1em" }} />
        <Bar dataKey="PCC" fill={C.pcc} radius={[3, 3, 0, 0]} isAnimationActive={false} />
        <Bar dataKey="OPC" fill={C.opc} radius={[3, 3, 0, 0]} isAnimationActive={false} />
      </BarChart>
    </ResponsiveContainer>
  );
});

const VelocityLineChart = React.memo(function VelocityLineChart({ data, height = 190 }) {
  return (
    <ResponsiveContainer width="100%" height={height}>
      <LineChart data={data} margin={{ top: 4, right: 8, left: -18, bottom: 0 }}>
        <CartesianGrid stroke={C.line} strokeDasharray="3 3" vertical={false} />
        <XAxis dataKey="t" tick={{ fill: C.dim, fontSize: 10 }} axisLine={{ stroke: C.line }} tickLine={false} />
        <YAxis tick={{ fill: C.dim, fontSize: 10 }} axisLine={{ stroke: C.line }} tickLine={false}
          label={{ value: "bags/min", angle: -90, position: "insideLeft", fill: C.faint, fontSize: 9, dx: 28 }} />
        <Tooltip {...chartTooltip} />
        <Line type="monotone" dataKey="rate" stroke={C.green} strokeWidth={2}
          dot={false} isAnimationActive={false} name="Counting rate" />
      </LineChart>
    </ResponsiveContainer>
  );
});

/* seed a plausible velocity history for the demo */
const seedVelocity = () => {
  const out = [];
  const base = new Date(Date.now() - 29 * 60000);
  for (let i = 0; i < 30; i++) {
    const d = new Date(base.getTime() + i * 60000);
    out.push({
      t: d.toLocaleTimeString("en-GB", { hour: "2-digit", minute: "2-digit" }),
      rate: 62 + Math.round(Math.sin(i / 3.2) * 14 + (i % 5) * 2),
    });
  }
  return out;
};

/* ============================================================
   MAIN APP
   ============================================================ */
export default function CCPLCHMI() {
  const now = useClock();
  const shift = shiftOf(now);

  /* ---- Theme (dark / light), remembered per browser ---- */
  const [theme, setTheme] = useState(() => {
    try {
      return localStorage.getItem(THEME_KEY) === "light" ? "light" : "dark";
    } catch {
      return "dark";
    }
  });
  Object.assign(C, theme === "light" ? LIGHT_THEME : DARK_THEME);
  useEffect(() => {
    document.body.style.background = C.bg;
    document.body.style.color = C.text;
    try {
      localStorage.setItem(THEME_KEY, theme);
    } catch {
      // storage blocked: the theme still works for this session
    }
  }, [theme]);

  /* ---- Global App State ---- */
  const [view, setView] = useState("dashboard");
  const [activeBelt, setActiveBelt] = useState(1);
  const [grid, setGrid] = useState(2);
  const [feedPage, setFeedPage] = useState(0);  // more cameras than the grid holds: page through them
  const [toast, setToast] = useState(null);
  const [forceModal, setForceModal] = useState(false);
  const [beltModal, setBeltModal] = useState(null);      // "add" | { remove: belt } | null
  const [vesselModal, setVesselModal] = useState(false);
  const [forceReason, setForceReason] = useState("");
  const [sidebarOpen, setSidebarOpen] = useState(true);
  const [profileOpen, setProfileOpen] = useState(false);
  const [deviceConfig, setDeviceConfig] = useState(defaultDeviceConfig);
  const [customBelts, setCustomBelts] = useState([1, 2]);
  const [fullscreenBelt, setFullscreenBelt] = useState(null);
  const [velocity, setVelocity] = useState(seedVelocity);
  const prevTotalRef = useRef(null);

  // Toasts: problems stay longer and are shown in red so a failed save is never missed.
  const toastTimer = useRef(null);
  const flash = useCallback((msg, kind) => {
    const isError = kind === "error" || (kind !== "ok" && /fail|error|cannot|unreachable|must|invalid|HTTP \d|required|not found|offline/i.test(msg));
    setToast({ msg, isError });
    clearTimeout(toastTimer.current);
    toastTimer.current = setTimeout(() => setToast(null), isError ? 7000 : 3200);
  }, []);

  /* ---- [G] Dynamic Alarm Configuration State (remembered in this browser) ---- */
  const [alarmConfig, setAlarmConfig] = useState(() => {
    try {
      return { enabled: true, type: "siren", duration: 3, ...JSON.parse(localStorage.getItem("ccplc-alarm") || "{}") };
    } catch {
      return { enabled: true, type: "siren", duration: 3 };
    }
  });
  useEffect(() => {
    try {
      localStorage.setItem("ccplc-alarm", JSON.stringify(alarmConfig));
    } catch {
      // storage blocked: settings still apply for this session
    }
  }, [alarmConfig]);
  const { playBeep, stopBeep } = useDynamicAlarm(alarmConfig);

  /* ---- live backend state: one poll feeds cameras, sessions and NPU status ---- */
  const [liveFeeds, setLiveFeeds] = useState({});
  const [serverSessions, setServerSessions] = useState({});
  const [npu, setNpu] = useState(null);
  const [gauges, setGauges] = useState(null);   // CPU + NPU core usage / temperature (sidebar)
  const [backendOnline, setBackendOnline] = useState(false);

  useEffect(() => {
    let timer = null;
    let cancelled = false;
    const poll = async () => {
      try {
        const data = await api.get("/api/status");
        if (cancelled) return;
        setLiveFeeds(data.cameras || {});
        setServerSessions(data.sessions || {});
        setNpu(data.npu || null);
        setGauges(data.system || null);
        setBackendOnline(true);
      } catch {
        if (!cancelled) setBackendOnline(false);
      }
      if (!cancelled) timer = setTimeout(poll, 700);
    };
    poll();
    return () => {
      cancelled = true;
      clearTimeout(timer);
    };
  }, []);

  /* ---- loading sessions: owned by the backend (counting continues with no browser open).
     Setup fields typed here are shown immediately and saved after a short pause. ---- */
  const [edits, setEdits] = useState({});
  const pendingRef = useRef({});
  const editTimers = useRef({});

  const sessions = useMemo(() => {
    const out = {};
    const keys = new Set([...DEFAULT_SLOTS.map(String), ...Object.keys(serverSessions)]);
    for (const b of keys) out[b] = { ...newSession(), ...(serverSessions[b] || {}), ...(edits[b] || {}) };
    return out;
  }, [serverSessions, edits]);
  const sessionsRef = useRef(sessions);
  sessionsRef.current = sessions;

  const pushSetup = useCallback(async (belt) => {
    const fields = pendingRef.current[belt];
    delete pendingRef.current[belt];
    if (!fields) return true;
    const dropEdits = (onlyIfEqual) =>
      setEdits((prev) => {
        const mine = { ...(prev[belt] || {}) };
        for (const [k, v] of Object.entries(fields)) if (!onlyIfEqual || mine[k] === v) delete mine[k];
        return { ...prev, [belt]: mine };
      });
    try {
      const saved = await api.put(`/api/sessions/${belt}`, fields);
      setServerSessions((prev) => ({ ...prev, [belt]: saved }));
      dropEdits(true);
      return true;
    } catch (e) {
      flash(`Belt ${belt}: ${e.message}`);
      dropEdits(false);
      return false;
    }
  }, [flash]);

  const patch = useCallback((belt, p) => {
    setEdits((prev) => ({ ...prev, [belt]: { ...(prev[belt] || {}), ...p } }));
    pendingRef.current[belt] = { ...(pendingRef.current[belt] || {}), ...p };
    clearTimeout(editTimers.current[belt]);
    editTimers.current[belt] = setTimeout(() => pushSetup(belt), 500);
  }, [pushSetup]);

  const sessionAction = useCallback(async (belt, action, body, okMsg) => {
    if (pendingRef.current[belt]) {  // the backend must see what the operator just typed
      clearTimeout(editTimers.current[belt]);
      if (!(await pushSetup(belt))) return false;
    }
    try {
      const saved = await api.post(`/api/sessions/${belt}/${action}`, body);
      setServerSessions((prev) => ({ ...prev, [belt]: saved }));
      if (okMsg) flash(okMsg);
      return true;
    } catch (e) {
      flash(`Belt ${belt}: ${e.message}`);
      return false;
    }
  }, [flash, pushSetup]);

  const s = sessions[activeBelt];
  const totalTarget = (Number(s.pccTarget) || 0) + (Number(s.opcTarget) || 0);
  const totalCount = s.pcc + s.opc;
  const remaining = Math.max(totalTarget - totalCount, 0);
  const warnActive = s.state !== "stopped" && totalTarget > 0 && remaining > 0 && remaining <= Number(s.warnThreshold || 0);
  const targetReached = totalTarget > 0 && totalCount >= totalTarget;

  // Cameras in use (slots with added = true), in belt order.
  const belts = useMemo(
    () => Object.keys(deviceConfig).map(Number).filter((b) => deviceConfig[b]?.added).sort((a, b) => a - b),
    [deviceConfig]
  );
  useEffect(() => {
    if (belts.length && !belts.includes(activeBelt)) setActiveBelt(belts[0]);
    setCustomBelts((prev) => {
      const kept = prev.filter((b) => belts.includes(b));
      return kept.length === prev.length ? prev : kept;
    });
  }, [belts, activeBelt]);

  const patchDevice = useCallback((belt, p) => {
    setDeviceConfig((prev) => ({ ...prev, [belt]: { ...prev[belt], ...p } }));
  }, []);

  /* ---- velocity sampler (bags per minute across all belts) ---- */
  useEffect(() => {
    const sample = () => {
      const all = sessionsRef.current;
      const grand = Object.values(all).reduce((a, x) => a + x.pcc + x.opc + x.repPcc + x.repOpc, 0);
      const prevTotal = prevTotalRef.current;
      prevTotalRef.current = grand;
      if (prevTotal === null) return;
      const rate = Math.max(0, Math.round((grand - prevTotal) * (60000 / 5000)));
      const nowT = new Date().toLocaleTimeString("en-GB", { hour: "2-digit", minute: "2-digit", second: "2-digit" });
      setVelocity((v) => [...v.slice(-29), { t: nowT, rate }]);
    };
    const t = setInterval(sample, 5000);
    return () => clearInterval(t);
  }, []);

  /* ---- [G] Alarm Trigger hook ---- */
  const prevWarn = useRef(false);
  useEffect(() => {
    if (warnActive && !prevWarn.current && !s.alarmAck) playBeep();
    prevWarn.current = warnActive;
  }, [warnActive, s.alarmAck, playBeep]);

  const handleAcknowledge = () => {
    stopBeep();
    sessionAction(activeBelt, "ack", {});
  };

  useEffect(() => {
    const h = (e) => { if (e.key === "Escape") setFullscreenBelt(null); };
    window.addEventListener("keydown", h);
    return () => window.removeEventListener("keydown", h);
  }, []);

  /* ---- camera configuration (data/cameras.json on the backend) ---- */
  const loadCameras = useCallback(async () => {
    try {
      const data = await api.get("/api/cameras");
      setDeviceConfig((prev) => {
        const next = { ...prev };
        for (const [b, cfg] of Object.entries(data)) next[b] = { ...(prev[b] || {}), ...cfg };
        return next;
      });
    } catch {
      // backend offline: retried when it comes back
    }
  }, []);
  useEffect(() => {
    if (backendOnline) loadCameras();
  }, [backendOnline, loadCameras]);

  const onCameraSaved = useCallback((b, saved) => patchDevice(b, saved), [patchDevice]);

  /* ---- conveyor belts (= camera slots) and saved vessels (master data) ---- */
  const onBeltRemoved = useCallback((b) => {
    patchDevice(b, { added: false });
    clearTimeout(editTimers.current[b]);
    delete pendingRef.current[b];
    setEdits((prev) => ({ ...prev, [b]: {} }));  // no stale typing on a freed slot
    loadCameras();
  }, [patchDevice, loadCameras]);

  const [vessels, setVessels] = useState([]);
  const loadVessels = useCallback(async () => {
    try {
      setVessels(await api.get("/api/vessels"));
    } catch {
      // backend offline: keep the last list
    }
  }, []);
  useEffect(() => {
    if (backendOnline) loadVessels();
  }, [backendOnline, loadVessels]);

  const saveDisplay = useCallback(async (b) => {
    const c = deviceConfig[b];
    try {
      await api.put(`/api/cameras/${b}`, {
        displayIp: c.displayIp, displayPort: c.displayPort, displayProto: c.displayProto,
        displayContent: c.displayContent, refreshMs: c.refreshMs,
      });
      flash(`Display settings saved for Belt ${b}`);
    } catch (e) {
      flash(`Save failed for Belt ${b}: ${e.message}`);
    }
  }, [deviceConfig, flash]);

  const pingDisplay = useCallback(async (b) => {
    const c = deviceConfig[b];
    if (!c.displayIp) return flash(`Enter LED-${pad2(b)}'s IP address first`);
    try {
      const j = await api.post("/api/displays/ping", { ip: c.displayIp, port: c.displayPort, proto: c.displayProto });
      flash(j.ok ? `LED-${pad2(b)} reachable (${j.elapsedMs} ms)` : `LED-${pad2(b)}: ${j.error}`);
    } catch (e) {
      flash(`LED-${pad2(b)} ping failed: ${e.message}`);
    }
  }, [deviceConfig, flash]);

  /* ---- recorded video library (inference on uploaded recordings) ---- */
  const [videos, setVideos] = useState([]);
  const [videoBelt, setVideoBelt] = useState({});   // video name → belt chosen in the RUN selector
  const [uploadProgress, setUploadProgress] = useState(null);
  const uploading = uploadProgress !== null;

  const refreshVideos = useCallback(async () => {
    try {
      setVideos(await api.get("/api/videos"));
    } catch {
      // backend offline: keep the last list
    }
  }, []);
  useEffect(() => {
    if (backendOnline && view === "cameraConfig") refreshVideos();
  }, [backendOnline, view, refreshVideos]);

  const uploadRecording = useCallback(async (file) => {
    if (!file) return;
    setUploadProgress(0);
    try {
      await api.upload("/api/videos", file, setUploadProgress);
      flash(`Uploaded ${file.name}`);
      refreshVideos();
    } catch (e) {
      flash(`Upload failed: ${e.message}`);
    } finally {
      setUploadProgress(null);
    }
  }, [flash, refreshVideos]);

  const runVideoOnBelt = useCallback(async (name, b) => {
    try {
      await api.put(`/api/cameras/${b}`, { source: "video", video: name });
      patchDevice(b, { source: "video", video: name });
      flash(`Belt ${b} is now running ${name}`);
      refreshVideos();
    } catch (e) {
      flash(`Could not start video on Belt ${b}: ${e.message}`);
    }
  }, [flash, patchDevice, refreshVideos]);

  const stopVideoOnBelt = useCallback(async (b) => {
    try {
      await api.put(`/api/cameras/${b}`, { source: "rtsp" });
      patchDevice(b, { source: "rtsp" });
      flash(`Belt ${b} back to its RTSP camera`);
      refreshVideos();
    } catch (e) {
      flash(`Could not stop video on Belt ${b}: ${e.message}`);
    }
  }, [flash, patchDevice, refreshVideos]);

  const deleteVideo = useCallback(async (name) => {
    if (!window.confirm(`Delete ${name}? This cannot be undone.`)) return;
    try {
      await api.del(`/api/videos/${encodeURIComponent(name)}`);
      flash(`Deleted ${name}`);
      refreshVideos();
    } catch (e) {
      flash(`Delete failed: ${e.message}`);
    }
  }, [flash, refreshVideos]);

  /* ---- reports (finished sessions + manual entries from data/history.jsonl) ---- */
  const [reportFilter, setReportFilter] = useState(() => ({
    from: localDate(new Date(Date.now() - 6 * 864e5)), to: localDate(), shift: "ALL", belt: "0", type: "session",
  }));
  const [report, setReport] = useState({ sessions: [], manual: [], totals: {} });
  const reportQuery = query({ from: reportFilter.from, to: reportFilter.to, shift: reportFilter.shift, belt: reportFilter.belt });
  const loadReports = useCallback(async () => {
    try {
      setReport(await api.get(`/api/reports?${reportQuery}`));
    } catch (e) {
      flash(`Reports unavailable: ${e.message}`);
    }
  }, [reportQuery, flash]);
  useEffect(() => {
    if (view === "reports") loadReports();
  }, [view]); // eslint-disable-line react-hooks/exhaustive-deps

  /* ---- device status (/api/system: NPU cores, host CPU / memory / disk) ---- */
  const [system, setSystem] = useState(null);
  useEffect(() => {
    if (view !== "deviceStatus") return undefined;
    let alive = true;
    const load = async () => {
      try {
        const data = await api.get("/api/system");
        if (alive) setSystem(data);
      } catch {
        if (alive) setSystem(null);
      }
    };
    load();
    const t = setInterval(load, 3000);
    return () => {
      alive = false;
      clearInterval(t);
    };
  }, [view]);

  const applySaved = (v) => {
    const hit = vessels.find((x) => x.vessel === v);
    patch(activeBelt, hit ? { vessel: hit.vessel, shipment: hit.shipment, destination: hit.destination } : { vessel: v });
  };

  // ＋ SAVE next to the vessel name: keep what is typed for this belt in the vessel list (update if known).
  const saveVessel = async () => {
    const name = (s.vessel || "").trim();
    if (!name) return flash("Type the vessel name first");
    const body = { vessel: name, shipment: (s.shipment || "").trim(), destination: (s.destination || "").trim() };
    const known = vessels.find((x) => x.vessel.toLowerCase() === name.toLowerCase());
    try {
      if (known) await api.put(`/api/vessels/${known.id}`, body);
      else await api.post("/api/vessels", body);
      flash(known ? `${name} updated in the vessel list` : `${name} saved to the vessel list`);
      loadVessels();
    } catch (e) {
      flash(`Could not save the vessel: ${e.message}`);
    }
  };

  const startPause = () => {
    if (s.state === "running") {
      sessionAction(activeBelt, "pause", {}, `Belt ${activeBelt} paused`);
    } else {
      sessionAction(activeBelt, "start", {},
        s.state === "paused" ? `Belt ${activeBelt} counting resumed`
          : totalTarget ? `Belt ${activeBelt} counting started — new session`
            : `Belt ${activeBelt} counting started — no target set, counting open-ended`);
    }
  };
  const stop = () => sessionAction(activeBelt, "stop", {}, `Belt ${activeBelt} session stopped — report saved`);
  const confirmForceStop = async () => {
    if (!forceReason.trim()) return;
    if (await sessionAction(activeBelt, "force-stop", { reason: forceReason }, `Belt ${activeBelt} force-stopped — reason logged`)) {
      setForceModal(false);
      setForceReason("");
    }
  };
  const logManual = (entry) =>
    sessionAction(entry.belt, "manual", entry, `Manual entry logged on Belt ${entry.belt} (+${entry.count} ${entry.product})`);

  const disabledInputs = s.state === "running" || !backendOnline;

  const shiftBarData = useMemo(
    () =>
      belts.map((b) => ({
        belt: `Belt ${b}`,
        PCC: sessions[b]?.pcc || 0,
        OPC: sessions[b]?.opc || 0,
      })),
    [sessions, belts]
  );

  const pageSize = typeof grid === "number" && grid > 1 ? grid * grid : 0;
  const feedPages = pageSize ? Math.max(1, Math.ceil(belts.length / pageSize)) : 1;
  const page = Math.min(feedPage, feedPages - 1);
  // Choosing a belt on the CONVEYOR BELT card brings its feed into view.
  useEffect(() => {
    const i = belts.indexOf(activeBelt);
    if (pageSize && i >= 0) setFeedPage(Math.floor(i / pageSize));
  }, [activeBelt, pageSize, belts]);
  const visibleBelts =
    grid === "custom" ? customBelts
      : grid === 1 ? [activeBelt]
      : belts.slice(page * pageSize, page * pageSize + pageSize);
  const gridCols = grid === "custom" ? Math.max(Math.ceil(Math.sqrt(Math.max(customBelts.length, 1))), 1) : grid;

  /* ================= RENDER ================= */
  return (
    <div style={{ minHeight: "100vh", background: C.bg, color: C.text, fontFamily: FONT }}>
      <style>{`
        :root { ${cssVars(C)} }
        ${KIT_CSS}
        body { font-family: ${FONT}; -webkit-font-smoothing: antialiased; }
        .led { font-family: ${DISP}; font-weight: 600; font-variant-numeric: tabular-nums; letter-spacing: .02em; }
        .mono { font-family: ${MONO}; }
        h1, h2, h3, .disp { font-family: ${DISP}; }
        * { box-sizing: border-box; }
        input, select, textarea { font-family: inherit; }
        input:focus, select:focus, textarea:focus, button:focus-visible { outline: 2px solid ${C.pcc}; outline-offset: 1px; }
        .bag { position: absolute; left: -20%; }
        .bag.move { animation: bagMove 6s linear infinite; }
        @keyframes bagMove { from { left: -18%; } to { left: 108%; } }
        .beltStripes { width: 200%; height: 100%; opacity: .5;
          background: repeating-linear-gradient(90deg, transparent 0 26px, ${C.lineHi}55 26px 30px); }
        .beltStripes.run { animation: beltRun 1.1s linear infinite; }
        @keyframes beltRun { from { transform: translateX(0); } to { transform: translateX(-30px); } }
        .pulseRed { animation: pulseRed 1s ease-in-out infinite; }
        @keyframes pulseRed { 0%,100% { box-shadow: 0 0 0 0 ${C.red}00; } 50% { box-shadow: 0 0 0 8px ${C.red}33; } }
        .blink { animation: blink 1s steps(2) infinite; }
        @keyframes blink { 50% { opacity: .25; } }
        @media (prefers-reduced-motion: reduce) {
          .bag.move, .beltStripes.run, .pulseRed, .blink { animation: none !important; }
        }
        .hmiBtn { border: none; cursor: pointer; font-family: ${FONT}; font-weight: 600;
          letter-spacing: .12em; border-radius: 6px; transition: filter .15s, transform .05s; }
        .hmiBtn:active { transform: translateY(1px); }
        .hmiBtn:hover { filter: brightness(1.12); }
        .hmiBtn:disabled { opacity: .35; cursor: not-allowed; }
        .miniBtn { background: transparent; border: 1px solid ${C.line}; color: ${C.dim}; border-radius: 4px;
          padding: 2px 7px; font-size: 9px; font-weight: 700; letter-spacing: .1em; cursor: pointer; font-family: ${FONT}; }
        .miniBtn:hover:not(:disabled) { color: ${C.pcc}; border-color: ${C.pcc}; }
        .miniBtn.danger:hover:not(:disabled) { color: ${C.red}; border-color: ${C.red}; }
        .miniBtn:disabled { opacity: .35; cursor: not-allowed; }
        .fld { width: 100%; background: ${C.bg}; border: 1px solid ${C.line}; color: ${C.text};
          border-radius: 5px; padding: 7px 9px; font-size: 13px; }
        @media print {
          body * { visibility: hidden !important; }
          .printArea, .printArea * { visibility: visible !important; }
          .printArea { position: absolute; left: 0; top: 0; width: 100%; color: #000; }
          .noPrint { display: none !important; }
        }
        .lbl { font-size: 10px; letter-spacing: .18em; color: ${C.dim}; font-weight: 700; margin-bottom: 4px; display:block; }
        table.rep th { text-align: left; font-size: 10px; letter-spacing: .14em; color: ${C.dim};
          padding: 8px 10px; border-bottom: 1px solid ${C.line}; white-space: nowrap; }
        table.rep td { padding: 8px 10px; font-size: 12px; border-bottom: 1px solid ${C.line}22; white-space: nowrap; }
        table.rep tr:hover td { background: ${C.panelHi}; }
        ::placeholder { color: ${C.faint}; }
        .cfgCard { background: ${C.panel}; border: 1px solid ${C.line}; border-radius: 8px; padding: 16px; }
      `}</style>

      {/* ================= HEADER ================= */}
      <header style={{
        display: "flex", alignItems: "center", justifyContent: "space-between",
        padding: "10px 18px", borderBottom: `1px solid ${C.line}`, background: C.panel,
        position: "sticky", top: 0, zIndex: 20, height: 61,
      }}>
        <div style={{ display: "flex", alignItems: "center", gap: 12 }}>
          <div style={{
            width: 34, height: 34, borderRadius: 6, display: "grid", placeItems: "center",
            background: `linear-gradient(135deg,${C.pcc}22,${C.opc}22)`, border: `1px solid ${C.lineHi}`,
            fontSize: 16,
          }}>🏗️</div>
          <div>
            <div style={{ fontWeight: 700, letterSpacing: "0.12em", fontSize: 14 }}>
              CEMENT BAG COUNTING &amp; MANAGEMENT SYSTEM
            </div>
            <div style={{ fontSize: 10, color: C.dim, letterSpacing: "0.2em" }}>
              <span style={{ color: backendOnline ? C.green : C.red, fontWeight: 700 }}>
                ● EDGE APPLIANCE {backendOnline ? "ONLINE" : "OFFLINE"}
              </span>
              {backendOnline && npu && (
                <span> · NPU {npu.ready ? `${(npu.throughputFps || 0).toFixed(0)} FPS · ${(npu.avgLatencyMs || 0).toFixed(0)} MS` : "NOT READY"}</span>
              )}
              <span> · {belts.length} CAMERA{belts.length === 1 ? "" : "S"} · FIBER STAR</span>
            </div>
          </div>
        </div>

        <div style={{ display: "flex", alignItems: "center", gap: 18 }}>
          <div style={{ textAlign: "right" }}>
            <div className="led" style={{ fontSize: 20, color: C.text }}>
              {now.toLocaleTimeString("en-GB")}
            </div>
            <div style={{ fontSize: 10, color: C.dim, letterSpacing: "0.14em" }}>
              {now.toLocaleDateString("en-GB", { day: "2-digit", month: "short", year: "numeric" }).toUpperCase()}
            </div>
          </div>
          <div style={{
            padding: "6px 12px", borderRadius: 6, border: `1px solid ${C.lineHi}`,
            background: C.panelHi, textAlign: "center",
          }}>
            <div style={{ fontSize: 9, color: C.dim, letterSpacing: "0.2em" }}>ACTIVE SHIFT</div>
            <div className="led" style={{ fontSize: 18, color: C.green }}>{shift}</div>
          </div>
          {/* [G] Global alarm silence trigger */}
          <div
            title={warnActive ? `Warning Active! Click to Acknowledge & Silence.` : "No active alarms"}
            onClick={warnActive ? handleAcknowledge : null}
            className={warnActive && !s.alarmAck ? "pulseRed" : ""}
            style={{
              width: 40, height: 40, borderRadius: "50%", display: "grid", placeItems: "center",
              cursor: warnActive ? "pointer" : "default", fontSize: 18,
              background: warnActive ? C.redDeep : C.panelHi,
              border: `1px solid ${warnActive ? C.red : C.line}`,
            }}
          >
            🔔
          </div>
          <button
            className="hmiBtn"
            title={theme === "dark" ? "Switch to light theme" : "Switch to dark theme"}
            onClick={() => setTheme((t) => (t === "dark" ? "light" : "dark"))}
            style={{
              width: 40, height: 40, borderRadius: "50%", fontSize: 16, padding: 0,
              background: C.panelHi, color: C.text, border: `1px solid ${C.line}`,
            }}
          >
            {theme === "dark" ? "☀" : "☾"}
          </button>
          <ProfileMenu open={profileOpen} setOpen={setProfileOpen} setView={setView} flash={flash} />
        </div>
      </header>
      {!backendOnline && (
        <div role="alert" style={{
          position: "sticky", top: 61, zIndex: 40, background: C.redDeep, color: "#fff", borderBottom: `1px solid ${C.red}`,
          padding: "8px 16px", fontSize: 12.5, display: "flex", gap: 10, alignItems: "center", justifyContent: "center",
        }}>
          <b>⚠ Backend offline</b> — nothing can be loaded or saved. Check the backend service
          (<span style={{ fontFamily: MONO }}>docker compose ps</span>) or open this dashboard on port 80.
        </div>
      )}

      {/* ================= BODY ================= */}
      <div style={{ display: "flex", alignItems: "stretch" }}>
        <NavSidebar open={sidebarOpen} setOpen={setSidebarOpen} view={view} setView={setView}
          system={gauges} backendOnline={backendOnline} beltCount={belts.length} theme={theme} />

        <div style={{ flex: 1, minWidth: 0, display: "flex", flexDirection: "column" }}>

          {/* ---------------- DASHBOARD ---------------- */}
          {view === "dashboard" && (
            <main style={{ display: "grid", gridTemplateColumns: "270px 1fr", gap: 14, padding: 14, maxWidth: 1500, width: "100%", margin: "0 auto" }}>
              <aside style={{ display: "flex", flexDirection: "column", gap: 12 }}>
                <div style={{ background: C.panel, border: `1px solid ${C.line}`, borderRadius: 8, padding: 12 }}>
                  <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", marginBottom: 6 }}>
                    <span className="lbl" style={{ margin: 0 }}>CONVEYOR BELT</span>
                    <span style={{ display: "flex", gap: 4 }}>
                      <button className="miniBtn" disabled={!backendOnline} title="Add a conveyor belt"
                        onClick={() => setBeltModal("add")}>＋ ADD</button>
                      <button className="miniBtn danger" disabled={!backendOnline || !belts.includes(activeBelt)}
                        title={`Remove belt ${activeBelt}`} onClick={() => setBeltModal({ remove: activeBelt })}>− REMOVE</button>
                    </span>
                  </div>
                  <div style={{ display: "grid", gridTemplateColumns: `repeat(${Math.min(Math.max(belts.length, 1), 5)},1fr)`, gap: 6 }}>
                    {belts.length === 0 && (
                      <span style={{ gridColumn: "1 / -1", fontSize: 11, color: C.faint }}>No conveyor belt yet — press ＋ ADD.</span>
                    )}
                    {belts.map((b) => {
                      const st = sessions[b].state;
                      const col = liveFeeds[b]?.state === "error" ? C.red : st === "running" ? C.green : st === "paused" ? C.yellow : C.faint;
                      return (
                        <button
                          key={b}
                          className="hmiBtn"
                          title={`Belt ${b} · ${deviceConfig[b]?.name || `Loading Point ${b}`}${deviceConfig[b]?.location ? ` · ${deviceConfig[b].location}` : ""}`}
                          onClick={() => setActiveBelt(b)}
                          style={{
                            padding: "8px 0", fontSize: 13,
                            background: activeBelt === b ? C.panelHi : C.bg,
                            border: `1px solid ${activeBelt === b ? C.pcc : C.line}`,
                            color: C.text, position: "relative",
                          }}
                        >
                          {b}
                          <span style={{
                            position: "absolute", top: 4, right: 4, width: 6, height: 6,
                            borderRadius: "50%", background: col,
                          }} />
                        </button>
                      );
                    })}
                  </div>
                  <div style={{ marginTop: 8, fontSize: 9, color: C.faint, letterSpacing: "0.08em" }}>
                    ● GREEN RUNNING · YELLOW PAUSED · RED LINK DOWN
                  </div>
                </div>

                <div style={{ background: C.panel, border: `1px solid ${C.line}`, borderRadius: 8, padding: 12, display: "flex", flexDirection: "column", gap: 10 }}>
                  <div style={{ fontSize: 11, letterSpacing: "0.18em", color: C.text, fontWeight: 700 }}>
                    SHIPMENT SETUP — BELT {activeBelt}
                  </div>

                  <div>
                    <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", marginBottom: 4 }}>
                      <label className="lbl" htmlFor="vessel" style={{ margin: 0 }}>VESSEL NAME</label>
                      <span style={{ display: "flex", gap: 4 }}>
                        <button className="miniBtn" disabled={!backendOnline || !(s.vessel || "").trim()}
                          title="Save this vessel, shipment no. and destination to the vessel list" onClick={saveVessel}>＋ SAVE</button>
                        <button className="miniBtn" disabled={!backendOnline} title="Add, edit or remove saved vessels"
                          onClick={() => setVesselModal(true)}>MANAGE</button>
                      </span>
                    </div>
                    <input id="vessel" className="fld" list="vlist" value={s.vessel} disabled={disabledInputs}
                      placeholder="Select or type vessel…"
                      onChange={(e) => applySaved(e.target.value)} />
                    <datalist id="vlist">
                      {vessels.map((v) => <option key={v.id} value={v.vessel}>{[v.shipment, v.destination].filter(Boolean).join(" · ")}</option>)}
                    </datalist>
                  </div>
                  <div>
                    <label className="lbl" htmlFor="ship">SHIPMENT NO</label>
                    <input id="ship" className="fld" value={s.shipment} disabled={disabledInputs}
                      placeholder="SHP-XXXX-XXX"
                      onChange={(e) => patch(activeBelt, { shipment: e.target.value })} />
                  </div>
                  <div>
                    <label className="lbl" htmlFor="dest">DESTINATION</label>
                    <input id="dest" className="fld" value={s.destination} disabled={disabledInputs}
                      placeholder="Port / anchorage"
                      onChange={(e) => patch(activeBelt, { destination: e.target.value })} />
                  </div>

                  <div style={{ display: "grid", gridTemplateColumns: "1fr 1fr", gap: 8 }}>
                    <div>
                      <label className="lbl" htmlFor="pccT" style={{ color: C.pcc }}>PCC TARGET</label>
                      <input id="pccT" type="number" min="0" className="fld" value={s.pccTarget} disabled={disabledInputs}
                        onChange={(e) => patch(activeBelt, { pccTarget: e.target.value })} />
                    </div>
                    <div>
                      <label className="lbl" htmlFor="opcT" style={{ color: C.opc }}>OPC TARGET</label>
                      <input id="opcT" type="number" min="0" className="fld" value={s.opcTarget} disabled={disabledInputs}
                        onChange={(e) => patch(activeBelt, { opcTarget: e.target.value })} />
                    </div>
                  </div>

                  <div>
                    <label className="lbl" htmlFor="warn">WARNING THRESHOLD (BAGS REMAINING)</label>
                    <input id="warn" type="number" min="0" className="fld" value={s.warnThreshold} disabled={disabledInputs}
                      onChange={(e) => patch(activeBelt, { warnThreshold: e.target.value })} />
                  </div>

                  <div style={{
                    marginTop: 2, padding: "10px 12px", borderRadius: 6,
                    background: C.bg, border: `1px dashed ${C.lineHi}`,
                    display: "flex", justifyContent: "space-between", alignItems: "center",
                  }}>
                    <span className="lbl" style={{ margin: 0 }}>TOTAL TARGET</span>
                    <span className="led" style={{ fontSize: 22, color: C.text }}>{fmt(totalTarget)}</span>
                  </div>
                </div>

                <div style={{ background: C.panel, border: `1px solid ${C.line}`, borderRadius: 8, padding: 12 }}>
                  <span className="lbl">SESSION STATE</span>
                  <div style={{ display: "flex", alignItems: "center", gap: 8 }}>
                    <span style={{
                      width: 10, height: 10, borderRadius: "50%",
                      background: s.state === "running" ? C.green : s.state === "paused" ? C.yellow : C.red,
                    }} className={s.state === "running" ? "blink" : ""} />
                    <span style={{ fontWeight: 700, letterSpacing: "0.14em", fontSize: 13 }}>
                      {s.forceStopped ? "FORCE STOPPED" : s.state.toUpperCase()}
                    </span>
                  </div>
                  {targetReached && (
                    <div style={{ marginTop: 8, fontSize: 11, color: C.opc }}>
                      Target reached — further bags counted as Replaced Bags.
                    </div>
                  )}
                  {s.state !== "running" && (
                    <div style={{ marginTop: 8, fontSize: 11, color: C.yellow, lineHeight: 1.5 }}>
                      {s.state === "paused" ? "Paused — bags passing the zone are not booked." : "Not counting — bags are booked only while a session runs. Press ▶ COUNT START (targets optional)."}
                    </div>
                  )}
                </div>
              </aside>

              <section style={{ display: "flex", flexDirection: "column", gap: 12, minWidth: 0 }}>
                {warnActive && (
                  <div className={s.alarmAck ? "" : "blink"} style={{
                    display: "flex", alignItems: "center", justifyContent: "space-between",
                    background: C.redDeep, border: `1px solid ${C.red}`, borderRadius: 8,
                    padding: "10px 16px",
                  }}>
                    <span style={{ fontWeight: 700, letterSpacing: "0.1em", fontSize: 13 }}>
                      ⚠ WARNING — {fmt(remaining)} BAGS REMAINING ON BELT {activeBelt} · PREPARE SHUT-OFF
                    </span>
                    {!s.alarmAck && (
                      <div style={{ display: "flex", gap: 8 }}>
                        {/* [G] Runtime manual audio stop */}
                        <button className="hmiBtn" onClick={stopBeep}
                          style={{ background: "transparent", border: `1px solid ${C.red}`, color: C.text, padding: "6px 14px", fontSize: 11 }}>
                          🔇 SILENCE AUDIO
                        </button>
                        <button className="hmiBtn" onClick={handleAcknowledge}
                          style={{ background: C.red, color: "#fff", padding: "6px 14px", fontSize: 11 }}>
                          ACKNOWLEDGE
                        </button>
                      </div>
                    )}
                  </div>
                )}

                <div style={{ display: "grid", gridTemplateColumns: "1fr 1fr 190px", gap: 12 }}>
                  {[
                    { name: "PCC BAGS", col: C.pcc, val: s.pcc, tgt: Number(s.pccTarget) || 0 },
                    { name: "OPC BAGS", col: C.opc, val: s.opc, tgt: Number(s.opcTarget) || 0 },
                  ].map((c) => (
                    <div key={c.name} style={{
                      background: C.panel, border: `1px solid ${C.line}`, borderTop: `3px solid ${c.col}`,
                      borderRadius: 8, padding: "14px 18px",
                    }}>
                      <div style={{ display: "flex", justifyContent: "space-between", marginBottom: 8 }}>
                        <span className="lbl" style={{ margin: 0, color: c.col }}>{c.name} · LIVE COUNT</span>
                        <span style={{ fontSize: 10, color: C.dim, letterSpacing: "0.1em" }}>{c.tgt ? `TARGET ${fmt(c.tgt)}` : "NO TARGET"}</span>
                      </div>
                      <LedCount value={c.val} color={c.col} />
                      <div style={{ marginTop: 12, height: 6, background: C.bg, borderRadius: 3, overflow: "hidden" }}>
                        <div style={{
                          width: `${c.tgt ? Math.min((c.val / c.tgt) * 100, 100) : 0}%`, height: "100%",
                          background: c.col, transition: "width .5s ease",
                        }} />
                      </div>
                    </div>
                  ))}
                  <div style={{
                    background: C.panel, border: `1px solid ${C.line}`, borderRadius: 8,
                    display: "flex", flexDirection: "column", alignItems: "center", justifyContent: "center", padding: 8,
                  }}>
                    <ProgressRing pct={totalTarget ? totalCount / totalTarget : 0} over={targetReached} open={!totalTarget} />
                    <span className="led" style={{ fontSize: 16, color: C.text }}>{fmt(totalCount)} / {fmt(totalTarget)}</span>
                    <span style={{ fontSize: 9, color: C.dim, letterSpacing: "0.16em" }}>TOTAL BAGS</span>
                  </div>
                </div>

                <div style={{
                  display: "grid", gridTemplateColumns: "auto 1fr 1fr 1fr", gap: 12, alignItems: "center",
                  background: `linear-gradient(90deg,${C.opc}0D,transparent)`,
                  border: `1px solid ${C.opc}44`, borderRadius: 8, padding: "10px 16px",
                }}>
                  <span style={{ fontSize: 11, fontWeight: 700, letterSpacing: "0.16em", color: C.opc }}>
                    REPLACED BAGS<br /><span style={{ fontWeight: 400, fontSize: 9, color: C.dim }}>OVERAGE AFTER TARGET</span>
                  </span>
                  {[
                    ["PCC", s.repPcc, C.pcc],
                    ["OPC", s.repOpc, C.opc],
                    ["TOTAL", s.repPcc + s.repOpc, C.text],
                  ].map(([n, v, col]) => (
                    <div key={n} style={{ textAlign: "center" }}>
                      <div style={{ fontSize: 9, color: C.dim, letterSpacing: "0.18em" }}>{n}</div>
                      <span className="led" style={{ fontSize: 26, color: col }}>{pad(v, 4)}</span>
                    </div>
                  ))}
                </div>

                <div style={{ background: C.panel, border: `1px solid ${C.line}`, borderRadius: 8, padding: 12 }}>
                  <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", marginBottom: 10, flexWrap: "wrap", gap: 8 }}>
                    <span style={{ fontSize: 11, fontWeight: 700, letterSpacing: "0.18em" }}>
                      LIVE CAMERA FEEDS · FIBER STAR — CONTROL ROOM
                      <span style={{ fontSize: 9, color: C.faint, fontWeight: 400, marginLeft: 10, letterSpacing: "0.08em" }}>
                        DOUBLE-CLICK A FEED FOR FULL SCREEN
                      </span>
                    </span>
                    <div style={{ display: "flex", gap: 6, alignItems: "center" }}>
                      {feedPages > 1 && (
                        <span style={{ display: "flex", gap: 4, alignItems: "center", marginRight: 6 }}>
                          <button className="hmiBtn" disabled={page === 0} onClick={() => setFeedPage(page - 1)}
                            style={{ padding: "4px 9px", fontSize: 11, background: C.bg, color: C.dim, border: `1px solid ${C.line}` }}>‹</button>
                          <span style={{ fontSize: 10, color: C.dim, letterSpacing: "0.12em", minWidth: 62, textAlign: "center" }}>
                            PAGE {page + 1}/{feedPages}
                          </span>
                          <button className="hmiBtn" disabled={page >= feedPages - 1} onClick={() => setFeedPage(page + 1)}
                            style={{ padding: "4px 9px", fontSize: 11, background: C.bg, color: C.dim, border: `1px solid ${C.line}` }}>›</button>
                        </span>
                      )}
                      {[1, 2, 3, 4, "custom"].map((g) => (
                        <button key={g} className="hmiBtn" onClick={() => setGrid(g)}
                          style={{
                            padding: "4px 10px", fontSize: 11,
                            background: grid === g ? C.pcc : C.bg,
                            color: grid === g ? "#04222E" : C.dim,
                            border: `1px solid ${grid === g ? C.pcc : C.line}`,
                          }}>
                          {g === "custom" ? "CUSTOM" : `${g}×${g}`}
                        </button>
                      ))}
                    </div>
                  </div>

                  {grid === "custom" && (
                    <div style={{ display: "flex", gap: 6, marginBottom: 10, alignItems: "center", flexWrap: "wrap" }}>
                      <span className="lbl" style={{ margin: 0 }}>SHOW BELTS:</span>
                      {belts.map((b) => {
                        const on = customBelts.includes(b);
                        return (
                          <button key={b} className="hmiBtn"
                            onClick={() =>
                              setCustomBelts((prev) =>
                                on ? prev.filter((x) => x !== b) : [...prev, b].sort((x, y) => x - y)
                              )
                            }
                            style={{
                              padding: "3px 12px", fontSize: 11,
                              background: on ? C.green : C.bg,
                              color: on ? "#04140B" : C.dim,
                              border: `1px solid ${on ? C.green : C.line}`,
                            }}>
                            {b}
                          </button>
                        );
                      })}
                    </div>
                  )}

                  <div style={{ display: "grid", gap: 8, gridTemplateColumns: `repeat(${gridCols}, 1fr)` }}>
                    {visibleBelts.map((b) => (
                      <CameraTile
                        key={b}
                        belt={b}
                        feed={liveFeeds[b]}
                        backendOnline={backendOnline}
                        theme={theme}
                        active={b === activeBelt}
                        sessionState={sessions[b]?.state}
                        sessionPcc={sessions[b]?.pcc || 0}
                        sessionOpc={sessions[b]?.opc || 0}
                        small={typeof grid === "number" && grid >= 3}
                        onClick={() => setActiveBelt(b)}
                        onDoubleClick={() => setFullscreenBelt(b)}
                      />
                    ))}
                    {typeof grid === "number" && grid > 1 &&
                      Array.from({ length: Math.max(grid * grid - visibleBelts.length, 0) }).map((_, i) => (
                        <div key={`spare-${i}`} style={{
                          aspectRatio: "16/9", borderRadius: 6, border: `1px dashed ${C.line}`,
                          display: "grid", placeItems: "center", color: C.faint,
                          fontSize: 10, letterSpacing: "0.2em", background: "#080B0F",
                        }}>
                          SPARE CHANNEL
                        </div>
                      ))}
                    {grid === "custom" && customBelts.length === 0 && (
                      <div style={{
                        gridColumn: "1 / -1", padding: 30, textAlign: "center",
                        color: C.faint, fontSize: 11, letterSpacing: "0.14em",
                        border: `1px dashed ${C.line}`, borderRadius: 6,
                      }}>
                        SELECT AT LEAST ONE BELT TO DISPLAY
                      </div>
                    )}
                  </div>
                </div>

                <div style={{ display: "grid", gridTemplateColumns: "1fr 1fr", gap: 12 }}>
                  <div className="cfgCard">
                    <div style={{ fontSize: 10, fontWeight: 700, letterSpacing: "0.18em", color: C.dim, marginBottom: 8 }}>
                      SHIFT {shift} · PCC VS OPC PER BELT
                    </div>
                    <ShiftBarChart data={shiftBarData} theme={theme} />
                  </div>
                  <div className="cfgCard">
                    <div style={{ fontSize: 10, fontWeight: 700, letterSpacing: "0.18em", color: C.dim, marginBottom: 8 }}>
                      LIVE COUNTING VELOCITY · ALL BELTS
                    </div>
                    <VelocityLineChart data={velocity} theme={theme} />
                  </div>
                </div>
              </section>
            </main>
          )}

          {/* ---------------- REPORTS ---------------- */}
          {view === "reports" && (() => {
            const groups = groupReport(report.sessions || [], reportFilter.type);
            const totals = report.totals || {};
            const statusColor = (st) => st === "Completed" ? C.green : st === "Force Stopped" ? C.red : st === "In Progress" ? C.pcc : C.yellow;
            const setF = (k) => (e) => setReportFilter((f) => ({ ...f, [k]: e.target.value }));
            return (
            <main style={{ display: "grid", gridTemplateColumns: "250px 1fr", gap: 14, padding: 14, maxWidth: 1500, width: "100%", margin: "0 auto" }}>
              <aside className="noPrint" style={{ background: C.panel, border: `1px solid ${C.line}`, borderRadius: 8, padding: 14, display: "flex", flexDirection: "column", gap: 14, alignSelf: "start" }}>
                <div>
                  <span className="lbl">DATE RANGE</span>
                  <input type="date" className="fld" value={reportFilter.from} onChange={setF("from")} style={{ marginBottom: 6 }} />
                  <input type="date" className="fld" value={reportFilter.to} onChange={setF("to")} />
                </div>
                <div>
                  <span className="lbl">SHIFT</span>
                  <select className="fld" value={reportFilter.shift} onChange={setF("shift")}>
                    <option value="ALL">ALL</option>
                    <option value="A">A (06:00–14:00)</option>
                    <option value="B">B (14:00–22:00)</option>
                    <option value="C">C (22:00–06:00)</option>
                  </select>
                </div>
                <div>
                  <span className="lbl">REPORT TYPE</span>
                  <select className="fld" value={reportFilter.type} onChange={setF("type")}>
                    <option value="session">Session-wise (every loading)</option>
                    <option value="vessel">Vessel-wise</option>
                    <option value="date">Daily</option>
                    <option value="belt">Belt-wise</option>
                    <option value="shift">Shift-wise</option>
                  </select>
                </div>
                <div>
                  <span className="lbl">BELT</span>
                  <select className="fld" value={reportFilter.belt} onChange={setF("belt")}>
                    <option value="0">All belts + grand total</option>
                    {belts.map((b) => <option key={b} value={String(b)}>Belt {b}</option>)}
                  </select>
                </div>
                <button className="hmiBtn" onClick={loadReports} disabled={!backendOnline}
                  style={{ background: C.pcc, color: "#04222E", padding: "10px", fontSize: 12 }}>
                  APPLY FILTERS
                </button>
                <div style={{ fontSize: 10, color: C.faint, lineHeight: 1.6 }}>
                  A record is written when a session is stopped. Running sessions are listed as “In Progress”.
                </div>
              </aside>

              <section className="printArea" style={{ display: "flex", flexDirection: "column", gap: 14, minWidth: 0 }}>
                <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", gap: 12, flexWrap: "wrap" }}>
                  <div>
                    <div style={{ fontWeight: 700, letterSpacing: "0.14em", fontSize: 15 }}>SYSTEM REPORTS & DATA LOGGING</div>
                    <div style={{ fontSize: 10, color: C.dim, letterSpacing: "0.14em" }}>
                      {fmtDate(reportFilter.from)} – {fmtDate(reportFilter.to)} · SHIFT {reportFilter.shift} ·{" "}
                      {reportFilter.belt === "0" ? "ALL BELTS" : `BELT ${reportFilter.belt}`} · {(report.sessions || []).length} SESSIONS
                    </div>
                  </div>
                  <div className="noPrint" style={{ display: "flex", gap: 8 }}>
                    <button className="hmiBtn" onClick={() => window.print()}
                      style={{ background: "transparent", border: `1px solid ${C.red}`, color: C.red, padding: "8px 16px", fontSize: 11 }}>
                      ⬇ EXPORT PDF
                    </button>
                    <a className="hmiBtn" href={`/api/reports.csv?${reportQuery}`} download
                      style={{ background: "transparent", border: `1px solid ${C.green}`, color: C.green, padding: "8px 16px", fontSize: 11, textDecoration: "none", borderRadius: 4 }}>
                      ⬇ EXPORT CSV
                    </a>
                  </div>
                </div>

                <div style={{ background: C.panel, border: `1px solid ${C.line}`, borderRadius: 8, overflowX: "auto" }}>
                  <table className="rep" style={{ width: "100%", borderCollapse: "collapse" }}>
                    <thead>
                      <tr>
                        {(reportFilter.type === "session"
                          ? ["DATE", "SHIFT", "BELT", "VESSEL", "SHIPMENT NO", "PCC", "OPC", "REPLACED", "TOTAL", "STATUS"]
                          : [GROUP_LABEL[reportFilter.type], "SESSIONS", "PCC", "OPC", "REPLACED", "TOTAL"]
                        ).map((h) => <th key={h}>{h}</th>)}
                      </tr>
                    </thead>
                    <tbody>
                      {(report.sessions || []).length === 0 && (
                        <tr><td colSpan={10} style={{ textAlign: "center", color: C.faint, padding: 24, letterSpacing: "0.14em", fontSize: 11 }}>
                          NO SESSIONS IN THIS RANGE
                        </td></tr>
                      )}
                      {reportFilter.type === "session"
                        ? (report.sessions || []).map((r) => (
                          <tr key={r.id}>
                            <td>{fmtDate(r.startedAt)}<div style={{ fontSize: 9, color: C.faint }}>{fmtTime(r.startedAt)}–{r.endedAt ? fmtTime(r.endedAt) : "now"}</div></td>
                            <td><span className="led">{r.shift}</span></td>
                            <td>{r.belt}</td>
                            <td>{r.vessel || "—"}</td>
                            <td style={{ color: C.dim }}>{r.shipment || "—"}</td>
                            <td><span className="led" style={{ color: C.pcc }}>{fmt(r.pcc)}</span></td>
                            <td><span className="led" style={{ color: C.opc }}>{fmt(r.opc)}</span></td>
                            <td><span className="led" style={{ color: r.replaced ? C.opc : C.faint }}>{fmt(r.replaced)}</span></td>
                            <td>
                              <span className="led" style={{ color: C.text, fontWeight: 700 }}>{fmt(r.total)}</span>
                              {r.manual > 0 && <div style={{ fontSize: 9, color: C.yellow }}>incl. {r.manual} manual</div>}
                            </td>
                            <td title={r.remark || ""}>
                              <span style={{ fontSize: 10, fontWeight: 700, letterSpacing: "0.1em", color: statusColor(r.status) }}>● {r.status.toUpperCase()}</span>
                              {r.remark && <div style={{ fontSize: 9, color: C.faint, maxWidth: 220 }}>{r.remark}</div>}
                            </td>
                          </tr>
                        ))
                        : groups.map((g) => (
                          <tr key={g.key}>
                            <td>{g.label}</td>
                            <td><span className="led">{g.sessions}</span></td>
                            <td><span className="led" style={{ color: C.pcc }}>{fmt(g.pcc)}</span></td>
                            <td><span className="led" style={{ color: C.opc }}>{fmt(g.opc)}</span></td>
                            <td><span className="led" style={{ color: g.replaced ? C.opc : C.faint }}>{fmt(g.replaced)}</span></td>
                            <td><span className="led" style={{ color: C.text, fontWeight: 700 }}>{fmt(g.total)}</span></td>
                          </tr>
                        ))}
                      {(report.sessions || []).length > 0 && (
                        <tr style={{ background: C.panelHi }}>
                          <td colSpan={reportFilter.type === "session" ? 5 : 2} style={{ fontWeight: 700, letterSpacing: "0.14em", fontSize: 11 }}>GRAND TOTAL</td>
                          <td><span className="led" style={{ color: C.pcc }}>{fmt(totals.pcc)}</span></td>
                          <td><span className="led" style={{ color: C.opc }}>{fmt(totals.opc)}</span></td>
                          <td><span className="led" style={{ color: C.opc }}>{fmt(totals.replaced)}</span></td>
                          <td><span className="led" style={{ color: C.text, fontWeight: 700 }}>{fmt(totals.total)}</span></td>
                          {reportFilter.type === "session" && <td />}
                        </tr>
                      )}
                    </tbody>
                  </table>
                </div>

                {(report.manual || []).length > 0 && (
                  <div style={{ background: C.panel, border: `1px solid ${C.yellow}55`, borderRadius: 8, overflowX: "auto" }}>
                    <div style={{ padding: "10px 12px", fontSize: 11, fontWeight: 700, letterSpacing: "0.16em", color: C.yellow }}>MANUAL ENTRIES</div>
                    <table className="rep" style={{ width: "100%", borderCollapse: "collapse" }}>
                      <thead><tr>{["TIME", "SHIFT", "BELT", "VESSEL", "PRODUCT", "COUNT", "REMARK"].map((h) => <th key={h}>{h}</th>)}</tr></thead>
                      <tbody>
                        {report.manual.map((m, i) => (
                          <tr key={`${m.at}-${i}`}>
                            <td>{fmtDate(m.at)} {fmtTime(m.at)}</td>
                            <td><span className="led">{m.shift}</span></td>
                            <td>{m.belt}</td>
                            <td>{m.vessel || "—"}</td>
                            <td style={{ color: m.product === "PCC" ? C.pcc : C.opc, fontWeight: 700 }}>{m.product}</td>
                            <td><span className="led">{fmt(m.count)}</span></td>
                            <td style={{ color: C.dim }}>{m.remark}</td>
                          </tr>
                        ))}
                      </tbody>
                    </table>
                  </div>
                )}

                <div className="noPrint">
                  <ManualOverride onSubmit={logManual} disabled={!backendOnline} belts={belts} />
                </div>
              </section>
            </main>
            );
          })()}

          {/* ---------------- CAMERA CONFIGURATION ---------------- */}
          {view === "cameraConfig" && (
            <main style={{ padding: 16, maxWidth: 1480, width: "100%", margin: "0 auto", display: "flex", flexDirection: "column", gap: 16 }}>
              <CameraConfigPage deviceConfig={deviceConfig} belts={belts}
                liveFeeds={liveFeeds} backendOnline={backendOnline} videos={videos} refreshVideos={refreshVideos}
                onSaved={onCameraSaved} onRemoved={loadCameras} flash={flash} />

              {/* ---------------- RECORDED VIDEO INFERENCE ---------------- */}
              <div className="cfgCard" style={{ borderLeft: `3px solid ${C.opc}`, display: "flex", flexDirection: "column", gap: 12 }}>
                <div>
                  <div style={{ fontWeight: 700, letterSpacing: "0.14em", fontSize: 12 }}>RECORDED VIDEO INFERENCE</div>
                  <div style={{ fontSize: 10, color: C.dim, letterSpacing: "0.1em", marginTop: 4 }}>
                    UPLOAD A RECORDING, THEN RUN IT ON ANY BELT · PLAYS IN A LOOP THROUGH THE SAME NPU PIPELINE
                  </div>
                </div>

                <div style={{ display: "flex", gap: 12, alignItems: "center", flexWrap: "wrap" }}>
                  <label className="hmiBtn" style={{
                    background: uploading || !backendOnline ? C.panelHi : C.opc, color: uploading ? C.dim : "#241500",
                    padding: "9px 16px", fontSize: 10, cursor: uploading || !backendOnline ? "not-allowed" : "pointer",
                  }}>
                    ⬆ UPLOAD RECORDING
                    <input type="file" accept="video/*,.mkv,.ts,.h264,.h265" disabled={uploading || !backendOnline} style={{ display: "none" }}
                      onChange={(e) => {
                        const file = e.target.files?.[0];
                        e.target.value = "";
                        uploadRecording(file);
                      }} />
                  </label>
                  {uploading ? (
                    <div style={{ flex: 1, minWidth: 200, display: "flex", alignItems: "center", gap: 10 }}>
                      <div style={{ flex: 1, height: 6, background: C.bg, border: `1px solid ${C.line}`, borderRadius: 3, overflow: "hidden" }}>
                        <div style={{ width: `${Math.round(uploadProgress * 100)}%`, height: "100%", background: C.opc, transition: "width .2s" }} />
                      </div>
                      <span className="led" style={{ fontSize: 12, color: C.opc }}>{Math.round(uploadProgress * 100)}%</span>
                    </div>
                  ) : (
                    <span style={{ fontSize: 10, color: C.faint, letterSpacing: "0.08em" }}>MP4 · MKV · AVI · MOV · TS · WEBM — streamed straight to disk, any size</span>
                  )}
                </div>

                {videos.length === 0 ? (
                  <div style={{ fontSize: 10, color: C.faint, letterSpacing: "0.12em" }}>NO RECORDINGS UPLOADED YET</div>
                ) : (
                  <div style={{ display: "flex", flexDirection: "column", gap: 6 }}>
                    {videos.map((v) => (
                      <div key={v.name} style={{
                        display: "grid", gridTemplateColumns: "1fr 120px 80px auto auto auto", gap: 10, alignItems: "center",
                        padding: "8px 10px", background: C.bg, border: `1px solid ${C.line}`, borderRadius: 6,
                      }}>
                        <span title={v.name} style={{ fontSize: 11, color: C.text, overflow: "hidden", textOverflow: "ellipsis", whiteSpace: "nowrap" }}>
                          {v.name.replace(/^(\d{8}-\d{6}|\d+|belt\d+)_/, "")}
                        </span>
                        <span style={{ fontSize: 10, color: v.belts?.length ? C.green : C.faint, letterSpacing: "0.08em" }}>
                          {v.belts?.length ? `● ON BELT ${v.belts.join(", ")}` : "IDLE"}
                        </span>
                        <span style={{ fontSize: 10, color: C.dim }}>{(v.bytes / 1048576).toFixed(1)} MB</span>
                        <select className="fld" style={{ width: 90, padding: "6px 8px" }}
                          value={videoBelt[v.name] || belts[0] || ""}
                          onChange={(e) => setVideoBelt((prev) => ({ ...prev, [v.name]: Number(e.target.value) }))}>
                          {belts.map((b) => <option key={b} value={b}>BELT {b} · {deviceConfig[b]?.name || `Loading Point ${b}`}</option>)}
                        </select>
                        <button className="hmiBtn" disabled={!belts.length} onClick={() => runVideoOnBelt(v.name, videoBelt[v.name] || belts[0])}
                          style={{ background: C.pcc, color: "#04222E", padding: "7px 14px", fontSize: 10 }}>
                          RUN ON BELT
                        </button>
                        <button className="hmiBtn" disabled={!!v.belts?.length} onClick={() => deleteVideo(v.name)}
                          title={v.belts?.length ? "Stop it on every belt first" : "Delete this recording"}
                          style={{ background: "transparent", border: `1px solid ${C.red}`, color: C.red, padding: "7px 10px", fontSize: 10 }}>
                          DELETE
                        </button>
                      </div>
                    ))}
                  </div>
                )}

                <div>
                  <span className="lbl">BELTS ON RECORDED VIDEO</span>
                  {belts.filter((b) => deviceConfig[b].source === "video").length === 0 ? (
                    <div style={{ fontSize: 10, color: C.faint, letterSpacing: "0.1em" }}>NONE · ALL BELTS USE THEIR RTSP CAMERA</div>
                  ) : (
                    belts.filter((b) => deviceConfig[b].source === "video").map((b) => (
                      <div key={b} style={{ display: "flex", justifyContent: "space-between", alignItems: "center", padding: "4px 0" }}>
                        <span style={{ fontSize: 11, color: C.text }}>BELT {b} · {deviceConfig[b].video}</span>
                        <button className="hmiBtn" onClick={() => stopVideoOnBelt(b)}
                          style={{ background: "transparent", border: `1px solid ${C.red}`, color: C.red, padding: "5px 12px", fontSize: 10 }}>
                          STOP · BACK TO RTSP
                        </button>
                      </div>
                    ))
                  )}
                </div>
              </div>
            </main>
          )}

          {/* ---------------- IOT DISPLAY CONFIGURATION ---------------- */}
          {view === "iotConfig" && (
            <main style={{ padding: 14, maxWidth: 1100, width: "100%", margin: "0 auto", display: "flex", flexDirection: "column", gap: 14 }}>
              <div>
                <div style={{ fontWeight: 700, letterSpacing: "0.14em", fontSize: 15 }}>IoT DISPLAY CONFIGURATION</div>
                <div style={{ fontSize: 10, color: C.dim, letterSpacing: "0.14em" }}>
                  LED / DOT-MATRIX BOARDS AT LOADING POINTS · DISPLAYS POLL THE EDGE APPLIANCE FOR TOTAL + REPLACED COUNT
                </div>
                <div style={{ fontSize: 11, color: C.dim, marginTop: 6, fontFamily: MONO }}>
                  POLL URL: {window.location.origin}/api/display/&lt;belt&gt; · plain text, formatted by the CONTENT setting
                </div>
              </div>
              {belts.map((b) => (
                <div key={b} className="cfgCard" style={{ borderLeft: `3px solid ${C.opc}` }}>
                  <div style={{ display: "flex", justifyContent: "space-between", marginBottom: 10 }}>
                    <span style={{ fontWeight: 700, letterSpacing: "0.14em", fontSize: 12 }}>
                      LED-{pad2(b)} · LOADING POINT {b}
                    </span>
                    <span className="led" style={{ fontSize: 16, color: C.opc }}>
                      {pad(sessions[b].pcc + sessions[b].opc + sessions[b].repPcc + sessions[b].repOpc)}
                    </span>
                  </div>
                  <div style={{ display: "grid", gridTemplateColumns: "1.4fr .7fr .8fr 1.2fr .8fr auto", gap: 10, alignItems: "end" }}>
                    <div>
                      <span className="lbl">DISPLAY IP</span>
                      <input className="fld" value={deviceConfig[b].displayIp}
                        placeholder={`192.168.10.6${b}`}
                        onChange={(e) => patchDevice(b, { displayIp: e.target.value })} />
                    </div>
                    <div>
                      <span className="lbl">PORT</span>
                      <input className="fld" value={deviceConfig[b].displayPort}
                        onChange={(e) => patchDevice(b, { displayPort: e.target.value })} />
                    </div>
                    <div>
                      <span className="lbl">PROTOCOL</span>
                      <select className="fld" value={deviceConfig[b].displayProto}
                        onChange={(e) => patchDevice(b, { displayProto: e.target.value })}>
                        <option>TCP</option><option>UDP</option><option>HTTP POLL</option><option>MQTT</option>
                      </select>
                    </div>
                    <div>
                      <span className="lbl">CONTENT</span>
                      <select className="fld" value={deviceConfig[b].displayContent}
                        onChange={(e) => patchDevice(b, { displayContent: e.target.value })}>
                        <option value="TOTAL+REPLACED">Total + Replaced bags</option>
                        <option value="TOTAL">Total count only</option>
                        <option value="REMAINING">Remaining to target</option>
                      </select>
                    </div>
                    <div>
                      <span className="lbl">REFRESH (MS)</span>
                      <input className="fld" value={deviceConfig[b].refreshMs}
                        onChange={(e) => patchDevice(b, { refreshMs: e.target.value })} />
                    </div>
                    <div style={{ display: "flex", gap: 8 }}>
                      <button className="hmiBtn" onClick={() => pingDisplay(b)}
                        style={{ background: "transparent", border: `1px solid ${C.opc}`, color: C.opc, padding: "9px 14px", fontSize: 10 }}>
                        PING
                      </button>
                      <button className="hmiBtn" onClick={() => saveDisplay(b)}
                        style={{ background: C.green, color: "#04140B", padding: "9px 16px", fontSize: 10 }}>
                        SAVE
                      </button>
                    </div>
                  </div>
                </div>
              ))}
            </main>
          )}

          {/* ---------------- ANALYTICS VIEW ---------------- */}
          {view === "analytics" && (
            <main style={{ padding: 14, maxWidth: 1300, width: "100%", margin: "0 auto", display: "flex", flexDirection: "column", gap: 14 }}>
              <div>
                <div style={{ fontWeight: 700, letterSpacing: "0.14em", fontSize: 15 }}>ANALYTICS</div>
                <div style={{ fontSize: 10, color: C.dim, letterSpacing: "0.14em" }}>SHIFT {shift} LIVE · AGGREGATED ACROSS 5 BELTS</div>
              </div>
              <div className="cfgCard">
                <div style={{ fontSize: 10, fontWeight: 700, letterSpacing: "0.18em", color: C.dim, marginBottom: 8 }}>
                  PCC VS OPC BAGS COUNTED — CURRENT SHIFT, PER BELT
                </div>
                <ShiftBarChart data={shiftBarData} height={300} theme={theme} />
              </div>
              <div className="cfgCard">
                <div style={{ fontSize: 10, fontWeight: 700, letterSpacing: "0.18em", color: C.dim, marginBottom: 8 }}>
                  LIVE COUNTING VELOCITY — BAGS/MIN, ALL BELTS COMBINED
                </div>
                <VelocityLineChart data={velocity} height={300} theme={theme} />
              </div>
            </main>
          )}

          {/* ---------------- DEVICE STATUS ---------------- */}
          {view === "deviceStatus" && (() => {
            const sys = system;
            const n = sys?.npu;
            const cores = n?.devices?.[0]?.cores || [];
            const tile = (label, value, sub, col) => (
              <div key={label} style={{ textAlign: "center", padding: "10px 6px", background: C.bg, borderRadius: 6, border: `1px solid ${C.line}` }}>
                <div style={{ fontSize: 9, color: C.dim, letterSpacing: "0.16em" }}>{label}</div>
                <div className="led" style={{ fontSize: 22, color: col, margin: "4px 0" }}>{value}</div>
                <div style={{ fontSize: 9, color: C.faint }}>{sub}</div>
              </div>
            );
            const pctCol = (p) => (p >= 90 ? C.red : p >= 75 ? C.yellow : C.green);
            return (
            <main style={{ padding: 14, maxWidth: 1200, width: "100%", margin: "0 auto", display: "flex", flexDirection: "column", gap: 14 }}>
              <div>
                <div style={{ fontWeight: 700, letterSpacing: "0.14em", fontSize: 15 }}>DEVICE STATUS</div>
                <div style={{ fontSize: 10, color: C.dim, letterSpacing: "0.14em" }}>
                  EDGE APPLIANCE · DX-M1 NPU · CAMERAS · LED DISPLAYS · REFRESHED EVERY 3 S
                </div>
              </div>

              {!sys ? (
                <div className="cfgCard" style={{ color: backendOnline ? C.dim : C.red, fontSize: 11, letterSpacing: "0.14em" }}>
                  {backendOnline ? "LOADING…" : "● BACKEND OFFLINE — START THE CCPLC BACKEND SERVICE"}
                </div>
              ) : (
                <>
                  <div className="cfgCard">
                    <div style={{ display: "grid", gridTemplateColumns: "repeat(6,1fr)", gap: 10 }}>
                      {tile("EDGE APPLIANCE", "ONLINE", `${sys.hostname} · up ${fmtDuration(sys.uptimeSec)}`, C.green)}
                      {tile("NPU", n?.ready ? "READY" : "ERROR", n?.ready ? `DX-RT ${n.runtimeVersion} · ${n.bound}` : (n?.error || "").slice(0, 40), n?.ready ? C.green : C.red)}
                      {tile("NPU THROUGHPUT", `${(n?.throughputFps || 0).toFixed(0)}`, "inferences / s (all belts)", C.pcc)}
                      {tile("NPU LATENCY", `${(n?.avgLatencyMs || 0).toFixed(0)} ms`, `${n?.inflight ?? 0} / ${n?.bufferCount ?? 0} jobs in flight`, C.pcc)}
                      {tile("CPU", `${sys.cpu?.usedPercent ?? 0}%`, `${sys.cpu?.cores} cores · load ${sys.cpu?.load1}`, pctCol(sys.cpu?.usedPercent || 0))}
                      {tile("MEMORY", `${sys.memory?.usedPercent ?? 0}%`, `${fmt(sys.memory?.usedMb)} / ${fmt(sys.memory?.totalMb)} MB`, pctCol(sys.memory?.usedPercent || 0))}
                    </div>
                    <div style={{ display: "grid", gridTemplateColumns: "repeat(4,1fr)", gap: 10, marginTop: 10 }}>
                      {cores.map((c) => tile(`NPU CORE ${c.core}`, `${c.temperatureC}°C`, `${c.clockMhz} MHz · ${c.voltageMv} mV`, c.temperatureC >= 85 ? C.red : c.temperatureC >= 70 ? C.yellow : C.green))}
                      {tile("STORAGE (DATA)", `${sys.disk?.usedPercent ?? 0}%`, `${sys.disk?.freeGb ?? 0} GB free of ${sys.disk?.totalGb ?? 0} GB`, pctCol(sys.disk?.usedPercent || 0))}
                    </div>
                    <div style={{ fontSize: 10, color: C.faint, marginTop: 10, letterSpacing: "0.06em" }}>
                      CCPLC backend {sys.version} · model compiler {n?.modelVersion || "—"} · {fmt(n?.completed)} inferences · {fmt(n?.failed)} failed
                    </div>
                  </div>
                </>
              )}

              <div className="cfgCard" style={{ padding: 0, overflow: "hidden" }}>
                <table className="rep" style={{ width: "100%", borderCollapse: "collapse" }}>
                  <thead>
                    <tr>{["DEVICE", "SOURCE", "LIVE FEED", "CAM FPS", "NPU FPS", "LATENCY", "DROPPED", "STATUS"].map((h) => <th key={h}>{h}</th>)}</tr>
                  </thead>
                  <tbody>
                    {belts.map((b) => {
                      const f = liveFeeds[b] || {};
                      const st = backendOnline ? f.state || "idle" : "offline";
                      const col = st === "live" ? C.green : st === "error" || st === "offline" ? C.red : st === "connecting" ? C.yellow : C.faint;
                      const led = deviceConfig[b];
                      return (
                        <React.Fragment key={b}>
                          <tr>
                            <td>CAM-{pad2(b)} · Loading Point {b}</td>
                            <td style={{ color: C.dim, fontSize: 11, maxWidth: 260, overflow: "hidden", textOverflow: "ellipsis", whiteSpace: "nowrap" }} title={f.url}>
                              {f.source === "video" ? `Recorded: ${f.video}` : f.url || "—"}
                            </td>
                            <td><span className="led">{st === "live" ? `${resolutionLabel(f)} ${f.codec || ""}` : "—"}</span></td>
                            <td><span className="led">{st === "live" ? (f.captureFps || 0).toFixed(1) : "—"}</span></td>
                            <td><span className="led">{st === "live" ? (f.inferFps || 0).toFixed(1) : "—"}</span></td>
                            <td><span className="led">{st === "live" ? `${Math.round(f.npuLatencyMs || 0)} ms` : "—"}</span></td>
                            <td><span className="led" style={{ color: f.dropped ? C.yellow : C.faint }}>{fmt(f.dropped || 0)}</span></td>
                            <td style={{ color: col, fontWeight: 700, fontSize: 11 }} title={f.error || ""}>
                              ● {st === "live" ? "ONLINE" : st === "error" ? "LINK DOWN" : st === "offline" ? "BACKEND OFFLINE" : st.toUpperCase()}
                            </td>
                          </tr>
                          <tr>
                            <td>LED-{pad2(b)} · Count Display</td>
                            <td style={{ color: C.dim, fontSize: 11 }}>{led.displayIp ? `${led.displayProto} · ${led.displayIp}:${led.displayPort}` : "—"}</td>
                            <td colSpan={5} style={{ color: C.faint, fontSize: 11 }}>{led.displayIp ? `shows ${led.displayContent} · use PING on the IoT page to check reachability` : ""}</td>
                            <td style={{ color: led.displayIp ? C.dim : C.faint, fontWeight: 700, fontSize: 11 }}>
                              {led.displayIp ? "○ CONFIGURED" : "○ NOT CONFIGURED"}
                            </td>
                          </tr>
                        </React.Fragment>
                      );
                    })}
                  </tbody>
                </table>
              </div>
            </main>
            );
          })()}

          {/* ---------------- [G] SETTINGS WITH DYNAMIC ALARM CONTROLS ---------------- */}
          {view === "settings" && (
            <main style={{ padding: 14, maxWidth: 700, width: "100%", margin: "0 auto", display: "flex", flexDirection: "column", gap: 14 }}>
              <div>
                <div style={{ fontWeight: 700, letterSpacing: "0.14em", fontSize: 15 }}>SETTINGS</div>
                <div style={{ fontSize: 10, color: C.dim, letterSpacing: "0.14em" }}>SYSTEM DEFAULTS · CONTROL ROOM PREFERENCES</div>
              </div>
              <div className="cfgCard" style={{ display: "flex", flexDirection: "column", gap: 12 }}>
                
                <div style={{ fontSize: 11, fontWeight: 700, letterSpacing: "0.16em", color: C.text, borderBottom: `1px solid ${C.line}`, paddingBottom: 8, marginBottom: 4 }}>
                  ALARM & NOTIFICATION CONFIGURATION
                </div>
                
                <div style={{ display: "grid", gridTemplateColumns: "1fr 1fr", gap: 16 }}>
                  <div>
                    <span className="lbl">GLOBAL ALARM STATUS</span>
                    <select className="fld" 
                      value={alarmConfig.enabled ? "Enabled" : "Muted"}
                      onChange={(e) => setAlarmConfig({...alarmConfig, enabled: e.target.value === "Enabled"})}
                    >
                      <option value="Enabled">Enabled (Audible)</option>
                      <option value="Muted">Muted (Silent)</option>
                    </select>
                  </div>

                  <div>
                    <span className="lbl">SIREN TYPE</span>
                    <select className="fld" 
                      value={alarmConfig.type}
                      onChange={(e) => setAlarmConfig({...alarmConfig, type: e.target.value})}
                    >
                      <option value="siren">Industrial Siren (Wailing)</option>
                      <option value="beep">Standard Beep (Square Wave)</option>
                      <option value="high-pitch">High-Pitch Alert (Fast Pulse)</option>
                    </select>
                  </div>

                  <div>
                    <span className="lbl">MAX ALARM DURATION (SECONDS)</span>
                    <input className="fld" type="number" min="1" max="60" 
                      value={alarmConfig.duration}
                      onChange={(e) => setAlarmConfig({...alarmConfig, duration: Number(e.target.value) || 2.5})}
                    />
                  </div>

                  <div>
                    <span className="lbl">DEFAULT WARNING THRESHOLD</span>
                    <input className="fld" type="number" defaultValue={100} />
                  </div>
                </div>

                <div style={{ fontSize: 11, fontWeight: 700, letterSpacing: "0.16em", color: C.text, borderBottom: `1px solid ${C.line}`, paddingBottom: 8, marginTop: 16, marginBottom: 4 }}>
                  SYSTEM PREFERENCES
                </div>

                <div style={{ display: "grid", gridTemplateColumns: "1fr 1fr", gap: 16 }}>
                  <div>
                    <span className="lbl">SHIFT A START</span>
                    <input className="fld" type="time" defaultValue="06:00" />
                  </div>
                  <div>
                    <span className="lbl">REPORT TIMEZONE</span>
                    <select className="fld" defaultValue="Asia/Dhaka (BST)"><option>Asia/Dhaka (BST)</option><option>UTC</option></select>
                  </div>
                </div>

                <button className="hmiBtn" onClick={() => flash("Settings saved")}
                  style={{ background: C.green, color: "#04140B", padding: "10px", fontSize: 12, alignSelf: "flex-start", paddingInline: 24, marginTop: 12 }}>
                  SAVE SETTINGS
                </button>
              </div>
            </main>
          )}

          {/* ================= ACTION BAR (dashboard only) ================= */}
          {view === "dashboard" && (
            <footer style={{
              position: "sticky", bottom: 0, zIndex: 20,
              background: C.panel, borderTop: `1px solid ${C.line}`,
              padding: "12px 18px", display: "flex", gap: 12, alignItems: "center",
              marginTop: "auto",
            }}>
              <span style={{ fontSize: 10, color: C.dim, letterSpacing: "0.16em", marginRight: 4 }}>
                BELT {activeBelt}<br />CONTROLS
              </span>
              <button className="hmiBtn" onClick={startPause}
                style={{
                  padding: "14px 34px", fontSize: 14,
                  background: s.state === "running" ? C.yellow : C.green,
                  color: s.state === "running" ? "#3A2C00" : "#04140B",
                }}>
                {s.state === "running" ? "❚❚ PAUSE" : "▶ COUNT START"}
              </button>
              <button className="hmiBtn" onClick={stop} disabled={s.state === "stopped"}
                style={{ padding: "14px 30px", fontSize: 14, background: C.red, color: "#fff" }}>
                ■ STOP
              </button>
              <button className="hmiBtn" onClick={() => setForceModal(true)} disabled={s.state === "stopped"}
                style={{
                  padding: "14px 22px", fontSize: 12, background: "transparent",
                  border: `2px solid ${C.red}`, color: C.red,
                }}>
                ⛔ FORCE FULLY STOP
              </button>

              <div style={{ flex: 1, display: "flex", justifyContent: "center", alignItems: "center" }}>
                <span style={{ fontSize: 11, color: C.faint, letterSpacing: "0.06em" }}>
                  © {new Date().getFullYear()} All Rights Reserved. SmartData Technologies Ltd.
                </span>
              </div>

              <button className="hmiBtn" onClick={() => setView("reports")}
                style={{ padding: "14px 30px", fontSize: 13, background: "transparent", border: `2px solid ${C.green}`, color: C.green }}>
                🗎 GENERATE REPORT
              </button>
            </footer>
          )}
        </div>
      </div>

      {/* ================= FULLSCREEN CAMERA MODAL ================= */}
      {fullscreenBelt !== null && (
        <div style={{
          position: "fixed", inset: 0, zIndex: 70, background: "rgba(2,4,7,.94)",
          display: "flex", flexDirection: "column", padding: 20, gap: 12,
        }}>
          <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center" }}>
            <div>
              <span style={{ fontWeight: 700, letterSpacing: "0.16em", fontSize: 14 }}>
                CAM-{pad2(fullscreenBelt)} · BELT {fullscreenBelt} — FULL SCREEN
              </span>
              <span style={{ fontSize: 10, color: C.dim, marginLeft: 14, letterSpacing: "0.1em" }}>
                {liveFeeds[fullscreenBelt]?.url || "no source configured"} · ESC TO CLOSE
              </span>
            </div>
            <button className="hmiBtn" onClick={() => setFullscreenBelt(null)} aria-label="Close full screen"
              style={{ background: C.red, color: "#fff", padding: "8px 18px", fontSize: 13 }}>
              ✕ CLOSE
            </button>
          </div>
          <div style={{ flex: 1, display: "grid", placeItems: "center", minHeight: 0 }}>
            <div style={{ width: "min(100%, 160vh)", maxHeight: "100%" }}>
              <CameraTile
                belt={fullscreenBelt}
                feed={liveFeeds[fullscreenBelt]}
                backendOnline={backendOnline}
                theme={theme}
                active
                sessionState={sessions[fullscreenBelt]?.state}
                sessionPcc={sessions[fullscreenBelt]?.pcc || 0}
                sessionOpc={sessions[fullscreenBelt]?.opc || 0}
                small={false}
                fullscreen
                onClick={() => {}}
                onDoubleClick={() => setFullscreenBelt(null)}
              />
            </div>
          </div>
          <div style={{ display: "flex", justifyContent: "center", gap: 30 }}>
            {[
              ["PCC", sessions[fullscreenBelt].pcc, C.pcc],
              ["OPC", sessions[fullscreenBelt].opc, C.opc],
              ["TOTAL", sessions[fullscreenBelt].pcc + sessions[fullscreenBelt].opc, C.text],
              ["REPLACED", sessions[fullscreenBelt].repPcc + sessions[fullscreenBelt].repOpc, C.opc],
            ].map(([n, v, col]) => (
              <div key={n} style={{ textAlign: "center" }}>
                <div style={{ fontSize: 9, color: C.dim, letterSpacing: "0.2em" }}>{n}</div>
                <LedCount value={v} color={col} size={30} />
              </div>
            ))}
          </div>
        </div>
      )}

      {/* ================= FORCE STOP MODAL ================= */}
      {beltModal === "add" && (
        <AddBeltModal flash={flash} onClose={() => setBeltModal(null)}
          nextSlot={Object.keys(deviceConfig).map(Number).sort((a, b) => a - b).find((b) => !deviceConfig[b]?.added)
            ?? Math.max(0, ...Object.keys(deviceConfig).map(Number)) + 1}
          onAdded={(saved) => { onCameraSaved(saved.belt, saved); setActiveBelt(saved.belt); }} />
      )}
      {beltModal?.remove && (
        <RemoveBeltModal belt={beltModal.remove} name={deviceConfig[beltModal.remove]?.name}
          sessionState={sessions[beltModal.remove]?.state} flash={flash} onClose={() => setBeltModal(null)} onRemoved={onBeltRemoved} />
      )}
      {vesselModal && (
        <VesselManager vessels={vessels} reload={loadVessels} current={s} activeBelt={activeBelt}
          canApply={!disabledInputs && belts.includes(activeBelt)} flash={flash} onClose={() => setVesselModal(false)}
          onApply={(v) => patch(activeBelt, { vessel: v.vessel, shipment: v.shipment, destination: v.destination })} />
      )}
      {forceModal && (
        <div style={{
          position: "fixed", inset: 0, background: "rgba(3,6,10,.75)", zIndex: 50,
          display: "grid", placeItems: "center", padding: 20,
        }}>
          <div style={{ background: C.panel, border: `1px solid ${C.red}`, borderRadius: 10, padding: 22, width: 420, maxWidth: "100%" }}>
            <div style={{ fontWeight: 700, letterSpacing: "0.14em", color: C.red, marginBottom: 6 }}>
              ⛔ FORCE FULLY STOP — BELT {activeBelt}
            </div>
            <p style={{ fontSize: 12, color: C.dim, margin: "0 0 12px" }}>
              Counting will stop at <span className="led" style={{ color: C.text }}>{fmt(totalCount)}</span> of {fmt(totalTarget)} target bags.
              A reason is required and will be logged in the vessel record.
            </p>
            <span className="lbl">REASON (WEATHER / VESSEL CONDITION)</span>
            <textarea className="fld" rows={3} value={forceReason}
              placeholder="e.g. Heavy rain at loading point 2 — vessel master requested halt"
              onChange={(e) => setForceReason(e.target.value)} />
            <div style={{ display: "flex", gap: 10, marginTop: 14, justifyContent: "flex-end" }}>
              <button className="hmiBtn" onClick={() => setForceModal(false)}
                style={{ background: C.bg, border: `1px solid ${C.line}`, color: C.dim, padding: "9px 18px", fontSize: 11 }}>
                CANCEL
              </button>
              <button className="hmiBtn" onClick={confirmForceStop} disabled={!forceReason.trim()}
                style={{ background: C.red, color: "#fff", padding: "9px 18px", fontSize: 11 }}>
                CONFIRM FORCE STOP
              </button>
            </div>
          </div>
        </div>
      )}

      {/* toast */}
      {toast && (
        <div role="status" onClick={() => setToast(null)} style={{
          position: "fixed", bottom: 90, left: "50%", transform: "translateX(-50%)", zIndex: 120,
          background: toast.isError ? C.redDeep : C.panelHi, border: `1px solid ${toast.isError ? C.red : C.lineHi}`,
          color: toast.isError ? "#fff" : C.text, padding: "11px 20px", borderRadius: 10, fontSize: 12.5,
          boxShadow: "0 8px 30px rgba(0,0,0,.5)", maxWidth: "80vw", cursor: "pointer",
        }}>
          {toast.isError ? "⚠ " : ""}{toast.msg}
        </div>
      )}
    </div>
  );
}

/* ---------- manual override form ---------- */
function ManualOverride({ onSubmit, disabled, belts }) {
  const [count, setCount] = useState("");
  const [belt, setBelt] = useState(1);
  const [product, setProduct] = useState("PCC");
  const [remark, setRemark] = useState("");
  const [busy, setBusy] = useState(false);
  const valid = Number(count) > 0 && remark.trim().length > 0 && !disabled;

  return (
    <div style={{ background: C.panel, border: `1px solid ${C.yellow}55`, borderRadius: 8, padding: 16 }}>
      <div style={{ fontSize: 11, fontWeight: 700, letterSpacing: "0.16em", color: C.yellow, marginBottom: 4 }}>
        MANUAL OVERRIDE · CAMERA FAILURE LOG
      </div>
      <p style={{ fontSize: 11, color: C.dim, margin: "0 0 12px" }}>
        Use only when a camera or fiber link is down. The count is added to the belt's running or paused session and flagged as manual in all reports. Remark is mandatory.
      </p>
      <div style={{ display: "grid", gridTemplateColumns: "140px 130px 130px 1fr auto", gap: 10, alignItems: "end" }}>
        <div>
          <span className="lbl">MANUAL COUNT</span>
          <input type="number" min="0" className="fld" value={count} placeholder="0"
            onChange={(e) => setCount(e.target.value)} />
        </div>
        <div>
          <span className="lbl">AFFECTED BELT</span>
          <select className="fld" value={belt} onChange={(e) => setBelt(Number(e.target.value))}>
            {belts.map((b) => <option key={b} value={b}>Belt {b}</option>)}
          </select>
        </div>
        <div>
          <span className="lbl">PRODUCT</span>
          <select className="fld" value={product} onChange={(e) => setProduct(e.target.value)}>
            <option>PCC</option><option>OPC</option>
          </select>
        </div>
        <div>
          <span className="lbl">ADD REMARK (REQUIRED)</span>
          <input className="fld" value={remark}
            placeholder="e.g. CAM-04 fiber link down 13:20–14:05, tally by loading-point operator"
            onChange={(e) => setRemark(e.target.value)} />
        </div>
        <button className="hmiBtn" disabled={!valid || busy}
          onClick={async () => {
            setBusy(true);
            const ok = await onSubmit({ belt, product, count: Number(count), remark: remark.trim() });
            setBusy(false);
            if (ok) { setCount(""); setRemark(""); }
          }}
          style={{ background: C.yellow, color: "#3A2C00", padding: "10px 18px", fontSize: 11 }}>
          LOG ENTRY
        </button>
      </div>
    </div>
  );
}