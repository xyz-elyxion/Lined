#include "app.h"

#ifndef _WIN32
#error "platform_win.cpp is the Windows entry point"
#endif

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <shellapi.h>
#include <objbase.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "log.h"

#if defined(LINED_HAVE_WEBVIEW2)
#include "WebView2.h"
#endif

// Windows shell. The game is not reimplemented here: this executable hosts the
// Edge WebView2 control (part of the OS, no Electron, no Chromium download) and
// points it at the loopback server started in desktop_app.cpp. When WebView2
// cannot start — runtime missing, controller error, or no page after a timeout —
// it falls back to Edge in app mode, which produces the same chrome-less window
// using the Edge process that is already installed.

namespace {

constexpr UINT kWebViewFailed = WM_APP + 1;
constexpr UINT_PTR kWatchdogTimer = 1;
constexpr UINT kWatchdogMs = 20000;  // a localhost page that is not up by now is broken
constexpr const wchar_t* kClassName = L"LinedDesktopWindow";

std::wstring widen(const std::string& value) {
  if (value.empty()) return std::wstring();
  const int size = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
  if (size <= 0) return std::wstring();
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), out.data(), size);
  return out;
}

std::string narrow(const std::wstring& value) {
  if (value.empty()) return std::string();
  const int size =
      WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
  if (size <= 0) return std::string();
  std::string out(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), out.data(), size, nullptr, nullptr);
  return out;
}

std::wstring executable_dir() {
  wchar_t buffer[MAX_PATH];
  const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
  if (length == 0 || length == MAX_PATH) return std::wstring();
  std::wstring path(buffer, length);
  const std::size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

// Per-user scratch directories for the web engine: the profile must not be the
// user's normal Edge profile, or an already-running Edge would swallow the app.
std::wstring app_data_dir(const wchar_t* leaf, bool create) {
  wchar_t buffer[MAX_PATH];
  std::wstring base;
  if (GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH) > 0) {
    base = buffer;
  } else {
    const DWORD length = GetTempPathW(MAX_PATH, buffer);
    if (length > 0) base.assign(buffer, length);
  }
  if (base.empty()) return std::wstring();
  const std::wstring parent = base + L"\\Lined";
  const std::wstring dir = leaf[0] == L'\0' ? parent : parent + L"\\" + leaf;
  if (!create) return dir;
  if (!CreateDirectoryW(parent.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
    log_line("could not create " + narrow(parent));
    return std::wstring();
  }
  if (leaf[0] != L'\0' && !CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
    log_line("could not create " + narrow(dir));
    return std::wstring();
  }
  return dir;
}

using CreateEnvironmentFn = HRESULT(STDAPICALLTYPE*)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
                                                     ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
using GetVersionFn = HRESULT(STDAPICALLTYPE*)(PCWSTR, LPWSTR*);

std::wstring loader_path() {
  const std::wstring dir = executable_dir();
  if (!dir.empty()) {
    const std::wstring beside = dir + L"\\WebView2Loader.dll";
    if (GetFileAttributesW(beside.c_str()) != INVALID_FILE_ATTRIBUTES) return beside;
  }
  return L"WebView2Loader.dll";
}

struct WindowState {
  HWND hwnd = nullptr;
  ICoreWebView2Controller* controller = nullptr;
  ICoreWebView2Environment* environment = nullptr;
  bool loaded = false;
  bool webview_ready = false;
  bool webview_failed = false;
  std::string failure;
  std::wstring message;  // painted instead of "Loading Lined..." on the fallback window
};

#if defined(LINED_HAVE_WEBVIEW2)

// Minimal COM boilerplate: the WebView2 handlers are callback objects, so every
// reference is either the runtime's or the window's. The IID is passed in
// explicitly because WebView2.h declares the interfaces with __declspec(uuid())
// but no __CRT_UUID_DECL, which leaves mingw's __uuidof without a definition.
template <typename Interface, const IID* Iid>
class ComCallback : public Interface {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (!out) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, *Iid)) {
      *out = static_cast<Interface*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); }
  ULONG STDMETHODCALLTYPE Release() override {
    const LONG left = InterlockedDecrement(&refs_);
    if (left == 0) delete this;
    return static_cast<ULONG>(left);
  }

 protected:
  ~ComCallback() = default;

 private:
  LONG refs_ = 1;
};

