#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "threads.h"

// Loopback HTTP server for the packaged client. It serves one directory and
// falls back to index.html for extensionless paths, so the client's routes
// (/play, /lockerlab, ?join=...) work exactly as they do behind the Node host.
class HttpServer {
 public:
  HttpServer() = default;
  ~HttpServer();

  HttpServer(const HttpServer&) = delete;
  HttpServer& operator=(const HttpServer&) = delete;

  // Binds 127.0.0.1 on an ephemeral port. Fails when the directory has no
  // index.html, so a mispackaged build reports the problem instead of serving
  // 404s.
  bool start(const std::string& root, std::string* error);
  int port() const { return port_; }
  std::string url() const;
  void stop();

 private:
  static void run_loop(void* self);
  void loop();

  std::shared_ptr<const std::string> root_;
  std::intptr_t listen_fd_ = -1;
  int port_ = 0;
  std::atomic<bool> running_{false};
  Thread thread_;
};
