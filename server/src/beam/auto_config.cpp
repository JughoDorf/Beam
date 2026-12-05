#if defined(BEAM_RUST_HOST) && defined(_WIN32)
  #include <winsock2.h>
#endif

#include "auto_config.h"

#ifdef BEAM_RUST_HOST
  #include <algorithm>
  #include <atomic>
  #include <fstream>
  #include <memory>
  #include <stdexcept>
  #include <system_error>
  #include <nlohmann/json.hpp>

  #include "src/beam/auto_tune.h"
  #include "src/beam/displays.h"
  #include "src/config.h"
  #include "src/logging.h"
  #include "src/platform/common.h"
  #include "src/rtsp.h"
  #include "src/stream.h"
  #include "src/video.h"

  #ifdef _WIN32
    #include <windows.h>
    #include <dxgi.h>
    #include "src/platform/windows/misc.h"
  #endif

namespace beam::auto_config {
  using json = nlohmann::json;
  namespace fs = std::filesystem;
  using namespace std::literals;

  static std::mutex file_lock;
  static std::mutex probe_lock;
  static std::atomic_bool testing = false;
  static constexpr std::string_view begin = "# Beam Auto-Config\n";
  static constexpr std::string_view end = "# End Beam Auto-Config\n";

  std::mutex &config_mutex() {
    return file_lock;
  }

  static fs::path file(std::string_view suffix = {}) {
    auto path = fs::path(config::sunshine.config_file);
    path += suffix;
    return path;
  }

  static std::string read(const fs::path &path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Не удалось прочитать файл автонастройки");
    std::string text {std::istreambuf_iterator<char>(input), {}};
    if (input.bad()) throw std::runtime_error("Не удалось прочитать конфигурацию полностью");
    return text;
  }

