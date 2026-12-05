#include "utils.h"

#include <unordered_map>

#include <SetupApi.h>

#include "src/utility.h"
#include "src/logging.h"

std::wstring acpToUtf16(const std::string& origStr) {
	auto acp = GetACP();

	int utf16Len = MultiByteToWideChar(acp, 0, origStr.c_str(), origStr.size(), NULL, 0);
	if (utf16Len == 0) {
		return L"";
	}

	std::wstring utf16Str(utf16Len, L'\0');
	MultiByteToWideChar(acp, 0, origStr.c_str(), origStr.size(), &utf16Str[0], utf16Len);

	return utf16Str;
}

std::string utf16ToAcp(const std::wstring& utf16Str) {
	auto acp = GetACP();

	int codepageLen = WideCharToMultiByte(acp, 0, utf16Str.c_str(), utf16Str.size(), NULL, 0, NULL, NULL);
	if (codepageLen == 0) {
		return "";
	}

	std::string codepageStr(codepageLen, '\0');
	WideCharToMultiByte(acp, 0, utf16Str.c_str(), utf16Str.size(), &codepageStr[0], codepageLen, NULL, NULL);

	return codepageStr;
}

std::string utf8ToAcp(const std::string& utf8Str) {
	if (GetACP() == CP_UTF8) {
		return std::string(utf8Str);
	}

	int utf16Len = MultiByteToWideChar(CP_UTF8, 0, utf8Str.c_str(), utf8Str.size(), NULL, 0);
	if (utf16Len == 0) {
		return std::string(utf8Str);
	}

	std::wstring utf16Str(utf16Len, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8Str.c_str(), utf8Str.size(), &utf16Str[0], utf16Len);

	return utf16ToAcp(utf16Str);
}

std::string acpToUtf8(const std::string& origStr) {
	if (GetACP() == CP_UTF8) {
		return std::string(origStr);
	}

	auto utf16Str = acpToUtf16(origStr);

	int utf8Len = WideCharToMultiByte(CP_UTF8, 0, utf16Str.c_str(), utf16Str.size(), NULL, 0, NULL, NULL);
	if (utf8Len == 0) {
		return std::string(origStr);
	}

	std::string utf8Str(utf8Len, '\0');
	WideCharToMultiByte(CP_UTF8, 0, utf16Str.c_str(), utf16Str.size(), &utf8Str[0], utf8Len, NULL, NULL);

	return utf8Str;
}

std::string currentCodePageToCharset() {
    // Map of Windows code pages to their corresponding charset strings
    static const std::unordered_map<int, std::string> codePageCharsetMap = {
        {65001, "UTF-8"},
        {1200, "UTF-16LE"},
        {1201, "UTF-16BE"},
        {1250, "windows-1250"},
        {1251, "windows-1251"},
        {1252, "windows-1252"},
        {1253, "windows-1253"},
        {1254, "windows-1254"},
        {1255, "windows-1255"},
        {1256, "windows-1256"},
        {1257, "windows-1257"},
        {1258, "windows-1258"},
        {936,  "GBK"},       // Simplified Chinese
        {949,  "EUC-KR"},    // Korean
        {950,  "Big5"},      // Traditional Chinese
        {932,  "Shift_JIS"}  // Japanese
    };

    static std::string charsetStr;

    if (charsetStr.empty()) {
        // Get the active Windows code page
        int codePage = GetACP();
        // Find the charset in the map
        auto it = codePageCharsetMap.find(codePage);
        if (it != codePageCharsetMap.end()) {
            charsetStr = it->second;
        } else {
            // Fallback charset if code page is not found in the map
            charsetStr = "ISO-8859-1";
        }
    }

    return charsetStr;
}


// Modified from https://github.com/FrogTheFrog/Sunshine/blob/b6f8573d35eff7c55da6965dfa317dc9722bd4ef/src/platform/windows/display_device/windows_utils.cpp

std::string
get_error_string(LONG error_code) {
	std::stringstream error;
	error << "[code: ";
	switch (error_code) {
		case ERROR_INVALID_PARAMETER:
			error << "ERROR_INVALID_PARAMETER";
			break;
		case ERROR_NOT_SUPPORTED:
			error << "ERROR_NOT_SUPPORTED";
			break;
		case ERROR_ACCESS_DENIED:
			error << "ERROR_ACCESS_DENIED";
			break;
		case ERROR_INSUFFICIENT_BUFFER:
			error << "ERROR_INSUFFICIENT_BUFFER";
			break;
		case ERROR_GEN_FAILURE:
			error << "ERROR_GEN_FAILURE";
			break;
		case ERROR_SUCCESS:
			error << "ERROR_SUCCESS";
			break;
		default:
			error << error_code;
			break;
	}
	error << ", message: " << std::system_category().message(static_cast<int>(error_code)) << "]";
	return error.str();
}

bool
is_user_session_locked() {
	LPWSTR buffer { nullptr };
	const auto cleanup_guard {
		util::fail_guard([&buffer]() {
			if (buffer) {
				WTSFreeMemory(buffer);
			}
		})
	};

	DWORD buffer_size_in_bytes { 0 };
	if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTSGetActiveConsoleSessionId(), WTSSessionInfoEx, &buffer, &buffer_size_in_bytes)) {
		if (buffer_size_in_bytes > 0) {
			const auto wts_info { reinterpret_cast<const WTSINFOEXW *>(buffer) };
			if (wts_info && wts_info->Level == 1) {
				const bool is_locked { wts_info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK };
				BOOST_LOG(debug) << "is_user_session_locked: " << is_locked;
				return is_locked;
			}
		}

		BOOST_LOG(warning) << "Failed to get session info in is_user_session_locked.";
	}
	else {
		BOOST_LOG(error) << get_error_string(GetLastError()) << " failed while calling WTSQuerySessionInformationW!";
	}

	return false;
}
