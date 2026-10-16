/**
 * @file src/beam/access.h
 * @brief Effective Beam session permissions, independent of account permissions.
 */
#pragma once

#include "src/crypto.h"

namespace beam::access {
  constexpr crypto::PERM desktop_inputs = crypto::PERM::_all_inputs & ~crypto::PERM::input_controller;

  /** Independent account grants; a controller never grants keyboard, mouse or clipboard. */
  constexpr crypto::PERM account_permissions(bool enabled, bool desktop, bool gamepad) {
    using crypto::PERM;
    if (!enabled) return PERM::_no;
    auto result = PERM::list | PERM::view | PERM::launch;
    if (desktop) result = result | desktop_inputs | PERM::clipboard_set | PERM::clipboard_read;
    if (gamepad) result = result | PERM::input_controller;
    return result;
  }
  /**
   * @brief Apply the client's view-only restriction to an account's rights.
   * @param account Rights granted by the server administrator.
   * @param view_only Whether the client selected view only.
   * @return View mode blocks desktop input; the server's independent gamepad grant remains.
   *         A preview can additionally disable its gamepad without ever granting a right.
   */
  constexpr crypto::PERM effective_permissions(crypto::PERM account, bool view_only, bool block_gamepad = false) {
    const auto effective = view_only ? account & ~(desktop_inputs | crypto::PERM::clipboard_set | crypto::PERM::clipboard_read) : account;
    return block_gamepad ? effective & ~crypto::PERM::input_controller : effective;
  }
}  // namespace beam::access
