#!/usr/bin/env bash
# Development: C++ backend on :8000 + Vite dev server on :5173 (hot reload, /api proxied).
# Ctrl+C stops both.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

# Vite 8 needs Node >= 20.19; prefer an nvm-installed Node 22 when the system one is older.
NODE22="$(ls -d "$HOME"/.nvm/versions/node/v22*/bin 2>/dev/null | tail -1 || true)"
[ -n "$NODE22" ] && export PATH="$NODE22:$PATH"
if ! node -e 'const [a,b]=process.versions.node.split(".").map(Number); process.exit(a>20||(a===20&&b>=19)?0:1)'; then
  echo "Node.js 20.19+ is required (found $(node -v)). Install Node 22: nvm install 22" >&2
  exit 1
fi

[ -d "$ROOT/frontend/node_modules" ] || (cd "$ROOT/frontend" && npm ci)

# A backend already answering on :8000 (e.g. the Docker stack) is reused: two backends would fight over
# the cameras (many allow one client per substream) and write the same data/ files.
BACKEND_PID=""
if curl -fsS -m 2 http://127.0.0.1:8000/api/health >/dev/null 2>&1; then
  echo "[ccplc] backend already running on :8000 — reusing it (stop the Docker stack to develop the backend)"
else
  # Build the backend when it is missing or older than its sources.
  if [ ! -x "$ROOT/backend/build/ccplc_server" ] || [ -n "$(find "$ROOT/backend/src" "$ROOT/backend/CMakeLists.txt" -newer "$ROOT/backend/build/ccplc_server" -print -quit)" ]; then
    cmake -S "$ROOT/backend" -B "$ROOT/backend/build" -DCMAKE_BUILD_TYPE=Release >/dev/null
    cmake --build "$ROOT/backend/build" -j"$(nproc)"
  fi
  "$ROOT/backend/build/ccplc_server" --root "$ROOT/backend" &
  BACKEND_PID=$!
fi
(cd "$ROOT/frontend" && exec npx vite) &
FRONTEND_PID=$!
trap 'kill $BACKEND_PID $FRONTEND_PID 2>/dev/null; wait 2>/dev/null' INT TERM EXIT  # $BACKEND_PID empty when reused

echo "[ccplc] dashboard http://localhost:5173 · backend http://localhost:8000"
wait
