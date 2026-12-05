/**
 * @file src/rtsp.cpp
 * @brief Definitions for RTSP streaming.
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

extern "C" {
#include <moonlight-common-c/src/Limelight-internal.h>
#ifndef BEAM_RUST_HOST
#include <moonlight-common-c/src/Rtsp.h>
#endif
}

// standard includes
#include <array>
#include <cctype>
#include <format>
#include <initializer_list>
#include <new>
#include <set>
#include <unordered_map>
#include <utility>

// lib includes
#include <boost/asio.hpp>
#include <boost/bind.hpp>

// local includes
#include "config.h"
#include "globals.h"
#include "input.h"
#include "logging.h"
#include "network.h"
#include "nvhttp.h"
#include "rtsp.h"
#include "stream.h"
#include "sync.h"
#include "video.h"
#ifdef BEAM_RUST_HOST
  #include "beam/auto_tune.h"
  #include "beam/pending_launch.h"
  #include "beam/rtsp_rust.h"
#endif

namespace asio = boost::asio;

using asio::ip::tcp;
using asio::ip::udp;

using namespace std::literals;

namespace rtsp_stream {
#ifndef BEAM_RUST_HOST
  void free_msg(PRTSP_MESSAGE msg) {
    freeMessage(msg);

    delete msg;
  }

#pragma pack(push, 1)

  struct encrypted_rtsp_header_t {
    // We set the MSB in encrypted RTSP messages to allow format-agnostic
    // parsing code to be able to tell encrypted from plaintext messages.
    static constexpr std::uint32_t ENCRYPTED_MESSAGE_TYPE_BIT = 0x80000000;

    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }

    std::uint32_t payload_length() {
      return util::endian::big<std::uint32_t>(typeAndLength) & ~ENCRYPTED_MESSAGE_TYPE_BIT;
    }

    bool is_encrypted() {
      return !!(util::endian::big<std::uint32_t>(typeAndLength) & ENCRYPTED_MESSAGE_TYPE_BIT);
    }

    // This field is the length of the payload + ENCRYPTED_MESSAGE_TYPE_BIT in big-endian
    std::uint32_t typeAndLength;

    // This field is the number used to initialize the bottom 4 bytes of the AES IV in big-endian
    std::uint32_t sequenceNumber;

    // This field is the AES GCM authentication tag
    std::uint8_t tag[16];
  };

#pragma pack(pop)
  using msg_t = util::safe_ptr<RTSP_MESSAGE, free_msg>;
  struct response_header {
    const char *name;
    const char *value;
  };
#else
  using beam::rtsp::response_header;
#endif

  class rtsp_server_t;

  struct request_t {
    std::string_view command, target, host, payload;
    int sequence;
  };
#ifdef BEAM_RUST_HOST
  boost::asio::ip::address endpoint_address(const beam::rtsp::address &address) {
    if (address.ipv6) {
      boost::asio::ip::address_v6::bytes_type bytes;
      std::copy_n(address.bytes, bytes.size(), bytes.begin());
      return boost::asio::ip::address_v6 {bytes, address.scope};
    }
    boost::asio::ip::address_v4::bytes_type bytes;
    std::copy_n(address.bytes, bytes.size(), bytes.begin());
    return boost::asio::ip::address_v4 {bytes};
  }
  struct connection_t {
    beam::rtsp::reply *reply;
    boost::asio::ip::address peer, local;
  };
  const auto &remote_address(connection_t &connection) { return connection.peer; }
  const auto &local_address(connection_t &connection) { return connection.local; }
#else
  using connection_t = tcp::socket;
  auto remote_address(connection_t &connection) { return connection.remote_endpoint().address(); }
  auto local_address(connection_t &connection) { return connection.local_endpoint().address(); }
#endif
  using cmd_func_t = std::function<void(rtsp_server_t *server, connection_t &, launch_session_t &, const request_t &)>;

  void cmd_not_found(connection_t &sock, launch_session_t &, const request_t &req);
  void respond(connection_t &sock, launch_session_t &session, int statuscode, const char *status_msg,
    int seqn, std::string_view payload = {}, std::initializer_list<response_header> headers = {});

#ifndef BEAM_RUST_HOST
  using request_handler_t = std::function<void(tcp::socket &, launch_session_t &, const request_t &)>;
  class socket_t: public std::enable_shared_from_this<socket_t> {
  public:
    socket_t(boost::asio::io_context &io_context, request_handler_t &&handle_data_fn):
        handle_data_fn {std::move(handle_data_fn)},
        sock {io_context} {
    }

    /**
     * @brief Queue an asynchronous read to begin the next message.
     */
    void read() {
      if (begin == std::end(msg_buf) || (session->rtsp_cipher && begin + sizeof(encrypted_rtsp_header_t) >= std::end(msg_buf))) {
        BOOST_LOG(error) << "RTSP: read(): Exceeded maximum rtsp packet size: "sv << msg_buf.size();

        respond(sock, *session, 400, "BAD REQUEST", -1);

        boost::system::error_code ec;
        sock.close(ec);

        return;
      }

      if (session->rtsp_cipher) {
        // For encrypted RTSP, we will read the the entire header first
        boost::asio::async_read(sock, boost::asio::buffer(begin, sizeof(encrypted_rtsp_header_t)), boost::bind(&socket_t::handle_read_encrypted_header, shared_from_this(), boost::asio::placeholders::error, boost::asio::placeholders::bytes_transferred));
      } else {
        sock.async_read_some(
          boost::asio::buffer(begin, (std::size_t) (std::end(msg_buf) - begin)),
          boost::bind(
            &socket_t::handle_read_plaintext,
            shared_from_this(),
            boost::asio::placeholders::error,
            boost::asio::placeholders::bytes_transferred
          )
        );
      }
    }

    /**
     * @brief Handle the initial read of the header of an encrypted message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void handle_read_encrypted_header(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_read_encrypted_header(): Handle read of size: "sv << bytes << " bytes"sv;

      auto sock_close = util::fail_guard([&socket]() {
        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_read_encrypted_header(): Couldn't close tcp socket: "sv << ec.message();
        }
      });

      if (ec || bytes < sizeof(encrypted_rtsp_header_t)) {
        BOOST_LOG(error) << "RTSP: handle_read_encrypted_header(): Couldn't read from tcp socket: "sv << ec.message();

        respond(socket->sock, *socket->session, 400, "BAD REQUEST", -1);
        return;
      }

      auto header = (encrypted_rtsp_header_t *) socket->begin;
      if (!header->is_encrypted()) {
        BOOST_LOG(error) << "RTSP: handle_read_encrypted_header(): Rejecting unencrypted RTSP message"sv;

        respond(socket->sock, *socket->session, 400, "BAD REQUEST", -1);
        return;
      }

      auto payload_length = header->payload_length();

      // Check if we have enough space to read this message
      if (socket->begin + sizeof(*header) + payload_length >= std::end(socket->msg_buf)) {
        BOOST_LOG(error) << "RTSP: handle_read_encrypted_header(): Exceeded maximum rtsp packet size: "sv << socket->msg_buf.size();

        respond(socket->sock, *socket->session, 400, "BAD REQUEST", -1);
        return;
      }

      sock_close.disable();

      // Read the remainder of the header and full encrypted payload
      boost::asio::async_read(socket->sock, boost::asio::buffer(socket->begin + bytes, payload_length), boost::bind(&socket_t::handle_read_encrypted_message, socket->shared_from_this(), boost::asio::placeholders::error, boost::asio::placeholders::bytes_transferred));
    }

    /**
     * @brief Handle the final read of the content of an encrypted message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void handle_read_encrypted_message(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_read_encrypted(): Handle read of size: "sv << bytes << " bytes"sv;

      auto sock_close = util::fail_guard([&socket]() {
        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_read_encrypted_message(): Couldn't close tcp socket: "sv << ec.message();
        }
      });

      auto header = (encrypted_rtsp_header_t *) socket->begin;
      auto payload_length = header->payload_length();
      auto seq = util::endian::big<std::uint32_t>(header->sequenceNumber);

      if (ec || bytes < payload_length) {
        BOOST_LOG(error) << "RTSP: handle_read_encrypted(): Couldn't read from tcp socket: "sv << ec.message();

        respond(socket->sock, *socket->session, 400, "BAD REQUEST", -1);
        return;
      }

      // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
      // Section 8.2.1. The sequence number is our "invocation" field and the 'RC' in the
      // high bytes is the "fixed" field. Because each client provides their own unique
      // key, our values in the fixed field need only uniquely identify each independent
      // use of the client's key with AES-GCM in our code.
      //
      // The sequence number is 32 bits long which allows for 2^32 RTSP messages to be
      // received from each client before the IV repeats.
      crypto::aes_t iv(12);
      std::copy_n((uint8_t *) &seq, sizeof(seq), std::begin(iv));
      iv[10] = 'C';  // Client originated
      iv[11] = 'R';  // RTSP

      std::vector<uint8_t> plaintext;
      if (socket->session->rtsp_cipher->decrypt(std::string_view {(const char *) header->tag, sizeof(header->tag) + bytes}, plaintext, &iv)) {
        BOOST_LOG(error) << "Failed to verify RTSP message tag"sv;

        respond(socket->sock, *socket->session, 400, "BAD REQUEST", -1);
        return;
      }

      msg_t req {new msg_t::element_type {}};
      if (auto status = parseRtspMessage(req.get(), (char *) plaintext.data(), plaintext.size())) {
        BOOST_LOG(error) << "Malformed RTSP message: ["sv << status << ']';

        respond(socket->sock, *socket->session, 400, "BAD REQUEST", -1);
        return;
      }

      sock_close.disable();

      socket->handle_data(std::move(req));
    }

    /**
     * @brief Queue an asynchronous read of the payload portion of a plaintext message.
     */
    void read_plaintext_payload() {
      if (begin == std::end(msg_buf)) {
        BOOST_LOG(error) << "RTSP: read_plaintext_payload(): Exceeded maximum rtsp packet size: "sv << msg_buf.size();

        respond(sock, *session, 400, "BAD REQUEST", -1);

        boost::system::error_code ec;
        sock.close(ec);

        return;
      }

      sock.async_read_some(
        boost::asio::buffer(begin, (std::size_t) (std::end(msg_buf) - begin)),
        boost::bind(
          &socket_t::handle_plaintext_payload,
          shared_from_this(),
          boost::asio::placeholders::error,
          boost::asio::placeholders::bytes_transferred
        )
      );
    }

    /**
     * @brief Handle the read of the payload portion of a plaintext message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void handle_plaintext_payload(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_plaintext_payload(): Handle read of size: "sv << bytes << " bytes"sv;

      auto sock_close = util::fail_guard([&socket]() {
        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_plaintext_payload(): Couldn't close tcp socket: "sv << ec.message();
        }
      });

      if (ec) {
        BOOST_LOG(error) << "RTSP: handle_plaintext_payload(): Couldn't read from tcp socket: "sv << ec.message();

        return;
      }

      auto end = socket->begin + bytes;
      msg_t req {new msg_t::element_type {}};
      if (auto status = parseRtspMessage(req.get(), socket->msg_buf.data(), (std::size_t) (end - socket->msg_buf.data()))) {
        BOOST_LOG(error) << "Malformed RTSP message: ["sv << status << ']';

        respond(socket->sock, *socket->session, 400, "BAD REQUEST", -1);
        return;
      }

      sock_close.disable();

      auto fg = util::fail_guard([&socket]() {
        socket->read_plaintext_payload();
      });

      auto content_length = 0;
      for (auto option = req->options; option != nullptr; option = option->next) {
        if ("Content-length"sv == option->option) {
          BOOST_LOG(debug) << "Found Content-Length: "sv << option->content << " bytes"sv;

          // If content_length > bytes read, then we need to store current data read,
          // to be appended by the next read.
          std::string_view content {option->content};
          auto begin = std::find_if(std::begin(content), std::end(content), [](auto ch) {
            return (bool) std::isdigit(ch);
          });

          content_length = util::from_chars(begin, std::end(content));
          break;
        }
      }

      if (end - socket->crlf >= content_length) {
        if (end - socket->crlf > content_length) {
          BOOST_LOG(warning) << "(end - socket->crlf) > content_length -- "sv << (std::size_t) (end - socket->crlf) << " > "sv << content_length;
        }

        fg.disable();
        socket->handle_data(std::move(req));
      }

      socket->begin = end;
    }

    /**
     * @brief Handle the read of the header portion of a plaintext message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void handle_read_plaintext(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_read_plaintext(): Handle read of size: "sv << bytes << " bytes"sv;

      if (ec) {
        BOOST_LOG(error) << "RTSP: handle_read_plaintext(): Couldn't read from tcp socket: "sv << ec.message();

        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_read_plaintext(): Couldn't close tcp socket: "sv << ec.message();
        }

        return;
      }

      auto fg = util::fail_guard([&socket]() {
        socket->read();
      });

      auto begin = std::max(socket->begin - 4, socket->begin);
      auto buf_size = bytes + (begin - socket->begin);
      auto end = begin + buf_size;

      constexpr auto needle = "\r\n\r\n"sv;

      auto it = std::search(begin, begin + buf_size, std::begin(needle), std::end(needle));
      if (it == end) {
        socket->begin = end;

        return;
      }

      // Emulate read completion for payload data
      socket->begin = it + needle.size();
      socket->crlf = socket->begin;
      buf_size = end - socket->begin;

      fg.disable();
      handle_plaintext_payload(socket, ec, buf_size);
    }

    void handle_data(msg_t &&req) {
      if (req->type != TYPE_REQUEST) return;
      std::string_view host;
      for (auto option = req->options; option != nullptr; option = option->next) {
        if ("Host"sv == option->option) host = option->content;
      }
      handle_data_fn(sock, *session, {req->message.request.command, req->message.request.target, host,
        {req->payload, static_cast<std::size_t>(req->payloadLength)}, req->sequenceNumber});
    }
    request_handler_t handle_data_fn;

    tcp::socket sock;

    std::array<char, 2048> msg_buf;

    char *crlf;
    char *begin = msg_buf.data();

    std::shared_ptr<launch_session_t> session;
  };
#endif

  class rtsp_server_t {
  public:
    ~rtsp_server_t() {
      clear();
    }

    int bind(net::af_e af, std::uint16_t port, boost::system::error_code &ec) {
#ifdef BEAM_RUST_HOST
      const auto result = beam::rtsp::beam_rtsp_server_bind(listener.get(), af == net::IPV4, port);
      if (result == 0) return 0;
      ec.assign(result, boost::system::system_category());
      return -1;
#else
      acceptor.open(af == net::IPV4 ? tcp::v4() : tcp::v6(), ec);
      if (ec) {
        return -1;
      }

      acceptor.set_option(boost::asio::socket_base::reuse_address {true});

      acceptor.bind(tcp::endpoint(af == net::IPV4 ? tcp::v4() : tcp::v6(), port), ec);
      if (ec) {
        return -1;
      }

      acceptor.listen(4096, ec);
      if (ec) {
        return -1;
      }

      next_socket = std::make_shared<socket_t>(io_context, [this](tcp::socket &sock, launch_session_t &session, const request_t &msg) {
        handle_msg(sock, session, msg);
      });

      acceptor.async_accept(next_socket->sock, [this](const auto &ec) {
        handle_accept(ec);
      });

      return 0;
#endif
    }

    void handle_msg(connection_t &sock, launch_session_t &session, const request_t &req) {
      auto func = _map_cmd_cb.find(req.command);
      if (func != std::end(_map_cmd_cb)) {
        func->second(this, sock, session, req);
      } else {
        cmd_not_found(sock, session, req);
      }

#ifndef BEAM_RUST_HOST
      boost::system::error_code ec;
      sock.shutdown(boost::asio::socket_base::shutdown_type::shutdown_both, ec);
#endif
    }

#ifndef BEAM_RUST_HOST
    void handle_accept(const boost::system::error_code &ec) {
      if (ec) {
        BOOST_LOG(error) << "Couldn't accept incoming connections: "sv << ec.message();

        // Stop server
        clear();
        return;
      }

      auto socket = std::move(next_socket);

      auto launch_session {launch_event.view(0s)};
      if (launch_session) {
        // Associate the current RTSP session with this socket and start reading
        socket->session = launch_session;
        socket->read();
      } else {
        // This can happen due to normal things like port scanning, so let's not make these visible by default
        BOOST_LOG(debug) << "No pending session for incoming RTSP connection"sv;

        // If there is no session pending, close the connection immediately
        boost::system::error_code ec;
        socket->sock.close(ec);
      }

      // Queue another asynchronous accept for the next incoming connection
      next_socket = std::make_shared<socket_t>(io_context, [this](tcp::socket &sock, launch_session_t &session, const request_t &msg) {
        handle_msg(sock, session, msg);
      });
      acceptor.async_accept(next_socket->sock, [this](const auto &ec) {
        handle_accept(ec);
      });
    }
#endif

    void map(const std::string_view &type, cmd_func_t cb) {
      _map_cmd_cb.emplace(type, std::move(cb));
    }

    /**
     * @brief Launch a new streaming session.
     * @note If the client does not begin streaming within the ping_timeout,
     *       the session will be discarded.
     * @param launch_session Streaming session information.
     */
    bool session_raise(std::shared_ptr<launch_session_t> launch_session) {
#ifdef BEAM_RUST_HOST
      if (!pending_launch.raise(std::move(launch_session), config::stream.ping_timeout)) {
        return false;
      }
      beam::rtsp::beam_rtsp_server_wake(listener.get());
#else
      std::lock_guard lock {launch_mutex};
      if (!launch_reserved || launch_event.view(0s)) {
        return false;
      }

      // Raise the new launch session to prepare for the RTSP handshake
      const auto launch_id = launch_session->id;
      launch_event.raise(std::move(launch_session));

      // Arm the timer to expire this launch session if the client times out
      raised_timer.expires_after(config::stream.ping_timeout);
      raised_timer.async_wait([this, launch_id](const boost::system::error_code &ec) {
        if (!ec) {
          std::lock_guard lock {launch_mutex};
          auto pending = launch_event.view(0s);
          if (!pending || pending->id != launch_id) return;
          launch_event.pop(0s);
          BOOST_LOG(debug) << "Event timeout: "sv << pending->unique_id;
        }
      });
#endif
      return true;
    }

    /**
     * @brief Clear state for the oldest launch session.
     * @param launch_session_id The ID of the session to clear.
     */
    void session_clear(uint32_t launch_session_id) {
#ifdef BEAM_RUST_HOST
      pending_launch.clear(launch_session_id);
#else
      std::lock_guard lock {launch_mutex};
      auto launch_session = launch_event.view(0s);
      if (launch_session && launch_session->id == launch_session_id) {
        raised_timer.cancel();
        launch_event.pop(0s);
      }
#endif
    }

    /**
     * @brief Get the number of active sessions.
     * @return Count of active sessions.
     */
    int session_count() {
#ifdef BEAM_RUST_HOST
      return beam::rtsp::beam_rtsp_sessions_count(sessions.get());
#else
      auto lg = _session_slots.lock();
      return _session_slots->size();
#endif
    }

    bool reserve_launch() {
#ifdef BEAM_RUST_HOST
      return pending_launch.reserve();
#else
      std::lock_guard lock {launch_mutex};
      if (launch_reserved || launch_event.view(0s)) return false;
      launch_reserved = true;
      return true;
#endif
    }

    void release_launch() {
#ifdef BEAM_RUST_HOST
      pending_launch.release();
#else
      std::lock_guard lock {launch_mutex};
      launch_reserved = false;
#endif
    }

