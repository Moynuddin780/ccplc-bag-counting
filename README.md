<p align="center">
  <img src="docs/media/banner.svg" alt="CCPLC — AIoT Bag Counting System" width="100%">
</p>

<p align="center">
<b>Real-time cement-bag counting for any number of conveyor belts.</b><br>
IP cameras are decoded on the edge appliance, every frame runs through <b>YOLOv8 on the DEEPX DX-M1 NPU</b>, and the counts become loading sessions and shift reports.
</p>

<p align="center">
  <img alt="C++ 17" src="https://img.shields.io/badge/C%2B%2B-17-00599C?style=flat-square&logo=cplusplus&logoColor=white">
  <img alt="React 19" src="https://img.shields.io/badge/React-19-20232A?style=flat-square&logo=react&logoColor=white">
  <img alt="Docker ready" src="https://img.shields.io/badge/Docker-ready-2496ED?style=flat-square&logo=docker&logoColor=white">
  <img alt="NPU DEEPX DX-M1" src="https://img.shields.io/badge/NPU-DEEPX%20DX--M1-0A7E6C?style=flat-square">
  <img alt="NPU capacity 197 fps" src="https://img.shields.io/badge/NPU%20capacity-197%20fps-F59E0B?style=flat-square">
  <img alt="dropped frames 0" src="https://img.shields.io/badge/dropped%20frames-0-2EA44F?style=flat-square">
</p>

<p align="center">
  <img src="docs/media/demo.gif" alt="CCPLC control-room dashboard counting bags on several conveyor belts" width="760">
</p>

<p align="center">
  <a href="docs/media/demo.mp4"><b>▶ Full demo video</b></a> &nbsp;·&nbsp; <a href="#screenshots">Screenshots</a> &nbsp;·&nbsp; <a href="#architecture">Architecture</a> &nbsp;·&nbsp; <a href="#quick-start">Quick start</a> &nbsp;·&nbsp; <a href="#documentation">Documentation</a>
</p>

---

## ✨ Highlights

| Highlight | Details |
|---|---|
| ⚡ **197 fps NPU capacity** | YOLOv8s on all three DX-M1 cores; four live cameras at 20–25 fps each run with 0 dropped frames |
| 🧊 **3-D counting zone** | the operator draws a box standing on the belt; a bag is counted once when its centre moves into it — bags riding above the surface are not missed |
| 🎞 **GPU video decoding** | GStreamer + VA-API on the Intel iGPU: 59 % → 40 % CPU for a 3200×1800 HEVC camera plus a recording, and identical counts to CPU decoding (109 / 109) |
| 📊 **Loading sessions and reports** | vessel, shipment, PCC / OPC targets, warning threshold and siren; shift reports (A / B / C) with CSV export and PDF print |
| 🖥 **React control room** | one WebSocket carries every live preview; dark / light theme; camera setup (stream, resolution) from the browser over ISAPI / ONVIF |
| 💡 **Plant-ready backend** | counting continues with no browser open, sessions resume after a restart, LED boards poll a plain-text count endpoint, RTSP over TCP with automatic reconnect |

<a id="screenshots"></a>

## 🖼 Screenshots

<table>
  <tr>
    <td width="50%"><img src="docs/media/screenshots/01-camera-grid.jpg" alt="Live camera grid with counting zones"><br><sub><b>Control room</b> — live feeds of every belt with the 3-D counting zones drawn on them</sub></td>
    <td width="50%"><img src="docs/media/screenshots/02-live-counting.jpg" alt="Live PCC and OPC counts with session controls"><br><sub><b>Live counting</b> — PCC / OPC counts, shipment setup, session controls and edge-health gauges</sub></td>
  </tr>
</table>

<sub>Frames from the demo video (<a href="docs/media/demo.mp4">docs/media/demo.mp4</a> — open it for the full run).</sub>

<a id="architecture"></a>

## 🏗 Architecture at a glance

```mermaid
flowchart LR
  CAM["IP cameras / recordings<br/>RTSP over TCP"] --> CAP["capture per belt<br/>GStreamer · VA-API decode"]
  CAP --> NPU["YOLOv8s · DX-M1 NPU<br/>~197 fps · async"]
  NPU --> CNT["tracker + 3-D zone<br/>count once on entry"]
  CNT --> SES["loading sessions<br/>PCC / OPC · shift reports"]
  SES --> API["C++17 backend<br/>REST + WebSocket"]
  API --> OUT["React dashboard<br/>LED count boards"]
```

