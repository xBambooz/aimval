#pragma once

#include <windows.h>
#include <shellapi.h>

// Only reached when APPDATA is missing, and _wgetenv() answers that from HOME.
inline constexpr int FOLDERID_RoamingAppData = 0;
inline HRESULT SHGetKnownFolderPath(int, DWORD, HANDLE, PWSTR*) { return E_FAIL; }
inline void CoTaskMemFree(void*) {}
