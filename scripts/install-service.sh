#!/usr/bin/env bash
# Installs CCPLC as a native systemd service (alternative to Docker):
#   /opt/ccplc/{bin,config,models,www}  ·  data in /var/lib/ccplc  ·  dashboard on :8080
# Run after `make release`, as root:  sudo scripts/install-service.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ "$(id -u)" -eq 0 ] || { echo "run as root (sudo)" >&2; exit 1; }
[ -x "$ROOT/backend/build/ccplc_server" ] || { echo "build first: make release" >&2; exit 1; }
[ -f "$ROOT/frontend/dist/index.html" ] || { echo "build first: make release" >&2; exit 1; }

id ccplc >/dev/null 2>&1 || useradd --system --no-create-home --shell /usr/sbin/nologin ccplc
install -d -o root -g root /opt/ccplc/bin /opt/ccplc/config /opt/ccplc/models
install -d -o ccplc -g ccplc /var/lib/ccplc

install -m 0755 "$ROOT/backend/build/ccplc_server" /opt/ccplc/bin/ccplc_server
install -m 0644 "$ROOT/backend/config/ccplc.json" /opt/ccplc/config/ccplc.json
cp -f "$ROOT"/backend/models/*.dxnn /opt/ccplc/models/
rm -rf /opt/ccplc/www && cp -r "$ROOT/frontend/dist" /opt/ccplc/www

# Keep existing camera configs / sessions / history when migrating from a dev checkout.
if [ -d "$ROOT/backend/data" ] && [ ! -f /var/lib/ccplc/cameras.json ]; then
  cp -a "$ROOT/backend/data/." /var/lib/ccplc/
  chown -R ccplc:ccplc /var/lib/ccplc
fi

install -m 0644 "$ROOT/deploy/ccplc.service" /etc/systemd/system/ccplc.service
systemctl daemon-reload
systemctl enable --now ccplc.service
systemctl --no-pager status ccplc.service | head -5
echo "CCPLC running: http://$(hostname -I | awk '{print $1}'):8080"
