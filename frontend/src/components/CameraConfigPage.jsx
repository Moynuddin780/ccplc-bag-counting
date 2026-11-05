import { useCallback, useEffect, useMemo, useState } from "react";
import { api } from "../api.js";
import { DISP, MONO } from "../theme.js";
import { DEFAULT_LINE, roofFits } from "./geometry.js";
import { Btn, Card, Chip, Field, Ic, Label, Modal, Segmented, Select, Toggle } from "./kit.jsx";
import ZoneEditor from "./ZoneEditor.jsx";
import { SLOW_LINK_MS, fmtRtt } from "../util.js";

/* ============================================================
   CAMERA CONFIGURATION — one card per camera (VisionX layout).
   + Add Camera / Add Recorded Video open the same form as ⚙ Configure:
     source (IP camera RTSP or a recorded video), streams + TEST, which stream the live pipeline
     uses, picture shape, detection threshold and the counting zone or line.
   ============================================================ */

const hostOf = (url) => {
  const m = /^[a-z]+:\/\/(?:[^@/]*@)?([^/:?]+)/i.exec(url || "");
  return m ? m[1] : "";
};
const prettyVideo = (name) => (name || "").replace(/^(\d{8}-\d{6}|\d+|belt\d+)_/, "");

const stateChip = (feed, cfg, backendOnline) => {
  if (!backendOnline) return <Chip kind="bad" sm>backend offline</Chip>;
  if (cfg?.enabled === false) return <Chip kind="idle" sm>disabled</Chip>;
  const st = feed?.state || "idle";
  if (st === "live") return <Chip kind="ok" sm>● live</Chip>;
  if (st === "connecting") return <Chip kind="warn" sm>connecting</Chip>;
  if (st === "error") return <Chip kind="bad" sm>offline</Chip>;
  return <Chip kind="idle" sm>not configured</Chip>;
};

// Live still of a camera, refreshed every 10 s while the camera is live.
function SnapshotThumb({ belt, live, label }) {
  const [src, setSrc] = useState(null);
  useEffect(() => {
    if (!live) {
      setSrc(null);
      return undefined;
    }
    let alive = true;
    const load = () => {
      const url = `/api/snapshot/${belt}?t=${Date.now()}`;
      const img = new window.Image();
      img.onload = () => alive && setSrc(url);
      img.src = url;
    };
    load();
    const t = setInterval(load, 10000);
    return () => {
      alive = false;
      clearInterval(t);
    };
  }, [belt, live]);
  if (!src) {
    return (
      <div style={{
        aspectRatio: "16/9", display: "grid", placeItems: "center",
        background: "repeating-linear-gradient(45deg,#0a0e14,#0a0e14 8px,#0d121a 8px,#0d121a 16px)",
        color: "#7C8FA3", fontSize: 10.5, letterSpacing: ".14em", fontWeight: 600, borderRadius: "14px 14px 0 0",
      }}>
        {label}
      </div>
    );
  }
  return <img alt={`Belt ${belt}`} src={src} style={{ width: "100%", aspectRatio: "16/9", objectFit: "cover", display: "block", borderRadius: "14px 14px 0 0", background: "#0a0e15" }} />;
}

const loadImage = (url) => new Promise((resolve, reject) => {
  const img = new window.Image();
  img.onload = () => resolve(img);
  img.onerror = reject;
  img.src = url;
});

function TestResult({ title, r, active }) {
  if (r === undefined) return null;
  const box = (ok) => ({
    display: "flex", alignItems: "center", gap: 8, padding: "8px 11px", borderRadius: 9, fontSize: 11.5,
    background: ok ? "rgba(47,191,113,.10)" : "rgba(229,72,77,.10)", border: `1px solid ${ok ? "var(--green)" : "var(--red)"}`,
  });
  if (r === null) return <div style={{ ...box(false), opacity: 0.6, background: "transparent", borderColor: "var(--line)" }}><b>{title}</b> not tested — no URL</div>;
  return (
    <div style={box(r.ok)}>
      <Ic k={r.ok ? "check" : "x"} s={15} c={r.ok ? "var(--green)" : "var(--red)"} />
      <b>{title}</b>
      {r.ok
        ? <span style={{ fontFamily: MONO }}>{r.width}×{r.height} · {r.codec || "—"} · {r.fps || "?"} fps{r.fromPipeline ? " · running now" : ""}</span>
        : <span>{r.error}</span>}
      {r.ok && r.linkRttMs >= SLOW_LINK_MS && <Chip kind="warn" sm title={r.warning}>slow link · {fmtRtt(r.linkRttMs)}</Chip>}
      {active && <span style={{ marginLeft: "auto" }}><Chip kind="info" sm>live feed</Chip></span>}
    </div>
  );
}

