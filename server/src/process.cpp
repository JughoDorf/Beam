/**
 * @file src/process.cpp
 * @brief Definitions for the startup and shutdown of the apps started by a streaming Session.
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

#ifndef BOOST_PROCESS_VERSION
 #define BOOST_PROCESS_VERSION 1
#endif
// standard includes
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// lib includes
#include <boost/algorithm/string.hpp>
#include <boost/crc.hpp>
#include <boost/filesystem.hpp>
#include <boost/program_options/parsers.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <openssl/evp.h>
#include <openssl/sha.h>

// local includes
#include "config.h"
#include "crypto.h"
#include "display_device.h"
#ifdef BEAM_RUST_HOST
  #include "beam/app_launch_config_rust.h"
#endif
#include "beam/app_lifecycle_rust.h"
#include "beam/display_policy.h"
#include "file_handler.h"
#include "logging.h"
#include "platform/common.h"
#include "process.h"
#include "httpcommon.h"
#include "system_tray.h"
#include "utility.h"
#include "video.h"
#include "uuid.h"

#ifdef _WIN32
  #include <display_device/windows/win_api_layer.h>
  // from_utf8() string conversion function
  #include "platform/windows/misc.h"
  #include "platform/windows/utils.h"

  // _SH constants for _wfsopen()
  #include <share.h>
  #ifndef BEAM_RUST_HOST
    #include <condition_variable>
  #endif
#endif

#define DEFAULT_APP_IMAGE_PATH SUNSHINE_ASSETS_DIR "/box.png"

namespace proc {
  using namespace std::literals;
  namespace pt = boost::property_tree;
  namespace lifecycle = beam::app_lifecycle;

  namespace {
    std::mutex capture_display_mutex;
    std::string active_capture_display;
  }

  std::string capture_display_name() {
    std::lock_guard lock {capture_display_mutex};
    return active_capture_display;
  }

  void set_capture_display_name(std::string name) {
    std::lock_guard lock {capture_display_mutex};
    active_capture_display = std::move(name);
  }

  proc_t proc;

  int input_only_app_id = -1;
  std::string input_only_app_id_str;
  int terminate_app_id = -1;
  std::string terminate_app_id_str;

#ifdef _WIN32
  struct hdr_task_t {
    display_device::WinApiLayer api;
    DISPLAYCONFIG_PATH_INFO target {};
    std::string device_path;
    std::string name;
    const bool retry_hdr;

    lifecycle::HdrRead read() {
      const auto capture = name.empty() ? capture_display_name() : name;
      if (capture.empty() || is_user_session_locked()) return lifecycle::HdrRead::pending;
      const auto devices = api.queryDisplayConfig(display_device::QueryType::Active);
      if (!devices) return lifecycle::HdrRead::pending;
      const auto &paths = devices->m_paths;
      const auto found = std::find_if(paths.begin(), paths.end(), [&](const auto &path) {
        return api.getDisplayName(path) == capture;
      });
      if (found == paths.end()) return lifecycle::HdrRead::pending;
      const auto state = api.getHdrState(*found);
      if (!state) return retry_hdr ? lifecycle::HdrRead::pending : lifecycle::HdrRead::unavailable;
      auto identity = api.getMonitorDevicePath(*found);
      if (identity.empty()) return lifecycle::HdrRead::pending;
      target = *found;
      device_path = std::move(identity);
      name = capture;
      return *state == display_device::HdrState::Enabled ? lifecycle::HdrRead::on : lifecycle::HdrRead::off;
    }

    bool set(bool enabled) {
      if (api.getMonitorDevicePath(target) != device_path) return false;
      const auto state = enabled ? display_device::HdrState::Enabled : display_device::HdrState::Disabled;
      const auto result = api.setHdrState(target, state);
      BOOST_LOG(debug) << "Beam: HDR " << (enabled ? "on" : "off") << " for " << name
                       << (result ? " applied" : " failed");
      return result;
    }

#ifdef BEAM_RUST_HOST
    lifecycle::HdrTask *task = nullptr;

    hdr_task_t(bool automatic, bool requested, std::string display): name(std::move(display)), retry_hdr(automatic && requested) {
      static constexpr lifecycle::HdrOperations operations {
        .read = [](void *context) noexcept -> std::uint8_t {
          try {
            return std::uint8_t(static_cast<hdr_task_t *>(context)->read());
          } catch (...) {
            return std::uint8_t(lifecycle::HdrRead::unavailable);
          }
        },
        .set = [](void *context, bool enabled) noexcept {
          try {
            return static_cast<hdr_task_t *>(context)->set(enabled);
          } catch (...) {
            return false;
          }
        },
      };
      task = lifecycle::beam_app_hdr_start(this, &operations, automatic, requested);
      if (!task) BOOST_LOG(warning) << "Beam: could not start the HDR task"sv;
    }

    void cancel() { lifecycle::beam_app_hdr_cancel(task); }
    ~hdr_task_t() { lifecycle::beam_app_hdr_finish(task); }
#else
    std::optional<bool> restore;
    std::jthread worker;

    hdr_task_t(bool automatic, bool requested, std::string display): name(std::move(display)), retry_hdr(automatic && requested),
        worker([this, automatic, requested](std::stop_token stop) {
          try {
            std::mutex mutex;
            std::condition_variable_any wake;
            auto next_delay = 200ms;
            auto state = lifecycle::HdrRead::pending;
            while (!stop.stop_requested()) {
              state = read();
              if (state != lifecycle::HdrRead::pending) break;
              if (next_delay > 1600ms) return;
              std::unique_lock lock {mutex};
              wake.wait_for(lock, stop, next_delay, [] { return false; });
              next_delay *= 2;
            }
            if (stop.stop_requested() || state == lifecycle::HdrRead::unavailable) return;
            const bool original = state == lifecycle::HdrRead::on;
            bool current = original;
            if (current && set(false)) current = false;
            if ((automatic ? requested : original) && !current && !stop.stop_requested() && set(true)) current = true;
            if (current != original) restore = original;
          } catch (...) {
          }
        }) {}

    void cancel() { worker.request_stop(); }
    ~hdr_task_t() {
      cancel();
      worker.join();
      if (restore) {
        try { set(*restore); } catch (...) { }
      }
    }
#endif
  };

#endif

  class deinit_t: public platf::deinit_t {
  public:
    ~deinit_t() {
      proc.terminate();
#ifdef _WIN32
      VDISPLAY::shutdownDriver();
#endif
    }
  };

  std::unique_ptr<platf::deinit_t> init() {
    return std::make_unique<deinit_t>();
  }

  void terminate_process_group(boost::process::v1::child &proc, boost::process::v1::group &group, std::chrono::seconds exit_timeout) {
#ifdef BEAM_RUST_HOST
    struct Context {
      boost::process::v1::child &child;
      boost::process::v1::group &job;
      std::chrono::seconds timeout;
    } context {proc, group, exit_timeout};
    static constexpr lifecycle::Group operations {
      .running = [](void *opaque) noexcept {
        auto &job = static_cast<Context *>(opaque)->job;
        return job.valid() && platf::process_group_running(std::uintptr_t(job.native_handle()));
      },
      .request_exit = [](void *opaque) noexcept {
        try {
          return platf::request_process_group_exit(std::uintptr_t(static_cast<Context *>(opaque)->job.native_handle()));
        } catch (...) {
          return false;
        }
      },
      .force_close = [](void *opaque) noexcept {
        auto &job = static_cast<Context *>(opaque)->job;
        std::error_code ec;
        job.terminate(ec);
        job.detach();
      },
      .detach_child = [](void *opaque) noexcept {
        auto &child = static_cast<Context *>(opaque)->child;
        if (child.valid()) child.detach();
      },
      .notice = [](void *opaque, std::uint8_t code) noexcept {
        switch (static_cast<lifecycle::ExitNotice>(code)) {
          case lifecycle::ExitNotice::immediate:
            BOOST_LOG(info) << "No graceful exit timeout was specified for this app. Forcefully terminating the app's processes."sv;
            break;
          case lifecycle::ExitNotice::declined:
            BOOST_LOG(info) << "App did not respond to a graceful termination request. Forcefully terminating the app's processes."sv;
            break;
          case lifecycle::ExitNotice::waiting:
            BOOST_LOG(info) << "Successfully requested the app to exit. Waiting up to "sv
                            << static_cast<Context *>(opaque)->timeout.count() << " seconds for it to close."sv;
            break;
          case lifecycle::ExitNotice::completed:
            BOOST_LOG(info) << "All app processes have successfully exited."sv;
            break;
          case lifecycle::ExitNotice::timed_out:
            BOOST_LOG(warning) << "App did not fully exit within the timeout. Terminating the app's remaining processes."sv;
            break;
        }
      },
    };
    lifecycle::beam_app_close_group(&context, &operations, exit_timeout.count());
#else
    if (group.valid() && platf::process_group_running((std::uintptr_t) group.native_handle())) {
      if (exit_timeout.count() > 0) {
        // Request processes in the group to exit gracefully
        if (platf::request_process_group_exit((std::uintptr_t) group.native_handle())) {
          // If the request was successful, wait for a little while for them to exit.
          BOOST_LOG(info) << "Successfully requested the app to exit. Waiting up to "sv << exit_timeout.count() << " seconds for it to close."sv;

          // group::wait_for() and similar functions are broken and deprecated, so we use a simple polling loop
          while (platf::process_group_running((std::uintptr_t) group.native_handle()) && (--exit_timeout).count() >= 0) {
            std::this_thread::sleep_for(1s);
          }

          if (exit_timeout.count() < 0) {
            BOOST_LOG(warning) << "App did not fully exit within the timeout. Terminating the app's remaining processes."sv;
          } else {
            BOOST_LOG(info) << "All app processes have successfully exited."sv;
          }
        } else {
          BOOST_LOG(info) << "App did not respond to a graceful termination request. Forcefully terminating the app's processes."sv;
        }
      } else {
        BOOST_LOG(info) << "No graceful exit timeout was specified for this app. Forcefully terminating the app's processes."sv;
      }

      // We always call terminate() even if we waited successfully for all processes above.
      // This ensures the process group state is consistent with the OS in boost.
      std::error_code ec;
      group.terminate(ec);
      group.detach();
    }

    if (proc.valid()) {
      // avoid zombie process
      proc.detach();
    }
#endif
  }

  boost::filesystem::path find_working_directory(const std::string &cmd, const boost::process::v1::environment &env) {
    // Parse the raw command string into parts to get the actual command portion
#ifdef _WIN32
    auto parts = boost::program_options::split_winmain(cmd);
#else
    auto parts = boost::program_options::split_unix(cmd);
#endif
    if (parts.empty()) {
      BOOST_LOG(error) << "Unable to parse command: "sv << cmd;
      return boost::filesystem::path();
    }

    BOOST_LOG(debug) << "Parsed target ["sv << parts.at(0) << "] from command ["sv << cmd << ']';

    // If the target is a URL, don't parse any further here
    if (parts.at(0).find("://") != std::string::npos) {
      return boost::filesystem::path();
    }

    // If the cmd path is not an absolute path, resolve it using our PATH variable
    boost::filesystem::path cmd_path(parts.at(0));
    if (!cmd_path.is_absolute()) {
      cmd_path = boost::process::v1::search_path(parts.at(0));
      if (cmd_path.empty()) {
        BOOST_LOG(error) << "Unable to find executable ["sv << parts.at(0) << "]. Is it in your PATH?"sv;
        return boost::filesystem::path();
      }
    }

    BOOST_LOG(debug) << "Resolved target ["sv << parts.at(0) << "] to path ["sv << cmd_path << ']';

    // Now that we have a complete path, we can just use parent_path()
    return cmd_path.parent_path();
  }

  void proc_t::launch_input_only() {
    _app_id = input_only_app_id;
    _app_name = "Remote Input";
    _app.uuid = REMOTE_INPUT_UUID;
    _app.terminate_on_pause = true;
    allow_client_commands = false;
    placebo = true;

#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
    system_tray::update_tray_playing(_app_name);
#endif
  }

  std::uint8_t proc_t::invoke_app_command(void *context, std::uint8_t action, std::size_t index) noexcept {
    auto &self = *static_cast<proc_t *>(context);
    const auto step = static_cast<lifecycle::Step>(action);
    using Result = lifecycle::Result;
    try {
      if (step == lifecycle::Step::commit_preparation) {
        self._prepared_commands = index;
        return std::uint8_t(Result::done);
      }

      if (step == lifecycle::Step::mark_running) {
        self._env["BEAM_APP_STATUS"] = "RUNNING";
        return std::uint8_t(Result::done);
      }

      const auto &app = self._app;
      const bool prepare = step == lifecycle::Step::prepare;
      const bool undo = step == lifecycle::Step::undo;
      const bool detached = step == lifecycle::Step::detached;
      const auto *hook = prepare || undo ? &app.prep_cmds.at(index) : nullptr;
      const auto &command = hook ? (prepare ? hook->do_cmd : hook->undo_cmd) :
                            detached ? app.detached.at(index) : app.cmd;
      if (hook && command.empty()) return std::uint8_t(Result::done);
      const bool elevated = hook ? hook->elevated : app.elevated;
      auto working_dir = app.working_dir.empty() ?
        find_working_directory(command, self._env) : boost::filesystem::path(app.working_dir);
      if (prepare) {
        BOOST_LOG(info) << "Executing Do Cmd: ["sv << command << "] elevated: " << elevated;
      } else if (undo) {
        BOOST_LOG(info) << "Executing Undo Cmd: ["sv << command << ']';
      } else {
        BOOST_LOG(info) << (detached ? "Spawning ["sv : "Executing: ["sv) << command << "] in ["sv << working_dir << ']';
      }

      std::error_code ec;
      auto *group = step == lifecycle::Step::main ? &self._process_group : nullptr;
      auto child = platf::run_command(elevated, true, command, working_dir, self._env, self._pipe.get(), ec, group);
      if (ec) {
        if (prepare) {
          BOOST_LOG(error) << "Couldn't run ["sv << command << "]: System: "sv << ec.message();
          if (ec == std::errc::permission_denied) return std::uint8_t(Result::permission_denied);
        } else {
          BOOST_LOG(warning) << (detached ? "Couldn't spawn ["sv : "Couldn't run ["sv) << command << "]: System: "sv << ec.message();
        }
        return std::uint8_t(Result::failed);
      }

      if (group) {
        self._process = std::move(child);
      } else if (detached) {
        child.detach();
      } else {
        child.wait();
        const auto code = child.exit_code();
        if (code != 0) {
          if (prepare) {
            BOOST_LOG(error) << '[' << command << "] failed with code ["sv << code << ']';
          } else {
            BOOST_LOG(warning) << "Return code ["sv << code << ']';
          }
          return std::uint8_t(Result::failed);
        }
      }
      return std::uint8_t(Result::done);
    } catch (const std::exception &exception) {
      BOOST_LOG(error) << "Application command failed: "sv << exception.what();
    } catch (...) {
      BOOST_LOG(error) << "Application command failed."sv;
    }
    return std::uint8_t(Result::failed);
  }

  int proc_t::execute(const ctx_t& app, std::shared_ptr<rtsp_stream::launch_session_t> launch_session) {
    if (_app_id == input_only_app_id) {
      terminate(false, false);
      std::this_thread::sleep_for(1s);
    } else {
      // Ensure starting from a clean slate
      terminate(false, false);
    }
    display_device::begin_app();

    _app = app;
    _app_id = util::from_view(app.id);
    _app_name = app.name;
    allow_client_commands = app.allow_client_commands;

    uint32_t client_width = launch_session->width ? launch_session->width : 1920;
    uint32_t client_height = launch_session->height ? launch_session->height : 1080;

    uint32_t render_width = client_width;
    uint32_t render_height = client_height;

    int scale_factor = launch_session->scale_factor;
    if (_app.scale_factor != 100) {
      scale_factor = _app.scale_factor;
    }

    if (scale_factor != 100) {
      render_width *= ((float)scale_factor / 100);
      render_height *= ((float)scale_factor / 100);

      // Chop the last bit to ensure the scaled resolution is even numbered
      // Most odd resolutions won't work well
      render_width &= ~1;
      render_height &= ~1;
    }

    launch_session->width = render_width;
    launch_session->height = render_height;

    this->initial_display = config::video.output_name;
    // Executed when returning from function
    auto fg = util::fail_guard([&]() {
      // Restore to user defined output name
      config::video.output_name = this->initial_display;
      terminate();
      display_device::revert_configuration();
    });

    if (!app.gamepad.empty()) {
      _saved_input_config = std::make_shared<config::input_t>(config::input);
      if (app.gamepad == "disabled") {
        config::input.controller = false;
      } else {
        config::input.controller = true;
        config::input.gamepad = app.gamepad;
      }
    }

#ifdef _WIN32
    const bool require_virtual_display = launch_session->virtual_display || _app.virtual_display;
    if (
      config::video.headless_mode        // Headless mode
      || require_virtual_display         // User or app requested virtual display
      || !video::allow_encoder_probing() // No active display presents
    ) {
      if (VDISPLAY::ensureDriver() == VDISPLAY::DRIVER_STATUS::OK && display_device::checkpoint_virtual_display()) {
        // Try set the render adapter matching the capture adapter if user has specified one
        if (!config::video.adapter_name.empty()) {
          VDISPLAY::setRenderAdapterByName(platf::from_utf8(config::video.adapter_name));
        }

        std::string device_name;
        std::string device_uuid_str;
        uuid_util::uuid_t device_uuid;

        if (_app.use_app_identity) {
          device_name = _app.name;
          if (_app.per_client_app_identity) {
            device_uuid = uuid_util::uuid_t::parse(launch_session->unique_id);
            auto app_uuid = uuid_util::uuid_t::parse(_app.uuid);

            // Use XOR to mix the two UUIDs
            device_uuid.b64[0] ^= app_uuid.b64[0];
            device_uuid.b64[1] ^= app_uuid.b64[1];

            device_uuid_str = device_uuid.string();
          } else {
            device_uuid_str = _app.uuid;
            device_uuid = uuid_util::uuid_t::parse(_app.uuid);
          }
        } else {
          device_name = launch_session->device_name;
          device_uuid_str = launch_session->unique_id;
          device_uuid = uuid_util::uuid_t::parse(launch_session->unique_id);
        }

        GUID display_guid {};
        memcpy(&display_guid, &device_uuid, sizeof(display_guid));

        int target_fps = launch_session->fps ? launch_session->fps : 60000;

        if (target_fps < 1000) {
          target_fps *= 1000;
        }

        if (config::video.double_refreshrate) {
          target_fps *= 2;
        }

        _virtual_monitor = VDISPLAY::createVirtualDisplay(
          device_uuid_str.c_str(),
          device_name.c_str(),
          render_width,
          render_height,
          target_fps,
          display_guid
        );

        if (_virtual_monitor) {
          const auto &vdisplayName = VDISPLAY::displayName(*_virtual_monitor);
          BOOST_LOG(info) << "Virtual Display created at " << vdisplayName;

          const auto display_status = VDISPLAY::configureMonitor(*_virtual_monitor, render_width, render_height,
            launch_session->fps ? target_fps : 0, config::video.isolated_virtual_display_option);
          if (display_status != ERROR_SUCCESS) {
            BOOST_LOG(warning) << "Beam: virtual monitor will use its driver-selected mode and position. Windows error " << display_status;
          }

          // Set virtual_display to true when everything went fine
          this->virtual_display = true;
          auto name = platf::to_utf8(vdisplayName);

          // When using virtual display, we don't care which display user configured to use.
          // So we always set output_name to the newly created virtual display as a workaround for
          // empty name when probing graphics cards.

          config::video.output_name = display_device::map_display_name(name);
          set_capture_display_name(std::move(name));
        } else {
          BOOST_LOG(warning) << "Virtual Display creation failed, or cannot get created display name in time!";
          if (require_virtual_display) return 503;
        }
      } else {
        if (require_virtual_display) return 503;
      }
    }

    const auto display_config = beam::screens::session_config(config::video, this->virtual_display);
    display_device::configure_display(display_config, *launch_session);

#else

    display_device::configure_display(config::video, *launch_session);

#endif

    // Probe encoders again before streaming to ensure our chosen
    // encoder matches the active GPU (which could have changed
    // due to hotplugging, driver crash, primary monitor change,
    // or any number of other factors).
    if (rtsp_stream::session_count() == 0 && video::probe_encoders()) {
      if (config::video.ignore_encoder_probe_failure) {
        BOOST_LOG(warning) << "Encoder probe failed, but continuing due to user configuration.";
      } else {
        return 503;
      }
    }

    std::string fps_str;
    char fps_buf[8];
    snprintf(fps_buf, sizeof(fps_buf), "%.3f", (float)launch_session->fps / 1000.0f);
    fps_str = fps_buf;

    // Add Stream-specific environment variables
    // Sunshine Compatibility
    _env["SUNSHINE_APP_ID"] = _app.id;
    _env["SUNSHINE_APP_NAME"] = _app.name;
    _env["SUNSHINE_CLIENT_WIDTH"] = std::to_string(render_width);
    _env["SUNSHINE_CLIENT_HEIGHT"] = std::to_string(render_height);
    _env["SUNSHINE_CLIENT_FPS"] = config::sunshine.envvar_compatibility_mode ? std::to_string(std::round((float)launch_session->fps / 1000.0f)) : fps_str;
    _env["SUNSHINE_CLIENT_HDR"] = launch_session->enable_hdr ? "true" : "false";
    _env["SUNSHINE_CLIENT_GCMAP"] = std::to_string(launch_session->gcmap);
    _env["SUNSHINE_CLIENT_HOST_AUDIO"] = launch_session->host_audio ? "true" : "false";
    _env["SUNSHINE_CLIENT_ENABLE_SOPS"] = launch_session->enable_sops ? "true" : "false";

    _env["BEAM_APP_ID"] = _app.id;
    _env["BEAM_APP_NAME"] = _app.name;
    _env["BEAM_APP_UUID"] = _app.uuid;
    _env["BEAM_APP_STATUS"] = "STARTING";
    _env["BEAM_CLIENT_UUID"] = launch_session->unique_id;
    _env["BEAM_CLIENT_NAME"] = launch_session->device_name;
    _env["BEAM_CLIENT_WIDTH"] = std::to_string(render_width);
    _env["BEAM_CLIENT_HEIGHT"] = std::to_string(render_height);
    _env["BEAM_CLIENT_RENDER_WIDTH"] = std::to_string(launch_session->width);
    _env["BEAM_CLIENT_RENDER_HEIGHT"] = std::to_string(launch_session->height);
    _env["BEAM_CLIENT_SCALE_FACTOR"] = std::to_string(scale_factor);
    _env["BEAM_CLIENT_FPS"] = fps_str;
    _env["BEAM_CLIENT_HDR"] = launch_session->enable_hdr ? "true" : "false";
    _env["BEAM_CLIENT_GCMAP"] = std::to_string(launch_session->gcmap);
    _env["BEAM_CLIENT_HOST_AUDIO"] = launch_session->host_audio ? "true" : "false";
    _env["BEAM_CLIENT_ENABLE_SOPS"] = launch_session->enable_sops ? "true" : "false";

    int channelCount = launch_session->surround_info & 65535;
    switch (channelCount) {
      case 2:
        _env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "2.0";
        _env["BEAM_CLIENT_AUDIO_CONFIGURATION"] = "2.0";
        break;
      case 6:
        _env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "5.1";
        _env["BEAM_CLIENT_AUDIO_CONFIGURATION"] = "5.1";
        break;
      case 8:
        _env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "7.1";
        _env["BEAM_CLIENT_AUDIO_CONFIGURATION"] = "7.1";
        break;
    }
    _env["SUNSHINE_CLIENT_AUDIO_SURROUND_PARAMS"] = launch_session->surround_params;
    _env["BEAM_CLIENT_AUDIO_SURROUND_PARAMS"] = launch_session->surround_params;

    if (!_app.output.empty() && _app.output != "null"sv) {
#ifdef _WIN32
      // fopen() interprets the filename as an ANSI string on Windows, so we must convert it
      // to UTF-16 and use the wchar_t variants for proper Unicode log file path support.
      auto woutput = platf::from_utf8(_app.output);

      // Use _SH_DENYNO to allow us to open this log file again for writing even if it is
      // still open from a previous execution. This is required to handle the case of a
      // detached process executing again while the previous process is still running.
      _pipe.reset(_wfsopen(woutput.c_str(), L"a", _SH_DENYNO));
#else
      _pipe.reset(fopen(_app.output.c_str(), "a"));
#endif
    }

    _prepared_commands = 0;
    const bool has_main = !_app.cmd.empty();
#ifdef BEAM_RUST_HOST
    if (!lifecycle::beam_app_launch(this, invoke_app_command,
          _app.prep_cmds.size(), _app.detached.size(), has_main)) return -1;
#else
    const auto invoke = [this](lifecycle::Step step, std::size_t index) {
      return static_cast<lifecycle::Result>(invoke_app_command(this, std::uint8_t(step), index));
    };
    for (; _prepared_commands < _app.prep_cmds.size(); ++_prepared_commands) {
      const auto result = invoke(lifecycle::Step::prepare, _prepared_commands);
      if (result != lifecycle::Result::done && (has_main || result != lifecycle::Result::permission_denied)) return -1;
    }
    if (invoke(lifecycle::Step::mark_running, 0) != lifecycle::Result::done) return -1;
    for (std::size_t i = 0; i < _app.detached.size(); ++i) invoke(lifecycle::Step::detached, i);
    if (has_main && invoke(lifecycle::Step::main, 0) != lifecycle::Result::done) return -1;
#endif
    if (!has_main) {
      BOOST_LOG(info) << "No commands configured, showing desktop..."sv;
      placebo = true;
    }

    _app_launch_time = std::chrono::steady_clock::now();

#ifdef _WIN32
    // Independent physical capture does not select a global display and must
    // not toggle the Windows HDR state of another client's monitor.
    if (!launch_session->input_only && (virtual_display || !video::beam_independent_displays_supported())) {
      const auto automatic = config::video.dd.hdr_option == config::video_t::dd_t::hdr_option_e::automatic;
      _hdr = std::make_shared<hdr_task_t>(automatic, launch_session->enable_hdr, capture_display_name());
    }
#endif

    fg.disable();
#ifdef BEAM_RUST_HOST
    lifecycle::beam_app_hooks_reset(true);
#endif

#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
    system_tray::update_tray_playing(_app.name);
#endif

    return 0;
  }

  int proc_t::running() {
#ifndef _WIN32
    // On POSIX OSes, we must periodically wait for our children to avoid
    // them becoming zombies. This must be synchronized carefully with
    // calls to bp::wait() and platf::process_group_running() which both
    // invoke waitpid() under the hood.
    auto reaper = util::fail_guard([]() {
      while (waitpid(-1, nullptr, WNOHANG) > 0);
    });
#endif

    static constexpr lifecycle::Watch watch {
      .group_running = [](void *context) noexcept {
        auto &group = static_cast<proc_t *>(context)->_process_group;
        return group && platf::process_group_running((std::uintptr_t) group.native_handle());
      },
      .child_running = [](void *context) noexcept {
        std::error_code ec;
        return static_cast<proc_t *>(context)->_process.running(ec);
      },
    };
    const bool has_child = bool(_process);
    const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - _app_launch_time).count();
#ifdef BEAM_RUST_HOST
    const auto state = static_cast<lifecycle::State>(
      lifecycle::beam_app_observe(this, &watch, placebo, _app.wait_all, has_child, _app.auto_detach, age));
#else
    auto state = lifecycle::State::idle;
    if (placebo || (_app.wait_all && watch.group_running(this)) || (has_child && watch.child_running(this))) {
      state = lifecycle::State::active;
    } else if (has_child) {
      state = (_app.auto_detach && age >= 0 && age < 5000) ? lifecycle::State::auto_detach : lifecycle::State::exited;
    }
#endif
    if (state == lifecycle::State::active) return _app_id;
    if (state == lifecycle::State::auto_detach) {
      BOOST_LOG(info) << "App exited with code ["sv << _process.native_exit_code() << "] within 5 seconds of launch. Treating the app as a detached command."sv;
      BOOST_LOG(info) << "Adjust this behavior in the Applications tab or apps.json if this is not what you want."sv;
      placebo = true;

    #if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
      if (_process.native_exit_code() != 0) {
        system_tray::update_tray_launch_error(proc::proc.get_last_run_app_name(), _process.native_exit_code());
      }
    #endif

      return _app_id;
    }

    // Perform cleanup actions now if needed
    if (state == lifecycle::State::exited) {
      terminate();
    }

    return 0;
  }

  struct app_state_commands_t {
    std::vector<cmd_t> commands;
    std::string working_dir;
    boost::process::v1::environment env;
    bool resuming;

    bool run(std::size_t index) noexcept {
      try {
        const auto &command = commands.at(index);
        const auto &line = resuming ? command.do_cmd : command.undo_cmd;
        if (line.empty()) return true;
        auto workdir = working_dir.empty() ?
          find_working_directory(line, env) : boost::filesystem::path(working_dir);
        BOOST_LOG(info) << (resuming ? "Executing Resume Cmd: ["sv : "Executing Pause Cmd: ["sv)
                        << line << "] elevated: " << command.elevated;
        std::error_code ec;
        auto child = platf::run_command(command.elevated, true, line, workdir, env, nullptr, ec, nullptr);
        if (ec) {
          BOOST_LOG(error) << "Couldn't run ["sv << line << "]: System: "sv << ec.message();
          return false;
        }
        child.wait();
        const auto code = child.exit_code();
        if (code != 0) {
          BOOST_LOG(error) << '[' << line << "] failed with code ["sv << code << ']';
          return false;
        }
        return true;
      } catch (const std::exception &exception) {
        BOOST_LOG(error) << "Application state command failed: "sv << exception.what();
        return false;
      } catch (...) {
        BOOST_LOG(error) << "Application state command failed."sv;
        return false;
      }
    }
  };

  static void run_app_state_commands(const ctx_t &app, const boost::process::v1::environment &env, bool resuming) {
    if (app.state_cmds.empty()) return;
#ifdef BEAM_RUST_HOST
    const auto generation = lifecycle::beam_app_hooks_generation();
    if (generation == 0) return;
#endif
    auto batch = std::make_unique<app_state_commands_t>(app_state_commands_t {
      app.state_cmds, app.working_dir, env, resuming
    });
    batch->env["BEAM_APP_STATUS"] = resuming ? "RESUMING" : "PAUSING";
#ifdef BEAM_RUST_HOST
    static constexpr lifecycle::Hooks operations {
      .run = [](void *context, std::size_t index) noexcept {
        return static_cast<app_state_commands_t *>(context)->run(index);
      },
      .release = [](void *context) noexcept { delete static_cast<app_state_commands_t *>(context); },
    };
    const auto count = batch->commands.size();
    if (!lifecycle::beam_app_hooks_submit(batch.release(), &operations, count, generation) &&
        lifecycle::beam_app_hooks_generation() == generation) {
      BOOST_LOG(error) << "Could not schedule application state commands."sv;
    }
#else
    std::thread([batch = std::move(batch)] {
      for (std::size_t i = 0; i < batch->commands.size(); ++i) {
        if (!batch->run(i)) break;
      }
    }).detach();
#endif
  }

  void proc_t::resume() {
    BOOST_LOG(info) << "Session resuming for app [" << _app_name << "].";
    run_app_state_commands(_app, _env, true);
  }

  void proc_t::pause() {
    if (!running()) {
      BOOST_LOG(info) << "Session already stopped, do not run pause commands.";
      return;
    }

    if (_app.terminate_on_pause) {
      BOOST_LOG(info) << "Terminating app [" << _app_name << "] when all clients are disconnected. Pause commands are skipped.";
      terminate();
      return;
    }

    BOOST_LOG(info) << "Session pausing for app [" << _app_name << "].";

    run_app_state_commands(_app, _env, false);

#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
    system_tray::update_tray_pausing(proc::proc.get_last_run_app_name());
#endif
  }

  void proc_t::terminate(bool immediate, bool needs_refresh) {
#ifdef BEAM_RUST_HOST
    lifecycle::beam_app_hooks_reset(false);
#endif
#ifdef _WIN32
    if (_hdr) _hdr->cancel();
#endif
    placebo = false;

    if (!immediate) {
      terminate_process_group(_process, _process_group, _app.exit_timeout);
    }

    _process = boost::process::v1::child();
    _process_group = boost::process::v1::group();

    _env["BEAM_APP_STATUS"] = "TERMINATING";

    auto prepared = std::exchange(_prepared_commands, 0);
#ifdef BEAM_RUST_HOST
    lifecycle::beam_app_rollback(this, invoke_app_command, prepared);
#else
    while (prepared != 0) {
      invoke_app_command(this, std::uint8_t(lifecycle::Step::undo), --prepared);
    }
#endif

    _pipe.reset();

    bool has_run = _app_id > 0;

#ifdef _WIN32
    // Restore HDR while the target display is still present.
    _hdr.reset();

    const bool used_virtual_display = bool(_virtual_monitor);
    bool virtual_settings_restored = false;
    if (used_virtual_display) {
      virtual_settings_restored = display_device::revert_configuration_now();
      if (!virtual_settings_restored) BOOST_LOG(warning) << "Beam: display restoration will be retried after virtual display removal";
      _virtual_monitor.reset();
    }

    // Only show the Stopped notification if we actually have an app to stop
    // Since terminate() is always run when a new app has started
    if (proc::proc.get_last_run_app_name().length() > 0 && has_run) {
      if (used_virtual_display && virtual_settings_restored) {
        display_device::reset_persistence();
      } else {
        display_device::revert_configuration();
      }
#else
    if (proc::proc.get_last_run_app_name().length() > 0 && has_run) {
      display_device::revert_configuration();
#endif

#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
      system_tray::update_tray_stopped(proc::proc.get_last_run_app_name());
#endif
    }

    // Load the configured output_name first
    // to prevent the value being write to empty when the initial terminate happens
    if (!has_run && initial_display.empty()) {
      initial_display = config::video.output_name;
    } else {
      // Restore output name to its original value
      config::video.output_name = initial_display;
    }

    _app_id = -1;
    _app_name.clear();
    _app = {};
    set_capture_display_name({});
    initial_display.clear();
    virtual_display = false;
    allow_client_commands = false;

    if (_saved_input_config) {
      config::input = *_saved_input_config;
      _saved_input_config.reset();
    }

    if (needs_refresh) {
      refresh(config::stream.file_apps, false);
    }
  }

  const std::vector<ctx_t> &proc_t::get_apps() const {
    return _apps;
  }

  std::vector<ctx_t> &proc_t::get_apps() {
    return _apps;
  }

  // Gets application image from application list.
  // Returns image from assets directory if found there.
  // Returns default image if image configuration is not set.
  // Returns http content-type header compatible image type.
  std::string proc_t::get_app_image(int app_id) {
    auto iter = std::find_if(_apps.begin(), _apps.end(), [&app_id](const auto app) {
      return app.id == std::to_string(app_id);
    });
    auto app_image_path = iter == _apps.end() ? std::string() : iter->image_path;

    return validate_app_image_path(app_image_path);
  }

  std::string proc_t::get_last_run_app_name() {
    return _app_name;
  }

  std::string proc_t::get_running_app_uuid() {
    return _app.uuid;
  }

  boost::process::environment proc_t::get_env() {
    return _env;
  }

  proc_t::~proc_t() {
    // It's not safe to call terminate() here because our proc_t is a static variable
    // that may be destroyed after the Boost loggers have been destroyed. Instead,
    // we return a deinit_t to main() to handle termination when we're exiting.
    // Once we reach this point here, termination must have already happened.
    assert(!placebo);
    assert(!_process.running());
  }

#ifndef BEAM_RUST_HOST
  std::string_view::iterator find_match(std::string_view::iterator begin, std::string_view::iterator end) {
    int stack = 0;

    --begin;
    do {
      ++begin;
      switch (*begin) {
        case '(':
          ++stack;
          break;
        case ')':
          --stack;
      }
    } while (begin != end && stack != 0);

    if (begin == end) {
      throw std::out_of_range("Missing closing bracket \')\'");
    }
    return begin;
  }

  std::string parse_env_val(boost::process::v1::native_environment &env, const std::string_view &val_raw) {
    auto pos = std::begin(val_raw);
    auto dollar = std::find(pos, std::end(val_raw), '$');

    std::stringstream ss;

    while (dollar != std::end(val_raw)) {
      auto next = dollar + 1;
      if (next != std::end(val_raw)) {
        switch (*next) {
          case '(':
            {
              ss.write(pos, (dollar - pos));
              auto var_begin = next + 1;
              auto var_end = find_match(next, std::end(val_raw));
              auto var_name = std::string {var_begin, var_end};

#ifdef _WIN32
              // Windows treats environment variable names in a case-insensitive manner,
              // so we look for a case-insensitive match here. This is critical for
              // correctly appending to PATH on Windows.
              auto itr = std::find_if(env.cbegin(), env.cend(), [&](const auto &e) {
                return boost::iequals(e.get_name(), var_name);
              });
              if (itr != env.cend()) {
                // Use an existing case-insensitive match
                var_name = itr->get_name();
              }
#endif

              ss << env[var_name].to_string();

              pos = var_end + 1;
              next = var_end;

              break;
            }
          case '$':
            ss.write(pos, (next - pos));
            pos = next + 1;
            ++next;
            break;
        }

        dollar = std::find(next, std::end(val_raw), '$');
      } else {
        dollar = next;
      }
    }

    ss.write(pos, (dollar - pos));

    return ss.str();
  }
#endif

  std::string validate_app_image_path(std::string app_image_path) {
    if (app_image_path.empty()) {
      return DEFAULT_APP_IMAGE_PATH;
    }

    // get the image extension and convert it to lowercase
    auto image_extension = std::filesystem::path(app_image_path).extension().string();
    boost::to_lower(image_extension);

    // return the default box image if extension is not "png"
    if (image_extension != ".png") {
      return DEFAULT_APP_IMAGE_PATH;
    }

    // check if image is in assets directory
    auto full_image_path = std::filesystem::path(SUNSHINE_ASSETS_DIR) / app_image_path;
    if (std::filesystem::exists(full_image_path)) {
      return full_image_path.string();
    } else if (app_image_path == "./assets/steam.png") {
      // handle old default steam image definition
      return SUNSHINE_ASSETS_DIR "/steam.png";
    }

    // check if specified image exists
    std::error_code code;
    if (!std::filesystem::exists(app_image_path, code)) {
      // return default box image if image does not exist
      BOOST_LOG(warning) << "Couldn't find app image at path ["sv << app_image_path << ']';
      return DEFAULT_APP_IMAGE_PATH;
    }

    // image is a png, and not in assets directory
    // return only "content-type" http header compatible image type
    return app_image_path;
  }

  std::optional<std::string> calculate_sha256(const std::string &filename) {
    crypto::md_ctx_t ctx {EVP_MD_CTX_create()};
    if (!ctx) {
      return std::nullopt;
    }

    if (!EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr)) {
      return std::nullopt;
    }

    // Read file and update calculated SHA
    char buf[1024 * 16];
    std::ifstream file(filename, std::ifstream::binary);
    while (file.good()) {
      file.read(buf, sizeof(buf));
      if (!EVP_DigestUpdate(ctx.get(), buf, file.gcount())) {
        return std::nullopt;
      }
    }
    file.close();

    unsigned char result[SHA256_DIGEST_LENGTH];
    if (!EVP_DigestFinal_ex(ctx.get(), result, nullptr)) {
      return std::nullopt;
    }

    // Transform byte-array to string
    std::stringstream ss;
    ss << std::hex << std::setfill('0');
    for (const auto &byte : result) {
      ss << std::setw(2) << (int) byte;
    }
    return ss.str();
  }

  uint32_t calculate_crc32(const std::string &input) {
    boost::crc_32_type result;
    result.process_bytes(input.data(), input.length());
    return result.checksum();
  }

  std::tuple<std::string, std::string> calculate_app_id(const std::string &app_name, std::string app_image_path, int index) {
    // Generate id by hashing name with image data if present
    std::vector<std::string> to_hash;
    to_hash.push_back(app_name);
    auto file_path = validate_app_image_path(app_image_path);
    if (file_path != DEFAULT_APP_IMAGE_PATH) {
      auto file_hash = calculate_sha256(file_path);
      if (file_hash) {
        to_hash.push_back(file_hash.value());
      } else {
        // Fallback to just hashing image path
        to_hash.push_back(file_path);
      }
    }

    // Create combined strings for hash
    std::stringstream ss;
    for_each(to_hash.begin(), to_hash.end(), [&ss](const std::string &s) {
      ss << s;
    });
    auto input_no_index = ss.str();
    ss << index;
    auto input_with_index = ss.str();

    // CRC32 then truncate to signed 32-bit range due to client limitations
    auto id_no_index = std::to_string(abs((int32_t) calculate_crc32(input_no_index)));
    auto id_with_index = std::to_string(abs((int32_t) calculate_crc32(input_with_index)));

    return std::make_tuple(id_no_index, id_with_index);
  }

#ifndef BEAM_RUST_HOST
  /**
   * @brief Migrate the applications stored in the file tree by merging in a new app.
   *
   * This function updates the application entries in *fileTree_p* using the data in *inputTree_p*.
   * If an app in the file tree does not have a UUID, one is generated and inserted.
   * If an app with the same UUID as the new app is found, it is replaced.
   * Additionally, empty keys (such as "prep-cmd" or "detached") and keys no longer needed ("launching", "index")
   * are removed from the input.
   *
   * Legacy versions of Sunshine/Beam stored boolean and integer values as strings.
   * The following keys are converted:
   *   - Boolean keys: "exclude-global-prep-cmd", "elevated", "auto-detach", "wait-all",
   *                     "use-app-identity", "per-client-app-identity", "virtual-display"
   *   - Integer keys: "exit-timeout"
   *
   * A migration version is stored in the file tree (under "version") so that future changes can be applied.
   *
   * @param fileTree_p Pointer to the JSON object representing the file tree.
   * @param inputTree_p Pointer to the JSON object representing the new app.
   */
  void migrate_apps(nlohmann::json* fileTree_p, nlohmann::json* inputTree_p) {
    std::string new_app_uuid;

    if (inputTree_p) {
      // If the input contains a non-empty "uuid", use it; otherwise generate one.
      if (inputTree_p->contains("uuid") && !(*inputTree_p)["uuid"].get<std::string>().empty()) {
        new_app_uuid = (*inputTree_p)["uuid"].get<std::string>();
      } else {
        new_app_uuid = uuid_util::uuid_t::generate().string();
        (*inputTree_p)["uuid"] = new_app_uuid;
      }

      // Remove "prep-cmd" if empty.
      if (inputTree_p->contains("prep-cmd") && (*inputTree_p)["prep-cmd"].empty()) {
        inputTree_p->erase("prep-cmd");
      }

      // Remove "detached" if empty.
      if (inputTree_p->contains("detached") && (*inputTree_p)["detached"].empty()) {
        inputTree_p->erase("detached");
      }

      // Remove keys that are no longer needed.
      inputTree_p->erase("launching");
      inputTree_p->erase("index");
    }

    // Get the current apps array; if it doesn't exist, create one.
    nlohmann::json newApps = nlohmann::json::array();
    if (fileTree_p->contains("apps") && (*fileTree_p)["apps"].is_array()) {
      for (auto &app : (*fileTree_p)["apps"]) {
        // For apps without a UUID, generate one and remove "launching".
        if (!app.contains("uuid") || app["uuid"].get<std::string>().empty()) {
          app["uuid"] = uuid_util::uuid_t::generate().string();
          app.erase("launching");
          newApps.push_back(std::move(app));
        } else {
          // If an app with the same UUID as the new app is found, replace it.
          if (!new_app_uuid.empty() && app["uuid"].get<std::string>() == new_app_uuid) {
            newApps.push_back(*inputTree_p);
            new_app_uuid.clear();
          } else {
            newApps.push_back(std::move(app));
          }
        }
      }
    }
    // If the new app's UUID has not been merged yet, add it.
    if (!new_app_uuid.empty() && inputTree_p) {
      newApps.push_back(*inputTree_p);
    }
    (*fileTree_p)["apps"] = newApps;
  }

  void migration_v2(nlohmann::json& fileTree) {
    static const int this_version = 2;
    // Determine the current migration version (default to 1 if not present).
    int file_version = 1;
    if (fileTree.contains("version")) {
      try {
        file_version = fileTree["version"].get<int>();
      } catch (const std::exception& e) {
        BOOST_LOG(info) << "Cannot parse apps.json version, treating as v1: " << e.what();
      }
    }

    // If the version is less than this_version, perform legacy conversion.
    if (file_version < this_version) {
      BOOST_LOG(info) << "Migrating app list from v1 to v2...";
      migrate_apps(&fileTree, nullptr);

      // List of keys to convert to booleans.
      std::vector<std::string> boolean_keys = {
        "allow-client-commands",
        "exclude-global-prep-cmd",
        "elevated",
        "auto-detach",
        "wait-all",
        "use-app-identity",
        "per-client-app-identity",
        "virtual-display"
      };

      // List of keys to convert to integers.
      std::vector<std::string> integer_keys = {
        "exit-timeout",
        "scale-factor"
      };

      // Walk through each app and convert legacy string values.
      for (auto &app : fileTree["apps"]) {
        for (const auto &key : boolean_keys) {
          if (app.contains(key)) {
            auto& _key = app[key];
            if (_key.is_string()) {
              std::string s = _key.get<std::string>();
              std::transform(s.begin(), s.end(), s.begin(), ::tolower);  // Normalize to lowercase for comparison
              _key = (s == "true" || s == "on" || s == "yes");
            } else if (_key.is_array()) {
              // Check if the array contains at least one item and interpret the first element
              if (!_key.empty() && _key[0].is_string()) {
                std::string first = _key[0].get<std::string>();
                std::transform(first.begin(), first.end(), first.begin(), ::tolower);  // Normalize
                if (first == "on" || first == "true" || first == "yes") {
                  _key = true;
                } else if (first == "off" || first == "false" || first == "no") {
                  _key = false;
                } else {
                  _key = false;  // Default for unknown values
                }
              } else {
                _key = false;  // Treat empty arrays or non-string first elements as false
              }
            } else {
              // Fallback: Treat truthy/falsey cases
              if (_key.is_boolean()) {
                // Leave booleans as they are
              } else if (_key.is_number()) {
                _key = (_key.get<double>() != 0);  // Non-zero numbers are truthy
              } else if (_key.is_null()) {
                _key = false;  // Null is false
              } else {
                _key = !_key.empty();  // Non-empty objects/arrays are truthy, empty ones are falsey
              }
            }
          }
        }

        for (const auto &key : integer_keys) {
          if (app.contains(key) && app[key].is_string()) {
            std::string s = app[key].get<std::string>();
            app[key] = std::stoi(s);
          }
        }

        // For each entry in the "prep-cmd" array, convert "elevated" if necessary.
        if (app.contains("prep-cmd") && app["prep-cmd"].is_array()) {
          for (auto &prep : app["prep-cmd"]) {
            if (prep.contains("elevated") && prep["elevated"].is_string()) {
              std::string s = prep["elevated"].get<std::string>();
              prep["elevated"] = (s == "true");
            }
          }
        }
      }

      // Update migration version to this_version.
      fileTree["version"] = this_version;

      BOOST_LOG(info) << "Migrated app list from v1 to v2.";
    }
  }

  void migrate(nlohmann::json& fileTree, const std::string& fileName) {
    int last_version = 2;

    int file_version = 0;
    if (fileTree.contains("version")) {
      file_version = fileTree["version"].get<int>();
    }

    if (file_version < last_version) {
      migration_v2(fileTree);
      file_handler::write_file(fileName.c_str(), fileTree.dump(4));
    }
  }
