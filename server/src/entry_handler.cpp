/**
 * @file entry_handler.cpp
 * @brief Definitions for entry handling functions.
 */
// standard includes
#include <algorithm>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>
#include <vector>

// local includes
#include "config.h"
#include "confighttp.h"
#include "entry_handler.h"
#include "globals.h"
#include "httpcommon.h"
#include "logging.h"
#include "network.h"
#include "platform/common.h"
#include "src/beam/auto_config.h"
#include "src/beam/users.h"
#ifdef _WIN32
  #include "platform/windows/misc.h"
  #include <shellapi.h>
#endif

extern "C" {
#ifdef _WIN32
  #include <iphlpapi.h>
#endif
}

using namespace std::literals;

void launch_ui(const std::optional<std::string> &path) {
  std::string url = std::format("https://localhost:{}", static_cast<int>(net::map_port(confighttp::PORT_HTTPS)));
  if (path) {
    url += *path;
  }
  platf::open_url(url);
}

namespace args {
  int creds(const char *name, int argc, char *argv[]) {
    if (argc < 2 || argv[0] == "help"sv || argv[1] == "help"sv) {
      help(name);
    }

    http::save_user_creds(config::sunshine.credentials_file, argv[0], argv[1]);

    return 0;
  }

  int beam_user(const char *name, int argc, char *argv[]) {
    if (argc < 2 || argv[0] == "help"sv) {
      std::cout << "Usage: "sv << name << " --beam-user <name> <password> [view]"sv << std::endl;
      return 1;
    }

    beam::users::load();
    beam::users::user_t user;
    user.name = argv[0];
    user.control = !(argc >= 3 && argv[2] == "view"sv);
    user.gamepad = user.control;
    const auto existing = beam::users::find(user.name);
    if (existing) {
      user.displays = existing->displays;
      user.enabled = existing->enabled;
      user.silent = existing->silent;
      user.gamepad = existing->gamepad;
    }

    const auto error = beam::users::save(user, existing ? user.name : std::string {}, argv[1]);
    if (!error.empty()) {
      std::cout << error << std::endl;
      return 1;
    }
    std::cout << "Beam user saved: "sv << user.name << (user.control ? " (control)"sv : " (view only)"sv) << std::endl;
    return 0;
  }

