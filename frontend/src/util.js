// Camera slots the backend offers by default (pipeline.belts). The real list comes from /api/cameras.
export const DEFAULT_SLOTS = [1, 2, 3, 4, 5, 6, 7, 8];

export const pad = (n, w = 5) => String(n ?? 0).padStart(w, "0");
export const fmt = (n) => Number(n ?? 0).toLocaleString("en-US");

export const shiftOf = (d) => {
  const h = d.getHours();
  if (h >= 6 && h < 14) return "A";
  if (h >= 14 && h < 22) return "B";
  return "C";
};

export const fmtDate = (iso) => {
  if (!iso) return "—";
  const d = new Date(iso);
  return Number.isNaN(d.getTime()) ? iso : d.toLocaleDateString("en-GB", { day: "2-digit", month: "short", year: "numeric" });
};

export const fmtTime = (iso) => {
  if (!iso) return "—";
  const d = new Date(iso);
  return Number.isNaN(d.getTime()) ? iso : d.toLocaleTimeString("en-GB", { hour: "2-digit", minute: "2-digit" });
};

export const fmtDuration = (sec) => {
  const s = Math.max(0, Math.floor(sec || 0));
  const d = Math.floor(s / 86400), h = Math.floor((s % 86400) / 3600), m = Math.floor((s % 3600) / 60);
  return d ? `${d}d ${h}h` : h ? `${h}h ${m}m` : `${m}m`;
};

export const localDate = (d = new Date()) => {
  const p = (n) => String(n).padStart(2, "0");
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())}`;
};

// "16:9"-style label for a live feed (shows the corrected shape for squeezed substreams).
export const resolutionLabel = (f) => {
  if (!f?.width || !f?.height) return "";
  const shown = f.pixelAspect && f.pixelAspect !== 1 ? ` → ${Math.round(f.width * f.pixelAspect)}×${f.height}` : "";
  return `${f.width}×${f.height}${shown}`;
};

// Round trip to a camera: "2.4 s" / "180 ms". Links ≥ 250 ms are slow (a wired camera answers in < 20 ms).
export const SLOW_LINK_MS = 250;
export const fmtRtt = (ms) => (ms >= 1000 ? `${(ms / 1000).toFixed(1)} s` : `${Math.round(ms)} ms`);

// Two-digit device numbers that keep growing past 99: CAM-01, CAM-12, CAM-123.
export const pad2 = (n) => String(n).padStart(2, "0");
