#pragma once

#include <filesystem>
#include <display_device/logging.h>
#include <display_device/settings_persistence_interface.h>

#include "server_info_rust.h"

namespace beam::display_state {
  using server_info::Text;
  using CopyData = bool (*)(void *, const std::uint8_t *, std::size_t) noexcept;
  extern "C" bool beam_display_state_store(Text, Text);
  extern "C" bool beam_display_state_load(Text, void *, CopyData);
  extern "C" bool beam_display_state_clear(Text);

  class File final: public ::display_device::SettingsPersistenceInterface {
  public:
    explicit File(const std::filesystem::path &path): path_(path.u8string()) {}

    bool store(const std::vector<std::uint8_t> &data) override {
      const auto bytes = data.empty() ? "" : reinterpret_cast<const char *>(data.data());
      if (beam_display_state_store(path(), {bytes, data.size()})) return true;
      DD_LOG(error) << "Beam: could not save display recovery state";
      return false;
    }

    std::optional<std::vector<std::uint8_t>> load() const override {
      std::vector<std::uint8_t> data;
      if (beam_display_state_load(path(), &data, [](void *output, const std::uint8_t *bytes, std::size_t size) noexcept {
            try {
              static_cast<std::vector<std::uint8_t> *>(output)->assign(bytes, bytes + size);
              return true;
            } catch (...) {
              return false;
            }
          })) return data;
      DD_LOG(error) << "Beam: could not load display recovery state";
      return std::nullopt;
    }

    bool clear() override {
      if (beam_display_state_clear(path())) return true;
      DD_LOG(error) << "Beam: could not remove display recovery state";
      return false;
    }

  private:
    Text path() const noexcept {
      return {reinterpret_cast<const char *>(path_.data()), path_.size()};
    }

    const std::u8string path_;
  };
}