void fail_window(WindowState* state, const std::string& reason) {
  if (!state) return;
  log_line("webview2: " + reason);
  if (state->failure.empty()) state->failure = reason;
  state->webview_failed = true;
  PostMessageW(state->hwnd, kWebViewFailed, 0, 0);
}

const char* web_error_name(COREWEBVIEW2_WEB_ERROR_STATUS status) {
  switch (status) {
    case COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN: return "unknown";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_COMMON_NAME_IS_INCORRECT: return "certificate_common_name";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_EXPIRED: return "certificate_expired";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CLIENT_CERTIFICATE_CONTAINS_ERRORS: return "client_certificate";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_REVOKED: return "certificate_revoked";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_IS_INVALID: return "certificate_invalid";
    case COREWEBVIEW2_WEB_ERROR_STATUS_SERVER_UNREACHABLE: return "server_unreachable";
    case COREWEBVIEW2_WEB_ERROR_STATUS_TIMEOUT: return "timeout";
    case COREWEBVIEW2_WEB_ERROR_STATUS_ERROR_HTTP_INVALID_SERVER_RESPONSE: return "invalid_server_response";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_ABORTED: return "connection_aborted";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_RESET: return "connection_reset";
    case COREWEBVIEW2_WEB_ERROR_STATUS_DISCONNECTED: return "disconnected";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CANNOT_CONNECT: return "cannot_connect";
    case COREWEBVIEW2_WEB_ERROR_STATUS_HOST_NAME_NOT_RESOLVED: return "host_not_resolved";
    case COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED: return "operation_canceled";
    case COREWEBVIEW2_WEB_ERROR_STATUS_REDIRECT_FAILED: return "redirect_failed";
    case COREWEBVIEW2_WEB_ERROR_STATUS_UNEXPECTED_ERROR: return "unexpected";
    default: return "other";
  }
}

class NavigationHandler : public ComCallback<ICoreWebView2NavigationCompletedEventHandler,
                                            &IID_ICoreWebView2NavigationCompletedEventHandler> {
 public:
  explicit NavigationHandler(WindowState* state) : state_(state) {}

  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) override {
    BOOL success = FALSE;
    COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
    if (args) {
      args->get_IsSuccess(&success);
      args->get_WebErrorStatus(&status);
    }
    log_line(std::string("webview2: navigation ") + (success ? "ok" : "failed") +
             " (" + web_error_name(status) + ")");
    state_->loaded = true;
    if (state_->hwnd) KillTimer(state_->hwnd, kWatchdogTimer);
    if (!success) fail_window(state_, std::string("the page failed to load (") + web_error_name(status) + ")");
    return S_OK;
  }

 private:
  WindowState* state_;
};

class ControllerHandler
    : public ComCallback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
                         &IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
 public:
  ControllerHandler(WindowState* state, std::wstring url) : state_(state), url_(std::move(url)) {}

  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* controller) override {
    if (FAILED(result) || !controller) {
      log_result("webview2: CreateCoreWebView2Controller", result);
      fail_window(state_, "the WebView2 controller could not be created");
      return S_OK;
    }
    ICoreWebView2* webview = nullptr;
    if (FAILED(controller->get_CoreWebView2(&webview)) || !webview) {
      controller->Release();
      fail_window(state_, "WebView2 handed back no web view");
      return S_OK;
    }
    ICoreWebView2Settings* settings = nullptr;
    if (SUCCEEDED(webview->get_Settings(&settings)) && settings) {
      settings->put_AreDefaultContextMenusEnabled(FALSE);
      settings->put_AreDevToolsEnabled(FALSE);
      settings->Release();
    }
    EventRegistrationToken token{};
    auto* navigation = new NavigationHandler(state_);
    webview->add_NavigationCompleted(navigation, &token);
    navigation->Release();

    RECT bounds{};
    if (state_->hwnd) GetClientRect(state_->hwnd, &bounds);
    controller->put_Bounds(bounds);
    controller->put_IsVisible(TRUE);
    webview->Navigate(url_.c_str());
    webview->Release();

    state_->controller = controller;  // the window owns this reference
    state_->webview_ready = true;
    log_line("webview2: controller ready, navigating");
    return S_OK;
  }

 private:
  WindowState* state_;
  std::wstring url_;
};

