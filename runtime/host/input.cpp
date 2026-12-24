#include "input.h"
#include "../hw/input.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
#include <algorithm>

namespace host::input
{
    namespace
    {
        constexpr int MAX_BINDINGS = 6;

        struct Binding
        {
            SDL_Scancode keys[MAX_BINDINGS];
            int pads[MAX_BINDINGS];
            int keyCount = 0, padCount = 0;
        };
        Binding g_buttons[16], g_hotkeys[controls::HOTKEY_COUNT];
        bool g_swap, g_background;
        int g_deadzone = 8192;
        controls::Style g_style;
        SDL_JoystickID g_lastUsed; // The controller that last had something pressed.

        void Parse(Binding& b, const std::string& keys, const std::string& pads)
        {
            b = Binding{};
            for (const std::string& name : controls::Split(keys))
            {
                SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
                if (sc != SDL_SCANCODE_UNKNOWN && b.keyCount < MAX_BINDINGS)
                    b.keys[b.keyCount++] = sc;
            }
            for (const std::string& id : controls::Split(pads))
            {
                int in = controls::PadInputFromId(id);
                if (in >= 0 && b.padCount < MAX_BINDINGS)
                    b.pads[b.padCount++] = in;
            }
        }

#ifdef _WIN32
        // Windows' virtual key for a key, for reading the keyboard while the window is in the background.
        int VirtualKey(SDL_Scancode sc)
        {
            if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z)
                return 'A' + (sc - SDL_SCANCODE_A);
            if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9)
                return '1' + (sc - SDL_SCANCODE_1);
            if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12)
                return VK_F1 + (sc - SDL_SCANCODE_F1);
            if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9)
                return VK_NUMPAD1 + (sc - SDL_SCANCODE_KP_1);
            switch (sc)
            {
            case SDL_SCANCODE_0: return '0';
            case SDL_SCANCODE_KP_0: return VK_NUMPAD0;
            case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return VK_RETURN;
            case SDL_SCANCODE_BACKSPACE: return VK_BACK;
            case SDL_SCANCODE_TAB: return VK_TAB;
            case SDL_SCANCODE_SPACE: return VK_SPACE;
            case SDL_SCANCODE_ESCAPE: return VK_ESCAPE;
            case SDL_SCANCODE_UP: return VK_UP;
            case SDL_SCANCODE_DOWN: return VK_DOWN;
            case SDL_SCANCODE_LEFT: return VK_LEFT;
            case SDL_SCANCODE_RIGHT: return VK_RIGHT;
            case SDL_SCANCODE_LSHIFT: return VK_LSHIFT;
            case SDL_SCANCODE_RSHIFT: return VK_RSHIFT;
            case SDL_SCANCODE_LCTRL: return VK_LCONTROL;
            case SDL_SCANCODE_RCTRL: return VK_RCONTROL;
            case SDL_SCANCODE_LALT: return VK_LMENU;
            case SDL_SCANCODE_RALT: return VK_RMENU;
            case SDL_SCANCODE_INSERT: return VK_INSERT;
            case SDL_SCANCODE_DELETE: return VK_DELETE;
            case SDL_SCANCODE_HOME: return VK_HOME;
            case SDL_SCANCODE_END: return VK_END;
            case SDL_SCANCODE_PAGEUP: return VK_PRIOR;
            case SDL_SCANCODE_PAGEDOWN: return VK_NEXT;
            case SDL_SCANCODE_COMMA: return VK_OEM_COMMA;
            case SDL_SCANCODE_PERIOD: return VK_OEM_PERIOD;
            case SDL_SCANCODE_SLASH: return VK_OEM_2;
            case SDL_SCANCODE_SEMICOLON: return VK_OEM_1;
            case SDL_SCANCODE_APOSTROPHE: return VK_OEM_7;
            case SDL_SCANCODE_LEFTBRACKET: return VK_OEM_4;
            case SDL_SCANCODE_RIGHTBRACKET: return VK_OEM_6;
            case SDL_SCANCODE_MINUS: return VK_OEM_MINUS;
            case SDL_SCANCODE_EQUALS: return VK_OEM_PLUS;
            case SDL_SCANCODE_BACKSLASH: return VK_OEM_5;
            case SDL_SCANCODE_GRAVE: return VK_OEM_3;
            case SDL_SCANCODE_KP_PLUS: return VK_ADD;
            case SDL_SCANCODE_KP_MINUS: return VK_SUBTRACT;
            case SDL_SCANCODE_KP_MULTIPLY: return VK_MULTIPLY;
            case SDL_SCANCODE_KP_DIVIDE: return VK_DIVIDE;
            default: return 0;
            }
        }

