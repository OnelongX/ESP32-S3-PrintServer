import { defineConfig } from 'vite';
import { svelte } from '@sveltejs/vite-plugin-svelte';

// Embed the entire workbench in the existing gzip response. PDF.js stays lazy.
export default defineConfig({
  plugins: [svelte()],
  build: {
    target: ['es2020', 'safari14'],
    lib: { entry: 'src/main.ts', name: 'OnePrintHP', formats: ['iife'], fileName: () => 'app.js', cssFileName: 'app' },
    minify: 'oxc',
    cssCodeSplit: false,
  },
});