## 🧰 Tech stack

| Layer | Technology |
|---|---|
| **Backend** | C++17 · DEEPX DXRT (async inference) · GStreamer + VA-API · OpenCV · cpp-httplib · nlohmann/json |
| **Model** | YOLOv8s, classes `OpcBag` / `PccBag`, compiled with DX-COM to `.dxnn` |
| **Dashboard** | React 19 · Vite · WebSocket live previews · nginx gateway |
| **Deployment** | multi-stage Docker build that runs the unit tests · Compose with healthchecks and log rotation · or a systemd unit |
| **Quality** | C++ unit tests for the decoder, tracker / zone and sessions — run on any machine, no NPU needed |

<a id="quick-start"></a>

## 🚀 Quick start

```bash
cp .env.example .env                # port, uid/gid, data directory
./scripts/stage-dxrt-sdk.sh         # copy the host DX-RT runtime into the build
docker compose up -d --build        # dashboard → http://<appliance-ip>/
```

Development with hot reload: `./scripts/dev.sh` (or `make dev`). More in the documentation below.

<a id="documentation"></a>

## 📚 Documentation

## 📁 Repository layout

```
CCPLC/
├── backend/                 C++17 service: NPU inference, camera pipelines, counting, sessions, REST API
│   ├── src/                 detector · camera_source · zone_counter · session_manager · http_server · …
│   ├── tests/               unit tests (decoder, tracker/zone, sessions) — run on any machine
│   ├── config/ccplc.json    all tunables (model, pipeline, server)
│   ├── models/              *.dxnn models (yolov8s_ccplc.dxnn)
│   ├── data/                runtime state: cameras.json, sessions.json, history.jsonl, videos/
│   ├── third_party/         cpp-httplib, nlohmann/json (+ dxrt-sdk/ when staged for Docker)
│   └── Dockerfile
├── frontend/                React 19 + Vite dashboard
│   ├── src/                 App.jsx · components/CameraTile, ZoneEditor · api.js · theme.js
│   ├── nginx/               production gateway config (static files + /api reverse proxy)
│   └── Dockerfile
├── deploy/ccplc.service     systemd unit for a native (non-Docker) install
├── scripts/                 dev.sh · stage-dxrt-sdk.sh · install-service.sh
├── docker-compose.yml
├── .env.example
└── Makefile                 `make help`
```

---

## 1. How it works

```
 IP camera ──RTSP/TCP──▶ capture thread (per belt)                       ┌──────────────────────────┐
 (substream)              │ GStreamer: rtspsrc / filesrc → decodebin      │  DX-M1 NPU · 3 cores     │
                          │   → Intel iGPU (VA-API) decode, big streams   │  NPU_ALL, 8 async buffers│
                          │   scaled to ≤1280 px on the GPU (else FFmpeg) │                          │
 recorded video ─────────▶│ every frame read, ≤ 30 fps sent to the NPU    │                          │
                          │ rotate / picture-shape correction             │  YOLOv8s  640×640 uint8  │
                          └─ letterbox → RunAsync ───────────────────────▶│  → [1,300,6] boxes       │
                                                                          └────────────┬─────────────┘
                           worker thread (per belt)  ◀── decoded boxes (runtime callback)
                           │ tracker: IoU + centre-distance matching, duplicate-box suppression
                           │ 3-D zone: count once when a bag's centre moves from outside → into the box;
                           │   preview: zone orange while a bag touches it, counted bag green until it
                           │   leaves the box, nothing drawn after the zone
                           │ class = score-weighted majority over the bag's life (OPC / PCC)
                           ├──▶ SessionManager: running session? → PCC / OPC, overflow → "replaced"
                           │       data/sessions.json (atomic, 1 s debounce) · data/history.jsonl (reports)
                           └──▶ annotated JPEG (only while someone watches) → WebSocket /api/live (all belts, one connection)

 Browser ──▶ nginx :80 ──▶ /            dashboard (static)
                       └─▶ /api/*       C++ backend :8000 (REST, MJPEG, uploads)
 LED boards ──poll──▶ /api/display/<belt>   plain-text count
```

The sidebar's **EDGE HEALTH** panel shows live CPU usage / temperature and the usage / temperature
of the three NPU cores. NPU usage comes from the DX-RT service (dxrtd) with the same `GET_USAGE`
request `dxtop` uses, sent from a small child process (`ccplc_server --npu-monitor`) so it never
shares the inference engine's IPC channel.