  int beam_setup(const char *name, int argc, char *argv[]) {
    if (argc < 1 || argv[0] == "help"sv) {
      std::cout << "Usage: "sv << name << " --beam-setup <file>"sv << std::endl;
      return 1;
    }

    // The installer passes the first account in a file, so the password never
    // appears on a command line. Line 1 is the user name, line 2 the password,
    // in UTF-16LE with a BOM (NSIS) or UTF-8. The file is wiped and deleted
    // right after reading.
#ifdef _WIN32
    // Read the native Unicode command line: std::filesystem must not interpret
    // the CRT's ANSI argv under the UTF-8 locale (Cyrillic paths fail that way).
    std::filesystem::path path;
    int native_argc = 0;
    auto native_argv = CommandLineToArgvW(GetCommandLineW(), &native_argc);
    if (native_argv) {
      for (int i = 1; i + 1 < native_argc; ++i) {
        if (std::wstring_view {native_argv[i]} == L"--beam-setup") {
          path = native_argv[i + 1];
          break;
        }
      }
      LocalFree(native_argv);
    }
    if (path.empty()) {
      std::cout << "Beam setup: missing password file path"sv << std::endl;
      return 1;
    }
#else
    const std::filesystem::path path {argv[0]};
#endif
    std::string bytes;
    {
      std::ifstream in(path, std::ios::binary);
      bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    {
      std::ofstream wipe(path, std::ios::binary | std::ios::in);
      wipe << std::string(bytes.size(), '\0');
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);

    std::string text;
    if (bytes.size() >= 2 && (unsigned char) bytes[0] == 0xFF && (unsigned char) bytes[1] == 0xFE) {
#ifdef _WIN32
      std::wstring wide((bytes.size() - 2) / 2, L'\0');
      std::memcpy(wide.data(), bytes.data() + 2, wide.size() * sizeof(wchar_t));
      text = platf::to_utf8(wide);
      std::fill(wide.begin(), wide.end(), L'\0');
#endif
    } else if (bytes.starts_with("\xEF\xBB\xBF")) {
      text = bytes.substr(3);
    } else {
      text = bytes;
    }
    std::fill(bytes.begin(), bytes.end(), '\0');

    std::vector<std::string> lines;
    std::string line;
    for (const char c : text) {
      if (c == '\n') {
        lines.push_back(line);
        line.clear();
      } else if (c != '\r') {
        line.push_back(c);
      }
    }
    lines.push_back(line);
    std::fill(text.begin(), text.end(), '\0');

    if (lines.size() < 2 || lines[0].empty() || lines[1].empty()) {
      std::cout << "Beam setup: the file must contain a user name and a password"sv << std::endl;
      return 1;
    }
    const auto &user_name = lines[0];
    auto &password = lines[1];

    beam::users::load();
    beam::users::user_t user;
    user.name = user_name;
    user.control = true;
    const auto existing = beam::users::find(user.name);
    if (existing) {
      user.displays = existing->displays;
      user.enabled = existing->enabled;
      user.silent = existing->silent;
      user.gamepad = existing->gamepad;
    }
    auto error = beam::users::save(user, existing ? user.name : std::string {}, password);
    if (error.empty() && http::save_user_creds(config::sunshine.credentials_file, user_name, password) != 0) {
      error = "Could not save the web panel login";
    }
    std::fill(password.begin(), password.end(), '\0');

    if (!error.empty()) {
      std::cout << "Beam setup: "sv << error << std::endl;
      return 1;
    }
    std::cout << "Beam setup: user "sv << user.name << " can log in to Beam and to the web panel"sv << std::endl;
    return 0;
  }

  int beam_defaults(const char *name, int argc, char *argv[]) {
    if (argc >= 1 && argv[0] == "help"sv) {
      std::cout << "Usage: "sv << name << " --beam-defaults"sv << std::endl;
      return 1;
    }

    // Only a fresh install: an existing server keeps its accounts
    beam::users::load();
    if (!beam::users::list().empty()) {
      std::cout << "Beam defaults: accounts exist, nothing changed"sv << std::endl;
      return 0;
    }

    // admin/admin: control, silent, also the web panel login
    beam::users::user_t admin;
    admin.name = "admin";
    admin.control = true;
    admin.silent = true;
    auto error = beam::users::save(admin, {}, "admin");
    if (error.empty() && http::save_user_creds(config::sunshine.credentials_file, admin.name, "admin") != 0) {
      error = "Could not save the web panel login";
    }

    // user/1111: view only, silent
    if (error.empty()) {
      beam::users::user_t viewer;
      viewer.name = "user";
      viewer.control = false;
      viewer.gamepad = false;
      viewer.silent = true;
      error = beam::users::save(viewer, {}, "1111");
    }

    if (!error.empty()) {
      std::cout << "Beam defaults: "sv << error << std::endl;
      return 1;
    }
#ifdef BEAM_RUST_HOST
    beam::auto_config::mark_first_install();
#endif
    std::cout << "Beam defaults: admin (control, silent, web panel) and user (view only, silent)"sv << std::endl;
    return 0;
  }

  int help(const char *name) {
    logging::print_help(name);
    return 0;
  }

  int version() {
    // version was already logged at startup
    return 0;
  }

#ifdef _WIN32
  int restore_nvprefs_undo() {
    if (nvprefs_instance.load()) {
      nvprefs_instance.restore_from_and_delete_undo_file_if_exists();
      nvprefs_instance.unload();
    }
    return 0;
  }
#endif
}  // namespace args

namespace lifetime {
  char **argv;
  std::atomic_int desired_exit_code;

  void exit_sunshine(int exit_code, bool async) {
    // Store the exit code of the first exit_sunshine() call
    int zero = 0;
    desired_exit_code.compare_exchange_strong(zero, exit_code);

    // Raise SIGINT to start termination
    std::raise(SIGINT);

    // Termination will happen asynchronously, but the caller may
    // have wanted synchronous behavior.
    while (!async) {
      std::this_thread::sleep_for(1s);
    }
  }

  void debug_trap() {
#ifdef _WIN32
    DebugBreak();
#else
    std::raise(SIGTRAP);
#endif
    // If debug trap still doesn't work, abort
    abort();
  }

  char **get_argv() {
    return argv;
  }
}  // namespace lifetime

void log_publisher_data() {
  BOOST_LOG(info) << "Package Publisher: "sv << SUNSHINE_PUBLISHER_NAME;
  BOOST_LOG(info) << "Publisher Website: "sv << SUNSHINE_PUBLISHER_WEBSITE;
  BOOST_LOG(info) << "Get support: "sv << SUNSHINE_PUBLISHER_ISSUE_URL;
}

#ifdef _WIN32
bool is_gamestream_enabled() {
  DWORD enabled;
  DWORD size = sizeof(enabled);
  return RegGetValueW(
           HKEY_LOCAL_MACHINE,
           L"SOFTWARE\\NVIDIA Corporation\\NvStream",
           L"EnableStreaming",
           RRF_RT_REG_DWORD,
           nullptr,
           &enabled,
           &size
         ) == ERROR_SUCCESS &&
         enabled != 0;
}

namespace service_ctrl {
  class service_controller {
  public:
    /**
     * @brief Constructor for service_controller class.
     * @param service_desired_access SERVICE_* desired access flags.
     */
    service_controller(DWORD service_desired_access) {
      scm_handle = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT);
      if (!scm_handle) {
        auto winerr = GetLastError();
        BOOST_LOG(error) << "OpenSCManager() failed: "sv << winerr;
        return;
      }

