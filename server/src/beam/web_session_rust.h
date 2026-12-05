#pragma once

#include <cstddef>

extern "C" {
  // The caller supplies 64 writable bytes for the cookie value.
  bool beam_web_session_issue(const char *salt, size_t salt_len, char *token);
  bool beam_web_session_matches(const char *cookie, size_t cookie_len, const char *salt, size_t salt_len);
  void beam_web_session_clear();
  bool beam_web_password_matches(
    const char *password, size_t password_len, const char *salt, size_t salt_len,
    const char *expected, size_t expected_len
  );
}
