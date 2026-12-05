/**
 * @file src/nvhttp.cpp
 * @brief Definitions for the nvhttp (GameStream) server.
 */
// macros
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

// standard includes
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <optional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <string>

// lib includes
#include <boost/asio/steady_timer.hpp>
#include <boost/locale/encoding_utf.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/context_base.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/algorithm/string.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>

// local includes
#include "config.h"
#include "display_device.h"
#include "beam/display_policy.h"
#include "file_handler.h"
#include "globals.h"
#include "httpcommon.h"
#include "logging.h"
#include "network.h"
#include "nvhttp.h"
#include "src/beam/capture_target.h"
#include "platform/common.h"
#include "process.h"
#include "rtsp.h"
#include "stream.h"
#include "system_tray.h"
#include "utility.h"
#include "uuid.h"
#include "video.h"
#include "zwpad.h"
#include "src/beam/displays.h"
#include "src/beam/users.h"
#include "src/beam/access.h"
#include "src/beam/preview.h"
#include "src/beam/drawing.h"
#include "src/beam/drawing_rust.h"
#include "src/beam/connections.h"
#include "src/beam/http_listener.h"
#include "src/beam/encoder_warmup.h"
#include "src/beam/version.h"
#include "src/beam/session_start.h"
#include "src/beam/pending_pairings.h"
#ifdef BEAM_RUST_HOST
  #include <openssl/crypto.h>
  #include "src/beam/launch_rust.h"
  #include "src/beam/server_info_rust.h"
  #include "src/beam/state_file_rust.h"
#endif
#if defined(BEAM_RUST_HOST) && defined(_WIN32)
  #include "src/beam/paired_certificates.h"
#endif

#ifdef _WIN32
  #include "platform/windows/virtual_display.h"
#endif

using namespace std::literals;

namespace nvhttp {

  namespace fs = std::filesystem;
  namespace pt = boost::property_tree;

  using p_named_cert_t = crypto::p_named_cert_t;
  using PERM = crypto::PERM;

  struct client_t {
    std::vector<p_named_cert_t> named_devices;
  };

  struct pair_session_t;

#if defined(BEAM_RUST_HOST) && defined(_WIN32)
  using paired_certificates_t = beam::paired_certificates::Registry;
#else
  using paired_certificates_t = crypto::cert_chain_t;
#endif
  paired_certificates_t paired_certificates;

  using https_server_t = beam::web::HttpsServer<SunshineHTTPS>;
  using http_server_t = beam::web::HttpServer;

  struct conf_intern_t {
    std::string servercert;
    std::string pkey;
  } conf_intern;

  beam::pending_pairings::Registry pending_pairings;
  std::recursive_mutex pairing_mutex;
  bool pairing_stopping = false;
  bool moonlight_alias_listening = false;
  std::string moonlight_alias_error;

  bool is_moonlight(const crypto::named_cert_t &client) {
    return client.beam_moonlight || client.beam_user.empty();
  }

  bool account_accepts(const crypto::named_cert_t &client) {
    return client.beam_user.empty() ||
           beam::users::accepts_pairing(client.beam_user, client.beam_pairing_revision);
  }

  /**
   * @brief Bound a device label without splitting UTF-8 or accepting control characters.
   */
  std::string device_label(const std::string &value) {
    auto name = boost::locale::conv::utf_to_utf<char>(value, boost::locale::conv::skip);
    std::erase_if(name, [](unsigned char c) { return c < 32 || c == 127; });
    boost::trim(name);
    if (name.size() > 128) {
      size_t end = 128;
      while (end && (static_cast<unsigned char>(name[end]) & 0xc0) == 0x80) {
        --end;
      }
      name.resize(end);
    }
    return name;
  }

  /**
   * @brief Stable local identifier derived from the certificate, not Moonlight's shared uniqueid.
   */
  std::string device_identity(const std::string &certificate) {
    auto parsed = crypto::x509(certificate);
    if (!parsed) {
      return {};
    }
    std::string id;
    for (auto byte : crypto::hash(crypto::pem(parsed))) {
      id += std::format("{:02x}", byte);
    }
    return id;
  }

  /**
   * @brief Best-effort reverse DNS for a generic Moonlight name; never block HTTP or streaming.
   * @details Results are network labels, not authenticated hardware identities. The two-second
   *          deadline and pairing UUID prevent late results from modifying another request.
   */
  void lookup_pairing_device(boost::asio::io_context &io, pair_session_t &sess) {
    using tcp = boost::asio::ip::tcp;
    struct lookup_t {
      tcp::resolver resolver;
      boost::asio::steady_timer timer;
      bool done = false;  // Protected by pairing_mutex, including cancellation.
      lookup_t(boost::asio::io_context &io): resolver(io), timer(io) {}
    };
    auto lookup = std::make_shared<lookup_t>(io);
    const auto uid = sess.client.uniqueID;
    const auto pairing_id = sess.pairing_id;
    sess.device_lookup_pending = true;
    auto complete = [lookup, uid, pairing_id](const std::string &network_name) {
      std::lock_guard lock {pairing_mutex};
      if (lookup->done) {
        return;
      }
      lookup->done = true;
      lookup->timer.cancel();
      lookup->resolver.cancel();
      auto *pending = pending_pairings.find(uid);
      if (!pending || pending->pairing_id != pairing_id || pending->last_phase != PAIR_PHASE::NONE) {
        return;
      }
      pending->device_lookup_pending = false;
      const auto name = device_label(network_name);
      boost::system::error_code address_error;
      boost::asio::ip::make_address(name, address_error);
      if (name.empty() || !address_error) {
        return;  // A resolver can return the numeric address when no PTR name exists.
      }
      pending->device_info["network_name"] = name;
      pending->device_info["name_source"] = "network";
      pending->client.name = name;
    };
    lookup->timer.expires_after(std::chrono::seconds {2});
    lookup->timer.async_wait([complete](const boost::system::error_code &error) {
      if (!error) {
        complete({});
      }
    });
    lookup->resolver.async_resolve(tcp::endpoint {boost::asio::ip::make_address(sess.beam_address), 0},
      [complete](const boost::system::error_code &error, const tcp::resolver::results_type &results) {
        complete(!error && !results.empty() ? results.begin()->host_name() : std::string {});
      });
  }

  void write_pending_pair(pair_session_t &sess, const pt::ptree &tree) {
    std::ostringstream data;
    pt::write_xml(data, tree);
    auto &pending = sess.async_insert_pin.response;
    if (pending.has_left() && pending.left()) {
      pending.left()->write(data.str());
      pending.left()->close_connection_after_response = true;
    } else if (pending.has_right() && pending.right()) {
      pending.right()->write(data.str());
      pending.right()->close_connection_after_response = true;
    }
    pending = std::decay_t<decltype(pending.left())>();
  }

  void refuse_pending_pair(pair_session_t &sess, int code, const std::string &message) {
    pt::ptree tree;
    tree.put("root.paired", 0);
    tree.put("root.<xmlattr>.status_code", code);
    tree.put("root.<xmlattr>.status_message", message);
    write_pending_pair(sess, tree);
  }

  void prune_pairing_sessions() {
    while (auto expired = pending_pairings.take_expired()) {
      refuse_pending_pair(*expired, 408, "Pairing request expired. Start pairing again.");
    }
  }

  pair_session_t *store_pending_pair(boost::asio::io_context &io, pair_session_t session) {
    std::unique_ptr<pair_session_t> replaced;
    auto *stored = pending_pairings.add(std::move(session), replaced);
    if (replaced) refuse_pending_pair(*replaced, 409, "A new pairing attempt replaced this request");
    if (!stored) return nullptr;

    // The Rust deadline starts at insertion. A timer on the request's
    // executor retires the entry even if there is no further traffic.
    stored->expiry = std::make_unique<boost::asio::steady_timer>(io, pending_pairings.lifetime());
    stored->expiry->async_wait([](const boost::system::error_code &error) {
      if (error) return;
      std::lock_guard lock {pairing_mutex};
      prune_pairing_sessions();
    });
    return stored;
  }
  client_t client_root;
#ifndef BEAM_RUST_HOST
  std::atomic<uint32_t> session_id_counter;
#endif

  using resp_https_t = std::shared_ptr<typename SimpleWeb::ServerBase<SunshineHTTPS>::Response>;
  using req_https_t = std::shared_ptr<typename SimpleWeb::ServerBase<SunshineHTTPS>::Request>;
  using resp_http_t = std::shared_ptr<typename SimpleWeb::ServerBase<SimpleWeb::HTTP>::Response>;
  using req_http_t = std::shared_ptr<typename SimpleWeb::ServerBase<SimpleWeb::HTTP>::Request>;

  enum class op_e {
    ADD,  ///< Add certificate
    REMOVE  ///< Remove certificate
  };

  std::string get_arg(const args_t &args, const char *name, const char *default_value) {
    auto it = args.find(name);
    if (it == std::end(args)) {
      if (default_value != nullptr) {
        return std::string(default_value);
      }

      throw std::out_of_range(name);
    }
    return it->second;
  }

  // Helper function to extract command entries from a JSON object.
  /**
   * @brief Beam: what a device logged in as this user may do.
   * @details Desktop control grants keyboard/mouse and clipboard; controllers have a separate grant.
   *          A disabled user may do nothing.
   */
  PERM beam_perm_for(const beam::users::user_t &user) {
    return beam::access::account_permissions(user.enabled, user.control, user.gamepad);
  }

  int beam_current_display_app_id();

  /**
   * @brief Beam: whether two certificates in PEM form are the same certificate.
   */
  bool beam_same_certificate(const std::string &a, const std::string &b) {
    auto x = crypto::x509(a);
    auto y = crypto::x509(b);
    return x && y && crypto::pem(x) == crypto::pem(y);
  }

  cmd_list_t extract_command_entries(const nlohmann::json& j, const std::string& key) {
    cmd_list_t commands;

    // Check if the key exists in the JSON.
    if (j.contains(key)) {
      // Ensure that the value for the key is an array.
      try {
        for (const auto& item : j.at(key)) {
          try {
            // Extract "cmd" and "elevated" fields from the JSON object.
            std::string cmd = item.at("cmd").get<std::string>();
            bool elevated = util::get_non_string_json_value<bool>(item, "elevated", false);

            // Add the command entry to the list.
            commands.push_back({cmd, elevated});
          } catch (const std::exception& e) {
            BOOST_LOG(warning) << "Error parsing command entry: " << e.what();
          }
        }
      } catch (const std::exception &e) {
        BOOST_LOG(warning) << "Error retrieving key \"" << key << "\": " << e.what();
      }
    } else {
      BOOST_LOG(debug) << "Key \"" << key << "\" not found in the JSON.";
    }

    return commands;
  }

  bool save_state(const client_t &client) {
    nlohmann::json root = nlohmann::json::object();
#ifndef BEAM_RUST_HOST
    // If the state file exists, try to read it.
    if (fs::exists(config::nvhttp.file_state)) {
      try {
        std::ifstream in(config::nvhttp.file_state);
        in >> root;
      } catch (std::exception &e) {
        BOOST_LOG(error) << "Couldn't read "sv << config::nvhttp.file_state << ": "sv << e.what();
        return false;
      }
    }

    // Erase any previous "root" key.
    root.erase("root");
#endif

    // Create a new "root" object and set the unique id.
    root["root"] = nlohmann::json::object();
    root["root"]["uniqueid"] = http::unique_id;

    nlohmann::json named_cert_nodes = nlohmann::json::array();

    for (const auto &named_cert_p : client.named_devices) {
      nlohmann::json named_cert_node = nlohmann::json::object();
      named_cert_node["name"] = named_cert_p->name;
      named_cert_node["cert"] = named_cert_p->cert;
      named_cert_node["uuid"] = named_cert_p->uuid;
      named_cert_node["display_mode"] = named_cert_p->display_mode;
      named_cert_node["perm"] = static_cast<uint32_t>(named_cert_p->perm);
      named_cert_node["enable_legacy_ordering"] = named_cert_p->enable_legacy_ordering;
      named_cert_node["allow_client_commands"] = named_cert_p->allow_client_commands;
      named_cert_node["always_use_virtual_display"] = named_cert_p->always_use_virtual_display;
      named_cert_node["beam_moonlight"] = is_moonlight(*named_cert_p);
      named_cert_node["beam_device"] = named_cert_p->beam_device;
      if (!named_cert_p->beam_user.empty()) {
        named_cert_node["beam_user"] = named_cert_p->beam_user;
        if (!named_cert_p->beam_pairing_revision.empty()) {
          named_cert_node["beam_pairing_revision"] = named_cert_p->beam_pairing_revision;
        }
      }

      // Add "do" commands if available.
      if (!named_cert_p->do_cmds.empty()) {
        nlohmann::json do_cmds_node = nlohmann::json::array();
        for (const auto &cmd : named_cert_p->do_cmds) {
          do_cmds_node.push_back(crypto::command_entry_t::serialize(cmd));
        }
        named_cert_node["do"] = do_cmds_node;
      }

      // Add "undo" commands if available.
      if (!named_cert_p->undo_cmds.empty()) {
        nlohmann::json undo_cmds_node = nlohmann::json::array();
        for (const auto &cmd : named_cert_p->undo_cmds) {
          undo_cmds_node.push_back(crypto::command_entry_t::serialize(cmd));
        }
        named_cert_node["undo"] = undo_cmds_node;
      }

      named_cert_nodes.push_back(std::move(named_cert_node));
    }

    root["root"]["named_devices"] = std::move(named_cert_nodes);

    try {
#ifdef BEAM_RUST_HOST
      if (!beam::state_file::update(config::nvhttp.file_state, root)) {
        BOOST_LOG(error) << "Couldn't save paired devices"sv;
        return false;
      }
#else
      std::ofstream out(config::nvhttp.file_state);
      out.exceptions(std::ios::failbit | std::ios::badbit);
      out << root.dump(4);  // Pretty-print with an indent of 4 spaces.
#endif
    } catch (std::exception &e) {
      BOOST_LOG(error) << "Couldn't write "sv << config::nvhttp.file_state << ": "sv << e.what();
      return false;
    }
    return true;
  }

  // Call with pairing_mutex held. Publish a new trust list only after its
  // on-disk snapshot has been replaced successfully.
  bool commit_clients(client_t next) {
    std::unordered_set<std::string_view> certificates;
    std::erase_if(next.named_devices, [&](const auto &device) {
      return !certificates.insert(device->cert).second;
    });
    std::unordered_map<std::string, std::size_t> names;
    paired_certificates_t certificates_next;
    for (auto &device : next.named_devices) {
      auto name = device->name.substr(0, device->name.find(" ("));
      auto count = ++names[name];
      if (count > 1) name += " (" + std::to_string(count) + ")";
      if (name != device->name) {
        device = std::make_shared<crypto::named_cert_t>(*device);
        device->name = std::move(name);
      }
      if (account_accepts(*device)) certificates_next.add(device);
    }
    if (!config::sunshine.flags[config::flag::FRESH_STATE] && !save_state(next)) return false;
    client_root = std::move(next);
    paired_certificates = std::move(certificates_next);
    return true;
  }

