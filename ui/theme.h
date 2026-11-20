#pragma once

// The look shared by the launcher and Setup: soft pink with strawberry and berry accents, white fields. Everything
// is drawn from code and the fonts Windows has; the only pictures shown are ones Setup took from the player's own
// copy of the game (the logo), and those are optional.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <filesystem>
#include <string>
#include <vector>

namespace theme
{
    constexpr COLORREF BACKGROUND = RGB(255, 240, 246);
    constexpr COLORREF FIELD = RGB(255, 255, 255);
    constexpr COLORREF PINK = RGB(232, 69, 139);      // Strawberry pink: buttons, headings.
    constexpr COLORREF BERRY = RGB(176, 36, 94);      // Pressed, strong lines.
    constexpr COLORREF SOFT = RGB(247, 182, 210);     // Lines, unlit things.
    constexpr COLORREF BLUSH = RGB(255, 222, 235);    // Hover fill.
    constexpr COLORREF TEXT = RGB(74, 21, 53);
    constexpr COLORREF DIM = RGB(150, 92, 122);
    constexpr COLORREF GOOD = RGB(46, 150, 90);
    constexpr COLORREF BAD = RGB(211, 47, 47);
    constexpr COLORREF WARNING = RGB(214, 140, 0);

    enum class Font
    {
        Title,   // The big heading.
        Section, // Headings of sections and buttons.
        Body,
        Small,
    };

    // The program's icon: the one Setup took from the game (assets\icon.ico next to the program), else one made from
    // code (a heart).
    HICON LoadAppIcon(int size);

    // One window's drawing and its controls. The window passes its messages to Handle first.
    class Form
    {
    public:
        void Attach(HWND window, int width, int height, const wchar_t* title, const wchar_t* subtitle);
        bool Handle(UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result);
        // A picture for the header (the game's logo, from Setup). Returns whether it loaded.
        bool SetBanner(const std::filesystem::path& png);

        int AddLabel(int x, int y, int width, int height, const std::wstring& text, COLORREF color = TEXT, Font font = Font::Body,
            UINT format = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        void SetLabel(int label, const std::wstring& text, COLORREF color);
        void AddSection(int x, int y, int width, int height, const wchar_t* title);

        HWND AddCombo(int id, int x, int y, int width, const wchar_t* const* items, size_t count, int selected);
        HWND AddEdit(int id, int x, int y, int width, const std::wstring& text);
        HWND AddButton(int id, int x, int y, int width, int height, const wchar_t* text, bool primary = false);
        HWND AddProgress(int id, int x, int y, int width, int height);
        HWND AddLog(int id, int x, int y, int width, int height);
        int HeaderHeight() const;

    private:
        struct Label
        {
            RECT rect;
            std::wstring text;
            COLORREF color;
            Font font;
            UINT format;
        };
        struct Section
        {
            RECT rect;
            std::wstring title;
        };

        void RenderBackground();
        void Render();
        void Invalidate();

        HWND m_window{};
        int m_width{}, m_height{};
        std::wstring m_title, m_subtitle;
        std::vector<Label> m_labels;
        std::vector<Section> m_sections;
        std::vector<RECT> m_fields;
        HDC m_backgroundDc{}, m_canvasDc{};
        HBITMAP m_backgroundBitmap{}, m_canvasBitmap{};
        HBITMAP m_banner{};
        int m_bannerWidth{}, m_bannerHeight{};
        bool m_stale{ true };
    };

    // The progress control: 0 to 1000.
    void SetProgress(HWND progress, int value);

    // Loads a PNG into a 32 bit premultiplied DIB (GDI+).
    HBITMAP LoadPng(const std::filesystem::path& path, int& width, int& height);
    std::filesystem::path ProgramFolder();
}
