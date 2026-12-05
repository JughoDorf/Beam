/**
 * @file src/main.cpp
 * @brief Native resources and startup operations for the Beam server.
 */
// standard includes
#include <codecvt>
#include <csignal>
#include <fstream>
#include <future>
#include <iostream>
#include <new>
#include <optional>

// local includes
#include "confighttp.h"
#include "display_device.h"
#include "entry_handler.h"
#include "globals.h"
#include "httpcommon.h"
#include "logging.h"
#include "main.h"
#include "nvhttp.h"
#include "process.h"
#include "system_tray.h"
#include "upnp.h"
#include "uuid.h"
#include "video.h"
#include "src/beam/auto_config.h"
#include "src/beam/users.h"
#include "src/beam/easytier.h"
#include "src/beam/version.h"
#ifdef BEAM_RUST_HOST
  #include "src/beam/host_runtime.h"
  #ifdef _WIN32
    #include "src/beam/stream_tuning_rust.h"
    #include "src/beam/win32_session.h"
  #endif
#endif

#ifdef _WIN32
  #include "platform/windows/misc.h"
  #include "platform/windows/virtual_display.h"
#endif

#define PROBE_DISPLAY_UUID "38F72B96-B00C-4F21-8B6C-E1BFF1602B0E"

extern "C" {
#include "rswrapper.h"
}

using namespace std::literals;

std::map<int, std::function<void()>> signal_handlers;

void on_signal_forwarder(int sig) {
  signal_handlers.at(sig)();
}

template<class FN>
void on_signal(int sig, FN &&fn) {
  signal_handlers.emplace(sig, std::forward<FN>(fn));

  std::signal(sig, on_signal_forwarder);
}

std::map<std::string_view, std::function<int(const char *name, int argc, char **argv)>> cmd_to_func {
  {"creds"sv, [](const char *name, int argc, char **argv) {
     return args::creds(name, argc, argv);
   }},
  {"beam-user"sv, [](const char *name, int argc, char **argv) {
     return args::beam_user(name, argc, argv);
   }},
  {"beam-setup"sv, [](const char *name, int argc, char **argv) {
     return args::beam_setup(name, argc, argv);
   }},
  {"beam-defaults"sv, [](const char *name, int argc, char **argv) {
     return args::beam_defaults(name, argc, argv);
   }},
  {"help"sv, [](const char *name, int argc, char **argv) {
     return args::help(name);
   }},
  {"version"sv, [](const char *name, int argc, char **argv) {
     return args::version();
   }},
#ifdef _WIN32
  {"restore-nvprefs-undo"sv, [](const char *name, int argc, char **argv) {
     return args::restore_nvprefs_undo();
   }},
#endif
};

#if defined(_WIN32) && !defined(BEAM_RUST_HOST)
LRESULT CALLBACK SessionMonitorWindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
  switch (uMsg) {
    case WM_CLOSE:
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    case WM_ENDSESSION:
      {
        // Terminate ourselves with a blocking exit call
        std::cout << "Received WM_ENDSESSION"sv << std::endl;
        lifetime::exit_sunshine(0, false);
        return 0;
      }
    default:
      return DefWindowProc(hwnd, uMsg, wParam, lParam);
  }
}

WINAPI BOOL ConsoleCtrlHandler(DWORD type) {
  if (type == CTRL_CLOSE_EVENT) {
    BOOST_LOG(info) << "Console closed handler called";
    lifetime::exit_sunshine(0, false);
  }
  return FALSE;
}
#endif

#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
constexpr bool tray_is_enabled = true;
#else
constexpr bool tray_is_enabled = false;
#endif