#endif

        bool KeyDown(SDL_Scancode sc, const bool* keys, bool focused)
        {
            if (focused)
                return keys[sc];
#ifdef _WIN32
            int vk = VirtualKey(sc);
            return vk && (GetAsyncKeyState(vk) & 0x8000);
#else
            // Only the window with the focus gets keys here, and SDL lets go of them all when it loses it: what it
            // holds is the game's own, so it counts even if a compositor (the Deck's Gaming Mode) never reports the
            // window as focused.
            return keys[sc];
#endif
        }

        bool PadDown(SDL_Gamepad* gp, int in)
        {
            using namespace controls;
            if (in < BUTTON_COUNT)
                return SDL_GetGamepadButton(gp, SDL_GamepadButton(in));
            switch (in)
            {
            case LEFT_TRIGGER: return SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000;
            case RIGHT_TRIGGER: return SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000;
            case LEFTX_MINUS: return SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX) < -g_deadzone;
            case LEFTX_PLUS: return SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX) > g_deadzone;
            case LEFTY_MINUS: return SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY) < -g_deadzone;
            case LEFTY_PLUS: return SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY) > g_deadzone;
            case RIGHTX_MINUS: return SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTX) < -g_deadzone;
            case RIGHTX_PLUS: return SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTX) > g_deadzone;
            case RIGHTY_MINUS: return SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY) < -g_deadzone;
            case RIGHTY_PLUS: return SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY) > g_deadzone;
            default: return false;
            }
        }

        // The game's buttons with the confirm/cancel swap, as the player's controller has them.
        uint16_t Swapped(uint16_t b)
        {
            using namespace psx::input;
            if (!g_swap)
                return b;
            // The bottom button confirms (Circle) and the right one cancels (Cross), as on most PC games.
            bool circle = b & CIRCLE, cross = b & CROSS;
            return uint16_t((b & ~(CIRCLE | CROSS)) | (circle ? CROSS : 0) | (cross ? CIRCLE : 0));
        }

        // The game's buttons that the inputs held for a hotkey press as well.
        uint16_t SharedWith(const Binding& hotkey, const bool* keys, bool focused, SDL_Gamepad* gp)
        {
            uint16_t bits = 0;
            for (int bit = 0; bit < 16; bit++)
            {
                const Binding& b = g_buttons[bit];
                if (keys)
                    for (int i = 0; i < hotkey.keyCount; i++)
                        if (std::find(b.keys, b.keys + b.keyCount, hotkey.keys[i]) != b.keys + b.keyCount && KeyDown(hotkey.keys[i], keys, focused))
                            bits |= uint16_t(1 << bit);
                if (gp)
                    for (int i = 0; i < hotkey.padCount; i++)
                        if (std::find(b.pads, b.pads + b.padCount, hotkey.pads[i]) != b.pads + b.padCount && PadDown(gp, hotkey.pads[i]))
                            bits |= uint16_t(1 << bit);
            }
            return gp ? Swapped(bits) : bits;
        }

        bool AnyDown(const Binding& b, const bool* keys, bool focused, SDL_Gamepad* gp)
        {
            if (keys)
                for (int i = 0; i < b.keyCount; i++)
                    if (KeyDown(b.keys[i], keys, focused))
                        return true;
            if (gp)
                for (int i = 0; i < b.padCount; i++)
                    if (PadDown(gp, b.pads[i]))
                        return true;
            return false;
        }
    }

    void Init(const Settings& s)
    {
        for (int i = 0; i < 16; i++)
            Parse(g_buttons[i], s.keys[i], s.pad[i]);
        for (int i = 0; i < controls::HOTKEY_COUNT; i++)
            Parse(g_hotkeys[i], s.hotkeyKeys[i], s.hotkeyPad[i]);
        g_swap = s.swapConfirm;
        g_background = s.backgroundInput;
        g_deadzone = s.deadzone * 32767 / 100;
        g_style = s.prompts;
    }

    Frame Read(const std::vector<SDL_Gamepad*>& gamepads, bool focused)
    {
        using namespace psx::input;
        Frame f;
        bool active = focused || g_background;
        if (!active)
            return f;
        const bool* keys = SDL_GetKeyboardState(nullptr);
        // The keyboard is the first player's, as is the first controller.
        for (int bit = 0; bit < 16; bit++)
            if (AnyDown(g_buttons[bit], keys, focused, nullptr))
                f.buttons[0] |= uint16_t(1 << bit);
        for (int h = 0; h < controls::HOTKEY_COUNT; h++)
            if (AnyDown(g_hotkeys[h], keys, focused, nullptr))
            {
                f.hotkeys[h] = true;
                f.taken[h] |= SharedWith(g_hotkeys[h], keys, focused, nullptr);
            }
        for (size_t pad = 0; pad < gamepads.size(); pad++)
        {
            SDL_Gamepad* gp = gamepads[pad];
            uint16_t b = 0;
            for (int bit = 0; bit < 16; bit++)
                if (AnyDown(g_buttons[bit], nullptr, focused, gp))
                    b |= uint16_t(1 << bit);
            b = Swapped(b);
            for (int h = 0; h < controls::HOTKEY_COUNT; h++)
                if (AnyDown(g_hotkeys[h], nullptr, focused, gp))
                {
                    f.hotkeys[h] = true;
                    f.taken[h] |= SharedWith(g_hotkeys[h], nullptr, focused, gp);
                }
            if (b)
                g_lastUsed = SDL_GetGamepadID(gp);
            // Two players at most: the first controller with the keyboard, the second on its own.
            f.buttons[std::min<size_t>(pad, 1)] |= b;
        }
        return f;
    }

    Raw ReadRaw(const std::vector<SDL_Gamepad*>& gamepads, bool focused)
    {
        Raw r;
        if (!focused && !g_background)
            return r;
        const bool* keys = SDL_GetKeyboardState(nullptr);
        for (int sc = SDL_SCANCODE_A; sc < SDL_SCANCODE_COUNT; sc++)
            if (KeyDown(SDL_Scancode(sc), keys, focused) && *SDL_GetScancodeName(SDL_Scancode(sc)))
                r.keys.push_back(SDL_GetScancodeName(SDL_Scancode(sc)));
        for (SDL_Gamepad* gp : gamepads)
            for (int in = 0; in < controls::PAD_INPUT_COUNT; in++)
                if (PadDown(gp, in))
                    r.pads.push_back(in);
        return r;
    }

    std::string HotkeyLabel(int hotkey, controls::Style style, bool keyboard)
    {
        const Binding& b = g_hotkeys[hotkey];
        if (keyboard)
            return b.keyCount ? SDL_GetScancodeName(b.keys[0]) : "";
        return b.padCount ? controls::PadInputName(b.pads[0], style) : "";
    }

    int PadInputFor(int bit)
    {
        using namespace psx::input;
        int from = bit;
        if (g_swap && (1 << bit) == CIRCLE)
            from = 14; // Cross's binding now confirms.
        else if (g_swap && (1 << bit) == CROSS)
            from = 13;
        const Binding& b = g_buttons[from & 15];
        for (int i = 0; i < b.padCount; i++)
            if (b.pads[i] < controls::BUTTON_COUNT || b.pads[i] == controls::LEFT_TRIGGER || b.pads[i] == controls::RIGHT_TRIGGER)
                return b.pads[i];
        return -1;
    }

    std::string ButtonName(int bit, controls::Style style, bool keyboard)
    {
        if (keyboard)
        {
            const Binding& b = g_buttons[bit & 15];
            return b.keyCount ? SDL_GetScancodeName(b.keys[0]) : "";
        }
        int in = PadInputFor(bit);
        return in >= 0 ? controls::PadInputName(in, style) : "";
    }

    controls::Style ActiveStyle(const std::vector<SDL_Gamepad*>& gamepads)
    {
        if (g_style != controls::Style::Auto)
            return g_style;
        SDL_Gamepad* gp = nullptr;
        for (SDL_Gamepad* g : gamepads)
            if (SDL_GetGamepadID(g) == g_lastUsed)
                gp = g;
        if (!gp && !gamepads.empty())
            gp = gamepads[0];
        if (!gp)
            return controls::Style::PlayStation;
        switch (SDL_GetGamepadType(gp))
        {
        case SDL_GAMEPAD_TYPE_PS3:
        case SDL_GAMEPAD_TYPE_PS4:
        case SDL_GAMEPAD_TYPE_PS5:
            return controls::Style::PlayStation;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        case SDL_GAMEPAD_TYPE_GAMECUBE:
            return controls::Style::Nintendo;
        default:
            return controls::Style::Xbox;
        }
    }
}
