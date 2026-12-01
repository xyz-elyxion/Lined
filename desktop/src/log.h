#pragma once

#include <string>

// Diagnostics for a build nobody can step through: every step the shell takes is
// written to lined.log, and user-facing errors quote the log path. An empty path
// keeps the log on stderr instead of a file.
std::string log_file_path();
void log_open(const std::string& path);
void log_line(const std::string& message);
void log_result(const std::string& label, long value);
void log_close();
