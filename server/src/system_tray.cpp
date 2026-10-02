/**
 * @file src/system_tray.cpp
 * @brief Definitions for the system tray icon and notification system.
 */
// macros
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1

  #if defined(_WIN32)
    #define WIN32_LEAN_AND_MEAN
    #include <accctrl.h>
    #include <aclapi.h>
    #include "platform/windows/utils.h"
    #define TRAY_ICON WEB_DIR "images/beam.ico"
    #define TRAY_ICON_PLAYING WEB_DIR "images/beam-playing.ico"
    #define TRAY_ICON_PAUSING WEB_DIR "images/beam-pausing.ico"
    #define TRAY_ICON_LOCKED WEB_DIR "images/beam-locked.ico"
  #elif defined(__linux__) || defined(linux) || defined(__linux)
    #define TRAY_ICON SUNSHINE_TRAY_PREFIX "-tray"
    #define TRAY_ICON_PLAYING SUNSHINE_TRAY_PREFIX "-playing"
    #define TRAY_ICON_PAUSING SUNSHINE_TRAY_PREFIX "-pausing"
    #define TRAY_ICON_LOCKED SUNSHINE_TRAY_PREFIX "-locked"
  #elif defined(__APPLE__) || defined(__MACH__)
    #define TRAY_ICON WEB_DIR "images/logo-beam-16.png"
    #define TRAY_ICON_PLAYING WEB_DIR "images/beam-playing-16.png"
    #define TRAY_ICON_PAUSING WEB_DIR "images/beam-pausing-16.png"
    #define TRAY_ICON_LOCKED WEB_DIR "images/beam-locked-16.png"
    #include <dispatch/dispatch.h>
  #endif

  #define TRAY_MSG_NO_APP_RUNNING "Завершить сеанс"

  #ifndef BOOST_PROCESS_VERSION
    #define BOOST_PROCESS_VERSION 1
  #endif

  // standard includes
  #include <atomic>
  #include <chrono>
  #include <csignal>
  #include <format>
  #include <string>
  #include <thread>
  #include <deque>
  #include <mutex>
  #include <functional>

  // lib includes
  #include <boost/filesystem.hpp>
  #include <boost/process/v1/environment.hpp>
  #include <tray/src/tray.h>

  // local includes
  #include "config.h"
  #include "confighttp.h"
  #include "display_device.h"
  #include "logging.h"
  #include "platform/common.h"
  #include "process.h"
  #include "stream.h"
  #include "beam/connections.h"
  #include "network.h"
  #include "src/entry_handler.h"

using namespace std::literals;

// system_tray namespace
namespace system_tray {

  static std::atomic tray_initialized = false;
  static std::mutex tray_queue_mutex;
  static std::deque<std::function<void()>> tray_queue;

  // Never wait for the shell/menu from capture, RTSP or authentication threads.
  static void post_tray_update(std::function<void()> update) {
    if (!tray_initialized) return;
    std::lock_guard lock(tray_queue_mutex);
    if (tray_queue.size() >= 64) tray_queue.pop_front();
    tray_queue.push_back(std::move(update));
  }


  // Threading variables for all platforms
  static std::thread tray_thread;
  static std::atomic tray_thread_running = false;
  static std::atomic tray_thread_should_exit = false;

