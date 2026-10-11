/**
 * @file src/beam/shared_network.h
 * @brief The EasyTier network that anyone with the Beam ID may join.
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace beam::shared_network {
  /// IPv4 network of the running Beam ID network (/24, host byte order); 0 when none runs.
  inline std::atomic<std::uint32_t> subnet {0};

  /**
   * @brief Records the /24 network of a running Beam ID network, or clears it.
   * @param network Network address such as 10.200.122.0 in host byte order; 0 clears.
   */
  inline void set(std::uint32_t network) {
    subnet.store(network & 0xFFFFFF00u);
  }

  /**
   * @brief Whether an IPv4 peer belongs to the running Beam ID network.
   *
   * Such peers count as private addresses, but the EasyTier key is derived from the
   * public ID, so their streams are encrypted like internet connections.
   */
  inline bool contains(std::uint32_t address) {
    const auto network = subnet.load();
    return network != 0 && (address & 0xFFFFFF00u) == network;
  }
}  // namespace beam::shared_network
