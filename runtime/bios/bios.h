#pragma once
// High level emulation of the BIOS: the kernel the game's libraries call (A0/B0/C0 functions, events, the
// exception handler) and booting the game from its disc, so no BIOS image is needed.
#include <cstdint>
#include <string>

namespace disc { class Image; }
namespace psx::state { class Stream; }

namespace psx::bios
{
    void Install();
    // Loads the executable named in SYSTEM.CNF and sets the CPU up at its entry point.
    bool Boot(disc::Image& image, std::string& error);

    // For the frontend: called from the vblank handling of the BIOS (pads are read there).
    extern bool g_logCalls;
    void FlushCards();
    void State(state::Stream& s);
}
