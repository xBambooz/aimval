#include <commdlg.h>
#include <shellapi.h>

#include "drop_files.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cwchar>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

DWORD dialog_error;
std::vector<fs::path> dropped;
bool accepts_drops;

struct Picked {
    std::atomic<bool> done{};
    bool failed{};
    std::vector<fs::path> files;
};

// "*.png;*.jpg" to "png;jpg", and "*.*" to "*".
std::string pattern(const wchar_t* text)
{
    auto result = fs::path(text).string();
    if (result == "*.*") return "*";
    for (auto at = result.find("*."); at != result.npos; at = result.find("*.", at)) result.erase(at, 2);
    return result;
}

std::vector<fs::path> pick(const OPENFILENAMEW& dialog, SDL_FileDialogType type)
{
    std::vector<std::string> text;
    for (const auto* at = dialog.lpstrFilter; at && *at;) {
        text.push_back(fs::path(at).string());
        at += std::wcslen(at) + 1;
        if (!*at) break;
        text.push_back(pattern(at));
        at += std::wcslen(at) + 1;
    }
    std::vector<SDL_DialogFileFilter> filters;
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) filters.push_back({text[i].c_str(), text[i + 1].c_str()});
    const auto title = dialog.lpstrTitle ? fs::path(dialog.lpstrTitle).string() : std::string();
    // SDL takes what follows the last slash as the file name.
    fs::path location;
    std::error_code ignored;
    if (fs::is_directory(dialog.lpstrInitialDir, ignored)) location = dialog.lpstrInitialDir / "";
    if (type == SDL_FILEDIALOG_SAVEFILE && dialog.lpstrFile && *dialog.lpstrFile) location /= dialog.lpstrFile;

    const auto options = SDL_CreateProperties();
    SDL_SetPointerProperty(options, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, filters.data());
    SDL_SetNumberProperty(options, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, static_cast<Sint64>(filters.size()));
    SDL_SetPointerProperty(options, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, dialog.hwndOwner);
    SDL_SetBooleanProperty(options, SDL_PROP_FILE_DIALOG_MANY_BOOLEAN, (dialog.Flags & OFN_ALLOWMULTISELECT) != 0);
    if (!title.empty()) SDL_SetStringProperty(options, SDL_PROP_FILE_DIALOG_TITLE_STRING, title.c_str());
    if (!location.empty())
        SDL_SetStringProperty(options, SDL_PROP_FILE_DIALOG_LOCATION_STRING, location.c_str());

    Picked picked;
    SDL_ShowFileDialogWithProperties(type, [](void* data, const char* const* files, int) {
        auto& result = *static_cast<Picked*>(data);
        result.failed = !files;
        for (; files && *files; ++files) result.files.emplace_back(*files);
        result.done = true;
    }, &picked, options);
    while (!picked.done) {
        SDL_PumpEvents();
        SDL_Delay(5);
    }
    SDL_DestroyProperties(options);
    dialog_error = picked.failed;
    return std::move(picked.files);
}

// One file is its full path. Several are the folder, then each name.
BOOL store(const OPENFILENAMEW& dialog, const std::vector<fs::path>& files)
{
    if (files.empty()) return FALSE;
    std::wstring text;
    if (files.size() == 1) {
        text = files.front().wstring() + L'\0';
    } else {
        text = files.front().parent_path().wstring() + L'\0';
        for (const auto& file : files) text += file.filename().wstring() + L'\0';
    }
    text += L'\0';
    if (text.size() > dialog.nMaxFile) {
        dialog_error = 1;
        return FALSE;
    }
    std::ranges::copy(text, dialog.lpstrFile);
    return TRUE;
}

}

BOOL GetOpenFileNameW(OPENFILENAMEW* dialog) { return store(*dialog, pick(*dialog, SDL_FILEDIALOG_OPENFILE)); }

BOOL GetSaveFileNameW(OPENFILENAMEW* dialog)
{
    auto files = pick(*dialog, SDL_FILEDIALOG_SAVEFILE);
    if (!files.empty() && dialog->lpstrDefExt && !files.front().has_extension())
        files.front().replace_extension(dialog->lpstrDefExt);
    return store(*dialog, files);
}

DWORD CommDlgExtendedError() { return dialog_error; }

void drop_files(HWND window, std::vector<fs::path> files)
{
    if (!accepts_drops) return;
    dropped = std::move(files);
    SendMessageW(window, WM_DROPFILES, reinterpret_cast<WPARAM>(&dropped), 0);
}

void DragAcceptFiles(HWND, BOOL accept) { accepts_drops = accept; }

UINT DragQueryFileW(HDROP, UINT index, LPWSTR out, UINT size)
{
    if (index == 0xffffffff) return static_cast<UINT>(dropped.size());
    if (index >= dropped.size()) return 0;
    const auto name = dropped[index].wstring();
    if (!out) return static_cast<UINT>(name.size());
    if (!size) return 0;
    const auto count = std::min<std::size_t>(name.size(), size - 1);
    std::copy_n(name.data(), count, out);
    out[count] = L'\0';
    return static_cast<UINT>(count);
}

void DragFinish(HDROP) { dropped.clear(); }