class EnvironmentHandler : public ComCallback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
                                              &IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler> {
 public:
  EnvironmentHandler(WindowState* state, std::wstring url) : state_(state), url_(std::move(url)) {}

  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment* environment) override {
    if (FAILED(result) || !environment) {
      log_result("webview2: CreateCoreWebView2Environment", result);
      fail_window(state_, "the WebView2 runtime did not start");
      return S_OK;
    }
    state_->environment = environment;  // kept for the window's lifetime
    auto* handler = new ControllerHandler(state_, url_);
    const HRESULT created = environment->CreateCoreWebView2Controller(state_->hwnd, handler);
    handler->Release();
    if (FAILED(created)) {
      log_result("webview2: CreateCoreWebView2Controller call", created);
      fail_window(state_, "the WebView2 controller could not be created");
    }
    return S_OK;
  }

 private:
  WindowState* state_;
  std::wstring url_;
};

void log_runtime_version(HMODULE module) {
  auto get_version = reinterpret_cast<GetVersionFn>(GetProcAddress(module, "GetAvailableCoreWebView2BrowserVersionString"));
  if (!get_version) {
    log_line("webview2: loader has no version lookup");
    return;
  }
  LPWSTR version = nullptr;
  const HRESULT result = get_version(nullptr, &version);
  log_result("webview2: runtime lookup", result);
  if (SUCCEEDED(result) && version) {
    log_line("webview2: runtime " + narrow(version));
    CoTaskMemFree(version);
  } else {
    log_line("webview2: no runtime installed");
  }
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  auto* state = reinterpret_cast<WindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (message) {
    case WM_PAINT: {
      PAINTSTRUCT paint{};
      HDC dc = BeginPaint(hwnd, &paint);
      RECT client{};
      GetClientRect(hwnd, &client);
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, RGB(196, 204, 216));
      if (state && !state->message.empty()) {
        RECT box = client;
        InflateRect(&box, -40, -40);
        DrawTextW(dc, state->message.c_str(), -1, &box, DT_CENTER | DT_VCENTER | DT_WORDBREAK);
      } else {
        DrawTextW(dc, L"Loading Lined\u2026", -1, &client, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      }
      EndPaint(hwnd, &paint);
      return 0;
    }
    case WM_SIZE:
      if (state && state->controller) {
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        state->controller->put_Bounds(bounds);
      }
      return 0;
    case WM_TIMER:
      if (wparam == kWatchdogTimer && state && !state->loaded) {
        KillTimer(hwnd, kWatchdogTimer);
        fail_window(state, "the page did not load in time");
        DestroyWindow(hwnd);
      }
      return 0;
    case kWebViewFailed:
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      if (state) {
        if (state->controller) {
          state->controller->Release();
          state->controller = nullptr;
        }
        if (state->environment) {
          state->environment->Release();
          state->environment = nullptr;
        }
      }
      PostQuitMessage(0);
      return 0;
    default:
      return DefWindowProcW(hwnd, message, wparam, lparam);
  }
}

