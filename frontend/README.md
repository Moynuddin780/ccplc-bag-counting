# CCPLC dashboard (frontend)

React 19 + Vite 8 control-room HMI. Full documentation: [../README.md](../README.md).

```bash
npm ci
npm run dev        # http://localhost:5173, /api proxied to http://localhost:8000
npm run lint
npm run build      # → dist/ (served by nginx in Docker, or by the backend with --static)
```

| Path | |
|---|---|
| `src/App.jsx` | views: dashboard, reports, camera / IoT configuration, analytics, device status, settings |
| `src/components/CameraTile.jsx` | live MJPEG tile with resolution / FPS / NPU latency overlay |
| `src/components/ZoneEditor.jsx` | per-camera counting-zone editor |
| `src/api.js` | fetch wrapper (+ upload with progress) |
| `src/theme.js` | dark / light palettes |
| `nginx/default.conf.template` | production gateway (static files + `/api` reverse proxy) |
| `legacy/` | earlier single-file versions of the HMI, kept for reference (not built) |

Environment for the dev server: `CCPLC_BACKEND_URL` (default `http://localhost:8000`),
`CCPLC_DEV_HOST` (`0.0.0.0` to open it on the LAN).