Key design points

- **Counting lives in the backend.** Sessions keep counting with no browser open; a page reload or a
  backend restart loses nothing (running sessions resume after a restart).
- **NPU fully used, CPU kept low.** One `dxrt::InferenceEngine` bound to `NPU_ALL` is fed through
  `RunAsync` from a pool of 8 input buffers (≈ 197 fps × 30 ms latency). Each camera may have at most
  2 jobs in flight (fair sharing, results stay in order); when the NPU is busy a frame is dropped, never
  queued, so latency never grows. The runtime callback only decodes boxes; tracking, drawing and
  JPEG encoding run on the camera's own worker thread — the same split DX-APP's async runners use.
- **Substreams for live feeds.** Decoding a 2.5K HEVC main stream costs ~5× the CPU of a D1
  substream; the model input is 640×640 either way. Squeezed D1 substreams (704×576 from a 16:9
  sensor) are stretched back to the sensor's shape before inference (`aspect: auto` learns it from
  the main stream), so bags are not distorted.
- **One connection for all live video.** Browsers open at most 6 HTTP connections per server; an MJPEG
  stream per tile used all of them and left saves waiting. The dashboard receives every tile over one
  WebSocket (`/api/live`), so requests are never queued behind video.
- **Saves never wait for cameras.** Restarting a belt's pipeline (new URL, stream, source, enable
  switch) happens on that camera's own control thread; the API answers immediately.
- **RTSP over TCP** (UDP packet loss on plant networks smears frames and breaks detection), automatic
  reconnect with exponential backoff (3 → 6 → 12 → 24 → 48 → 60 s, back to 3 s once frames flow) so a
  camera with few RTSP sessions is not kept full of half-open sessions, credentials masked in every
  log and API response that is not the config itself.

## 2. Requirements

| | |
|---|---|
| Hardware | x86-64 or aarch64 host with a DEEPX DX-M1 (M.2 / PCIe) |
| DEEPX stack | NPU driver + DX-RT ≥ 3.0 installed on the host, `dxrt.service` (dxrtd) running — `dxrt-cli -s` must list the device |
| Model | DX-COM compiled `.dxnn`, compiler ≥ v7, input uint8 NHWC `[1,H,W,3]`, output YOLO end2end `[1,N,6]` or raw `[1,4+classes,anchors]` |
| Native build | `cmake`, `g++` ≥ 11, `libopencv-dev` (core, imgproc, imgcodecs, videoio with FFmpeg); for GPU decoding `pkg-config libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev` (optional) |
| GPU decoding (runtime) | Intel iGPU with `/dev/dri/renderD128`, `intel-media-va-driver`, `gstreamer1.0-plugins-{base,good,bad}` — included in the Docker image; without them the backend decodes on the CPU |
| Dashboard | Node.js ≥ 20.19 (Vite 8) — `nvm install 22` |
| Docker deploy | Docker Engine 24+ with Compose v2 |

## 3. Run it

### Development (hot reload)

```bash
cd CCPLC
./scripts/dev.sh              # or: make dev
# dashboard  http://localhost:5173   (Vite, /api proxied)
# backend    http://localhost:8000
```

Point the dev server at a backend on another machine with `CCPLC_BACKEND_URL=http://10.0.0.5:8000 npm run dev`,
and expose it on the LAN with `CCPLC_DEV_HOST=0.0.0.0`.

Backend only:

```bash
cmake -S backend -B backend/build -DCMAKE_BUILD_TYPE=Release
cmake --build backend/build -j$(nproc)
ctest --test-dir backend/build --output-on-failure      # unit tests (no NPU needed)
./backend/build/ccplc_server --root backend              # --help for options
```

### Production with Docker (recommended)

```bash
cd CCPLC
cp .env.example .env                # port, uid/gid, data directory, log level
./scripts/stage-dxrt-sdk.sh         # copy the host DX-RT runtime into the build (re-run after a DX-RT upgrade)
docker compose up -d --build        # or: make docker-build && make up
docker compose ps                   # both services "healthy"
docker compose logs -f backend
```

Dashboard: `http://<appliance-ip>/` (`CCPLC_HTTP_PORT`, default 80).

What the stack does:

