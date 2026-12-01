#include "http_server.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

#include "log.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace {

#ifdef _WIN32
constexpr std::intptr_t kInvalidSocket = static_cast<std::intptr_t>(INVALID_SOCKET);

void close_socket(std::intptr_t fd) { closesocket(static_cast<SOCKET>(fd)); }

std::string socket_error() { return "socket error " + std::to_string(WSAGetLastError()); }
#else
constexpr std::intptr_t kInvalidSocket = -1;

void close_socket(std::intptr_t fd) { ::close(static_cast<int>(fd)); }

std::string socket_error() { return std::string(std::strerror(errno)); }
#endif

std::string lower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

const char* mime_type(const std::string& path) {
  const std::size_t dot = path.find_last_of('.');
  const std::string ext = dot == std::string::npos ? std::string() : lower(path.substr(dot + 1));
  if (ext == "html" || ext == "htm") return "text/html; charset=utf-8";
  if (ext == "js" || ext == "mjs") return "text/javascript; charset=utf-8";
  if (ext == "css") return "text/css; charset=utf-8";
  if (ext == "json" || ext == "map") return "application/json; charset=utf-8";
  if (ext == "svg") return "image/svg+xml";
  if (ext == "png") return "image/png";
  if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
  if (ext == "webp") return "image/webp";
  if (ext == "gif") return "image/gif";
  if (ext == "ico") return "image/x-icon";
  if (ext == "woff") return "font/woff";
  if (ext == "woff2") return "font/woff2";
  if (ext == "ttf") return "font/ttf";
  if (ext == "otf") return "font/otf";
  if (ext == "glb") return "model/gltf-binary";
  if (ext == "gltf") return "model/gltf+json";
  if (ext == "ogg") return "audio/ogg";
  if (ext == "mp3") return "audio/mpeg";
  if (ext == "wav") return "audio/wav";
  if (ext == "webm") return "video/webm";
  if (ext == "mp4") return "video/mp4";
  if (ext == "wasm") return "application/wasm";
  if (ext == "txt") return "text/plain; charset=utf-8";
  if (ext == "xml") return "application/xml";
  if (ext == "webmanifest") return "application/manifest+json";
  return "application/octet-stream";
}

// Percent-decoding only; '+' is left alone because it is a legal path byte.
std::string url_decode(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (value[i] == '%' && i + 2 < value.size() &&
        std::isxdigit(static_cast<unsigned char>(value[i + 1])) &&
        std::isxdigit(static_cast<unsigned char>(value[i + 2]))) {
      out.push_back(static_cast<char>(std::stoi(value.substr(i + 1, 2), nullptr, 16)));
      i += 2;
    } else {
      out.push_back(value[i]);
    }
  }
  return out;
}

bool send_all(std::intptr_t fd, const char* data, std::size_t size) {
  while (size > 0) {
#ifdef _WIN32
    const int sent = ::send(static_cast<SOCKET>(fd), data, static_cast<int>(size), 0);
#else
    const ssize_t sent = ::send(static_cast<int>(fd), data, size, 0);
#endif
    if (sent <= 0) return false;
    data += sent;
    size -= static_cast<std::size_t>(sent);
  }
  return true;
}

void respond(std::intptr_t fd, int status, const char* content_type, const std::string& body, bool head,
             const char* cache_control) {
  const char* reason = status == 200 ? "OK" : status == 404 ? "Not Found" :
                       status == 503 ? "Service Unavailable" : "Forbidden";
  log_line("http -> " + std::to_string(status));
  std::string headers = "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n";
  headers += std::string("Content-Type: ") + content_type + "\r\n";
  headers += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  headers += std::string("Cache-Control: ") + cache_control + "\r\n";
  headers += "X-Content-Type-Options: nosniff\r\n";
  headers += "Connection: close\r\n\r\n";
  if (!send_all(fd, headers.data(), headers.size())) return;
  if (!head) send_all(fd, body.data(), body.size());
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void serve_connection(const std::string& root_dir, std::intptr_t fd) {
  namespace fs = std::filesystem;

  // Request line + headers. Nothing here needs bodies: the shell serves files.
  std::string request;
  char buffer[4096];
  while (request.size() < 16384) {
#ifdef _WIN32
    const int got = ::recv(static_cast<SOCKET>(fd), buffer, sizeof(buffer), 0);
#else
    const ssize_t got = ::recv(static_cast<int>(fd), buffer, sizeof(buffer), 0);
#endif
    if (got <= 0) return;
    request.append(buffer, static_cast<std::size_t>(got));
    if (request.find("\r\n\r\n") != std::string::npos) break;
  }
  const std::size_t line_end = request.find("\r\n");
  if (line_end == std::string::npos) return;

  const std::string line = request.substr(0, line_end);
  const std::size_t first_space = line.find(' ');
  const std::size_t second_space =
      first_space == std::string::npos ? std::string::npos : line.find(' ', first_space + 1);
  if (first_space == std::string::npos || second_space == std::string::npos) return;

  const std::string method = line.substr(0, first_space);
  const bool head = method == "HEAD";
  log_line("http " + line.substr(0, second_space));
  if (method != "GET" && !head) {
    respond(fd, 403, "text/plain; charset=utf-8", "method not allowed\n", false, "no-store");
    return;
  }

  std::string target = line.substr(first_space + 1, second_space - first_space - 1);
  target = target.substr(0, target.find('?'));
  const std::string path = url_decode(target);
  if (path.empty() || path[0] != '/' || path.find("..") != std::string::npos) {
    respond(fd, 403, "text/plain; charset=utf-8", "forbidden\n", head, "no-store");
    return;
  }

  // The shell has no database or game server of its own. Answer API calls the
  // way a server that is down would, so the client falls back to guest/offline
  // behaviour instead of trying to parse an HTML page as JSON.
  if (path.rfind("/api/", 0) == 0) {
    respond(fd, 503, "application/json; charset=utf-8", "{\"error\":\"desktop_offline\"}\n", head, "no-store");
    return;
  }

  const fs::path root(root_dir);
  std::string relative = path == "/" ? "index.html" : path.substr(1);
  fs::path file = (root / relative).lexically_normal();

  std::error_code ec;
  if (!fs::is_regular_file(file, ec)) {
    // Client route (no file extension): hand back the SPA entry point.
    if (file.filename().string().find('.') != std::string::npos) {
      respond(fd, 404, "text/plain; charset=utf-8", "not found\n", head, "no-store");
      return;
    }
    relative = "index.html";
    file = root / relative;
    if (!fs::is_regular_file(file, ec)) {
      respond(fd, 404, "text/plain; charset=utf-8", "not found\n", head, "no-store");
      return;
    }
  }

  // Belt and braces: the resolved file must stay inside the served directory.
  const std::string full = file.string();
  const std::string prefix = root.string();
  if (full.compare(0, prefix.size(), prefix) != 0) {
    respond(fd, 403, "text/plain; charset=utf-8", "forbidden\n", head, "no-store");
    return;
  }

  const char* type = mime_type(full);
  const bool html = std::strcmp(type, "text/html; charset=utf-8") == 0;
  respond(fd, 200, type, read_file(file), head, html ? "no-cache" : "public, max-age=31536000, immutable");
}

struct Connection {
  std::shared_ptr<const std::string> root;
  std::intptr_t fd;
};

void run_connection(void* raw) {
  std::unique_ptr<Connection> connection(static_cast<Connection*>(raw));
  serve_connection(*connection->root, connection->fd);
  close_socket(connection->fd);
}

}  // namespace

