#pragma once

#ifdef BEAM_RUST_HOST
extern "C" const char *beam_host_version();
#endif

namespace beam {
  inline const char *product_version() {
#ifdef BEAM_RUST_HOST
    return beam_host_version();
#else
    return PROJECT_VERSION;
#endif
  }
}