- **backend** — multi-stage build (compiles + runs the unit tests, then a slim Ubuntu 24.04 runtime),
  runs as uid 1000, joins the host IPC/PID namespaces and gets `/dev/dxrt0` so it can use the host's
  `dxrtd` (DEEPX requires dxrtd to run in exactly one place — the host). Config and models are
  mounted read-only, `backend/data` read-write. Health-checked on `/api/health`; SIGTERM shuts down
  cleanly (stop HTTP → stop cameras → drain NPU jobs → save sessions).
- **frontend** — nginx serving the built dashboard and reverse-proxying `/api` (MJPEG unbuffered,
  multi-GB uploads streamed, gzip, long-cached hashed assets, security headers). Starts only after the
  backend is healthy.
- Logs rotate (5 × 20 MB per service); `restart: unless-stopped` brings everything back after a reboot.

Upgrade: `git pull && docker compose up -d --build`. Data in `backend/data` is untouched.

### Production without Docker (systemd)

The backend can also serve the dashboard itself (`--static`), so one binary is the whole app:

```bash
make release                      # backend binary + frontend/dist
sudo make install-service         # /opt/ccplc, data in /var/lib/ccplc, http://<ip>:8080
systemctl status ccplc
journalctl -u ccplc -f
```

Quick check without installing: `./backend/build/ccplc_server --root backend --static frontend/dist`
→ `http://localhost:8000`.

## 4. Operating the system

### Cameras (Camera Configuration page)

Cameras are added and removed here; the dashboard, reports, IoT displays and Device Status show
only the cameras that exist — there is no limit on how many are added.

- **+ Add Camera** (or the dashed *Add camera* card) — a new loading point fed by an IP camera (RTSP).
- **Add Recorded Video** — a new loading point fed by a recording from the library (or upload one in
  the form). Useful for testing a zone or the model on footage before a camera is installed.

The new camera takes the first free slot (CAM-0N / belt N) and starts at once. One card per camera shows
the live picture, status, which stream is used, resolution / fps, NPU rate, the counting geometry and
the bags counted since the pipeline started. On each card: the **switch** enables / disables the
camera (settings are kept), **⚙ Configure** edits it, **🗑** removes the camera and frees its slot.
A camera cannot be removed while its loading session is running or paused — stop the session first.

Add / Configure form:

1. **Name / location** — shown on the cards and in Device Status (name defaults to *Loading Point N*).
   **Source: IP camera | Recorded video**. For a recording, pick it from the library (or *Upload new*);
   its first frame becomes the drawing scene.
2. **Main stream URL** and **Substream URL** — e.g. Dahua `…/cam/realmonitor?channel=1&subtype=0` and
   `…subtype=1`. Leave the substream empty to derive it (Dahua/Imou `subtype=0→1`, `/stream1→/stream2`,
   Hikvision `Channels/101→102`, Uniview `/media/video1→video2`).
3. **Live feed uses: Substream | Main stream** — which URL the pipeline opens. Substream is
   recommended: ~5× less CPU, and the model input is 640×640 either way.
4. **Test both** probes the two URLs in parallel and shows resolution · codec · fps for each. The URL
   the belt is already playing is not opened a second time (many cameras allow only one client per
   substream) — its running stream and current picture are reported instead ("running now").
   The returned picture becomes the drawing scene, so a zone can be drawn before the camera is saved.
5. **Camera stream settings** — read from the camera itself when the form opens (or **Read from
   camera**): vendor / model, and for the stream the live feed uses (follows *Live feed uses*) its
   codec, fps, bitrate and a **Resolution** list with every size the camera offers. Pick one and
   **Save**: the backend sets it on the camera first (the camera restarts that stream for a few
   seconds) and reconnects the belt — no need to log in to the camera's web page.
   Works with Hikvision (ISAPI) and ONVIF cameras (Dahua, Uniview and most others; profile 1 = main,
   profile 2 = sub), using the user / password in the RTSP URL. If the substream URL is the main
   stream's, a button fills in the camera's real substream URL.
