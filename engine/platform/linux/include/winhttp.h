#pragma once

#include <windows.h>

// The blocking WinHTTP calls used for the lobby, the Workshop and downloads, on top of libcurl.

using HINTERNET = void*;
using INTERNET_PORT = WORD;
using INTERNET_SCHEME = int;
inline constexpr INTERNET_SCHEME INTERNET_SCHEME_HTTP = 1;
inline constexpr INTERNET_SCHEME INTERNET_SCHEME_HTTPS = 2;
inline constexpr INTERNET_PORT INTERNET_DEFAULT_HTTPS_PORT = 443;
inline constexpr DWORD ICU_REJECT_USERPWD = 0x4000;

struct URL_COMPONENTS {
    DWORD dwStructSize;
    LPWSTR lpszScheme;
    DWORD dwSchemeLength;
    INTERNET_SCHEME nScheme;
    LPWSTR lpszHostName;
    DWORD dwHostNameLength;
    INTERNET_PORT nPort;
    LPWSTR lpszUserName;
    DWORD dwUserNameLength;
    LPWSTR lpszPassword;
    DWORD dwPasswordLength;
    LPWSTR lpszUrlPath;
    DWORD dwUrlPathLength;
    LPWSTR lpszExtraInfo;
    DWORD dwExtraInfoLength;
};

inline constexpr DWORD WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY = 4;
inline constexpr LPCWSTR WINHTTP_NO_PROXY_NAME = nullptr;
inline constexpr LPCWSTR WINHTTP_NO_PROXY_BYPASS = nullptr;
inline constexpr LPCWSTR WINHTTP_NO_REFERER = nullptr;
inline constexpr LPCWSTR* WINHTTP_DEFAULT_ACCEPT_TYPES = nullptr;
inline constexpr LPCWSTR WINHTTP_NO_ADDITIONAL_HEADERS = nullptr;
inline constexpr LPCWSTR WINHTTP_HEADER_NAME_BY_INDEX = nullptr;
inline constexpr DWORD* WINHTTP_NO_HEADER_INDEX = nullptr;
inline constexpr DWORD WINHTTP_FLAG_SECURE = 0x00800000;

// Redirects and cookies are never on here, so these two only need to be accepted.
inline constexpr DWORD WINHTTP_OPTION_DISABLE_FEATURE = 63;
inline constexpr DWORD WINHTTP_DISABLE_COOKIES = 1;
inline constexpr DWORD WINHTTP_DISABLE_REDIRECTS = 2;
inline constexpr DWORD WINHTTP_OPTION_REDIRECT_POLICY = 88;
inline constexpr DWORD WINHTTP_OPTION_REDIRECT_POLICY_NEVER = 0;
inline constexpr DWORD WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL = 133;
inline constexpr DWORD WINHTTP_PROTOCOL_FLAG_HTTP2 = 1;

inline constexpr DWORD WINHTTP_QUERY_CONTENT_LENGTH = 5;
inline constexpr DWORD WINHTTP_QUERY_STATUS_CODE = 19;
inline constexpr DWORD WINHTTP_QUERY_RETRY_AFTER = 36;
inline constexpr DWORD WINHTTP_QUERY_CONTENT_RANGE = 53;
inline constexpr DWORD WINHTTP_QUERY_FLAG_NUMBER = 0x20000000;

inline constexpr DWORD ERROR_INSUFFICIENT_BUFFER = 122;
inline constexpr DWORD WINHTTP_ERROR_BASE = 12000;
inline constexpr DWORD ERROR_WINHTTP_TIMEOUT = 12002;
inline constexpr DWORD ERROR_WINHTTP_NAME_NOT_RESOLVED = 12007;
inline constexpr DWORD ERROR_WINHTTP_CANNOT_CONNECT = 12029;
inline constexpr DWORD ERROR_WINHTTP_CONNECTION_ERROR = 12030;
inline constexpr DWORD ERROR_WINHTTP_HEADER_NOT_FOUND = 12150;
inline constexpr DWORD ERROR_WINHTTP_INVALID_SERVER_RESPONSE = 12152;
inline constexpr DWORD ERROR_WINHTTP_SECURE_FAILURE = 12175;
inline constexpr DWORD WINHTTP_ERROR_LAST = 12192;

BOOL WinHttpCrackUrl(LPCWSTR url, DWORD length, DWORD flags, URL_COMPONENTS* parts);
HINTERNET WinHttpOpen(LPCWSTR agent, DWORD access, LPCWSTR proxy, LPCWSTR bypass, DWORD flags);
BOOL WinHttpSetTimeouts(HINTERNET handle, int resolve, int connect, int send, int receive);
HINTERNET WinHttpConnect(HINTERNET session, LPCWSTR host, INTERNET_PORT port, DWORD reserved);
HINTERNET WinHttpOpenRequest(HINTERNET connection, LPCWSTR method, LPCWSTR path, LPCWSTR version,
                             LPCWSTR referrer, LPCWSTR* types, DWORD flags);
BOOL WinHttpSetOption(HINTERNET handle, DWORD option, void* value, DWORD size);
BOOL WinHttpSendRequest(HINTERNET request, LPCWSTR headers, DWORD headers_length, void* body,
                        DWORD body_length, DWORD total_length, DWORD_PTR context);
BOOL WinHttpReceiveResponse(HINTERNET request, void* reserved);
BOOL WinHttpQueryHeaders(HINTERNET request, DWORD level, LPCWSTR name, void* out, DWORD* size, DWORD* index);
BOOL WinHttpReadData(HINTERNET request, void* out, DWORD size, DWORD* read);
BOOL WinHttpCloseHandle(HINTERNET handle);
