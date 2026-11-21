#pragma once
// The game's message text. Every message is a picture: a compressed 4 bit image of its lines, unpacked by the game's
// LZSS routine at 0x8003FB0C into the text canvas. This replaces that routine: it unpacks the same way, and when a
// translation exists for the picture (recognised by a hash of the unpacked bytes), draws the English in its place.
#include <cstdint>
#include <filesystem>

namespace game::text
{
    void Install();
    // Loads the translation (translation/english.txt and the font).
    bool LoadTranslation(const std::filesystem::path& folder);
    // Writes each unpacked picture to a folder as it happens (for translating).
    void SetDumpFolder(const std::filesystem::path& folder);

    uint64_t Hash(const uint8_t* data, size_t size);
}