HttpServer::~HttpServer() { stop(); }

bool HttpServer::start(const std::string& root, std::string* error) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path root_path = fs::absolute(root, ec).lexically_normal();
  if (ec || !fs::is_regular_file(root_path / "index.html", ec)) {
    if (error) *error = "no index.html in " + root_path.string() + " (run `npm run build` first)";
    return false;
  }
  root_ = std::make_shared<const std::string>(root_path.string());

#ifdef _WIN32
  WSADATA wsa{};
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    if (error) *error = "could not start winsock";
    return false;
  }
  const std::intptr_t fd = static_cast<std::intptr_t>(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
#else
  const std::intptr_t fd = ::socket(AF_INET, SOCK_STREAM, 0);
#endif
  if (fd == kInvalidSocket) {
    if (error) *error = "could not create a listening socket: " + socket_error();
    return false;
  }

  int reuse = 1;
#ifdef _WIN32
  setsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
             sizeof(reuse));
#else
  setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(0);  // ephemeral: never collide with another app
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::bind(static_cast<int>(fd), reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    if (error) *error = "could not bind 127.0.0.1: " + socket_error();
    close_socket(fd);
    return false;
  }
  if (::listen(static_cast<int>(fd), 32) != 0) {
    if (error) *error = "could not listen: " + socket_error();
    close_socket(fd);
    return false;
  }

  sockaddr_in bound{};
#ifdef _WIN32
  int length = sizeof(bound);
#else
  socklen_t length = sizeof(bound);
#endif
  if (getsockname(static_cast<int>(fd), reinterpret_cast<sockaddr*>(&bound), &length) != 0) {
    if (error) *error = "could not read the listening port: " + socket_error();
    close_socket(fd);
    return false;
  }

  listen_fd_ = fd;
  port_ = ntohs(bound.sin_port);
  running_ = true;
  if (!thread_.start(&HttpServer::run_loop, this)) {
    if (error) *error = "could not start the serving thread";
    running_ = false;
    close_socket(fd);
    listen_fd_ = -1;
    return false;
  }
  return true;
}

std::string HttpServer::url() const { return "http://127.0.0.1:" + std::to_string(port_); }

void HttpServer::stop() {
  if (!running_.exchange(false)) return;
  close_socket(listen_fd_);
  listen_fd_ = -1;
  thread_.join();
#ifdef _WIN32
  WSACleanup();
#endif
}

void HttpServer::loop() {
  while (running_) {
#ifdef _WIN32
    const SOCKET client = ::accept(static_cast<SOCKET>(listen_fd_), nullptr, nullptr);
    const std::intptr_t fd = static_cast<std::intptr_t>(client);
#else
    const std::intptr_t fd = ::accept(static_cast<int>(listen_fd_), nullptr, nullptr);
#endif
    if (fd == kInvalidSocket) {
      if (!running_) break;
      sleep_ms(5);
      continue;
    }
    auto* connection = new Connection{root_, fd};
    Thread worker;
    if (!worker.start(&run_connection, connection)) {
      delete connection;
      close_socket(fd);
      continue;
    }
    worker.detach();
  }
}

void HttpServer::run_loop(void* self) { static_cast<HttpServer*>(self)->loop(); }
