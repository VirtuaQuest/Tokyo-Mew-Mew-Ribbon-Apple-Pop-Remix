#pragma once
// A proportional pixel font for the English text, drawn for this project: 11 rows (caps rows 1-8, lowercase rows
// 3-8, descenders 9-10), 1 to 7 pixels wide, ASCII 32-126.
#include <cstdint>

namespace game::font
{
    constexpr int HEIGHT = 11;
    struct Glyph
    {
        int width;            // Pixels of ink; the advance is width + 1.
        uint8_t rows[HEIGHT]; // Bit 0 is the leftmost pixel.
    };
    const Glyph& Get(char c);
    int Advance(char c);
    int TextWidth(const char* text, int length);
}
