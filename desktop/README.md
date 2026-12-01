# Lined desktop app

The game in its own window: an Electron shell that ships its own Chromium, so it
does not depend on anything installed on the machine — no WebView2 runtime, no
Edge, no system browser.

The app serves the built client (`dist/`) from a loopback port inside the main
process, so the client's relative `/api` and `/ws/lined` URLs behave exactly as
they do on the website. There is no game server in the app: `/api` answers
`503 {"error":"desktop_offline"}`, which is the client's normal offline path —
solo vs bots, training, settings, locker and the podium harness all work.
Accounts, leaderboards, challenges and multiplayer need the Node server; start
one (`npm run dev`) and launch the app with `--server-url http://localhost:5173`.

## Build and run from the repo

```bash
npm run build          # dist/ at the repo root
cd desktop
npm install
npm start              # window with the local build
```

## Package for Windows

```bash
cd desktop
npm install
npx electron-builder --win --x64 --config electron-builder.yml
# -> desktop/release/lined-1.0.0-windows-x64.zip
```

The zip contains `Lined.exe` and its runtime; unzip and run it. Windows will warn
about an unknown publisher because the build is unsigned — `More info` → `Run
anyway` (or unblock the zip under Properties before extracting).

CI does exactly this on `windows-latest` and uploads `lined-windows-x64`:
[`.github/workflows/desktop.yml`](../.github/workflows/desktop.yml).

## Flags

| Flag | Effect |
| --- | --- |
| `--server-url <url>` | Use an already-running Lined server instead of the bundled client. |
| `LINED_DIST=<dir>` | Serve a different client build (default: `dist/` in the repo or `resources/dist` when packaged). |
| `LINED_SERVER_URL=<url>` | Environment form of `--server-url`. |

Startup is logged to `lined.log` in the app's user-data directory
(`%APPDATA%\Lined\lined.log` on Windows), and also to stdout when the app is
started from a terminal.

## Layout

```
desktop/
├─ main.js             # app lifecycle, window, navigation rules
├─ static-server.js    # loopback static server with SPA fallback
├─ electron-builder.yml
└─ package.json        # electron + electron-builder (dev only)
```