bool run_webview(const std::string& url, const Options& options, std::string* failure) {
  const std::wstring loader = loader_path();
  log_line("webview2: loader " + narrow(loader));
  HMODULE module = LoadLibraryW(loader.c_str());
  if (!module) {
    log_result("webview2: LoadLibrary", static_cast<long>(GetLastError()));
    if (failure) *failure = "WebView2Loader.dll could not be loaded";
    return false;
  }
  auto create_environment =
      reinterpret_cast<CreateEnvironmentFn>(GetProcAddress(module, "CreateCoreWebView2EnvironmentWithOptions"));
  if (!create_environment) {
    log_line("webview2: loader has no CreateCoreWebView2EnvironmentWithOptions");
    FreeLibrary(module);
    if (failure) *failure = "WebView2Loader.dll is the wrong version";
    return false;
  }
  log_runtime_version(module);

  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
    log_line("webview2: CoInitializeEx failed");
    FreeLibrary(module);
    if (failure) *failure = "COM could not be initialised";
    return false;
  }

  WNDCLASSEXW window_class{};
  window_class.cbSize = sizeof(window_class);
  window_class.style = CS_HREDRAW | CS_VREDRAW;
  window_class.lpfnWndProc = window_proc;
  window_class.hInstance = GetModuleHandleW(nullptr);
  window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  window_class.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
  window_class.lpszClassName = kClassName;
  RegisterClassExW(&window_class);

  RECT frame{0, 0, options.width, options.height};
  AdjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, FALSE);
  WindowState state;
  HWND hwnd = CreateWindowExW(0, kClassName, L"Lined", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                              frame.right - frame.left, frame.bottom - frame.top, nullptr, nullptr,
                              window_class.hInstance, nullptr);
  if (!hwnd) {
    log_result("window: CreateWindowEx", static_cast<long>(GetLastError()));
    CoUninitialize();
    FreeLibrary(module);
    if (failure) *failure = "the window could not be created";
    return false;
  }
  state.hwnd = hwnd;
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);
  SetTimer(hwnd, kWatchdogTimer, kWatchdogMs, nullptr);

  std::wstring profile = app_data_dir(L"WebView2", true);
  if (!profile.empty() && GetFileAttributesW(profile.c_str()) == INVALID_FILE_ATTRIBUTES) {
    log_line("webview2: profile directory is missing, asking for the default one");
    profile.clear();
  }
  log_line("webview2: profile " + narrow(profile));
  auto* handler = new EnvironmentHandler(&state, widen(url));
  const HRESULT created = create_environment(nullptr, profile.empty() ? nullptr : profile.c_str(), nullptr, handler);
  handler->Release();
  if (FAILED(created)) {
    log_result("webview2: CreateCoreWebView2Environment call", created);
    KillTimer(hwnd, kWatchdogTimer);
    DestroyWindow(hwnd);
    PostQuitMessage(0);
    CoUninitialize();
    FreeLibrary(module);
    if (failure) *failure = "the WebView2 runtime did not start";
    return false;
  }

  MSG message;
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  KillTimer(hwnd, kWatchdogTimer);
  if (failure) *failure = state.failure;
  const bool ok = state.webview_ready && !state.webview_failed;
  CoUninitialize();
  FreeLibrary(module);
  return ok;
}

#endif  // LINED_HAVE_WEBVIEW2

std::wstring find_edge() {
  const wchar_t* roots[] = {L"ProgramFiles(x86)", L"ProgramFiles", L"LOCALAPPDATA"};
  wchar_t buffer[MAX_PATH];
  for (const wchar_t* root : roots) {
    if (GetEnvironmentVariableW(root, buffer, MAX_PATH) == 0) continue;
    const std::wstring path = std::wstring(buffer) + L"\\Microsoft\\Edge\\Application\\msedge.exe";
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return path;
  }
  HKEY key = nullptr;
  const wchar_t* subkey = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\msedge.exe";
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, KEY_READ, &key) == ERROR_SUCCESS) {
    wchar_t value[MAX_PATH];
    DWORD size = sizeof(value);
    DWORD type = 0;
    const LSTATUS status = RegQueryValueExW(key, nullptr, nullptr, &type, reinterpret_cast<LPBYTE>(value), &size);
    RegCloseKey(key);
    if (status == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) return std::wstring(value);
  }
  return std::wstring();
}

