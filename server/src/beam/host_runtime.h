/**
 * @file src/beam/host_runtime.h
 * @brief Native operations used by the Rust server supervisor.
 */
#pragma once

struct beam_host_operations {
  void *(*create)() noexcept;
  void (*destroy)(void *context) noexcept;
  bool (*configure)(void *context, int argc, char **argv, int *exit_code) noexcept;
  void (*prepare_platform)(void *context) noexcept;
  bool (*prepare_protocol)() noexcept;
  bool (*stopping)(void *context) noexcept;
  void (*request_shutdown)(void *context) noexcept;
  void (*wait_for_shutdown)(void *context) noexcept;
  void (*finish)(void *context) noexcept;
  int (*exit_code)() noexcept;

  unsigned (*registration_flags)() noexcept;  // bit 0 discovery, bit 1 UPnP
  void *(*publish)() noexcept;
  void *(*map_ports)() noexcept;
  void (*release_registration)(void *) noexcept;
  bool (*control)() noexcept;
  bool (*web)() noexcept;
  bool (*rtsp)() noexcept;
  void (*stop_rtsp)() noexcept;
};

extern "C" const beam_host_operations *beam_native_host_operations() noexcept;