#endif

#ifdef BEAM_RUST_HOST
  namespace launch_config = beam::app_launch_config;

  struct launch_catalogue_t {
    boost::process::v1::environment &environment;
    std::vector<ctx_t> &apps;
  };

  static auto find_environment_variable(boost::process::v1::environment &environment, std::string_view name) {
    return std::find_if(environment.cbegin(), environment.cend(), [&](const auto &entry) {
#ifdef _WIN32
      return boost::iequals(entry.get_name(), name);
#else
      return entry.get_name() == name;
#endif
    });
  }

  static int load_launch_catalogue(const std::string &path, launch_catalogue_t &catalogue) {
    using launch_config::Text;
    using launch_config::Hook;
    const auto hooks = [](const std::vector<config::prep_cmd_t> &commands) {
      std::vector<Hook> result;
      result.reserve(commands.size());
      for (const auto &command : commands) {
        result.push_back({beam::server_info::view(command.do_cmd), beam::server_info::view(command.undo_cmd), command.elevated});
      }
      return result;
    };
    const auto prep = hooks(config::sunshine.prep_cmds);
    const auto state = hooks(config::sunshine.state_cmds);
    const launch_config::Callbacks callbacks {
      [](void *context, Text key, void *target, launch_config::Output copy) noexcept {
        try {
          auto &env = static_cast<launch_catalogue_t *>(context)->environment;
          const auto entry = find_environment_variable(env, {key.data, key.len});
          if (entry == env.cend()) return true;
          const auto value = entry->to_string();
          return copy(target, value.data(), value.size());
        } catch (...) {
          return false;
        }
      },
      [](void *context, Text key, Text value) noexcept {
        try {
          auto &env = static_cast<launch_catalogue_t *>(context)->environment;
          const auto entry = find_environment_variable(env, {key.data, key.len});
          auto name = entry == env.cend() ? std::string(key.data, key.len) : entry->get_name();
          env[name] = std::string(value.data, value.len);
          return true;
        } catch (...) {
          return false;
        }
      },
      [](void *context, const launch_config::App &app) noexcept {
        try {
          const auto string = [](Text value) { return std::string(value.data, value.len); };
          const auto commands = [&](launch_config::List<Hook> hooks) {
            std::vector<cmd_t> result;
            result.reserve(hooks.len);
            for (std::size_t i = 0; i < hooks.len; ++i) {
              const auto &hook = hooks.data[i];
              result.emplace_back(string(hook.run), string(hook.undo), bool(hook.elevated));
            }
            return result;
          };
          ctx_t ctx {};
          ctx.uuid = string(app.uuid);
          ctx.name = string(app.name);
          ctx.cmd = string(app.command);
          ctx.working_dir = string(app.directory);
          ctx.output = string(app.output);
          ctx.image_path = string(app.image);
          ctx.gamepad = string(app.gamepad);
          ctx.prep_cmds = commands(app.prep);
          ctx.state_cmds = commands(app.state);
          ctx.detached.reserve(app.detached.len);
          for (std::size_t i = 0; i < app.detached.len; ++i) {
            ctx.detached.emplace_back(string(app.detached.data[i]));
          }
          ctx.elevated = app.flags & launch_config::elevated;
          ctx.auto_detach = app.flags & launch_config::auto_detach;
          ctx.wait_all = app.flags & launch_config::wait_all;
          ctx.virtual_display = app.flags & launch_config::virtual_display;
          ctx.use_app_identity = app.flags & launch_config::app_identity;
          ctx.per_client_app_identity = app.flags & launch_config::per_client_identity;
          ctx.allow_client_commands = app.flags & launch_config::client_commands;
          ctx.terminate_on_pause = app.flags & launch_config::terminate_on_pause;
          ctx.scale_factor = app.scale;
          ctx.exit_timeout = std::chrono::seconds {app.exit_timeout};
          static_cast<launch_catalogue_t *>(context)->apps.emplace_back(std::move(ctx));
          return true;
        } catch (...) {
          return false;
        }
      },
      [](void *, const char *message, std::size_t length) noexcept {
        try {
          BOOST_LOG(warning) << "Application catalogue: "sv << std::string_view(message, length);
          return true;
        } catch (...) {
          return false;
        }
      },
    };
    const auto utf8 = std::filesystem::path(path).u8string();
    return launch_config::beam_app_launch_config({reinterpret_cast<const char *>(utf8.data()), utf8.size()},
      {prep.data(), prep.size()}, {state.data(), state.size()}, &catalogue, callbacks);
  }
