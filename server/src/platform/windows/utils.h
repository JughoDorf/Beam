#pragma once

#include <string>
#include <vector>

#include <windows.h>
#include <wtsapi32.h>

std::wstring acpToUtf16(const std::string& origStr);
std::string utf16ToAcp(const std::wstring& utf16Str);
std::string utf8ToAcp(const std::string& utf8Str);
std::string acpToUtf8(const std::string& currentStr);
std::string currentCodePageToCharset();

std::string get_error_string(LONG error_code);

bool is_user_session_locked();
