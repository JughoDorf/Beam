#pragma once
#include <nlohmann/json.hpp>
#include <mutex>
#include <filesystem>
#include <condition_variable>
#include <thread>
#include <algorithm>
#include "../../../common/easytier/profile.h"
#include "../../../common/easytier/setup.h"
#include "../../../common/easytier/module_location.h"
#include "shared_network.h"
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/address.hpp>
#ifdef _WIN32
#include "../../../common/easytier/nodes_launch_windows.h"
  #ifdef BEAM_RUST_HOST
    #include "beam_connect_id_rust.h"
  #endif
#endif

namespace beam::easytier {
inline std::mutex control_mutex;
inline std::condition_variable setup_changed;
inline SetupProgress setup_progress;
inline std::thread setup_thread;
inline bool setup_cancelled = false;
inline std::filesystem::path state_directory() {
  return std::filesystem::u8path(config::sunshine.config_file).parent_path() / "beam-easytier";
}
#ifdef _WIN32
inline std::string read_reserved_id(const fs::path &directory) {
#ifdef BEAM_RUST_HOST
  return beam::connect_id::stored(directory, false);
#else
  const auto stored = read(directory / "reserved-id", 16);
  if (stored.empty() && !fs::exists(directory / "reserved-id")) return {};
  std::string digits;
  int port = 0;
  if (!parse_id(stored, digits, port) || stored != digits) throw std::runtime_error("Invalid reserved Beam ID");
  return digits;
#endif
}

inline std::string reserve_id(const fs::path &directory) {
  if (auto id = read_reserved_id(directory); !id.empty()) return id;
  private_directory(directory);
#ifdef BEAM_RUST_HOST
  return beam::connect_id::stored(directory, true);
#else
  const auto id = random_id();
  const auto candidate = directory / ("reserved-id-" + std::to_string(GetCurrentProcessId()) + '-' + id);
  write(candidate, id);
  if (MoveFileExW(candidate.c_str(), (directory / "reserved-id").c_str(), MOVEFILE_WRITE_THROUGH)) return id;
  std::error_code ignored;
  fs::remove(candidate, ignored);
  if (auto saved = read_reserved_id(directory); !saved.empty()) return saved;
  throw std::runtime_error("Cannot reserve Beam ID");
#endif
}

inline void derive_profile_identity(Profile &profile) {
#ifdef BEAM_RUST_HOST
  const auto identity = beam::connect_id::derive(profile.id);
  profile.network.assign(identity.network.data(), identity.network.size());
  profile.secret.assign(identity.secret.data(), identity.secret.size());
  profile.subnet = boost::asio::ip::address_v4(identity.subnet).to_string();
#else
  derive_identity(profile);
#endif
}

inline std::string new_profile_id() {
#ifdef BEAM_RUST_HOST
  return beam::connect_id::random();
#else
  return random_id();
#endif
}
#endif
/**
 * @brief Marks the network of a started profile for stream encryption when anyone with its ID may join.
 * @param p The started profile; invitation-only networks clear the mark.
 */
inline void mark_shared(const Profile &p) {
  beam::shared_network::set(p.id.empty() ? 0 : boost::asio::ip::make_address_v4(p.subnet).to_uint());
}
/** @brief Refuse an ID profile before an older installed helper can fail its startup. */
inline void require_id_module() {
#ifdef _WIN32
  if (!module_supports_id(resolve_module(executable_directory())))
    throw std::invalid_argument("Для подключения по ID обновите модуль Beam Connect до версии 0.1.3 или новее.");
#endif
}
inline nlohmann::json snapshot() {
#ifdef _WIN32
  const auto directory = state_directory();
  if (active(directory)) request_status(directory);
  nlohmann::json result {{"supported", true}, {"installed", fs::is_regular_file(resolve_module(executable_directory()) / "beam-easytier-host.exe")},
    {"running", active(directory)}, {"configured", fs::is_regular_file(directory / "profile")},
    {"enabled", fs::is_regular_file(directory / "enabled")}};
  result["node_defaults"] = fallback_nodes();
  result["id_supported"] = module_supports_id(resolve_module(executable_directory()));
  result["setup"] = {{"busy", setup_progress.busy()}, {"phase", setup_phase_name(setup_progress.phase)}, {"error", setup_progress.error}};
  const auto nodes = nlohmann::json::parse(node_check_result(directory), nullptr, false);
  if (!nodes.is_discarded()) result["node_check"] = nodes;
  if (result["configured"].get<bool>()) {
    const auto p = parse(read(directory / "profile", 4096));
    result["settings"] = {{"peers", p.peers}, {"listen", p.listen}, {"direct_only", p.direct_only}};
    result["address"] = address(p);
    // The Beam ID is an address to share, not a key: it is shown like the invitation.
    if (!p.id.empty()) result["id"] = format_id(p.id, p.port);
  } else if (auto id = read_reserved_id(directory); !id.empty()) {
    result["id"] = format_id(id, config::sunshine.port);
  }
  const auto value = nlohmann::json::parse(read(directory / "status.json"), nullptr, false);
  if (!value.is_discarded() && result["running"].get<bool>()) {
    result["ready"] = value.value("ready", false) && recent_write(directory / "status.json", std::chrono::seconds(10));
    result["error"] = value.value("error", "");
    // The pinned 2.6.4 CLI returns a peer table array, never a node configuration.
    if (value.contains("peers") && value["peers"].is_array()) result["peer_routes"] = value["peers"];
    result["external_ips"] = nlohmann::json::array();
    try {
      if (recent_write(directory / "network-info.json", std::chrono::seconds(60))) {
        const auto node = nlohmann::json::parse(read(directory / "network-info.json", 65536), nullptr, false);
        if (node.is_object() && node.contains("stun_info") && node["stun_info"].is_object()) {
          const auto ips = node["stun_info"].value("public_ip", nlohmann::json());
          if (ips.is_array()) for (const auto &entry : ips) {
            if (!entry.is_string() || result["external_ips"].size() >= 8) continue;
            boost::system::error_code error;
            const auto ip = boost::asio::ip::make_address(entry.get<std::string>(), error);
            if (!error && !ip.is_unspecified() && !ip.is_loopback() && !ip.is_multicast()) {
              const auto text = ip.to_string();
              if (std::find(result["external_ips"].begin(), result["external_ips"].end(), text) == result["external_ips"].end())
                result["external_ips"].push_back(text);
            }
          }
        }
      }
    } catch (...) { /* Optional IP diagnostics cannot fail the network API. */ }
  } else if (!value.is_discarded()) result["error"] = value.value("error", "");
  return result;
#else
  return {{"supported", false}, {"installed", false}, {"running", false}, {"configured", false}};
#endif
}
inline nlohmann::json configure(const nlohmann::json &input) {
#ifdef _WIN32
  if (active(state_directory()) || node_check_busy(state_directory())) throw std::invalid_argument("Отключите EasyTier и дождитесь завершения проверки узлов");
  if (!input.is_object() || input.size() != 3 || !input.contains("peers") || !input.contains("listen") || !input.contains("direct_only"))
    throw std::invalid_argument("Укажите адреса узлов, порт и режим P2P");
  if (!input.at("listen").is_number_integer()) throw std::invalid_argument("Порт должен быть целым числом");
  Profile p;
  if (fs::exists(state_directory() / "profile")) p = parse(read(state_directory() / "profile", 4096));
  else {
    // A new network is found by its Beam ID; the invitation carries the same derived values.
    require_id_module();
    p.id = reserve_id(state_directory()); derive_profile_identity(p);
  }
  p.peers = input.at("peers").get<std::string>(); p.listen = input.at("listen").get<int>();
  p.direct_only = input.at("direct_only").get<bool>(); p.port = config::sunshine.port;
  validate(p); private_directory(state_directory()); write(state_directory() / "profile", serialize(p));
  std::error_code ignored; fs::remove(state_directory() / "status.json", ignored);
  fs::remove(state_directory() / "reserved-id", ignored);
  if (!setup_progress.busy()) setup_progress = {};
  return snapshot();
#else
  throw std::invalid_argument("Прототип EasyTier доступен на Windows");
#endif
}
/**
 * @brief Gives the stopped network a new random Beam ID.
 *
 * Also turns an invitation-only network into an ID network. The network name, key and
 * subnet change: clients that used the previous ID or invitation connect again.
 */
inline nlohmann::json assign_id() {
#ifdef _WIN32
  if (active(state_directory()) || node_check_busy(state_directory())) throw std::invalid_argument("Отключите EasyTier и дождитесь завершения проверки узлов");
  if (!fs::is_regular_file(state_directory() / "profile")) throw std::invalid_argument("Сначала создайте сеть");
  require_id_module();
  auto p = parse(read(state_directory() / "profile", 4096));
  const auto previous = p.id;
  do { p.id = new_profile_id(); } while (p.id == previous);
  derive_profile_identity(p); p.port = config::sunshine.port;
  validate(p); private_directory(state_directory()); write(state_directory() / "profile", serialize(p));
  std::error_code ignored; fs::remove(state_directory() / "status.json", ignored);
  if (!setup_progress.busy()) setup_progress = {};
  return snapshot();
#else
  throw std::invalid_argument("EasyTier недоступен");
#endif
}
inline nlohmann::json invitation(const std::string &bootstrap = "") {
#ifdef _WIN32
  const auto p = parse(read(state_directory() / "profile", 4096));
  const auto nodes = bootstrap.empty() ? p.peers : bootstrap;
  if (peers(nodes).empty()) throw std::invalid_argument("Укажите общий узел или доступный адрес своей ноды");
  return {{"version", 1}, {"network", p.network}, {"secret", p.secret}, {"subnet", p.subnet},
    {"peers", nodes}, {"port", p.port}, {"direct_only", p.direct_only}};
#else
  throw std::invalid_argument("EasyTier недоступен");
#endif
}
inline void start() {
#ifdef _WIN32
  if (node_check_busy(state_directory())) throw std::invalid_argument("Дождитесь завершения проверки узлов");
  const auto p = parse(read(state_directory() / "profile", 4096));
  // Encrypt before the first ID member can connect.
  if (!p.id.empty()) require_id_module();
  mark_shared(p);
  launch(resolve_module(executable_directory()), state_directory(), false);
  write(state_directory() / "enabled", "enabled\n");
  if (!setup_progress.busy()) setup_progress = {};
#else
  throw std::invalid_argument("EasyTier недоступен");
#endif
}
inline void disable() {
#ifdef _WIN32
  setup_cancelled = true;
  setup_changed.notify_all();
  if (!setup_progress.busy()) setup_progress = {};
  std::error_code ignored;
  fs::remove(state_directory() / "enabled", ignored);
  stop(state_directory());
  stop(node_check_directory(state_directory()));
  // Stop is asynchronous: retain the encryption policy until the helper exits.
  if (!active(state_directory())) beam::shared_network::set(0);
#endif
}
inline void check_public_nodes(const std::string &nodes) {
#ifdef _WIN32
  launch_node_check(resolve_module(executable_directory()), state_directory(), nodes);
#else
  throw std::invalid_argument("EasyTier недоступен");
#endif
}
inline std::string external_configuration(const std::string &bootstrap) {
#ifdef _WIN32
  return client_configuration(parse(read(state_directory() / "profile", 4096)), bootstrap);
#else
  throw std::invalid_argument("EasyTier недоступен");
#endif
}
inline void automatic_setup() {
#ifdef _WIN32
  if (setup_progress.busy()) throw std::invalid_argument("Настройка сети уже выполняется");
  if (active(state_directory())) throw std::invalid_argument("Сначала отключите EasyTier");
  if (!fs::is_regular_file(state_directory() / "profile")) require_id_module();
  if (setup_thread.joinable()) setup_thread.join();
  // Validate the existing profile before starting a probe; preserve its identity
  // and advanced preferences when replacing the bootstrap pool.
  nlohmann::json settings {{"peers", ""}, {"listen", 11010}, {"direct_only", false}};
  // New networks get a Beam ID. An ID host keeps every reachable common node: clients
  // that know only the ID try the same candidates and must share at least one.
  size_t node_limit = 8;
  if (fs::is_regular_file(state_directory() / "profile")) {
    const auto p = parse(read(state_directory() / "profile", 4096));
    settings["listen"] = p.listen; settings["direct_only"] = p.direct_only;
    if (p.id.empty()) node_limit = 3;
  }
  check_public_nodes("");
  setup_progress = {SetupPhase::checking, {}, {}};
  setup_cancelled = false;
  try {
    setup_thread = std::thread([settings, node_limit] () mutable {
      std::unique_lock lock(control_mutex);
      bool started = false;
      auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
      try {
        while (setup_progress.busy()) {
          SetupInput input;
          input.node_limit = node_limit;
          input.cancelled = setup_cancelled;
          input.timed_out = std::chrono::steady_clock::now() >= deadline;
          if (!input.cancelled && setup_progress.phase == SetupPhase::checking) {
            const auto check = nlohmann::json::parse(node_check_result(state_directory()), nullptr, false);
            input.checking = node_check_busy(state_directory());
            if (!check.is_discarded()) {
              input.checking = input.checking || check.value("checking", false);
              input.probe_failed = !check.value("error", std::string()).empty();
              if (check.contains("nodes") && check["nodes"].is_array()) {
                for (const auto &node : check["nodes"]) input.nodes.push_back({node.at("uri").get<std::string>(),
                  node.value("reachable", false), node.value("latency_ms", 0.0)});
              }
            } else input.probe_failed = !input.checking;
          } else if (!input.cancelled) {
            const auto current = snapshot();
            input.ready = current.value("running", false) && current.value("ready", false);
            input.runtime_failed = !current.value("running", false) || !current.value("error", std::string()).empty();
          }
          if (advance_setup(setup_progress, input) == SetupAction::configure_start) {
            settings["peers"] = setup_progress.selected;
            configure(settings);
            started = true; start();
            deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
          }
          if (setup_progress.busy()) setup_changed.wait_for(lock, std::chrono::milliseconds(500));
        }
      } catch (...) {
        setup_progress.phase = SetupPhase::failed;
        setup_progress.error = "Не удалось включить сеть. Проверьте модуль и разрешение на создание адаптера, затем повторите.";
      }
      if (setup_progress.phase == SetupPhase::failed) {
        try {
          if (started) { std::error_code ignored; fs::remove(state_directory() / "enabled", ignored); stop(state_directory()); }
          stop(node_check_directory(state_directory()));
        } catch (...) {}
      }
    });
  } catch (...) {
    setup_progress.phase = SetupPhase::failed;
    setup_progress.error = "Не удалось запустить настройку. Повторите попытку.";
    stop(node_check_directory(state_directory()));
    throw;
  }
#else
  throw std::invalid_argument("EasyTier недоступен");
#endif
}
struct Lifetime {
  Lifetime() {
#ifdef _WIN32
    try {
      if (!fs::exists(state_directory() / "profile")) reserve_id(state_directory());
    } catch (...) { BOOST_LOG(warning) << "Beam Connect: could not reserve an ID"; }
    if (fs::is_regular_file(state_directory() / "enabled")) {
      try { start(); } catch (...) { BOOST_LOG(warning) << "Beam Connect: startup failed; use the Internet panel to check the optional module"; }
    }
#endif
  }
  ~Lifetime() {
#ifdef _WIN32
    { std::lock_guard lock(control_mutex); setup_cancelled = true; setup_changed.notify_all();
      try { stop(state_directory()); stop(node_check_directory(state_directory())); } catch (...) {} }
    if (setup_thread.joinable()) setup_thread.join();
#endif
  }
};
}
