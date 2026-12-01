#include "log.h"

#include <cstdio>
#include <ctime>

namespace {

std::FILE* log_file = nullptr;
std::string log_name;

std::string timestamp() {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  char buffer[32];
  std::strftime(buffer, sizeof(buffer), "%H:%M:%S", &local);
  return buffer;
}

}  // namespace

void log_open(const std::string& path) {
  log_close();
  log_name = path;
  if (path.empty()) return;
  log_file = std::fopen(path.c_str(), "w");
  if (log_file) log_line("---- lined ----");
}

void log_line(const std::string& message) {
  const std::string line = "[" + timestamp() + "] " + message + "\n";
  std::fputs(line.c_str(), stderr);
  if (!log_file) return;
  std::fputs(line.c_str(), log_file);
  std::fflush(log_file);  // the log has to survive a crash
}

void log_result(const std::string& label, long value) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "0x%08lX", static_cast<unsigned long>(value));
  log_line(label + " = " + buffer);
}

void log_close() {
  if (!log_file) return;
  std::fclose(log_file);
  log_file = nullptr;
}