  void load_state() {
    std::lock_guard lock {pairing_mutex};
#ifdef BEAM_RUST_HOST
    nlohmann::json root;
    switch (beam::state_file::read_pairings(config::nvhttp.file_state, root)) {
      case beam::state_file::ReadResult::missing:
        http::unique_id = uuid_util::uuid_t::generate().string();
        return;
      case beam::state_file::ReadResult::failed:
        BOOST_LOG(error) << "Couldn't read paired devices from "sv << config::nvhttp.file_state;
        return;
      case beam::state_file::ReadResult::loaded:
        break;
    }
#else
    if (!fs::exists(config::nvhttp.file_state)) {
      BOOST_LOG(info) << "File "sv << config::nvhttp.file_state << " doesn't exist"sv;
      http::unique_id = uuid_util::uuid_t::generate().string();
      return;
    }

    nlohmann::json tree;
    try {
      std::ifstream in(config::nvhttp.file_state);
      in >> tree;
    } catch (std::exception &e) {
      BOOST_LOG(error) << "Couldn't read "sv << config::nvhttp.file_state << ": "sv << e.what();
      return;
    }

    nlohmann::json root = tree.contains("root") ? std::move(tree["root"]) : nlohmann::json {};
#endif
    if (!root.contains("uniqueid") || !root["uniqueid"].is_string()) {
      http::uuid = uuid_util::uuid_t::generate();
      http::unique_id = http::uuid.string();
      return;
    }

    std::string uid = root["uniqueid"];
    http::uuid = uuid_util::uuid_t::parse(uid);
    http::unique_id = uid;

    client_t client;  // Local client to load into

    // Import from the old format if available.
    if (root.contains("devices")) {
      for (auto &device_node : root["devices"]) {
        // For each device, if there is a "certs" array, add a named certificate.
        if (device_node.contains("certs")) {
          for (auto &el : device_node["certs"]) {
            auto named_cert_p = std::make_shared<crypto::named_cert_t>();
            named_cert_p->name = "";
            named_cert_p->cert = el.get<std::string>();
            named_cert_p->uuid = uuid_util::uuid_t::generate().string();
            named_cert_p->display_mode = "";
            named_cert_p->perm = PERM::_all;
            named_cert_p->enable_legacy_ordering = true;
            named_cert_p->allow_client_commands = true;
            named_cert_p->always_use_virtual_display = false;
            client.named_devices.emplace_back(named_cert_p);
          }
        }
      }
    }

    // Import from the new format.
    if (root.contains("named_devices")) {
      for (auto &el : root["named_devices"]) {
        auto named_cert_p = std::make_shared<crypto::named_cert_t>();
        named_cert_p->name = el.value("name", "");
        named_cert_p->cert = el.value("cert", "");
        named_cert_p->uuid = el.value("uuid", "");
        named_cert_p->display_mode = el.value("display_mode", "");
        named_cert_p->perm = (PERM)(util::get_non_string_json_value<uint32_t>(el, "perm", (uint32_t)PERM::_all)) & PERM::_all;
        named_cert_p->enable_legacy_ordering = el.value("enable_legacy_ordering", true);
        named_cert_p->allow_client_commands = el.value("allow_client_commands", true);
        named_cert_p->always_use_virtual_display = el.value("always_use_virtual_display", false);
        // Beam: a device logged in as a user has that user's rights (Beam 1.x kept the name in "user")
        named_cert_p->beam_user = el.value("beam_user", el.value("user", ""));
        named_cert_p->beam_moonlight = el.value("beam_moonlight", el.value("moonlight", named_cert_p->beam_user.empty()));
        named_cert_p->beam_pairing_revision = el.value("beam_pairing_revision", "");
        if (el.contains("beam_device") && el["beam_device"].is_object()) {
          for (const auto *field : {"reported_name", "network_name", "address", "name_source"}) {
            if (el["beam_device"].contains(field) && el["beam_device"][field].is_string()) {
              named_cert_p->beam_device[field] = device_label(el["beam_device"][field].get<std::string>());
            }
          }
          named_cert_p->beam_device["id"] = device_identity(named_cert_p->cert);
        }
        if (!named_cert_p->beam_user.empty()) {
          const auto user = beam::users::find(named_cert_p->beam_user);
          named_cert_p->perm = user && user->pairing_revision == named_cert_p->beam_pairing_revision
            ? beam_perm_for(*user) : PERM::_no;
          named_cert_p->always_use_virtual_display = false;
        }
        // Load command entries for "do" and "undo" keys.
        named_cert_p->do_cmds = extract_command_entries(el, "do");
        named_cert_p->undo_cmds = extract_command_entries(el, "undo");
        client.named_devices.emplace_back(named_cert_p);
      }
    }

    paired_certificates_t certificates_next;
    for (auto &named_cert : client.named_devices) {
      if (!account_accepts(*named_cert)) continue;
      certificates_next.add(named_cert);
    }

    client_root = std::move(client);
    paired_certificates = std::move(certificates_next);
  }

  bool add_authorized_client(client_t next, const p_named_cert_t &named_cert_p) {
    next.named_devices.push_back(named_cert_p);
    if (!commit_clients(std::move(next))) return false;

#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
    const auto notify = beam::users::notifications();
    const auto account = beam::users::find(named_cert_p->beam_user);
    const bool silent = account ? account->silent : !named_cert_p->beam_user.empty();
    if (notify.allows_client(is_moonlight(*named_cert_p), silent, account.has_value())) {
      system_tray::update_tray_paired(named_cert_p->name);
    }
#endif

    return true;
  }

  using beam::session_start::Field;

  /** @brief GameStream result independent of the XML writer. */
  struct launch_reply_t {
    std::uint16_t code = 500;
    Field field = Field::none;
    bool launch_busy = false;
    std::string message;
    std::string url;

    void fail(std::uint16_t status, std::string_view reason, Field failure = Field::none) {
      code = status;
      field = failure;
      message = reason;
    }

    void wait_for_other_launch(Field failure) {
      fail(503, "Дождитесь подключения другого окна и повторите попытку", failure);
      launch_busy = true;
    }
  };

  static std::shared_ptr<rtsp_stream::launch_session_t> prepare_launch_session(
    bool &host_audio, bool use_requested_audio, bool input_only, const args_t &args,
    const crypto::named_cert_t *named_cert_p, [[maybe_unused]] launch_reply_t &reply
  ) {
    auto launch_session = std::make_shared<rtsp_stream::launch_session_t>();

    const bool overridden = !named_cert_p->display_mode.empty();
    const auto mode_text = overridden ? named_cert_p->display_mode : get_arg(args, "mode", config::video.fallback_mode.c_str());
    BOOST_LOG(info) << "Display mode for client ["sv << named_cert_p->name
                    << (overridden ? "] overriden to [" : "] requested to [") << mode_text << ']';

#ifdef BEAM_RUST_HOST
    const auto arg = [&](const char *name) -> beam::server_info::Text {
      const auto found = args.find(name);
      return found == args.end() ? beam::server_info::Text {} : beam::server_info::view(found->second);
    };
    const bool remote = named_cert_p->uuid != http::unique_id;
    const beam::launch::Query query {
      beam::server_info::view(mode_text), arg("rikey"), arg("rikeyid"), arg("corever"),
      arg("localAudioPlayMode"), arg("surroundAudioInfo"), arg("gcmap"), arg("scaleFactor"),
      arg("sops"), arg("hdrMode"), arg("virtualDisplay"), arg("beamrecoverykbps"), remote, use_requested_audio, host_audio,
      named_cert_p->always_use_virtual_display,
    };
    beam::launch::Prepared prepared {};
    const auto erase_key = util::fail_guard([&]() { OPENSSL_cleanse(prepared.key, sizeof(prepared.key)); });
    if (const auto status = beam::launch::beam_launch_prepare(&query, &prepared); status != 200) {
      reply.fail(status, status == 400 ? "Invalid launch parameter" : "Could not initialize session keys", Field::resume);
      return nullptr;
    }

    host_audio = prepared.host_audio;
    launch_session->id = prepared.id;
    if (remote) {
      launch_session->gcm_key.assign(std::begin(prepared.key), std::end(prepared.key));
      launch_session->iv.assign(std::begin(prepared.iv), std::end(prepared.iv));
      launch_session->av_ping_payload.assign(prepared.ping_payload, sizeof(prepared.ping_payload));
      launch_session->control_connect_data = prepared.control_data;
      launch_session->host_audio = prepared.host_audio;
      launch_session->rtsp_encrypted = prepared.rtsp_encrypted;
      launch_session->rtsp_url_scheme = prepared.rtsp_encrypted ? "rtspenc://" : "rtsp://";
    }
    launch_session->width = prepared.width;
    launch_session->height = prepared.height;
    launch_session->fps = prepared.fps;
    launch_session->surround_info = prepared.surround_info;
    launch_session->gcmap = prepared.gamepad_map;
    launch_session->scale_factor = prepared.scale;
    launch_session->enable_sops = prepared.sops;
    launch_session->enable_hdr = prepared.hdr;
    launch_session->virtual_display = prepared.virtual_display;
    launch_session->beam_recovery_kbps = prepared.recovery_kbps;
#else
    if (use_requested_audio) {
      host_audio = util::from_view(get_arg(args, "localAudioPlayMode"));
    }
    launch_session->id = ++session_id_counter;

    // If launched from client
    if (named_cert_p->uuid != http::unique_id) {
      auto rikey = util::from_hex_vec(get_arg(args, "rikey"), true);
      std::copy(rikey.cbegin(), rikey.cend(), std::back_inserter(launch_session->gcm_key));

      launch_session->host_audio = host_audio;

      // Encrypted RTSP is enabled with client reported corever >= 1
      auto corever = util::from_view(get_arg(args, "corever", "0"));
      launch_session->rtsp_encrypted = corever >= 1;
      if (launch_session->rtsp_encrypted) {
        launch_session->rtsp_cipher = crypto::cipher::gcm_t {
          launch_session->gcm_key, false
        };
      }
      launch_session->rtsp_url_scheme = launch_session->rtsp_encrypted ? "rtspenc://"s : "rtsp://"s;

      // Generate the unique identifiers for this connection that we will send later during RTSP handshake
      unsigned char raw_payload[8];
      RAND_bytes(raw_payload, sizeof(raw_payload));
      launch_session->av_ping_payload = util::hex_vec(raw_payload);
      RAND_bytes((unsigned char *) &launch_session->control_connect_data, sizeof(launch_session->control_connect_data));

      launch_session->iv.resize(16);
      uint32_t prepend_iv = util::endian::big<uint32_t>(util::from_view(get_arg(args, "rikeyid")));
      auto prepend_iv_p = (uint8_t *) &prepend_iv;
      std::copy(prepend_iv_p, prepend_iv_p + sizeof(prepend_iv), std::begin(launch_session->iv));
    }

    std::stringstream mode(mode_text);

    // Split mode by the char "x", to populate width/height/fps
    int x = 0;
    std::string segment;
    while (std::getline(mode, segment, 'x')) {
      if (x == 0) {
        launch_session->width = atoi(segment.c_str());
      }
      if (x == 1) {
        launch_session->height = atoi(segment.c_str());
      }
      if (x == 2) {
        auto fps = atof(segment.c_str());
        if (fps < 1000) {
          fps *= 1000;
        };
        launch_session->fps = (int)fps;
        break;
      }
      x++;
    }

    // Parsing have failed or missing components
    if (x != 2) {
      launch_session->width = 1920;
      launch_session->height = 1080;
      launch_session->fps = 60000; // 60fps * 1000 denominator
    }

    launch_session->enable_sops = util::from_view(get_arg(args, "sops", "0"));
    launch_session->surround_info = util::from_view(get_arg(args, "surroundAudioInfo", "196610"));
    launch_session->gcmap = util::from_view(get_arg(args, "gcmap", "0"));
    launch_session->enable_hdr = util::from_view(get_arg(args, "hdrMode", "0"));
    launch_session->virtual_display = util::from_view(get_arg(args, "virtualDisplay", "0")) || named_cert_p->always_use_virtual_display;
    launch_session->scale_factor = util::from_view(get_arg(args, "scaleFactor", "100"));
#endif

    launch_session->device_name = named_cert_p->name.empty() ? "BeamDisplay"s : named_cert_p->name;
    launch_session->unique_id = named_cert_p->uuid;
    launch_session->beam_user = named_cert_p->beam_user;
    launch_session->beam_pairing_revision = named_cert_p->beam_pairing_revision;
    launch_session->beam_moonlight = is_moonlight(*named_cert_p);
    launch_session->perm = named_cert_p->perm;
    launch_session->surround_params = get_arg(args, "surroundParams", "");

    launch_session->client_do_cmds = named_cert_p->do_cmds;
    launch_session->client_undo_cmds = named_cert_p->undo_cmds;

    launch_session->input_only = input_only;

    return launch_session;
  }

  std::shared_ptr<rtsp_stream::launch_session_t> make_launch_session(
    bool host_audio, bool input_only, const args_t &args, const crypto::named_cert_t *named_cert_p
  ) {
    launch_reply_t reply;
    auto session = prepare_launch_session(host_audio, false, input_only, args, named_cert_p, reply);
    if (!session) {
      throw std::invalid_argument(reply.message);
    }
    return session;
  }

  void remove_session(const pair_session_t &sess) {
    std::lock_guard lock {pairing_mutex};
    pending_pairings.take(sess.client.uniqueID);
  }

  void fail_pair(pair_session_t &sess, pt::ptree &tree, const std::string status_msg) {
    tree.put("root.paired", 0);
    tree.put("root.<xmlattr>.status_code", 400);
    tree.put("root.<xmlattr>.status_message", status_msg);
    remove_session(sess);  // Security measure, delete the session when something went wrong and force a re-pair
    BOOST_LOG(warning) << "Pair attempt failed due to " << status_msg;
  }

  void getservercert(pair_session_t &sess, pt::ptree &tree, const std::string &pin) {
    if (sess.last_phase != PAIR_PHASE::NONE) {
      fail_pair(sess, tree, "Out of order call to getservercert");
      return;
    }
    sess.last_phase = PAIR_PHASE::GETSERVERCERT;

    if (sess.async_insert_pin.salt.size() < 32) {
      fail_pair(sess, tree, "Salt too short");
      return;
    }

    std::string_view salt_view {sess.async_insert_pin.salt.data(), 32};

    auto salt = util::from_hex<std::array<uint8_t, 16>>(salt_view, true);

#ifdef BEAM_RUST_HOST
    if (!sess.exchange.begin(salt, pin)) {
      fail_pair(sess, tree, "Could not initialize pairing");
      return;
    }
#else
    auto key = crypto::gen_aes_key(salt, pin);
    sess.cipher_key = std::make_unique<crypto::aes_t>(key);
#endif

    tree.put("root.paired", 1);
    tree.put("root.plaincert", util::hex_vec(conf_intern.servercert, true));
    tree.put("root.<xmlattr>.status_code", 200);
  }

  void clientchallenge(pair_session_t &sess, pt::ptree &tree, const std::string &challenge) {
    if (sess.last_phase != PAIR_PHASE::GETSERVERCERT) {
      fail_pair(sess, tree, "Out of order call to clientchallenge");
      return;
    }
    sess.last_phase = PAIR_PHASE::CLIENTCHALLENGE;

#ifdef BEAM_RUST_HOST
    const auto x509 = crypto::x509(conf_intern.servercert);
    std::array<std::uint8_t, 48> encrypted;
    if (!x509 || !sess.exchange.challenge(challenge, crypto::signature(x509), encrypted)) {
      fail_pair(sess, tree, "Invalid client challenge");
      return;
    }
#else
    if (!sess.cipher_key) {
      fail_pair(sess, tree, "Cipher key not set");
      return;
    }
    crypto::cipher::ecb_t cipher(*sess.cipher_key, false);

    std::vector<uint8_t> decrypted;
    cipher.decrypt(challenge, decrypted);

    auto x509 = crypto::x509(conf_intern.servercert);
    auto sign = crypto::signature(x509);
    auto serversecret = crypto::rand(16);

    decrypted.insert(std::end(decrypted), std::begin(sign), std::end(sign));
    decrypted.insert(std::end(decrypted), std::begin(serversecret), std::end(serversecret));

    auto hash = crypto::hash({(char *) decrypted.data(), decrypted.size()});
    auto serverchallenge = crypto::rand(16);

    std::string plaintext;
    plaintext.reserve(hash.size() + serverchallenge.size());

    plaintext.insert(std::end(plaintext), std::begin(hash), std::end(hash));
    plaintext.insert(std::end(plaintext), std::begin(serverchallenge), std::end(serverchallenge));

    std::vector<uint8_t> encrypted;
    cipher.encrypt(plaintext, encrypted);

    sess.serversecret = std::move(serversecret);
    sess.serverchallenge = std::move(serverchallenge);
#endif

    tree.put("root.paired", 1);
    tree.put("root.challengeresponse", util::hex_vec(encrypted, true));
    tree.put("root.<xmlattr>.status_code", 200);
  }

  void serverchallengeresp(pair_session_t &sess, pt::ptree &tree, const std::string &encrypted_response) {
    if (sess.last_phase != PAIR_PHASE::CLIENTCHALLENGE) {
      fail_pair(sess, tree, "Out of order call to serverchallengeresp");
      return;
    }
    sess.last_phase = PAIR_PHASE::SERVERCHALLENGERESP;

#ifdef BEAM_RUST_HOST
    std::array<char, 16> secret;
    if (!sess.exchange.response(encrypted_response, secret)) {
      fail_pair(sess, tree, "Invalid server challenge response");
      return;
    }
    std::string serversecret(secret.begin(), secret.end());
#else
    if (!sess.cipher_key || sess.serversecret.empty()) {
      fail_pair(sess, tree, "Cipher key or serversecret not set");
      return;
    }

    std::vector<uint8_t> decrypted;
    crypto::cipher::ecb_t cipher(*sess.cipher_key, false);

    cipher.decrypt(encrypted_response, decrypted);

    sess.clienthash = std::move(decrypted);

    auto serversecret = sess.serversecret;
#endif
    auto sign = crypto::sign256(crypto::pkey(conf_intern.pkey), serversecret);

    serversecret.insert(std::end(serversecret), std::begin(sign), std::end(sign));

    tree.put("root.pairingsecret", util::hex_vec(serversecret, true));
    tree.put("root.paired", 1);
    tree.put("root.<xmlattr>.status_code", 200);
  }

