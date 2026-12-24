#pragma once
// The player's controls: keyboard and controllers through the bindings in the settings, the confirm/cancel swap,
// input while the window is in the background, and the hotkeys.
#include "settings.h"
#include <SDL3/SDL.h>
#include <cstdint>
#include <string>
#include <vector>

namespace host::input
{
    void Init(const Settings& settings);

    struct Frame
    {
        uint16_t buttons[2] = {};                   // psx::input::Button bits, per pad.
        bool hotkeys[controls::HOTKEY_COUNT] = {};  // Held now.
        // The game's buttons that the inputs held for each hotkey press too (Triangle is also the dialogue log).
        uint16_t taken[controls::HOTKEY_COUNT] = {};
    };
    // focused: the game's window has the keyboard focus.
    Frame Read(const std::vector<SDL_Gamepad*>& gamepads, bool focused);

    // The keys (SDL's names) and controller inputs (controls::PadInput) held now, whatever they are bound to.
    struct Raw
    {
        std::vector<std::string> keys;
        std::vector<int> pads;
    };
    Raw ReadRaw(const std::vector<SDL_Gamepad*>& gamepads, bool focused);

    // For the button pictures: the controller input the player presses for a pad button (psx::input::Button bit
    // number), after the confirm/cancel swap, or -1.
    int PadInputFor(int bit);
    // The style to show buttons in: the setting, or for Automatic the kind of controller last used (PlayStation
    // when there is none, as the game's own pictures are).
    controls::Style ActiveStyle(const std::vector<SDL_Gamepad*>& gamepads);
    // What to call one of the game's buttons (bit number) in text and hints: the controller input the player
    // presses for it, in the style shown ("A", "Cross", "LB"), or with keyboard set (no controller connected) the
    // first key bound to it ("D"). Empty if nothing is bound.
    std::string ButtonName(int bit, controls::Style style, bool keyboard);
    // The same for a hotkey.
    std::string HotkeyLabel(int hotkey, controls::Style style, bool keyboard);
}
