import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';
import { resolve } from 'node:path';

// 用户端 Web 已随产品改版移除：构建产物只有管理端 bundle，
// 由服务端在配置的隐藏路径提供。
export default defineConfig({
  plugins: [react()],
  build: {
    outDir: '../server/web/static',
    emptyOutDir: true,
    rollupOptions: {
      input: {
        admin: resolve(__dirname, 'admin.html'),
      },
      output: {
        entryFileNames: 'assets/[name]-[hash].js',
        chunkFileNames: 'assets/[name]-[hash].js',
        assetFileNames: 'assets/[name]-[hash][extname]',
      },
    },
  },
});
