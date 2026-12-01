'use strict';

// Lined desktop shell. Electron bundles its own Chromium, so the window does not
// depend on anything installed on the machine (no WebView2 runtime, no Edge, no
// system browser). The built client is served from a loopback port so its
// relative /api and /ws URLs behave exactly as they do on the website.

const { app, BrowserWindow, Menu, dialog, shell } = require('electron');
const fs = require('node:fs');
const path = require('node:path');

const { serve } = require('./static-server');

const WINDOW = { width: 1280, height: 800, minWidth: 960, minHeight: 600 };

let logPath = null;

function log(message) {
  const line = `[${new Date().toISOString()}] ${message}\n`;
  process.stdout.write(line);
  if (!logPath) return;
  try {
    fs.appendFileSync(logPath, line);
  } catch {
    // Logging must never take the app down.
  }
}

function flagValue(name) {
  const index = process.argv.indexOf(name);
  return index !== -1 && index + 1 < process.argv.length ? process.argv[index + 1] : null;
}

// The packaged app carries dist/ in resources; a repo checkout keeps it at the
// project root so `npm run dev` builds are picked up without repackaging.
function clientDirectory() {
  const candidates = [
    process.env.LINED_DIST,
    path.join(process.resourcesPath || '', 'dist'),
    path.join(__dirname, '..', 'dist'),
  ].filter(Boolean);
  for (const candidate of candidates) {
    if (fs.existsSync(path.join(candidate, 'index.html'))) return candidate;
  }
  return null;
}

function fail(message) {
  log(`error: ${message}`);
  dialog.showErrorBox('Lined', `${message}\n\nLog: ${logPath || 'unavailable'}`);
  app.quit();
}

async function createWindow() {
  const serverUrl = process.env.LINED_SERVER_URL || flagValue('--server-url');
  let server = null;
  let url = serverUrl;

  if (!serverUrl) {
    const root = clientDirectory();
    if (!root) {
      fail('Could not find the built client (dist/index.html). Run `npm run build` first.');
      return;
    }
    log(`serving ${root}`);
    server = await serve(root);
    url = server.url;
  }

  log(`loading ${url}`);
  const window = new BrowserWindow({
    ...WINDOW,
    show: false,
    title: 'Lined',
    backgroundColor: '#0b0e14',
    autoHideMenuBar: true,
    webPreferences: {
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: true,
      backgroundThrottling: false, // keep the render loop at full rate when unfocused
    },
  });

  window.once('ready-to-show', () => window.show());
  window.on('closed', () => {
    if (server) server.close();
  });

  // Anything that is not the local client (Discord invite, docs, …) belongs in
  // the user's browser, not in a second app window.
  window.webContents.setWindowOpenHandler(({ url: target }) => {
    if (/^https?:/.test(target)) shell.openExternal(target);
    return { action: 'deny' };
  });
  window.webContents.on('will-navigate', (event, target) => {
    if (!target.startsWith(url)) {
      event.preventDefault();
      if (/^https?:/.test(target)) shell.openExternal(target);
    }
  });
  window.webContents.on('render-process-gone', (_event, details) => log(`renderer gone: ${details.reason}`));
  window.webContents.on('did-fail-load', (_event, code, description) =>
    log(`load failed: ${code} ${description}`),
  );

  await window.loadURL(url);
  log('window ready');
}

if (!app.requestSingleInstanceLock()) {
  app.quit();
} else {
  app.on('second-instance', () => {
    const [window] = BrowserWindow.getAllWindows();
    if (window) {
      if (window.isMinimized()) window.restore();
      window.focus();
    }
  });

  app.whenReady().then(async () => {
    logPath = path.join(app.getPath('userData'), 'lined.log');
    try {
      fs.writeFileSync(logPath, '');
    } catch {
      logPath = null;
    }
    app.setAppUserModelId('win.lined.desktop');
    if (process.platform !== 'darwin') Menu.setApplicationMenu(null);
    log(`lined ${app.getVersion()} on ${process.platform} ${process.arch}`);

    try {
      await createWindow();
    } catch (error) {
      fail(`The Lined window could not start: ${error && error.message ? error.message : error}`);
    }

    app.on('activate', () => {
      if (BrowserWindow.getAllWindows().length === 0) createWindow().catch((error) => fail(String(error)));
    });
  });

  app.on('window-all-closed', () => app.quit());
}
