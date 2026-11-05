# syntax=docker/dockerfile:1
# CCPLC dashboard — React/Vite, served by nginx, which also reverse-proxies /api to the backend.
# Build context: ./frontend

# ---------------------------------------------------------------- build
FROM node:22-alpine AS build
WORKDIR /app
COPY package.json package-lock.json ./
RUN npm ci --no-audit --no-fund
COPY index.html vite.config.js .oxlintrc.json ./
COPY public/ public/
COPY src/ src/
RUN npm run lint && npm run build

# ---------------------------------------------------------------- runtime
FROM nginx:1.27-alpine
# /etc/nginx/templates/*.template → /etc/nginx/conf.d/* with ${BACKEND_ADDR} filled in at start.
COPY nginx/default.conf.template /etc/nginx/templates/default.conf.template
COPY --from=build /app/dist /usr/share/nginx/html
ENV BACKEND_ADDR=backend:8000
EXPOSE 80
HEALTHCHECK --interval=15s --timeout=3s --start-period=10s --retries=3 \
  CMD wget -qO- http://127.0.0.1/healthz >/dev/null || exit 1
