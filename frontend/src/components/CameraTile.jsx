import React from "react";
import { useLiveFrame } from "../live.js";
import { C, MONO, VIDEO } from "../theme.js";
import { SLOW_LINK_MS, fmtRtt, pad2, resolutionLabel } from "../util.js";

/* ============================================================
   CAMERA TILE — live feed from the backend (detections + 3-D counting zone drawn
   server-side) with stream / NPU metrics overlaid.
   feed = /api/status cameras[belt]; session* = the belt's loading session (counts are booked only
   while it runs).
   ============================================================ */
const fps = (v) => (v ? v.toFixed(1) : "0.0");

const CameraTile = React.memo(function CameraTile({
  belt, feed, backendOnline, active, sessionState, sessionPcc, sessionOpc, small, fullscreen, onClick, onDoubleClick,
}) {
  const state = !backendOnline ? "offline" : feed?.state || "idle";
  const live = state === "live";
  const hasZone = feed?.countMode === "line" ? !!feed?.line : (feed?.zone?.length || 0) >= 3;
  const isVideo = feed?.source === "video";

  // Frames arrive over the shared /api/live WebSocket (one connection for every tile).
  const frame = useLiveFrame(belt, live);

  const pill = (text, color) => (
    <span style={{
      fontSize: small ? 8 : 9, letterSpacing: "0.12em", fontWeight: 700, color,
      background: VIDEO.scrim, padding: small ? "2px 6px" : "3px 8px", borderRadius: 3, whiteSpace: "nowrap",
    }}>
      {text}
    </span>
  );

  let status;
  if (state === "offline") status = pill("● BACKEND OFFLINE", C.red);
  else if (state === "error") status = pill("● LINK DOWN", C.red);
  else if (state === "connecting") status = pill("● CONNECTING", C.yellow);
  else if (state === "idle") status = pill("● NO SOURCE", VIDEO.dim);
  else if (!hasZone) status = pill("● LIVE · NO COUNT ZONE", C.yellow);
  else if (sessionState === "running") status = pill(`● COUNTING · PCC ${sessionPcc} · OPC ${sessionOpc}`, C.green);
  else if (sessionState === "paused") status = pill("● PAUSED · NOT COUNTING", C.yellow);
  else status = pill(small ? "● LIVE · NOT COUNTING" : "● LIVE · NOT COUNTING — PRESS COUNT START", C.yellow);

  const message = (title, detail, color) => (
    <div style={{
      position: "absolute", inset: 0, display: "flex", flexDirection: "column",
      alignItems: "center", justifyContent: "center", gap: 6, padding: 12, textAlign: "center",
      background: state === "error" ? "repeating-linear-gradient(45deg,#0A0D12,#0A0D12 8px,#0D1117 8px,#0D1117 16px)" : "#05080C",
    }}>
      <span style={{ color, fontSize: small ? 10 : 12, letterSpacing: "0.2em", fontWeight: 700 }}>{title}</span>
      {detail && <span style={{ color: VIDEO.dim, fontSize: small ? 8 : 10, letterSpacing: "0.08em", maxWidth: "90%" }}>{detail}</span>}
    </div>
  );

  return (
    <div
      onClick={onClick}
      onDoubleClick={onDoubleClick}
      title="Double-click for full screen"
      style={{
        position: "relative", background: "#05080C", borderRadius: 6, overflow: "hidden", cursor: "pointer",
        border: `1px solid ${active ? C.pcc : C.line}`, boxShadow: active ? `0 0 0 1px ${C.pcc}55` : "none",
        aspectRatio: "16/9", width: "100%", height: fullscreen ? "100%" : undefined, userSelect: "none",
      }}
    >
      {live && frame && (
        <img
          src={frame}
          alt={`Belt ${belt} live detection`}
          style={{ position: "absolute", inset: 0, width: "100%", height: "100%", objectFit: "contain" }}
        />
      )}
      {live && !frame && message("LOADING VIDEO…", "", VIDEO.dim)}
      {state === "offline" && message("BACKEND OFFLINE", "START THE CCPLC BACKEND SERVICE", C.red)}
      {state === "idle" && message("NO CAMERA SOURCE", "SET AN RTSP URL OR RUN A RECORDED VIDEO IN CAMERA CONFIGURATION", VIDEO.dim)}
      {state === "connecting" && message("CONNECTING…", (feed?.error || feed?.url || "").toUpperCase(), C.yellow)}
      {state === "error" && message("⚠ CAMERA OFFLINE", (feed?.error || "").toUpperCase(), C.red)}

      {/* header */}
      <div style={{
        position: "absolute", top: 0, left: 0, right: 0, zIndex: 3, display: "flex",
        justifyContent: "space-between", alignItems: "center", gap: 6, padding: small ? "4px 6px" : "6px 8px",
        background: "linear-gradient(180deg,rgba(5,8,12,.85),rgba(5,8,12,0))",
      }}>
        <span style={{ fontSize: small ? 9 : 11, letterSpacing: "0.14em", color: VIDEO.text, fontWeight: 700, whiteSpace: "nowrap" }}>
          CAM-{pad2(belt)} · BELT {belt}{isVideo ? " · RECORDED" : ""}
        </span>
        {status}
      </div>

      {/* stream + NPU metrics */}
      {live && (
        <div style={{
          position: "absolute", left: 0, right: 0, bottom: 0, zIndex: 3, display: "flex",
          justifyContent: "space-between", alignItems: "center", gap: 6, padding: small ? "3px 6px" : "5px 8px",
          background: "linear-gradient(0deg,rgba(5,8,12,.85),rgba(5,8,12,0))",
          fontFamily: MONO, fontSize: small ? 9 : 11, color: VIDEO.text, whiteSpace: "nowrap",
        }}>
          <span title="Live feed resolution (→ corrected picture shape) · codec">
            {resolutionLabel(feed)}{!small && feed?.codec ? ` · ${feed.codec}` : ""}{feed?.decoder === "gpu" ? " · GPU" : ""}
            {feed?.linkRttMs >= SLOW_LINK_MS && (
              <span title={feed.error || "Slow network link to this camera"} style={{ color: C.yellow }}> · ⚠ SLOW LINK {fmtRtt(feed.linkRttMs)}</span>
            )}
          </span>
          <span title="Camera frames decoded per second · NPU inferences per second · NPU latency">
            {small
              ? `${fps(feed?.captureFps)}/${fps(feed?.inferFps)} FPS`
              : `CAM ${fps(feed?.captureFps)} · NPU ${fps(feed?.inferFps)} FPS · ${Math.round(feed?.npuLatencyMs || 0)} ms`}
          </span>
        </div>
      )}
    </div>
  );
});

export default CameraTile;
