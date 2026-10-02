/**
 * @file src/beam/access.h
 * @brief Effective Beam session permissions, independent of account permissions.
 */
#pragma once

#include "src/crypto.h"

namespace beam::access {
  /**
   * @brief Apply the client's view-only restriction to an account's rights.
   * @param account Rights granted by the server administrator.
   * @param view_only Whether the client selected view only.
   * @return Rights for this stream; view only cannot grant input or clipboard access.
   */
  constexpr crypto::PERM effective_permissions(crypto::PERM account, bool view_only) {
    return view_only ? account & ~(crypto::PERM::_all_inputs | crypto::PERM::clipboard_set | crypto::PERM::clipboard_read) : account;
  }
}  // namespace beam::access
