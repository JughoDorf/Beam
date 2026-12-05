#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#ifdef BEAM_HTTP_SERVER_HEADER
  #include <functional>
  #include <memory>
  #include <stdexcept>
  #include <vector>
#endif

namespace beam::http {
  enum class RouteKind : std::uint8_t { exact, optional_slash, directory, fallback };

#ifdef BEAM_HTTP_SERVER_HEADER
  extern "C" {
    struct RouteTable;
    RouteTable *beam_http_routes_open();
    void beam_http_routes_close(RouteTable *table);
    bool beam_http_routes_insert(RouteTable *table, const char *method, std::size_t method_len,
                                 const char *path, std::size_t path_len, RouteKind kind, std::size_t handler);
    std::size_t beam_http_routes_find(const RouteTable *table, const char *method, std::size_t method_len,
                                     const char *path, std::size_t path_len);
  }

  template<class Response, class Request>
  class Routes {
    using Handler = std::function<void(std::shared_ptr<Response>, std::shared_ptr<Request>)>;

    std::vector<Handler> handlers;
    std::unique_ptr<RouteTable, decltype(&beam_http_routes_close)> table {nullptr, beam_http_routes_close};

  public:
    // Registration finishes before the server starts accepting requests.
    void insert(std::string_view method, std::string_view path, RouteKind kind, Handler handler) {
      if (!table) {
        table.reset(beam_http_routes_open());
      }
      const auto index = handlers.size();
      handlers.push_back(std::move(handler));
      if (!beam_http_routes_insert(table.get(), method.data(), method.size(), path.data(), path.size(), kind, index)) {
        handlers.pop_back();
        throw std::invalid_argument("Invalid Beam HTTP route kind");
      }
    }

    Handler *find(std::string_view method, std::string_view path) {
      const auto index = beam_http_routes_find(table.get(), method.data(), method.size(), path.data(), path.size());
      return index < handlers.size() ? &handlers[index] : nullptr;
    }
  };
#endif

  template<class Server, class Handler>
  void route(Server &server, std::string_view method, std::string_view path, Handler &&handler,
             RouteKind kind = RouteKind::exact) {
#ifdef BEAM_HTTP_SERVER_HEADER
    server.routes.insert(method, path, kind, std::forward<Handler>(handler));
#else
    std::string expression {"^"};
    for (const char byte : path) {
      if (std::string_view(R"(\.^$|()[]{}*+?)").find(byte) != std::string_view::npos) {
        expression.push_back('\\');
      }
      expression.push_back(byte);
    }
    if (kind == RouteKind::optional_slash) {
      expression += "/?";
    } else if (kind == RouteKind::directory) {
      expression += ".+";
    }
    expression.push_back('$');
    server.resource[std::move(expression)][std::string(method)] = std::forward<Handler>(handler);
#endif
  }

  template<class Server, class Handler>
  void fallback(Server &server, std::string_view method, Handler &&handler) {
#ifdef BEAM_HTTP_SERVER_HEADER
    server.routes.insert(method, {}, RouteKind::fallback, std::forward<Handler>(handler));
#else
    server.default_resource[std::string(method)] = std::forward<Handler>(handler);
#endif
  }
}  // namespace beam::http
