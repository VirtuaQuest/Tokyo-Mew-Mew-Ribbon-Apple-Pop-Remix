#pragma once
// The game's text. DrawString (0x8005BC00) draws a string of the game's own encoding into a text canvas, a glyph at a
// time through DrawChar (0x8005C3EC). Both run as native code here: when translation/english.txt has the string (found
// by a hash of its bytes), DrawString draws the English instead, in a small proportional font, in the same place.
// The game's LZSS routine (0x8003FB0C) is native too, for speed and for dumping what it unpacks.
#include <cstdint>
#include <filesystem>
#include <string>

namespace psx::state { class Stream; }

namespace game::text
{
    void State(psx::state::Stream& s);
    void Install();
    // Loads translation/english.txt from the folder.
    bool LoadTranslation(const std::filesystem::path& folder);
    // Writes each unpacked picture to a folder as it happens (for translating).
    void SetDumpFolder(const std::filesystem::path& folder);

    uint64_t Hash(const uint8_t* data, size_t size);
    // One of the game's messages (its number in the main table) in English, or "".
    std::string MessageText(uint32_t number);
    // What the English calls the game's buttons: "{BTN Circle}" (the button's name as in controls::PsButtonName) is
    // drawn as names[bit], the button the player presses for it ("A" on an Xbox controller with the confirm swap).
    void SetButtonNames(const std::string names[16]);
}
