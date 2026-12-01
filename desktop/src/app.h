#pragma once

#include <string>
#include <vector>

// Options accepted by the shell. `lined --help` prints the same set.
struct Options {
  std::string root;            // directory of built client files to serve
  std::string server_url;      // load an already-running server instead
  bool browser = false;        // skip the embedded window
  bool serve_only = false;     // print the URL and serve; no window/browser
  bool help = false;
  int width = 1280;            // initial window size, in logical pixels
  int height = 800;
};

// Both main() and WinMain() funnel into this, so argument handling lives once.
int lined_main(const std::vector<std::string>& args);

// Opens the game in a native window. Returns true when a window was shown and
// has now been closed. Returns false when this platform has no embedded view
// (*error empty: the caller should hand the URL to the browser) or when the
// window could not be created at all (*error set).
bool platform_show(const std::string& url, const Options& options, std::string* error);
