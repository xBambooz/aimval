#pragma once

#include <imgui.h>

// The calls of ImGui's Win32 backend. It reads the same window messages as the rest of the menus.
bool ImGui_ImplWin32_Init(void* window);
void ImGui_ImplWin32_Shutdown();
void ImGui_ImplWin32_NewFrame();