// Edge in app mode: the same chrome-less window, driven by a dedicated profile
// so a new process is spawned and we can wait for it to be closed.
bool run_edge_app(const std::string& url, const Options& options) {
  const std::wstring edge = find_edge();
  if (edge.empty()) {
    log_line("edge: not found");
    return false;
  }
  std::wstring command = L"\"" + edge + L"\" --app=\"" + widen(url) + L"\" --window-size=" +
                         std::to_wstring(options.width) + L"," + std::to_wstring(options.height) + L" --no-first-run";
  const std::wstring profile = app_data_dir(L"EdgeApp", true);
  if (!profile.empty()) command += L" --user-data-dir=\"" + profile + L"\"";

  log_line("edge: launching app window");
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  std::wstring mutable_command = command;  // CreateProcessW may write into it
  if (!CreateProcessW(nullptr, mutable_command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
    log_result("edge: CreateProcess", static_cast<long>(GetLastError()));
    return false;
  }
  CloseHandle(process.hThread);
  WaitForSingleObject(process.hProcess, INFINITE);
  CloseHandle(process.hProcess);
  log_line("edge: window closed");
  return true;
}

// Last resort: a window that explains what failed while the game opens in the
// default browser, so the shell never vanishes without a trace.
bool run_fallback_window(const std::string& url, const Options& options, const std::wstring& message) {
  WNDCLASSEXW window_class{};
  window_class.cbSize = sizeof(window_class);
  window_class.style = CS_HREDRAW | CS_VREDRAW;
  window_class.lpfnWndProc = window_proc;
  window_class.hInstance = GetModuleHandleW(nullptr);
  window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  window_class.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
  window_class.lpszClassName = kClassName;
  RegisterClassExW(&window_class);  // already registered by the WebView2 path

  RECT frame{0, 0, options.width, options.height};
  AdjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, FALSE);
  WindowState state;
  state.message = message;
  HWND hwnd = CreateWindowExW(0, kClassName, L"Lined", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                              frame.right - frame.left, frame.bottom - frame.top, nullptr, nullptr,
                              window_class.hInstance, nullptr);
  if (!hwnd) {
    log_result("window: CreateWindowEx (fallback)", static_cast<long>(GetLastError()));
    return false;
  }
  state.hwnd = hwnd;
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);

  log_line("opening the default browser");
  ShellExecuteW(nullptr, L"open", widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);

  MSG message_loop;
  while (GetMessageW(&message_loop, nullptr, 0, 0) > 0) {
    TranslateMessage(&message_loop);
    DispatchMessageW(&message_loop);
  }
  return true;
}

}  // namespace

std::string log_file_path() {
  const std::wstring dir = app_data_dir(L"", true);
  if (dir.empty()) return std::string();
  return narrow(dir + L"\\lined.log");
}

bool platform_show(const std::string& url, const Options& options, std::string* error) {
  SetProcessDPIAware();
  log_line("platform_show " + url);

  std::string webview_error;
#if defined(LINED_HAVE_WEBVIEW2)
  if (run_webview(url, options, &webview_error)) return true;
  log_line("webview2 unavailable: " + webview_error);
#else
  webview_error = "this build has no WebView2 host";
#endif

  if (run_edge_app(url, options)) return true;

  // Neither embedded view nor Edge worked: say so on screen and play in the
  // browser rather than closing without a trace.
  const std::wstring message =
      L"Lined could not start its own window.\n\n" + widen(webview_error) +
      L"\n\nPlaying in your default browser instead.\nClose this window to quit.\n\n" + widen(url) +
      L"\nLog: " + widen(log_file_path());
  if (run_fallback_window(url, options, message)) return true;

  if (error) {
    *error = "Lined could not open any window. " + webview_error + " Open " + url + " in a browser";
  }
  return false;
}

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
  // A windowed executable has no console. When it is launched from a terminal,
  // attach to that terminal so --help and --serve-only print where people look.
  if (AttachConsole(ATTACH_PARENT_PROCESS)) {
    freopen("CONOUT$", "w", stdout);
    freopen("CONOUT$", "w", stderr);
  }

  int argc = 0;
  std::vector<std::string> args;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argv) {
    for (int i = 1; i < argc; ++i) args.push_back(narrow(argv[i]));
    LocalFree(argv);
  }
  return lined_main(args);
}