void mainThreadLoop(const std::shared_ptr<safe::event_t<bool>> &shutdown_event) {
  bool run_loop = false;

  // Conditions that would require the main thread event loop
#ifndef _WIN32
  run_loop = tray_is_enabled;  // On Windows, tray runs in separate thread, so no main loop needed for tray
#endif

  if (!run_loop) {
    BOOST_LOG(info) << "No main thread features enabled, skipping event loop"sv;
    return;
  }

  // Main thread event loop
  BOOST_LOG(info) << "Starting main loop"sv;
  while (true) {
    if (shutdown_event->peek()) {
      BOOST_LOG(info) << "Shutdown event detected, breaking main loop"sv;
      if (tray_is_enabled && config::sunshine.system_tray) {
        system_tray::end_tray();
      }
      break;
    }

    if (tray_is_enabled) {
      system_tray::process_tray_events();
    }

    // Sleep to avoid busy waiting
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

#if defined(_WIN32) && !defined(BEAM_RUST_HOST)
/** Owns the hidden Windows session monitor and its message thread. */
class session_monitor_t {
public:
  session_monitor_t() {
    std::promise<HWND> window;
    std::promise<void> finished;
    window_ = window.get_future();
    finished_ = finished.get_future();
    thread_ = std::thread([window = std::move(window), finished = std::move(finished)]() mutable {
      finished.set_value_at_thread_exit();
      WNDCLASSA wnd_class {};
      wnd_class.lpszClassName = "SunshineSessionMonitorClass";
      wnd_class.lpfnWndProc = SessionMonitorWindowProc;
      if (!RegisterClassA(&wnd_class)) {
        window.set_value(nullptr);
        BOOST_LOG(error) << "Failed to register session monitor window class"sv << std::endl;
        return;
      }

      auto wnd = CreateWindowExA(
        0,
        wnd_class.lpszClassName,
        "Sunshine Session Monitor Window",
        0,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        nullptr,
        nullptr,
        nullptr,
        nullptr
      );

      window.set_value(wnd);

      if (!wnd) {
        BOOST_LOG(error) << "Failed to create session monitor window"sv << std::endl;
        return;
      }

      ShowWindow(wnd, SW_HIDE);

      // Run the message loop for our window
      MSG msg {};
      while (GetMessage(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
      }
    });
  }

  ~session_monitor_t() {
    if (window_.wait_for(1s) == std::future_status::ready) {
      if (auto window = window_.get()) {
        PostMessage(window, WM_CLOSE, 0, 0);
      }
      if (finished_.wait_for(1s) == std::future_status::ready) {
        thread_.join();
        return;
      }
      BOOST_LOG(warning) << "Session monitor thread did not finish in time";
    } else {
      BOOST_LOG(warning) << "Session monitor window did not initialize in time";
    }
    // The thread owns its promises and can still finish after this timeout.
    thread_.detach();
  }

private:
  std::future<HWND> window_;
  std::future<void> finished_;
  std::thread thread_;
};
#elif defined(_WIN32)
static void handle_windows_session_event(beam::windows_session::event event, std::int32_t status) noexcept {
  using notification = beam::windows_session::event;
  switch (event) {
    case notification::end_session:
      BOOST_LOG(info) << "Received WM_ENDSESSION"sv;
      lifetime::exit_sunshine(0, false);
      return;
    case notification::close_console:
      BOOST_LOG(info) << "Console closed handler called"sv;
      lifetime::exit_sunshine(0, false);
      return;
    case notification::register_class_failed:
      BOOST_LOG(error) << "Failed to register session monitor window class, error "sv << status;
      return;
    case notification::create_window_failed:
      BOOST_LOG(error) << "Failed to create session monitor window, error "sv << status;
      return;
    case notification::start_thread_failed:
      BOOST_LOG(error) << "Failed to start session monitor thread, error "sv << status;
      return;
    case notification::thread_timeout:
      BOOST_LOG(warning) << "Session monitor thread did not finish in time"sv;
      return;
    case notification::register_console_failed:
      BOOST_LOG(warning) << "Failed to register console close handler, error "sv << status;
      return;
  }
}
#endif

/** Native resources survive until network workers and registrations are released. */
struct native_host_t {
  std::unique_ptr<logging::deinit_t> log;
  std::unique_ptr<platf::deinit_t> display;
#ifdef _WIN32
  #ifdef BEAM_RUST_HOST
  std::unique_ptr<void, decltype(&beam::windows_session::beam_win32_session_free)> session_monitor {
    nullptr, beam::windows_session::beam_win32_session_free
  };
  #else
  std::optional<session_monitor_t> session_monitor;
  #endif
#endif
  std::shared_ptr<safe::event_t<bool>> shutdown;
  std::optional<beam::easytier::Lifetime> connect;
  std::unique_ptr<platf::deinit_t> platform;
  std::unique_ptr<platf::deinit_t> process;
  std::unique_ptr<platf::deinit_t> input;
  bool tray_started = false;
};

static bool configure_host(native_host_t &host, int argc, char **argv, int &exit_code) {
  lifetime::argv = argv;

#ifdef _WIN32
  // Avoid searching the PATH in case a user has configured their system insecurely
  // by placing a user-writable directory in the system-wide PATH variable.
  SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);

  setlocale(LC_ALL, "C");
#endif

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
  // Use UTF-8 conversion for the default C++ locale (used by boost::log)
  std::locale utf8_locale(std::locale(), new std::codecvt_utf8<wchar_t>);
  std::locale::global(utf8_locale);
  boost::filesystem::path::imbue(utf8_locale);
#pragma GCC diagnostic pop

  mail::man = std::make_shared<safe::mail_raw_t>();

  // parse config file
  if (config::parse(argc, argv)) {
    return false;
  }

  host.log = logging::init(config::sunshine.min_log_level, config::sunshine.log_file);
  if (!host.log) {
    BOOST_LOG(error) << "Logging failed to initialize"sv;
  }

  // logging can begin at this point
  // if anything is logged prior to this point, it will appear in stdout, but not in the log viewer in the UI
  // the version should be printed to the log before anything else
  BOOST_LOG(info) << PROJECT_NAME << " version: " << beam::product_version() << " commit: " << PROJECT_VERSION_COMMIT;
#ifdef BEAM_RUST_HOST
  BOOST_LOG(info) << "Beam Rust host runtime active"sv;
#endif

  // Log publisher metadata
  log_publisher_data();

  // Log modified_config_settings
  for (auto &[name, val] : config::modified_config_settings) {
    BOOST_LOG(info) << "config: '"sv << name << "' = "sv << val;
  }
  config::modified_config_settings.clear();

  if (!config::sunshine.cmd.name.empty()) {
    auto fn = cmd_to_func.find(config::sunshine.cmd.name);
    if (fn == std::end(cmd_to_func)) {
      BOOST_LOG(fatal) << "Unknown command: "sv << config::sunshine.cmd.name;

      BOOST_LOG(info) << "Possible commands:"sv;
      for (auto &[key, _] : cmd_to_func) {
        BOOST_LOG(info) << '\t' << key;
      }

      exit_code = 7;
      return false;
    }

    exit_code = fn->second(argv[0], config::sunshine.cmd.argc, config::sunshine.cmd.argv);
    return false;
  }
  return true;
}

static void prepare_host(native_host_t &host) {
  // Adding guard here first as it also performs recovery after crash,
  // otherwise people could theoretically end up without display output.
  host.display = display_device::init(platf::appdata() / "display_device.state", config::video);
  if (!host.display) {
    BOOST_LOG(error) << "Display device session failed to initialize"sv;
  }

#ifdef _WIN32
  // Modify relevant NVIDIA control panel settings if the system has corresponding gpu
  if (nvprefs_instance.load()) {
    // Restore global settings to the undo file left by improper termination of sunshine.exe
    nvprefs_instance.restore_from_and_delete_undo_file_if_exists();
    // Modify application settings for sunshine.exe
    nvprefs_instance.modify_application_profile();
    // Modify global settings, undo file is produced in the process to restore after improper termination
    nvprefs_instance.modify_global_profile();
    // Unload dynamic library to survive driver re-installation
    nvprefs_instance.unload();
  }

  #ifdef BEAM_RUST_HOST
  platf::prepare_stream_tuning();
  #else
  // Wait as long as possible to terminate Sunshine.exe during logoff/shutdown
  SetProcessShutdownParameters(0x100, SHUTDOWN_NORETRY);
  host.session_monitor.emplace();
  #endif
#endif

  // The shutdown event stays available to native network workers until they join.
  task_pool.start(1);
  host.shutdown = mail::man->event<bool>(mail::shutdown);
  auto request_stop = [shutdown = host.shutdown](bool interrupt) {
    BOOST_LOG(info) << (interrupt ? "Interrupt handler called"sv : "Terminate handler called"sv);
    if (interrupt) {
      proc::proc.terminate();
    }
    task_pool.pushDelayed([]() {
      BOOST_LOG(fatal) << "10 seconds passed, yet Beam is still running: forcing shutdown"sv;
      logging::log_flush();
      lifetime::debug_trap();
    }, 10s);
    shutdown->raise(true);
  };
  on_signal(SIGINT, [request_stop]() { request_stop(true); });
  on_signal(SIGTERM, [request_stop]() { request_stop(false); });

#ifdef _WIN32
  #ifdef BEAM_RUST_HOST
  host.session_monitor.reset(beam::windows_session::beam_win32_session_start(handle_windows_session_event));
  #else
  SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
  #endif
#endif

  proc::refresh(config::stream.file_apps);

  // Beam: user accounts before the devices logged in as them are loaded (their rights come from the users)
  beam::users::load();
  host.connect.emplace();

  // If any of the following fail, we log an error and continue event though sunshine will not function correctly.
  // This allows access to the UI to fix configuration problems or view the logs.

  host.platform = platf::init();
  if (!host.platform) {
    BOOST_LOG(error) << "Platform failed to initialize"sv;
  }

  host.process = proc::init();
  if (!host.process) {
    BOOST_LOG(error) << "Proc failed to initialize"sv;
  }

#ifdef BEAM_RUST_HOST
  BOOST_LOG(info) << "Beam Rust FEC active"sv;
  #ifdef _WIN32
  BOOST_LOG(info) << "Beam Rust UDP send active"sv;
  #endif
#else
  reed_solomon_init();
#endif
  host.input = input::init();

  if (input::probe_gamepads()) {
    BOOST_LOG(warning) << "No gamepad input is available"sv;
  }

#ifdef BEAM_RUST_HOST
  if (config::created_config_file) beam::auto_config::mark_first_install();
  beam::auto_config::start();
#endif

  if (video::probe_encoders()) {
#ifdef _WIN32
    bool allow_probing = video::allow_encoder_probing();
    // Create a temporary virtual display for encoder capability probing
    if (VDISPLAY::driverStatus() == VDISPLAY::DRIVER_STATUS::OK && display_device::checkpoint_virtual_display()) {
      std::string probe_uuid_str = PROBE_DISPLAY_UUID;
      auto probe_uuid = uuid_util::uuid_t::parse(probe_uuid_str);
      GUID probe_guid {};
      memcpy(&probe_guid, &probe_uuid, sizeof(probe_guid));

      BOOST_LOG(info) << "Creating a temporary virtual display to probe for encoders..."sv;

      if (!config::video.adapter_name.empty()) {
        VDISPLAY::setRenderAdapterByName(platf::from_utf8(config::video.adapter_name));
      }

      const auto monitor = VDISPLAY::createVirtualDisplay(
        probe_uuid_str.c_str(),
        "Probe",
        800,
        600,
        60,
        probe_guid
      );

      if (monitor) std::this_thread::sleep_for(500ms);
      if (!monitor || video::probe_encoders()) {
        if (allow_probing) {
          BOOST_LOG(error) << "Video failed to find working encoder: allow probing but failed"sv;
        } else {
          BOOST_LOG(error) << "Video failed to find working encoder even after attempted with a virtual display"sv;
        }
      }

#ifdef BEAM_RUST_HOST
      if (!display_device::revert_configuration_now()) display_device::revert_configuration();
#endif

    } else if (!allow_probing) {
      BOOST_LOG(error) << "Video failed to find a working encoder and the temporary virtual display was unavailable"sv;
    }
#else
    BOOST_LOG(error) << "Video failed to find working encoder: probing failed."sv;
#endif
  }
}

static bool prepare_protocol() {
  if (http::init()) {
    BOOST_LOG(fatal) << "HTTP interface failed to initialize"sv;

#ifdef _WIN32
    BOOST_LOG(fatal) << "To relaunch Beam successfully, use the shortcut in the Start Menu. Do not run beam-server.exe manually."sv;
    std::this_thread::sleep_for(10s);
#endif

    return false;
  }
  return true;
}

#ifndef BEAM_RUST_HOST
static std::unique_ptr<platf::deinit_t> publish_host() {
  return config::sunshine.enable_discovery ? platf::publish::start() : nullptr;
}

#endif

static void wait_for_shutdown(native_host_t &host) {
#ifdef _WIN32
  // If we're using the default port and GameStream is enabled, warn the user
  if (config::sunshine.port == 47989 && is_gamestream_enabled()) {
    BOOST_LOG(fatal) << "GameStream is still enabled in GeForce Experience! This *will* cause streaming problems with Beam!"sv;
    BOOST_LOG(fatal) << "Disable GameStream on the SHIELD tab in GeForce Experience or change the Port setting on the Advanced tab in the Beam Web UI."sv;
  }
#endif

  if (tray_is_enabled && config::sunshine.system_tray) {
    host.tray_started = true;
    BOOST_LOG(info) << "Starting system tray"sv;
#ifdef _WIN32
    // TODO: Windows has a weird bug where when running as a service and on the first Windows boot,
    // he tray icon would not appear even though Sunshine is running correctly otherwise.
    // Restarting the service would allow the icon to appear normally.
    // For now we will keep the Windows tray icon on a separate thread.
    // Ideally, we would run the system tray on the main thread for all platforms.
    system_tray::init_tray_threaded();
#else
    system_tray::init_tray();
#endif
  }

  mainThreadLoop(host.shutdown);

  // Wait for shutdown, this is not necessary when we're using the main event loop
  host.shutdown->view();
}

static void finish_host(native_host_t &host) {
#ifdef _WIN32
  #ifdef BEAM_RUST_HOST
  beam::windows_session::beam_win32_session_stop_console(host.session_monitor.get());
  #else
  SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
  #endif
#endif
  // Stop accepting process signals before the shared state and logger are destroyed.
  std::signal(SIGINT, SIG_IGN);
  std::signal(SIGTERM, SIG_IGN);
  host.display.reset();
  task_pool.stop();
  task_pool.join();

#ifdef _WIN32
  #ifdef BEAM_RUST_HOST
  platf::finish_stream_tuning();
  #endif
  if (nvprefs_instance.owning_undo_file() && nvprefs_instance.load()) {
    nvprefs_instance.restore_global_profile();
    nvprefs_instance.unload();
  }
  if (host.tray_started) {
    system_tray::end_tray_threaded();
  }
#endif
}

#ifdef BEAM_RUST_HOST
static const beam_host_operations native_host_operations {
  []() noexcept { return static_cast<void *>(new (std::nothrow) native_host_t); },
  [](void *context) noexcept { delete static_cast<native_host_t *>(context); },
  [](void *context, int argc, char **argv, int *code) noexcept {
    return configure_host(*static_cast<native_host_t *>(context), argc, argv, *code);
  },
  [](void *context) noexcept { prepare_host(*static_cast<native_host_t *>(context)); },
  []() noexcept { return prepare_protocol(); },
  [](void *context) noexcept { return static_cast<native_host_t *>(context)->shutdown->peek(); },
  [](void *context) noexcept { static_cast<native_host_t *>(context)->shutdown->raise(true); },
  [](void *context) noexcept { wait_for_shutdown(*static_cast<native_host_t *>(context)); },
  [](void *context) noexcept { finish_host(*static_cast<native_host_t *>(context)); },
  []() noexcept { return lifetime::desired_exit_code.load(); },
  []() noexcept -> unsigned {
    return (config::sunshine.enable_discovery ? 1u : 0u)
         | (config::sunshine.flags[config::flag::UPNP] ? 2u : 0u);
  },
  []() noexcept { return static_cast<void *>(platf::publish::start().release()); },
  []() noexcept { return static_cast<void *>(upnp::start().release()); },
  [](void *registration) noexcept { delete static_cast<platf::deinit_t *>(registration); },
  []() noexcept { return nvhttp::start(); },
  []() noexcept { return confighttp::start(); },
  []() noexcept { return rtsp_stream::start(); },
  []() noexcept { rtsp_stream::request_stop(); }
};

extern "C" const beam_host_operations *beam_native_host_operations() noexcept {
  return &native_host_operations;
}
#else
int main(int argc, char *argv[]) {
  native_host_t host;
  int code = 0;
  if (!configure_host(host, argc, argv, code)) {
    return code;
  }
  prepare_host(host);
  if (!prepare_protocol()) {
    finish_host(host);
    return -1;
  }

  auto discovery = std::async(std::launch::async, publish_host);
  auto mapping = std::async(std::launch::async, upnp::start);
  if (!host.shutdown->peek()) {
    std::thread control {nvhttp::start};
    std::thread web {confighttp::start};
    std::thread stream {rtsp_stream::start};
    wait_for_shutdown(host);
    control.join();
    web.join();
    stream.join();
  }
  finish_host(host);
  return lifetime::desired_exit_code;
}
#endif
