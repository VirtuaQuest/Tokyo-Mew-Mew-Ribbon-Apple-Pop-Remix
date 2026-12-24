#pragma once
// The controls screen, in the game itself (a Steam Deck has no launcher): a key and a controller input for each of the
// game's buttons and for what this project adds (the map, the dialogue log, skip, auto, fast forward...), and
// switches for the small map and the dialogue buttons. It opens from the game's Settings window, where it has a row,
// or with its own button while walking around.
#include "input.h"
#include "settings.h"
#include <cstdint>

namespace host::options
{
    void Open(Settings& settings);
    bool IsOpen();
    // Once a frame while open (the game waits): what is held, whatever it is bound to.
    void Update(const input::Raw& raw, controls::Style style, bool controller);
    // The settings changed since the last call: the host applies and saves them.
    bool TakeChanged();
    void Draw(uint32_t* pixels, int w, int h);

    // The row in the game's Settings window.
    void DrawSettingsRow(uint32_t* pixels, int w, int h);
}