  void clientpairingsecret(pair_session_t &sess, pt::ptree &tree, const std::string &client_pairing_secret) {
    if (sess.moonlight && !beam::users::moonlight_enabled()) {
      fail_pair(sess, tree, "Moonlight clients are disabled");
      return;
    }
    if (!sess.beam_user.empty() && !beam::users::accepts_pairing(sess.beam_user, sess.beam_pairing_revision)) {
      fail_pair(sess, tree, "The assigned Beam account changed. Start pairing again.");
      return;
    }
    if (sess.last_phase != PAIR_PHASE::SERVERCHALLENGERESP) {
      fail_pair(sess, tree, "Out of order call to clientpairingsecret");
      return;
    }
    sess.last_phase = PAIR_PHASE::CLIENTPAIRINGSECRET;

    auto &client = sess.client;

    if (client_pairing_secret.size() <= 16) {
      fail_pair(sess, tree, "Client pairing secret too short");
      return;
    }

    std::string_view secret {client_pairing_secret.data(), 16};
    std::string_view sign {client_pairing_secret.data() + secret.size(), client_pairing_secret.size() - secret.size()};

    auto x509 = crypto::x509(client.cert);
    if (!x509) {
      fail_pair(sess, tree, "Invalid client certificate");
      return;
    }
    auto x509_sign = crypto::signature(x509);

#ifdef BEAM_RUST_HOST
    const bool same_hash = sess.exchange.verify(secret, x509_sign);
#else
    std::string data;
    data.reserve(sess.serverchallenge.size() + x509_sign.size() + secret.size());

    data.insert(std::end(data), std::begin(sess.serverchallenge), std::end(sess.serverchallenge));
    data.insert(std::end(data), std::begin(x509_sign), std::end(x509_sign));
    data.insert(std::end(data), std::begin(secret), std::end(secret));

    auto hash = crypto::hash(data);

    // if hash not correct, probably MITM
    bool same_hash = hash.size() == sess.clienthash.size() && std::equal(hash.begin(), hash.end(), sess.clienthash.begin());
#endif
    const bool verify = crypto::verify256(x509, secret, sign);
    // LAN, VPN and Beam ID prove the same stored password key and keep the same rights.
    // Existing accounts never need a password reset or a separate internet permission.
    if (same_hash && verify) {
      // An account login replaces its old entry. A revoked certificate can
      // also pair again after the administrator has approved a new PIN.
      auto next = client_root;
      std::erase_if(next.named_devices, [&](const p_named_cert_t &named) {
        return (!sess.beam_user.empty() || !account_accepts(*named)) &&
               beam_same_certificate(named->cert, client.cert);
      });

      auto named_cert_p = std::make_shared<crypto::named_cert_t>();
      named_cert_p->name = client.name;
      for (char& c : named_cert_p->name) {
        if (c == '(') c = '[';
        else if (c == ')') c = ']';
      }
      named_cert_p->cert = std::move(client.cert);
      named_cert_p->beam_moonlight = sess.moonlight;
      named_cert_p->beam_device = sess.device_info;
      named_cert_p->uuid = uuid_util::uuid_t::generate().string();
      // If the device is the first one paired with the server, assign full permission.
      if (next.named_devices.empty()) {
        named_cert_p->perm = PERM::_all;
      } else {
        named_cert_p->perm = PERM::_default;
      }

      named_cert_p->enable_legacy_ordering = true;
      named_cert_p->allow_client_commands = true;
      named_cert_p->always_use_virtual_display = false;

      // Beam: logged in with a user name and password: the device has that user's rights
      if (!sess.beam_user.empty()) {
        const auto user = beam::users::find(sess.beam_user);
        if (!user || !user->enabled || user->pairing_revision != sess.beam_pairing_revision) {
          fail_pair(sess, tree, "The assigned Beam account changed. Start pairing again.");
          return;
        }
        named_cert_p->beam_user = sess.beam_user;
        named_cert_p->beam_pairing_revision = sess.beam_pairing_revision;
        named_cert_p->perm = beam_perm_for(*user);
        named_cert_p->allow_client_commands = false;
      }

      if (!add_authorized_client(std::move(next), named_cert_p)) {
        tree.put("root.paired", 0);
        tree.put("root.<xmlattr>.status_code", 503);
        tree.put("root.<xmlattr>.status_message", "Could not save pairing. Try again.");
        remove_session(sess);
        return;
      }
      tree.put("root.paired", 1);
      if (!sess.beam_user.empty()) {
        if (!sess.moonlight) beam::users::attempt_succeeded(sess.beam_user, sess.beam_address);
        BOOST_LOG(info) << "Beam: ["sv << sess.beam_user << "] logged in from ["sv << named_cert_p->name << "] ("sv << sess.beam_address << ')';
      }
    } else {
      tree.put("root.paired", 0);
      BOOST_LOG(warning) << "Pair attempt failed due to same_hash: " << same_hash << ", verify: " << verify;
      if (!sess.moonlight && !sess.beam_user.empty()) {
        BOOST_LOG(warning) << "Beam: wrong password for ["sv << sess.beam_user << "] from "sv << sess.beam_address;
      }
    }

    remove_session(sess);
    tree.put("root.<xmlattr>.status_code", 200);
  }

  template<class T>
  struct tunnel;

  template<>
  struct tunnel<SunshineHTTPS> {
    static auto constexpr to_string = "HTTPS"sv;
  };

  template<>
  struct tunnel<SimpleWeb::HTTP> {
    static auto constexpr to_string = "NONE"sv;
  };

  inline crypto::named_cert_t* get_verified_cert(req_https_t request) {
    return (crypto::named_cert_t*)request->userp.get();
  }

  template <class T>
  void print_req(std::shared_ptr<typename SimpleWeb::ServerBase<T>::Request> request) {
    BOOST_LOG(debug) << "TUNNEL :: "sv << tunnel<T>::to_string;

    BOOST_LOG(debug) << "METHOD :: "sv << request->method;
    BOOST_LOG(debug) << "DESTINATION :: "sv << request->path;

    for (auto &[name, val] : request->header) {
      BOOST_LOG(debug) << name << " -- " << (boost::iequals(name, "Cookie") || boost::iequals(name, "Authorization") ? "REDACTED" : val);
    }

    BOOST_LOG(debug) << " [--] "sv;

    for (auto &[name, val] : request->parse_query_string()) {
      const bool secret = name == "rikey" || name == "salt" || name == "clientcert" || name == "clientchallenge" || name == "serverchallengeresp" || name == "clientpairingsecret";
      BOOST_LOG(debug) << name << " -- " << (secret ? "REDACTED" : val);
    }

    BOOST_LOG(debug) << " [--] "sv;
  }

  template<class T>
  void not_found(std::shared_ptr<typename SimpleWeb::ServerBase<T>::Response> response, std::shared_ptr<typename SimpleWeb::ServerBase<T>::Request> request) {
    print_req<T>(request);

    pt::ptree tree;
    tree.put("root.<xmlattr>.status_code", 404);

    std::ostringstream data;

    pt::write_xml(data, tree);
    response->write(SimpleWeb::StatusCode::client_error_not_found, data.str());
    response->close_connection_after_response = true;
  }

  /**
   * @brief Beam: start a login with a user name and password (a `getservercert` over HTTPS).
   * @details Runs the GameStream pairing handshake with the key derived from the password
   *          in place of the PIN. An unknown user gets a believable salt and a key nobody
   *          knows, so it looks exactly like a wrong password.
   */
  void beam_start_login(const req_https_t &request, const args_t &args, pt::ptree &tree,
      const std::string &unique_id, boost::asio::io_context &io) {
    const auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
    const auto user_name = get_arg(args, "beamuser", "");

    auto refuse = [&](int status, const std::string &message) {
      tree.put("root.paired", 0);
      tree.put("root.<xmlattr>.status_code", status);
      tree.put("root.<xmlattr>.status_message", message);
    };

    if (user_name.empty()) {
      refuse(400, "Не указано имя пользователя");
      return;
    }
    if (unique_id.empty() || unique_id.size() > 128) {
      refuse(400, "Invalid pairing identity");
      return;
    }
    if (!pending_pairings.can_add(unique_id, false)) {
      refuse(503, "Too many pending pairing requests");
      return;
    }

    auto client_cert = util::from_hex_vec(get_arg(args, "clientcert"), true);
    if (!beam_same_certificate(client_cert, get_verified_cert(request)->cert)) {
      refuse(400, "Сертификат в запросе не совпадает с сертификатом TLS");
      return;
    }

    if (!beam::users::attempt_started(user_name, address)) {
      BOOST_LOG(warning) << "Beam: login throttled for ["sv << user_name << "] from "sv << address;
      refuse(429, "Слишком много попыток входа. Подождите несколько минут.");
      return;
    }

    std::string pin;
    std::string user_salt;
    std::string pairing_revision;
    int iterations = beam::users::DEFAULT_ITERATIONS;
    if (const auto user = beam::users::find(user_name); user && user->enabled) {
      pin = user->key;
      user_salt = user->salt;
      pairing_revision = user->pairing_revision;
      iterations = user->iterations;
    } else {
      pin = crypto::rand_alphabet(64, "0123456789abcdef"sv);
      user_salt = beam::users::decoy_salt(user_name);
    }

    pair_session_t sess;
    sess.client.uniqueID = unique_id;
    sess.client.cert = std::move(client_cert);
    sess.client.name = get_arg(args, "devicename", "");
    if (sess.client.name.empty() || sess.client.name == "roth"sv) {
      sess.client.name = address;
    }
    sess.async_insert_pin.salt = get_arg(args, "salt");
    sess.beam_user = user_name;
    sess.beam_pairing_revision = std::move(pairing_revision);
    sess.beam_address = address;

    auto *stored = store_pending_pair(io, std::move(sess));
    if (!stored) {
      refuse(503, "Too many pending pairing requests");
      return;
    }
    getservercert(*stored, tree, pin);
    tree.put("root.beamsalt", user_salt);
    tree.put("root.beamiterations", iterations);
  }

  template <class T>
  void pair(std::shared_ptr<typename SimpleWeb::ServerBase<T>::Response> response, std::shared_ptr<typename SimpleWeb::ServerBase<T>::Request> request, boost::asio::io_context &lookup_io) {
    print_req<T>(request);
    std::lock_guard lock {pairing_mutex};
    prune_pairing_sessions();

    pt::ptree tree;

    auto fg = util::fail_guard([&]() {
      std::ostringstream data;

      pt::write_xml(data, tree);
      response->write(data.str());
      response->close_connection_after_response = true;
    });

    if (pairing_stopping) {
      tree.put("root.<xmlattr>.status_code", 503);
      return;
    }
    if (!config::sunshine.enable_pairing) {
      tree.put("root.<xmlattr>.status_code", 403);
      tree.put("root.<xmlattr>.status_message", "Pairing is disabled for this instance");

      return;
    }

    auto args = request->parse_query_string();
    if (args.find("uniqueid"s) == std::end(args)) {
      tree.put("root.<xmlattr>.status_code", 400);
      tree.put("root.<xmlattr>.status_message", "Missing uniqueid parameter");

      return;
    }

    auto uniqID {get_arg(args, "uniqueid")};

    args_t::const_iterator it;
    if (it = args.find("phrase"); it != std::end(args)) {
      if constexpr (std::is_same_v<SunshineHTTPS, T>) {
        // Beam: the Beam client logs in over HTTPS with a user name and password
        if (it->second == "getservercert"sv && args.find("beamuser") != std::end(args)) {
          beam_start_login(request, args, tree, uniqID, lookup_io);
          return;
        }
      }
      if (it->second == "getservercert"sv) {
        if (!beam::users::moonlight_enabled()) {
          tree.put("root.<xmlattr>.status_code", 403);
          tree.put("root.<xmlattr>.status_message", "Moonlight PIN pairing is disabled");
          return;
        }
        const auto salt = get_arg(args, "salt", "");
        const auto certificate = get_arg(args, "clientcert", "");
        const auto is_hex = [](const std::string &value) {
          return std::all_of(value.begin(), value.end(), [](unsigned char ch) { return std::isxdigit(ch); });
        };
        if (uniqID.empty() || uniqID.size() > 128 || salt.size() != 32 || !is_hex(salt) ||
            certificate.empty() || certificate.size() > 16384 || certificate.size() % 2 || !is_hex(certificate)) {
          tree.put("root.<xmlattr>.status_code", 400);
          tree.put("root.<xmlattr>.status_message", "Invalid pairing identity, salt or certificate");
          return;
        }
        if (!pending_pairings.can_add(uniqID, true)) {
          tree.put("root.<xmlattr>.status_code", 503);
          tree.put("root.<xmlattr>.status_message", "Too many pending pairing requests");
          return;
        }
        pair_session_t sess;
        sess.moonlight = true;
        sess.pairing_id = uuid_util::uuid_t::generate().string();
        sess.beam_address = net::addr_to_normalized_string(request->remote_endpoint().address());

        auto deviceName = device_label(get_arg(args, "devicename", ""));
        if (boost::iequals(deviceName, "roth") || boost::iequals(deviceName, "Moonlight") ||
            boost::iequals(deviceName, "Moonlight Client") || boost::iequals(deviceName, "Legacy Moonlight Client")) {
          deviceName.clear();
        }

        sess.client.uniqueID = std::move(uniqID);
        sess.client.cert = util::from_hex_vec(certificate, true);
        if (!crypto::x509(sess.client.cert)) {
          tree.put("root.<xmlattr>.status_code", 400);
          tree.put("root.<xmlattr>.status_message", "Invalid client certificate");
          return;
        }
        const auto device_id = device_identity(sess.client.cert);
        sess.device_info = {{"id", device_id}, {"reported_name", deviceName}, {"network_name", ""},
                            {"address", sess.beam_address}, {"name_source", deviceName.empty() ? "identity" : "client"}};
        sess.client.name = deviceName.empty() ? "Moonlight " + device_id.substr(0, 12) : deviceName;
        sess.async_insert_pin.salt = salt;
        auto *stored = store_pending_pair(lookup_io, std::move(sess));
        if (!stored) {
          tree.put("root.<xmlattr>.status_code", 503);
          tree.put("root.<xmlattr>.status_message", "Too many pending pairing requests");
          return;
        }

        if (config::sunshine.flags[config::flag::PIN_STDIN]) {
          std::string pin;

          std::cout << "Please insert pin: "sv;
          std::getline(std::cin, pin);

          getservercert(*stored, tree, pin);
        } else {
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
          // Until the administrator selects an account, a new device must not
          // announce a PIN request on behalf of a potentially silent user.
          for (const auto &known : client_root.named_devices) {
            if (!beam_same_certificate(known->cert, stored->client.cert)) continue;
            const auto account = beam::users::find(known->beam_user);
            const bool silent = account ? account->silent : !known->beam_user.empty();
            if (beam::users::notifications().allows_pin_request(true, silent, account.has_value())) {
              system_tray::update_tray_require_pin();
            }
            break;
          }
#endif
          stored->async_insert_pin.response = std::move(response);
          if (deviceName.empty()) {
            lookup_pairing_device(lookup_io, *stored);
          }

          fg.disable();
          return;
        }
      } else if (it->second == "pairchallenge"sv) {
        // Beam: over HTTPS an unknown certificate gets this far too; it is not paired
        bool paired = true;
        if constexpr (std::is_same_v<SunshineHTTPS, T>) {
          paired = !get_verified_cert(request)->beam_guest;
        }
        tree.put("root.paired", paired ? 1 : 0);
        tree.put("root.<xmlattr>.status_code", paired ? 200 : 401);
        return;
      }
    }

    auto *sess = pending_pairings.find(uniqID);
    if (!sess) {
      tree.put("root.<xmlattr>.status_code", 400);
      tree.put("root.<xmlattr>.status_message", "Invalid uniqueid");

      return;
    }

    // Beam: a login goes on over HTTPS with the certificate it started with
    if (!sess->moonlight && !sess->beam_user.empty()) {
      bool same = false;
      if constexpr (std::is_same_v<SunshineHTTPS, T>) {
        same = beam_same_certificate(sess->client.cert, get_verified_cert(request)->cert);
      }
      if (!same) {
        fail_pair(*sess, tree, "Client certificate changed during login");
        return;
      }
    }

    if (it = args.find("clientchallenge"); it != std::end(args)) {
      auto challenge = util::from_hex_vec(it->second, true);
      clientchallenge(*sess, tree, challenge);
    } else if (it = args.find("serverchallengeresp"); it != std::end(args)) {
      auto encrypted_response = util::from_hex_vec(it->second, true);
      serverchallengeresp(*sess, tree, encrypted_response);
    } else if (it = args.find("clientpairingsecret"); it != std::end(args)) {
      auto pairingsecret = util::from_hex_vec(it->second, true);
      clientpairingsecret(*sess, tree, pairingsecret);
    } else {
      tree.put("root.<xmlattr>.status_code", 404);
      tree.put("root.<xmlattr>.status_message", "Invalid pairing request");
    }
  }

