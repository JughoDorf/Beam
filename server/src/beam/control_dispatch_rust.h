#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {
  struct beam_control_decoder;

  enum class beam_control_action : std::uint8_t {
    ping, start, request_idr, invalidate, loss_stats, input, legacy_input, legacy_envelope,
    server_command, clipboard, file_nonce, unknown, malformed, mode_mismatch,
    authentication_failed, nested_envelope,
  };

  struct beam_control_report {
    beam_control_action action;
    std::uint16_t wire_type;
    std::int64_t arguments[3];
    const std::uint8_t *data;
    std::size_t length;
  };

  using beam_control_emit = void (*)(void *, const beam_control_report *) noexcept;
  beam_control_decoder *beam_control_dispatch_create();
  void beam_control_dispatch_free(beam_control_decoder *);
  void beam_control_dispatch_packet(beam_control_decoder *, const void *, bool, const std::uint8_t *, std::size_t,
    void *, beam_control_emit);
  void beam_control_dispatch_legacy_inner(const std::uint8_t *, std::size_t, void *, beam_control_emit);
  bool beam_control_input_complete(const std::uint8_t *, std::size_t);
}