#ifdef BEAM_RUST_HOST
    beam::rtsp::announce_result begin_announce(std::uint32_t id) {
      return pending_launch.begin_announce(id);
    }

    void finish_announce(std::uint32_t id, bool started) {
      pending_launch.finish_announce(id, started);
    }
#endif

    /**
     * @brief Clear launch sessions.
     * @param all If true, clear all sessions. Otherwise, only clear timed out and stopped sessions.
     * @examples
     * clear(false);
     * @examples_end
     */
    void clear(bool all = true) {
#ifdef BEAM_RUST_HOST
      beam::rtsp::beam_rtsp_sessions_clear(sessions.get(), all);
#else
      auto lg = _session_slots.lock();

      for (auto i = _session_slots->begin(); i != _session_slots->end();) {
        auto &slot = *(*i);
        if (all || stream::session::state(slot) == stream::session::state_e::STOPPING) {
          stream::session::stop(slot);
          stream::session::join(slot);

          i = _session_slots->erase(i);
        } else {
          i++;
        }
      }
#endif
    }

    /**
     * @brief Inserts the provided session into the set of sessions.
     * @param session The session to insert.
     */
    void insert(const std::shared_ptr<stream::session_t> &session) {
#ifdef BEAM_RUST_HOST
      auto owner = std::make_unique<media_ptr>(session);
      const auto count = beam::rtsp::beam_rtsp_sessions_insert(sessions.get(),
        reinterpret_cast<std::uintptr_t>(session.get()), owner.release(),
        beam::server_info::view(stream::session::uuid(*session)),
        beam::server_info::view(stream::session::channel(*session)));
      beam::rtsp::beam_rtsp_server_wake(listener.get());
#else
      auto lg = _session_slots.lock();
      _session_slots->emplace(session);
      const auto count = _session_slots->size();
#endif
      BOOST_LOG(info) << "New streaming session started [active sessions: "sv << count << ']';
    }

