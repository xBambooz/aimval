#pragma once

#include <windows.h>

struct DATA_BLOB {
    DWORD cbData;
    BYTE* pbData;
};
inline constexpr DWORD CRYPTPROTECT_UI_FORBIDDEN = 1;
inline constexpr DWORD CRYPT_STRING_BASE64 = 1;
inline constexpr DWORD CRYPT_STRING_STRICT = 0x20000000;
inline constexpr DWORD CRYPT_STRING_NOCRLF = 0x40000000;

// AES-256-GCM with a key kept in the desktop keyring. Both fail when there is no keyring.
BOOL CryptProtectData(DATA_BLOB* in, LPCWSTR description, DATA_BLOB* entropy, void* reserved, void* prompt,
                      DWORD flags, DATA_BLOB* out);
BOOL CryptUnprotectData(DATA_BLOB* in, LPWSTR* description, DATA_BLOB* entropy, void* reserved, void* prompt,
                        DWORD flags, DATA_BLOB* out);
// Base64 only.
BOOL CryptBinaryToStringA(const BYTE* data, DWORD size, DWORD flags, LPSTR out, DWORD* out_size);
BOOL CryptStringToBinaryA(LPCSTR text, DWORD size, DWORD flags, BYTE* out, DWORD* out_size, DWORD* skipped,
                          DWORD* used_flags);