      service_handle = OpenServiceA(scm_handle, "BeamServer", service_desired_access);
      if (!service_handle) {
        auto winerr = GetLastError();
        BOOST_LOG(error) << "OpenService() failed: "sv << winerr;
        return;
      }
    }

    ~service_controller() {
      if (service_handle) {
        CloseServiceHandle(service_handle);
      }

      if (scm_handle) {
        CloseServiceHandle(scm_handle);
      }
    }

    /**
     * @brief Asynchronously starts the Sunshine service.
     */
    bool start_service() {
      if (!service_handle) {
        return false;
      }

      if (!StartServiceA(service_handle, 0, nullptr)) {
        auto winerr = GetLastError();
        if (winerr != ERROR_SERVICE_ALREADY_RUNNING) {
          BOOST_LOG(error) << "StartService() failed: "sv << winerr;
          return false;
        }
      }

      return true;
    }

    /**
     * @brief Query the service status.
     * @param status The SERVICE_STATUS struct to populate.
     */
    bool query_service_status(SERVICE_STATUS &status) {
      if (!service_handle) {
        return false;
      }

      if (!QueryServiceStatus(service_handle, &status)) {
        auto winerr = GetLastError();
        BOOST_LOG(error) << "QueryServiceStatus() failed: "sv << winerr;
        return false;
      }

      return true;
    }

  private:
    SC_HANDLE scm_handle = nullptr;
    SC_HANDLE service_handle = nullptr;
  };

  bool is_service_running() {
    service_controller sc {SERVICE_QUERY_STATUS};

    SERVICE_STATUS status;
    if (!sc.query_service_status(status)) {
      return false;
    }

    return status.dwCurrentState == SERVICE_RUNNING;
  }

  bool start_service() {
    service_controller sc {SERVICE_QUERY_STATUS | SERVICE_START};

    std::cout << "Starting Sunshine..."sv;

    // This operation is asynchronous, so we must wait for it to complete
    if (!sc.start_service()) {
      return false;
    }

    SERVICE_STATUS status;
    do {
      Sleep(1000);
      std::cout << '.';
    } while (sc.query_service_status(status) && status.dwCurrentState == SERVICE_START_PENDING);

    if (status.dwCurrentState != SERVICE_RUNNING) {
      BOOST_LOG(error) << SERVICE_NAME " failed to start: "sv << status.dwWin32ExitCode;
      return false;
    }

    std::cout << std::endl;
    return true;
  }

  bool wait_for_ui_ready() {
    std::cout << "Waiting for Web UI to be ready...";

    // Wait up to 30 seconds for the web UI to start
    for (int i = 0; i < 30; i++) {
      PMIB_TCPTABLE tcp_table = nullptr;
      ULONG table_size = 0;
      ULONG err;

      auto fg = util::fail_guard([&tcp_table]() {
        free(tcp_table);
      });

      do {
        // Query all open TCP sockets to look for our web UI port
        err = GetTcpTable(tcp_table, &table_size, false);
        if (err == ERROR_INSUFFICIENT_BUFFER) {
          free(tcp_table);
          tcp_table = (PMIB_TCPTABLE) malloc(table_size);
        }
      } while (err == ERROR_INSUFFICIENT_BUFFER);

      if (err != NO_ERROR) {
        BOOST_LOG(error) << "Failed to query TCP table: "sv << err;
        return false;
      }

      uint16_t port_nbo = htons(net::map_port(confighttp::PORT_HTTPS));
      for (DWORD i = 0; i < tcp_table->dwNumEntries; i++) {
        auto &entry = tcp_table->table[i];

        // Look for our port in the listening state
        if (entry.dwLocalPort == port_nbo && entry.dwState == MIB_TCP_STATE_LISTEN) {
          std::cout << std::endl;
          return true;
        }
      }

      Sleep(1000);
      std::cout << '.';
    }

    std::cout << "timed out"sv << std::endl;
    return false;
  }
}  // namespace service_ctrl
#endif
