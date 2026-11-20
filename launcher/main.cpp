// The launcher: the game's settings and Play. It reads and writes settings.ini next to the game.
#include "theme.h"
#include "host/settings.h"
#include "../common/ini.h"
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <algorithm>
#include <filesystem>
#include <string>

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")

namespace fs = std::filesystem;

namespace
{
    constexpr int WIDTH = 900;
    int HEIGHT = 760;

    enum Control
    {
        ID_FULLSCREEN = 100, ID_WINDOW, ID_ASPECT, ID_FILTER, ID_INTEGER, ID_VSYNC,
        ID_SCALE, ID_COLOR, ID_WIDE3D,
        ID_VOLUME, ID_INTERP, ID_REVERB,
        ID_LANGUAGE, ID_LOADING, ID_CPU, ID_FPS,
        ID_DISC, ID_BROWSE, ID_PLAY, ID_SAVE, ID_DEFAULTS, ID_RESET_KEYS,
        ID_KEY0 = 200, // 16 key buttons
    };

    theme::Form g_form;
    HWND g_window;
    HWND g_controls[ID_FPS + 1];
    HWND g_disc, g_keys[16];
    int g_status;
    host::Settings g_settings;
    fs::path g_folder, g_settingsPath, g_gamePath;
    int g_capturing = -1;
    int g_contentBottom;

    // Values each list stands for.
    const wchar_t* ON_OFF[] = { L"Off", L"On" };
    const wchar_t* MODES[] = { L"In a window", L"Full screen" };
    const wchar_t* WINDOW_SIZES[] = { L"1x (320 x 240)", L"2x (640 x 480)", L"3x (960 x 720)", L"4x (1280 x 960)", L"5x (1600 x 1200)", L"6x (1920 x 1440)" };
    const wchar_t* ASPECTS[] = { L"Original 4:3", L"Widescreen 16:9", L"Stretch to the window" };
    const wchar_t* FILTERS[] = { L"Sharp (crisp pixels, smooth edges)", L"Smooth", L"Pixels (nearest)", L"CRT scanlines" };
    const wchar_t* SCALES[] = { L"1x native (as the console)", L"2x", L"3x", L"4x", L"5x", L"6x", L"8x" };
    const int SCALE_VALUES[] = { 1, 2, 3, 4, 5, 6, 8 };
    const wchar_t* COLORS[] = { L"Original (dithered 15 bit)", L"True color (smooth gradients)" };
    const wchar_t* VOLUMES[] = { L"100%", L"90%", L"80%", L"70%", L"60%", L"50%", L"40%", L"30%", L"20%", L"10%", L"Muted" };
    const wchar_t* INTERPOLATIONS[] = { L"Original (soft)", L"Sharper (cubic)", L"Linear" };
    const wchar_t* LANGUAGES[] = { L"English", L"Japanese (original)" };
    const wchar_t* LOADINGS[] = { L"As the console", L"2x faster", L"4x faster", L"8x faster" };
    const int LOADING_VALUES[] = { 1, 2, 4, 8 };
    const wchar_t* CPUS[] = { L"100% (as the console)", L"150%", L"200%", L"300%" };
    const int CPU_VALUES[] = { 100, 150, 200, 300 };

    template <size_t N>
    int IndexOf(const int (&values)[N], int v)
    {
        for (size_t i = 0; i < N; i++)
            if (values[i] == v)
                return int(i);
        return 0;
    }