#ifdef BEAM_RUST_HOST
    void wake_session_cleanup() {
      beam::rtsp::beam_rtsp_server_wake(listener.get());
    }

    int run() {
      const auto broadcast_shutdown = mail::man->event<bool>(mail::broadcast_shutdown);
      runtime_context context {this, broadcast_shutdown};
      static const beam::rtsp::server_callbacks callbacks {
        acquire_native, release_native, dispatch_native, maintain_native, cleanup_native
      };
      return beam::rtsp::beam_rtsp_server_run(listener.get(), &context, &callbacks);
    }
#else
    void iterate() {
      // If we have a session, we will return to the server loop every
      // 500ms to allow session cleanup to happen.
      if (session_count() > 0) {
        io_context.run_one_for(500ms);
      } else {
        io_context.run_one();
      }
    }
#endif

    /**
     * @brief Stop the RTSP server.
     */
    void stop() {
#ifdef BEAM_RUST_HOST
      beam::rtsp::beam_rtsp_server_stop(listener.get());
#else
      acceptor.close();
      io_context.stop();
      clear();
#endif
    }

    std::vector<std::shared_ptr<stream::session_t>> find_sessions(std::string_view uuid) {
#ifdef BEAM_RUST_HOST
      std::vector<media_ptr> result;
      const beam::rtsp::session_query query {beam::server_info::view(uuid)};
      beam::rtsp::beam_rtsp_sessions_visit(sessions.get(), &query, &result,
        [](void *output, void *owner, const char *, std::size_t) noexcept {
          static_cast<decltype(result) *>(output)->push_back(*static_cast<media_ptr *>(owner));
          return true;
        });
      return result;
#else
      auto lg = _session_slots.lock();
      std::vector<std::shared_ptr<stream::session_t>> sessions;
      for (const auto &slot : *_session_slots) {
        if (slot && stream::session::uuid_match(*slot, uuid)) sessions.push_back(slot);
      }
      return sessions;
#endif
    }

    std::shared_ptr<stream::session_t>
    find_session(const std::string_view& uuid) {
#ifdef BEAM_RUST_HOST
      return query_first({beam::server_info::view(uuid)});
#else
      auto lg = _session_slots.lock();

      for (auto &slot : *_session_slots) {
        if (slot && stream::session::uuid_match(*slot, uuid)) {
          return slot;
        }
      }

      return nullptr;
#endif
    }