#endif

  std::optional<proc::proc_t> parse(const std::string &file_name) {
#ifdef BEAM_RUST_HOST
    // Refresh from the original server environment. A concurrent process
    // launch may temporarily change the Windows executable search path.
    static const boost::process::v1::environment inherited {boost::this_process::environment()};
    auto this_env = inherited;
#else
    auto this_env = boost::this_process::environment();
#endif

    std::set<std::string> ids;
    std::vector<proc::ctx_t> apps;
    int i = 0;

  #ifdef BEAM_RUST_HOST
    launch_catalogue_t catalogue {this_env, apps};
    const auto loaded = load_launch_catalogue(file_name, catalogue);
    const bool fallback_desktop = loaded < 0;
    if (loaded <= 0) {
      apps.clear();
      this_env = inherited;
    }
    for (auto &app : apps) {
      app.idx = std::to_string(i);
      auto [base, indexed] = calculate_app_id(app.name, app.image_path, i++);
      app.id = ids.contains(base) ? std::move(indexed) : std::move(base);
      ids.insert(app.id);
    }
  #else
    size_t fail_count = 0;
    do {
      // Read the JSON file into a tree.
      nlohmann::json tree;
      try {
        std::string content = file_handler::read_file(file_name.c_str());
        tree = nlohmann::json::parse(content);
      } catch (const std::exception& e) {
        BOOST_LOG(warning) << "Couldn't read apps.json properly! Apps will not be loaded."sv;
        break;
      }

      try {
        migrate(tree, file_name);

        if (tree.contains("env") && tree["env"].is_object()) {
          for (auto &item : tree["env"].items()) {
            this_env[item.key()] = parse_env_val(this_env, item.value().get<std::string>());
          }
        }

        // Ensure the "apps" array exists.
        if (!tree.contains("apps") || !tree["apps"].is_array()) {
          BOOST_LOG(warning) << "No apps were defined in apps.json!!!"sv;
          break;
        }

        // Iterate over each application in the "apps" array.
        for (auto &app_node : tree["apps"]) {
          proc::ctx_t ctx;
          ctx.idx = std::to_string(i);
          ctx.uuid = app_node.at("uuid");

          // Build the list of preparation commands.
          std::vector<proc::cmd_t> prep_cmds;
          bool exclude_global_prep = app_node.value("exclude-global-prep-cmd", false);
          if (!exclude_global_prep) {
            prep_cmds.reserve(config::sunshine.prep_cmds.size());
            for (auto &prep_cmd : config::sunshine.prep_cmds) {
              auto do_cmd = parse_env_val(this_env, prep_cmd.do_cmd);
              auto undo_cmd = parse_env_val(this_env, prep_cmd.undo_cmd);
              prep_cmds.emplace_back(
                std::move(do_cmd),
                std::move(undo_cmd),
                std::move(prep_cmd.elevated)
              );
            }
          }
          if (app_node.contains("prep-cmd") && app_node["prep-cmd"].is_array()) {
            for (auto &prep_node : app_node["prep-cmd"]) {
              std::string do_cmd = parse_env_val(this_env, prep_node.value("do", ""));
              std::string undo_cmd = parse_env_val(this_env, prep_node.value("undo", ""));
              bool elevated = prep_node.value("elevated", false);
              prep_cmds.emplace_back(
                std::move(do_cmd),
                std::move(undo_cmd),
                std::move(elevated)
              );
            }
          }

          // Build the list of pause/resume commands.
          std::vector<proc::cmd_t> state_cmds;
          bool exclude_global_state_cmds = app_node.value("exclude-global-state-cmd", false);
          if (!exclude_global_state_cmds) {
            state_cmds.reserve(config::sunshine.state_cmds.size());
            for (auto &state_cmd : config::sunshine.state_cmds) {
              auto do_cmd = parse_env_val(this_env, state_cmd.do_cmd);
              auto undo_cmd = parse_env_val(this_env, state_cmd.undo_cmd);
              state_cmds.emplace_back(
                std::move(do_cmd),
                std::move(undo_cmd),
                std::move(state_cmd.elevated)
              );
            }
          }
          if (app_node.contains("state-cmd") && app_node["state-cmd"].is_array()) {
            for (auto &prep_node : app_node["state-cmd"]) {
              std::string do_cmd = parse_env_val(this_env, prep_node.value("do", ""));
              std::string undo_cmd = parse_env_val(this_env, prep_node.value("undo", ""));
              bool elevated = prep_node.value("elevated", false);
              state_cmds.emplace_back(
                std::move(do_cmd),
                std::move(undo_cmd),
                std::move(elevated)
              );
            }
          }

          // Build the list of detached commands.
          std::vector<std::string> detached;
          if (app_node.contains("detached") && app_node["detached"].is_array()) {
            for (auto &detached_val : app_node["detached"]) {
              detached.emplace_back(parse_env_val(this_env, detached_val.get<std::string>()));
            }
          }

          // Process other fields.
          if (app_node.contains("output"))
            ctx.output = parse_env_val(this_env, app_node.value("output", ""));
          std::string name = parse_env_val(this_env, app_node.value("name", ""));
          if (app_node.contains("cmd"))
            ctx.cmd = parse_env_val(this_env, app_node.value("cmd", ""));
          if (app_node.contains("working-dir")) {
            ctx.working_dir = parse_env_val(this_env, app_node.value("working-dir", ""));
    #ifdef _WIN32
            // The working directory, unlike the command itself, should not be quoted.
            boost::erase_all(ctx.working_dir, "\"");
            ctx.working_dir += '\\';
    #endif
          }
          if (app_node.contains("image-path"))
            ctx.image_path = parse_env_val(this_env, app_node.value("image-path", ""));

          ctx.elevated = app_node.value("elevated", false);
          ctx.auto_detach = app_node.value("auto-detach", true);
          ctx.wait_all = app_node.value("wait-all", true);
          ctx.exit_timeout = std::chrono::seconds { app_node.value("exit-timeout", 5) };
          ctx.virtual_display = app_node.value("virtual-display", false);
          ctx.scale_factor = app_node.value("scale-factor", 100);
          ctx.use_app_identity = app_node.value("use-app-identity", false);
          ctx.per_client_app_identity = app_node.value("per-client-app-identity", false);
          ctx.allow_client_commands = app_node.value("allow-client-commands", true);
          ctx.terminate_on_pause = app_node.value("terminate-on-pause", false);
          ctx.gamepad = app_node.value("gamepad", "");

          // Calculate a unique application id.
          auto possible_ids = calculate_app_id(name, ctx.image_path, i++);
          if (ids.count(std::get<0>(possible_ids)) == 0) {
            ctx.id = std::get<0>(possible_ids);
          } else {
            ctx.id = std::get<1>(possible_ids);
          }
          ids.insert(ctx.id);

          ctx.name = std::move(name);
          ctx.prep_cmds = std::move(prep_cmds);
          ctx.state_cmds = std::move(state_cmds);
          ctx.detached = std::move(detached);

          apps.emplace_back(std::move(ctx));
        }

        fail_count = 0;
      } catch (std::exception &e) {
        BOOST_LOG(error) << "Error happened during app loading: "sv << e.what();

        fail_count += 1;

        if (fail_count >= 3) {
          // No hope for recovering
          BOOST_LOG(warning) << "Couldn't parse/migrate apps.json properly! Apps will not be loaded."sv;
          break;
        }

        BOOST_LOG(warning) << "App format is still invalid! Trying to re-migrate the app list..."sv;

        try {
          // Always try migrating from scratch when error happened.
          tree["version"] = 0;
          migrate(tree, file_name);
        } catch (std::exception &e) {
          BOOST_LOG(error) << "Error happened during migration: "sv << e.what();
          break;
        }

        this_env = boost::this_process::environment();
        ids.clear();
        apps.clear();
        i = 0;

        continue;
      }

      break;
    } while (fail_count < 3);
    const bool fallback_desktop = fail_count > 0;
  #endif

    if (fallback_desktop) {
      BOOST_LOG(warning) << "No applications configured, adding fallback Desktop entry.";
      proc::ctx_t ctx {};
      ctx.idx = std::to_string(i);
      ctx.uuid = FALLBACK_DESKTOP_UUID; // Placeholder UUID
      ctx.name = "Desktop (fallback)";
      ctx.image_path = "desktop-alt.png";
      ctx.virtual_display = false;
      ctx.scale_factor = 100;
      ctx.use_app_identity = false;
      ctx.per_client_app_identity = false;
      ctx.allow_client_commands = false;
      ctx.terminate_on_pause = false;

      ctx.elevated = false;
      ctx.auto_detach = true;
      ctx.wait_all = false; // Desktop doesn't have a specific command to wait for
      ctx.exit_timeout = 5s;

      // Calculate unique ID
      auto possible_ids = calculate_app_id(ctx.name, ctx.image_path, i++);
      if (ids.count(std::get<0>(possible_ids)) == 0) {
        // Avoid using index to generate id if possible
        ctx.id = std::get<0>(possible_ids);
      } else {
        // Fallback to include index on collision
        ctx.id = std::get<1>(possible_ids);
      }
      ids.insert(ctx.id);

      apps.emplace_back(std::move(ctx));
    }

    // Virtual Display entry
  #ifdef _WIN32
    if (VDISPLAY::driverStatus() == VDISPLAY::DRIVER_STATUS::OK) {
      proc::ctx_t ctx {};
      ctx.idx = std::to_string(i);
      ctx.uuid = VIRTUAL_DISPLAY_UUID;
      ctx.name = "Virtual Display";
      ctx.image_path = "virtual_desktop.png";
      ctx.virtual_display = true;
      ctx.scale_factor = 100;
      ctx.use_app_identity = false;
      ctx.per_client_app_identity = false;
      ctx.allow_client_commands = false;
      ctx.terminate_on_pause = false;

      ctx.elevated = false;
      ctx.auto_detach = true;
      ctx.wait_all = false;
      ctx.exit_timeout = 5s;

      auto possible_ids = calculate_app_id(ctx.name, ctx.image_path, i++);
      if (ids.count(std::get<0>(possible_ids)) == 0) {
        // Avoid using index to generate id if possible
        ctx.id = std::get<0>(possible_ids);
      }
      else {
        // Fallback to include index on collision
        ctx.id = std::get<1>(possible_ids);
      }
      ids.insert(ctx.id);

      apps.emplace_back(std::move(ctx));
    }
  #endif

    if (config::input.enable_input_only_mode) {
      // Input Only entry
      {
        proc::ctx_t ctx {};
        ctx.idx = std::to_string(i);
        ctx.uuid = REMOTE_INPUT_UUID;
        ctx.name = "Remote Input";
        ctx.image_path = "input_only.png";
        ctx.virtual_display = false;
        ctx.scale_factor = 100;
        ctx.use_app_identity = false;
        ctx.per_client_app_identity = false;
        ctx.allow_client_commands = false;
        ctx.terminate_on_pause = true; // There's no need to keep an active input only session ongoing

        ctx.elevated = false;
        ctx.auto_detach = true;
        ctx.wait_all = true;
        ctx.exit_timeout = 5s;

        auto possible_ids = calculate_app_id(ctx.name, ctx.image_path, i++);
        if (ids.count(std::get<0>(possible_ids)) == 0) {
          // Avoid using index to generate id if possible
          ctx.id = std::get<0>(possible_ids);
        }
        else {
          // Fallback to include index on collision
          ctx.id = std::get<1>(possible_ids);
        }
        ids.insert(ctx.id);

        input_only_app_id_str = ctx.id;
        input_only_app_id = util::from_view(ctx.id);

        apps.emplace_back(std::move(ctx));
      }

      // Terminate entry
      {
        proc::ctx_t ctx {};
        ctx.idx = std::to_string(i);
        ctx.uuid = TERMINATE_APP_UUID;
        ctx.name = "Terminate";
        ctx.image_path = "terminate.png";
        ctx.virtual_display = false;
        ctx.scale_factor = 100;
        ctx.use_app_identity = false;
        ctx.per_client_app_identity = false;
        ctx.allow_client_commands = false;
        ctx.terminate_on_pause = false;

        ctx.elevated = false;
        ctx.auto_detach = true;
        ctx.wait_all = true;
        ctx.exit_timeout = 5s;

        auto possible_ids = calculate_app_id(ctx.name, ctx.image_path, i++);
        if (ids.count(std::get<0>(possible_ids)) == 0) {
          // Avoid using index to generate id if possible
          ctx.id = std::get<0>(possible_ids);
        }
        else {
          // Fallback to include index on collision
          ctx.id = std::get<1>(possible_ids);
        }
        // ids.insert(ctx.id);

        terminate_app_id_str = ctx.id;
        terminate_app_id = util::from_view(ctx.id);

        apps.emplace_back(std::move(ctx));
      }
    }

    return proc::proc_t {
      std::move(this_env),
      std::move(apps)
    };
  }

  void refresh(const std::string &file_name, bool needs_terminate) {
    if (needs_terminate) {
      proc.terminate(false, false);
    }

#ifdef _WIN32
    VDISPLAY::ensureDriver();
#endif

    auto proc_opt = proc::parse(file_name);

    if (proc_opt) {
      proc = std::move(*proc_opt);
    }
  }
}  // namespace proc
