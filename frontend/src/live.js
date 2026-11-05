// Live previews for every visible camera tile over ONE WebSocket (/api/live).
// Browsers allow only 6 HTTP connections per host: one MJPEG stream per tile used them all and
// left saves and polls queued. Tiles subscribe here; the hub tells the backend which belts to send.
import { useEffect, useState } from "react";

const listeners = new Map();  // belt -> Set<(url) => void>
const latest = new Map();     // belt -> object URL of the newest JPEG
let ws = null;
let retryTimer = null;
let idleTimer = null;

function wantedBelts() {
  return [...listeners.entries()].filter(([, set]) => set.size > 0).map(([b]) => b);
}

function sendSubscription() {
  if (ws && ws.readyState === WebSocket.OPEN) ws.send(JSON.stringify({ subscribe: wantedBelts() }));
}

function connect() {
  clearTimeout(retryTimer);
  const proto = window.location.protocol === "https:" ? "wss" : "ws";
  const sock = new WebSocket(`${proto}://${window.location.host}/api/live`);
  sock.binaryType = "arraybuffer";
  sock.onopen = sendSubscription;
  sock.onmessage = (e) => {
    if (typeof e.data === "string") return;
    const bytes = new Uint8Array(e.data);
    const belt = bytes[0];
    const url = URL.createObjectURL(new Blob([bytes.subarray(1)], { type: "image/jpeg" }));
    const old = latest.get(belt);
    latest.set(belt, url);
    listeners.get(belt)?.forEach((fn) => fn(url));
    if (old) setTimeout(() => URL.revokeObjectURL(old), 1000);  // the <img> has switched by then
  };
  sock.onclose = () => {
    if (ws === sock) ws = null;
    if (wantedBelts().length) retryTimer = setTimeout(connect, 2000);
  };
  ws = sock;
}

export function subscribeLive(belt, fn) {
  if (!listeners.has(belt)) listeners.set(belt, new Set());
  listeners.get(belt).add(fn);
  clearTimeout(idleTimer);
  if (!ws) connect();
  else sendSubscription();
  if (latest.has(belt)) fn(latest.get(belt));
  return () => {
    listeners.get(belt)?.delete(fn);
    sendSubscription();
    if (!wantedBelts().length) {
      // Nothing on screen: drop the socket after a short grace period (view switches re-subscribe at once).
      idleTimer = setTimeout(() => {
        if (!wantedBelts().length && ws) {
          ws.close();
          ws = null;
          latest.forEach((u) => URL.revokeObjectURL(u));
          latest.clear();
        }
      }, 5000);
    }
  };
}

// Newest JPEG (object URL) for a belt while `active`; null until the first frame arrives.
export function useLiveFrame(belt, active) {
  const [url, setUrl] = useState(null);
  useEffect(() => {
    if (!active) {
      setUrl(null);
      return undefined;
    }
    return subscribeLive(belt, setUrl);
  }, [belt, active]);
  return url;
}