const resKey = (w, h) => `${w}x${h}`;
const streamLabel = (id) => (id === "main" ? "main stream" : "substream");
// The camera reports its stream URLs without credentials: borrow them from the URL already typed.
const withCredentials = (uri, from) => {
  const cred = /^rtsps?:\/\/([^@/]+)@/i.exec(from || "")?.[1];
  const clean = uri.replace("??", "?").replace(/&unicast=true/i, "").replace(/&proto=onvif/i, "");
  return cred ? clean.replace(/^(rtsps?:\/\/)/i, `$1${cred}@`) : clean;
};

/* The camera's own stream settings (Hikvision ISAPI / ONVIF): resolution of the stream the live feed
   uses, chosen here instead of in the camera's web page. Applied to the camera when the form is saved. */
function CameraStreamSettings({ device, reading, onRead, stream, wanted, setWanted, f, setSubstream, disabled }) {
  const box = { border: "1px solid var(--line)", borderRadius: 12, padding: 12, background: "var(--panel2)", display: "grid", gap: 10 };
  const head = (
    <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", gap: 8, flexWrap: "wrap" }}>
      <span style={{ display: "flex", alignItems: "center", gap: 8, flexWrap: "wrap" }}>
        <b style={{ fontSize: 12.5 }}>Camera stream settings</b>
        {device?.ok && <Chip kind="info" sm>{[device.vendor, device.model].filter(Boolean).join(" ") || "camera"} · {device.protocol === "isapi" ? "ISAPI" : "ONVIF"}</Chip>}
      </span>
      <Btn sm kind="ghost" icon="refresh" onClick={onRead} disabled={reading || disabled}>{reading ? "Reading…" : "Read from camera"}</Btn>
    </div>
  );
  if (reading && !device) return <div style={box}>{head}<span style={{ fontSize: 11.5, color: "var(--mut)" }}>Reading the camera's stream settings…</span></div>;
  if (!device) {
    return <div style={box}>{head}<span style={{ fontSize: 11.5, color: "var(--mut)" }}>Read the main / substream resolutions from the camera and change them here — no need to log in to the camera.</span></div>;
  }
  if (!device.ok) return <div style={box}>{head}<span style={{ fontSize: 11.5, color: "var(--red)" }}>⚠ {device.error || "the camera did not report its streams"}</span></div>;

  const s = device.streams.find((x) => x.id === stream);
  const other = device.streams.find((x) => x.id !== stream && (x.id === "main" || x.id === "sub"));
  const current = s ? resKey(s.width, s.height) : "";
  const value = wanted[stream] || current;
  const effectiveSub = f.substream || "";
  const subUri = device.streams.find((x) => x.id === "sub")?.uri;
  const subIsMain = stream === "sub" && subUri && f.rtsp && (!effectiveSub || effectiveSub.trim() === f.rtsp.trim());
  return (
    <div style={box}>
      {head}
      {!s ? (
        <span style={{ fontSize: 11.5, color: "var(--gold)" }}>The camera has no {streamLabel(stream)}.</span>
      ) : (
        <div style={{ display: "grid", gridTemplateColumns: "minmax(200px, 1fr) 1.4fr", gap: 12, alignItems: "end" }}>
          {s.resolutions?.length ? (
            <Select label={`Resolution · ${streamLabel(stream)}`} value={value}
              onChange={(v) => setWanted((p) => ({ ...p, [stream]: v === current ? undefined : v }))}
              options={s.resolutions.map(([w, h]) => ({ value: resKey(w, h), label: `${w} × ${h}${resKey(w, h) === current ? "  (current)" : ""}` }))} />
          ) : (
            <div><Label>Resolution · {streamLabel(stream)}</Label><span style={{ fontFamily: MONO, fontSize: 12 }}>{s.width} × {s.height}</span></div>
          )}
          <div style={{ fontSize: 11, color: "var(--mut)", lineHeight: 1.6, paddingBottom: 4 }}>
            <span style={{ fontFamily: MONO, color: "var(--ink)" }}>{s.codec || "—"} · {s.fps || "?"} fps{s.bitrateKbps ? ` · ${s.bitrateKbps} kbps` : ""}</span>
            {other && <><br />{other.id === "main" ? "Main stream" : "Substream"}: <span style={{ fontFamily: MONO }}>{other.width}×{other.height} · {other.codec} · {other.fps} fps</span></>}
          </div>
        </div>
      )}
      {wanted[stream] && wanted[stream] !== current && (
        <span style={{ fontSize: 11, color: "var(--gold)" }}>
          {wanted[stream].replace("x", " × ")} is set on the camera when you save — the camera restarts this stream for a few seconds.
        </span>
      )}
      {subIsMain && (
        <span style={{ display: "flex", alignItems: "center", gap: 8, flexWrap: "wrap", fontSize: 11, color: "var(--gold)" }}>
          ⚠ The substream URL is the main stream's, so the live feed still gets the main stream.
          <Btn sm kind="ghost" onClick={() => setSubstream(withCredentials(subUri, f.rtsp))}>Use the camera's substream URL</Btn>
        </span>
      )}
    </div>
  );
}

