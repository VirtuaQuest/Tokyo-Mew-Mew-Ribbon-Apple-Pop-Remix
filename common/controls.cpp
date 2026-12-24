#include "controls.h"
#include <sstream>
#include <utility>

namespace controls
{
    namespace
    {
        const char* IDS[PAD_INPUT_COUNT] = {
            "south", "east", "west", "north", "back", "guide", "start", "leftstick", "rightstick", "leftshoulder",
            "rightshoulder", "dpup", "dpdown", "dpleft", "dpright", "misc1", "rightpaddle1", "leftpaddle1", "rightpaddle2",
            "leftpaddle2", "touchpad",
            "lefttrigger", "righttrigger", "leftx-", "leftx+", "lefty-", "lefty+", "rightx-", "rightx+", "righty-", "righty+",
        };

        // Names by style: PlayStation, Xbox, Nintendo.
        const char* NAMES[PAD_INPUT_COUNT][3] = {
            { "Cross", "A", "B" },
            { "Circle", "B", "A" },
            { "Square", "X", "Y" },
            { "Triangle", "Y", "X" },
            { "Select", "View", "-" },
            { "PS", "Xbox", "Home" },
            { "Start", "Menu", "+" },
            { "L3", "Left stick press", "Left stick press" },
            { "R3", "Right stick press", "Right stick press" },
            { "L1", "LB", "L" },
            { "R1", "RB", "R" },
            { "D-pad up", "D-pad up", "D-pad up" },
            { "D-pad down", "D-pad down", "D-pad down" },
            { "D-pad left", "D-pad left", "D-pad left" },
            { "D-pad right", "D-pad right", "D-pad right" },
            { "Mute", "Share", "Capture" },
            { "Right paddle 1", "P1", "Right SR" },
            { "Left paddle 1", "P3", "Left SL" },
            { "Right paddle 2", "P2", "Right SL" },
            { "Left paddle 2", "P4", "Left SR" },
            { "Touchpad", "Touchpad", "Touchpad" },
            { "L2", "LT", "ZL" },
            { "R2", "RT", "ZR" },
            { "Left stick left", "Left stick left", "Left stick left" },
            { "Left stick right", "Left stick right", "Left stick right" },
            { "Left stick up", "Left stick up", "Left stick up" },
            { "Left stick down", "Left stick down", "Left stick down" },
            { "Right stick left", "Right stick left", "Right stick left" },
            { "Right stick right", "Right stick right", "Right stick right" },
            { "Right stick up", "Right stick up", "Right stick up" },
            { "Right stick down", "Right stick down", "Right stick down" },
        };

        const char* PS_NAMES[PS_BUTTONS] = {
            "Select", "L3", "R3", "Start", "Up", "Right", "Down", "Left",
            "L2", "R2", "L1", "R1", "Triangle", "Circle", "Cross", "Square",
        };
        const char* KEYS[PS_BUTTONS] = {
            "Backspace", "", "", "Return", "Up", "Right", "Down", "Left",
            "Q", "E", "1", "3", "W", "D", "S", "A",
        };
        // Face buttons by position (Cross at the bottom); the left stick works as the d-pad (the game reads a
        // digital pad). The stick presses are left free for hotkeys: the game doesn't use L3 and R3.
        const char* PAD[PS_BUTTONS] = {
            "back", "", "", "start", "dpup,lefty-", "dpright,leftx+", "dpdown,lefty+", "dpleft,leftx-",
            "lefttrigger", "righttrigger", "leftshoulder", "rightshoulder", "north", "east", "south", "west",
        };

        const char* HOTKEY_NAMES[HOTKEY_COUNT] = { "Save state", "Load state", "Next state slot", "Previous slot",
            "Speed up (on/off)", "Fast forward (hold)", "Dialogue log", "Skip dialogue", "Auto dialogue", "Map", "Controls screen" };
        const char* HOTKEY_IDS[HOTKEY_COUNT] = { "SaveState", "LoadState", "NextSlot", "PreviousSlot", "SpeedUp", "FastForward",
            "Log", "Skip", "Auto", "Map", "Controls" };
        const char* HOTKEY_KEYS[HOTKEY_COUNT] = { "F5", "F8", "F7", "F6", "Space", "Tab", "W", "Return", "Backspace", "M", "O" };
        const char* HOTKEY_PAD[HOTKEY_COUNT] = { "", "", "", "", "rightstick", "leftstick", "north", "start", "back", "back", "start" };
    }

    const char* StyleName(Style s)
    {
        switch (s)
        {
        case Style::PlayStation: return "PlayStation";
        case Style::Xbox: return "Xbox";
        case Style::Nintendo: return "Nintendo Switch";
        default: return "Automatic (the controller you use)";
        }
    }

    const char* PadInputId(int input) { return input >= 0 && input < PAD_INPUT_COUNT ? IDS[input] : ""; }

    int PadInputFromId(const std::string& id)
    {
        for (int i = 0; i < PAD_INPUT_COUNT; i++)
            if (id == IDS[i])
                return i;
        return -1;
    }

    std::string PadInputName(int input, Style style)
    {
        if (input < 0 || input >= PAD_INPUT_COUNT)
            return "";
        int column = style == Style::PlayStation ? 0 : style == Style::Nintendo ? 2 : 1;
        return NAMES[input][column];
    }

    const char* PsButtonName(int bit) { return PS_NAMES[bit & 15]; }
    const char* DefaultKeys(int bit) { return KEYS[bit & 15]; }
    const char* DefaultPad(int bit) { return PAD[bit & 15]; }

    const char* HotkeyName(int h) { return h >= 0 && h < HOTKEY_COUNT ? HOTKEY_NAMES[h] : ""; }
    const char* HotkeyId(int h) { return h >= 0 && h < HOTKEY_COUNT ? HOTKEY_IDS[h] : ""; }
    const char* DefaultHotkeyKeys(int h) { return h >= 0 && h < HOTKEY_COUNT ? HOTKEY_KEYS[h] : ""; }
    const char* DefaultHotkeyPad(int h) { return h >= 0 && h < HOTKEY_COUNT ? HOTKEY_PAD[h] : ""; }

    int HotkeyFollows(int h)
    {
        switch (h)
        {
        case LOG: return 12;               // Triangle
        case SKIP: case OPTIONS: return 3; // Start
        case AUTO: case MAP: return 0;     // Select
        default: return -1;
        }
    }

    bool Clash(int a, int b)
    {
        if (a > b)
            std::swap(a, b);
        if (a == b || b < PS_BUTTONS)
            return a != b;
        auto talking = [](int x) { return x == PS_BUTTONS + LOG || x == PS_BUTTONS + SKIP || x == PS_BUTTONS + AUTO; };
        auto walking = [](int x) { return x == PS_BUTTONS + MAP || x == PS_BUTTONS + OPTIONS; };
        // Conversations use the directions, Circle and Cross; walking uses Triangle (the menu) too.
        const bool basic = (a >= 4 && a <= 7) || a == 13 || a == 14;
        if (talking(b))
            return a < PS_BUTTONS ? basic : !walking(a);
        if (walking(b))
            return a < PS_BUTTONS ? basic || a == 12 : !talking(a);
        return true;
    }

    std::vector<std::string> Split(const std::string& binding)
    {
        std::vector<std::string> out;
        std::stringstream s(binding);
        std::string item;
        while (std::getline(s, item, ','))
        {
            while (!item.empty() && item.front() == ' ')
                item.erase(item.begin());
            while (!item.empty() && item.back() == ' ')
                item.pop_back();
            if (!item.empty())
                out.push_back(item);
        }
        return out;
    }
}
