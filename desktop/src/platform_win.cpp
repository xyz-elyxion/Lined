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

#if defined(LINED_HAVE_WEBVIEW2)
#include "WebView2.h"
#endif

// Windows shell. The game is not reimplemented here: this executable hosts the
// Edge WebView2 control (part of the OS, no Electron, no Chromium download) and
// points it at the loopback server started in desktop_app.cpp. When the WebView2
// runtime is missing, it falls back to Edge in app mode, which produces the same
// chrome-less window using the Edge process that is already installed.

namespace {

constexpr UINT kWebViewFailed = WM_APP + 1;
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
  const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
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
std::wstring profile_dir(const wchar_t* leaf) {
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
  const std::wstring dir = parent + L"\\" + leaf;
  CreateDirectoryW(parent.c_str(), nullptr);
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

using CreateEnvironmentFn = HRESULT(STDAPICALLTYPE*)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
                                                     ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

struct WindowState {
  HWND hwnd = nullptr;
  ICoreWebView2Controller* controller = nullptr;
  bool webview_ready = false;
  bool webview_failed = false;
};

#if defined(LINED_HAVE_WEBVIEW2)

// Minimal COM boilerplate: the WebView2 completion handlers are single-use
// callbacks, so every reference is either the loader's or the window's. The IID
// is passed in explicitly because WebView2.h declares the interfaces with
// __declspec(uuid()) but no __CRT_UUID_DECL, which leaves mingw's __uuidof with
// an undefined symbol to link against.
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

class ControllerHandler
    : public ComCallback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
                         &IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
 public:
  ControllerHandler(WindowState* state, std::wstring url) : state_(state), url_(std::move(url)) {}

  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* controller) override {
    if (FAILED(result) || !controller) {
      PostMessageW(state_->hwnd, kWebViewFailed, 0, 0);
      return S_OK;
    }
    ICoreWebView2* webview = nullptr;
    if (FAILED(controller->get_CoreWebView2(&webview)) || !webview) {
      controller->Release();
      return S_OK;
    }
    ICoreWebView2Settings* settings = nullptr;
    if (SUCCEEDED(webview->get_Settings(&settings)) && settings) {
      settings->put_AreDefaultContextMenusEnabled(FALSE);
      settings->put_AreDevToolsEnabled(FALSE);
      settings->Release();
    }
    RECT bounds{};
    if (state_->hwnd) GetClientRect(state_->hwnd, &bounds);
    controller->put_Bounds(bounds);
    webview->Navigate(url_.c_str());
    webview->Release();

    state_->controller = controller;  // the window now owns this reference
    state_->webview_ready = true;
    return S_OK;
  }

 private:
  WindowState* state_;
  std::wstring url_;
};

class EnvironmentHandler
    : public ComCallback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
                         &IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler> {
 public:
  EnvironmentHandler(WindowState* state, std::wstring url) : state_(state), url_(std::move(url)) {}

  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment* environment) override {
    if (FAILED(result) || !environment) {
      PostMessageW(state_->hwnd, kWebViewFailed, 0, 0);
      return S_OK;
    }
    auto* handler = new ControllerHandler(state_, url_);
    const HRESULT created = environment->CreateCoreWebView2Controller(state_->hwnd, handler);
    handler->Release();
    environment->Release();  // the callback owns the reference it was given
    if (FAILED(created)) PostMessageW(state_->hwnd, kWebViewFailed, 0, 0);
    return S_OK;
  }

 private:
  WindowState* state_;
  std::wstring url_;
};

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  auto* state = reinterpret_cast<WindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (message) {
    case WM_SIZE:
      if (state && state->controller) {
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        state->controller->put_Bounds(bounds);
      }
      return 0;
    case kWebViewFailed:
      if (state) state->webview_failed = true;
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      if (state && state->controller) {
        state->controller->Release();
        state->controller = nullptr;
      }
      PostQuitMessage(0);
      return 0;
    default:
      return DefWindowProcW(hwnd, message, wparam, lparam);
  }
}

std::wstring loader_path() {
  const std::wstring dir = executable_dir();
  if (!dir.empty()) {
    const std::wstring beside = dir + L"\\WebView2Loader.dll";
    if (GetFileAttributesW(beside.c_str()) != INVALID_FILE_ATTRIBUTES) return beside;
  }
  return L"WebView2Loader.dll";
}

bool run_webview(const std::string& url, const Options& options) {
  const std::wstring loader = loader_path();
  HMODULE module = LoadLibraryW(loader.c_str());
  if (!module) return false;
  auto create_environment =
      reinterpret_cast<CreateEnvironmentFn>(GetProcAddress(module, "CreateCoreWebView2EnvironmentWithOptions"));
  if (!create_environment) {
    FreeLibrary(module);
    return false;
  }
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
    FreeLibrary(module);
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
    CoUninitialize();
    FreeLibrary(module);
    return false;
  }
  state.hwnd = hwnd;
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);

  const std::wstring profile = profile_dir(L"WebView2");
  auto* handler = new EnvironmentHandler(&state, widen(url));
  const HRESULT created = create_environment(nullptr, profile.empty() ? nullptr : profile.c_str(), nullptr, handler);
  handler->Release();
  if (FAILED(created)) {
    DestroyWindow(hwnd);
    CoUninitialize();
    FreeLibrary(module);
    PostQuitMessage(0);
    return false;
  }

  MSG message;
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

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
  if (edge.empty()) return false;
  std::wstring command = L"\"" + edge + L"\" --app=\"" + widen(url) + L"\" --window-size=" +
                         std::to_wstring(options.width) + L"," + std::to_wstring(options.height) + L" --no-first-run";
  const std::wstring profile = profile_dir(L"EdgeApp");
  if (!profile.empty()) command += L" --user-data-dir=\"" + profile + L"\"";

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  std::wstring mutable_command = command;  // CreateProcessW may write into it
  if (!CreateProcessW(nullptr, mutable_command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
    return false;
  }
  CloseHandle(process.hThread);
  WaitForSingleObject(process.hProcess, INFINITE);
  CloseHandle(process.hProcess);
  return true;
}

}  // namespace

bool platform_show(const std::string& url, const Options& options, std::string* error) {
  SetProcessDPIAware();
#if defined(LINED_HAVE_WEBVIEW2)
  if (run_webview(url, options)) return true;
#endif
  if (run_edge_app(url, options)) return true;
  if (error) {
    *error =
        "Lined could not open a window. Install the Microsoft Edge WebView2 Runtime "
        "(https://developer.microsoft.com/microsoft-edge/webview2/) and try again.";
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