6. **Picture shape** (`Auto` stretches squeezed D1 substreams back to the main stream's shape).
7. **Detection confidence** — per-camera score threshold (10–90 %, default 40 %).
8. **Counting: 3-D Zone | Line**
   - *3-D Zone*: a box standing on the belt. Click its **floor** corners on the belt; the shape stays
     open until you click the gold first corner, then the box rises from the floor. Drag **↕** to set
     its height (about one bag tall), drag a **◆ roof corner** to match the camera's perspective, drag a
     **● floor corner** to move it with its post; right-click / double-click a floor corner to delete it.
     A bag is counted once when its centre moves **into** the box (its floor, roof or any wall in the
     picture) — bags ride above the belt surface, so a flat zone drawn on the belt can miss them.
     On the preview each bag shows its box, a short trail and its centre dot (the point that decides the
     count). The zone turns **orange** while a bag touches it (*IN ZONE*), flashes **green** with
     "+1 PCC" / "+1 OPC" at each count, and the counted bag stays boxed in green (*COUNTED PCC*) while it
     goes through the box; once it has left the box it is no longer drawn. Draw it over a stretch of belt
     **downstream of where bags are put on the belt** — bags that first appear inside the box
     (duplicate boxes, bags dropped into it) are ignored. Zones saved before 3-D zones existed stay
     flat until you raise them with ↕.
   - *Line*: drag the two ends across the belt; the arrow shows the direction a bag must travel to be
     counted (**Flip** reverses it). Bags moving against the arrow, or passing beside the line's
     ends, are not counted.
   Changing only counting settings (geometry, mode, confidence) applies live — counts are kept and the
   stream is not reopened. Changing the source, URLs, stream, shape or the enable switch restarts that
   belt's pipeline only.

### Recorded video inference

Either add it as its own camera (**Add Recorded Video** above), or upload a recording (MP4, MKV, AVI,
MOV, TS, WebM — streamed to disk, any size) at the bottom of the page, choose an existing belt and
**RUN ON BELT**. It plays in a loop at its own frame rate through the same NPU → tracker → zone →
session pipeline as a live camera (the belt's zone applies). **STOP · BACK TO RTSP**
returns the belt to its camera.

### Conveyor belts and vessels (dashboard)

- **CONVEYOR BELT · ＋ ADD** adds a belt in the next free slot (name / location optional); connect its
  camera on the Camera Configuration page later. **− REMOVE** removes the selected belt — its camera,
  counting zone and shipment setup — and frees the slot (blocked while its session runs or is paused;
  finished reports are kept). There is no limit on the number of belts; a removed belt's number is
  reused by the next one added.
- **VESSEL NAME · ＋ SAVE** stores the typed vessel, shipment no. and destination in the vessel list
  (updates it if the name is known). **MANAGE** adds, edits and removes saved vessels; **Use** fills the
  selected belt's shipment setup. The list lives in `data/vessels.json`.

### Loading sessions

Shipment setup (vessel, shipment, destination, PCC/OPC targets, warning threshold) is saved to the
backend as you type. `COUNT START` from *stopped* opens a new session (counts reset), from *paused*
resumes it. Bags counted while running fill PCC/OPC until the combined target, then go to
**replaced**. Targets are optional: with no target the session counts open-ended (nothing is
replaced) and the ring shows ∞. Bags are booked **only while a session runs** — when the session is
stopped or paused the cameras still detect, and the tile says *NOT COUNTING*. `STOP` / `FORCE FULLY STOP` (reason required) close the session and write a report
record. The warning banner and siren fire when the remaining bags drop under the threshold.

Manual override (Reports page): adds a counted quantity to a running/paused session, remark required,
flagged as manual everywhere.

### Reports

Filter by date range, shift (A 06–14, B 14–22, C 22–06 — appliance clock), belt; group by session,
vessel, day, belt or shift. **EXPORT CSV** (Excel-friendly UTF-8) comes from the backend; **EXPORT PDF**
prints the report section. Source: `backend/data/history.jsonl` (append-only, one JSON object per line).

### LED count displays

Each board polls `http://<appliance>/api/display/<belt>` and gets plain text formatted by the belt's
CONTENT setting: `T:01234 R:00012` (total + replaced), `01234` (total) or `00500` (remaining).
`?format=json` returns the numbers. **PING** checks TCP reachability of the board's IP:port.

## 5. Configuration — `backend/config/ccplc.json`

| Key | Default | Meaning |
|---|---|---|
| `model.path` | `models/yolov8s_ccplc.dxnn` | model, relative to the backend root |
| `model.class_names` | `["OpcBag","PccBag"]` | class order of the model |
| `model.class_product` | `{"OpcBag":"OPC","PccBag":"PCC"}` | which product each class books into a session |
| `model.conf_threshold` | `0.40` | minimum detection score |
| `model.nms_threshold` | `0.45` | NMS IoU (raw-output models only) |
| `model.output_layout` | `auto` | `auto`, `end2end` or `raw` |
| `model.npu_bound` | `NPU_ALL` | `NPU_ALL`, `NPU_0`…`NPU_2`, `NPU_01`, `NPU_12`, `NPU_02` |
| `model.buffer_count` | `8` | NPU jobs in flight across all cameras |
| `pipeline.belts` | `8` | belt / camera slots created at start; more are opened automatically whenever a belt or camera is added (no upper limit). The practical limit is the hardware: see §7 |
| `pipeline.max_infer_fps` | `30` | per camera; the NPU does ~197 fps for this model, shared fairly between cameras |
| `pipeline.max_inflight_per_camera` | `2` | fairness between cameras |
| `pipeline.rtsp_transport` | `tcp` | `tcp` or `udp` |
| `pipeline.capture` | `auto` | `auto` = GStreamer with GPU (VA-API) decoding when the GPU works (checked at start-up, per stream fallback to FFmpeg), `ffmpeg` = always CPU. Env `CCPLC_CAPTURE` |
| `pipeline.gpu_max_width` | `1280` | GPU decoding: streams wider than this are scaled down on the GPU (the model input is 640 px); smaller streams keep their native pixels |
| `pipeline.hw_decode` | `none` | FFmpeg path only: `any` = FFmpeg hardware decode |
| `pipeline.rtsp_timeout_ms` / `reconnect_delay_ms` | `5000` / `3000` | minimum RTSP open / read timeout; it grows automatically with the camera's network round trip (≈ 8 s + 14 × RTT, max 90 s) |
| `pipeline.stream_max_width` / `jpeg_quality` | `1280` / `75` | dashboard preview only |
| `pipeline.track_ttl_ms` | `1500` | a bag unseen this long is forgotten |
| `pipeline.track_max_distance` | `0.15` | max centre jump between frames (fraction of the frame's long side) |
| `pipeline.min_hits` | `2` | detections needed before a bag can be counted |
| `server.port` / `host` | `8000` / `0.0.0.0` | |
| `server.data_dir` | `data` | |
| `server.static_dir` | `""` | serve the built dashboard from here |
| `server.max_threads` | `128` | each open MJPEG preview holds one thread |
| `server.max_upload_mb` | `4096` | |
| `server.log_level` | `info` | `debug`, `info`, `warn`, `error` |

Environment overrides: `CCPLC_PORT`, `CCPLC_HOST`, `CCPLC_DATA_DIR`, `CCPLC_STATIC_DIR`,
`CCPLC_MODEL_PATH`, `CCPLC_NPU_BOUND`, `CCPLC_LOG_LEVEL`, `CCPLC_HW_DECODE`, `CCPLC_RTSP_TRANSPORT`,
`CCPLC_MAX_INFER_FPS`.

### Replacing the model

Compile the new model with DX-COM, copy it to `backend/models/`, set `model.path`,
`model.class_names` (training order) and `model.class_product`, restart. The backend reads the input
size from the model, checks the compiler/runtime versions (the DX-APP rule) and detects the output
layout; it logs what it found and refuses to start the detector (cameras keep streaming) if the
layout does not match the class list.

## 6. API

All JSON unless noted. Errors: `{"error": "…"}` with a 4xx/5xx status.

| Method | Path | |
|---|---|---|
| GET | `/api/health` | liveness + NPU ready |
| GET | `/api/status` | one poll for the dashboard: per-camera metrics, sessions, NPU throughput, CPU / NPU-core gauges |
| GET | `/api/system` | NPU cores (°C, MHz, mV), throughput, latency, CPU, memory, disk |
| GET | `/api/model` | model + runtime versions, input/output shape, layout |
| GET | `/api/cameras` | every slot (`added: true` = camera exists) |
| POST | `/api/cameras` | add a camera in the first free slot (same body as PUT) → `{belt, camera}`; 409 when all slots are used |
| PUT | `/api/cameras/{belt}` | any of `name, location, enabled, source (rtsp\|video), video, rtsp, substream, stream (sub\|main), aspect, minConfidence, countMode (zone\|line), zone, zoneTop, line {x1,y1,x2,y2}, display*`; 404 if the slot has no camera |
| DELETE | `/api/cameras/{belt}` | remove the camera (409 while its session is running / paused) |
| POST | `/api/belts` | add a conveyor belt without a camera yet `{name?, location?}` → `{belt, …}`; 409 when all slots are used |
| DELETE | `/api/belts/{belt}` | remove a belt: camera, counting geometry and shipment setup (409 while its session is running / paused) |
| GET / POST | `/api/vessels` | saved vessels / add `{vessel, shipment?, destination?}` (409 if the name exists) |
| PUT / DELETE | `/api/vessels/{id}` | edit / remove a saved vessel |
| PUT | `/api/cameras/{belt}/zone` | `{"points": [[x,y], …], "top": [[x,y], …]}` normalised 0..1: 3–8 floor corners and one roof corner per floor corner (`top: []` = flat zone); `points: []` removes |
| POST | `/api/cameras/{belt}/test` | `{"rtsp","substream","frame":true,"frameFrom":"sub"}` → `{"main":{ok,width,height,fps,codec,frame?}, "sub":{…}}` |
| WS | `/api/live` | annotated previews of every belt on one WebSocket: send `{"subscribe":[1,2,5]}`, receive binary frames = 1 byte belt + JPEG |
| GET | `/api/stream/{belt}` | MJPEG annotated preview of one belt (for external viewers / VLC) |
| GET | `/api/snapshot/{belt}` | latest raw frame (JPEG) |
| GET / POST | `/api/videos` | list / upload (`multipart/form-data`, field `file`) |
| GET | `/api/videos/{name}/frame` | first frame of a recording (JPEG) |
| DELETE | `/api/videos/{name}` | delete an unused recording |
| GET | `/api/sessions` | all belts |
| PUT | `/api/sessions/{belt}` | setup fields (not while running) |
| POST | `/api/sessions/{belt}/{start\|pause\|stop\|force-stop\|ack\|manual}` | `force-stop {reason}`, `manual {product,count,remark}` |
| GET | `/api/reports?from&to&shift&belt` | sessions + manual entries + totals |
| GET | `/api/reports.csv?…` | CSV download |
| GET | `/api/display/{belt}` | plain-text count for LED boards |
| POST | `/api/displays/ping` | `{ip,port,proto}` → TCP reachability |
| POST | `/api/cameras/{belt}/device` | `{rtsp?}` → the camera's own stream settings: `{ok, protocol (isapi\|onvif), vendor, model, streams:[{id main\|sub, codec, width, height, fps, bitrateKbps, resolutions:[[w,h]…], uri}]}`; belt 0 + `rtsp` for a camera not saved yet |
| POST | `/api/cameras/{belt}/device/resolution` | `{rtsp?, stream (main\|sub), width, height}` → sets it on the camera (must be one it offers), reconnects the belt, returns the new settings |

## 7. Performance (measured on this appliance)

Intel N-series, 4 cores · DX-M1 M.2 · DX-RT 3.3.2 · `yolov8s_ccplc.dxnn`

| | |
|---|---|
| NPU capacity (`dxbenchmark`, NPU_ALL) | **197 fps**, 15 ms NPU time, 30 ms latency |
| 4 live cameras at full camera fps (20–25 fps each) | 90 inferences/s, ~20 ms latency, 0 dropped frames |
| Backend CPU, 4 cameras on **2.5K main streams** (CPU decoding) | ~220 % (of 400 %) — mostly H.264/H.265 decoding |
| Backend CPU, same 4 cameras on **substreams** (CPU decoding) | ~100 % |
| Decode only, one camera: main stream / substream (CPU) | 53 % / 9 % CPU |
| One 3200×1800 HEVC camera + one recording, backend CPU: CPU decoding → **GPU decoding** | 59 % → **40 %** |
| Counting accuracy, GPU vs CPU decoding (sample video, 2 loops, 108 bags) | 109 / 109 — identical |

Tuning:

- Always use substreams for live feeds — the single biggest CPU saving.
- `max_infer_fps: 15` halves NPU and CPU load; bags on a conveyor are still tracked reliably at 15 fps.
- GPU decoding is on by default (`capture: auto`). The log says `GPU video decoding: on` at start-up and
  `decoding on the GPU` per camera; tiles show `· GPU`. Big streams are scaled on the GPU, so a
  main stream costs little more CPU than a substream — but substreams still use less network.
- Docker: the backend needs `/dev/dri` and the host's `render` group (`CCPLC_RENDER_GID`, default 992 —
  `getent group render`). GStreamer 1.24's `vapostproc` aborts on BGRx output widths that are not a
  multiple of 32, so big streams are scaled to a 32-aligned width (e.g. 1280) — handled in `gst_reader.cpp`.
- `top -H -p $(pgrep ccplc_server)` shows named threads: `cap-b<N>` (capture/decode), `post-b<N>` (tracking/preview).

## 8. Troubleshooting

| Symptom | Check |
|---|---|
| Dashboard: *BACKEND OFFLINE* | `docker compose ps` / `systemctl status ccplc`; `curl localhost:8000/api/health` |
| Saving is slow or never finishes | hard-reload the page (Ctrl+Shift+R) after an upgrade so the browser uses the WebSocket previews; close extra dashboard tabs on the same PC |
| `NPU engine failed` in the log | `dxrt-cli -s` lists the device? `systemctl status dxrt`? Docker: `ipc: host`, `pid: host`, `/dev/dxrt0` present? Re-run `stage-dxrt-sdk.sh` after a DX-RT upgrade |
| `model/runtime version mismatch` | recompile the model with the DX-COM version matching DX-RT |
| Camera *LINK DOWN* | the tile says why: *does not answer* (power, cable, IP), *refuses RTSP connections* (port / RTSP disabled), *answers but the stream did not open* (URL path, user / password, client limit). Retries slow down to once a minute — after fixing the cause, toggle the camera off/on to reconnect immediately |
| *SLOW LINK* / camera keeps going offline although `ping` works | look at the ping **time**: a wired camera answers in < 20 ms. Seconds-long round trips (Wi-Fi bridge, mesh node, overloaded switch / uplink) make an RTSP handshake take 20–50 s; the backend now waits that long, but the network should be fixed. Use the **substream** for such cameras — main streams of 2–3 K pictures need far more bandwidth than the link can carry (frames arrive at 0.5–5 fps, grey / smeared) |
| Smeared / grey frames | keep `rtsp_transport: tcp` |
| Live feed but no counting | the tile says *NO COUNT ZONE* → draw one; *NOT COUNTING* → press ▶ COUNT START (targets are optional); bags must be visible **before** they reach the box |
| TEST fails for a camera that is streaming fine | another client (e.g. a second CCPLC instance or an NVR) holds the camera's only substream session |
| Sidebar NPU usage shows "–" | dxrtd not reachable from the backend (`systemctl status dxrt`; Docker: `ipc`/`pid: host`) |
| Counts too high | zone too close to the frame edge (bags appear inside it) or too small; raise `min_hits` to 3 |
| Bags missed | lower `conf_threshold` (0.30); check Picture shape so bags look like the training images |
| Log: `GPU video decoding unavailable` | `/dev/dri` not passed to the container, wrong `CCPLC_RENDER_GID`, or no Intel VA driver — the backend runs on the CPU meanwhile |
| Camera stream settings: *ONVIF is disabled* / *refused the user name / password* | enable ONVIF on the camera (Hikvision models use ISAPI instead), check the RTSP URL's credentials and the camera's clock |
| Shift letters / report dates look wrong | the appliance timezone: `timedatectl` (`sudo timedatectl set-timezone Asia/Dhaka`) |

## 9. Security notes

- Camera URLs contain passwords; they are stored in `backend/data/cameras.json` (keep it out of git —
  `data/` is ignored) and only returned by `/api/cameras`. Everywhere else they are masked.
- The API has no login of its own: expose port 80 only on the plant network, or put the dashboard
  behind a VPN / authenticating proxy.

---

## 👤 Author

**Moynuddin Al Masum** — AI Engineer (Computer Vision) at SmartData Technologies

[![Portfolio](https://img.shields.io/badge/Portfolio-moynuddin780.github.io-0F6B54?style=flat-square)](https://moynuddin780.github.io)
[![LinkedIn](https://img.shields.io/badge/LinkedIn-Moynuddin%20Al%20Masum-0A66C2?style=flat-square&logo=linkedin&logoColor=white)](https://www.linkedin.com/in/moynuddin-al-masum-683102375)
[![GitHub](https://img.shields.io/badge/GitHub-Moynuddin780-181717?style=flat-square&logo=github&logoColor=white)](https://github.com/Moynuddin780)

## 📄 Licence and third-party notice

No open-source licence is granted yet — **all rights reserved**. Please get in touch before reusing the code.

The DEEPX runtime (DXRT), the DEEPX `dx_app` sample sources and the compiled `.dxnn` models are **not** part of this repository and remain subject to DEEPX's and the model authors' own terms.
