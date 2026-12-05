#pragma once

#include <cstddef>
#include <memory>
#include <vector>

#include "src/crypto.h"

namespace beam::paired_certificates {
  struct Index;
  extern "C" Index *beam_paired_certificates_new();
  extern "C" void beam_paired_certificates_free(Index *);
  extern "C" bool beam_paired_certificates_insert(Index *, const char *, std::size_t, std::size_t);
  extern "C" std::size_t beam_paired_certificates_find(const Index *, const unsigned char *, std::size_t);

  // The pairing mutex guards publication and lookup of this snapshot.
  class Registry {
  public:
    void add(const crypto::p_named_cert_t &device) {
      const auto slot = devices.size();
      devices.emplace_back(device);
      if (!beam_paired_certificates_insert(index.get(), device->cert.data(), device->cert.size(), slot)) {
        devices.pop_back();
      }
    }

    crypto::p_named_cert_t find(const unsigned char *leaf, std::size_t size) const {
      const auto slot = beam_paired_certificates_find(index.get(), leaf, size);
      return slot < devices.size() ? devices[slot] : nullptr;
    }

  private:
    std::unique_ptr<Index, decltype(&beam_paired_certificates_free)> index {
      beam_paired_certificates_new(), beam_paired_certificates_free
    };
    std::vector<crypto::p_named_cert_t> devices;
  };
}
