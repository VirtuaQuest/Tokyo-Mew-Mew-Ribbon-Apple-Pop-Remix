#pragma once
// What is particular to Tokyo Mew Mew: the English translation and the game's own enhancements.
#include <cstdint>
#include <filesystem>

namespace disc { class Image; }

namespace game
{
    extern bool g_english;
    // After the BIOS has loaded the executable: installs the hooks and loads the English from the translation folder.
    void Install(disc::Image& image, const std::filesystem::path& translation);
    void OnFrame(uint64_t frame);
}
