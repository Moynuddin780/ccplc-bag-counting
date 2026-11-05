#!/usr/bin/env bash
# Copies the host's DX-RT runtime (libdxrt + its ONNX Runtime dependency + headers) into
# backend/third_party/dxrt-sdk. The backend image is built against these exact files, so the
# container always matches the dxrtd service, NPU driver and firmware running on this host.
#
# Usage: scripts/stage-dxrt-sdk.sh            (DX-RT installed under /usr/local, the default)
#        DXRT_PREFIX=/opt/dxrt scripts/stage-dxrt-sdk.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PREFIX="${DXRT_PREFIX:-/usr/local}"
DEST="$ROOT/backend/third_party/dxrt-sdk"

if [ ! -f "$PREFIX/lib/libdxrt.so" ] || [ ! -f "$PREFIX/include/dxrt/dxrt_api.h" ]; then
  echo "DX-RT not found under $PREFIX (need lib/libdxrt.so and include/dxrt/)." >&2
  echo "Install it first: dx-all-suite/dx-runtime/install.sh, or set DXRT_PREFIX." >&2
  exit 1
fi

rm -rf "$DEST"
mkdir -p "$DEST/lib" "$DEST/include"
cp -a "$PREFIX/include/dxrt" "$DEST/include/"
cp -L "$PREFIX/lib/libdxrt.so" "$DEST/lib/"

# Non-system shared libraries libdxrt links to (ONNX Runtime), copied under their SONAME.
ldd "$PREFIX/lib/libdxrt.so" | awk '/=> \// {print $1, $3}' | while read -r soname path; do
  case "$path" in
    /usr/local/*|/opt/*|"$PREFIX"/*) cp -L "$path" "$DEST/lib/$soname" ;;
  esac
done

{
  echo "staged_from=$PREFIX"
  echo "staged_at=$(date -Iseconds)"
  if command -v dxrt-cli >/dev/null; then dxrt-cli --version 2>/dev/null | sed -n '1s/^/dxrt=/p'; fi
} > "$DEST/VERSION"

echo "DX-RT SDK staged in $DEST:"
ls -la "$DEST/lib"
cat "$DEST/VERSION"
