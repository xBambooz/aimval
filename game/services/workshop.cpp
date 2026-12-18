#include "workshop.hpp"
#include "av/sim/scene_doc.hpp"

#include <windows.h>
#include <winhttp.h>
#include <format>
#include <memory>
#include <limits>
#include <stdexcept>

namespace av::workshop {
namespace {
struct Close { void operator()(void* h) const { if (h) WinHttpCloseHandle(h); } };
using Handle = std::unique_ptr<void, Close>;

bool valid_filter(std::string_view value, int limit)
{
    if (value.empty()) return true;
    if (value.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) return false;
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    return length > 0 && length <= limit;
}

std::wstring encode(std::string_view value)
{
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    std::wstring result;
    for (unsigned char c : value) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') result += wchar_t(c);
        else { result += L'%'; result += hex[c >> 4]; result += hex[c & 15]; }
    }
    return result;
}

nlohmann::json get(const std::wstring& path)
{
    Handle session(WinHttpOpen(L"AimVal", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 5000, 5000, 5000, 30000))
        throw std::runtime_error("Could not initialize Workshop connection");
    Handle connection(WinHttpConnect(session.get(), L"bambooz.dev", INTERNET_DEFAULT_HTTPS_PORT, 0));
    Handle request(connection ? WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr);
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr))
        throw std::runtime_error(std::format("Workshop connection failed (WinHTTP {})", GetLastError()));
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        throw std::runtime_error("Invalid Workshop response");
    std::string body;
    char buffer[8192];
    for (;;) {
        DWORD count = 0;
        if (!WinHttpReadData(request.get(), buffer, sizeof(buffer), &count))
            throw std::runtime_error("Could not read Workshop response");
        if (!count) break;
        if (body.size() + count > 8 * 1024 * 1024) throw std::runtime_error("Workshop response is too large");
        body.append(buffer, count);
    }
    auto json = nlohmann::json::parse(body, nullptr, false);
    if (status >= 300) {
        if (json.is_object() && json.contains("error") && json["error"].is_string())
            throw std::runtime_error(json["error"].get<std::string>());
        throw std::runtime_error(std::format("Workshop request failed ({})", status));
    }
    if (!json.is_object()) throw std::runtime_error("Invalid Workshop JSON response");
    return json;
}
}

std::wstring catalog_path(std::string_view search, std::string_view map, int page, bool popular)
{
    if (page < 1 || !valid_filter(search, 128) || !valid_filter(map, 32))
        throw std::invalid_argument("Invalid Workshop search");
    return L"/aimval/workshop/v1/workshop?page=" + std::to_wstring(page) + L"&q=" + encode(search) +
        L"&map=" + encode(map) + L"&sort=" + (popular ? L"popular" : L"newest");
}

std::wstring download_path(std::string_view code)
{
    if (code.size() != 16 || code.find_first_not_of("0123456789abcdefABCDEF") != code.npos)
        throw std::invalid_argument("Invalid Workshop share code");
    return L"/aimval/workshop/v1/scenes/" + std::wstring(code.begin(), code.end()) + L"?format=drill";
}

nlohmann::json catalog(std::string_view search, std::string_view map, int page, bool popular)
{ return get(catalog_path(search, map, page, popular)); }

std::string catalog_map_id(const nlohmann::json& item)
{ return item.contains("mapId") && item.at("mapId").is_null() ? std::string{} : item.value("mapId", std::string{}); }

nlohmann::json download(std::string_view code) { return get(download_path(code)); }
void save_drill(std::string_view code, const std::filesystem::path& folder, const nlohmann::json& contents)
{
    (void)download_path(code);
    (void)av::sim::parse_drill(contents, "workshop.json");
    const auto bytes = contents.dump(2);
    std::string normalized(code);
    for (auto& c : normalized) if (c >= 'A' && c <= 'F') c += 'a' - 'A';
    std::filesystem::create_directories(folder);
    const auto path = folder / ("workshop-" + normalized + ".json");
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("Could not create drill file (it may already exist)");
    DWORD written = 0;
    const bool ok = bytes.size() <= (std::numeric_limits<DWORD>::max)() &&
        WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size();
    const bool closed = CloseHandle(file);
    if (!ok || !closed) {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        throw std::runtime_error("Could not write drill file");
    }
}
}