    std::wstring Widen(const std::string& s)
    {
        if (s.empty())
            return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
        std::wstring w(size_t(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
        return w;
    }

    std::string Narrow(const std::wstring& w)
    {
        if (w.empty())
            return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(size_t(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
        return s;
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
        case VK_ESCAPE: return "Escape";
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

    void ShowKeys()
    {
        for (int i = 0; i < 16; i++)
        {
            std::wstring text = g_capturing == i ? L"Press a key..." : Widen(g_settings.keys[i]);
            if (text.empty())
                text = L"(none)";
            SetWindowTextW(g_keys[i], text.c_str());
            InvalidateRect(g_keys[i], nullptr, FALSE);
        }
    }

    void Status(const std::wstring& text, COLORREF color = theme::DIM) { g_form.SetLabel(g_status, text, color); }

    void ShowDisc()
    {
        std::wstring text = g_gamePath.empty() ? L"No disc image chosen yet" : g_gamePath.filename().wstring();
        SetWindowTextW(g_disc, text.c_str());
    }

    int Get(int id) { return int(SendMessageW(g_controls[id], CB_GETCURSEL, 0, 0)); }

    void FromControls()
    {
        g_settings.fullscreen = Get(ID_FULLSCREEN) == 1;
        g_settings.windowScale = Get(ID_WINDOW) + 1;
        g_settings.aspect = host::Aspect(Get(ID_ASPECT));
        g_settings.filter = host::Filter(Get(ID_FILTER));
        g_settings.integerScale = Get(ID_INTEGER) == 1;
        g_settings.vsync = Get(ID_VSYNC) == 1;
        g_settings.renderScale = SCALE_VALUES[std::clamp(Get(ID_SCALE), 0, 6)];
        g_settings.trueColor = Get(ID_COLOR) == 1;
        g_settings.widescreenHack = Get(ID_WIDE3D) == 1;
        g_settings.volume = 100 - Get(ID_VOLUME) * 10;
        g_settings.interpolation = Get(ID_INTERP);
        g_settings.reverb = Get(ID_REVERB) == 1;
        g_settings.english = Get(ID_LANGUAGE) == 0;
        g_settings.fastLoading = LOADING_VALUES[std::clamp(Get(ID_LOADING), 0, 3)];
        g_settings.cpuSpeed = CPU_VALUES[std::clamp(Get(ID_CPU), 0, 3)];
        g_settings.showFps = Get(ID_FPS) == 1;
    }

    void ToControls()
    {
        auto set = [](int id, int v) { SendMessageW(g_controls[id], CB_SETCURSEL, v, 0); };
        set(ID_FULLSCREEN, g_settings.fullscreen);
        set(ID_WINDOW, std::clamp(g_settings.windowScale, 1, 6) - 1);
        set(ID_ASPECT, int(g_settings.aspect));
        set(ID_FILTER, int(g_settings.filter));
        set(ID_INTEGER, g_settings.integerScale);
        set(ID_VSYNC, g_settings.vsync);
        set(ID_SCALE, IndexOf(SCALE_VALUES, g_settings.renderScale));
        set(ID_COLOR, g_settings.trueColor);
        set(ID_WIDE3D, g_settings.widescreenHack);
        set(ID_VOLUME, (100 - std::clamp(g_settings.volume, 0, 100)) / 10);
        set(ID_INTERP, g_settings.interpolation);
        set(ID_REVERB, g_settings.reverb);
        set(ID_LANGUAGE, g_settings.english ? 0 : 1);
        set(ID_LOADING, IndexOf(LOADING_VALUES, g_settings.fastLoading));
        set(ID_CPU, IndexOf(CPU_VALUES, g_settings.cpuSpeed));
        set(ID_FPS, g_settings.showFps);
        EnableWindow(g_controls[ID_WIDE3D], g_settings.aspect == host::Aspect::Widescreen);
        ShowKeys();
    }

    void Save()
    {
        FromControls();
        g_settings.Save(g_settingsPath);
        ini::File f;
        f.Load(g_settingsPath);
        f.Set("Game", "Disc", Narrow(g_gamePath.wstring()));
        f.Save(g_settingsPath);
        Status(L"Saved.", theme::GOOD);
    }

    void Browse()
    {
        wchar_t file[MAX_PATH * 4] = {};
        OPENFILENAMEW ofn{ sizeof(ofn) };
        ofn.hwndOwner = g_window;
        ofn.lpstrFilter = L"PlayStation disc image (*.cue, *.bin)\0*.cue;*.bin\0All files\0*.*\0";
        ofn.lpstrFile = file;
        ofn.nMaxFile = DWORD(std::size(file));
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        ofn.lpstrTitle = L"Your copy of Tokyo Mew Mew (the .cue file)";
        if (GetOpenFileNameW(&ofn))
        {
            g_gamePath = file;
            ShowDisc();
            Save();
        }
    }

    void Play()
    {
        Save();
        fs::path game = g_folder / "TokyoMewMew.exe";
        if (!fs::exists(game))
        {
            Status(L"TokyoMewMew.exe isn't next to the launcher. Run Setup to build the game first.", theme::BAD);
            return;
        }
        if (g_gamePath.empty() || !fs::exists(g_gamePath))
        {
            Status(L"Choose your disc image (the .cue file) first.", theme::BAD);
            Browse();
            if (g_gamePath.empty())
                return;
        }
        std::wstring command = L"\"" + game.wstring() + L"\" --settings \"" + g_settingsPath.wstring() + L"\" --game \"" + g_gamePath.wstring() + L"\"";
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, g_folder.c_str(), &si, &pi))
        {
            Status(L"The game didn't start (error " + std::to_wstring(GetLastError()) + L").", theme::BAD);
            return;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        PostQuitMessage(0);
    }

    void Build()
    {
        int top = g_form.HeaderHeight() + 22;
        const int col1 = 34, col2 = 466, colW = 400, labelW = 150, fieldX = 160, fieldW = colW - 160;
        auto combo = [&](int id, int x, int y, const wchar_t* label, const wchar_t* const* items, size_t n) {
            g_form.AddLabel(x, y, labelW, 28, label, theme::TEXT);
            g_controls[id] = g_form.AddCombo(id, x + fieldX, y, fieldW, items, n, 0);
        };

        // Left column: display and graphics.
        int y = top;
        g_form.AddSection(col1, y, colW, 6 * 34 + 30, L"Display");
        y += 32;
        combo(ID_FULLSCREEN, col1, y, L"Mode", MODES, 2); y += 34;
        combo(ID_WINDOW, col1, y, L"Window size", WINDOW_SIZES, 6); y += 34;
        combo(ID_ASPECT, col1, y, L"Aspect ratio", ASPECTS, 3); y += 34;
        combo(ID_FILTER, col1, y, L"Screen filter", FILTERS, 4); y += 34;
        combo(ID_INTEGER, col1, y, L"Whole number scaling", ON_OFF, 2); y += 34;
        combo(ID_VSYNC, col1, y, L"V-Sync", ON_OFF, 2); y += 34;
        y += 22;
        g_form.AddSection(col1, y, colW, 3 * 34 + 30, L"Graphics");
        y += 32;
        combo(ID_SCALE, col1, y, L"Resolution", SCALES, 7); y += 34;
        combo(ID_COLOR, col1, y, L"Color", COLORS, 2); y += 34;
        combo(ID_WIDE3D, col1, y, L"Widescreen 3D", ON_OFF, 2); y += 34;
        int leftBottom = y;

        // Right column: sound, game, controls.
        y = top;
        g_form.AddSection(col2, y, colW, 3 * 34 + 30, L"Sound");
        y += 32;
        combo(ID_VOLUME, col2, y, L"Volume", VOLUMES, 11); y += 34;
        combo(ID_INTERP, col2, y, L"Sound filter", INTERPOLATIONS, 3); y += 34;
        combo(ID_REVERB, col2, y, L"Reverb", ON_OFF, 2); y += 34;
        y += 22;
        g_form.AddSection(col2, y, colW, 4 * 34 + 30, L"Game");
        y += 32;
        combo(ID_LANGUAGE, col2, y, L"Language", LANGUAGES, 2); y += 34;
        combo(ID_LOADING, col2, y, L"Loading", LOADINGS, 4); y += 34;
        combo(ID_CPU, col2, y, L"Game speed headroom", CPUS, 4); y += 34;
        combo(ID_FPS, col2, y, L"Frame rate in title", ON_OFF, 2); y += 34;

        // Keyboard: four columns of buttons across the bottom.
        y = std::max(leftBottom, y) + 22;
        int keysTop = y;
        const int rows = 4, columnWidth = (col2 + colW - col1) / 4;
        g_form.AddSection(col1, y, col2 + colW - col1, rows * 30 + 64, L"Keyboard (controllers work as they are: Xbox, PlayStation, Switch and others)");
        y += 32;
        for (int i = 0; i < 16; i++)
        {
            int column = i / rows, row = i % rows;
            int x = col1 + column * columnWidth;
            int yy = y + row * 30;
            g_form.AddLabel(x, yy, 70, 26, Widen(host::ButtonName(i)), theme::TEXT);
            g_keys[i] = g_form.AddButton(ID_KEY0 + i, x + 72, yy, columnWidth - 84, 26, L"");
        }
        g_form.AddButton(ID_RESET_KEYS, col2 + colW - 150, y + rows * 30 + 2, 150, 28, L"Default keys");
        g_form.AddLabel(col1, y + rows * 30 + 2, 640, 28, L"Click a button, then press the key. In the game: Tab fast forwards, F11 is full screen, F12 takes a screenshot.",
            theme::DIM, theme::Font::Small);

        // Bottom: the disc, status and the main buttons.
        y = keysTop + rows * 30 + 64 + 26;
        g_form.AddLabel(col1, y, 90, 28, L"Your disc", theme::TEXT);
        g_disc = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_PATHELLIPSIS | SS_CENTERIMAGE, col1 + 92, y + 2, 420, 24, g_window, nullptr, nullptr, nullptr);
        SendMessageW(g_disc, WM_SETFONT, SendMessageW(g_controls[ID_FULLSCREEN], WM_GETFONT, 0, 0), TRUE);
        g_form.AddButton(ID_BROWSE, col1 + 520, y, 110, 28, L"Change...");
        y += 40;
        g_status = g_form.AddLabel(col1, y, 420, 34, L"", theme::DIM);
        g_form.AddButton(ID_SAVE, col2 + colW - 300, y, 130, 38, L"Save");
        g_form.AddButton(ID_PLAY, col2 + colW - 160, y, 160, 38, L"Play", true);
        g_contentBottom = y + 38 + 22;
    }

    LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        LRESULT result;
        if (g_form.Handle(message, wParam, lParam, result))
            return result;
        switch (message)
        {
        case WM_COMMAND:
        {
            int id = LOWORD(wParam);
            if (HIWORD(wParam) == CBN_SELCHANGE)
            {
                if (id == ID_ASPECT)
                    EnableWindow(g_controls[ID_WIDE3D], Get(ID_ASPECT) == int(host::Aspect::Widescreen));
                Status(L"Changes are saved when you press Save or Play.");
                return 0;
            }
            if (id >= ID_KEY0 && id < ID_KEY0 + 16)
            {
                g_capturing = id - ID_KEY0;
                ShowKeys();
                return 0;
            }
            switch (id)
            {
            case ID_PLAY: Play(); return 0;
            case ID_SAVE: Save(); return 0;
            case ID_BROWSE: Browse(); return 0;
            case ID_RESET_KEYS:
                for (int i = 0; i < 16; i++)
                    g_settings.keys[i] = host::DefaultKey(i);
                g_capturing = -1;
                ShowKeys();
                return 0;
            }
            break;
        }
        case WM_CTLCOLORSTATIC:
        {
            HDC dc = HDC(wParam);
            SetTextColor(dc, theme::TEXT);
            SetBkMode(dc, TRANSPARENT);
            static HBRUSH brush = CreateSolidBrush(RGB(255, 250, 252));
            return LRESULT(brush);
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);

    g_folder = theme::ProgramFolder();
    g_settingsPath = g_folder / "settings.ini";
    g_settings.Load(g_settingsPath);
    {
        ini::File f;
        f.Load(g_settingsPath);
        std::string disc = f.Get("Game", "Disc");
        if (!disc.empty())
            g_gamePath = fs::path(Widen(disc));
    }

    WNDCLASSW wc{};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = theme::LoadAppIcon(32);
    wc.lpszClassName = L"MewLauncher";
    RegisterClassW(&wc);

    bool banner = fs::exists(g_folder / "assets" / "logo.png");
    HEIGHT = banner ? 880 : 840;
    RECT r{ 0, 0, WIDTH, HEIGHT };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&r, style, FALSE);
    g_window = CreateWindowExW(0, wc.lpszClassName, L"Tokyo Mew Mew - Launcher", style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr,
        nullptr, instance, nullptr);
    SendMessageW(g_window, WM_SETICON, ICON_BIG, LPARAM(theme::LoadAppIcon(48)));
    SendMessageW(g_window, WM_SETICON, ICON_SMALL, LPARAM(theme::LoadAppIcon(16)));
    g_form.Attach(g_window, WIDTH, HEIGHT, L"Tokyo Mew Mew", L"Toujou! Shin Mew Mew - Minna Issho ni Gohoushi Suru Nyan - in English, on PC");
    if (banner)
        g_form.SetBanner(g_folder / "assets" / "logo.png");
    Build();
    ToControls();
    ShowDisc();
    if (!fs::exists(g_folder / "TokyoMewMew.exe"))
        Status(L"The game hasn't been built yet: run Setup.", theme::WARNING);
    else
        Status(L"Ready. Press Play.", theme::GOOD);
    ShowWindow(g_window, show);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0))
    {
        if (g_capturing >= 0 && (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN))
        {
            std::string name = KeyName(UINT(msg.wParam), msg.lParam);
            if (!name.empty())
            {
                g_settings.keys[g_capturing] = name;
                g_capturing = -1;
                ShowKeys();
            }
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
