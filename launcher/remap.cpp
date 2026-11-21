// The launcher's controls page: a keyboard key and a controller input for each of the game's buttons and for the
// hotkeys. Controllers are read with SDL, the same way the game reads them.
#include "remap.h"
#include "theme.h"
#include <SDL3/SDL.h>
#include <string>
#include <vector>

namespace remap
{
    namespace
    {
        constexpr int WIDTH = 900, ROWS = 8, ROW_H = 32;
        constexpr int ID_DEFAULTS = 10, ID_DONE = 11, ID_KEY = 100, ID_PAD = 200;
        constexpr int ITEMS = controls::PS_BUTTONS + controls::HOTKEY_COUNT;
        constexpr UINT_PTR TIMER = 1;

        // The game's buttons in the order the page lists them.
        const int ORDER[controls::PS_BUTTONS] = { 14, 13, 15, 12, 4, 6, 7, 5, 10, 11, 8, 9, 3, 0, 1, 2 };

        theme::Form g_form;
        HWND g_window;
        HWND g_keyButtons[ITEMS], g_padButtons[ITEMS];
        host::Settings* g_settings;
        bool g_open;
        int g_capture = -1;      // Item being bound.
        bool g_captureKey;       // Keyboard (else controller).
        std::vector<SDL_Gamepad*> g_gamepads;
        std::vector<bool> g_heldAtStart; // Controller inputs already held when the capture started.
        bool g_sdl;

        std::string& KeysOf(int item) { return item < 16 ? g_settings->keys[item] : g_settings->hotkeyKeys[item - 16]; }
        std::string& PadOf(int item) { return item < 16 ? g_settings->pad[item] : g_settings->hotkeyPad[item - 16]; }

