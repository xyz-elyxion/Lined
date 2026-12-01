# Lined desktop shell

A native C++17 shell that puts the game in its own window and starts with a
double click — **no Electron, no bundled Chromium, no Node runtime**.

On Windows the shell hosts the **Edge WebView2** control (the engine already
installed on Windows 10/11) and points it at a loopback HTTP server that serves
the built client. On macOS and Linux the same binary serves the build and hands
the URL to the system browser, because those platforms have no equivalent
system-provided embedded view to target without extra runtime dependencies.

The game itself is the same `dist/` bundle the website serves. Nothing about the
client or the game code changes for the desktop build.

## What you need

- `dist/` from `npm run build` (the client).
- CMake 3.16+ and a C++17 compiler.
- Windows: MSVC (Visual Studio 2022) or mingw-w64. The WebView2 SDK is downloaded
  at configure time and pinned by hash; `-DLINED_WEBVIEW2_SDK=<dir>` uses an
  existing copy, `-DLINED_WEBVIEW2=OFF` builds without an embedded view.

## Build

```bash
npm run build                                              # dist/
cmake -S desktop -B desktop/build -DCMAKE_BUILD_TYPE=Release
cmake --build desktop/build --config Release               # add --parallel if you like
```

The binary lands in `desktop/build/lined` (`desktop/build/Release/lined.exe` with
the Visual Studio generator). WebView2Loader.dll is copied next to it on Windows.

Cross-compiling from Linux works with a mingw-w64 toolchain:

```bash
cmake -S desktop -B desktop/build -DCMAKE_TOOLCHAIN_FILE=<your-mingw-toolchain>.cmake \
      -DLINED_WEBVIEW2_SDK=<path to Microsoft.Web.WebView2> -DCMAKE_BUILD_TYPE=Release
cmake --build desktop/build
```

## Run

```bash
./lined                      # serve ./dist (or ./dist beside the app) in a window
./lined --root ../dist       # serve a specific build
./lined --server-url http://localhost:5173   # use a running dev/production server
./lined --browser           # hand the game to the default browser instead
./lined --serve-only        # print the loopback URL and serve; no window
```

## Troubleshooting

Every step goes to a log: `%LOCALAPPDATA%\Lined\lined.log` on Windows, `stderr`
elsewhere. If the embedded view cannot start, the shell tries an Edge app window;
if that fails too it keeps a window on screen that names the failing step — the
WebView2 runtime lookup, the controller, or the page load (with the
`COREWEBVIEW2_WEB_ERROR_STATUS` name) — quotes the log path, and opens the game
in the default browser so it is still playable. `--browser` goes straight to the
default browser.

## Packaging

Ship these together:

```
lined.exe
WebView2Loader.dll
dist/
```

`.github/workflows/desktop.yml` builds exactly that layout on `windows-latest`
and uploads it as the `lined-windows-x64` artifact (a zip) on every push to
`main` that touches the shell or the client, and on manual dispatch.

## What runs offline

The shell serves static files only: it has no database and no game server, so
`/api` answers `503 {"error":"desktop_offline"}`. Everything the client does on
its own works — solo vs bots, the aim/training ranges, settings, the locker, the
podium harness. Accounts, leaderboards, challenges and multiplayer need the Node
server; run `npm run dev` (or `npm start`) and launch with `--server-url`.

## Layout

```
desktop/
├─ CMakeLists.txt     # build; fetches and pins the WebView2 SDK on Windows
├─ compat/            # EventToken.h shim for mingw (WebView2.h asks for it by name)
└─ src/
   ├─ desktop_app.cpp # argument parsing, root resolution, lifecycle
   ├─ http_server.*   # loopback static server with SPA fallback
   ├─ threads.h       # _beginthreadex/pthread shim (mingw has no std::thread)
   ├─ platform_win.cpp# WinMain, WebView2 host, Edge app-mode fallback
   └─ platform_posix.cpp # main() + browser hand-off
```