#ifdef BEAM_RUST_HOST
    std::shared_ptr<stream::session_t> find_channel_session(std::string_view uuid, std::string_view channel) {
      return query_first({beam::server_info::view(uuid), beam::server_info::view(channel), true});
    }
#endif

    std::list<std::string>
    get_all_session_uuids() {
      std::list<std::string> uuids;
#ifdef BEAM_RUST_HOST
      beam::rtsp::beam_rtsp_sessions_visit(sessions.get(), nullptr, &uuids,
        [](void *output, void *, const char *uuid, std::size_t length) noexcept {
          static_cast<decltype(uuids) *>(output)->emplace_back(uuid, length);
          return true;
        });
#else
      auto lg = _session_slots.lock();
      for (auto &slot : *_session_slots) {
        if (slot) {
          uuids.emplace_back(stream::session::uuid(*slot));
        }
      }
#endif
      return uuids;
    }

  private:
#ifdef BEAM_RUST_HOST
    using launch_ptr = std::shared_ptr<launch_session_t>;
    using media_ptr = std::shared_ptr<stream::session_t>;

    media_ptr query_first(const beam::rtsp::session_query &query) {
      media_ptr result;
      beam::rtsp::beam_rtsp_sessions_visit(sessions.get(), &query, &result,
        [](void *output, void *owner, const char *, std::size_t) noexcept {
          *static_cast<media_ptr *>(output) = *static_cast<media_ptr *>(owner);
          return false;
        });
      return result;
    }

    static constexpr beam::rtsp::session_operations media_operations {
      [](void *owner) noexcept { delete static_cast<media_ptr *>(owner); },
      [](void *owner) noexcept {
        return stream::session::state(**static_cast<media_ptr *>(owner)) == stream::session::state_e::STOPPING;
      },
      [](void *owner) noexcept {
        auto &session = **static_cast<media_ptr *>(owner);
        stream::session::stop(session);
        stream::session::join(session);
      }
    };

    struct runtime_context {
      rtsp_server_t *server;
      decltype(mail::man->event<bool>(mail::broadcast_shutdown)) broadcast_shutdown;
    };

    static bool acquire_native(void *opaque, beam::rtsp::launch_lease *lease) noexcept {
      auto &ctx = *static_cast<runtime_context *>(opaque);
      auto launch = ctx.server->pending_launch.view();
      if (!launch) return false;
      lease->encrypted = launch->rtsp_encrypted;
      if (lease->encrypted) {
        if (launch->gcm_key.size() != sizeof(lease->key)) return false;
        std::copy_n(launch->gcm_key.data(), sizeof(lease->key), lease->key);
      }
      lease->owner = new (std::nothrow) launch_ptr(std::move(launch));
      return lease->owner != nullptr;
    }

    static void release_native(void *owner) noexcept {
      delete static_cast<launch_ptr *>(owner);
    }

    static void dispatch_native(void *opaque, void *owner, const beam::rtsp::address *peer,
      const beam::rtsp::address *local, const char *buffer, const beam::rtsp::request *request,
      beam::rtsp::reply *reply) noexcept {
      try {
        auto &ctx = *static_cast<runtime_context *>(opaque);
        auto &session = **static_cast<launch_ptr *>(owner);
        connection_t connection {reply, endpoint_address(*peer), endpoint_address(*local)};
        if (request == nullptr) {
          respond(connection, session, 400, "BAD REQUEST", -1);
          return;
        }
        const auto field = [&](beam::rtsp::span span) -> std::string_view {
          return {buffer + span.offset, span.length};
        };
        ctx.server->handle_msg(connection, session,
          {field(request->command), field(request->target), field(request->host), field(request->payload), request->sequence});
      } catch (const std::exception &exception) {
        BOOST_LOG(error) << "RTSP request handler failed: "sv << exception.what();
      } catch (...) {
        BOOST_LOG(error) << "RTSP request handler failed"sv;
      }
    }

    // Rust calls this from its blocking worker. Non-mutating RTSP requests
    // use the launch snapshot while the session registry retires media.
    static std::uint32_t maintain_native(void *opaque) noexcept {
      try {
        auto &ctx = *static_cast<runtime_context *>(opaque);
        ctx.server->clear(ctx.broadcast_shutdown->peek());
        const auto expiry = ctx.server->pending_launch.wait_ms();
        return ctx.server->session_count() > 0 ? std::min(expiry, 500u) : expiry;
      } catch (...) {
        BOOST_LOG(error) << "RTSP session cleanup failed"sv;
        return 500;
      }
    }

    static void cleanup_native(void *opaque) noexcept {
      auto &ctx = *static_cast<runtime_context *>(opaque);
      ctx.server->clear();
    }
#endif

    std::unordered_map<std::string_view, cmd_func_t> _map_cmd_cb;

#ifdef BEAM_RUST_HOST
    std::unique_ptr<beam::rtsp::sessions, decltype(&beam::rtsp::beam_rtsp_sessions_free)> sessions {
      beam::rtsp::beam_rtsp_sessions_new(&media_operations), beam::rtsp::beam_rtsp_sessions_free
    };
    std::unique_ptr<beam::rtsp::listener, decltype(&beam::rtsp::beam_rtsp_server_free)> listener {
      beam::rtsp::beam_rtsp_server_new(), beam::rtsp::beam_rtsp_server_free
    };
    beam::rtsp::pending_launch_t pending_launch;
#else
    sync_util::sync_t<std::set<std::shared_ptr<stream::session_t>>> _session_slots;
    boost::asio::io_context io_context;
    tcp::acceptor acceptor {io_context};
    safe::event_t<std::shared_ptr<launch_session_t>> launch_event;
    std::mutex launch_mutex;
    bool launch_reserved = false;
    boost::asio::steady_timer raised_timer {io_context};
    std::shared_ptr<socket_t> next_socket;
#endif
  };

  rtsp_server_t server {};

  launch_reservation_t::launch_reservation_t(): acquired {server.reserve_launch()} {}

  launch_reservation_t::~launch_reservation_t() {
    if (acquired) server.release_launch();
  }

  bool launch_reservation_t::raise(std::shared_ptr<launch_session_t> session) const {
    return acquired && server.session_raise(std::move(session));
  }

  void launch_session_clear(uint32_t launch_session_id) {
    server.session_clear(launch_session_id);
  }

  int session_count() {
    // Ensure session_count is up-to-date
    server.clear(false);

    return server.session_count();
  }

  int session_count_snapshot() {
#ifdef BEAM_RUST_HOST
    return server.session_count();
#else
    return session_count();
#endif
  }

#ifdef BEAM_RUST_HOST
  void wake_session_cleanup() {
    server.wake_session_cleanup();
  }
#endif

  std::shared_ptr<stream::session_t> find_session(const std::string_view& uuid) {
    return server.find_session(uuid);
  }

  std::vector<std::shared_ptr<stream::session_t>> find_sessions(std::string_view uuid) {
    return server.find_sessions(uuid);
  }

  std::shared_ptr<stream::session_t> find_channel_session(std::string_view uuid, std::string_view channel) {
#ifdef BEAM_RUST_HOST
    return server.find_channel_session(uuid, channel);
#else
    for (const auto &session : find_sessions(uuid)) {
      if (stream::session::channel_match(*session, channel)) return session;
    }
    return {};
#endif
  }

  std::list<std::string> get_all_session_uuids() {
    return server.get_all_session_uuids();
  }

  void terminate_sessions() {
    server.clear(true);
  }

#ifndef BEAM_RUST_HOST
  int send(connection_t &sock, const std::string_view &sv) {
    std::size_t bytes_send = 0;

    while (bytes_send != sv.size()) {
      boost::system::error_code ec;
      bytes_send += sock.send(boost::asio::buffer(sv.substr(bytes_send)), 0, ec);

      if (ec) {
        BOOST_LOG(error) << "RTSP: Couldn't send data over tcp socket: "sv << ec.message();
        return -1;
      }
    }

    return 0;
  }