        std::wstring Widen(const std::string& s)
        {
            if (s.empty())
                return {};
            int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
            std::wstring w(size_t(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
            return w;
        }

        controls::Style ShownStyle()
        {
            controls::Style s = g_settings->prompts;
            if (s != controls::Style::Auto)
                return s;
            for (SDL_Gamepad* gp : g_gamepads)
                switch (SDL_GetGamepadType(gp))
                {
                case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5:
                    return controls::Style::PlayStation;
                case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
                case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
                case SDL_GAMEPAD_TYPE_GAMECUBE:
                    return controls::Style::Nintendo;
                default:
                    return controls::Style::Xbox;
                }
            return controls::Style::Xbox;
        }

        std::wstring PadText(const std::string& binding)
        {
            // The first input, and how many more there are (the d-pad directions have the stick too).
            std::string first;
            int more = 0;
            for (const std::string& id : controls::Split(binding))
            {
                std::string name = controls::PadInputName(controls::PadInputFromId(id), ShownStyle());
                if (name.empty())
                    continue;
                if (first.empty())
                    first = name;
                else
                    more++;
            }
            if (more)
                first += " (+" + std::to_string(more) + ")";
            return Widen(first);
        }

        void Show()
        {
            for (int item = 0; item < ITEMS; item++)
            {
                std::wstring key = g_capture == item && g_captureKey ? L"Press a key..." : Widen(KeysOf(item));
                std::wstring pad = g_capture == item && !g_captureKey ? L"Press a button..." : PadText(PadOf(item));
                SetWindowTextW(g_keyButtons[item], key.empty() ? L"-" : key.c_str());
                SetWindowTextW(g_padButtons[item], pad.empty() ? L"-" : pad.c_str());
                InvalidateRect(g_keyButtons[item], nullptr, FALSE);
                InvalidateRect(g_padButtons[item], nullptr, FALSE);
            }
        }

        void OpenGamepads()
        {
            if (!g_sdl)
                return;
            for (SDL_Gamepad* gp : g_gamepads)
                SDL_CloseGamepad(gp);
            g_gamepads.clear();
            int count = 0;
            SDL_JoystickID* ids = SDL_GetGamepads(&count);
            for (int i = 0; i < count; i++)
                if (SDL_Gamepad* gp = SDL_OpenGamepad(ids[i]))
                    g_gamepads.push_back(gp);
            SDL_free(ids);
        }

        bool Down(SDL_Gamepad* gp, int in)
        {
            using namespace controls;
            if (in < BUTTON_COUNT)
                return SDL_GetGamepadButton(gp, SDL_GamepadButton(in));
            auto axis = [&](SDL_GamepadAxis a) { return int(SDL_GetGamepadAxis(gp, a)); };
            switch (in)
            {
            case LEFT_TRIGGER: return axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 20000;
            case RIGHT_TRIGGER: return axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 20000;
            case LEFTX_MINUS: return axis(SDL_GAMEPAD_AXIS_LEFTX) < -24000;
            case LEFTX_PLUS: return axis(SDL_GAMEPAD_AXIS_LEFTX) > 24000;
            case LEFTY_MINUS: return axis(SDL_GAMEPAD_AXIS_LEFTY) < -24000;
            case LEFTY_PLUS: return axis(SDL_GAMEPAD_AXIS_LEFTY) > 24000;
            case RIGHTX_MINUS: return axis(SDL_GAMEPAD_AXIS_RIGHTX) < -24000;
            case RIGHTX_PLUS: return axis(SDL_GAMEPAD_AXIS_RIGHTX) > 24000;
            case RIGHTY_MINUS: return axis(SDL_GAMEPAD_AXIS_RIGHTY) < -24000;
            case RIGHTY_PLUS: return axis(SDL_GAMEPAD_AXIS_RIGHTY) > 24000;
            default: return false;
            }
        }

        std::vector<bool> HeldNow()
        {
            std::vector<bool> held(controls::PAD_INPUT_COUNT, false);
            for (SDL_Gamepad* gp : g_gamepads)
                for (int in = 0; in < controls::PAD_INPUT_COUNT; in++)
                    if (Down(gp, in))
                        held[in] = true;
            return held;
        }

        void StartCapture(int item, bool key)
        {
            g_capture = item;
            g_captureKey = key;
            if (!key)
            {
                if (!g_sdl)
                {
                    g_capture = -1;
                    MessageBoxW(g_window, L"Controllers couldn't be read here (SDL didn't start).", L"Controls", MB_OK | MB_ICONWARNING);
                    return;
                }
                SDL_PumpEvents();
                OpenGamepads();
                SDL_UpdateGamepads();
                g_heldAtStart = HeldNow();
                if (g_gamepads.empty())
                {
                    g_capture = -1;
                    MessageBoxW(g_window, L"No controller is connected. Connect one, then click the box again.", L"Controls", MB_OK | MB_ICONINFORMATION);
                    return;
                }
            }
            Show();
        }

        void PollCapture()
        {
            if (g_capture < 0 || g_captureKey || !g_sdl)
                return;
            SDL_PumpEvents();
            SDL_UpdateGamepads();
            std::vector<bool> held = HeldNow();
            for (int in = 0; in < controls::PAD_INPUT_COUNT; in++)
            {
                if (held[in] && !g_heldAtStart[in])
                {
                    PadOf(g_capture) = controls::PadInputId(in);
                    g_capture = -1;
                    Show();
                    return;
                }
                if (!held[in])
                    g_heldAtStart[in] = false; // Released: pressing it again counts.
            }
        }

        void Defaults()
        {
            for (int i = 0; i < 16; i++)
            {
                g_settings->keys[i] = controls::DefaultKeys(i);
                g_settings->pad[i] = controls::DefaultPad(i);
            }
            for (int h = 0; h < controls::HOTKEY_COUNT; h++)
            {
                g_settings->hotkeyKeys[h] = controls::DefaultHotkeyKeys(h);
                g_settings->hotkeyPad[h] = controls::DefaultHotkeyPad(h);
            }
            g_capture = -1;
            Show();
        }

        void Build()
        {
            int y = g_form.HeaderHeight() + 18;
            const int col1 = 34, col2 = 466, colW = 400;
            const int labelW = 140, boxW = (colW - labelW - 16) / 2;
            auto row = [&](int item, int x, int yy, const std::wstring& label) {
                g_form.AddLabel(x, yy, labelW, 28, label, theme::TEXT);
                g_keyButtons[item] = g_form.AddButton(ID_KEY + item, x + labelW, yy, boxW, 28, L"");
                g_padButtons[item] = g_form.AddButton(ID_PAD + item, x + labelW + boxW + 8, yy, boxW, 28, L"");
            };
            auto heads = [&](int x, int yy) {
                g_form.AddLabel(x + labelW, yy, boxW, 20, L"Keyboard", theme::DIM, theme::Font::Small);
                g_form.AddLabel(x + labelW + boxW + 8, yy, boxW, 20, L"Controller", theme::DIM, theme::Font::Small);
            };

            g_form.AddSection(col1, y, col2 + colW - col1, ROWS * ROW_H + 58, L"The game's buttons (PlayStation names)");
            heads(col1, y + 28);
            heads(col2, y + 28);
            for (int i = 0; i < controls::PS_BUTTONS; i++)
            {
                int bit = ORDER[i];
                int x = i < ROWS ? col1 : col2, yy = y + 50 + (i % ROWS) * ROW_H;
                row(bit, x, yy, Widen(controls::PsButtonName(bit)));
            }
            y += ROWS * ROW_H + 58 + 18;
            int hotRows = (controls::HOTKEY_COUNT + 1) / 2;
            g_form.AddSection(col1, y, col2 + colW - col1, hotRows * ROW_H + 58, L"Hotkeys");
            heads(col1, y + 28);
            heads(col2, y + 28);
            for (int h = 0; h < controls::HOTKEY_COUNT; h++)
            {
                int x = h < hotRows ? col1 : col2, yy = y + 50 + (h % hotRows) * ROW_H;
                row(16 + h, x, yy, Widen(controls::HotkeyName(h)));
            }
            y += hotRows * ROW_H + 58 + 14;
            g_form.AddLabel(col1, y, 500, 40, L"Click a box, then press a key or a controller button (sticks and triggers work too). Escape clears the box.",
                theme::DIM, theme::Font::Small, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
            g_form.AddButton(ID_DEFAULTS, col2 + colW - 300, y, 150, 34, L"Default controls");
            g_form.AddButton(ID_DONE, col2 + colW - 140, y, 140, 34, L"Done", true);
        }

        LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
        {
            LRESULT result;
            if (g_form.Handle(message, wParam, lParam, result))
                return result;
            switch (message)
            {
            case WM_COMMAND:
            {
                int id = LOWORD(wParam);
                if (id >= ID_KEY && id < ID_KEY + ITEMS)
                    StartCapture(id - ID_KEY, true);
                else if (id >= ID_PAD && id < ID_PAD + ITEMS)
                    StartCapture(id - ID_PAD, false);
                else if (id == ID_DEFAULTS)
                    Defaults();
                else if (id == ID_DONE)
                    DestroyWindow(window);
                return 0;
            }
            case WM_TIMER:
                PollCapture();
                return 0;
            case WM_CTLCOLORSTATIC:
            {
                HDC dc = HDC(wParam);
                SetTextColor(dc, theme::TEXT);
                SetBkMode(dc, TRANSPARENT);
                static HBRUSH brush = CreateSolidBrush(RGB(255, 250, 252));
                return LRESULT(brush);
            }
            case WM_DESTROY:
                KillTimer(window, TIMER);
                g_open = false;
                return 0;
            }
            return DefWindowProcW(window, message, wParam, lParam);
        }
    }

    // SDL's names for the keys people use.
    std::string KeyName(UINT vk, LPARAM lParam)
    {
        bool extended = (lParam >> 24) & 1;
        if (vk >= 'A' && vk <= 'Z')
            return std::string(1, char(vk));
        if (vk >= '0' && vk <= '9')
            return std::string(1, char(vk));
        if (vk >= VK_F1 && vk <= VK_F12)
            return "F" + std::to_string(vk - VK_F1 + 1);
        if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
            return "Keypad " + std::to_string(vk - VK_NUMPAD0);
        switch (vk)
        {
        case VK_RETURN: return extended ? "Keypad Enter" : "Return";
        case VK_BACK: return "Backspace";
        case VK_TAB: return "Tab";
        case VK_SPACE: return "Space";
        case VK_UP: return "Up";
        case VK_DOWN: return "Down";
        case VK_LEFT: return "Left";
        case VK_RIGHT: return "Right";
        case VK_SHIFT: return ((lParam >> 16) & 0xFF) == 0x36 ? "Right Shift" : "Left Shift";
        case VK_CONTROL: return extended ? "Right Ctrl" : "Left Ctrl";
        case VK_MENU: return extended ? "Right Alt" : "Left Alt";
        case VK_INSERT: return "Insert";
        case VK_DELETE: return "Delete";
        case VK_HOME: return "Home";
        case VK_END: return "End";
        case VK_PRIOR: return "PageUp";
        case VK_NEXT: return "PageDown";
        case VK_OEM_COMMA: return ",";
        case VK_OEM_PERIOD: return ".";
        case VK_OEM_2: return "/";
        case VK_OEM_1: return ";";
        case VK_OEM_7: return "'";
        case VK_OEM_4: return "[";
        case VK_OEM_6: return "]";
        case VK_OEM_MINUS: return "-";
        case VK_OEM_PLUS: return "=";
        case VK_OEM_5: return "\\";
        case VK_OEM_3: return "`";
        case VK_ADD: return "Keypad +";
        case VK_SUBTRACT: return "Keypad -";
        case VK_MULTIPLY: return "Keypad *";
        case VK_DIVIDE: return "Keypad /";
        }
        return "";
    }

    void Run(HWND owner, host::Settings& settings)
    {
        g_settings = &settings;
        if (!g_sdl)
        {
            // There is no SDL window here, so SDL would think the program is in the background and ignore the
            // controllers.
            SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
            g_sdl = SDL_Init(SDL_INIT_GAMEPAD);
        }
        OpenGamepads();

        static bool registered;
        HINSTANCE instance = GetModuleHandleW(nullptr);
        if (!registered)
        {
            WNDCLASSW wc{};
            wc.lpfnWndProc = Proc;
            wc.hInstance = instance;
            wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
            wc.hIcon = theme::LoadAppIcon(32);
            wc.lpszClassName = L"MewControls";
            RegisterClassW(&wc);
            registered = true;
        }
        g_form = theme::Form();
        int hotRows = (controls::HOTKEY_COUNT + 1) / 2;
        // Header, the two sections, the bottom row.
        int height = g_form.HeaderHeight() + 18 + ROWS * ROW_H + 58 + 18 + hotRows * ROW_H + 58 + 14 + 34 + 24;
        RECT r{ 0, 0, WIDTH, height };
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        AdjustWindowRect(&r, style, FALSE);
        RECT o;
        GetWindowRect(owner, &o);
        g_window = CreateWindowExW(0, L"MewControls", L"Tokyo Mew Mew - Controls", style, o.left + 20, o.top + 20, r.right - r.left, r.bottom - r.top, owner,
            nullptr, instance, nullptr);
        g_form.Attach(g_window, WIDTH, height, L"Controls", L"Keyboard keys and controller buttons for the game and the hotkeys");
        Build();
        Show();
        SetTimer(g_window, TIMER, 16, nullptr);
        EnableWindow(owner, FALSE);
        ShowWindow(g_window, getenv("MEW_OFFSCREEN") ? SW_SHOWNOACTIVATE : SW_SHOW);
        g_open = true;

        MSG msg;
        while (g_open)
        {
            BOOL got = GetMessageW(&msg, nullptr, 0, 0);
            if (got <= 0)
            {
                PostQuitMessage(got == 0 ? int(msg.wParam) : 0);
                break;
            }
            if (g_capture >= 0 && (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN))
            {
                if (msg.wParam == VK_ESCAPE)
                {
                    (g_captureKey ? KeysOf(g_capture) : PadOf(g_capture)).clear();
                    g_capture = -1;
                    Show();
                    continue;
                }
                if (g_captureKey)
                {
                    std::string name = KeyName(UINT(msg.wParam), msg.lParam);
                    if (!name.empty())
                    {
                        KeysOf(g_capture) = name;
                        g_capture = -1;
                        Show();
                    }
                    continue;
                }
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        g_capture = -1;
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
        for (SDL_Gamepad* gp : g_gamepads)
            SDL_CloseGamepad(gp);
        g_gamepads.clear();
    }
}
