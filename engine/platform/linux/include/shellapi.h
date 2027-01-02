#pragma once

#include <windows.h>

// Files from the last WM_DROPFILES. DragFinish() clears them.
using HDROP = void*;
void DragAcceptFiles(HWND window, BOOL accept);
UINT DragQueryFileW(HDROP drop, UINT index, LPWSTR out, UINT size);
void DragFinish(HDROP drop);
