#include "app.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "http_server.h"
#include "log.h"
#include "threads.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <limits.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace {

namespace fs = std::filesystem;

const char* kUsage =
    "Lined desktop shell\n"
    "\n"
    "Usage: lined [options]\n"
    "\n"
    "  --root <dir>        serve the client build from <dir> (default: ./dist next to the app)\n"
    "  --server-url <url>  open an already-running Lined server instead of serving files\n"
    "  --browser           hand the game to the default browser instead of the app window\n"
    "  --serve-only        serve the build and print its URL; no window (scripting/CI)\n"
    "  -h, --help          show this help\n";

#ifdef _WIN32
std::wstring widen(const std::string& value) {
  if (value.empty()) return std::wstring();
  const int size = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
  if (size <= 0) return std::wstring();
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), out.data(), size);
  return out;
}
#endif

void report(const std::string& message) {
  log_line("error: " + message);
#ifdef _WIN32
  const std::string detail = message + "\n\nLog: " + log_file_path();
  MessageBoxW(nullptr, widen(detail).c_str(), L"Lined", MB_ICONERROR | MB_OK);
#else
  std::fprintf(stderr, "lined: %s\n", message.c_str());
#endif
}

std::string executable_dir() {
#ifdef _WIN32
  wchar_t buffer[MAX_PATH];
  const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
  if (length == 0 || length == MAX_PATH) return std::string();
  return fs::path(std::wstring(buffer, length)).parent_path().string();
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string buffer(size, '\0');
  if (_NSGetExecutablePath(buffer.data(), &size) != 0) return std::string();
  return fs::path(buffer.c_str()).parent_path().string();
#else
  char buffer[PATH_MAX];
  const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
  if (length <= 0) return std::string();
  return fs::path(std::string(buffer, static_cast<std::size_t>(length))).parent_path().string();
#endif
}

// The packaged layout puts dist/ beside the executable; a repository build has
// it one level up from the build directory.
std::string default_root() {
  std::vector<fs::path> candidates;
  const std::string exe_dir = executable_dir();
  if (!exe_dir.empty()) {
    candidates.emplace_back(fs::path(exe_dir) / "dist");
    candidates.emplace_back(fs::path(exe_dir) / ".." / "dist");
  }
  candidates.emplace_back(fs::current_path() / "dist");
  for (const auto& candidate : candidates) {
    std::error_code ec;
    if (fs::is_regular_file(candidate / "index.html", ec)) return candidate.string();
  }
  return candidates.empty() ? "dist" : candidates.front().string();
}

bool open_external(const std::string& url) {
#ifdef _WIN32
  return reinterpret_cast<std::intptr_t>(
             ShellExecuteW(nullptr, L"open", widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
#elif defined(__APPLE__)
  return std::system(("open '" + url + "' >/dev/null 2>&1 &").c_str()) == 0;
#else
  return std::system(("xdg-open '" + url + "' >/dev/null 2>&1 &").c_str()) == 0;
#endif
}

[[noreturn]] void wait_for_interrupt() {
  for (;;) sleep_ms(1000);
}

bool parse_args(const std::vector<std::string>& args, Options* options, std::string* error) {
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    auto take_value = [&](const char* name) -> std::string {
      if (i + 1 >= args.size()) {
        *error = std::string(name) + " needs a value";
        return std::string();
      }
      return args[++i];
    };

    if (arg == "-h" || arg == "--help") {
      options->help = true;
    } else if (arg == "--root") {
      options->root = take_value("--root");
      if (options->root.empty()) return false;
    } else if (arg == "--server-url") {
      options->server_url = take_value("--server-url");
      if (options->server_url.empty()) return false;
    } else if (arg == "--browser") {
      options->browser = true;
    } else if (arg == "--serve-only") {
      options->serve_only = true;
    } else {
      *error = "unknown option: " + arg;
      return false;
    }
  }
  return true;
}

}  // namespace

int lined_main(const std::vector<std::string>& args) {
  log_open(log_file_path());

  Options options;
  std::string error;
  if (!parse_args(args, &options, &error)) {
    report(error + "\n\n" + kUsage);
    return 2;
  }
  if (options.help) {
    std::fputs(kUsage, stdout);
    return 0;
  }

  HttpServer server;
  std::string url = options.server_url;
  if (url.empty()) {
    const std::string root = options.root.empty() ? default_root() : options.root;
    if (!server.start(root, &error)) {
      report("Cannot serve the client: " + error);
      return 1;
    }
    url = server.url();
  }

  std::printf("Lined is running at %s\n", url.c_str());
  std::fflush(stdout);
  log_line("serving " + url);

  if (options.serve_only) {
    std::printf("Press Ctrl+C to stop.\n");
    std::fflush(stdout);
    wait_for_interrupt();
  }

  if (!options.browser) {
    std::string window_error;
    if (platform_show(url, options, &window_error)) return 0;
    if (!window_error.empty()) {
      report(window_error);
      return 1;
    }
  }

  // No embedded view on this platform: the browser is the window, so keep
  // serving until the process is stopped.
  if (!open_external(url)) {
    report("Open this URL to play: " + url);
    return 1;
  }
  std::printf("Playing in your browser. Keep this window open, Ctrl+C to quit.\n");
  std::fflush(stdout);
  wait_for_interrupt();
}
