// Runs parts of the port in a real browser. Needs Playwright with Chromium; without it the
// tests that use this file are skipped.
import { createServer } from 'node:http';
import { readFile } from 'node:fs/promises';
import { createRequire } from 'node:module';
import { extname, join, normalize } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = fileURLToPath(new URL('../../', import.meta.url));
const TYPES = {
  '.html': 'text/html', '.js': 'text/javascript', '.mjs': 'text/javascript', '.css': 'text/css', '.wasm': 'application/wasm',
  '.json': 'application/json', '.webmanifest': 'application/manifest+json', '.svg': 'image/svg+xml',
};

let playwright = null;
try {
  playwright = createRequire(import.meta.url)('playwright');
} catch {
  // Not installed.
}
export const available = playwright !== null;
export const devices = playwright?.devices ?? {};

// Serves the repository on a free port of this computer.
export async function serve(extra = {}) {
  const server = createServer(async (request, response) => {
    const path = normalize(decodeURIComponent(new URL(request.url, 'http://localhost').pathname));
    try {
      const body = extra[path] ?? await readFile(join(ROOT, path));
      response.writeHead(200, { 'Content-Type': TYPES[extname(path)] ?? 'application/octet-stream', 'Cache-Control': 'no-store' });
      response.end(body);
    } catch {
      response.writeHead(404);
      response.end();
    }
  });
  await new Promise((resolve) => { server.listen(0, '127.0.0.1', resolve); });
  return { url: `http://127.0.0.1:${server.address().port}`, close: () => server.close() };
}

export async function openBrowser(options = {}) {
  // Draws without a graphics card. The last switch makes WebAssembly check every address, so that
  // a bad one ends in an error with a stack; without it, this kind of browser may lose the page.
  return playwright.chromium.launch({
    args: ['--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--ignore-gpu-blocklist', '--js-flags=--wasm-enforce-bounds-checks'],
    ...options,
  });
}
