#pragma once

#include "http_server_headers.h"

#if defined(BEAM_RUST_HOST) && defined(_WIN32)
  #include <boost/asio/windows/object_handle.hpp>
  #include "tls_stream.h"
#endif

namespace beam::web {
  using SimpleWeb::error_code;
  using boost::asio::ip::tcp;

#if defined(BEAM_RUST_HOST) && defined(_WIN32)
  extern "C" {
    struct beam_http_listener;
    beam_http_listener *beam_http_listener_open(
      const char *address, uint16_t port, bool reuse, uint16_t *actual_port,
      bool *ipv6, HANDLE *wait, int *error
    );
    SOCKET beam_http_listener_accept(const beam_http_listener *listener, int *error);
    void beam_http_listener_close(beam_http_listener *listener);
  }

  template <typename Socket>
  class ListenerServer : public SimpleWeb::ServerBase<Socket> {
    using NativeListener = std::unique_ptr<beam_http_listener, decltype(&beam_http_listener_close)>;
    using Ready = boost::asio::windows::object_handle;

    std::mutex listener_mutex;
    NativeListener listener {nullptr, beam_http_listener_close};
    std::unique_ptr<Ready> ready;
    tcp protocol = tcp::v4();
    bool stop_requested = false;

  public:
    void start(const std::function<void(unsigned short)> &started = nullptr) {
      std::unique_lock lifecycle {this->start_stop_mutex};
      if (stop_requested) {
        return;
      }
      if (!this->io_service) {
        this->io_service = std::make_shared<SimpleWeb::io_context>();
        this->internal_io_service = true;
      }
      if (this->internal_io_service && this->io_service->stopped()) {
        SimpleWeb::restart(*this->io_service);
      }

      auto event = std::make_unique<Ready>(*this->io_service);
      uint16_t port = 0;
      bool ipv6 = false;
      HANDLE wait = nullptr;
      int error = 0;
      NativeListener bound {
        beam_http_listener_open(this->config.address.c_str(), this->config.port,
          this->config.reuse_address, &port, &ipv6, &wait, &error),
        beam_http_listener_close
      };
      if (!bound) {
        throw boost::system::system_error(error, boost::system::system_category(), "Bind Beam TCP listener");
      }
      error_code wait_error;
      event->assign(wait, wait_error);
      if (wait_error) {
        CloseHandle(wait);
        throw boost::system::system_error(wait_error, "Attach Beam TCP listener event");
      }
      this->after_bind();
      {
        std::lock_guard lock {listener_mutex};
        protocol = ipv6 ? tcp::v6() : tcp::v4();
        listener = std::move(bound);
        ready = std::move(event);
      }
      this->accept();
      if (started) {
        SimpleWeb::post(*this->io_service, [started, port] { started(port); });
      }
      if (!this->internal_io_service) {
        return;
      }

      for (std::size_t index = 1; index < this->config.thread_pool_size; ++index) {
        this->threads.emplace_back([io = this->io_service] { io->run(); });
      }
      lifecycle.unlock();
      if (this->config.thread_pool_size > 0) {
        this->io_service->run();
      }
      for (auto &thread : this->threads) {
        thread.join();
      }
    }

    void stop() noexcept {
      std::lock_guard lifecycle {this->start_stop_mutex};
      stop_requested = true;
      {
        std::lock_guard lock {listener_mutex};
        ready.reset();
        listener.reset();
      }
      if (this->internal_io_service) {
        this->io_service->stop();
      }
      SimpleWeb::LockGuard lock(this->connections->mutex);
      for (auto *connection : this->connections->set) {
        connection->close();
      }
      this->connections->set.clear();
    }

    ~ListenerServer() noexcept override {
      this->handler_runner->stop();
      stop();
    }

  protected:
    explicit ListenerServer(unsigned short port) noexcept : SimpleWeb::ServerBase<Socket>(port) {}

    template <typename Handler>
    void accept_tcp(tcp::socket &socket, Handler handler) {
      std::lock_guard lock {listener_mutex};
      if (!ready) {
        SimpleWeb::post(*this->io_service, [handler = std::move(handler)] {
          handler(boost::asio::error::operation_aborted);
        });
        return;
      }
      ready->async_wait([this, runner = this->handler_runner, &socket, handler = std::move(handler)](error_code result) {
        auto active = runner->continue_lock();
        if (!active) {
          return;
        }
        if (!result) {
          std::lock_guard lock {listener_mutex};
          if (listener) {
            int error = 0;
            const auto accepted = beam_http_listener_accept(listener.get(), &error);
            if (accepted == INVALID_SOCKET) {
              result.assign(error, boost::system::system_category());
            } else {
              socket.assign(protocol, accepted, result);
              if (result) {
                closesocket(accepted);
              }
            }
          } else {
            result = boost::asio::error::operation_aborted;
          }
        }
        handler(result);
      });
    }
  };
#else
  template <typename Socket>
  class ListenerServer : public SimpleWeb::ServerBase<Socket> {
  protected:
    explicit ListenerServer(unsigned short port) noexcept : SimpleWeb::ServerBase<Socket>(port) {}

