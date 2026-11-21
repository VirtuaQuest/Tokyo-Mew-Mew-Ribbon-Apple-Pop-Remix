#pragma once
// The launcher's controls page (a window of its own, while the launcher waits).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "host/settings.h"
#include <string>

namespace remap
{
    // Shows the page for these settings; returns when the player closes it (the settings are changed in place).
    void Run(HWND owner, host::Settings& settings);
    // SDL's name for a key from a key message, or "" for keys that can't be used.
    std::string KeyName(UINT vk, LPARAM lParam);
}
