#pragma once
#include "src/config.h"

namespace beam::screens {
  inline config::video_t session_config(const config::video_t &configured, bool virtual_display) {
    auto result = configured;
    if (virtual_display) {
      using dd = config::video_t::dd_t;
      result.dd.configuration_option = configured.virtual_display_only ? dd::config_option_e::ensure_only_display :
        configured.virtual_display_primary ? dd::config_option_e::ensure_primary : dd::config_option_e::ensure_active;
      // The virtual driver has already created the exact requested mode.
      result.dd.resolution_option = dd::resolution_option_e::disabled;
      result.dd.refresh_rate_option = dd::refresh_rate_option_e::disabled;
    }
    return result;
  }
}
