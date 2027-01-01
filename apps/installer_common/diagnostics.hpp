#pragma once

#include <string>
#include <string_view>
#include <windef.h>

namespace av::installer {
struct Options;
std::wstring redact_diagnostics(std::wstring text, std::wstring_view user);
std::wstring launcher_diagnostics(const Options& options, std::wstring_view step, std::wstring_view error);
bool copy_diagnostics(HWND owner, const Options& options, std::wstring_view step, std::wstring_view error);
}
