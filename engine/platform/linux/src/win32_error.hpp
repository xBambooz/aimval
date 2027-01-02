#pragma once

#include <windows.h>

// What the next GetLastError() on this thread returns.
void set_last_error(DWORD error);
