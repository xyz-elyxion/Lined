'use strict';

// Loopback file server for the packaged client. The Lined client is a
// single-origin SPA: it fetches /api/* and connects to /ws/lined on its own
// origin, so the desktop app serves the built files from 127.0.0.1 exactly like
// the Node host does. There is no game server here, so API calls answer 503 and
// the client falls back to guest/offline play (solo vs bots, training, locker).

const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.map': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.webp': 'image/webp',
  '.gif': 'image/gif',
  '.ico': 'image/x-icon',
  '.woff': 'font/woff',
  '.woff2': 'font/woff2',
  '.ttf': 'font/ttf',
  '.otf': 'font/otf',
  '.glb': 'model/gltf-binary',
  '.gltf': 'model/gltf+json',
  '.ogg': 'audio/ogg',
  '.mp3': 'audio/mpeg',
  '.wav': 'audio/wav',
  '.webm': 'video/webm',
  '.mp4': 'video/mp4',
  '.wasm': 'application/wasm',
  '.txt': 'text/plain; charset=utf-8',
  '.xml': 'application/xml',
  '.webmanifest': 'application/manifest+json',
};

function resolveInside(root, relative) {
  const resolved = path.resolve(root, relative);
  const prefix = path.resolve(root) + path.sep;
  if (resolved !== path.resolve(root) && !resolved.startsWith(prefix)) return null;
  return resolved;
}

function isFile(candidate) {
  try {
    return fs.statSync(candidate).isFile();
  } catch {
    return false;
  }
}

function send(res, status, type, body, { head = false, cache = 'no-store' } = {}) {
  res.writeHead(status, {
    'Content-Type': type,
    'Content-Length': Buffer.byteLength(body),
    'Cache-Control': cache,
    'X-Content-Type-Options': 'nosniff',
    Connection: 'close',
  });
  res.end(head ? undefined : body);
}

/**
 * Serves `root` on an ephemeral loopback port. Resolves with the URL and a
 * close() that stops the listener.
 */
function serve(root) {
  const server = http.createServer((req, res) => {
    const head = req.method === 'HEAD';
    if (req.method !== 'GET' && !head) return send(res, 403, 'text/plain; charset=utf-8', 'method not allowed\n');

    let pathname;
    try {
      pathname = decodeURIComponent(new URL(req.url, 'http://127.0.0.1').pathname);
    } catch {
      return send(res, 403, 'text/plain; charset=utf-8', 'forbidden\n');
    }
    if (!pathname.startsWith('/')) return send(res, 403, 'text/plain; charset=utf-8', 'forbidden\n');

    // No API or game socket in the desktop build: answer like a server that is
    // down so the client's own offline handling takes over.
    if (pathname.startsWith('/api/')) {
      return send(res, 503, 'application/json; charset=utf-8', '{"error":"desktop_offline"}\n');
    }

    let file = resolveInside(root, pathname === '/' ? 'index.html' : pathname.slice(1));
    if (!file) return send(res, 403, 'text/plain; charset=utf-8', 'forbidden\n');

    if (!isFile(file)) {
      // Client route (/play, /lockerlab, ?join=...): serve the SPA entry point.
      if (path.extname(file)) return send(res, 404, 'text/plain; charset=utf-8', 'not found\n');
      file = path.join(root, 'index.html');
      if (!isFile(file)) return send(res, 404, 'text/plain; charset=utf-8', 'not found\n');
    }

    const type = MIME[path.extname(file).toLowerCase()] || 'application/octet-stream';
    const cache = type.startsWith('text/html') ? 'no-cache' : 'public, max-age=31536000, immutable';
    const body = fs.readFileSync(file);
    send(res, 200, type, body, { head, cache });
  });

  return new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(0, '127.0.0.1', () => {
      const { port } = server.address();
      resolve({
        url: `http://127.0.0.1:${port}`,
        close: () => new Promise((done) => server.close(done)),
      });
    });
  });
}

module.exports = { serve };
