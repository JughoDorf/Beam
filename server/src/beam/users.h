/**
 * @file src/beam/users.h
 * @brief Beam user accounts: password-derived login keys and access rights.
 *
 * The server never stores passwords. For each user it keeps a random salt and
 * key = PBKDF2-HMAC-SHA256(password, salt, iterations). The Beam client derives
 * the same key from the password and proves it through the GameStream pairing
 * handshake, where the key replaces the old four-digit PIN.
 */
#pragma once

// standard includes
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace beam::users {
  /**
   * @brief PBKDF2 iteration count for new passwords.
   */
  constexpr int DEFAULT_ITERATIONS = 200000;

  /**
   * @brief Minimum password length accepted by the server.
   */
  constexpr std::size_t MIN_PASSWORD_LENGTH = 4;

  /**
   * @brief One Beam account.
   */
  struct user_t {
    std::string name;  ///< Login name, compared exactly.
    std::string salt;  ///< Hex-encoded random salt for PBKDF2.
    int iterations = DEFAULT_ITERATIONS;  ///< PBKDF2 iteration count.
    std::string key;  ///< Lowercase hex PBKDF2 result, used in place of the pairing PIN.
    bool control = true;  ///< Keyboard/mouse, touch/pen, clipboard and virtual display access.
    bool gamepad = true;  ///< Independent permission for controller input, including viewer accounts.
    bool drawing = false; ///< Experimental desktop annotations; independent of all input permissions.
    int drawing_seconds = 5; ///< Lifetime of this user's shared annotations, 1..60 seconds.
    std::vector<std::string> displays;  ///< Allowed display device IDs; empty means all displays.
    bool enabled = true;  ///< Disabled users cannot log in or stream.
    bool silent = false;  ///< Silent mode: no session notifications on the server for this user.
  };

  /**
   * @brief Load accounts from `beam_users.json` next to the other state files.
   */
  void load();

  /**
   * @brief Find an account by name.
   *
   * @param name Login name.
   * @return A copy of the account, or nothing when it does not exist.
   */
  std::optional<user_t> find(std::string_view name);

  /**
   * @brief List all accounts.
   *
   * @return Copies of all accounts in storage order.
   */
  std::vector<user_t> list();

  /**
   * @brief Create or update an account and persist the result.
   *
   * @param user Name and rights to store. Salt, key and iterations are ignored.
   * @param old_name Existing name when updating (may differ for a rename), empty to create.
   * @param password New password, or empty to keep the current one when updating.
   * @return Empty string on success, otherwise a user-facing error message.
   */
  std::string save(const user_t &user, std::string_view old_name, std::string_view password);

  /**
   * @brief Delete an account and persist the result.
   *
   * @param name Login name.
   * @return `true` when the account existed.
   */
  bool remove(std::string_view name);

  /**
   * @brief Derive the login key from a password.
   *
   * @param password Password as UTF-8.
   * @param salt_hex Hex-encoded salt.
   * @param iterations PBKDF2 iteration count.
   * @return Lowercase hex of the 32-byte key, or empty on failure.
   */
  std::string derive_key(std::string_view password, std::string_view salt_hex, int iterations);

  /**
   * @brief Salt reported for a name that has no account, stable per name.
   *
   * Unknown names get a believable salt so a login attempt looks the same as a
   * wrong password and does not reveal which names exist.
   *
   * @param name Login name.
   * @return Hex-encoded 16-byte salt.
   */
  std::string decoy_salt(std::string_view name);

  /**
   * @brief Check the login throttle before starting a login attempt.
   *
   * @param name Login name.
   * @param address Client network address.
   * @return `true` when another attempt is allowed now.
   */
  bool attempt_allowed(std::string_view name, std::string_view address);

  /**
   * @brief Record a login attempt that has not succeeded yet.
   *
   * @param name Login name.
   * @param address Client network address.
   */
  void attempt_started(std::string_view name, std::string_view address);

  /**
   * @brief Clear the throttle after a successful login.
   *
   * @param name Login name.
   * @param address Client network address.
   */
  void attempt_succeeded(std::string_view name, std::string_view address);

  /**
   * @brief Check whether a user may view a display.
   *
   * @param user Account to check.
   * @param device_id Display device ID from display enumeration.
   * @return `true` when the display is allowed.
   */
  bool display_allowed(const user_t &user, std::string_view device_id);

  /**
   * @brief Default notifications for devices without a Beam user.
   * @details Assigned accounts use their own silent setting for all events.
   */
  struct notifications_t {
    bool beam = true;  ///< Notifications for Beam password clients.
    bool moonlight = true;  ///< Notifications for PIN clients.
    bool connected = true;
    bool disconnected = true;

    constexpr bool allows_client(bool pin_client, bool silent, bool assigned_user) const {
      return !silent && (assigned_user || (pin_client ? moonlight : beam));
    }

    // A first PIN request has no account yet. Keep it in the web panel until
    // assignment, rather than notifying for an account that may be silent.
    constexpr bool allows_pin_request(bool known_device, bool silent, bool assigned_user) const {
      return known_device && allows_client(true, silent, assigned_user);
    }

    constexpr bool allows(bool disconnect, bool pin_client, bool silent, bool assigned_user, bool auxiliary = false) const {
      return !auxiliary && allows_client(pin_client, silent, assigned_user) && (assigned_user || (disconnect ? disconnected : connected));
    }
  };

  /**
   * @brief Current notification settings.
   *
   * @return Settings; all on by default.
   */
  notifications_t notifications();

  /**
   * @brief Change the notification settings and persist them.
   *
   * @param settings New settings.
   */
  void set_notifications(const notifications_t &settings);

  /** @brief Whether stock Moonlight clients may pair and connect; enabled by default. */
  bool moonlight_enabled();

  /** @brief Persist the Moonlight switch. Returns false if saving failed. */
  bool set_moonlight_enabled(bool enabled);

}  // namespace beam::users
