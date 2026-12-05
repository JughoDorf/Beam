#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include <boost/asio/compose.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/write.hpp>

namespace beam::web {
  extern "C" {
    struct beam_tls_config;
    struct beam_tls_connection;
    beam_tls_config *beam_tls_config_open(const char *certificate, const char *key, bool device_port);
    void beam_tls_config_close(beam_tls_config *config);
    beam_tls_connection *beam_tls_connection_open(const beam_tls_config *config);
    void beam_tls_connection_close(beam_tls_connection *connection);
    std::uint8_t beam_tls_state(const beam_tls_connection *connection);
    void beam_tls_receive(beam_tls_connection *connection, const void *input, std::size_t size);
    int beam_tls_drain(beam_tls_connection *connection, void *output, std::size_t size);
    int beam_tls_read(beam_tls_connection *connection, void *output, std::size_t size);
    int beam_tls_write(beam_tls_connection *connection, const void *input, std::size_t size);
    const unsigned char *beam_tls_peer_certificate(const beam_tls_connection *connection, std::size_t *size);
    void beam_tls_shutdown(beam_tls_connection *connection);
  }

  using TlsConfig = std::unique_ptr<beam_tls_config, decltype(&beam_tls_config_close)>;

  // Simple-Web-Server schedules one handshake or HTTP read/write at a time
  // per connection. Asio drives the socket. Rust owns the TLS state and keys.
  class TlsStream {
    using Socket = boost::asio::ip::tcp::socket;
    using Buffer = std::array<char, 17 * 1024>;
    using Error = boost::system::error_code;
    static constexpr std::uint8_t wants_write = 1;
    static constexpr std::uint8_t handshaking = 2;
    static constexpr std::uint8_t failed = 4;
    static constexpr int needs_input = -2;

    Socket socket;
    const TlsConfig &context;
    std::unique_ptr<beam_tls_connection, decltype(&beam_tls_connection_close)> tls {nullptr, beam_tls_connection_close};
    std::unique_ptr<Buffer> wire;

    enum class Kind { handshake, read, write };
    enum class Phase { starting, ready, receiving, sending };

    struct Operation {
      TlsStream &stream;
      Kind kind;
      boost::asio::mutable_buffer plaintext_in {};
      boost::asio::const_buffer plaintext_out {};
      Phase phase = Phase::starting;
      int written = 0;

      template<class Self>
      void operator()(Self &self, Error error = {}, std::size_t bytes = 0) {
        namespace asio = boost::asio;
        auto &socket = stream.socket;
        if (phase == Phase::starting) {
          phase = Phase::ready;
          asio::post(std::move(self));
          return;
        }
        if (error || !stream.tls) {
          self.complete(error ? error : asio::error::fault, 0);
          return;
        }
        auto *tls = stream.tls.get();
        auto &wire = *stream.wire;
        if (phase == Phase::receiving) {
          beam_tls_receive(tls, wire.data(), bytes);
        }

        auto state = beam_tls_state(tls);
        if (kind == Kind::write && !written && !(state & (wants_write | failed))) {
          if (!plaintext_out.size()) {
            self.complete({}, 0);
            return;
          }
          written = beam_tls_write(tls, plaintext_out.data(), plaintext_out.size());
          if (written <= 0) {
            self.complete(asio::error::fault, 0);
            return;
          }
          state = beam_tls_state(tls);
        }
        if (state & wants_write) {
          const auto size = beam_tls_drain(tls, wire.data(), wire.size());
          if (size <= 0) {
            self.complete(asio::error::fault, 0);
            return;
          }
          phase = Phase::sending;
          asio::async_write(socket, asio::buffer(wire.data(), static_cast<std::size_t>(size)), std::move(self));
          return;
        }
        if (state & failed) {
          self.complete(asio::error::fault, 0);
          return;
        }
        if (kind == Kind::write) {
          self.complete({}, written);
          return;
        }
        if (kind == Kind::handshake && !(state & handshaking)) {
          self.complete({}, 0);
          return;
        }
        if (kind == Kind::read) {
          if (!plaintext_in.size()) {
            self.complete({}, 0);
            return;
          }
          const auto size = beam_tls_read(tls, plaintext_in.data(), plaintext_in.size());
          if (size != needs_input) {
            const Error result = size > 0 ? Error {} : size == 0
              ? Error {asio::error::eof} : Error {asio::error::fault};
            self.complete(result, size > 0 ? size : 0);
            return;
          }
        }
        phase = Phase::receiving;
        socket.async_read_some(asio::buffer(wire), std::move(self));
      }
    };

    template<class View, class Buffers>
    static View first_buffer(const Buffers &buffers) {
      for (auto it = boost::asio::buffer_sequence_begin(buffers), end = boost::asio::buffer_sequence_end(buffers); it != end; ++it) {
        const View view {*it};
        if (view.size()) {
          return view;
        }
      }
      return {};
    }

    template<class Token>
    auto compose(Operation op, Token &token) {
      return boost::asio::async_compose<Token, void(Error, std::size_t)>(std::move(op), token, socket);
    }

  public:
    using executor_type = Socket::executor_type;
    using lowest_layer_type = Socket::lowest_layer_type;

    TlsStream(boost::asio::io_context &io, const TlsConfig &config) : socket(io), context(config) {}

    ~TlsStream() {
      if (!tls || !socket.is_open() || (beam_tls_state(tls.get()) & (handshaking | failed))) {
        return;
      }
      beam_tls_shutdown(tls.get());
      const auto size = beam_tls_drain(tls.get(), wire->data(), wire->size());
      if (size > 0) {
        Error ignored;
        socket.non_blocking(true, ignored);
        if (!ignored) {
          socket.write_some(boost::asio::buffer(wire->data(), static_cast<std::size_t>(size)), ignored);
        }
      }
    }

    executor_type get_executor() noexcept { return socket.get_executor(); }
    Socket &next_layer() noexcept { return socket; }
    lowest_layer_type &lowest_layer() noexcept { return socket.lowest_layer(); }
    const lowest_layer_type &lowest_layer() const noexcept { return socket.lowest_layer(); }

    const unsigned char *peer_certificate(std::size_t &size) const noexcept {
      return beam_tls_peer_certificate(tls.get(), &size);
    }

    template<class Token>
    auto async_handshake(Token &&token) {
      tls.reset(beam_tls_connection_open(context.get()));
      if (tls) {
        wire = std::make_unique_for_overwrite<Buffer>();
      }
      return compose({*this, Kind::handshake}, token);
    }

    template<class MutableBuffers, class Token>
    auto async_read_some(const MutableBuffers &buffers, Token &&token) {
      return compose({*this, Kind::read, first_buffer<boost::asio::mutable_buffer>(buffers)}, token);
    }

    template<class ConstBuffers, class Token>
    auto async_write_some(const ConstBuffers &buffers, Token &&token) {
      return compose({*this, Kind::write, {}, first_buffer<boost::asio::const_buffer>(buffers)}, token);
    }
  };
}  // namespace beam::web
