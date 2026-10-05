/**
 * @file src/beam/internet.h
 * @brief Direct Internet connection metadata; never changes streaming parameters.
 */
#pragma once
#include <array>
#include <string>
#include <charconv>

namespace beam::internet {
  struct port_t { const char *protocol; int port; const char *purpose; };

  inline std::array<port_t, 6> ports(int base) {
    return {{{"TCP", base - 5, "Авторизация"}, {"TCP", base, "Подключение"},
             {"TCP", base + 21, "Запуск сеанса"}, {"UDP", base + 9, "Видео"},
             {"UDP", base + 10, "Управление"}, {"UDP", base + 11, "Звук"}}};
  }

  // This classifies the address reported by the router, not end-to-end reachability.
  inline std::string ipv4_scope(const std::string &text) {
    if (text.empty()) return "unknown";
    std::array<unsigned, 4> b {};
    std::size_t start = 0;
    for (int i = 0; i < 4; ++i) {
      const auto end = text.find('.', start);
      if ((i == 3) != (end == std::string::npos)) return "invalid";
      const auto length = (end == std::string::npos ? text.size() : end) - start;
      if (length == 0 || length > 3 || (length > 1 && text[start] == '0')) return "invalid";
      const auto last = text.data() + start + length;
      const auto parsed = std::from_chars(text.data() + start, last, b[i]);
      if (parsed.ec != std::errc() || parsed.ptr != last || b[i] > 255) return "invalid";
      start += length + 1;
    }
    if (b[0] == 100 && b[1] >= 64 && b[1] <= 127) return "shared";
    if (b[0] == 10 || (b[0] == 172 && b[1] >= 16 && b[1] <= 31) ||
        (b[0] == 192 && b[1] == 168)) return "private";
    if (b[0] == 0 || b[0] == 127 || b[0] >= 224 ||
        (b[0] == 169 && b[1] == 254) ||
        (b[0] == 192 && b[1] == 0 && (b[2] == 0 || b[2] == 2)) ||
        (b[0] == 198 && (b[1] == 18 || b[1] == 19)) ||
        (b[0] == 198 && b[1] == 51 && b[2] == 100) ||
        (b[0] == 203 && b[1] == 0 && b[2] == 113)) return "reserved";
    return "public";
  }
}