#endif

#ifdef BEAM_RUST_HOST
  void respond(connection_t &sock, launch_session_t &session, int statuscode, const char *status_msg,
    int seqn, std::string_view payload, std::initializer_list<response_header> headers) {
    if (session.rtsp_encrypted && session.gcm_key.size() != 16) return;
    const auto key = session.rtsp_encrypted ? session.gcm_key.data() : nullptr;
    if (!beam::rtsp::beam_rtsp_reply_write(sock.reply, statuscode, status_msg, seqn, headers.begin(), headers.size(),
          payload.data(), payload.size(), key, &session.rtsp_iv_counter)) {
      BOOST_LOG(error) << "Could not serialize or encrypt RTSP response"sv;
    }
  }
#else
  void respond(tcp::socket &sock, launch_session_t &session, msg_t &resp) {
    auto payload = std::make_pair(resp->payload, resp->payloadLength);

    // Restore response message for proper destruction
    auto lg = util::fail_guard([&]() {
      resp->payload = payload.first;
      resp->payloadLength = payload.second;
    });

    resp->payload = nullptr;
    resp->payloadLength = 0;

    int serialized_len;
    util::c_ptr<char> raw_resp {serializeRtspMessage(resp.get(), &serialized_len)};
    BOOST_LOG(debug)
      << "---Begin Response---"sv << std::endl
      << std::string_view {raw_resp.get(), (std::size_t) serialized_len} << std::endl
      << std::string_view {payload.first, (std::size_t) payload.second} << std::endl
      << "---End Response---"sv << std::endl;

    // Encrypt the RTSP message if encryption is enabled
    if (session.rtsp_encrypted) {
      // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
      // Section 8.2.1. The sequence number is our "invocation" field and the 'RH' in the
      // high bytes is the "fixed" field. Because each client provides their own unique
      // key, our values in the fixed field need only uniquely identify each independent
      // use of the client's key with AES-GCM in our code.
      //
      // The sequence number is 32 bits long which allows for 2^32 RTSP messages to be
      // sent to each client before the IV repeats.
      crypto::aes_t iv(12);
      session.rtsp_iv_counter++;
      std::copy_n((uint8_t *) &session.rtsp_iv_counter, sizeof(session.rtsp_iv_counter), std::begin(iv));
      iv[10] = 'H';  // Host originated
      iv[11] = 'R';  // RTSP

      // Allocate the message with an empty header and reserved space for the payload
      auto payload_length = serialized_len + payload.second;
      std::vector<uint8_t> message(sizeof(encrypted_rtsp_header_t));
      message.reserve(message.size() + payload_length);

      // Copy the complete plaintext into the message
      std::copy_n(raw_resp.get(), serialized_len, std::back_inserter(message));
      std::copy_n(payload.first, payload.second, std::back_inserter(message));

      // Initialize the message header
      auto header = (encrypted_rtsp_header_t *) message.data();
      header->typeAndLength = util::endian::big<std::uint32_t>(encrypted_rtsp_header_t::ENCRYPTED_MESSAGE_TYPE_BIT + payload_length);
      header->sequenceNumber = util::endian::big<std::uint32_t>(session.rtsp_iv_counter);

      // Encrypt the RTSP message in place
      session.rtsp_cipher->encrypt(std::string_view {(const char *) header->payload(), (std::size_t) payload_length}, header->tag, &iv);

      // Send the full encrypted message
      send(sock, std::string_view {(char *) message.data(), message.size()});
    } else {
      std::string_view tmp_resp {raw_resp.get(), (size_t) serialized_len};

      // Send the plaintext RTSP message header
      if (send(sock, tmp_resp)) {
        return;
      }

      // Send the plaintext RTSP message payload (if present)
      send(sock, std::string_view {payload.first, (std::size_t) payload.second});
    }
  }

  void respond(tcp::socket &sock, launch_session_t &session, int statuscode, const char *status_msg,
    int seqn, std::string_view payload, std::initializer_list<response_header> headers) {
    std::array<OPTION_ITEM, 4> options {};
    const auto sequence = std::to_string(seqn);
    std::size_t count = 0;
    const auto add_option = [&](const response_header &header) {
      auto &option = options[count++];
      option.option = const_cast<char *>(header.name);
      option.content = const_cast<char *>(header.value);
      if (count > 1) options[count - 2].next = &option;
    };
    if (headers.size() > options.size() - (seqn >= 0)) return;
    if (seqn >= 0) add_option({"CSeq", sequence.c_str()});
    for (const auto &header : headers) add_option(header);
    msg_t resp {new msg_t::element_type};
    createRtspResponse(resp.get(), nullptr, 0, const_cast<char *>("RTSP/1.0"), statuscode, const_cast<char *>(status_msg),
      seqn, count ? options.data() : nullptr, const_cast<char *>(payload.data()), static_cast<int>(payload.size()));
    respond(sock, session, resp);
  }
