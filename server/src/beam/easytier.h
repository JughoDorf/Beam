#pragma once
#include <nlohmann/json.hpp>
#include <mutex>
#include <filesystem>
#include <condition_variable>
#include <thread>
#include "../../../common/easytier/profile.h"
#include "../../../common/easytier/setup.h"
#ifdef _WIN32
#include "../../../common/easytier/nodes_launch_windows.h"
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
inline nlohmann::json snapshot() {
#ifdef _WIN32
  const auto directory = state_directory();
  nlohmann::json result {{"supported", true}, {"installed", fs::is_regular_file(executable_directory() / "easytier/beam-easytier-host.exe")},
    {"running", active(directory)}, {"configured", fs::is_regular_file(directory / "profile")},
    {"enabled", fs::is_regular_file(directory / "enabled")}};
  result["node_defaults"] = fallback_nodes();
  result["setup"] = {{"busy", setup_progress.busy()}, {"phase", setup_phase_name(setup_progress.phase)}, {"error", setup_progress.error}};
  const auto nodes = nlohmann::json::parse(node_check_result(directory), nullptr, false);
  if (!nodes.is_discarded()) result["node_check"] = nodes;
  if (result["configured"].get<bool>()) {
    const auto p = parse(read(directory / "profile", 4096));
    result["settings"] = {{"peers", p.peers}, {"listen", p.listen}, {"direct_only", p.direct_only}};
    result["address"] = address(p);
  }
  const auto value = nlohmann::json::parse(read(directory / "status.json"), nullptr, false);
  if (!value.is_discarded() && result["running"].get<bool>()) {
    result["ready"] = value.value("ready", false);
    result["error"] = value.value("error", "");
    // The pinned 2.6.4 CLI returns a peer table array, never a node configuration.
    if (value.contains("peers") && value["peers"].is_array()) result["peer_routes"] = value["peers"];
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
    p.network = "beam-" + random_hex(16); p.secret = random_hex(32);
    const auto seed = random_hex(2);
    p.subnet = "10." + std::to_string(160 + std::stoi(seed.substr(0, 2), nullptr, 16) % 80) + "." +
      std::to_string(std::stoi(seed.substr(2, 2), nullptr, 16)) + ".0";
  }
  p.peers = input.at("peers").get<std::string>(); p.listen = input.at("listen").get<int>();
  p.direct_only = input.at("direct_only").get<bool>(); p.port = config::sunshine.port;
  validate(p); private_directory(state_directory()); write(state_directory() / "profile", serialize(p));
  std::error_code ignored; fs::remove(state_directory() / "status.json", ignored);
  if (!setup_progress.busy()) setup_progress = {};
  return snapshot();
#else
  throw std::invalid_argument("Прототип EasyTier доступен на Windows");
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
  parse(read(state_directory() / "profile", 4096));
  launch(executable_directory() / "easytier", state_directory(), false);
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
#endif
}
inline void check_public_nodes(const std::string &nodes) {
#ifdef _WIN32
  launch_node_check(executable_directory() / "easytier", state_directory(), nodes);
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
  if (setup_thread.joinable()) setup_thread.join();
  // Validate the existing profile before starting a probe; preserve its identity
  // and advanced preferences when replacing the bootstrap pool.
  nlohmann::json settings {{"peers", ""}, {"listen", 11010}, {"direct_only", false}};
  if (fs::is_regular_file(state_directory() / "profile")) {
    const auto p = parse(read(state_directory() / "profile", 4096));
    settings["listen"] = p.listen; settings["direct_only"] = p.direct_only;
  }
  check_public_nodes("");
  setup_progress = {SetupPhase::checking, {}, {}};
  setup_cancelled = false;
  try {
    setup_thread = std::thread([settings] () mutable {
      std::unique_lock lock(control_mutex);
      bool started = false;
      auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
      try {
        while (setup_progress.busy()) {
          SetupInput input;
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
    if (fs::is_regular_file(state_directory() / "enabled")) {
      try { start(); } catch (...) { BOOST_LOG(warning) << "Beam EasyTier: startup failed; use the Internet panel to check the optional module"; }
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
