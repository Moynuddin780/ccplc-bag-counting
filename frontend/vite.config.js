import { defineConfig, loadEnv } from 'vite'
import react from '@vitejs/plugin-react'

// Dev server proxies /api to the C++ backend (REST + MJPEG). In production nginx does the same.
// Override the target with CCPLC_BACKEND_URL=http://<host>:8000 npm run dev
export default defineConfig(({ mode }) => {
  const env = loadEnv(mode, process.cwd(), '')
  const backend = env.CCPLC_BACKEND_URL || 'http://localhost:8000'
  return {
    plugins: [react()],
    server: {
      host: env.CCPLC_DEV_HOST || 'localhost',
      port: 5173,
      strictPort: true,
      proxy: {
        '/api': { target: backend, changeOrigin: true, ws: true },  // ws: /api/live previews
      },
    },
    preview: {
      port: 4173,
      proxy: { '/api': { target: backend, changeOrigin: true, ws: true } },
    },
    build: {
      sourcemap: false,
      chunkSizeWarningLimit: 700,  // the vendor chunk (React + Recharts) is ~570 kB, 168 kB gzipped
      rolldownOptions: {
        output: {
          // React + charts change rarely: a separate, long-cached vendor file.
          advancedChunks: { groups: [{ name: 'vendor', test: /node_modules/ }] },
        },
      },
    },
  }
})
