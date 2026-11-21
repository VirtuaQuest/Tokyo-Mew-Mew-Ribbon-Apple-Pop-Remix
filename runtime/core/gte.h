#pragma once
// The Geometry Transformation Engine (COP2).
#include <cstdint>

namespace psx::state { class Stream; }

namespace psx::gte
{
    void State(state::Stream& s);
    void Reset();
    uint32_t ReadData(int reg);
    void WriteData(int reg, uint32_t value);
    uint32_t ReadControl(int reg);
    void WriteControl(int reg, uint32_t value);
    void Execute(uint32_t instruction);

    // Enhancements. Widescreen: projected X is scaled by this factor (1 = off, 0.75 = 4:3 content on 16:9).
    extern float g_widescreenScale;
}
