#pragma once
// English in place of the Japanese drawn into the game's pictures (menu captions, labels, buttons).
//
// The pictures come in packs that the game unpacks with its LZSS routine (text.cpp hooks it). A pack starts "q_" or
// "qX" (4 bit images) or "Q_" or "QX" (8 bit images, with a palette), then a count and 16 byte entries (u32 offset,
// u16 VRAM x, u16 VRAM y, u16 width, u16 height, i16, i16). translation/images.txt says, for a pack recognised by a
// hash of its unpacked bytes, which image to change: the box the Japanese is in, which colour indices are the text,
// the fill and outline indices to draw with, and the English. Nothing of the pictures themselves is in that file.
#include "../../common/controls.h"
#include <cstdint>
#include <filesystem>

namespace game::images
{
    // Loads translation/images.txt from the folder. Returns the number of patches.
    int Load(const std::filesystem::path& folder);
    // Called with a pack the game has just unpacked to RAM at [start, end). Changes the pictures that have English.
    void OnUnpacked(uint32_t start, uint32_t end);
    // Number of patches loaded.
    int Count();

    // The button pictures in the menus (circle, cross, triangle, L1, R1): which controller input (controls::PadInput)
    // the player presses for each, and the style to draw it in (PlayStation, Xbox or Nintendo; the game's own
    // pictures when it is PlayStation and nothing is swapped). Takes effect when the pictures are next unpacked.
    struct Prompts
    {
        controls::Style style = controls::Style::PlayStation;
        int circle = controls::EAST, cross = controls::SOUTH, triangle = controls::NORTH;
        int l1 = controls::LEFT_SHOULDER, r1 = controls::RIGHT_SHOULDER;
    };
    void SetPrompts(const Prompts& prompts);
}
