# syntax=docker/dockerfile:1
# CCPLC backend — C++17 · DEEPX DX-RT (DX-M1 NPU) · GStreamer + VA-API (GPU decoding) · OpenCV/FFmpeg
#
# Build context: ./backend. Run scripts/stage-dxrt-sdk.sh first: it copies the host's DX-RT runtime
# into third_party/dxrt-sdk so the image matches the host's dxrtd service, driver and firmware.
# The container talks to the host dxrtd through ipc/pid "host" (see docker-compose.yml) — dxrtd
# itself must run in exactly one place (the host), as DEEPX documents.
# GPU decoding needs the host's render node (/dev/dri) and its group (docker-compose.yml); without it the
# backend falls back to FFmpeg on the CPU by itself.
ARG UBUNTU_VERSION=24.04

# ---------------------------------------------------------------- build
FROM ubuntu:${UBUNTU_VERSION} AS build
ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
 && apt-get install -y --no-install-recommends build-essential cmake libopencv-dev \
      pkg-config libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY third_party/dxrt-sdk/ /opt/dxrt/
COPY CMakeLists.txt ./
COPY third_party/httplib.h third_party/json.hpp third_party/
COPY src/ src/
COPY tests/ tests/
RUN test -f /opt/dxrt/lib/libdxrt.so || (echo "run scripts/stage-dxrt-sdk.sh before building" && exit 1) \
 && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DDXRT_ROOT=/opt/dxrt \
 && cmake --build build -j"$(nproc)" \
 && ctest --test-dir build --output-on-failure

# ---------------------------------------------------------------- runtime libraries (shared by both targets)
FROM ubuntu:${UBUNTU_VERSION} AS runtime-base
ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      libopencv-core406t64 libopencv-imgproc406t64 libopencv-imgcodecs406t64 libopencv-videoio406t64 \
      gstreamer1.0-plugins-base gstreamer1.0-plugins-good gstreamer1.0-plugins-bad intel-media-va-driver \
      ca-certificates curl tzdata \
 && rm -rf /var/lib/apt/lists/*

COPY third_party/dxrt-sdk/lib/ /usr/local/lib/
RUN ldconfig

COPY config/ /app/config/
RUN mkdir -p /app/data /app/models && chown -R 1000:1000 /app

# Ubuntu images ship user "ubuntu" (uid 1000): matches the default host user owning ./data.
USER 1000:1000
WORKDIR /app
ENV CCPLC_LOG_LEVEL=info \
    XDG_CACHE_HOME=/tmp/.cache
EXPOSE 8000
HEALTHCHECK --interval=15s --timeout=3s --start-period=30s --retries=3 \
  CMD curl -fsS http://127.0.0.1:8000/api/health >/dev/null || exit 1
# The server handles SIGTERM itself (stop HTTP → cameras → drain NPU → save sessions).
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/ccplc_server", "--root", "/app"]

# ---------------------------------------------------------------- prebuilt: the binary built on this host
# For a host with little disk space (the build stage needs ~2 GB): build natively first — same Ubuntu
# release as the image — then `CCPLC_BUILD_TARGET=prebuilt docker compose up -d --build`.
#   cmake -S backend -B backend/build -DCMAKE_BUILD_TYPE=Release && cmake --build backend/build -j4
FROM runtime-base AS prebuilt
COPY --chmod=755 build/ccplc_server /usr/local/bin/ccplc_server

# ---------------------------------------------------------------- runtime (default): built in the image
FROM runtime-base AS runtime
COPY --from=build /src/build/ccplc_server /usr/local/bin/ccplc_server