    template <typename Handler>
    void accept_tcp(tcp::socket &socket, Handler handler) {
      this->acceptor->async_accept(socket, std::move(handler));
    }
  };
#endif

  class HttpServer : public ListenerServer<SimpleWeb::HTTP> {
  public:
    HttpServer() noexcept : ListenerServer(80) {}

  protected:
    void accept() override {
      auto connection = create_connection(*io_service);
      accept_tcp(*connection->socket, [this, connection](const error_code &error) {
        auto active = connection->handler_runner->continue_lock();
        if (!active) {
          return;
        }
        if (error != boost::asio::error::operation_aborted) {
          accept();
        }
        auto session = std::make_shared<Session>(config.max_request_streambuf_size, connection);
        if (!error) {
          error_code ignored;
          connection->socket->set_option(tcp::no_delay(true), ignored);
          read(session);
        } else if (on_error) {
          on_error(session->request, error);
        }
      });
    }
  };

#if defined(BEAM_RUST_HOST) && defined(_WIN32)
  using HttpsSocket = TlsStream;
#else
  using HttpsSocket = SimpleWeb::HTTPS;
#endif

  template <typename Socket = HttpsSocket>
  class HttpsServer : public ListenerServer<Socket> {
    using Base = ListenerServer<Socket>;

  public:
    using typename Base::Request;
    using typename Base::Response;

#if defined(BEAM_RUST_HOST) && defined(_WIN32)
    HttpsServer(const std::string &certificate, const std::string &key) :
        Base(443), certificate_path(certificate), key_path(key) {}

    std::function<bool(std::shared_ptr<Request>, const TlsStream &)> verify;
#else
    HttpsServer(const std::string &certificate, const std::string &key) :
        Base(443), context(boost::asio::ssl::context::tls_server) {
      context.set_options(boost::asio::ssl::context::no_tlsv1);
      context.set_options(boost::asio::ssl::context::no_tlsv1_1);
      context.use_certificate_chain_file(certificate);
      context.use_private_key_file(key, boost::asio::ssl::context::pem);
    }

    std::function<bool(std::shared_ptr<Request>, SSL *)> verify;
#endif
    std::function<void(std::shared_ptr<Response>, std::shared_ptr<Request>)> on_verify_failed;

  protected:
    using typename Base::Session;
#if defined(BEAM_RUST_HOST) && defined(_WIN32)
    TlsConfig context {nullptr, beam_tls_config_close};
    std::string certificate_path;
    std::string key_path;

    void after_bind() override {
      context.reset(beam_tls_config_open(certificate_path.c_str(), key_path.c_str(), bool(verify)));
      if (!context) {
        throw std::runtime_error("Unable to initialize Beam TLS certificates");
      }
    }
#else
    boost::asio::ssl::context context;

    void after_bind() override {
      if (verify) {
        using namespace boost::asio::ssl;
        context.set_verify_mode(verify_peer | verify_fail_if_no_peer_cert | verify_client_once);
        // Request a certificate in TLS. Beam checks its pairing and grants before reading HTTP.
        context.set_verify_callback([](int, verify_context &) { return true; });
      }
    }
#endif

    void accept() override {
      auto connection = this->create_connection(*this->io_service, context);
      this->accept_tcp(connection->socket->next_layer(), [this, connection](const error_code &error) {
        auto active = connection->handler_runner->continue_lock();
        if (!active) {
          return;
        }
        if (error != boost::asio::error::operation_aborted) {
          accept();
        }
        auto session = std::make_shared<Session>(this->config.max_request_streambuf_size, connection);
        if (error) {
          if (this->on_error) {
            this->on_error(session->request, error);
          }
          return;
        }
        error_code ignored;
        connection->socket->next_layer().set_option(tcp::no_delay(true), ignored);
        connection->set_timeout(this->config.timeout_request);
        auto on_handshake = [this, session](const error_code &error, std::size_t = 0) {
          session->connection->cancel_timeout();
          auto active = session->connection->handler_runner->continue_lock();
          if (!active) {
            return;
          }
          if (error) {
            if (this->on_error) {
              this->on_error(session->request, error);
            }
#if defined(BEAM_RUST_HOST) && defined(_WIN32)
          } else if (verify && !verify(session->request, *session->connection->socket)) {
#else
          } else if (verify && !verify(session->request, session->connection->socket->native_handle())) {
#endif
            this->write(session, on_verify_failed);
          } else {
            this->read(session);
          }
        };
#if defined(BEAM_RUST_HOST) && defined(_WIN32)
        connection->socket->async_handshake(std::move(on_handshake));
#else
        connection->socket->async_handshake(boost::asio::ssl::stream_base::server, std::move(on_handshake));
#endif
      });
    }
  };
}  // namespace beam::web