  bool pin(std::string pin, std::string name, std::string pairing_id, std::string user) {
    std::lock_guard lock {pairing_mutex};
    prune_pairing_sessions();
    if (!beam::users::moonlight_enabled() || !config::sunshine.enable_pairing || pin.size() != 4 ||
        !std::all_of(pin.begin(), pin.end(), [](unsigned char c) { return c >= '0' && c <= '9'; })) {
      return false;
    }
    pair_session_t *selected = nullptr;
    for (const auto &entry : pending_pairings.snapshot()) {
      const auto &sess = *entry.value;
      const auto &pending = sess.async_insert_pin.response;
      const bool waiting = (pending.has_left() && pending.left()) || (pending.has_right() && pending.right());
      if (!sess.moonlight || !waiting || (!pairing_id.empty() && sess.pairing_id != pairing_id)) {
        continue;
      }
      if (selected) {
        return false;  // Legacy /api/pin must not choose an arbitrary device.
      }
      selected = entry.value;
    }
    if (!selected) {
      return false;
    }
    const auto account = user.empty() ? std::nullopt : beam::users::find(user);
    if (!user.empty() && (!account || !account->enabled)) return false;
    auto &sess = *selected;
    if (sess.last_phase != PAIR_PHASE::NONE || sess.async_insert_pin.salt.size() < 32) {
      return false;
    }
    sess.beam_user = std::move(user);
    if (account) sess.beam_pairing_revision = account->pairing_revision;
    if (!name.empty()) {
      const auto label = device_label(name);
      if (!label.empty()) {
        sess.client.name = label;
      }
    }
    pt::ptree tree;
    // Hold the response separately: getservercert may delete an invalid session.
    auto pending = std::move(sess.async_insert_pin.response);
    getservercert(sess, tree, pin);
    std::ostringstream data;
    pt::write_xml(data, tree);
    if (pending.has_left() && pending.left()) {
      pending.left()->write(data.str());
      pending.left()->close_connection_after_response = true;
    } else if (pending.has_right() && pending.right()) {
      pending.right()->write(data.str());
      pending.right()->close_connection_after_response = true;
    }
    return tree.get<int>("root.paired", 0) == 1;
  }

  nlohmann::json moonlight_status() {
    std::lock_guard lock {pairing_mutex};
    prune_pairing_sessions();
    auto requests = nlohmann::json::array();
    for (const auto &entry : pending_pairings.snapshot()) {
      const auto &sess = *entry.value;
      const auto &pending = sess.async_insert_pin.response;
      const bool waiting = (pending.has_left() && pending.left()) || (pending.has_right() && pending.right());
      if (!sess.moonlight || !waiting) {
        continue;
      }
      requests.push_back({{"id", sess.pairing_id}, {"name", sess.client.name}, {"address", sess.beam_address},
                         {"device", sess.device_info}, {"lookup_pending", sess.device_lookup_pending},
                         {"seconds_left", entry.seconds_left}});
    }
    return {{"status", true}, {"enabled", beam::users::moonlight_enabled()},
            {"pairing_allowed", config::sunshine.enable_pairing}, {"port", net::map_port(PORT_HTTP)},
            {"compatibility_port", config::nvhttp.moonlight_compatibility_port},
            {"compatibility_listening", moonlight_alias_listening}, {"compatibility_error", moonlight_alias_error},
            {"requests", std::move(requests)}};
  }

  bool moonlight_enable(bool enabled) {
    std::vector<std::string> disconnect;
    {
      std::lock_guard lock {pairing_mutex};
      if (!beam::users::set_moonlight_enabled(enabled)) {
        return false;
      }
      if (!enabled) {
        while (auto pending = pending_pairings.take_moonlight()) {
          refuse_pending_pair(*pending, 403, "Moonlight clients are disabled");
        }
        for (const auto &client : client_root.named_devices) {
          if (is_moonlight(*client)) {
            disconnect.push_back(client->uuid);
          }
        }
      }
    }
    for (const auto &uuid : disconnect) {
      find_and_stop_session(uuid, true);
    }
    return true;
  }

  bool moonlight_refuse(const std::string &pairing_id) {
    std::lock_guard lock {pairing_mutex};
    prune_pairing_sessions();
    for (const auto &entry : pending_pairings.snapshot()) {
      const auto &sess = *entry.value;
      if (sess.moonlight && sess.pairing_id == pairing_id) {
        auto removed = pending_pairings.take(sess.client.uniqueID);
        refuse_pending_pair(*removed, 403, "Pairing refused by the server administrator");
        return true;
      }
    }
    return false;
  }

  bool moonlight_assign(const std::string &uuid, const std::string &user, const std::string &name) {
    std::lock_guard lock {pairing_mutex};
    const auto account = beam::users::find(user);
    if (!account || !account->enabled) {
      return false;
    }
    auto next = client_root;
    for (auto &client : next.named_devices) {
      if (client->uuid != uuid || !is_moonlight(*client)) {
        continue;
      }
      client = std::make_shared<crypto::named_cert_t>(*client);
      client->beam_moonlight = true;
      client->beam_user = user;
      client->beam_pairing_revision = account->pairing_revision;
      client->perm = beam_perm_for(*account);
      client->allow_client_commands = false;
      client->always_use_virtual_display = false;
      if (!name.empty()) {
        const auto label = device_label(name);
        if (!label.empty()) {
          client->name = label;
        }
      }
      if (!commit_clients(std::move(next))) return false;
      find_and_stop_session(uuid, true);
      return true;
    }
    return false;
  }

  int active_display_for(const crypto::named_cert_t &device, const args_t &args) {
    const auto channel = get_arg(args, "beamchannel", "");
    if (channel.empty()) {
      return beam_current_display_app_id();
    }
    if (const auto session = rtsp_stream::find_channel_session(device.uuid, channel)) {
      if (const auto target = stream::session::capture_target(*session)) {
        if (const auto display = beam::displays::find_capture(target->requested())) {
          return display->app_id;
        }
      }
    }
    return 0;
  }

#ifdef BEAM_RUST_HOST
  template<class Reply>
  bool write_xml_reply(void *context, const char *data, std::size_t length) noexcept {
    try {
      static_cast<Reply *>(context)->write(SimpleWeb::string_view(data, length));
      return true;
    } catch (...) {
      return false;
    }
  }
#endif

  template<class T>
  void serverinfo(std::shared_ptr<typename SimpleWeb::ServerBase<T>::Response> response, std::shared_ptr<typename SimpleWeb::ServerBase<T>::Request> request) {
    print_req<T>(request);

    const auto capabilities = video::encoder_capabilities();
#ifdef BEAM_RUST_HOST
    static_assert(
      static_cast<uint32_t>(PERM::input_controller) == 0x0100 &&
      static_cast<uint32_t>(beam::access::desktop_inputs) == 0x1e00 &&
      static_cast<uint32_t>(PERM::server_cmd) == 0x00100000 &&
      static_cast<uint32_t>(PERM::_all_actions) == 0x07000000,
      "Update the Rust serverinfo permission flags"
    );
    static_assert(
      SCM_H264 == 0x00000001 && SCM_H264_HIGH8_444 == 0x00040000 &&
      SCM_HEVC == 0x00000100 && SCM_HEVC_MAIN10 == 0x00000200 &&
      SCM_HEVC_REXT8_444 == 0x00080000 && SCM_HEVC_REXT10_444 == 0x00100000 &&
      SCM_AV1_MAIN8 == 0x00010000 && SCM_AV1_MAIN10 == 0x00020000 &&
      SCM_AV1_HIGH8_444 == 0x00200000 && SCM_AV1_HIGH10_444 == 0x00400000,
      "Update the Rust serverinfo codec flags"
    );
    using namespace beam::server_info;
    const auto local_address = net::addr_to_normalized_string(request->local_endpoint().address());
    std::vector<Text> commands;
    Device device {};
    if constexpr (std::is_same_v<SunshineHTTPS, T>) {
      const auto peer = get_verified_cert(request);
      const auto args = request->parse_query_string();
      device = {
        view(peer->beam_user), static_cast<uint32_t>(peer->perm),
        peer->beam_guest ? 0 : active_display_for(*peer, args),
        peer->beam_guest, args.contains("uniqueid"),
        VDISPLAY::driverStatus() == VDISPLAY::DRIVER_STATUS::OK,
      };
      if (!peer->beam_guest && !!(peer->perm & PERM::server_cmd)) {
        commands.reserve(config::sunshine.server_cmds.size());
        for (const auto &command : config::sunshine.server_cmds) {
          commands.push_back(view(command.cmd_name));
        }
      }
    }

    const Snapshot snapshot {
      view(config::nvhttp.sunshine_name), view(VERSION), view(GFE_VERSION),
      view(http::unique_id), view(local_address), commands.data(), commands.size(),
      std::is_same_v<SunshineHTTPS, T> ? &device : nullptr, rtsp_stream::session_count_snapshot(),
      net::map_port(PORT_HTTPS), net::map_port(PORT_HTTP), capabilities.hevc_mode, capabilities.av1_mode,
      {capabilities.yuv444_for_codec[0], capabilities.yuv444_for_codec[1], capabilities.yuv444_for_codec[2]},
      capabilities.independent_displays,
      config::video.max_bitrate,
      capabilities.backend != beam::encoder_capabilities::backend_e::unknown,
      capabilities.backend == beam::encoder_capabilities::backend_e::software,
      capabilities.backend == beam::encoder_capabilities::backend_e::quicksync ||
        capabilities.backend == beam::encoder_capabilities::backend_e::nvenc,
    };
    using Reply = typename SimpleWeb::ServerBase<T>::Response;
    if (!beam_server_info_write(&snapshot, response.get(), write_xml_reply<Reply>)) {
      response->write(SimpleWeb::StatusCode::server_error_internal_server_error);
    }
#else

    int pair_status = 0;
    if constexpr (std::is_same_v<SunshineHTTPS, T>) {
      auto args = request->parse_query_string();
      auto clientID = args.find("uniqueid"s);

      if (clientID != std::end(args) && !get_verified_cert(request)->beam_guest) {
        pair_status = 1;
      }
    }

    auto local_endpoint = request->local_endpoint();

    pt::ptree tree;

    tree.put("root.<xmlattr>.status_code", 200);
    tree.put("root.hostname", config::nvhttp.sunshine_name);

    tree.put("root.appversion", VERSION);
    tree.put("root.GfeVersion", GFE_VERSION);
    tree.put("root.uniqueid", http::unique_id);
    tree.put("root.HttpsPort", net::map_port(PORT_HTTPS));
    tree.put("root.ExternalPort", net::map_port(PORT_HTTP));
    tree.put("root.MaxLumaPixelsHEVC", capabilities.hevc_mode > 1 ? "1869449984" : "0");

    // Beam: the Beam client logs in here with a user name and password
    tree.put("root.BeamServer", 1);
    tree.put("root.BeamVersion", beam::product_version());
    tree.put("root.BeamPreviewSupported", 1);
    tree.put("root.BeamActiveSessions", rtsp_stream::session_count_snapshot());

    // Only include the MAC address for requests sent from paired clients over HTTPS.
    // For HTTP requests, use a placeholder MAC address that Moonlight knows to ignore.
    if constexpr (std::is_same_v<SunshineHTTPS, T>) {
      tree.put("root.mac", platf::get_mac_address(net::addr_to_normalized_string(local_endpoint.address())));

      auto named_cert_p = get_verified_cert(request);
      if (!!(named_cert_p->perm & PERM::server_cmd)) {
        pt::ptree& root_node = tree.get_child("root");

        if (config::sunshine.server_cmds.size() > 0) {
          // Broadcast server_cmds
          for (const auto& cmd : config::sunshine.server_cmds) {
            pt::ptree cmd_node;
            cmd_node.put_value(cmd.cmd_name);
            root_node.push_back(std::make_pair("ServerCommand", cmd_node));
          }
        }
      } else {
        BOOST_LOG(debug) << "Permission Get ServerCommand denied for [" << named_cert_p->name << "] (" << (uint32_t)named_cert_p->perm << ")";
      }

      tree.put("root.Permission", std::to_string((uint32_t)named_cert_p->perm));

      // Beam: who the device is logged in as, and whether it may control this computer
      if (!named_cert_p->beam_user.empty()) {
        tree.put("root.BeamUser", named_cert_p->beam_user);
      }
      tree.put("root.BeamControl", !!(named_cert_p->perm & beam::access::desktop_inputs) ? 1 : 0);
      tree.put("root.BeamGamepad", !!(named_cert_p->perm & PERM::input_controller) ? 1 : 0);
#ifdef _WIN32
      const auto drawing_user = beam::users::find(named_cert_p->beam_user);
      tree.put("root.BeamDrawingSupported", 1);
      tree.put("root.BeamDrawingProtocol", 2);
      tree.put("root.BeamDrawingAllModes", 1);
      tree.put("root.BeamDrawing", drawing_user && drawing_user->enabled && drawing_user->drawing ? 1 : 0);
#endif

    #ifdef _WIN32
      tree.put("root.VirtualDisplayCapable", true);
      if (!!(named_cert_p->perm & PERM::_all_actions)) {
        tree.put("root.VirtualDisplayDriverReady", VDISPLAY::driverStatus() == VDISPLAY::DRIVER_STATUS::OK);
      } else {
        tree.put("root.VirtualDisplayDriverReady", true);
      }
    #endif
    } else {
      tree.put("root.mac", "00:00:00:00:00:00");
      tree.put("root.Permission", "0");
    }

    // Moonlight clients track LAN IPv6 addresses separately from LocalIP which is expected to
    // always be an IPv4 address. If we return that same IPv6 address here, it will clobber the
    // stored LAN IPv4 address. To avoid this, we need to return an IPv4 address in this field
    // when we get a request over IPv6.
    //
    // HACK: We should return the IPv4 address of local interface here, but we don't currently
    // have that implemented. For now, we will emulate the behavior of GFE+GS-IPv6-Forwarder,
    // which returns 127.0.0.1 as LocalIP for IPv6 connections. Moonlight clients with IPv6
    // support know to ignore this bogus address.
    if (local_endpoint.address().is_v6() && !local_endpoint.address().to_v6().is_v4_mapped()) {
      tree.put("root.LocalIP", "127.0.0.1");
    } else {
      tree.put("root.LocalIP", net::addr_to_normalized_string(local_endpoint.address()));
    }

    uint32_t codec_mode_flags = SCM_H264;
    if (capabilities.yuv444_for_codec[0]) {
      codec_mode_flags |= SCM_H264_HIGH8_444;
    }
    if (capabilities.hevc_mode >= 2) {
      codec_mode_flags |= SCM_HEVC;
      if (capabilities.yuv444_for_codec[1]) {
        codec_mode_flags |= SCM_HEVC_REXT8_444;
      }
    }
    if (capabilities.hevc_mode >= 3) {
      codec_mode_flags |= SCM_HEVC_MAIN10;
      if (capabilities.yuv444_for_codec[1]) {
        codec_mode_flags |= SCM_HEVC_REXT10_444;
      }
    }
    if (capabilities.av1_mode >= 2) {
      codec_mode_flags |= SCM_AV1_MAIN8;
      if (capabilities.yuv444_for_codec[2]) {
        codec_mode_flags |= SCM_AV1_HIGH8_444;
      }
    }
    if (capabilities.av1_mode >= 3) {
      codec_mode_flags |= SCM_AV1_MAIN10;
      if (capabilities.yuv444_for_codec[2]) {
        codec_mode_flags |= SCM_AV1_HIGH10_444;
      }
    }
    tree.put("root.ServerCodecModeSupport", codec_mode_flags);
    tree.put("root.BeamIndependentDisplays", capabilities.independent_displays ? 1 : 0);

    tree.put("root.PairStatus", pair_status);

    if constexpr (std::is_same_v<SunshineHTTPS, T>) {
      // Beam: every connection starts or joins the desktop stream with a launch request,
      // so the client never asks to resume or quit an application
      tree.put("root.currentgame", 0);
      tree.put("root.currentgameuuid", "");
      tree.put("root.state", "SUNSHINE_SERVER_FREE");
      if (!get_verified_cert(request)->beam_guest) {
        tree.put("root.BeamDisplay", active_display_for(*get_verified_cert(request), request->parse_query_string()));
      }
    } else {
      tree.put("root.currentgame", 0);
      tree.put("root.currentgameuuid", "");
      tree.put("root.state", "SUNSHINE_SERVER_FREE");
    }

    std::ostringstream data;

    pt::write_xml(data, tree);
    response->write(data.str());
#endif
    response->close_connection_after_response = true;
  }

