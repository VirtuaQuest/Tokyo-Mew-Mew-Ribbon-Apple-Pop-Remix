#pragma once
#include <cstdint>

namespace psx::input
{
    // PlayStation pad buttons, as bits of the (active low) button word.
    enum Button : uint16_t
    {
        SELECT = 1 << 0, L3 = 1 << 1, R3 = 1 << 2, START = 1 << 3,
        UP = 1 << 4, RIGHT = 1 << 5, DOWN = 1 << 6, LEFT = 1 << 7,
        L2 = 1 << 8, R2 = 1 << 9, L1 = 1 << 10, R1 = 1 << 11,
        TRIANGLE = 1 << 12, CIRCLE = 1 << 13, CROSS = 1 << 14, SQUARE = 1 << 15,
    };

    struct Pad
    {
        bool connected = true;
        bool analog = false;
        uint16_t buttons = 0; // Pressed buttons (active high here; inverted when sent).
        uint8_t rx = 0x80, ry = 0x80, lx = 0x80, ly = 0x80;
        // Vibration the game asks for (DualShock): small motor on/off, large motor strength.
        bool motorSmall = false;
        uint8_t motorLarge = 0;
    };
    extern Pad g_pads[2];

    // The bytes a pad answers a poll with after 0x01 0x42 (id, 0x5A, buttons...). Returns the length.
    int PollReply(int port, uint8_t* out);
}
