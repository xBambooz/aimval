#pragma once

#include <windows.h>

#include <filesystem>
#include <vector>

// Sends WM_DROPFILES for files dropped on the window, if it asked for them.
void drop_files(HWND window, std::vector<std::filesystem::path> files);