  nlohmann::json get_all_clients() {
    std::list<std::string> connected_uuids = rtsp_stream::get_all_session_uuids();
    std::lock_guard lock {pairing_mutex};
    nlohmann::json named_cert_nodes = nlohmann::json::array();
    client_t &client = client_root;

    for (const auto &named_cert : client.named_devices) {
      if (!account_accepts(*named_cert)) continue;
      nlohmann::json named_cert_node;
      named_cert_node["name"] = named_cert->name;
      named_cert_node["uuid"] = named_cert->uuid;
      named_cert_node["display_mode"] = named_cert->display_mode;
      named_cert_node["perm"] = static_cast<uint32_t>(named_cert->perm);
      named_cert_node["enable_legacy_ordering"] = named_cert->enable_legacy_ordering;
      named_cert_node["allow_client_commands"] = named_cert->allow_client_commands;
      named_cert_node["always_use_virtual_display"] = named_cert->always_use_virtual_display;
      named_cert_node["beam_user"] = named_cert->beam_user;
      named_cert_node["moonlight"] = is_moonlight(*named_cert);
      named_cert_node["device"] = named_cert->beam_device;

      // Add "do" commands if available
      if (!named_cert->do_cmds.empty()) {
        nlohmann::json do_cmds_node = nlohmann::json::array();
        for (const auto &cmd : named_cert->do_cmds) {
          do_cmds_node.push_back(crypto::command_entry_t::serialize(cmd));
        }
        named_cert_node["do"] = do_cmds_node;
      }

      // Add "undo" commands if available
      if (!named_cert->undo_cmds.empty()) {
        nlohmann::json undo_cmds_node = nlohmann::json::array();
        for (const auto &cmd : named_cert->undo_cmds) {
          undo_cmds_node.push_back(crypto::command_entry_t::serialize(cmd));
        }
        named_cert_node["undo"] = undo_cmds_node;
      }

      // Determine connection status
      bool connected = false;
      if (connected_uuids.empty()) {
        connected = false;
      } else {
        for (auto it = connected_uuids.begin(); it != connected_uuids.end(); ++it) {
          if (*it == named_cert->uuid) {
            connected = true;
            connected_uuids.erase(it);
            break;
          }
        }
      }
      named_cert_node["connected"] = connected;

      named_cert_nodes.push_back(named_cert_node);
    }

    return named_cert_nodes;
  }

  /**
   * @brief Beam: a request handler for logged-in devices only.
   * @details The TLS layer lets a client that is not logged in through so it can log in;
   *          it gets 401 here, as it got from the TLS layer before.
   */
  template<class F>
  auto beam_paired_only(F handler) {
    return [handler](resp_https_t response, req_https_t request) {
      const auto client = get_verified_cert(request);
      if (client->beam_guest || !account_accepts(*client) || (is_moonlight(*client) && !beam::users::moonlight_enabled())) {
        print_req<SunshineHTTPS>(request);
        pt::ptree tree;
        tree.put("root.<xmlattr>.status_code"s, 401);
        tree.put("root.<xmlattr>.query"s, request->path);
        tree.put("root.<xmlattr>.status_message"s, "The client is not authorized. Certificate verification failed."s);
        std::ostringstream data;
        pt::write_xml(data, tree);
        response->write(data.str());
        response->close_connection_after_response = true;
        return;
      }
      handler(response, request);
    };
  }


  /**
   * @brief Beam: the account whose rights a device has.
   * @details A device logged in as a Beam user has that user's rights and allowed screens.
   *          PIN-paired Moonlight clients can use the same account rights. Older unassigned
   *          PIN devices retain their device permissions until assigned to an account.
   */
  beam::users::user_t beam_user_of(const crypto::named_cert_t &named_cert) {
    if (!named_cert.beam_user.empty()) {
      if (auto user = beam::users::find(named_cert.beam_user)) {
        user->enabled = user->enabled && user->pairing_revision == named_cert.beam_pairing_revision &&
                        (!is_moonlight(named_cert) || beam::users::moonlight_enabled());
        return *user;
      }
      beam::users::user_t missing;
      missing.enabled = false;
      missing.control = false;
      return missing;
    }
    beam::users::user_t user;
    user.name = named_cert.name;
    user.control = !!(named_cert.perm & beam::access::desktop_inputs);
    user.gamepad = !!(named_cert.perm & PERM::input_controller);
    user.enabled = !!(named_cert.perm & PERM::_allow_view) && beam::users::moonlight_enabled();
    return user;
  }

  bool beam_launch_allowed(rtsp_stream::launch_session_t &session) {
    if (session.unique_id == http::unique_id) {
      return true;
    }
    std::lock_guard lock {pairing_mutex};
    for (const auto &client : client_root.named_devices) {
      if (client->uuid != session.unique_id) {
        continue;
      }
      if (client->beam_user != session.beam_user ||
          client->beam_pairing_revision != session.beam_pairing_revision) return false;
      const auto user = beam_user_of(*client);
      if (!user.enabled || (proc::proc.virtual_display && !user.control)) {
        return false;
      }
      if (const auto display = beam::displays::find_capture(session.beam_target ? session.beam_target->requested() : video::beam_current_display());
          display && !beam::displays::allowed(user, *display)) {
        return false;
      }
      session.beam_user = client->beam_user;
      session.perm = client->beam_user.empty() ? client->perm : beam_perm_for(user);
      session.perm = beam::access::effective_permissions(session.perm, session.beam_view_only, session.beam_gamepad_blocked);
      return !!(session.perm & PERM::_allow_view);
    }
    return false;
  }

  bool beam_launch_is_current(const rtsp_stream::launch_session_t &session) {
    if (session.unique_id == http::unique_id) return true;
    std::lock_guard lock {pairing_mutex};
    return std::ranges::any_of(client_root.named_devices, [&](const auto &device) {
      return device->uuid == session.unique_id && device->beam_user == session.beam_user &&
             device->beam_pairing_revision == session.beam_pairing_revision && account_accepts(*device) &&
             (!is_moonlight(*device) || beam::users::moonlight_enabled());
    });
  }

  /**
   * @brief Beam: the one "application" behind every screen: the desktop, no program.
   * @details It ends with the last stream (terminate on pause), which also removes a
   *          virtual screen and restores the display settings.
   *
   * @param virtual_screen Whether Beam creates a virtual screen for it.
   */
  proc::ctx_t beam_desktop_ctx(bool virtual_screen) {
    proc::ctx_t ctx;
    ctx.idx = "0";
    ctx.uuid = virtual_screen ? "BEAM-VIRTUAL-SCREEN" : "BEAM-DESKTOP";
    ctx.name = virtual_screen ? "Виртуальный экран" : "Рабочий стол";
    ctx.id = std::to_string(beam::displays::app_id_of(ctx.uuid));
    ctx.virtual_display = virtual_screen;
    ctx.virtual_display_primary = true;
    ctx.scale_factor = 100;
    ctx.use_app_identity = false;
    ctx.per_client_app_identity = false;
    ctx.allow_client_commands = false;
    ctx.terminate_on_pause = true;
    ctx.elevated = false;
    ctx.auto_detach = true;
    ctx.wait_all = false;
    ctx.exit_timeout = 5s;
    return ctx;
  }

  /**
   * @brief Beam: why switching the shared capture to a screen is not allowed, or empty.
   * @details Legacy clients follow one shared selection. Refuse a switch when another
   *          legacy user may not see that screen; independent windows retain their target.
   */
  std::string beam_display_change_error(const beam::displays::display_t &display, const crypto::named_cert_t &requester) {
    if (video::beam_current_display() == display.capture_name) {
      return {};
    }
    for (const auto &uuid : rtsp_stream::get_all_session_uuids()) {
      const auto sessions = rtsp_stream::find_sessions(uuid);
      if (std::none_of(sessions.begin(), sessions.end(), [](const auto &session) { return !stream::session::capture_target(*session); })) continue;
      if (uuid == requester.uuid) {
        continue;
      }
      for (const auto &named_cert_p : client_root.named_devices) {
        if (named_cert_p->uuid == uuid && !beam::displays::allowed(beam_user_of(*named_cert_p), display)) {
          return "Этот экран недоступен другому подключённому пользователю ("s + named_cert_p->name + ")";
        }
      }
    }
    return {};
  }

  /**
   * @brief Beam: the app ID of the screen streamed now, 0 when nothing is streamed.
   */
  int beam_current_display_app_id() {
    if (proc::proc.running() <= 0) {
      return 0;
    }
    if (proc::proc.virtual_display) {
      return beam::displays::app_id_of(beam::displays::VIRTUAL_ID);
    }
    if (const auto current = video::beam_current_display(); !current.empty()) {
      if (const auto display = beam::displays::find_capture(current)) {
        return display->app_id;
      }
    }
    return 0;
  }

  void applist(resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);

    const auto capabilities = video::encoder_capabilities();
#ifdef BEAM_RUST_HOST
    using namespace beam::server_info;
    const auto device = get_verified_cert(request);
    const bool allowed = !!(device->perm & PERM::_all_actions);
    const auto displays = allowed ? beam::displays::list_for(beam_user_of(*device)) : std::vector<beam::displays::display_t> {};
    if (!allowed) {
      BOOST_LOG(debug) << "Permission ListApp denied for [" << device->name << "] (" << (uint32_t)device->perm << ")";
    }
    std::vector<Display> snapshot;
    snapshot.reserve(displays.size());
    for (const auto &display : displays) {
      snapshot.push_back({
        view(display.name), display.app_id, display.number, display.width, display.height,
        display.refresh, display.x, display.y, display.primary, display.is_virtual,
      });
    }
    using Reply = typename SimpleWeb::ServerBase<SunshineHTTPS>::Response;
    if (!beam_app_list_write(snapshot.data(), snapshot.size(), allowed, capabilities.hevc_mode >= 3,
          response.get(), write_xml_reply<Reply>)) {
      response->write(SimpleWeb::StatusCode::server_error_internal_server_error);
    }
    response->close_connection_after_response = true;
#else

    pt::ptree tree;

    auto g = util::fail_guard([&]() {
      std::ostringstream data;

      pt::write_xml(data, tree);
      response->write(data.str());
      response->close_connection_after_response = true;
    });

    auto &apps = tree.add_child("root", pt::ptree {});

    apps.put("<xmlattr>.status_code", 200);

