#include "app.h"

#include <string>

// macOS and Linux: the shell serves the client and hands the URL to the system
// browser (lined_main does the hand-off when this returns false). There is no
// injected webview dependency to install, and no Electron runtime either.

int main(int argc, char** argv) {
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
  return lined_main(args);
}

bool platform_show(const std::string&, const Options&, std::string*) { return false; }

std::string log_file_path() { return std::string(); }  // stderr is enough here
