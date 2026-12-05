#pragma once

#include <chrono>
#include <memory>
#include <utility>
#include <display_device/settings_manager_interface.h>

#ifdef BEAM_RUST_HOST
  #include <cstdint>
  #include <exception>
  #include <optional>
  #include <type_traits>
#else
  #include <display_device/retry_scheduler.h>
#endif

namespace beam::display_retry {
  using Settings = display_device::SettingsManagerInterface;

#ifdef BEAM_RUST_HOST
  struct Scheduler;
  extern "C" Scheduler *beam_display_retry_create();
  extern "C" void beam_display_retry_destroy(Scheduler *);
  extern "C" bool beam_display_retry_schedule(const Scheduler *, void *, bool (*)(void *) noexcept,
    void (*)(void *) noexcept, std::uint32_t delay_ms, std::uint32_t interval_ms);
  extern "C" void beam_display_retry_execute(const Scheduler *, bool cancel, void *, void (*)(void *) noexcept);
#endif

  class Runtime {
  public:
    explicit Runtime(std::unique_ptr<Settings> settings): settings(std::move(settings)) {}

    template <class Action>
    auto execute(Action action, bool cancel = false) {
#ifdef BEAM_RUST_HOST
      struct Context {
        Settings &settings;
        Action &action;
        std::optional<std::invoke_result_t<Action, Settings &>> result;
        std::exception_ptr error;
      } context {*settings, action, {}, {}};
      beam_display_retry_execute(scheduler.get(), cancel, &context, [](void *ptr) noexcept {
        auto &ctx = *static_cast<Context *>(ptr);
        try {
          ctx.result.emplace(ctx.action(ctx.settings));
        } catch (...) {
          ctx.error = std::current_exception();
        }
      });
      if (context.error) std::rethrow_exception(context.error);
      return std::move(*context.result);
#else
      return settings.execute([&](auto &iface, auto &stop) {
        if (cancel) stop.requestStop();
        return action(iface);
      });
#endif
    }

    template <class Action>
    bool schedule(Action action, std::chrono::milliseconds delay, std::chrono::milliseconds interval) {
#ifdef BEAM_RUST_HOST
      struct Job {
        Settings &settings;
        Action action;
      };
      auto *job = new Job {*settings, std::move(action)};
      return beam_display_retry_schedule(scheduler.get(), job,
        [](void *ptr) noexcept {
          auto &job = *static_cast<Job *>(ptr);
          try {
            return job.action(job.settings);
          } catch (...) {
            return false;
          }
        },
        [](void *ptr) noexcept { delete static_cast<Job *>(ptr); },
        static_cast<std::uint32_t>(delay.count()), static_cast<std::uint32_t>(interval.count()));
#else
      using display_device::SchedulerOptions;
      SchedulerOptions options {.m_sleep_durations = {interval}};
      if (delay.count() > 0) {
        options.m_sleep_durations.insert(options.m_sleep_durations.begin(), delay);
        options.m_execution = SchedulerOptions::Execution::ScheduledOnly;
      }
      settings.schedule([action = std::move(action)](auto &iface, auto &stop) mutable {
        if (!action(iface)) stop.requestStop();
      }, options);
      return true;
#endif
    }

    void cancel() {
#ifdef BEAM_RUST_HOST
      beam_display_retry_execute(scheduler.get(), true, nullptr, [](void *) noexcept {});
#else
      settings.stop();
#endif
    }

  private:
#ifdef BEAM_RUST_HOST
    std::unique_ptr<Settings> settings;
    std::unique_ptr<Scheduler, decltype(&beam_display_retry_destroy)> scheduler {
      beam_display_retry_create(), beam_display_retry_destroy
    };
#else
    display_device::RetryScheduler<Settings> settings;
#endif
  };
}