    auto named_cert_p = get_verified_cert(request);
    if (!!(named_cert_p->perm & PERM::_all_actions)) {
      // Beam: the screens the device's user may see, instead of the applications
      const auto user = beam_user_of(*named_cert_p);
      for (const auto &display : beam::displays::list_for(user)) {
        pt::ptree app;
        app.put("IsHdrSupported"s, capabilities.hevc_mode >= 3 ? 1 : 0);
        if (display.is_virtual) {
          // Created at the resolution and frame rate the client asks for
          app.put("AppTitle"s, display.name);
          app.put("BeamVirtual", 1);
        } else {
          app.put("AppTitle"s, std::format("{}. {} ({}×{}){}", display.number, display.name, display.width, display.height, display.primary ? ", основной" : ""));
        }
        app.put("ID", display.app_id);
        app.put("UUID", "");
        app.put("IDX", display.number);
        app.put("BeamNumber", display.number);
        app.put("BeamName", display.name);
        app.put("BeamWidth", display.width);
        app.put("BeamHeight", display.height);
        app.put("BeamRefresh", display.refresh);
        app.put("BeamPrimary", display.primary ? 1 : 0);
        app.put("BeamX", display.x);
        app.put("BeamY", display.y);
        apps.push_back(std::make_pair("App", std::move(app)));
      }
      return;

      auto current_appid = proc::proc.running();
      auto should_hide_inactive_apps = config::input.enable_input_only_mode && current_appid > 0 && current_appid != proc::input_only_app_id;

      auto app_list = proc::proc.get_apps();

      bool enable_legacy_ordering = config::sunshine.legacy_ordering && named_cert_p->enable_legacy_ordering;
      size_t bits;
      if (enable_legacy_ordering) {
        bits = zwpad::pad_width_for_count(app_list.size());
      }

      for (size_t i = 0; i < app_list.size(); i++) {
        auto& app = app_list[i];
        auto appid = util::from_view(app.id);
        if (should_hide_inactive_apps) {
          if (
            appid != current_appid
            && appid != proc::input_only_app_id
            && appid != proc::terminate_app_id
          ) {
            continue;
          }
        } else {
          if (appid == proc::terminate_app_id) {
            continue;
          }
        }

        std::string app_name;
        if (enable_legacy_ordering) {
          app_name = zwpad::pad_for_ordering(app.name, bits, i);
        } else {
          app_name = app.name;
        }

        pt::ptree app_node;

        app_node.put("IsHdrSupported"s, capabilities.hevc_mode == 3 ? 1 : 0);
        app_node.put("AppTitle"s, app_name);
        app_node.put("UUID", app.uuid);
        app_node.put("IDX", app.idx);
        app_node.put("ID", app.id);

        apps.push_back(std::make_pair("App", std::move(app_node)));
      }
    } else {
      BOOST_LOG(debug) << "Permission ListApp denied for [" << named_cert_p->name << "] (" << (uint32_t)named_cert_p->perm << ")";

      pt::ptree app_node;

      app_node.put("IsHdrSupported"s, 0);
      app_node.put("AppTitle"s, "Permission Denied");
      app_node.put("UUID", "");
      app_node.put("IDX", "0");
      app_node.put("ID", "114514");

      apps.push_back(std::make_pair("App", std::move(app_node)));

      return;
    }

#endif
  }

  /// Beam: the early probe must finish before a launch can change display or encoder state.
  beam::encoder_warmup::gate_t beam_encoder_warmup;

  /** @brief Write the GameStream reply with the same field names in both host variants. */
  void write_launch_reply(const resp_https_t &response, const launch_reply_t &reply) {
#ifdef BEAM_RUST_HOST
    const beam::session_start::Reply data {
      beam::server_info::view(reply.message), beam::server_info::view(reply.url), reply.code, reply.field, reply.launch_busy,
    };
    if (!beam::session_start::beam_session_start_reply(&data, response.get(), write_xml_reply<resp_https_t::element_type>)) {
      response->write(SimpleWeb::StatusCode::server_error_internal_server_error);
    }
#else
    pt::ptree tree;
    tree.put("root.<xmlattr>.status_code", reply.code);
    if (!reply.message.empty()) tree.put("root.<xmlattr>.status_message", reply.message);
    if (!reply.url.empty()) tree.put("root.sessionUrl0", reply.url);
    const auto success = reply.code == 200 ? 1 : 0;
    switch (reply.field) {
      case Field::resume: tree.put("root.resume", success); break;
      case Field::gamesession: tree.put("root.gamesession", success); break;
      case Field::cancel: tree.put("root.cancel", success); break;
      case Field::none: break;
    }
    if (reply.launch_busy) tree.put("root.BeamLaunchBusy", 1);
    std::ostringstream data;
    pt::write_xml(data, tree);
    response->write(data.str());
#endif
    response->close_connection_after_response = true;
  }

  /** @brief Build the local RTSP endpoint advertised on a successful start or resume. */
  launch_reply_t launch_success(Field field, const req_https_t &request, const rtsp_stream::launch_session_t &session) {
    return {
      .code = 200,
      .field = field,
      .url = std::format("{}{}:{}", session.rtsp_url_scheme,
                         net::addr_to_url_escaped_string(request->local_endpoint().address()),
                         static_cast<int>(net::map_port(rtsp_stream::RTSP_SETUP_PORT))),
    };
  }

  void launch(bool &host_audio, resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);
    beam_encoder_warmup.begin_launch();

    launch_reply_t reply;
    const auto send_reply = util::fail_guard([&]() { write_launch_reply(response, reply); });

    auto args = request->parse_query_string();

    auto appid_str = get_arg(args, "appid", "0");
    auto appuuid_str = get_arg(args, "appuuid", "");
    auto named_cert_p = get_verified_cert(request);
    const std::string channel {get_arg(args, "beamchannel", "")};
    const bool independent = !channel.empty();
    const std::string parent_channel {get_arg(args, "beamparent", "")};
    bool auxiliary = false;
    if (!parent_channel.empty()) {
      // A client flag alone cannot suppress notifications. Require a running
      // channel belonging to the same authenticated device certificate.
      const auto parent = rtsp_stream::find_channel_session(named_cert_p->uuid, parent_channel);
      if (!independent || !beam::screens::valid_channel(parent_channel) || parent_channel == channel ||
          !parent || stream::session::state(*parent) != stream::session::state_e::RUNNING) {
        reply.fail(409, "Основной сеанс этого устройства уже закрыт; подключитесь заново");
        return;
      }
      auxiliary = true;
    }
    const beam::encoder_capabilities::independent_launch_t independent_launch {
      independent, beam::screens::valid_channel(channel), video::encoder_capabilities()};
    if (!independent_launch.preflight_allowed()) {
      reply.fail(409, "Сервер не поддерживает независимые экраны");
      return;
    }
    if (independent && rtsp_stream::find_channel_session(named_cert_p->uuid, channel)) {
      reply.fail(409, "Это окно уже подключено; дождитесь завершения прежнего сеанса");
      return;
    }

    const rtsp_stream::launch_reservation_t reservation;
    if (!reservation) {
      reply.wait_for_other_launch(Field::gamesession);
      return;
    }

    // Beam: the client launches a screen; behind every screen runs one "application",
    // the desktop (with a virtual screen for that one)
    std::optional<proc::ctx_t> beam_ctx;
    std::optional<beam::displays::display_t> beam_display;
    if (auto display = beam::displays::find_app((int) util::from_view(appid_str))) {
      if (!beam::displays::allowed(beam_user_of(*named_cert_p), *display)) {
        reply.fail(403, "Нет доступа к этому экрану", Field::resume);
        return;
      }
      if (independent && display->is_virtual) {
        reply.fail(409, "Независимые окна пока доступны только для физических мониторов");
        return;
      }
      if (!independent && !display->is_virtual) {
        if (const auto error = beam_display_change_error(*display, *named_cert_p); !error.empty()) {
          reply.fail(409, error, Field::resume);
          return;
        }
      }
      beam_ctx = beam_desktop_ctx(display->is_virtual);
      beam_display = display;
      appid_str = beam_ctx->id;
      appuuid_str = beam_ctx->uuid;

      // The other kind of screen may still be up from a stream that just ended: it goes
      const auto running = proc::proc.running();
      if (running > 0 && std::to_string(running) != beam_ctx->id && proc::proc.get_running_app_uuid().starts_with("BEAM-")) {
        if (rtsp_stream::session_count() == 0) {
          proc::proc.terminate();
        } else {
          reply.fail(409, display->is_virtual ? "Виртуальный экран недоступен, пока идёт трансляция мониторов"
                                       : "Мониторы недоступны, пока идёт трансляция виртуального экрана", Field::resume);
          return;
        }
      }
    }

    if (independent && !beam_display) {
      reply.fail(400, "Для независимого окна требуется монитор");
      return;
    }
    const auto appid = util::from_view(appid_str);
    const auto current_appid = proc::proc.running();
    const auto current_app_uuid = proc::proc.get_running_app_uuid();
    using beam::session_start::Action;
    const beam::session_start::Request state {
      .app = appid,
      .current = current_appid,
      .input_app = proc::input_only_app_id,
      .terminate_app = proc::terminate_app_id,
      .input_mode = config::input.enable_input_only_mode,
      .input_uuid = appuuid_str == REMOTE_INPUT_UUID,
      .terminate_uuid = appuuid_str == TERMINATE_APP_UUID,
      .has_uuid = !appuuid_str.empty(),
      .matching_uuid = !appuuid_str.empty() && appuuid_str == current_app_uuid,
      .may_launch = !!(named_cert_p->perm & PERM::launch),
      .may_view = !!(named_cert_p->perm & PERM::_allow_view),
      .has_parameters = args.contains("rikey"s) && args.contains("rikeyid"s) &&
                        args.contains("localAudioPlayMode"s) && (args.contains("appid"s) || args.contains("appuuid"s)),
    };
    const auto action = beam::session_start::beam_session_start_action(&state);
    BOOST_LOG(verbose) << "Launching app [" << appid_str << "] with UUID [" << appuuid_str << "]";
    switch (action) {
      case Action::permission_denied:
        BOOST_LOG(debug) << "Permission LaunchApp denied for [" << named_cert_p->name << "] (" << (uint32_t)named_cert_p->perm << ")";
        reply.fail(403, "Permission denied", Field::resume);
        return;
      case Action::missing_parameter:
        reply.fail(400, "Missing a required launch parameter", Field::resume);
        return;
      case Action::terminate:
        proc::proc.terminate();
        reply.fail(410, "App terminated.", Field::resume);
        return;
      case Action::app_busy:
        reply.fail(400, "An app is already running on this host", Field::resume);
        return;
      case Action::no_target:
        reply.fail(403, "No application selected", Field::gamesession);
        return;
      case Action::start:
      case Action::join:
      case Action::input_only:
        break;
    }
    const bool is_input_only = action == Action::input_only;

    auto launch_session = prepare_launch_session(host_audio, true, is_input_only, args, named_cert_p, reply);
    if (!launch_session) return;

    if (beam_ctx) {
      // Beam: viewing blocks desktop input/clipboard; the independent gamepad grant remains.
      launch_session->beam_view_only = get_arg(args, "beamview", "0") == "1"sv;
      launch_session->beam_gamepad_blocked = get_arg(args, "beamgamepad", "1") == "0"sv;
      launch_session->perm = beam::access::effective_permissions(launch_session->perm, launch_session->beam_view_only, launch_session->beam_gamepad_blocked);
      launch_session->virtual_display = beam_display->is_virtual;
      if (independent) {
        launch_session->beam_channel = channel;
        launch_session->beam_auxiliary = auxiliary;
        launch_session->beam_target = std::make_shared<beam::screens::capture_target_t>(beam_display->capture_name);
      } else {
        video::beam_request_display(beam_display->is_virtual ? std::string {} : beam_display->capture_name);
      }
    }

    auto encryption_mode = net::encryption_mode_for_address(request->remote_endpoint().address());
    if (!launch_session->rtsp_encrypted && encryption_mode == config::ENCRYPTION_MODE_MANDATORY) {
      BOOST_LOG(error) << "Rejecting client that cannot comply with mandatory encryption requirement"sv;

      reply.fail(403, "Encryption is mandatory for this host but unsupported by the client", Field::gamesession);

      return;
    }

    bool no_active_sessions = rtsp_stream::session_count() == 0;

    if (is_input_only) {
      BOOST_LOG(info) << "Launching input only session..."sv;

      launch_session->client_do_cmds.clear();
      launch_session->client_undo_cmds.clear();

      // Still probe encoders once, if input only session is launched first
      // But we're ignoring if it's successful or not
      if (no_active_sessions && !proc::proc.virtual_display) {
        video::probe_encoders();
        if (current_appid == 0) {
          proc::proc.launch_input_only();
        }
      }
    } else if (action == Action::join) {
      BOOST_LOG(debug) << "Resuming app [" << proc::proc.get_last_run_app_name() << "] from launch app path...";

      if (!proc::proc.allow_client_commands || !named_cert_p->allow_client_commands) {
        launch_session->client_do_cmds.clear();
        launch_session->client_undo_cmds.clear();
      }

      if (current_appid == proc::input_only_app_id) {
        launch_session->input_only = true;
      }

      if (no_active_sessions) {
        const auto display_config = beam::screens::session_config(config::video, proc::proc.virtual_display);
        display_device::configure_display(display_config, *launch_session);
        if (!proc::proc.virtual_display && video::probe_encoders()) {
          reply.fail(503, "Failed to initialize video capture/encoding. Is a display connected and turned on?", Field::resume);

          return;
        }
      }
    } else if (beam_ctx) {
      launch_session->client_do_cmds.clear();
      launch_session->client_undo_cmds.clear();

      auto err = proc::proc.execute(*beam_ctx, launch_session);
      if (err) {
        reply.fail(err,
          err == 503
          ? (beam_display->is_virtual
              ? "Не удалось открыть виртуальный экран. Проверьте драйвер виртуального дисплея."
              : "Не удалось начать захват экрана или кодирование видео. Подключён и включён ли монитор?")
          : "Не удалось открыть экран", Field::gamesession);

        return;
      }
    } else {
      const auto& apps = proc::proc.get_apps();
      auto app_iter = std::find_if(apps.begin(), apps.end(), [&appid_str, &appuuid_str](const auto _app) {
        return _app.id == appid_str || _app.uuid == appuuid_str;
      });

      if (app_iter == apps.end()) {
        BOOST_LOG(error) << "Couldn't find app with ID ["sv << appid_str << "] or UUID ["sv << appuuid_str << ']';
        reply.fail(404, "Cannot find requested application", Field::gamesession);
        return;
      }

      if (!app_iter->allow_client_commands) {
        launch_session->client_do_cmds.clear();
        launch_session->client_undo_cmds.clear();
      }

      auto err = proc::proc.execute(*app_iter, launch_session);
      if (err) {
        reply.fail(err,
          err == 503
          ? "Failed to initialize video capture/encoding. Is a display connected and turned on?"
          : "Failed to start the specified application", Field::gamesession);

        return;
      }
    }

    // The early probe may have failed since the last advertisement. Let the authorized
    // launch restore an encoder normally, then require its actual parallel-capture support.
    if (independent && !independent_launch.stream_allowed(video::beam_independent_displays_supported())) {
      reply.fail(409, "Сервер не поддерживает независимые экраны", Field::gamesession);
      return;
    }

    auto success = launch_success(Field::gamesession, request, *launch_session);
    if (!reservation.raise(std::move(launch_session))) {
      reply.wait_for_other_launch(Field::gamesession);
      return;
    }
    reply = std::move(success);
  }

  void resume(bool &host_audio, resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);
    beam_encoder_warmup.begin_launch();

    launch_reply_t reply;
    const auto send_reply = util::fail_guard([&]() { write_launch_reply(response, reply); });

    auto named_cert_p = get_verified_cert(request);
    if (!(named_cert_p->perm & PERM::_allow_view)) {
      BOOST_LOG(debug) << "Permission ViewApp denied for [" << named_cert_p->name << "] (" << (uint32_t)named_cert_p->perm << ")";

      reply.fail(403, "Permission denied", Field::resume);

      return;
    }

    const rtsp_stream::launch_reservation_t reservation;
    if (!reservation) {
      reply.wait_for_other_launch(Field::resume);
      return;
    }

    auto current_appid = proc::proc.running();
    if (current_appid == 0) {
      reply.fail(503, "No running app to resume", Field::resume);

      return;
    }

    auto args = request->parse_query_string();
    if (
      args.find("rikey"s) == std::end(args) ||
      args.find("rikeyid"s) == std::end(args)
    ) {
      reply.fail(400, "Missing a required resume parameter", Field::resume);

      return;
    }

    // A resume must obey the same display permissions as a launch. It always joins
    // the currently captured screen; Beam clients launch the explicitly selected screen.
    const auto user = beam_user_of(*named_cert_p);
    const auto current = beam::displays::find_app(beam_current_display_app_id());
    if (!user.enabled || !current || !beam::displays::allowed(user, *current)) {
      reply.fail(403, "Нет доступа к текущему экрану", Field::resume);
      return;
    }

    // Newer Moonlight clients send localAudioPlayMode on /resume too,
    // so we should use it if it's present in the args and there are
    // no active sessions we could be interfering with.
    const bool no_active_sessions {rtsp_stream::session_count() == 0};
    const bool use_requested_audio = no_active_sessions && args.find("localAudioPlayMode"s) != std::end(args);
    auto launch_session = prepare_launch_session(host_audio, use_requested_audio, false, args, named_cert_p, reply);
    if (!launch_session) return;
    launch_session->beam_view_only = get_arg(args, "beamview", "0") == "1"sv;
    launch_session->beam_gamepad_blocked = get_arg(args, "beamgamepad", "1") == "0"sv;
    launch_session->perm = beam::access::effective_permissions(launch_session->perm, launch_session->beam_view_only, launch_session->beam_gamepad_blocked);

    if (!proc::proc.allow_client_commands || !named_cert_p->allow_client_commands) {
      launch_session->client_do_cmds.clear();
      launch_session->client_undo_cmds.clear();
    }

    if (config::input.enable_input_only_mode && current_appid == proc::input_only_app_id) {
      launch_session->input_only = true;
    }

    if (no_active_sessions) {
      // Replacing a pending restore also covers a virtual display being resumed.
      const auto display_config = beam::screens::session_config(config::video, proc::proc.virtual_display);
      display_device::configure_display(display_config, *launch_session);

      // Probe encoders again before streaming to ensure our chosen
      // encoder matches the active GPU (which could have changed
      // due to hotplugging, driver crash, primary monitor change,
      // or any number of other factors).
      if (!proc::proc.virtual_display && video::probe_encoders()) {
        reply.fail(503, "Failed to initialize video capture/encoding. Is a display connected and turned on?", Field::resume);

        return;
      }
    }

    auto encryption_mode = net::encryption_mode_for_address(request->remote_endpoint().address());
    if (!launch_session->rtsp_encrypted && encryption_mode == config::ENCRYPTION_MODE_MANDATORY) {
      BOOST_LOG(error) << "Rejecting client that cannot comply with mandatory encryption requirement"sv;

      reply.fail(403, "Encryption is mandatory for this host but unsupported by the client", Field::gamesession);

      return;
    }

    auto success = launch_success(Field::resume, request, *launch_session);
    if (!reservation.raise(std::move(launch_session))) {
      reply.wait_for_other_launch(Field::resume);
      return;
    }
    reply = std::move(success);
  }

  void cancel(resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);

    launch_reply_t reply;
    const auto send_reply = util::fail_guard([&]() { write_launch_reply(response, reply); });

    auto named_cert_p = get_verified_cert(request);
    if (!(named_cert_p->perm & PERM::launch)) {
      BOOST_LOG(debug) << "Permission CancelApp denied for [" << named_cert_p->name << "] (" << (uint32_t)named_cert_p->perm << ")";

      reply.fail(403, "Permission denied", Field::resume);

      return;
    }

    reply = {.code = 200, .field = Field::cancel};

    // Beam: only this device's stream ends; the desktop ends with the last one
    find_and_stop_session(named_cert_p->uuid, true);
  }

  /**
   * @brief Beam: write a status-only XML reply.
   */
  void beam_reply(resp_https_t response, int status, const std::string &message = {}) {
    write_launch_reply(response, {.code = static_cast<std::uint16_t>(status), .message = message});
  }
  /**
   * @brief Beam: switch the shared capture to another monitor during a stream (`appid`).
   * @details The virtual screen is not switched to here: the client starts the stream
   *          again for it (and back from it).
   */
  void beam_switch(resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);

    auto named_cert_p = get_verified_cert(request);
    const auto user = beam_user_of(*named_cert_p);
    auto args = request->parse_query_string();
    const auto display = beam::displays::find_app((int) util::from_view(get_arg(args, "appid", "0")));
    if (!display) {
      beam_reply(response, 404, "Экран не найден");
      return;
    }
    if (!beam::displays::allowed(user, *display)) {
      beam_reply(response, 403, "Нет доступа к этому экрану");
      return;
    }
    if (display->is_virtual || proc::proc.virtual_display) {
      beam_reply(response, 409, "Виртуальный экран открывается новым подключением");
      return;
    }
    const auto channel = get_arg(args, "beamchannel", "");
    if (!channel.empty()) {
      const auto session = rtsp_stream::find_channel_session(named_cert_p->uuid, channel);
      const auto target = session ? stream::session::capture_target(*session) : nullptr;
      if (!target) {
        beam_reply(response, 409, "Нет активного независимого окна");
        return;
      }
      target->request(display->capture_name);
      beam_reply(response, 200);
      return;
    }
    if (const auto error = beam_display_change_error(*display, *named_cert_p); !error.empty()) {
      beam_reply(response, 409, error);
      return;
    }

    video::beam_request_display(display->capture_name);
    BOOST_LOG(info) << "Beam: ["sv << user.name << "] switched to "sv << display->capture_name;

    pt::ptree tree;
    tree.put("root.<xmlattr>.status_code", 200);
    tree.put("root.display", display->app_id);
    std::ostringstream data;
    pt::write_xml(data, tree);
    response->write(data.str());
    response->close_connection_after_response = true;
  }

  /**
   * @brief Beam: turn control on or off for this device's stream (`view=0|1`).
   */
  /** Bounded mTLS feedback for exactly one owned stream. No device-wide setting. */
  void beam_network(resp_https_t response, req_https_t request) {
    if (request->query_string.size() > 2048) { beam_reply(response, 400); return; }
    const auto cert = get_verified_cert(request);
    const auto args = request->parse_query_string();
    const auto channel = get_arg(args, "beamchannel", "");
    std::shared_ptr<stream::session_t> session;
    for (const auto &candidate : rtsp_stream::find_sessions(cert->uuid)) {
      if (!stream::session::channel_match(*candidate, channel)) continue;
      if (session) { beam_reply(response, 409, "Неоднозначный сеанс"); return; }
      session = candidate;
    }
    const auto state = session ? stream::session::network_state(*session) : nullptr;
    if (!state) { beam_reply(response, 409, "Нет видеосеанса"); return; }
    if (get_arg(args, "hello", "") != "1") {
      if (get_arg(args, "epoch", "") != state->epoch) { beam_reply(response, 409, "Сеанс изменился"); return; }
      auto integer = [&](const char *key, int maximum, int &out) {
        const auto value = get_arg(args, key, "");
        if (value.empty() || value.size() > 9) return false;
        int64_t result = 0;
        for (const char c : value) {
          if (c < '0' || c > '9') return false;
          result = result * 10 + c - '0';
          if (result > maximum) return false;
        }
        out = int(result); return true;
      };
      beam::network::sample_t sample;
      int poor = 0;
      if (!integer("rtt", 10000, sample.rtt_ms) || !integer("frames", 100000, sample.received_frames) ||
          !integer("lost", 100000, sample.lost_frames) || !integer("decode_us", 1000000, sample.decode_us) ||
          !integer("poor", 1, poor)) { beam_reply(response, 400); return; }
      sample.poor = poor != 0;
      if (!get_arg(args, "spread", "").empty() && !integer("spread", 10000, sample.spread_ms)) {
        beam_reply(response, 400); return;
      }
      if (!get_arg(args, "packets", "").empty()) {
        int packets = 0, missing = 0;
        if (!integer("packets", 1000000, packets) || !integer("missing", 1000000, missing) || missing > packets) {
          beam_reply(response, 400); return;
        }
        if (packets >= 64) sample.packet_loss_permille = int(int64_t(missing) * 1000 / packets);
      }
      const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
      state->feedback(sample, uint64_t(now));
    }
    pt::ptree tree;
    tree.put("root.<xmlattr>.status_code", 200);
    const int backend = state->backend.load(std::memory_order_acquire);
    tree.put("root.network_version", 1);
#ifdef BEAM_RUST_NETWORK
    tree.put("root.network_policy_revision", beam::network::PolicyRevision);
#else
    tree.put("root.network_policy_revision", 21);
#endif
    tree.put("root.network_active", state->target_kbps.load(std::memory_order_relaxed) > 0 ? 1 : 0);
    tree.put("root.network_ready", backend != 0 ? 1 : 0);
    tree.put("root.network_supported", backend == 1 ? 1 : 0);
    tree.put("root.network_epoch", state->epoch);
    tree.put("root.network_budget_kbps", state->budget_kbps.load(std::memory_order_relaxed));
    tree.put("root.network_video_kbps", state->applied_kbps.load(std::memory_order_relaxed));
    tree.put("root.network_target_kbps", state->target_kbps.load(std::memory_order_relaxed));
    tree.put("root.network_fec_percent", state->fec_percent.load(std::memory_order_relaxed));
    tree.put("root.network_stale_video_frames", state->stale_video_frames.load(std::memory_order_relaxed));
    std::uint64_t input_samples = 0;
    bool input_capped = false;
    const auto input_p95 = stream::session::input_queue_delay(*session, input_samples, input_capped);
    if (input_samples) {
      tree.put("root.network_host_input_queue_p95_ms", input_p95);
      tree.put("root.network_host_input_queue_samples", input_samples);
      tree.put("root.network_host_input_queue_capped", input_capped ? 1 : 0);
    }
    tree.put("root.network_fps_limit", state->frame_limit_fps.load(std::memory_order_relaxed));
    tree.put("root.network_encoder_guard", state->encoder_guard_enabled ? 1 : 0);
    tree.put("root.network_quality_guard", state->quality_guard_enabled ? 1 : 0);
    const auto output = state->encoded_rate.read();
    const auto output_now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const bool fresh_output = output.at && uint64_t(output_now) >= output.at && uint64_t(output_now) - output.at <= 2500 &&
                              output.target == state->applied_kbps.load(std::memory_order_relaxed);
    // Encoded payload before RTP/FEC; zero means unavailable, not a zero-rate stream.
    tree.put("root.network_encoder_output_kbps", fresh_output ? output.kbps : 0);
    std::ostringstream data; pt::write_xml(data, tree);
    response->write(data.str());
    // Keep this authenticated connection alive; telemetry must not force a TLS handshake each second.
  }

  /** Monitor enumeration is expensive. Cache only geometry briefly, never grants. */
  std::optional<beam::displays::display_t> beam_drawing_display(const std::string &owner, const std::string &capture) {
    using clock = std::chrono::steady_clock;
    struct entry_t { std::string capture; std::optional<beam::displays::display_t> display; clock::time_point expires; };
    static std::mutex mutex;
    static std::map<std::string, entry_t> entries;
    const auto now = clock::now();
    {
      std::lock_guard lock(mutex);
      const auto found = entries.find(owner);
      if (found != entries.end() && found->second.capture == capture && found->second.expires > now) return found->second.display;
    }
    const auto display = beam::displays::find_capture(capture);
    {
      std::lock_guard lock(mutex);
      if (entries.size() >= 64) std::erase_if(entries, [&](const auto &value) { return value.second.expires <= now; });
      if (entries.size() < 64 || entries.contains(owner)) entries[owner] = {capture, display, now + 500ms};
    }
    return display;
  }

  /** Authenticated annotations never pass through the input injection path. */
  void beam_drawing(resp_https_t response, req_https_t request) {
#ifndef _WIN32
    beam_reply(response, 501, "Рисование поддерживается сервером Windows"); return;
#else
    if (request->query_string.size() > 512) { beam_reply(response, 400); return; }
    const auto cert = get_verified_cert(request);
    const auto user = beam::users::find(cert->beam_user);
    if (!user || !user->enabled || !user->drawing) { beam_reply(response, 403, "Рисование не разрешено"); return; }
    const auto args = request->parse_query_string();
    const auto channel = get_arg(args, "beamchannel", "");
    std::shared_ptr<stream::session_t> session;
    for (const auto &candidate : rtsp_stream::find_sessions(cert->uuid)) {
      if (!stream::session::channel_match(*candidate, channel)) continue;
      if (session) { beam_reply(response, 409); return; }
      session = candidate;
    }
    if (!session || !stream::session::drawing_allowed(*session)) { beam_reply(response, 409, "Рисование доступно в активном основном сеансе"); return; }
    const auto state = stream::session::network_state(*session);
    if (!state) { beam_reply(response, 409); return; }
    if (request->method == "GET") {
      pt::ptree tree; tree.put("root.<xmlattr>.status_code", 200);
      tree.put("root.drawing_epoch", state->epoch);
      tree.put("root.drawing_protocol", 2);
      std::ostringstream data; pt::write_xml(data, tree); response->write(data.str()); return;
    }
    try {
      const auto body = request->content.string();
      beam::drawing::command_t command;
      command.owner = cert->uuid + "|" + channel + "|" + state->epoch;
      int app = 0;
#ifdef BEAM_RUST_HOST
      beam::drawing::Payload payload {};
      if (const auto status = beam::drawing::beam_drawing_decode(
            beam::server_info::view(body), beam::server_info::view(state->epoch), &payload); status != 200) {
        beam_reply(response, status, status == 409 ? "Сеанс изменился" : "Некорректный рисунок"); return;
      }
      command.clear = payload.clear;
      if (!command.clear) {
        app = payload.app;
        command.seconds = payload.seconds;
        command.color = payload.brush.color;
        command.thickness = payload.brush.thickness;
        command.opacity = payload.brush.opacity;
        command.eraser = payload.eraser;
        command.stroke.assign(payload.stroke, payload.stroke_len);
        command.points.assign(payload.points, payload.points + payload.point_count);
      }
#else
      if (body.size() > 8192) { beam_reply(response, 413); return; }
      const auto json = nlohmann::json::parse(body);
      if (json.value("epoch", "") != state->epoch) { beam_reply(response, 409, "Сеанс изменился"); return; }
      command.clear = json.value("clear", false);
      if (!command.clear) {
        app = json.value("appid", 0);
        const auto protocol = json.find("protocol");
        if (protocol == json.end() || !protocol->is_number_integer() || protocol->get<int64_t>() != 2) {
          beam_reply(response, 400, "Обновите клиент Beam для рисования"); return;
        }
        const auto &seconds = json.at("seconds"), &opacity = json.at("opacity"), &tool = json.at("tool");
        if (!seconds.is_number_integer() || !opacity.is_number_integer() || !tool.is_string()) { beam_reply(response, 400); return; }
        const auto lifetime = seconds.get<int64_t>(), brush_opacity = opacity.get<int64_t>();
        if (lifetime < 1 || lifetime > 60 || brush_opacity < 20 || brush_opacity > 100) { beam_reply(response, 400); return; }
        const auto brush_tool = tool.get<std::string>();
        if (brush_tool != "pen" && brush_tool != "eraser") { beam_reply(response, 400); return; }
        command.seconds = static_cast<int>(lifetime);
        command.opacity = static_cast<int>(brush_opacity);
        command.eraser = brush_tool == "eraser";
        command.stroke = json.at("stroke").get<std::string>();
        const auto color = command.eraser ? 0 : json.at("color").get<int64_t>();
        if (color < 0 || color > 0xffffff) { beam_reply(response, 400); return; }
        command.color = uint32_t(color);
        command.thickness = json.value("size", 4);
        const auto &points = json.at("points");
        if (!points.is_array() || points.empty() || points.size() > 32) { beam_reply(response, 400); return; }
        for (const auto &point : points) {
          if (!point.is_array() || point.size() != 2 || !point[0].is_number_integer() || !point[1].is_number_integer()) {
            beam_reply(response, 400); return;
          }
          command.points.push_back({point[0].get<int>(), point[1].get<int>()});
        }
      }
#endif
      if (!command.clear) {
        const auto target = stream::session::capture_target(*session);
        const auto name = target ? target->active() : video::beam_current_display();
        const auto display = beam_drawing_display(command.owner, name);
        if (!display || !beam::displays::allowed(*user, *display) || app != display->app_id) {
          beam_reply(response, 409, "Выбранный экран изменился"); return;
        }
        command.display = display->id;
        command.x = display->x;
        command.y = display->y;
        command.width = display->width;
        command.height = display->height;
      }
      if (!beam::drawing::valid(command)) { beam_reply(response, 400); return; }
      if (!beam::drawing::submit(std::move(command))) { beam_reply(response, 429, "Рисование временно недоступно"); return; }
      pt::ptree reply; reply.put("root.<xmlattr>.status_code", 200);
      std::ostringstream data; pt::write_xml(data, reply); response->write(data.str());
      // This worker keeps one mTLS connection; never handshake per pointer batch.
    } catch (const std::exception &) { beam_reply(response, 400, "Некорректный рисунок"); }
#endif
  }

  void beam_mode(resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);

    auto named_cert_p = get_verified_cert(request);
    auto args = request->parse_query_string();
    const bool view = get_arg(args, "view", "1") == "1"sv;
    if (!view && !(named_cert_p->perm & beam::access::desktop_inputs)) {
      beam_reply(response, 403, "Нет права управления этим компьютером");
      return;
    }

    const auto session = rtsp_stream::find_channel_session(named_cert_p->uuid, get_arg(args, "beamchannel", ""));
    if (!session) {
      beam_reply(response, 409, "Нет активного сеанса");
      return;
    }
    stream::session::set_view_only(*session, view, named_cert_p->perm);
    BOOST_LOG(info) << "Beam: ["sv << named_cert_p->name << "] input "sv << (view ? "off"sv : "on"sv);
    beam_reply(response, 200);
  }

  /**
   * @brief Beam: forget this device (log out); its stream ends.
   */
  void beam_logout(resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);

    const auto uuid = get_verified_cert(request)->uuid;
    if (unpair_client(uuid)) {
      beam_reply(response, 200);
    } else {
      beam_reply(response, 503, "Не удалось сохранить выход на сервере. Повторите попытку.");
    }
  }


  void appasset(resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);

    auto fg = util::fail_guard([&]() {
      response->write(SimpleWeb::StatusCode::server_error_internal_server_error);
      response->close_connection_after_response = true;
    });

    auto named_cert_p = get_verified_cert(request);

    if (!(named_cert_p->perm & PERM::_all_actions)) {
      BOOST_LOG(debug) << "Permission Get AppAsset denied for [" << named_cert_p->name << "] (" << (uint32_t)named_cert_p->perm << ")";

      fg.disable();
      response->write(SimpleWeb::StatusCode::client_error_unauthorized);
      response->close_connection_after_response = true;
      return;
    }

    auto args = request->parse_query_string();
    auto app_image = proc::proc.get_app_image(util::from_view(get_arg(args, "appid")));

    fg.disable();

    std::ifstream in(app_image, std::ios::binary);
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "image/png");
    response->write(SimpleWeb::StatusCode::success_ok, in, headers);
    response->close_connection_after_response = true;
  }

  void getClipboard(resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);

    auto named_cert_p = get_verified_cert(request);

    if (
      !(named_cert_p->perm & PERM::_allow_view)
      || !(named_cert_p->perm & PERM::clipboard_read)
    ) {
      BOOST_LOG(debug) << "Permission Read Clipboard denied for [" << named_cert_p->name << "] (" << (uint32_t)named_cert_p->perm << ")";

      response->write(SimpleWeb::StatusCode::client_error_unauthorized);
      response->close_connection_after_response = true;
      return;
    }

    auto args = request->parse_query_string();
    auto clipboard_type = get_arg(args, "type");
    if (clipboard_type != "text"sv) {
      BOOST_LOG(debug) << "Clipboard type [" << clipboard_type << "] is not supported!";

      response->write(SimpleWeb::StatusCode::client_error_bad_request);
      response->close_connection_after_response = true;
      return;
    }

    std::list<std::string> connected_uuids = rtsp_stream::get_all_session_uuids();

    bool found = !connected_uuids.empty();

    if (found) {
      found = (std::find(connected_uuids.begin(), connected_uuids.end(), named_cert_p->uuid) != connected_uuids.end());
    }

    if (!found) {
      BOOST_LOG(debug) << "Client ["<< named_cert_p->name << "] trying to get clipboard is not connected to a stream";

      response->write(SimpleWeb::StatusCode::client_error_forbidden);
      response->close_connection_after_response = true;
      return;
    }

    const auto session = rtsp_stream::find_channel_session(named_cert_p->uuid, get_arg(args, "beamchannel", ""));
    if (!session || !(stream::session::permissions(*session) & PERM::clipboard_read)) {
      response->write(SimpleWeb::StatusCode::client_error_forbidden);
      return;
    }
    std::string content = platf::get_clipboard();
    response->write(content);
    return;
  }

  void
  setClipboard(resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);

    auto named_cert_p = get_verified_cert(request);

    if (
      !(named_cert_p->perm & PERM::_allow_view)
      || !(named_cert_p->perm & PERM::clipboard_set)
    ) {
      BOOST_LOG(debug) << "Permission Write Clipboard denied for [" << named_cert_p->name << "] (" << (uint32_t)named_cert_p->perm << ")";

      response->write(SimpleWeb::StatusCode::client_error_unauthorized);
      response->close_connection_after_response = true;
      return;
    }

    auto args = request->parse_query_string();
    auto clipboard_type = get_arg(args, "type");
    if (clipboard_type != "text"sv) {
      BOOST_LOG(debug) << "Clipboard type [" << clipboard_type << "] is not supported!";

      response->write(SimpleWeb::StatusCode::client_error_bad_request);
      response->close_connection_after_response = true;
      return;
    }

    std::list<std::string> connected_uuids = rtsp_stream::get_all_session_uuids();

    bool found = !connected_uuids.empty();

    if (found) {
      found = (std::find(connected_uuids.begin(), connected_uuids.end(), named_cert_p->uuid) != connected_uuids.end());
    }

    if (!found) {
      BOOST_LOG(debug) << "Client ["<< named_cert_p->name << "] trying to set clipboard is not connected to a stream";

      response->write(SimpleWeb::StatusCode::client_error_forbidden);
      response->close_connection_after_response = true;
      return;
    }

    const auto session = rtsp_stream::find_channel_session(named_cert_p->uuid, get_arg(args, "beamchannel", ""));
    if (!session || !(stream::session::permissions(*session) & PERM::clipboard_set)) {
      response->write(SimpleWeb::StatusCode::client_error_forbidden);
      return;
    }
    std::string content = request->content.string();
    if (content.size() > 4 * 1024 * 1024) {
      response->write(SimpleWeb::StatusCode::client_error_bad_request);
      return;
    }

    bool success = platf::set_clipboard(content);

    if (!success) {
      BOOST_LOG(debug) << "Setting clipboard failed!";

      response->write(SimpleWeb::StatusCode::server_error_internal_server_error);
      response->close_connection_after_response = true;
      return;
    }

    response->write();
    return;
  }

  /**
   * @brief Return a small preview of a physical display allowed by the paired account.
   * @details New capture work is suppressed during every active stream.
   */
  void beam_preview(resp_https_t response, req_https_t request) {
    const auto named_cert = get_verified_cert(request);
    const auto user = beam_user_of(*named_cert);
    const auto args = request->parse_query_string();
    const auto display = beam::displays::find_app(static_cast<int>(util::from_view(get_arg(args, "appid", "0"))));
    if (!display || display->is_virtual) {
      response->write(SimpleWeb::StatusCode::client_error_not_found);
      return;
    }
    if (!(named_cert->perm & PERM::_allow_view) || !beam::displays::allowed(user, *display)) {
      response->write(SimpleWeb::StatusCode::client_error_forbidden);
      return;
    }
    const auto image = beam::preview::get(*display, rtsp_stream::session_count_snapshot() == 0);
    const SimpleWeb::CaseInsensitiveMultimap headers {
      {"Content-Type", "image/jpeg"}, {"Cache-Control", "no-store"},
    };
    if (image.empty()) {
      response->write(SimpleWeb::StatusCode::success_no_content, "", headers);
      return;
    }
    response->write(std::string(reinterpret_cast<const char *>(image.data()), image.size()), headers);
  }

  void setup(const std::string &pkey, const std::string &cert) {
    conf_intern.pkey = pkey;
    conf_intern.servercert = cert;
  }

  bool start() {
    auto shutdown_event = mail::man->event<bool>(mail::shutdown);

    auto port_http = net::map_port(PORT_HTTP);
    auto port_https = net::map_port(PORT_HTTPS);
    auto address_family = net::af_from_enum_string(config::sunshine.address_family);

    bool clean_slate = config::sunshine.flags[config::flag::FRESH_STATE];

    if (!clean_slate) {
      load_state();
    }
    {
      std::lock_guard lock {pairing_mutex};
      pairing_stopping = false;
    }

    auto pkey = file_handler::read_file(config::nvhttp.pkey.c_str());
    auto cert = file_handler::read_file(config::nvhttp.cert.c_str());
    setup(pkey, cert);

    // resume doesn't always get the parameter "localAudioPlayMode"
    // launch will store it in host_audio
    bool host_audio {};

    https_server_t https_server {config::nvhttp.cert, config::nvhttp.pkey};
    http_server_t http_server;
    // Let the pending pairing deadline send its response before the transport
    // closes the request.
    const auto pairing_content_timeout = pending_pairings.lifetime().count() + 5;
    https_server.config.timeout_content = pairing_content_timeout;
    http_server.config.timeout_content = pairing_content_timeout;

    const auto set_paired_device = [](const req_https_t &req, p_named_cert_t device) {
      if (is_moonlight(*device) && !beam::users::moonlight_enabled()) return false;
      BOOST_LOG(debug) << "TLS device verified ["sv << device->name << ']';
      req->userp = std::move(device);
      return true;
    };
    const auto set_guest_device = [](const req_https_t &req, crypto::x509_t &x509) {
      if (!x509) return false;
      // Guest access allows discovery and proof of identity during pairing.
      auto guest = std::make_shared<crypto::named_cert_t>();
      guest->cert = crypto::pem(x509);
      guest->perm = PERM::_no;
      guest->beam_guest = true;
      req->userp = std::move(guest);
      BOOST_LOG(debug) << "TLS device is not paired"sv;
      return true;
    };

#if defined(BEAM_RUST_HOST) && defined(_WIN32)
    https_server.verify = [set_paired_device, set_guest_device](req_https_t req, const beam::web::TlsStream &tls) {
      std::lock_guard lock {pairing_mutex};
      std::size_t certificate_size = 0;
      auto certificate = tls.peer_certificate(certificate_size);
      if (!certificate) return false;
      // rustls has already verified that the client holds the leaf's private key.
      if (auto device = paired_certificates.find(certificate, certificate_size); device && account_accepts(*device)) {
        return set_paired_device(req, std::move(device));
      }
      crypto::x509_t x509 {d2i_X509(nullptr, &certificate, static_cast<long>(certificate_size))};
      return set_guest_device(req, x509);
    };
#else
    https_server.verify = [set_paired_device, set_guest_device](req_https_t req, SSL *ssl) {
      std::lock_guard lock {pairing_mutex};
      crypto::x509_t x509 {
#if OPENSSL_VERSION_MAJOR >= 3
        SSL_get1_peer_certificate(ssl)
#else
        SSL_get_peer_certificate(ssl)
#endif
      };
      if (!x509) return false;
      p_named_cert_t device;
      if (!paired_certificates.verify(x509.get(), device) && device && account_accepts(*device)) {
        return set_paired_device(req, std::move(device));
      }
      return set_guest_device(req, x509);
    };
#endif

    https_server.on_verify_failed = [](resp_https_t resp, req_https_t req) {
      pt::ptree tree;
      auto g = util::fail_guard([&]() {
        std::ostringstream data;

        pt::write_xml(data, tree);
        resp->write(data.str());
        resp->close_connection_after_response = true;
      });

      tree.put("root.<xmlattr>.status_code"s, 401);
      tree.put("root.<xmlattr>.query"s, req->path);
      tree.put("root.<xmlattr>.status_message"s, "The client is not authorized. Certificate verification failed."s);
    };

    beam::http::fallback(https_server, "GET", not_found<SunshineHTTPS>);
    beam::http::route(https_server, "GET", "/serverinfo", serverinfo<SunshineHTTPS>);
    beam::http::route(https_server, "GET", "/pair", [&https_server](resp_https_t response, req_https_t request) {
      pair<SunshineHTTPS>(response, request, *https_server.io_service);
    });
    beam::http::route(https_server, "GET", "/applist", beam_paired_only(applist));
    beam::http::route(https_server, "GET", "/appasset", beam_paired_only(appasset));
    beam::http::route(https_server, "GET", "/launch", beam_paired_only([&host_audio](resp_https_t resp, req_https_t req) {
      launch(host_audio, resp, req);
    }));
    beam::http::route(https_server, "GET", "/resume", beam_paired_only([&host_audio](resp_https_t resp, req_https_t req) {
      resume(host_audio, resp, req);
    }));
    beam::http::route(https_server, "GET", "/cancel", beam_paired_only(cancel));
    beam::http::route(https_server, "GET", "/actions/clipboard", beam_paired_only(getClipboard));
    beam::http::route(https_server, "POST", "/actions/clipboard", beam_paired_only(setClipboard));
    beam::http::route(https_server, "GET", "/beam/switch", beam_paired_only(beam_switch));
    beam::http::route(https_server, "GET", "/beam/mode", beam_paired_only(beam_mode));
    beam::http::route(https_server, "GET", "/beam/network", beam_paired_only(beam_network));
    beam::http::route(https_server, "GET", "/beam/drawing", beam_paired_only(beam_drawing));
    beam::http::route(https_server, "POST", "/beam/drawing", beam_paired_only(beam_drawing));
    beam::http::route(https_server, "GET", "/beam/logout", beam_paired_only(beam_logout));
    beam::http::route(https_server, "GET", "/beam/preview", beam_paired_only(beam_preview));

    https_server.config.reuse_address = true;
    https_server.config.address = net::af_to_any_address_string(address_family);
    https_server.config.port = port_https;

    beam::http::fallback(http_server, "GET", not_found<SimpleWeb::HTTP>);
    beam::http::route(http_server, "GET", "/serverinfo", serverinfo<SimpleWeb::HTTP>);
    beam::http::route(http_server, "GET", "/pair", [&http_server](resp_http_t response, req_http_t request) {
      pair<SimpleWeb::HTTP>(response, request, *http_server.io_service);
    });

    http_server.config.reuse_address = true;
    http_server.config.address = net::af_to_any_address_string(address_family);
    http_server.config.port = port_http;

    std::atomic_bool listener_failed = false;
    auto accept_and_run = [&](auto *http_server) {
      try {
        http_server->start();
      } catch (boost::system::system_error &err) {
        // It's possible the exception gets thrown after calling http_server->stop() from a different thread
        if (shutdown_event->peek()) {
          return;
        }

        BOOST_LOG(fatal) << "Couldn't start http server on ports ["sv << port_http << ", "sv << port_https << "]: "sv << err.what();
        listener_failed.store(true, std::memory_order_relaxed);
        shutdown_event->raise(true);
        return;
      }
    };
    std::thread ssl {accept_and_run, &https_server};
    std::thread tcp {accept_and_run, &http_server};

    // Stock Moonlight adds a bare IP on port 47989. This alias only handles
    // discovery and PIN; HTTPS/RTSP/video keep Beam's existing port family.
    std::unique_ptr<http_server_t> moonlight_alias;
    std::thread alias_thread;
    {
      std::lock_guard lock {pairing_mutex};
      moonlight_alias_listening = config::nvhttp.moonlight_compatibility_port == port_http;
      moonlight_alias_error.clear();
    }
    if (config::nvhttp.moonlight_compatibility_port > 0 && config::nvhttp.moonlight_compatibility_port != port_http) {
      moonlight_alias = std::make_unique<http_server_t>();
      moonlight_alias->config.reuse_address = false;
      moonlight_alias->config.timeout_content = pairing_content_timeout;
      moonlight_alias->config.address = http_server.config.address;
      moonlight_alias->config.port = config::nvhttp.moonlight_compatibility_port;
      beam::http::fallback(*moonlight_alias, "GET", not_found<SimpleWeb::HTTP>);
      beam::http::route(*moonlight_alias, "GET", "/serverinfo", [](resp_http_t response, req_http_t request) {
        if (beam::users::moonlight_enabled()) {
          serverinfo<SimpleWeb::HTTP>(response, request);
        } else {
          response->write("<root status_code=\"403\"><status_message>Moonlight clients are disabled</status_message></root>");
          response->close_connection_after_response = true;
        }
      });
      beam::http::route(*moonlight_alias, "GET", "/pair", [&moonlight_alias](resp_http_t response, req_http_t request) {
        pair<SimpleWeb::HTTP>(response, request, *moonlight_alias->io_service);
      });
      alias_thread = std::thread([&]() {
        try {
          moonlight_alias->start([](unsigned short port) {
            std::lock_guard lock {pairing_mutex};
            moonlight_alias_listening = true;
            BOOST_LOG(info) << "Beam: Moonlight IP discovery/PIN alias on TCP " << port;
          });
        } catch (const boost::system::system_error &err) {
          if (!shutdown_event->peek()) {
            std::lock_guard lock {pairing_mutex};
            moonlight_alias_error = "port_unavailable";
            BOOST_LOG(warning) << "Beam: Moonlight compatibility port unavailable: " << err.code()
                               << "; Beam's main listeners remain active";
          }
        }
      });
    }

    // Beam: run Sunshine's first-session encoder probe while nobody is connecting, once the
    // system is past its boot phase, so the first connection does not wait for it.
    std::mutex warmup_lock;
    std::condition_variable warmup_changed;
    bool warmup_stop = false;
    std::thread warmup([&]() {
#ifdef _WIN32
      const auto uptime = std::chrono::milliseconds(GetTickCount64());
#else
      const auto uptime = beam::encoder_warmup::boot_settled;  // the first-session re-probe is Windows-only
#endif
      std::unique_lock lock {warmup_lock};
      if (warmup_changed.wait_for(lock, beam::encoder_warmup::delay(uptime, std::chrono::milliseconds::zero()), [&] { return warmup_stop; })) {
        return;
      }
      if (shutdown_event->peek()) {
        return;
      }
      lock.unlock();
      beam_encoder_warmup.probe_if_idle([] { return rtsp_stream::session_count(); }, [&] {
        if (shutdown_event->peek()) {
          return;
        }
        const auto started = std::chrono::steady_clock::now();
        const auto result = video::probe_encoders_ahead();
        BOOST_LOG(info) << "Beam: encoder check ahead of the first session "sv << (result ? "failed"sv : "done"sv) << " in "sv
                        << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count() << " ms"sv;
      });
    });

    // Wait for any event
    shutdown_event->view();

    {
      std::lock_guard lock {warmup_lock};
      warmup_stop = true;
    }
    warmup_changed.notify_all();
    warmup.join();

    {
      std::lock_guard lock {pairing_mutex};
      pairing_stopping = true;
      pending_pairings.clear();
    }
    if (moonlight_alias) {
      moonlight_alias->stop();
    }
    if (alias_thread.joinable()) {
      alias_thread.join();
    }

    https_server.stop();
    http_server.stop();

    ssl.join();
    tcp.join();
    return !listener_failed.load(std::memory_order_relaxed);
  }

  bool erase_all_clients() {
    std::lock_guard lock {pairing_mutex};
    return commit_clients({});
  }

  void stop_session(stream::session_t& session, bool graceful) {
    if (graceful) {
      stream::session::graceful_stop(session);
    } else {
      stream::session::stop(session);
    }
  }

  bool find_and_stop_session(const std::string& uuid, bool graceful) {
    const auto sessions = rtsp_stream::find_sessions(uuid);
    for (const auto &session : sessions) stop_session(*session, graceful);
    return !sessions.empty();
  }

  void update_session_info(stream::session_t& session, const std::string& name, const crypto::PERM newPerm) {
    stream::session::update_device_info(session, name, newPerm);
  }

  bool find_and_udpate_session_info(const std::string& uuid, const std::string& name, const crypto::PERM newPerm) {
    const auto sessions = rtsp_stream::find_sessions(uuid);
    for (const auto &session : sessions) update_session_info(*session, name, newPerm);
    return !sessions.empty();
  }

  bool update_device_info(
    const std::string& uuid,
    const std::string& name,
    const std::string& display_mode,
    const cmd_list_t& do_cmds,
    const cmd_list_t& undo_cmds,
    const crypto::PERM newPerm,
    const bool enable_legacy_ordering,
    const bool allow_client_commands,
    const bool always_use_virtual_display
  ) {
    std::lock_guard lock {pairing_mutex};
    auto next = client_root;
    for (auto &named_cert_p : next.named_devices) {
      if (named_cert_p->uuid == uuid) {
        named_cert_p = std::make_shared<crypto::named_cert_t>(*named_cert_p);
        named_cert_p->name = name;
        named_cert_p->display_mode = display_mode;
        const auto user = named_cert_p->beam_user.empty() ? std::nullopt : beam::users::find(named_cert_p->beam_user);
        named_cert_p->perm = user ? beam_perm_for(*user) : newPerm;
        named_cert_p->do_cmds = do_cmds;
        named_cert_p->undo_cmds = undo_cmds;
        named_cert_p->enable_legacy_ordering = enable_legacy_ordering;
        named_cert_p->allow_client_commands = named_cert_p->beam_user.empty() && allow_client_commands;
        named_cert_p->always_use_virtual_display = always_use_virtual_display;
        const auto perm = named_cert_p->perm;
        if (!commit_clients(std::move(next))) return false;
        find_and_udpate_session_info(uuid, name, perm);
        return true;
      }
    }

    return false;
  }


  // Called with pairing_mutex held after the account change is on disk.
  void beam_logout_user(const std::string &name) {
    auto next = client_root;
    std::vector<std::string> uuids;
    std::erase_if(next.named_devices, [&](const auto &device) {
      if (device->beam_user != name || account_accepts(*device)) return false;
      uuids.push_back(device->uuid);
      return true;
    });
    if (uuids.empty()) return;
    for (const auto &uuid : uuids) find_and_stop_session(uuid, true);
    if (commit_clients(std::move(next))) {
      if (client_root.named_devices.empty()) proc::proc.terminate();
    } else {
      BOOST_LOG(warning) << "Beam: revoked devices could not be removed from the pairing file"sv;
    }
    BOOST_LOG(info) << "Beam: ["sv << name << "] logged out on "sv << uuids.size() << " device(s)"sv;
  }

  void beam_apply_user(const std::string &name) {
    const auto user = beam::users::find(name);
    if (!user || !user->enabled) {
      beam_logout_user(name);
      return;
    }

    const auto perm = beam_perm_for(*user);
    const auto current = video::beam_current_display();
    for (const auto &named_cert_p : client_root.named_devices) {
      if (named_cert_p->beam_user != name || named_cert_p->beam_pairing_revision != user->pairing_revision) {
        continue;
      }
      named_cert_p->perm = perm;

      // Both the currently shown and queued monitor must remain allowed.
      for (const auto &session : rtsp_stream::find_sessions(named_cert_p->uuid)) {
        const auto target = stream::session::capture_target(*session);
        bool allowed = !proc::proc.virtual_display || user->control;
        for (const auto &capture : target ? std::vector<std::string> {target->active(), target->requested()}
                                         : std::vector<std::string> {current}) {
          if (capture.empty()) continue;
          const auto display = beam::displays::find_capture(capture);
          allowed = allowed && display && beam::displays::allowed(*user, *display);
        }
        if (!allowed) stop_session(*session, true);
        else update_session_info(*session, named_cert_p->name, perm);
      }
    }
  }

  std::string beam_save_user(const beam::users::user_t &user, std::string_view old_name, std::string_view password) {
    std::lock_guard lock {pairing_mutex};
    const auto error = beam::users::save(user, old_name, password);
    if (!error.empty() || old_name.empty()) return error;
    if (!password.empty() || !user.enabled) beam_logout_user(user.name);
    else beam_apply_user(user.name);
    return {};
  }

  bool beam_remove_user(const std::string &name) {
    std::lock_guard lock {pairing_mutex};
    if (!beam::users::remove(name)) return false;
    beam_logout_user(name);
    return true;
  }

  bool unpair_client(const std::string_view uuid) {
    std::lock_guard lock {pairing_mutex};
    auto next = client_root;
    if (!std::erase_if(next.named_devices, [&](const auto &device) { return device->uuid == uuid; })) return false;
    if (!commit_clients(std::move(next))) return false;
    find_and_stop_session(std::string {uuid}, true);
    if (client_root.named_devices.empty()) proc::proc.terminate();
    return true;
  }
}  // namespace nvhttp