/* Add (belt = null) or configure (belt = n) one camera. */
function CameraFormModal({ belt, cfg, feed, presetSource, videos, refreshVideos, backendOnline, onClose, onSaved, flash }) {
  const adding = belt == null;
  const [f, setF] = useState(() => ({
    name: cfg.name || "", location: cfg.location || "",
    source: presetSource || cfg.source || "rtsp", video: cfg.video || "",
    rtsp: cfg.rtsp || "", substream: cfg.substream || "", stream: cfg.stream || "sub",
    aspect: cfg.aspect || "auto", minConfidence: cfg.minConfidence ?? 0.4, countMode: cfg.countMode || "zone",
  }));
  const [zone, setZone] = useState(() => cfg.zone || []);
  const [zoneTop, setZoneTop] = useState(() => (roofFits(cfg.zone, cfg.zoneTop) ? cfg.zoneTop : []));
  const [line, setLine] = useState(() => cfg.line || { ...DEFAULT_LINE });
  const [test, setTest] = useState(null);
  const [testing, setTesting] = useState(false);
  const [testFrame, setTestFrame] = useState(null);   // {url, width, height}
  const [snap, setSnap] = useState(null);
  const [videoFrame, setVideoFrame] = useState(null);
  const [upload, setUpload] = useState(null);         // progress 0..1 while uploading
  const [saving, setSaving] = useState(false);
  const [savingMsg, setSavingMsg] = useState("");
  const [device, setDevice] = useState(null);       // camera's own stream settings (ISAPI / ONVIF)
  const [reading, setReading] = useState(false);
  const [wanted, setWanted] = useState({});         // {main|sub: "WxH"} to set on the camera at save
  const set = (k) => (v) => setF((p) => ({ ...p, [k]: v }));
  const isVideo = f.source === "video";

  const readDevice = useCallback(async () => {
    if (!/^rtsps?:\/\//i.test((f.rtsp || f.substream || "").trim())) return flash("Enter the camera's RTSP URL first", "error");
    setReading(true);
    try {
      setDevice(await api.post(`/api/cameras/${belt || 0}/device`, { rtsp: f.rtsp.trim(), substream: f.substream.trim() }));
    } catch (e) {
      setDevice({ ok: false, error: e.message, streams: [] });
    } finally {
      setReading(false);
    }
  }, [belt, f.rtsp, f.substream, flash]);
  // An existing IP camera: read its stream settings when the form opens.
  useEffect(() => {
    if (!adding && cfg.source !== "video" && (cfg.rtsp || cfg.substream) && backendOnline) readDevice();
  }, []); // eslint-disable-line react-hooks/exhaustive-deps

  // Live picture of an existing camera (only while its source is unchanged).
  const live = !adding && feed?.state === "live" && f.source === cfg.source && (!isVideo || f.video === cfg.video);
  const loadSnap = useCallback(async () => {
    if (!live) return;
    const url = `/api/snapshot/${belt}?t=${Date.now()}`;
    try {
      const img = await loadImage(url);
      setSnap({ url, width: img.naturalWidth, height: img.naturalHeight });
    } catch {
      // camera between frames — keep the previous picture
    }
  }, [belt, live]);
  useEffect(() => {
    loadSnap();
  }, [loadSnap]);

  // A still from the chosen recording.
  useEffect(() => {
    if (!isVideo || !f.video) {
      setVideoFrame(null);
      return;
    }
    const url = `/api/videos/${encodeURIComponent(f.video)}/frame?t=${Date.now()}`;
    loadImage(url)
      .then((img) => setVideoFrame({ url, width: img.naturalWidth, height: img.naturalHeight }))
      .catch(() => setVideoFrame(null));
  }, [isVideo, f.video]);

  const doTest = async () => {
    setTesting(true);
    setTest(null);
    try {
      const frameFrom = f.stream === "main" || !(f.substream || cfg.derivedSubstream) ? "main" : "sub";
      const r = await api.post(`/api/cameras/${belt || 0}/test`, { rtsp: f.rtsp, substream: f.substream, frame: true, frameFrom });
      setTest(r);
      if (!device && (r.main?.ok || r.sub?.ok)) readDevice();
      const src = r[frameFrom]?.ok ? r[frameFrom] : r.main?.ok ? r.main : r.sub?.ok ? r.sub : null;
      if (src?.frame) {
        const url = `data:image/jpeg;base64,${src.frame}`;
        if (src.fromPipeline) {
          const img = await loadImage(url);
          setTestFrame({ url, width: img.naturalWidth, height: img.naturalHeight });
        } else {
          // A squeezed substream is shown at the main stream's shape, like the pipeline does.
          let w = src.width;
          const h = src.height;
          if (src === r.sub && f.aspect === "auto" && r.main?.ok) w = Math.round(h * (r.main.width / r.main.height));
          else if (f.aspect === "16:9") w = Math.round(h * 16 / 9);
          else if (f.aspect === "4:3") w = Math.round(h * 4 / 3);
          setTestFrame({ url, width: w, height: h });
        }
      }
    } catch (e) {
      flash(`Test failed: ${e.message}`, "error");
    } finally {
      setTesting(false);
    }
  };

  const doUpload = async (file) => {
    if (!file) return;
    setUpload(0);
    try {
      const r = await api.upload("/api/videos", file, setUpload);
      await refreshVideos();
      setF((p) => ({ ...p, video: r.name }));
      flash(`Uploaded ${file.name}`, "ok");
    } catch (e) {
      flash(`Upload failed: ${e.message}`, "error");
    } finally {
      setUpload(null);
    }
  };

  // Drawing scene: recording still, fresh TEST frame, or the camera's live picture.
  const scene = isVideo ? (live ? snap : videoFrame) : testFrame || snap;
  const sceneW = scene?.width || (feed?.width ? Math.round(feed.width * (feed.pixelAspect || 1)) : 1920);
  const sceneH = scene?.height || feed?.height || 1080;

  const urlError = (u) => (u && !/^rtsps?:\/\//i.test(u.trim()) ? "must start with rtsp:// (e.g. rtsp://admin:pass@192.168.1.30:554/…)" : "");
  const mainErr = isVideo ? "" : urlError(f.rtsp);
  const subErr = isVideo ? "" : urlError(f.substream);
  const zoneValid = f.countMode !== "zone" || zone.length === 0 || zone.length >= 3;
  const blocker = isVideo && !f.video ? "Choose or upload a recording"
    : !isVideo && !f.rtsp && !f.substream ? "Enter the camera's RTSP URL"
    : mainErr ? "Fix the main stream URL" : subErr ? "Fix the substream URL"
    : !zoneValid ? "A zone needs at least 3 corners (or Reset it)" : "";

  const save = async () => {
    if (blocker) return flash(blocker, "error");
    setSaving(true);
    try {
      // The camera's own stream resolution first: if the camera refuses, nothing is saved.
      if (!isVideo && device?.ok) {
        for (const s of device.streams) {
          const want = wanted[s.id];
          if (!want || want === resKey(s.width, s.height)) continue;
          const [w, h] = want.split("x").map(Number);
          setSavingMsg(`Setting the ${streamLabel(s.id)} to ${w}×${h}…`);
          const after = await api.post(`/api/cameras/${belt || 0}/device/resolution`, { rtsp: f.rtsp.trim(), substream: f.substream.trim(), stream: s.id, width: w, height: h });
          setDevice(after);
          setWanted((p) => ({ ...p, [s.id]: undefined }));
          flash(`Camera ${streamLabel(s.id)} set to ${w}×${h}`, "ok");
        }
      }
      setSavingMsg("");
      const floor = zone.length >= 3 ? zone : [];
      const body = { ...f, minConfidence: Number(f.minConfidence), zone: floor, zoneTop: roofFits(floor, zoneTop) ? zoneTop : [], line };
      if (isVideo) {
        delete body.rtsp;
        delete body.substream;
      } else {
        // Only send URLs that changed, so an old value never blocks saving the rest.
        if (!adding && body.rtsp === (cfg.rtsp || "")) delete body.rtsp;
        if (!adding && body.substream === (cfg.substream || "")) delete body.substream;
        if (!adding) delete body.video;
      }
      const saved = adding ? await api.post("/api/cameras", body) : await api.put(`/api/cameras/${belt}`, body);
      onSaved(saved.belt ?? belt, saved);
      flash(adding ? `${saved.name} added on belt ${saved.belt}` : saved.restarted ? `${saved.name} saved — reconnecting` : `${saved.name} saved — counting updated live`, "ok");
      refreshVideos();
      onClose();
    } catch (e) {
      flash(`Save failed: ${e.message}`, "error");
    } finally {
      setSaving(false);
      setSavingMsg("");
    }
  };

  const geometryState = f.countMode === "line"
    ? <Chip kind="ok" sm>counting line set</Chip>
    : zone.length >= 3
      ? <Chip kind="ok" sm>{roofFits(zone, zoneTop) ? "3-D zone" : "flat zone"} · {zone.length} corners</Chip>
      : <Chip kind="warn" sm>no zone — nothing is counted</Chip>;

  const sceneChip = scene
    ? <Chip kind="ok" sm>{isVideo ? (live ? "live playback" : "recording still") : testFrame ? "test frame" : "live scene"} · {sceneW}×{sceneH}</Chip>
    : <Chip kind="warn" sm>{isVideo ? "choose a recording to see it" : "no picture — press Test both"}</Chip>;

  return (
    <Modal
      title={adding ? (isVideo ? "Add Recorded Video" : "Add Camera") : `Configure · ${f.name || `Loading Point ${belt}`}`}
      sub={adding ? "A new loading point: its source, picture and counting geometry" : `CAM-${String(belt).padStart(2, "0")} · belt ${belt}`}
      onClose={onClose}
      w={860}
      footer={<>
        {(blocker || !backendOnline) && (
          <span style={{ marginRight: "auto", alignSelf: "center", fontSize: 11.5, color: "var(--red)" }}>
            ⚠ {!backendOnline ? "Backend offline — cannot save" : blocker}
          </span>
        )}
        <Btn kind="soft" onClick={onClose}>Cancel</Btn>
        <Btn kind="primary" icon={adding ? "plus" : "check"} onClick={save} disabled={saving || !backendOnline || !!blocker}>
          {saving ? savingMsg || "Saving…" : adding ? (isVideo ? "Add Recorded Video" : "Add Camera") : "Save Configuration"}
        </Btn>
      </>}
    >
      <div style={{ display: "grid", gap: 18 }}>
        <section style={{ display: "grid", gridTemplateColumns: "1fr 1fr auto", gap: 12, alignItems: "end" }}>
          <Field label="Camera name" value={f.name} onChange={set("name")} placeholder={adding ? "Loading Point (auto)" : `Loading Point ${belt}`} />
          <Field label="Location" value={f.location} onChange={set("location")} placeholder="Jetty 2 · conveyor head" />
          <label style={{ display: "block" }}>
            <Label>Source</Label>
            <Segmented value={f.source} onChange={set("source")} options={[
              { value: "rtsp", label: "IP camera", icon: "cam" },
              { value: "video", label: "Recorded video", icon: "video" },
            ]} />
          </label>
        </section>

        {isVideo ? (
          <section style={{ display: "grid", gap: 10 }}>
            <span style={{ fontFamily: DISP, fontWeight: 700, fontSize: 14 }}>Recording</span>
            <div style={{ display: "grid", gridTemplateColumns: "1fr auto", gap: 10, alignItems: "end" }}>
              <Select label="Recorded video" value={f.video} onChange={set("video")} options={[
                { value: "", label: videos.length ? "— choose a recording —" : "— no recordings yet: upload one —" },
                ...videos.map((v) => ({ value: v.name, label: `${prettyVideo(v.name)} · ${(v.bytes / 1048576).toFixed(1)} MB${v.belts?.length ? ` · on belt ${v.belts.join(", ")}` : ""}` })),
              ]} />
              <label className="kbtn" style={{
                display: "inline-flex", alignItems: "center", gap: 7, padding: "9px 15px", borderRadius: 10, fontSize: 12.5, fontWeight: 600,
                background: "var(--panelHi)", border: "1px solid var(--line)", color: "var(--ink)", cursor: upload != null ? "progress" : "pointer",
              }}>
                <Ic k="video" s={15} /> {upload != null ? `Uploading ${Math.round(upload * 100)}%` : "Upload new"}
                <input type="file" accept="video/*,.mkv,.ts,.h264,.h265" disabled={upload != null} style={{ display: "none" }}
                  onChange={(e) => {
                    const file = e.target.files?.[0];
                    e.target.value = "";
                    doUpload(file);
                  }} />
              </label>
            </div>
            <div style={{ fontSize: 10.5, color: "var(--dim)" }}>
              The recording plays in a loop at its own speed through the same NPU → counting pipeline as a live camera.
            </div>
          </section>
        ) : (
          <section style={{ display: "grid", gap: 10 }}>
            <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between", gap: 10, flexWrap: "wrap" }}>
              <span style={{ fontFamily: DISP, fontWeight: 700, fontSize: 14 }}>Streams</span>
              <div style={{ display: "flex", alignItems: "center", gap: 10 }}>
                <span style={{ fontSize: 11, color: "var(--mut)" }}>Live feed uses</span>
                <Segmented sm value={f.stream} onChange={set("stream")} options={[
                  { value: "sub", label: "Substream", title: "Low resolution — about 5× less CPU. Recommended." },
                  { value: "main", label: "Main stream", title: "Full resolution — much more CPU for decoding." },
                ]} />
              </div>
            </div>
            <div style={{ display: "grid", gridTemplateColumns: "1fr 1fr auto", gap: 10, alignItems: "end" }}>
              <Field label="Main stream URL" value={f.rtsp} onChange={set("rtsp")} mono error={mainErr}
                placeholder="rtsp://user:pass@192.168.1.30:554/…subtype=0" />
              <Field label="Substream URL" value={f.substream} onChange={set("substream")} mono error={subErr}
                placeholder={cfg.derivedSubstream ? "auto: derived from the main stream" : "rtsp://…/…subtype=1"} />
              <Btn kind="ghost" icon="wifi" onClick={doTest} disabled={testing || !backendOnline || (!f.rtsp && !f.substream) || !!mainErr || !!subErr}>
                {testing ? "Testing…" : "Test both"}
              </Btn>
            </div>
            {!f.substream && cfg.derivedSubstream && (
              <div style={{ fontSize: 10.5, color: "var(--dim)", fontFamily: MONO }}>auto substream: {cfg.derivedSubstream}</div>
            )}
            <CameraStreamSettings device={device} reading={reading} onRead={readDevice} stream={f.stream} wanted={wanted}
              setWanted={setWanted} f={f} setSubstream={set("substream")} disabled={!backendOnline || (!f.rtsp && !f.substream)} />
            {test && (
              <div style={{ display: "grid", gap: 6 }}>
                <TestResult title="Main" r={test.main} active={f.stream === "main"} />
                <TestResult title={test.derived ? "Sub (auto)" : "Sub"} r={test.sub} active={f.stream === "sub"} />
                {test.main?.ok && test.sub?.ok && test.main.width * test.main.height > 1.5 * test.sub.width * test.sub.height && f.stream === "main" && (
                  <div style={{ fontSize: 11, color: "var(--gold)" }}>⚠ The main stream has {(test.main.width * test.main.height / (test.sub.width * test.sub.height)).toFixed(1)}× the pixels of the substream — expect much higher CPU load.</div>
                )}
              </div>
            )}
          </section>
        )}

        <section style={{ display: "grid", gridTemplateColumns: isVideo ? "1fr" : "1fr 1.4fr", gap: 10, alignItems: "end" }}>
          {!isVideo && (
            <Select label="Picture shape" value={f.aspect} onChange={set("aspect")} options={[
              { value: "auto", label: "Auto (match main stream)" }, { value: "native", label: "Native pixels" },
              { value: "16:9", label: "16:9" }, { value: "4:3", label: "4:3" },
            ]} />
          )}
          <label style={{ display: "block" }}>
            <Label>Detection confidence · {Math.round(f.minConfidence * 100)}%</Label>
            <input type="range" min="0.1" max="0.9" step="0.05" value={f.minConfidence}
              onChange={(e) => set("minConfidence")(Number(e.target.value))} style={{ width: "100%", accentColor: "var(--acc)" }} />
          </label>
        </section>

        <section style={{ display: "grid", gap: 10 }}>
          <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between", gap: 10, flexWrap: "wrap" }}>
            <div style={{ display: "flex", alignItems: "center", gap: 10 }}>
              <span style={{ fontFamily: DISP, fontWeight: 700, fontSize: 14 }}>Counting</span>
              {geometryState}
            </div>
            <Segmented sm value={f.countMode} onChange={set("countMode")} options={[
              { value: "zone", label: "3-D Zone", icon: "perim", title: "Count a bag once when it moves into the 3-D box" },
              { value: "line", label: "Line", icon: "trip", title: "Count a bag once when it crosses the line in the arrow's direction" },
            ]} />
          </div>
          <div style={{ display: "flex", alignItems: "center", gap: 8, fontSize: 11 }}>
            {sceneChip}
            {live && !isVideo && <button className="kicon" onClick={() => { setTestFrame(null); loadSnap(); }} title="Use the live picture"><Ic k="refresh" s={14} c="var(--mut)" /></button>}
          </div>
          {f.countMode === "line"
            ? <ZoneEditor tool="line" value={line} onChange={setLine} bg={scene?.url} vw={sceneW} vh={sceneH} maxW={820} />
            : <ZoneEditor tool="polygon" value={zone} top={zoneTop} bg={scene?.url} vw={sceneW} vh={sceneH} maxW={820}
                onChange={(floor, roof) => { setZone(floor); setZoneTop(roof || []); }} />}
          <div style={{ fontSize: 10.5, color: "var(--dim)", lineHeight: 1.6 }}>
            {f.countMode === "line"
              ? "Place the line across the belt in the middle of the view. Bags moving against the arrow are ignored (e.g. a bag pulled back)."
              : "Draw the box over a stretch of belt in the middle of the view, tall enough to hold a bag: bags must be visible before they reach it. A bag is counted once as it moves into the box; from then on it is no longer boxed. Boxes that first appear inside the zone are ignored."}
          </div>
        </section>
      </div>
    </Modal>
  );
}

export default function CameraConfigPage({ deviceConfig, belts, liveFeeds, backendOnline, videos, refreshVideos, onSaved, onRemoved, flash }) {
  const [modal, setModal] = useState(null);  // {add: "rtsp" | "video"} | {edit: belt} | {remove: belt}
  const [busy, setBusy] = useState(false);
  const counts = useMemo(() => ({
    live: belts.filter((b) => liveFeeds[b]?.state === "live").length,
    down: belts.filter((b) => liveFeeds[b]?.state === "error").length,
  }), [belts, liveFeeds]);

  const patch = async (b, body, msg) => {
    setBusy(true);
    try {
      const saved = await api.put(`/api/cameras/${b}`, body);
      onSaved(b, saved);
      if (msg) flash(msg, "ok");
    } catch (e) {
      flash(`Belt ${b}: ${e.message}`, "error");
    } finally {
      setBusy(false);
    }
  };

  const remove = async (b) => {
    setBusy(true);
    try {
      await api.del(`/api/cameras/${b}`);
      onRemoved(b);
      flash(`${deviceConfig[b]?.name || `Belt ${b}`} removed`, "ok");
      refreshVideos();
      setModal(null);
    } catch (e) {
      flash(`Remove failed: ${e.message}`, "error");
    } finally {
      setBusy(false);
    }
  };

  const addButtons = (
    <>
      <Btn kind="ghost" icon="video" disabled={!backendOnline} onClick={() => setModal({ add: "video" })}
        title="Count bags in a recorded video">Add Recorded Video</Btn>
      <Btn kind="primary" icon="plus" disabled={!backendOnline} onClick={() => setModal({ add: "rtsp" })}
        title="Add an IP camera (RTSP)">Add Camera</Btn>
    </>
  );

  return (
    <div style={{ display: "flex", flexDirection: "column", gap: 14 }}>
      <div style={{ display: "flex", justifyContent: "space-between", alignItems: "flex-end", gap: 12, flexWrap: "wrap" }}>
        <div>
          <div style={{ fontFamily: DISP, fontWeight: 700, fontSize: 18 }}>Camera Configuration</div>
          <div style={{ fontSize: 12, color: "var(--mut)", marginTop: 2 }}>
            {belts.length} camera{belts.length === 1 ? "" : "s"} · IP camera or recorded video · counting zone or line · DX-M1 NPU inference
          </div>
        </div>
        <div style={{ display: "flex", gap: 8, alignItems: "center", flexWrap: "wrap" }}>
          <Chip kind="ok">{counts.live} live</Chip>
          {counts.down > 0 && <Chip kind="bad">{counts.down} offline</Chip>}
          {addButtons}
        </div>
      </div>

      <div style={{ display: "grid", gridTemplateColumns: "repeat(auto-fill,minmax(300px,1fr))", gap: 12 }}>
        {belts.map((b) => {
          const cfg = deviceConfig[b] || {};
          const feed = liveFeeds[b];
          const live = backendOnline && feed?.state === "live";
          const isVideo = cfg.source === "video";
          const geometry = cfg.countMode === "line"
            ? (cfg.line ? <Chip kind="ok" sm><Ic k="trip" s={11} /> line</Chip> : <Chip kind="warn" sm>no line</Chip>)
            : (cfg.zone?.length >= 3
              ? <Chip kind="ok" sm><Ic k="perim" s={11} /> {roofFits(cfg.zone, cfg.zoneTop) ? "3-D zone" : "flat zone"} · {cfg.zone.length}</Chip>
              : <Chip kind="warn" sm>no zone</Chip>);
          const streamChip = isVideo
            ? <Chip kind="opc" sm>recorded video</Chip>
            : <Chip kind="info" sm>{(feed?.streamUsed || cfg.stream || "sub") === "main" ? "main stream" : "substream"}</Chip>;
          return (
            <Card key={b} pad={0} className="kcard" style={{ opacity: cfg.enabled === false ? 0.7 : 1 }}>
              <div style={{ position: "relative" }}>
                <SnapshotThumb belt={b} live={live}
                  label={!backendOnline ? "BACKEND OFFLINE" : cfg.enabled === false ? "DISABLED" : feed?.state === "error" ? "CAMERA OFFLINE" : "CONNECTING…"} />
                <div style={{ position: "absolute", left: 8, top: 8, background: "rgba(5,8,12,.72)", borderRadius: 7, padding: 2 }}>{stateChip(feed, cfg, backendOnline)}</div>
                <div style={{ position: "absolute", right: 8, top: 8, background: "rgba(5,8,12,.72)", borderRadius: 7, padding: 2 }}>{streamChip}</div>
              </div>
              <div style={{ padding: 14, display: "grid", gap: 10 }}>
                <div style={{ display: "flex", justifyContent: "space-between", alignItems: "flex-start", gap: 8 }}>
                  <div style={{ minWidth: 0 }}>
                    <div style={{ fontWeight: 600, fontSize: 13.5, whiteSpace: "nowrap", overflow: "hidden", textOverflow: "ellipsis" }}>
                      {cfg.name || `Loading Point ${b}`}
                    </div>
                    <div style={{ fontSize: 10, color: "var(--mut)", fontFamily: MONO, marginTop: 2, whiteSpace: "nowrap", overflow: "hidden", textOverflow: "ellipsis" }}>
                      CAM-{String(b).padStart(2, "0")} · {cfg.location || (isVideo ? prettyVideo(cfg.video) : hostOf(cfg.rtsp || cfg.substream)) || "no address"}
                    </div>
                  </div>
                  <div style={{ display: "flex", gap: 2, alignItems: "center" }}>
                    <Toggle on={cfg.enabled !== false} title={cfg.enabled === false ? "Enable this camera" : "Disable this camera (keeps its settings)"}
                      onChange={(on) => patch(b, { enabled: on }, on ? `Belt ${b} enabled` : `Belt ${b} disabled`)} />
                    <button className="kicon" disabled={!backendOnline} onClick={() => setModal({ edit: b })} title="Configure source, picture and counting"><Ic k="settings" s={16} c="var(--mut)" /></button>
                    <button className="kicon" disabled={!backendOnline} onClick={() => setModal({ remove: b })} title="Remove this camera"><Ic k="trash" s={16} c="var(--red)" /></button>
                  </div>
                </div>
                <div style={{ display: "flex", justifyContent: "space-between", fontSize: 10.5, color: "var(--dim)", fontFamily: MONO, gap: 8 }}>
                  <span title={feed?.decoder === "gpu" ? "Decoded on the GPU (GStreamer + VA-API)" : "Decoded on the CPU (FFmpeg)"}>
                    {live ? `${feed.width}×${feed.height}${feed.pixelAspect && feed.pixelAspect !== 1 ? " ↔" : ""} · ${(feed.captureFps || 0).toFixed(0)} fps · ${feed.codec || ""}${feed.decoder === "gpu" ? " · GPU" : ""}` : "—"}
                  </span>
                  <span>{live ? `NPU ${(feed.inferFps || 0).toFixed(0)} fps · ${Math.round(feed.npuLatencyMs || 0)} ms` : ""}</span>
                </div>
                <div style={{ display: "flex", gap: 5, flexWrap: "wrap", alignItems: "center" }}>
                  {geometry}
                  <Chip kind="idle" sm>conf ≥ {Math.round((cfg.minConfidence ?? 0.4) * 100)}%</Chip>
                  {!isVideo && feed?.linkRttMs >= SLOW_LINK_MS && <Chip kind="warn" sm>slow link · {fmtRtt(feed.linkRttMs)}</Chip>}
                  {live && <span style={{ marginLeft: "auto", fontSize: 10.5, fontFamily: MONO, color: "var(--mut)" }}>
                    OPC {feed.counts?.OpcBag || 0} · PCC {feed.counts?.PccBag || 0}
                  </span>}
                </div>
                {feed?.error && (feed.state === "error" || feed.state === "connecting" || feed.state === "live") && cfg.enabled !== false && (
                  <div style={{ fontSize: 10.5, color: feed.state === "error" ? "var(--red)" : "var(--gold)" }}>{feed.error}</div>
                )}
              </div>
            </Card>
          );
        })}

        <button onClick={() => setModal({ add: "rtsp" })} disabled={!backendOnline} className="kcard" style={{
          minHeight: 230, borderRadius: 14, border: "1.5px dashed var(--lineHi)", background: "transparent", color: "var(--mut)",
          display: "flex", flexDirection: "column", alignItems: "center", justifyContent: "center", gap: 10, cursor: backendOnline ? "pointer" : "not-allowed",
        }}>
          <span style={{ width: 44, height: 44, borderRadius: "50%", display: "grid", placeItems: "center", background: "var(--panelHi)", border: "1px solid var(--line)" }}>
            <Ic k="plus" s={22} c="var(--acc)" />
          </span>
          <span style={{ fontWeight: 600, fontSize: 13, color: "var(--ink)" }}>Add camera</span>
          <span style={{ fontSize: 11 }}>IP camera or recorded video · no limit</span>
        </button>
      </div>

      {modal?.add && (
        <CameraFormModal belt={null} cfg={{}} feed={null} presetSource={modal.add} videos={videos} refreshVideos={refreshVideos}
          backendOnline={backendOnline} onClose={() => setModal(null)} onSaved={onSaved} flash={flash} />
      )}
      {modal?.edit && (
        <CameraFormModal belt={modal.edit} cfg={deviceConfig[modal.edit] || {}} feed={liveFeeds[modal.edit]} videos={videos}
          refreshVideos={refreshVideos} backendOnline={backendOnline} onClose={() => setModal(null)} onSaved={onSaved} flash={flash} />
      )}
      {modal?.remove && (
        <Modal title="Remove camera?" sub={`Belt ${modal.remove} · ${deviceConfig[modal.remove]?.name || `Loading Point ${modal.remove}`}`} onClose={() => setModal(null)} w={460}
          footer={<>
            <Btn kind="soft" onClick={() => setModal(null)}>Cancel</Btn>
            <Btn kind="danger" icon="trash" disabled={busy} onClick={() => remove(modal.remove)}>{busy ? "Removing…" : "Remove camera"}</Btn>
          </>}>
          <div style={{ fontSize: 12.5, color: "var(--mut)", lineHeight: 1.6 }}>
            The camera, its stream URLs and its counting zone / line are removed and its pipeline stops. Its conveyor belt leaves the dashboard and its shipment setup is cleared.
            Reports and the history of finished sessions are kept. A belt with a running or paused loading
            session cannot be removed — stop the session first.
          </div>
        </Modal>
      )}
    </div>
  );
}