  void tray_open_ui_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Opening UI from system tray"sv;
    launch_ui();
  }

  void
  tray_force_stop_cb(struct tray_menu *item) {
    BOOST_LOG(info) << "Force stop from system tray"sv;
    proc::proc.terminate();
  }

  void tray_reset_display_device_config_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Resetting display device config from system tray"sv;

    std::ignore = display_device::reset_persistence();
  }

  void tray_restart_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Restarting from system tray"sv;

    proc::proc.terminate();
    platf::restart();
  }

  void tray_quit_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Quitting from system tray"sv;

    proc::proc.terminate();

  #ifdef _WIN32
    // If we're running in a service, return a special status to
    // tell it to terminate too, otherwise it will just respawn us.
    if (GetConsoleWindow() == nullptr) {
      lifetime::exit_sunshine(ERROR_SHUTDOWN_IN_PROGRESS, true);
      return;
    }
  #endif

    lifetime::exit_sunshine(0, true);
  }

  // Tray menu
  static struct tray tray = {
    .icon = TRAY_ICON,
    .tooltip = PROJECT_NAME,
    .menu =
      (struct tray_menu[]) {
        // todo - use boost/locale to translate menu strings
        { .text = "Открыть Beam", .cb = tray_open_ui_cb },
        { .text = "-" },
        // { .text = "-" },
        // { .text = "Donate",
        //   .submenu =
        //     (struct tray_menu[]) {
        //       { .text = "GitHub Sponsors", .cb = tray_donate_github_cb },
        //       { .text = "MEE6", .cb = tray_donate_mee6_cb },
        //       { .text = "Patreon", .cb = tray_donate_patreon_cb },
        //       { .text = "PayPal", .cb = tray_donate_paypal_cb },
        //       { .text = nullptr } } },
        // { .text = "-" },
        { .text = TRAY_MSG_NO_APP_RUNNING, .cb = tray_force_stop_cb },
        { .text = "Нет активных подключений", .disabled = 1 },
  // Currently display device settings are only supported on Windows
  #ifdef _WIN32
        {.text = "Сбросить настройки экранов", .cb = tray_reset_display_device_config_cb},
  #endif
        {.text = "Перезапустить", .cb = tray_restart_cb},
        {.text = "Выход", .cb = tray_quit_cb},
        {.text = nullptr}
      },
    .iconPathCount = 4,
    .allIconPaths = {TRAY_ICON, TRAY_ICON_LOCKED, TRAY_ICON_PLAYING, TRAY_ICON_PAUSING},
  };

  int init_tray() {
  #ifdef _WIN32
    // If we're running as SYSTEM, Explorer.exe will not have permission to open our thread handle
    // to monitor for thread termination. If Explorer fails to open our thread, our tray icon
    // will persist forever if we terminate unexpectedly. To avoid this, we will modify our thread
    // DACL to add an ACE that allows SYNCHRONIZE access to Everyone.
    {
      PACL old_dacl;
      PSECURITY_DESCRIPTOR sd;
      auto error = GetSecurityInfo(GetCurrentThread(), SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old_dacl, nullptr, &sd);
      if (error != ERROR_SUCCESS) {
        BOOST_LOG(warning) << "GetSecurityInfo() failed: "sv << error;
        return 1;
      }

      auto free_sd = util::fail_guard([sd]() {
        LocalFree(sd);
      });

      SID_IDENTIFIER_AUTHORITY sid_authority = SECURITY_WORLD_SID_AUTHORITY;
      PSID world_sid;
      if (!AllocateAndInitializeSid(&sid_authority, 1, SECURITY_WORLD_RID, 0, 0, 0, 0, 0, 0, 0, &world_sid)) {
        error = GetLastError();
        BOOST_LOG(warning) << "AllocateAndInitializeSid() failed: "sv << error;
        return 1;
      }

      auto free_sid = util::fail_guard([world_sid]() {
        FreeSid(world_sid);
      });

      EXPLICIT_ACCESS ea {};
      ea.grfAccessPermissions = SYNCHRONIZE;
      ea.grfAccessMode = GRANT_ACCESS;
      ea.grfInheritance = NO_INHERITANCE;
      ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
      ea.Trustee.ptstrName = (LPSTR) world_sid;

      PACL new_dacl;
      error = SetEntriesInAcl(1, &ea, old_dacl, &new_dacl);
      if (error != ERROR_SUCCESS) {
        BOOST_LOG(warning) << "SetEntriesInAcl() failed: "sv << error;
        return 1;
      }

      auto free_new_dacl = util::fail_guard([new_dacl]() {
        LocalFree(new_dacl);
      });

      error = SetSecurityInfo(GetCurrentThread(), SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, new_dacl, nullptr);
      if (error != ERROR_SUCCESS) {
        BOOST_LOG(warning) << "SetSecurityInfo() failed: "sv << error;
        return 1;
      }
    }

    // Wait for the shell to be initialized before registering the tray icon.
    // This ensures the tray icon works reliably after a logoff/logon cycle.
    while (GetShellWindow() == nullptr) {
      Sleep(1000);
    }
  #endif

    if (tray_init(&tray) < 0) {
      BOOST_LOG(warning) << "Failed to create system tray"sv;
      return 1;
    }

    BOOST_LOG(info) << "System tray created"sv;
    tray_initialized = true;
    return 0;
  }

  int process_tray_events() {
    if (!tray_initialized) {
      return 1;
    }

    // Process one iteration of the tray loop with non-blocking mode (0)
    if (const int result = tray_loop(0); result != 0) {
      BOOST_LOG(warning) << "System tray loop failed"sv;
      return result;
    }

    return 0;
  }

  int end_tray() {
    if (tray_initialized) {
      tray_initialized = false;
      { std::lock_guard lock(tray_queue_mutex); tray_queue.clear(); }
      tray_exit();
    }
    return 0;
  }

  static void update_status_tray();

  void update_tray_playing(std::string app_name) {
    post_tray_update([app_name] {
      if (!tray_initialized) {
        return;
      }

      tray.notification_title = nullptr;
      tray.notification_text = nullptr;
      tray.notification_cb = nullptr;
      tray.notification_icon = nullptr;
      tray.icon = TRAY_ICON_PLAYING;

      update_status_tray();
      tray.icon = TRAY_ICON_PLAYING;
      tray.notification_title = "App launched";
      char msg[256];
      static char force_close_msg[256];
      snprintf(msg, std::size(msg), "%s launched.", app_name.c_str());
      snprintf(force_close_msg, std::size(force_close_msg), "Force close [%s]", app_name.c_str());
      tray.notification_text = msg;
      tray.notification_icon = TRAY_ICON_PLAYING;
      tray.tooltip = PROJECT_NAME;
      tray.menu[2].text = force_close_msg;
      update_status_tray();

    });
  }

  void update_tray_pausing(std::string app_name) {
    post_tray_update([app_name] {
      if (!tray_initialized) {
        return;
      }

      tray.notification_title = nullptr;
      tray.notification_text = nullptr;
      tray.notification_cb = nullptr;
      tray.notification_icon = nullptr;
      tray.icon = TRAY_ICON_PAUSING;
      update_status_tray();
      char msg[256];
      snprintf(msg, std::size(msg), "Streaming paused for %s", app_name.c_str());
      tray.icon = TRAY_ICON_PAUSING;
      tray.notification_title = "Stream Paused";
      tray.notification_text = msg;
      tray.notification_icon = TRAY_ICON_PAUSING;
      tray.tooltip = PROJECT_NAME;
      update_status_tray();

    });
  }

  void update_tray_stopped(std::string app_name) {
    post_tray_update([app_name] {
      if (!tray_initialized) {
        return;
      }

      tray.notification_title = nullptr;
      tray.notification_text = nullptr;
      tray.notification_cb = nullptr;
      tray.notification_icon = nullptr;
      tray.icon = TRAY_ICON;
      update_status_tray();
      char msg[256];
      snprintf(msg, std::size(msg), "Streaming stopped for %s", app_name.c_str());
      tray.icon = TRAY_ICON;
      tray.notification_icon = TRAY_ICON;
      tray.notification_title = "Application Stopped";
      tray.notification_text = msg;
      tray.tooltip = PROJECT_NAME;
      tray.menu[2].text = TRAY_MSG_NO_APP_RUNNING;
      update_status_tray();

    });
  }

  void
  update_tray_launch_error(std::string app_name, int exit_code) {
    post_tray_update([app_name, exit_code] {
      if (!tray_initialized) {
        return;
      }

      tray.notification_title = NULL;
      tray.notification_text = NULL;
      tray.notification_cb = NULL;
      tray.notification_icon = NULL;
      tray.icon = TRAY_ICON;
      update_status_tray();
      char msg[256];
      snprintf(msg, std::size(msg), "Application %s exited too fast with code %d. Click here to terminate the stream.", app_name.c_str(), exit_code);
      tray.icon = TRAY_ICON;
      tray.notification_icon = TRAY_ICON;
      tray.notification_title = "Launch Error";
      tray.notification_text = msg;
      tray.notification_cb = []() {
        BOOST_LOG(info) << "Force stop from notification"sv;
        proc::proc.terminate();
      };
      tray.tooltip = PROJECT_NAME;
      update_status_tray();

    });
  }

  void update_tray_require_pin() {
    post_tray_update([] {
      if (!tray_initialized) {
        return;
      }

      tray.notification_title = nullptr;
      tray.notification_text = nullptr;
      tray.notification_cb = nullptr;
      tray.notification_icon = nullptr;
      tray.icon = TRAY_ICON;
      update_status_tray();
      tray.icon = TRAY_ICON;
      tray.notification_title = "Incoming Pairing Request";
      tray.notification_text = "Click here to complete the pairing process";
      tray.notification_icon = TRAY_ICON_LOCKED;
      tray.tooltip = PROJECT_NAME;
      tray.notification_cb = []() {
        launch_ui("/users#pin");
      };
      update_status_tray();

    });
  }

  void
  update_tray_paired(std::string device_name) {
    post_tray_update([device_name] {
      if (!tray_initialized) {
        return;
      }

      tray.notification_title = NULL;
      tray.notification_text = NULL;
      tray.notification_cb = NULL;
      tray.notification_icon = NULL;
      update_status_tray();
      char msg[256];
      snprintf(msg, std::size(msg), "Device %s paired Succesfully. Please make sure you have access to the device.", device_name.c_str());
      tray.notification_title = "Device Paired Succesfully";
      tray.notification_text = msg;
      tray.notification_icon = TRAY_ICON;
      tray.tooltip = PROJECT_NAME;
      update_status_tray();

    });
  }

  void
  update_tray_client_connected(std::string client_name) {
    post_tray_update([client_name] {
      if (!tray_initialized) {
        return;
      }

      tray.notification_title = NULL;
      tray.notification_text = NULL;
      tray.notification_cb = NULL;
      tray.notification_icon = NULL;
      tray.icon = TRAY_ICON;
      update_status_tray();
      char msg[256];
      snprintf(msg, std::size(msg), "%s has connected to the session.", client_name.c_str());
      tray.notification_title = "Client Connected";
      tray.notification_text = msg;
      tray.notification_icon = TRAY_ICON;
      tray.tooltip = PROJECT_NAME;
      update_status_tray();

    });
  }

  static void update_status_tray() {
    static std::string tooltip;
    static std::string menu_title;
    static std::vector<std::string> labels;
    static std::vector<tray_menu> users_menu;
    labels = stream::session::connected_users();
    tray.icon = labels.empty() ? TRAY_ICON : TRAY_ICON_PLAYING;
    tooltip = beam::connections::tooltip(labels);
    tray.tooltip = tooltip.c_str();
    menu_title = labels.empty() ? "Нет активных подключений" : "Подключены: " + std::to_string(labels.size());
    users_menu.assign(labels.size() + 1, {});
    for (size_t i = 0; i < labels.size(); ++i) {
      users_menu[i].text = labels[i].c_str();
      users_menu[i].disabled = 1;
    }
    tray.menu[3].text = menu_title.c_str();
    tray.menu[3].disabled = labels.empty();
    tray.menu[3].submenu = labels.empty() ? nullptr : users_menu.data();
    tray_update(&tray);
  }

  // Threading functions available on all platforms
  static void tray_thread_worker() {
    BOOST_LOG(info) << "System tray thread started"sv;

    // Initialize the tray in this thread
    if (init_tray() != 0) {
      BOOST_LOG(error) << "Failed to initialize tray in thread"sv;
      tray_thread_running = false;
      return;
    }

    tray_thread_running = true;

    std::vector<std::string> previous_users;
    bool first_status = true;

    // Main tray event loop
    while (!tray_thread_should_exit) {
      std::deque<std::function<void()>> updates;
      {
        std::lock_guard lock(tray_queue_mutex);
        updates.swap(tray_queue);
      }
      for (auto& update : updates) update();
      if (process_tray_events() != 0) {
        BOOST_LOG(warning) << "Tray event processing failed in thread"sv;
        break;
      }

      const auto users = stream::session::connected_users();
      if (first_status || users != previous_users) {
        tray.notification_title = nullptr; tray.notification_text = nullptr;
        tray.notification_cb = nullptr; tray.notification_icon = nullptr;
        update_status_tray(); previous_users = users; first_status = false;
      }

      // Sleep to avoid busy waiting
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    // Clean up the tray
    end_tray();
    tray_thread_running = false;
    BOOST_LOG(info) << "System tray thread ended"sv;
  }

  int init_tray_threaded() {
    if (tray_thread_running) {
      BOOST_LOG(warning) << "Tray thread is already running"sv;
      return 1;
    }

    // All tray strings stay UTF-8; the Windows backend uses explicit wide APIs.
    static const std::string title_str = "Открыть Beam (" + config::nvhttp.sunshine_name + ":" + std::to_string(net::map_port(confighttp::PORT_HTTPS)) + ")";
    tray.menu[0].text = title_str.c_str();

    if (config::sunshine.hide_tray_controls) {
      tray.menu[1].text = nullptr;
    }

    tray_thread_should_exit = false;

    try {
      tray_thread = std::thread(tray_thread_worker);

      // Wait for the thread to start and initialize
      const auto start_time = std::chrono::steady_clock::now();
      while (!tray_thread_running && !tray_thread_should_exit) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

        // Timeout after 10 seconds
        if (std::chrono::steady_clock::now() - start_time > std::chrono::seconds(10)) {
          BOOST_LOG(error) << "Tray thread initialization timeout"sv;
          tray_thread_should_exit = true;
          if (tray_thread.joinable()) {
            tray_thread.join();
          }
          return 1;
        }
      }

      if (!tray_thread_running) {
        BOOST_LOG(error) << "Tray thread failed to start"sv;
        if (tray_thread.joinable()) {
          tray_thread.join();
        }
        return 1;
      }

      BOOST_LOG(info) << "System tray thread initialized successfully"sv;
      return 0;
    } catch (const std::exception &e) {
      BOOST_LOG(error) << "Failed to create tray thread: " << e.what();
      return 1;
    }
  }

  int end_tray_threaded() {
    if (!tray_thread_running) {
      return 0;
    }

    BOOST_LOG(info) << "Stopping system tray thread"sv;
    tray_thread_should_exit = true;

    if (tray_thread.joinable()) {
      tray_thread.join();
    }

    BOOST_LOG(info) << "System tray thread stopped"sv;
    return 0;
  }

}  // namespace system_tray

  #ifdef BOOST_PROCESS_VERSION
    #undef BOOST_PROCESS_VERSION 1
  #endif

#endif