  static void store(const fs::path &path, const std::string &text) {
    auto temporary = path;
    temporary += L".beam-tmp";
    std::ofstream output;
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.open(temporary, std::ios::binary | std::ios::trunc);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    output.close();
  #ifdef _WIN32
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Beam Auto-Config commit");
    }
  #else
    fs::rename(temporary, path);
  #endif
  }

  static void discard(const fs::path &path) {
    std::error_code ec;
    fs::remove(path, ec);
  }

  void mark_first_install() {
    std::lock_guard lock(file_lock);
    try {
      if (!fs::exists(file(".beam-auto.json"))) store(file(".beam-auto.first"), "1");
    } catch (const std::exception &error) {
      BOOST_LOG(warning) << "Beam Auto-Config: " << error.what();
    }
  }

  static const char *encoder(unsigned id) {
    static constexpr const char *names[] = {"", "nvenc", "quicksync", "amdvce", "software"};
    return id < std::size(names) ? names[id] : names[0];
  }

  static unsigned backend_id(encoder_capabilities::backend_e backend) {
    using backend_e = encoder_capabilities::backend_e;
    switch (backend) {
      case backend_e::nvenc: return 1;
      case backend_e::quicksync: return 2;
      case backend_e::amf: return 3;
      case backend_e::software: return 4;
      default: return 0;
    }
  }

  static const char *codec_name(unsigned codec) {
    static constexpr const char *names[] = {"H.264", "HEVC", "AV1"};
    return codec < std::size(names) ? names[codec] : names[0];
  }

  static json inventory(std::uint32_t &refresh) {
    json displays = json::array();
    for (const auto &display : beam::displays::list()) {
      if (display.is_virtual) continue;
      if (display.primary || refresh == 0) refresh = std::max(0, display.refresh);
      displays.push_back({
        {"name", display.name}, {"width", display.width}, {"height", display.height},
        {"refresh_hz", display.refresh}, {"primary", display.primary}
      });
    }
    auto gpus = json::array();
  #ifdef _WIN32
    IDXGIFactory1 *raw = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&raw)))) {
      auto release_factory = [](IDXGIFactory1 *ptr) { ptr->Release(); };
      std::unique_ptr<IDXGIFactory1, decltype(release_factory)> factory(raw, release_factory);
      for (UINT index = 0; index < 32; ++index) {
        IDXGIAdapter1 *adapter = nullptr;
        if (FAILED(factory->EnumAdapters1(index, &adapter))) break;
        DXGI_ADAPTER_DESC1 desc {};
        const auto result = adapter->GetDesc1(&desc);
        adapter->Release();
        if (FAILED(result) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        const auto vendor = desc.VendorId == 0x10de ? "NVIDIA" : desc.VendorId == 0x1002 ? "AMD" :
          desc.VendorId == 0x8086 ? "Intel" : "Other";
        gpus.push_back({{"name", platf::to_utf8(desc.Description)}, {"vendor", vendor}, {"vendor_id", desc.VendorId}});
      }
    }
  #endif
    const auto cpu = beam_auto_tune_profiles(false, 0).cpu;
    return {{"gpus", std::move(gpus)}, {"displays", std::move(displays)},
            {"logical_processors", cpu.logical}, {"physical_cores", cpu.physical}};
  }

  static void record(const json &result) {
    store(file(".beam-auto.json"), result.dump(2));
  }

  static json probe() {
    std::uint32_t refresh = 0;
    const auto hardware = inventory(refresh);
    const auto samples = video::smoke_encoders();
    const auto selected = beam_auto_tune_select(samples.data(), samples.size(), refresh, config::video.max_bitrate);
    auto tests = json::array();
    for (const auto &sample : samples) {
      tests.push_back({{"encoder", encoder(sample.backend)}, {"codec", codec_name(sample.codec)},
        {"frames", sample.frames}, {"worst_us", sample.worst_us ? json(sample.worst_us) : json(nullptr)},
        {"passed", sample.frames >= 6 && sample.worst_us != 0 &&
          sample.worst_us <= (sample.backend == 4 ? 66667 : 33333)}});
    }
    json result {{"hardware", hardware}, {"tests", std::move(tests)}};
    if (selected.backend) {
      result["profile"] = {
        {"backend", selected.backend}, {"encoder", encoder(selected.backend)},
        {"preferred_codec", codec_name(selected.preferred_codec)},
        {"codec_mask", selected.codec_mask}, {"bitrate_kbps", selected.bitrate_kbps},
      };
    }
    return result;
  }

  json details() {
    std::lock_guard lock(file_lock);
    std::uint32_t refresh = 0;
    auto hardware = inventory(refresh);
    const auto caps = video::encoder_capabilities();
    auto codecs = json::array();
    if (backend_id(caps.backend)) {
      codecs.push_back("H.264");
      if (caps.hevc_mode >= 2) codecs.push_back("HEVC");
      if (caps.av1_mode >= 2) codecs.push_back("AV1");
    }
    const auto counts = stream::session::codec_counts();
    auto negotiated = json::array();
    for (unsigned codec = 0; codec < counts.size(); ++codec) {
      if (counts[codec]) negotiated.push_back({{"codec", codec_name(codec)}, {"streams", counts[codec]}});
    }
    json last = nullptr;
    try {
      if (fs::exists(file(".beam-auto.json"))) last = json::parse(read(file(".beam-auto.json")));
    } catch (const std::exception &error) {
      BOOST_LOG(debug) << "Beam Auto-Config: " << error.what();
    }
    return {{"hardware", std::move(hardware)}, {"running", testing.load()}, {"last_test", last},
            {"active_encoder", encoder(backend_id(caps.backend))}, {"active_codecs", std::move(codecs)},
            {"negotiated_codecs", std::move(negotiated)}, {"streams", rtsp_stream::session_count_snapshot()}};
  }

  json prepare() {
    std::unique_lock probe_guard(probe_lock, std::try_to_lock);
    if (!probe_guard.owns_lock() || rtsp_stream::session_count_snapshot() != 0) {
      return {{"state", "busy"}, {"message", "Завершите активные сеансы перед проверкой."}};
    }
    struct testing_guard {
      testing_guard() { testing.store(true); }
      ~testing_guard() { testing.store(false); }
    } running;
    std::string original;
    {
      std::lock_guard lock(file_lock);
      original = read(file());
    }
    auto result = probe();
    std::lock_guard lock(file_lock);
    if (!result.contains("profile") || read(file()) != original || rtsp_stream::session_count_snapshot() != 0) {
      result["state"] = "rolled_back";
      result["message"] = result.contains("profile")
        ? "Конфигурация изменилась или начался сеанс. Повторите проверку позже."
        : "Подходящий энкодер не прошёл проверку. Сохранены рабочие настройки.";
      discard(file(".beam-auto.pending"));
    } else {
      store(file(".beam-auto.previous"), original);
      result["state"] = "pending";
      result["message"] = "Проверка пройдена. Профиль будет применён при перезапуске.";
      store(file(".beam-auto.pending"), result.dump(2));
    }
    record(result);
    return result;
  }

  bool ready_to_restart() {
    std::lock_guard lock(file_lock);
    return !testing.load() && rtsp_stream::session_count_snapshot() == 0 &&
      fs::exists(file(".beam-auto.pending")) && read(file(".beam-auto.previous")) == read(file());
  }

  static std::string updated_config(std::string original, const json &profile, int hevc, int av1) {
    if (original.starts_with(begin)) {
      const auto finish = original.find(end);
      if (finish != std::string::npos) original.erase(0, finish + end.size());
    }
    return std::string(begin) + "encoder = " + profile.at("encoder").get<std::string>() +
      "\nhevc_mode = " + std::to_string(hevc) + "\nav1_mode = " + std::to_string(av1) +
      "\nmax_bitrate = " + std::to_string(profile.at("bitrate_kbps").get<int>()) +
      "\nbeam_auto_tune = enabled\n" + std::string(end) + original;
  }

  static void recover_interrupted(const fs::path &applying) {
    json result;
    try {
      const auto journal = read(applying);
      if (journal != "1") {
        result = json::parse(journal);
        const auto original = read(file(".beam-auto.previous"));
        const auto &profile = result.at("profile");
        const auto mask = profile.at("codec_mask").get<unsigned>();
        const auto expected = updated_config(original, profile, mask & 2 ? 0 : 1, mask & 4 ? 0 : 1);
        if (read(file()) == expected) {
          store(file(), original);
          const auto previous = config::parse_config(original);
          if (auto encoder_at = previous.find("encoder"); encoder_at != previous.end()) {
            config::video.encoder = encoder_at->second;
          } else {
            config::video.encoder.clear();
          }
          // The restored settings are read completely by the next launch.
          // Keep the remaining video fields aligned for this launch as well.
          auto apply_int = [&](const char *key, int fallback) {
            const auto field = previous.find(key);
            return field == previous.end() ? fallback : std::stoi(field->second);
          };
          config::video.hevc_mode = apply_int("hevc_mode", 0);
          config::video.av1_mode = apply_int("av1_mode", 0);
          config::video.max_bitrate = apply_int("max_bitrate", 0);
          const auto cpu = previous.find("beam_auto_tune");
          config::video.beam_auto_tune = cpu != previous.end() &&
            (cpu->second == "enabled" || cpu->second == "true" || cpu->second == "1");
        }
      }
      result["state"] = "rolled_back";
      result["message"] = "Предыдущая проверка была прервана. Beam Server вернулся к прежнему профилю.";
      record(result);
      BOOST_LOG(warning) << "Beam Auto-Config: interrupted validation, previous configuration retained";
    } catch (const std::exception &error) {
      BOOST_LOG(warning) << "Beam Auto-Config recovery: " << error.what();
    }
    discard(applying);
  }

  void start() {
    std::lock_guard lock(file_lock);
    const auto pending = file(".beam-auto.pending");
    const auto first = file(".beam-auto.first");
    const auto applying = file(".beam-auto.applying");
    std::error_code file_error;
    if (fs::exists(applying, file_error)) {
      recover_interrupted(applying);
      return;
    }
    const auto prepared = fs::exists(pending, file_error);
    if (!prepared && !fs::exists(first, file_error)) return;
    auto original_video = config::video;
    json result;
    bool committed = false;
    try {
      fs::rename(prepared ? pending : first, applying);
      const auto original = read(file());
      if (prepared) {
        result = json::parse(read(applying));
        if (read(file(".beam-auto.previous")) != original) throw std::runtime_error("Настройки изменились после проверки");
      } else {
        const auto fields = config::parse_config(original);
        // Keep explicit settings on an existing or preconfigured installation.
        if (fields.contains("encoder") || fields.contains("hevc_mode") || fields.contains("av1_mode") ||
            fields.contains("beam_auto_tune")) {
          discard(applying);
          return;
        }
        result = probe();
        if (!result.contains("profile")) {
          // A headless host can gain a monitor later. Leave its default config intact.
          throw std::runtime_error("При запуске не найден рабочий энкодер");
        }
        store(file(".beam-auto.previous"), original);
        store(applying, result.dump(2));
      }
      const auto &profile = result.at("profile");
      const auto id = profile.at("backend").get<unsigned>();
      const auto mask = profile.at("codec_mask").get<unsigned>();
      const int cap = profile.at("bitrate_kbps").get<int>();
      if (!*encoder(id) || profile.at("encoder") != encoder(id) || (mask & 1) == 0 || mask > 7 || cap <= 0 || cap > 60000) {
        throw std::runtime_error("Недопустимый профиль автонастройки");
      }
      config::video.encoder = encoder(id);
      // Auto preserves HDR detection for supported codecs and client negotiation.
      config::video.hevc_mode = mask & 2 ? 0 : 1;
      config::video.av1_mode = mask & 4 ? 0 : 1;
      config::video.max_bitrate = cap;
      config::video.beam_auto_tune = true;
      const auto confirmation = video::smoke_encoders(id);
      const auto working = beam_auto_tune_select(confirmation.data(), confirmation.size(), 60, cap);
      if (working.backend != id || (working.codec_mask & mask) != mask) {
        throw std::runtime_error("Энкодер не прошёл повторное тестовое кодирование при запуске");
      }
      if (video::probe_encoders() != 0) throw std::runtime_error("Энкодер не запустился с новым профилем");
      const auto caps = video::encoder_capabilities();
      if (backend_id(caps.backend) != id || ((mask & 2) && caps.hevc_mode < 2) ||
          ((mask & 4) && caps.av1_mode < 2)) {
        throw std::runtime_error("При запуске выбранный энкодер или кодек не подтвердил работоспособность");
      }
      store(file(), updated_config(original, profile, config::video.hevc_mode, config::video.av1_mode));
      committed = true;
      result["state"] = "applied";
      result["message"] = "Профиль применён и проверен при запуске.";
      record(result);
      BOOST_LOG(info) << "Beam Auto-Config applied: " << config::video.encoder << " at " << cap << " kbps";
    } catch (const std::exception &error) {
      if (!committed) config::video = std::move(original_video);
      result["state"] = committed ? "applied" : "rolled_back";
      result["message"] = error.what();
      BOOST_LOG(warning) << "Beam Auto-Config " << (committed ? "report" : "rollback") << ": " << error.what();
      try { record(result); } catch (const std::exception &) {}
    }
    discard(applying);
    discard(first);
  }
}
#endif