#endif

  void cmd_not_found(connection_t &sock, launch_session_t &session, const request_t &req) {
    respond(sock, session, 404, "NOT FOUND", -1);
  }

  void cmd_option(rtsp_server_t *server, connection_t &sock, launch_session_t &session, const request_t &req) {
    respond(sock, session, 200, "OK", req.sequence);
  }

  void cmd_describe(rtsp_server_t *server, connection_t &sock, launch_session_t &session, const request_t &req) {
    // Always request new control stream encryption if the client supports it
    uint32_t encryption_flags_supported = SS_ENC_CONTROL_V2 | SS_ENC_AUDIO;
    uint32_t encryption_flags_requested = SS_ENC_CONTROL_V2;

    // Determine the encryption desired for this remote endpoint
    auto encryption_mode = net::encryption_mode_for_address(remote_address(sock));
    if (encryption_mode != config::ENCRYPTION_MODE_NEVER) {
      // Advertise support for video encryption if it's not disabled
      encryption_flags_supported |= SS_ENC_VIDEO;

      // If it's mandatory, also request it to enable use if the client
      // didn't explicitly opt in, but it otherwise has support.
      if (encryption_mode == config::ENCRYPTION_MODE_MANDATORY) {
        encryption_flags_requested |= SS_ENC_VIDEO | SS_ENC_AUDIO;
      }
    }

#ifdef BEAM_RUST_HOST
    const auto capabilities = video::encoder_capabilities();
    const beam::rtsp::describe_video video_description {static_cast<std::uint32_t>(platf::get_capabilities()),
      encryption_flags_supported, encryption_flags_requested,
      capabilities.ref_frames_invalidation, capabilities.hevc_mode != 1, capabilities.av1_mode != 1};
    static_assert(audio::MAX_STREAM_CONFIG == 6);
    std::array<beam::rtsp::describe_audio, audio::MAX_STREAM_CONFIG> audio_description {};
    for (std::size_t i = 0; i < audio_description.size(); ++i) {
      const auto &stream = audio::stream_configs[i];
      auto &description = audio_description[i];
      description.channels = stream.channelCount;
      description.streams = stream.streams;
      description.coupled = stream.coupledStreams;
      description.rotate_mapping = i == audio::SURROUND51 || i == audio::SURROUND71;
      std::copy_n(stream.mapping, description.channels, description.mapping);
    }
    std::array<char, beam::rtsp::request_capacity> body {};
    const auto size = beam::rtsp::beam_rtsp_describe(body.data(), body.size(), &video_description, audio_description.data(),
      session.surround_params.data(), session.surround_params.size());
    if (!size) {
      respond(sock, session, 500, "Internal Server Error", req.sequence);
      return;
    }
    respond(sock, session, 200, "OK", req.sequence, {body.data(), size});
#else
    std::stringstream ss;
    ss << "a=x-ss-general.featureFlags:" << (uint32_t) platf::get_capabilities() << std::endl;
    ss << "a=x-ss-general.encryptionSupported:" << encryption_flags_supported << std::endl;
    ss << "a=x-ss-general.encryptionRequested:" << encryption_flags_requested << std::endl;

    if (video::last_encoder_probe_supported_ref_frames_invalidation) {
      ss << "a=x-nv-video[0].refPicInvalidation:1"sv << std::endl;
    }

    if (video::active_hevc_mode != 1) {
      ss << "sprop-parameter-sets=AAAAAU"sv << std::endl;
    }

    if (video::active_av1_mode != 1) {
      ss << "a=rtpmap:98 AV1/90000"sv << std::endl;
    }

    if (!session.surround_params.empty()) {
      // If we have our own surround parameters, advertise them twice first
      ss << "a=fmtp:97 surround-params="sv << session.surround_params << std::endl;
      ss << "a=fmtp:97 surround-params="sv << session.surround_params << std::endl;
    }

    for (int x = 0; x < audio::MAX_STREAM_CONFIG; ++x) {
      auto &stream_config = audio::stream_configs[x];
      std::uint8_t mapping[platf::speaker::MAX_SPEAKERS];

      auto mapping_p = stream_config.mapping;

      /**
       * GFE advertises incorrect mapping for normal quality configurations,
       * as a result, Moonlight rotates all channels from index '3' to the right
       * To work around this, rotate channels to the left from index '3'
       */
      if (x == audio::SURROUND51 || x == audio::SURROUND71) {
        std::copy_n(mapping_p, stream_config.channelCount, mapping);
        std::rotate(mapping + 3, mapping + 4, mapping + stream_config.channelCount);

        mapping_p = mapping;
      }

      ss << "a=fmtp:97 surround-params="sv << stream_config.channelCount << stream_config.streams << stream_config.coupledStreams;

      std::for_each_n(mapping_p, stream_config.channelCount, [&ss](std::uint8_t digit) {
        ss << (char) (digit + '0');
      });

      ss << std::endl;
    }

    respond(sock, session, 200, "OK", req.sequence, ss.str());
#endif
  }

  void cmd_setup(rtsp_server_t *server, connection_t &sock, launch_session_t &session, const request_t &req) {
    const auto separator = req.target.find('=');
    const auto stream_target = separator == std::string_view::npos ? ""sv : req.target.substr(separator + 1);
    const auto type = stream_target.substr(0, stream_target.find('/'));

    std::uint16_t port;
    if (type == "audio"sv) {
      port = net::map_port(stream::AUDIO_STREAM_PORT);
    } else if (type == "video"sv) {
      port = net::map_port(stream::VIDEO_STREAM_PORT);
    } else if (type == "control"sv) {
      port = net::map_port(stream::CONTROL_PORT);
    } else {
      cmd_not_found(sock, session, req);

      return;
    }

    const auto port_value = std::format("server_port={}", port);
    const auto connect_data = std::to_string(session.control_connect_data);
    const auto connection = type == "control"sv
      ? response_header {"X-SS-Connect-Data", connect_data.c_str()}
      : response_header {"X-SS-Ping-Payload", session.av_ping_payload.c_str()};
    respond(sock, session, 200, "OK", req.sequence, {}, {
      {"Session", "DEADBEEFCAFE;timeout = 90"},
      {"Transport", port_value.c_str()},
      connection,
    });
  }

  void cmd_announce(rtsp_server_t *server, connection_t &sock, launch_session_t &session, const request_t &req) {
#ifdef BEAM_RUST_HOST
    switch (server->begin_announce(session.id)) {
      case beam::rtsp::announce_result::already_started:
        respond(sock, session, 200, "OK", req.sequence);
        return;
      case beam::rtsp::announce_result::unavailable:
        respond(sock, session, 454, "Session Not Found", req.sequence);
        return;
      case beam::rtsp::announce_result::start:
        break;
    }
    bool started = false;
    const auto finish = util::fail_guard([&] { server->finish_announce(session.id, started); });
#endif
    if (!nvhttp::beam_launch_allowed(session)) {
      respond(sock, session, 403, "FORBIDDEN", req.sequence);
      return;
    }

    const auto payload = req.payload;

#ifndef BEAM_RUST_HOST
    std::vector<std::string_view> lines;

    auto whitespace = [](char ch) {
      return ch == '\n' || ch == '\r';
    };

    {
      auto pos = std::begin(payload);
      auto begin = pos;
      while (pos != std::end(payload)) {
        if (whitespace(*pos++)) {
          lines.emplace_back(begin, pos - begin - 1);

          while (pos != std::end(payload) && whitespace(*pos)) {
            ++pos;
          }
          begin = pos;
        }
      }
    }

    std::string_view client;
    std::unordered_map<std::string_view, std::string_view> args;

    for (auto line : lines) {
      auto type = line.substr(0, 2);
      if (type == "s="sv) {
        client = line.substr(2);
      } else if (type == "a=") {
        const auto pos = line.find(':', 2);
        if (pos == std::string_view::npos || pos == 2 || pos + 1 == line.size()) continue;
        const auto name = line.substr(2, pos - 2);
        auto val = line.substr(pos + 1);
        if (val.back() == ' ') val.remove_suffix(1);
        args.emplace(name, val);
      }
    }

    // Initialize any omitted parameters to defaults
    args.try_emplace("x-nv-video[0].encoderCscMode"sv, "0"sv);
    args.try_emplace("x-nv-vqos[0].bitStreamFormat"sv, "0"sv);
    args.try_emplace("x-nv-video[0].dynamicRangeMode"sv, "0"sv);
    args.try_emplace("x-nv-aqos.packetDuration"sv, "5"sv);
    args.try_emplace("x-nv-general.useReliableUdp"sv, "1"sv);
    args.try_emplace("x-nv-vqos[0].fec.minRequiredFecPackets"sv, "0"sv);
    args.try_emplace("x-nv-general.featureFlags"sv, "135"sv);
    args.try_emplace("x-ml-general.featureFlags"sv, "0"sv);
    args.try_emplace("x-nv-vqos[0].qosTrafficType"sv, "5"sv);
    args.try_emplace("x-nv-aqos.qosTrafficType"sv, "4"sv);
    args.try_emplace("x-ml-video.configuredBitrateKbps"sv, "0"sv);
    args.try_emplace("x-ss-general.encryptionEnabled"sv, "0"sv);
    args.try_emplace("x-ss-video[0].chromaSamplingType"sv, "0"sv);
    args.try_emplace("x-ss-video[0].intraRefresh"sv, "0"sv);
#endif

    stream::config_t config;

    std::int64_t configuredBitrateKbps;
    config.audio.flags[audio::config_t::HOST_AUDIO] = session.host_audio;
    try {
#ifdef BEAM_RUST_HOST
      beam::rtsp::announce_settings settings;
      if (!beam::rtsp::beam_rtsp_announce(payload.data(), payload.size(), &settings)) {
        respond(sock, session, 400, "BAD REQUEST", req.sequence);
        return;
      }
      config.audio.channels = settings.channels;
      config.audio.mask = settings.channel_mask;
      config.audio.packetDuration = settings.audio_packet_duration;
      config.audio.flags[audio::config_t::HIGH_QUALITY] = settings.audio_quality;
      config.controlProtocolType = settings.control_protocol;
      config.packetsize = settings.packet_size;
      config.minRequiredFecPackets = settings.min_fec_packets;
      config.mlFeatureFlags = settings.moonlight_flags;
      config.audioQosType = settings.audio_qos;
      config.videoQosType = settings.video_qos;
      config.encryptionFlagsEnabled = settings.encryption;
      if (settings.legacy_flags & 0x20) {
        config.encryptionFlagsEnabled |= SS_ENC_AUDIO;
      }
      config.monitor.height = settings.height;
      config.monitor.width = settings.width;
      config.monitor.framerate = settings.fps;
      config.monitor.bitrate = settings.bitrate;
      config.monitor.slicesPerFrame = settings.slices;
      config.monitor.numRefFrames = settings.reference_frames;
      config.monitor.encoderCscMode = settings.colorspace;
      config.monitor.videoFormat = settings.video_format;
      config.monitor.dynamicRange = settings.dynamic_range;
      config.monitor.chromaSamplingType = settings.chroma;
      config.monitor.enableIntraRefresh = settings.intra_refresh;
      configuredBitrateKbps = settings.configured_bitrate;
      BOOST_LOG(debug) << "Beam Rust RTSP session settings active"sv;
#else
      config.audio.channels = util::from_view(args.at("x-nv-audio.surround.numChannels"sv));
      config.audio.mask = util::from_view(args.at("x-nv-audio.surround.channelMask"sv));
      config.audio.packetDuration = util::from_view(args.at("x-nv-aqos.packetDuration"sv));

      config.audio.flags[audio::config_t::HIGH_QUALITY] =
        util::from_view(args.at("x-nv-audio.surround.AudioQuality"sv));

      config.controlProtocolType = util::from_view(args.at("x-nv-general.useReliableUdp"sv));
      config.packetsize = util::from_view(args.at("x-nv-video[0].packetSize"sv));
      config.minRequiredFecPackets = util::from_view(args.at("x-nv-vqos[0].fec.minRequiredFecPackets"sv));
      config.mlFeatureFlags = util::from_view(args.at("x-ml-general.featureFlags"sv));
      config.audioQosType = util::from_view(args.at("x-nv-aqos.qosTrafficType"sv));
      config.videoQosType = util::from_view(args.at("x-nv-vqos[0].qosTrafficType"sv));
      config.encryptionFlagsEnabled = util::from_view(args.at("x-ss-general.encryptionEnabled"sv));

      // Legacy clients use nvFeatureFlags to indicate support for audio encryption
      if (util::from_view(args.at("x-nv-general.featureFlags"sv)) & 0x20) {
        config.encryptionFlagsEnabled |= SS_ENC_AUDIO;
      }

      config.monitor.height = util::from_view(args.at("x-nv-video[0].clientViewportHt"sv));
      config.monitor.width = util::from_view(args.at("x-nv-video[0].clientViewportWd"sv));
      config.monitor.framerate = util::from_view(args.at("x-nv-video[0].maxFPS"sv));
      config.monitor.bitrate = util::from_view(args.at("x-nv-vqos[0].bw.maximumBitrateKbps"sv));
      config.monitor.slicesPerFrame = util::from_view(args.at("x-nv-video[0].videoEncoderSlicesPerFrame"sv));
      config.monitor.numRefFrames = util::from_view(args.at("x-nv-video[0].maxNumReferenceFrames"sv));
      config.monitor.encoderCscMode = util::from_view(args.at("x-nv-video[0].encoderCscMode"sv));
      config.monitor.videoFormat = util::from_view(args.at("x-nv-vqos[0].bitStreamFormat"sv));
      config.monitor.dynamicRange = util::from_view(args.at("x-nv-video[0].dynamicRangeMode"sv));
      config.monitor.chromaSamplingType = util::from_view(args.at("x-ss-video[0].chromaSamplingType"sv));
      config.monitor.enableIntraRefresh = util::from_view(args.at("x-ss-video[0].intraRefresh"sv));
      configuredBitrateKbps = util::from_view(args.at("x-ml-video.configuredBitrateKbps"sv));
#endif

#ifndef BEAM_RUST_HOST
      if (config::video.limit_framerate) {
        config.monitor.encodingFramerate = session.fps;
      } else {
        if (config.monitor.framerate > 1000) {
          config.monitor.encodingFramerate = config.monitor.framerate;
        } else {
          config.monitor.encodingFramerate = config.monitor.framerate * 1000;
        }
      }

      // When fractional refresh rate requested from client side, it should be well above 1000fps
      // 4000fps is when Warp2 Mode is enabled on the client, requested framerate can be actual * 4
      if (config.monitor.framerate > 4000) {
        config.monitor.framerate = std::round((float)config.monitor.framerate / 1000);
      }

      if (!configuredBitrateKbps) {
        configuredBitrateKbps = config.monitor.bitrate;
      }

      BOOST_LOG(info) << "Client Requested bitrate is [" << configuredBitrateKbps << "kbps]";

      if (config::video.max_bitrate > 0) {
        if (config::video.max_bitrate < configuredBitrateKbps) {
          configuredBitrateKbps = config::video.max_bitrate;
        }
      }

      BOOST_LOG(info) << "Host Streaming bitrate is [" << configuredBitrateKbps << "kbps]";

      // Hack: Restore bitrate for warp mode
      size_t warp_factor = std::round((float)config.monitor.framerate * 1000 / session.fps);
      if (config::video.limit_framerate && warp_factor >= 2) {
        configuredBitrateKbps *= warp_factor;
        BOOST_LOG(info) << "Warp factor [" << warp_factor << "] engaged";
      }

#endif
    } catch (std::out_of_range &) {
      respond(sock, session, 400, "BAD REQUEST", req.sequence);
      return;
    }

    config.monitor.input_only = session.input_only;
    config.monitor.beam_target = session.beam_target;

    // When using stereo audio, the audio quality is (strangely) indicated by whether the Host field
    // in the RTSP message matches a local interface's IP address. Fortunately, Moonlight always sends
    // 0.0.0.0 when it wants low quality, so it is easy to check without enumerating interfaces.
    if (config.audio.channels == 2) {
      if (!req.host.empty()) {
        BOOST_LOG(debug) << "Found Host: "sv << req.host;
        config.audio.flags[audio::config_t::HIGH_QUALITY] = (req.host.find("0.0.0.0"sv) == std::string::npos);
      }
    } else if (session.surround_params.length() > 3) {
#ifdef BEAM_RUST_HOST
      beam::rtsp::audio_layout layout {};
      const auto valid = beam::rtsp::beam_rtsp_surround_layout(config.audio.channels,
        session.surround_params.data(), session.surround_params.size(), &layout);
      if (valid) {
        config.audio.customStreamParams.channelCount = layout.channels;
        config.audio.customStreamParams.streams = layout.streams;
        config.audio.customStreamParams.coupledStreams = layout.coupled;
        std::copy_n(layout.mapping, layout.channels, config.audio.customStreamParams.mapping);
      }
#else
      // Channels
      std::uint8_t c = session.surround_params[0] - '0';
      // Streams
      std::uint8_t n = session.surround_params[1] - '0';
      // Coupled streams
      std::uint8_t m = session.surround_params[2] - '0';
      auto valid = false;
      if ((c == 6 || c == 8) && c == config.audio.channels && n + m == c && session.surround_params.length() == c + 3) {
        config.audio.customStreamParams.channelCount = c;
        config.audio.customStreamParams.streams = n;
        config.audio.customStreamParams.coupledStreams = m;
        valid = true;
        for (std::uint8_t i = 0; i < c; i++) {
          config.audio.customStreamParams.mapping[i] = session.surround_params[i + 3] - '0';
          if (config.audio.customStreamParams.mapping[i] >= c) {
            valid = false;
            break;
          }
        }
      }
#endif
      config.audio.flags[audio::config_t::CUSTOM_SURROUND_PARAMS] = valid;
    }

    config.audio.input_only = session.input_only;
#ifdef BEAM_RUST_HOST
    int software_fps_cap = 0;
    if (config::video.beam_auto_tune && config::video.limit_framerate && config::video.minimum_fps_target == 0.0 &&
        !session.input_only && video::encoder_capabilities().backend == beam::encoder_capabilities::backend_e::software) {
      software_fps_cap = beam_auto_tune_software_fps(config.monitor.width, config.monitor.height);
    }
    const auto encoder = video::encoder_capabilities().backend;
    const auto recovery_ceiling = !session.beam_auxiliary &&
      (encoder == beam::encoder_capabilities::backend_e::quicksync ||
      encoder == beam::encoder_capabilities::backend_e::nvenc) ? session.beam_recovery_kbps : 0;
    const beam::rtsp::rate_request rate_request {
      config.monitor.framerate, session.fps, config.monitor.bitrate, static_cast<int>(configuredBitrateKbps),
      config::video.max_bitrate, config::stream.fec_percentage, config.audio.channels, software_fps_cap, recovery_ceiling,
      config::video.limit_framerate, config.audio.flags[audio::config_t::HIGH_QUALITY],
    };
    beam::rtsp::stream_rate rate {};
    if (!beam::rtsp::beam_rtsp_rate(&rate_request, &rate)) {
      respond(sock, session, 400, "Invalid stream rate", req.sequence);
      return;
    }
    if (software_fps_cap && (config.monitor.framerate > rate.fps ||
        session.fps > rate.encoder_fps_milli)) {
      BOOST_LOG(info) << "Beam: automatic CPU encoder limit "sv << software_fps_cap << " FPS"sv;
    }
    BOOST_LOG(info) << "Client Requested bitrate is [" << rate.requested_kbps << "kbps]";
    BOOST_LOG(info) << "Host Streaming bitrate is [" << rate.budget_kbps << "kbps]";
    if (rate.warp_factor >= 2) {
      BOOST_LOG(info) << "Warp factor [" << rate.warp_factor << "] engaged";
    }
    BOOST_LOG(debug) << "Final adjusted video encoding bitrate is "sv << rate.encoder_kbps << " Kbps"sv;
    config.monitor.framerate = rate.fps;
    config.monitor.encodingFramerate = rate.encoder_fps_milli;
    config.monitor.bitrate = rate.encoder_kbps;
    const std::int64_t beamConfiguredBitrateKbps = rate.budget_kbps;
    const auto beamRecoveryCeilingKbps = rate.ceiling_kbps;
    const auto audioBitrateAdjustment = rate.audio_kbps;
#else
    // Preserve the user's total budget before the original FEC/audio adjustment.
    const auto beamConfiguredBitrateKbps = configuredBitrateKbps;
    const auto beamRecoveryCeilingKbps = beamConfiguredBitrateKbps;
    const auto audioBitrateAdjustment = (config.audio.flags[audio::config_t::HIGH_QUALITY] ? 256 : 96) * config.audio.channels;

    // If the client sent a configured bitrate, we will choose the actual bitrate ourselves
    // by using FEC percentage and audio quality settings. If the calculated bitrate ends up
    // too low, we'll allow it to exceed the limits rather than reducing the encoding bitrate
    // down to nearly nothing.
    if (configuredBitrateKbps) {
      BOOST_LOG(debug) << "Client configured bitrate is "sv << configuredBitrateKbps << " Kbps"sv;

      // If the FEC percentage isn't too high, adjust the configured bitrate to ensure video
      // traffic doesn't exceed the user's selected bitrate when the FEC shards are included.
      if (config::stream.fec_percentage <= 80) {
        configuredBitrateKbps /= 100.f / (100 - config::stream.fec_percentage);
      }

      // Adjust the bitrate to account for audio traffic bandwidth usage (capped at 20% reduction).
      // The bitrate per channel is 256 Kbps for high quality mode and 96 Kbps for normal quality.
      configuredBitrateKbps -= std::min((std::int64_t) audioBitrateAdjustment, configuredBitrateKbps / 5);

      // Reduce it by another 500Kbps to account for A/V packet overhead and control data
      // traffic (capped at 10% reduction).
      configuredBitrateKbps -= std::min((std::int64_t) 500, configuredBitrateKbps / 10);

      BOOST_LOG(debug) << "Final adjusted video encoding bitrate is "sv << configuredBitrateKbps << " Kbps"sv;
      config.monitor.bitrate = configuredBitrateKbps;
    }

#endif

    if (beamConfiguredBitrateKbps > 0 && !config.monitor.input_only) {
      config.monitor.beam_network = std::make_shared<beam::network::state_t>(
        int(std::min<int64_t>(beamRecoveryCeilingKbps, 1000000)), config.monitor.framerate,
        config::stream.fec_percentage,
        audioBitrateAdjustment,
        crypto::rand_alphabet(32, "0123456789abcdef"), config::stream.network_encoder_guard, config::stream.network_quality_guard,
        int(std::min<int64_t>(beamConfiguredBitrateKbps, 1000000)));
    }

    if (config.monitor.videoFormat == 1 && video::active_hevc_mode == 1) {
      BOOST_LOG(warning) << "HEVC is disabled, yet the client requested HEVC"sv;

      respond(sock, session, 400, "BAD REQUEST", req.sequence);
      return;
    }

    if (config.monitor.videoFormat == 2 && video::active_av1_mode == 1) {
      BOOST_LOG(warning) << "AV1 is disabled, yet the client requested AV1"sv;

      respond(sock, session, 400, "BAD REQUEST", req.sequence);
      return;
    }

    // Check that any required encryption is enabled
    auto encryption_mode = net::encryption_mode_for_address(remote_address(sock));
    if (encryption_mode == config::ENCRYPTION_MODE_MANDATORY &&
        (config.encryptionFlagsEnabled & (SS_ENC_VIDEO | SS_ENC_AUDIO)) != (SS_ENC_VIDEO | SS_ENC_AUDIO)) {
      BOOST_LOG(error) << "Rejecting client that cannot comply with mandatory encryption requirement"sv;

      respond(sock, session, 403, "Forbidden", req.sequence);
      return;
    }

    auto stream_session = stream::session::alloc(config, session);
    if (!stream_session) {
      respond(sock, session, 400, "Invalid stream encryption parameters", req.sequence);
      return;
    }
    if (stream::session::start(*stream_session, remote_address(sock), local_address(sock))) {
      BOOST_LOG(error) << "Failed to start a streaming session"sv;

#ifdef BEAM_RUST_HOST
      // Media startup failed terminally. Release this launch for a fresh
      // attempt after the cause is fixed. The RTSP request owns its snapshot.
      server->session_clear(session.id);
#endif
      respond(sock, session, 500, "Internal Server Error", req.sequence);
      return;
    }
    server->insert(stream_session);
    // Registration and account edits can race while media is starting. If the
    // edit already finished, it could not see this session in the registry.
    if (!nvhttp::beam_launch_is_current(session)) {
      stream::session::stop(*stream_session);
      respond(sock, session, 403, "FORBIDDEN", req.sequence);
      return;
    }
#ifdef BEAM_RUST_HOST
    started = true;
#endif

    respond(sock, session, 200, "OK", req.sequence);
  }

  void cmd_play(rtsp_server_t *server, connection_t &sock, launch_session_t &session, const request_t &req) {
    respond(sock, session, 200, "OK", req.sequence);
  }

  bool start() {
    auto shutdown_event = mail::man->event<bool>(mail::shutdown);

    server.map("OPTIONS"sv, &cmd_option);
    server.map("DESCRIBE"sv, &cmd_describe);
    server.map("SETUP"sv, &cmd_setup);
    server.map("ANNOUNCE"sv, &cmd_announce);
    server.map("PLAY"sv, &cmd_play);

    boost::system::error_code ec;
    if (server.bind(net::af_from_enum_string(config::sunshine.address_family), net::map_port(rtsp_stream::RTSP_SETUP_PORT), ec)) {
      BOOST_LOG(fatal) << "Couldn't bind RTSP server to port ["sv << net::map_port(rtsp_stream::RTSP_SETUP_PORT) << "], " << ec.message();
      shutdown_event->raise(true);

      return false;
    }

#ifdef BEAM_RUST_HOST
    const auto result = server.run();
    if (result != 0) {
      BOOST_LOG(error) << "RTSP listener stopped with error "sv << result;
      shutdown_event->raise(true);
      return false;
    }
#else
    std::thread rtsp_thread {[&shutdown_event] {
      auto broadcast_shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);

      while (!shutdown_event->peek()) {
        server.iterate();

        if (broadcast_shutdown_event->peek()) {
          server.clear();
        } else {
          // cleanup all stopped sessions
          server.clear(false);
        }
      }

      server.clear();
    }};

    // Wait for shutdown
    shutdown_event->view();

    // Stop the server and join the server thread
    server.stop();
    rtsp_thread.join();
#endif
    return true;
  }

#ifdef BEAM_RUST_HOST
  void request_stop() {
    server.stop();
  }
#endif

}  // namespace rtsp_stream
