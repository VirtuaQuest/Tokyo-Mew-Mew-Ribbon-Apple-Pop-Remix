#pragma once
// The map: a small one of the area in the corner while the player walks around, and a screen (the game waits) with the
// area's picture, where one can go lit and outlined, the ways out with where they lead, and a look into the areas
// behind them. Everything on it is made from the player's own disc as it is shown.
#include <cstdint>
#include <string>

namespace host::map
{
    // What the player presses for each of the game's buttons (bit number) and for the map, for the hints.
    void SetButtonNames(const std::string names[16], const std::string& mapKey);

    // The screen: false if this area has no map. Update once a frame with the buttons held while it is open.
    bool Open(bool swapConfirm);
    bool IsOpen();
    void Update(uint16_t buttons, bool mapKey);
    void Draw(uint32_t* pixels, int w, int h);

    // The small map, over the picture before it is shown (it hides itself while the player isn't walking around).
    void DrawSmall(uint32_t* pixels, int w, int h);
}
