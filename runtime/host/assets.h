#pragma once
// Pictures Setup takes from the player's own copy of the game, at build time: the program icon (Masha, from the
// screen after the memory card check) and the logo for the launcher (from the title screen). Nothing of the game is
// part of this project; these files are made on the player's PC and stay there.
#include <cstdint>
#include <filesystem>

namespace host::assets
{
    // The frames the extraction runs to, and the buttons it presses on the way (deterministic: fixed settings).
    constexpr uint64_t ICON_FRAME = 620;
    constexpr uint64_t LOGO_FRAME = 2400;
    constexpr uint64_t LAST_FRAME = 2401;
    uint16_t ScriptedButtons(uint64_t frame);

    // Called at each frame in extraction mode; writes the files when their frame comes.
    void OnFrame(uint64_t frame, const std::filesystem::path& outDir);
    bool Done();
}
