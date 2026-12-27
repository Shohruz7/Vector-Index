#pragma once

// The HTTP side of the server (ADR 0016), on cpp-httplib. Nothing else includes httplib.h.

#include <cstdint>
#include <functional>
#include <memory>

#include "metrics.hpp"
#include "service.hpp"
#include "settings.hpp"

namespace vindex::server {

class HttpServer {
 public:
  /// Binds to the address in `settings`, which must outlive the server like `service`. Throws
  /// IoError if that fails, for example because another program listens there.
  /// `on_request` is called from many threads at once and must not throw.
  HttpServer(const Settings& settings, Service& service,
             std::function<void(const RequestRecord&)> on_request);
  HttpServer(const HttpServer&) = delete;
  HttpServer& operator=(const HttpServer&) = delete;
  HttpServer(HttpServer&&) = delete;
  HttpServer& operator=(HttpServer&&) = delete;
  ~HttpServer();

  /// The port, also if the settings asked for any free one.
  [[nodiscard]] std::uint16_t port() const noexcept;

  /// Answers requests until stop(), then finishes those that are running. Returns false if it had
  /// to give up by itself.
  [[nodiscard]] bool serve();

  /// From any thread, also before serve().
  void stop() noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace vindex::server
