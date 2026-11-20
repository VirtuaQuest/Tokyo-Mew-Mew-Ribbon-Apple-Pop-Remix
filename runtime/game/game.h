#pragma once
// What is particular to Tokyo Mew Mew: the English translation and the game's own enhancements.
#include <cstdint>

namespace disc { class Image; }

namespace game
{
    extern bool g_english;
    // After the BIOS has loaded the executable: installs the hooks.
    void Install(disc::Image& image);
    void OnFrame(uint64_t frame);
}
