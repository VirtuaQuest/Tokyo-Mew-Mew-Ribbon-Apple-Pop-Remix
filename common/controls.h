#pragma once
// Controller inputs and hotkeys, shared by the game and the launcher (no SDL here).
//
// A binding is a comma separated list: keyboard keys by SDL's names ("Return", "W"), controller inputs by the ids
// below ("south", "lefttrigger", "leftx-"). Controller inputs are named by position (south is Xbox A, PlayStation
// Cross, Nintendo B), so one binding works on every controller; the launcher and the game's button pictures show
// them in the style of the player's controller.
#include <string>
#include <vector>

namespace controls
{
    // In SDL's order for the buttons (SDL_GamepadButton), then the triggers and stick directions.
    enum PadInput
    {
        SOUTH, EAST, WEST, NORTH, BACK, GUIDE, START, LEFT_STICK, RIGHT_STICK, LEFT_SHOULDER, RIGHT_SHOULDER,
        DPAD_UP, DPAD_DOWN, DPAD_LEFT, DPAD_RIGHT, MISC1, RIGHT_PADDLE1, LEFT_PADDLE1, RIGHT_PADDLE2, LEFT_PADDLE2,
        TOUCHPAD,
        BUTTON_COUNT,
        LEFT_TRIGGER = BUTTON_COUNT, RIGHT_TRIGGER,
        LEFTX_MINUS, LEFTX_PLUS, LEFTY_MINUS, LEFTY_PLUS, RIGHTX_MINUS, RIGHTX_PLUS, RIGHTY_MINUS, RIGHTY_PLUS,
        PAD_INPUT_COUNT,
    };

    // How buttons are shown: on the game's screens and in the launcher.
    enum class Style { Auto, PlayStation, Xbox, Nintendo };
    constexpr int STYLE_COUNT = 4;
    const char* StyleName(Style s);

    const char* PadInputId(int input);              // "south"
    int PadInputFromId(const std::string& id);      // -1 if unknown
    // What the player sees on the controller: "A", "Cross", "LB"... (Auto: Xbox).
    std::string PadInputName(int input, Style style);

    // The game's buttons, as bits of psx::input::Button.
    constexpr int PS_BUTTONS = 16;
    const char* PsButtonName(int bit);              // "Cross"
    const char* DefaultKeys(int bit);               // keyboard
    const char* DefaultPad(int bit);                // controller

    // Things the player can do besides the game's buttons.
    enum Hotkey
    {
        SAVE_STATE, LOAD_STATE, NEXT_SLOT, PREVIOUS_SLOT, SPEED_TOGGLE, FAST_FORWARD,
        LOG, SKIP, AUTO,   // In conversations.
        MAP, OPTIONS,      // While walking around.
        HOTKEY_COUNT
    };
    // The game's button (bit) whose binding a hotkey has until the player gives it its own, or -1.
    int HotkeyFollows(int hotkey);
    // Whether two actions (0-15 the game's buttons, 16 + a hotkey) can be wanted at the same moment, so the same key
    // or button can't be both.
    bool Clash(int a, int b);
    const char* HotkeyName(int hotkey);             // "Save state"
    const char* HotkeyId(int hotkey);               // "SaveState" (settings.ini)
    const char* DefaultHotkeyKeys(int hotkey);
    const char* DefaultHotkeyPad(int hotkey);

    std::vector<std::string> Split(const std::string& binding);
}
