#include "http_server.hpp"

#include <httplib.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <format>
#include <optional>
#include <random>
#include <utility>

#include "vindex/error.hpp"

namespace vindex::server {

namespace {

constexpr const char* id_header = "X-Request-Id";
constexpr const char* json_type = "application/json";

/// Different for each start of the server, so that ids in a log that spans restarts don't repeat.
std::string id_prefix() {
  std::random_device random;
  return std::format("{:08x}", random());
}

void send_error(httplib::Response& response, const ApiError& error) {
  response.status = error.status;
  if (error.retry_later) {
    response.set_header("Retry-After", "1");
  }
  response.set_content(error_json(error, response.get_header_value(id_header)), json_type);
}

/// An error the library found, before our own checks or while it read the body.
ApiError library_error(int status) {
  switch (status) {
    case 404:
      return {.status = status, .code = "not_found", .message = "there is no such path"};
    case 413:
      return {.status = status, .code = "too_large", .message = "the body is too large"};
    case 415:
      return {.status = 400,
              .code = "invalid_request",
              .message = "send the body without Content-Encoding"};
    case 500:
      return {.status = status, .code = "internal", .message = "internal error"};
    default:
      return {.status = status, .code = "invalid_request", .message = "the request can't be read"};
  }
}

std::string_view known_method(std::string_view method) {
  for (const std::string_view known : {"GET", "PUT", "POST", "DELETE"}) {
    if (method == known) {
      return known;
    }
  }
  return "other";
}

/// nullopt if the client stopped sending, or the library refused (then response.status says why).
std::optional<std::string> read_body(const httplib::ContentReader& reader) {
  std::string body;
  const bool complete = reader([&](const char* data, std::size_t size) {
    body.append(data, size);
    return true;
  });
  return complete ? std::optional(std::move(body)) : std::nullopt;
}

}  // namespace

struct HttpServer::Impl {
  httplib::Server http;
  Service& service;
  std::function<void(const RequestRecord&)> on_request;
  std::string prefix = id_prefix();
  std::atomic<std::uint64_t> requests = 0;
  std::uint16_t port = 0;
  std::atomic<bool> stopped = false;

  Impl(const Settings& settings, Service& s, std::function<void(const RequestRecord&)> f)
      : service(s), on_request(std::move(f)) {
    set_up(settings);
    add_handlers();
  }

  std::string next_id() { return std::format("{}-{}", prefix, ++requests); }

  void set_up(const Settings& settings) {
    // The library's default, SO_REUSEPORT, would let a second server take half of the connections.
    http.set_socket_options(
        [](socket_t socket) { httplib::set_socket_opt(socket, SOL_SOCKET, SO_REUSEADDR, 1); });
    http.set_tcp_nodelay(true);
    http.set_payload_max_length(settings.limits.body_bytes);
    http.new_task_queue = [threads = settings.threads] {
      return std::make_unique<httplib::ThreadPool>(threads).release();  // the library deletes it
    };
    // Off by default, but nothing should compress or look for files either way.
    http.set_compress(false);
  }

  void add_handlers() {
    // Runs before the body is read, and before the library decodes %2F or looks for a route.
    http.set_pre_routing_handler(
        [this](const httplib::Request& request, httplib::Response& response) {
          response.set_header(id_header, next_id());
          const std::optional<ApiError> refusal =
              service.refuse({.method = request.method,
                              .target = request.target,
                              .authorization = request.get_header_value("Authorization"),
                              .content_length = request.get_header_value_u64("Content-Length"),
                              .chunked = request.has_header("Transfer-Encoding")});
          if (!refusal) {
            return httplib::Server::HandlerResponse::Unhandled;
          }
          send_error(response, *refusal);
          return httplib::Server::HandlerResponse::Handled;
        });

    const auto with_body = [this](const httplib::Request& request, httplib::Response& response,
                                  const httplib::ContentReader& reader) {
      // The library would throw for a form.
      const std::optional<std::string> body =
          request.is_multipart_form_data() ? std::nullopt : read_body(reader);
      if (body) {
        answer(request, response, *body);
      } else if (response.status != 413 && response.status != 415) {
        response.status = 400;  // such as a client that went away
      }
    };
    http.Put(".*", with_body);
    http.Post(".*", with_body);
    http.Delete(".*", with_body);
    http.Get(".*", [this](const httplib::Request& request, httplib::Response& response) {
      answer(request, response, "");
    });

    http.set_error_handler([this](const httplib::Request&, httplib::Response& response) {
      if (response.body.empty()) {  // not one of ours
        if (!response.has_header(id_header)) {
          response.set_header(id_header, next_id());
        }
        send_error(response, library_error(response.status));
      }
    });
    // Not set_logger(): the library holds one lock while it runs, so all answers would wait for
    // each other's log lines.
    http.set_post_routing_handler(
        [this](const httplib::Request& request, httplib::Response& response) {
          on_request({.id = response.get_header_value(id_header),
                      .route = route_name(find_route(request.method, request.target).route),
                      .method = known_method(request.method),
                      .status = response.status,
                      .duration = std::chrono::steady_clock::now() - request.start_time_});
        });
  }

  void answer(const httplib::Request& request, httplib::Response& response, std::string_view body) {
    try {
      Answer a = service.answer(find_route(request.method, request.target), body);
      response.status = a.status;
      response.set_content(std::move(a.body), a.type);
    } catch (...) {
      send_error(response,
                 service.failed(std::current_exception(), response.get_header_value(id_header)));
    }
  }
};

HttpServer::HttpServer(const Settings& settings, Service& service,
                       std::function<void(const RequestRecord&)> on_request)
    : impl_(std::make_unique<Impl>(settings, service, std::move(on_request))) {
  if (settings.port == 0) {
    const int port = impl_->http.bind_to_any_port(settings.host);
    impl_->port = static_cast<std::uint16_t>(port > 0 ? port : 0);
  } else if (impl_->http.bind_to_port(settings.host, settings.port)) {
    impl_->port = settings.port;
  }
  if (impl_->port == 0) {
    throw IoError(std::format("can't listen on {}:{}; is another program using it?", settings.host,
                              settings.port));
  }
}

HttpServer::~HttpServer() = default;

std::uint16_t HttpServer::port() const noexcept { return impl_->port; }

bool HttpServer::serve() {
  // The library also returns false if it was stopped before it began.
  return impl_->http.listen_after_bind() || impl_->stopped;
}

void HttpServer::stop() noexcept {
  impl_->stopped = true;
  impl_->http.stop();
}

}  // namespace vindex::server
