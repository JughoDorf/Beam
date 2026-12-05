#pragma once

#ifdef BEAM_RUST_HOST
  #include <mutex>
  #include <nlohmann/json_fwd.hpp>

namespace beam::auto_config {
  std::mutex &config_mutex();
  void mark_first_install();
  void start();
  nlohmann::json details();
  nlohmann::json prepare();
  bool ready_to_restart();
}
#endif
