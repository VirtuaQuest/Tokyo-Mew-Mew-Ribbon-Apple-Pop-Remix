#include "theme.h"
#include <commctrl.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "msimg32.lib")

namespace theme
{
    namespace
    {
        constexpr int ITEM_HEIGHT = 24;
        constexpr int FIELD_HEIGHT = 28;
        constexpr int HEADER_TEXT = 92;
        constexpr int HEADER_BANNER = 132;

        HFONT g_fonts[4];
        HBRUSH g_fieldBrush;
        ULONG_PTR g_gdiplus;

        int CALLBACK FontExists(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM found)
        {
            *reinterpret_cast<bool*>(found) = true;
            return 0;
        }

        bool HasFont(const wchar_t* name)
        {
            LOGFONTW wanted{};
            wanted.lfCharSet = DEFAULT_CHARSET;
            wcsncpy_s(wanted.lfFaceName, name, _TRUNCATE);
            bool found = false;
            HDC dc = GetDC(nullptr);
            EnumFontFamiliesExW(dc, &wanted, FontExists, reinterpret_cast<LPARAM>(&found), 0);
            ReleaseDC(nullptr, dc);
            return found;
        }

        HFONT MakeFont(const wchar_t* name, int height, int weight)
        {
            return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH, name);
        }

        void InitFonts()
        {
            if (g_fonts[0] != nullptr)
                return;
            bool black = HasFont(L"Segoe UI Black");
            g_fonts[int(Font::Title)] = black ? MakeFont(L"Segoe UI Black", 40, FW_BLACK) : MakeFont(L"Arial Black", 36, FW_BLACK);
            g_fonts[int(Font::Section)] = MakeFont(L"Segoe UI Semibold", 15, FW_SEMIBOLD);
            g_fonts[int(Font::Body)] = MakeFont(L"Segoe UI", 14, FW_NORMAL);
            g_fonts[int(Font::Small)] = MakeFont(L"Segoe UI", 12, FW_NORMAL);
            g_fieldBrush = CreateSolidBrush(FIELD);
        }

        void StartGdiplus()
        {
            if (g_gdiplus)
                return;
            Gdiplus::GdiplusStartupInput input;
            Gdiplus::GdiplusStartup(&g_gdiplus, &input, nullptr);
        }

        HFONT GetFont(Font font) { return g_fonts[int(font)]; }

        void FillSolid(HDC dc, const RECT& rect, COLORREF color)
        {
            SetDCBrushColor(dc, color);
            FillRect(dc, &rect, HBRUSH(GetStockObject(DC_BRUSH)));
        }

        void Outline(HDC dc, const RECT& rect, COLORREF color)
        {
            FillSolid(dc, { rect.left, rect.top, rect.right, rect.top + 1 }, color);
            FillSolid(dc, { rect.left, rect.bottom - 1, rect.right, rect.bottom }, color);
            FillSolid(dc, { rect.left, rect.top, rect.left + 1, rect.bottom }, color);
            FillSolid(dc, { rect.right - 1, rect.top, rect.right, rect.bottom }, color);
        }

        // A rounded box (GDI+, antialiased).
        void RoundBox(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF line, float lineWidth = 1.0f)
        {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            Gdiplus::GraphicsPath path;
            float x = float(r.left) + 0.5f, y = float(r.top) + 0.5f, w = float(r.right - r.left) - 1.0f, h = float(r.bottom - r.top) - 1.0f;
            float d = float(radius * 2);
            path.AddArc(x, y, d, d, 180, 90);
            path.AddArc(x + w - d, y, d, d, 270, 90);
            path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
            path.AddArc(x, y + h - d, d, d, 90, 90);
            path.CloseFigure();
            Gdiplus::SolidBrush brush(Gdiplus::Color(255, GetRValue(fill), GetGValue(fill), GetBValue(fill)));
            g.FillPath(&brush, &path);
            if (lineWidth > 0)
            {
                Gdiplus::Pen pen(Gdiplus::Color(255, GetRValue(line), GetGValue(line), GetBValue(line)), lineWidth);
                g.DrawPath(&pen, &path);
            }
        }

        void DrawTextIn(HDC dc, const std::wstring& text, RECT rect, COLORREF color, Font font, UINT format)
        {
            SelectObject(dc, GetFont(font));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, color);
            DrawTextW(dc, text.c_str(), int(text.size()), &rect, format);
        }

        // A heart centred on (cx, cy), of a given size, as a polygon.
        void Heart(Gdiplus::Graphics& g, float cx, float cy, float size, const Gdiplus::Color& color)
        {
            Gdiplus::PointF points[64];
            for (int i = 0; i < 64; i++)
            {
                double t = i / 64.0 * 2 * 3.14159265;
                double x = 16 * std::pow(std::sin(t), 3);
                double y = 13 * std::cos(t) - 5 * std::cos(2 * t) - 2 * std::cos(3 * t) - std::cos(4 * t);
                points[i] = Gdiplus::PointF(float(cx + x * size / 32.0), float(cy - y * size / 32.0));
            }
            Gdiplus::SolidBrush brush(color);
            g.FillPolygon(&brush, points, 64);
        }

        // A four pointed sparkle.
        void Sparkle(Gdiplus::Graphics& g, float cx, float cy, float size, const Gdiplus::Color& color)
        {
            Gdiplus::PointF p[8];
            for (int i = 0; i < 8; i++)
            {
                double angle = i * 3.14159265 / 4;
                double radius = (i % 2 == 0) ? size : size * 0.22;
                p[i] = Gdiplus::PointF(float(cx + radius * std::sin(angle)), float(cy - radius * std::cos(angle)));
            }
            Gdiplus::SolidBrush brush(color);
            g.FillPolygon(&brush, p, 8);
        }

        // ---- The button ----

        LRESULT CALLBACK ButtonProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR)
        {
            if (message == WM_MOUSEMOVE && GetPropW(window, L"hover") == nullptr)
            {
                SetPropW(window, L"hover", HANDLE(1));
                TRACKMOUSEEVENT track{ sizeof(track), TME_LEAVE, window };
                TrackMouseEvent(&track);
                InvalidateRect(window, nullptr, FALSE);
            }
            else if (message == WM_MOUSELEAVE)
            {
                RemovePropW(window, L"hover");
                InvalidateRect(window, nullptr, FALSE);
            }
            else if (message == WM_NCDESTROY)
                RemovePropW(window, L"hover");
            return DefSubclassProc(window, message, wParam, lParam);
        }

        void DrawButton(const DRAWITEMSTRUCT& item)
        {
            HDC dc = item.hDC;
            RECT rect = item.rcItem;
            bool primary = GetPropW(item.hwndItem, L"primary") != nullptr;
            bool hover = GetPropW(item.hwndItem, L"hover") != nullptr;
            bool disabled = (item.itemState & ODS_DISABLED) != 0;
            bool pressed = (item.itemState & ODS_SELECTED) != 0;
            bool focused = (item.itemState & ODS_FOCUS) != 0;

            // The parent's background behind the rounded corners.
            HWND parent = GetParent(item.hwndItem);
            RECT inParent = rect;
            MapWindowPoints(item.hwndItem, parent, reinterpret_cast<POINT*>(&inParent), 2);
            FillSolid(dc, rect, BACKGROUND);
            if (HDC source = HDC(GetPropW(parent, L"canvas")))
                BitBlt(dc, 0, 0, rect.right, rect.bottom, source, inParent.left, inParent.top, SRCCOPY);

            COLORREF fill, ink, line;
            if (disabled)
            {
                fill = RGB(248, 236, 242);
                ink = SOFT;
                line = SOFT;
            }
            else if (primary)
            {
                fill = pressed ? BERRY : hover ? RGB(240, 96, 160) : PINK;
                ink = FIELD;
                line = BERRY;
            }
            else
            {
                fill = pressed ? SOFT : hover ? BLUSH : FIELD;
                ink = BERRY;
                line = hover ? PINK : SOFT;
            }
            RoundBox(dc, rect, (rect.bottom - rect.top) / 2, fill, line, focused ? 2.0f : 1.0f);

            wchar_t text[64];
            GetWindowTextW(item.hwndItem, text, int(std::size(text)));
            DrawTextIn(dc, text, rect, ink, Font::Section, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }

        // ---- The list of choices ----

        LRESULT CALLBACK ComboProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR)
        {
            switch (message)
            {
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT:
            {
                PAINTSTRUCT paint;
                HDC dc = BeginPaint(window, &paint);
                RECT rect;
                GetClientRect(window, &rect);
                bool focused = GetFocus() == window || SendMessageW(window, CB_GETDROPPEDSTATE, 0, 0) != 0;
                bool hover = GetPropW(window, L"hover") != nullptr;
                bool disabled = !IsWindowEnabled(window);

                HWND parent = GetParent(window);
                RECT inParent = rect;
                MapWindowPoints(window, parent, reinterpret_cast<POINT*>(&inParent), 2);
                FillSolid(dc, rect, BACKGROUND);
                if (HDC source = HDC(GetPropW(parent, L"canvas")))
                    BitBlt(dc, 0, 0, rect.right, rect.bottom, source, inParent.left, inParent.top, SRCCOPY);
                RoundBox(dc, rect, 6, disabled ? RGB(248, 236, 242) : FIELD, focused || hover ? PINK : SOFT, focused ? 1.6f : 1.0f);

                wchar_t text[128] = {};
                LRESULT selected = SendMessageW(window, CB_GETCURSEL, 0, 0);
                if (selected != CB_ERR && SendMessageW(window, CB_GETLBTEXTLEN, selected, 0) < LRESULT(std::size(text)))
                    SendMessageW(window, CB_GETLBTEXT, selected, reinterpret_cast<LPARAM>(text));
                RECT textRect{ rect.left + 10, rect.top, rect.right - 26, rect.bottom };
                DrawTextIn(dc, text, textRect, disabled ? DIM : TEXT, Font::Body, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

                // A small heart as the arrow.
                {
                    Gdiplus::Graphics g(dc);
                    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                    Heart(g, float(rect.right - 15), float((rect.top + rect.bottom) / 2 + 1), 11.0f, Gdiplus::Color(255, GetRValue(PINK), GetGValue(PINK), GetBValue(PINK)));
                }
                EndPaint(window, &paint);
                return 0;
            }
            case WM_MOUSEMOVE:
                if (GetPropW(window, L"hover") == nullptr)
                {
                    SetPropW(window, L"hover", HANDLE(1));
                    TRACKMOUSEEVENT track{ sizeof(track), TME_LEAVE, window };
                    TrackMouseEvent(&track);
                    InvalidateRect(window, nullptr, FALSE);
                }
                break;
            case WM_MOUSELEAVE:
                RemovePropW(window, L"hover");
                InvalidateRect(window, nullptr, FALSE);
                break;
            case WM_SETFOCUS:
            case WM_KILLFOCUS:
            case CB_SETCURSEL:
            case WM_ENABLE:
                InvalidateRect(window, nullptr, FALSE);
                break;
            case WM_NCDESTROY:
                RemovePropW(window, L"hover");
                break;
            }
            return DefSubclassProc(window, message, wParam, lParam);
        }

        void DrawComboItem(const DRAWITEMSTRUCT& item)
        {
            if (item.itemID == UINT(-1))
                return;
            bool selected = (item.itemState & ODS_SELECTED) != 0;
            FillSolid(item.hDC, item.rcItem, selected ? PINK : FIELD);
            wchar_t text[128] = {};
            if (SendMessageW(item.hwndItem, CB_GETLBTEXTLEN, item.itemID, 0) < LRESULT(std::size(text)))
                SendMessageW(item.hwndItem, CB_GETLBTEXT, item.itemID, reinterpret_cast<LPARAM>(text));
            RECT rect = item.rcItem;
            rect.left += 10;
            DrawTextIn(item.hDC, text, rect, selected ? FIELD : TEXT, Font::Body, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }

        // ---- The progress bar: a ribbon of hearts filling up ----

        LRESULT CALLBACK ProgressProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
        {
            switch (message)
            {
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT:
            {
                PAINTSTRUCT paint;
                HDC dc = BeginPaint(window, &paint);
                RECT rect;
                GetClientRect(window, &rect);
                int width = rect.right, height = rect.bottom;
                HDC memory = CreateCompatibleDC(dc);
                HBITMAP bitmap = CreateCompatibleBitmap(dc, width, height);
                HGDIOBJ old = SelectObject(memory, bitmap);
                FillSolid(memory, rect, BACKGROUND);
                HWND parent = GetParent(window);
                RECT inParent = rect;
                MapWindowPoints(window, parent, reinterpret_cast<POINT*>(&inParent), 2);
                if (HDC source = HDC(GetPropW(parent, L"canvas")))
                    BitBlt(memory, 0, 0, width, height, source, inParent.left, inParent.top, SRCCOPY);

                int value = int(GetWindowLongPtrW(window, GWLP_USERDATA));
                RoundBox(memory, rect, height / 2, FIELD, SOFT);
                int fillWidth = std::max(0, (width - 6) * value / 1000);
                if (fillWidth > height - 6)
                {
                    RECT fill{ 3, 3, 3 + fillWidth, height - 3 };
                    RoundBox(memory, fill, (height - 6) / 2, PINK, PINK, 0);
                }
                // Hearts along the bar: white on the filled part, pale on the rest.
                {
                    Gdiplus::Graphics g(memory);
                    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                    int count = std::max(1, (width - 20) / 28);
                    for (int i = 0; i < count; i++)
                    {
                        float x = 14.0f + (width - 28.0f) * (i + 0.5f) / count;
                        bool lit = x < 3 + fillWidth;
                        Heart(g, x, height / 2.0f + 1, float(height) * 0.55f,
                            lit ? Gdiplus::Color(230, 255, 255, 255) : Gdiplus::Color(255, 252, 214, 230));
                    }
                }
                BitBlt(dc, 0, 0, width, height, memory, 0, 0, SRCCOPY);
                SelectObject(memory, old);
                DeleteObject(bitmap);
                DeleteDC(memory);
                EndPaint(window, &paint);
                return 0;
            }
            }
            return DefWindowProcW(window, message, wParam, lParam);
        }

        const wchar_t* ProgressClass()
        {
            static const wchar_t* name = [] {
                WNDCLASSW windowClass{};
                windowClass.lpfnWndProc = ProgressProc;
                windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
                windowClass.lpszClassName = L"MewThemeProgress";
                RegisterClassW(&windowClass);
                return L"MewThemeProgress";
            }();
            return name;
        }

        HICON HeartIcon(int size)
        {
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(info.bmiHeader);
            info.bmiHeader.biWidth = size;
            info.bmiHeader.biHeight = -size;
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            void* bits;
            HBITMAP color = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
            {
                HDC dc = CreateCompatibleDC(nullptr);
                HGDIOBJ old = SelectObject(dc, color);
                memset(bits, 0, size_t(size) * size * 4);
                Gdiplus::Bitmap bmp(size, size, size * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
                Gdiplus::Graphics g(&bmp);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                Heart(g, size / 2.0f, size / 2.0f + size * 0.04f, size * 0.95f, Gdiplus::Color(255, 176, 36, 94));
                Heart(g, size / 2.0f, size / 2.0f + size * 0.02f, size * 0.80f, Gdiplus::Color(255, 232, 69, 139));
                Sparkle(g, size * 0.36f, size * 0.36f, size * 0.12f, Gdiplus::Color(255, 255, 255, 255));
                SelectObject(dc, old);
                DeleteDC(dc);
            }
            HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
            ICONINFO iconInfo{ TRUE, 0, 0, mask, color };
            HICON icon = CreateIconIndirect(&iconInfo);
            DeleteObject(mask);
            DeleteObject(color);
            return icon;
        }
    }

    std::filesystem::path ProgramFolder()
    {
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        return std::filesystem::path(path).parent_path();
    }

    HICON LoadAppIcon(int size)
    {
        StartGdiplus();
        std::filesystem::path ico = ProgramFolder() / "assets" / "icon.ico";
        if (HICON icon = HICON(LoadImageW(nullptr, ico.c_str(), IMAGE_ICON, size, size, LR_LOADFROMFILE)))
            return icon;
        // The resource built into the program, when Setup made one.
        if (HICON icon = HICON(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, 0)))
            return icon;
        return HeartIcon(size);
    }

    HBITMAP LoadPng(const std::filesystem::path& path, int& width, int& height)
    {
        StartGdiplus();
        Gdiplus::Bitmap image(path.c_str());
        if (image.GetLastStatus() != Gdiplus::Ok)
            return nullptr;
        width = int(image.GetWidth());
        height = int(image.GetHeight());
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits;
        HBITMAP dib = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        Gdiplus::Bitmap target(width, height, width * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
        Gdiplus::Graphics g(&target);
        g.DrawImage(&image, 0, 0, width, height);
        return dib;
    }

    void SetProgress(HWND progress, int value)
    {
        SetWindowLongPtrW(progress, GWLP_USERDATA, std::clamp(value, 0, 1000));
        InvalidateRect(progress, nullptr, FALSE);
    }

    int Form::HeaderHeight() const { return m_banner ? HEADER_BANNER : HEADER_TEXT; }

    void Form::Attach(HWND window, int width, int height, const wchar_t* title, const wchar_t* subtitle)
    {
        InitFonts();
        StartGdiplus();
        m_window = window;
        m_width = width;
        m_height = height;
        m_title = title;
        m_subtitle = subtitle;
        HDC dc = GetDC(window);
        m_backgroundDc = CreateCompatibleDC(dc);
        m_canvasDc = CreateCompatibleDC(dc);
        m_canvasBitmap = CreateCompatibleBitmap(dc, width, height);
        SelectObject(m_canvasDc, m_canvasBitmap);
        ReleaseDC(window, dc);
        SetPropW(window, L"canvas", HANDLE(m_canvasDc));
        RenderBackground();
    }

    bool Form::SetBanner(const std::filesystem::path& png)
    {
        m_banner = LoadPng(png, m_bannerWidth, m_bannerHeight);
        RenderBackground();
        Invalidate();
        return m_banner != nullptr;
    }

    void Form::RenderBackground()
    {
        if (m_backgroundBitmap)
            DeleteObject(m_backgroundBitmap);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = m_width;
        info.bmiHeader.biHeight = -m_height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits;
        m_backgroundBitmap = CreateDIBSection(m_backgroundDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        SelectObject(m_backgroundDc, m_backgroundBitmap);
        auto* pixels = static_cast<uint32_t*>(bits);

        // A soft pink, a little deeper at the top, with a gentle diagonal stripe.
        for (int y = 0; y < m_height; y++)
            for (int x = 0; x < m_width; x++)
            {
                double t = double(y) / m_height;
                double stripe = ((x + y) / 18) % 2 == 0 ? 1.0 : 0.0;
                int r = 255;
                int g = int(226 + 16 * t + stripe * 3);
                int b = int(238 + 10 * t + stripe * 2);
                pixels[y * m_width + x] = uint32_t(r) << 16 | uint32_t(std::min(g, 255)) << 8 | uint32_t(std::min(b, 255));
            }

        Gdiplus::Graphics g(m_backgroundDc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        // Scattered hearts and sparkles, placed by a fixed pseudo random sequence.
        uint32_t seed = 12345;
        auto rnd = [&]() {
            seed = seed * 1103515245 + 12345;
            return (seed >> 16) & 0x7FFF;
        };
        for (int i = 0; i < 46; i++)
        {
            float x = float(rnd() % m_width), y = float(rnd() % m_height);
            float size = 8.0f + float(rnd() % 18);
            int alpha = 28 + int(rnd() % 40);
            if (i % 3 == 0)
                Sparkle(g, x, y, size * 0.5f, Gdiplus::Color(BYTE(alpha + 40), 255, 255, 255));
            else
                Heart(g, x, y, size, Gdiplus::Color(BYTE(alpha), 232, 69, 139));
        }

        int header = HeaderHeight();
        // The header band: deeper pink with a ribbon line under it.
        {
            Gdiplus::LinearGradientBrush band(Gdiplus::Point(0, 0), Gdiplus::Point(0, header), Gdiplus::Color(255, 255, 182, 214),
                Gdiplus::Color(255, 255, 226, 238));
            g.FillRectangle(&band, 0, 0, m_width, header);
            Gdiplus::Pen ribbon(Gdiplus::Color(255, 232, 69, 139), 3.0f);
            g.DrawLine(&ribbon, 0, header - 2, m_width, header - 2);
            Gdiplus::Pen thin(Gdiplus::Color(255, 255, 255, 255), 1.0f);
            g.DrawLine(&thin, 0, header - 5, m_width, header - 5);
        }

        if (m_banner)
        {
            // The game's logo (from the player's copy), scaled into the header.
            int maxH = header - 16, maxW = m_width / 2;
            double scale = std::min(double(maxH) / m_bannerHeight, double(maxW) / m_bannerWidth);
            int w = int(m_bannerWidth * scale), h = int(m_bannerHeight * scale);
            HDC src = CreateCompatibleDC(m_backgroundDc);
            HGDIOBJ old = SelectObject(src, m_banner);
            BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
            SetStretchBltMode(m_backgroundDc, HALFTONE);
            AlphaBlend(m_backgroundDc, 20, (header - h) / 2 - 2, w, h, src, 0, 0, m_bannerWidth, m_bannerHeight, blend);
            SelectObject(src, old);
            DeleteDC(src);
            RECT titleRect{ 36 + w, 26, m_width - 24, 62 };
            DrawTextIn(m_backgroundDc, m_title, titleRect, BERRY, Font::Section, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            RECT subtitle{ 36 + w, 60, m_width - 24, 100 };
            DrawTextIn(m_backgroundDc, m_subtitle, subtitle, DIM, Font::Small, DT_LEFT | DT_TOP | DT_WORDBREAK);
        }
        else
        {
            // Text: the title with a white outline.
            SelectObject(m_backgroundDc, GetFont(Font::Title));
            SetBkMode(m_backgroundDc, TRANSPARENT);
            for (int dx = -2; dx <= 2; dx++)
                for (int dy = -2; dy <= 2; dy++)
                {
                    SetTextColor(m_backgroundDc, FIELD);
                    TextOutW(m_backgroundDc, 26 + dx, 8 + dy, m_title.c_str(), int(m_title.size()));
                }
            SetTextColor(m_backgroundDc, PINK);
            TextOutW(m_backgroundDc, 26, 8, m_title.c_str(), int(m_title.size()));
            RECT subtitle{ 28, 60, m_width - 24, 84 };
            DrawTextIn(m_backgroundDc, m_subtitle, subtitle, BERRY, Font::Small, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        Sparkle(g, float(m_width - 40), 30.0f, 12.0f, Gdiplus::Color(220, 255, 255, 255));
        Sparkle(g, float(m_width - 64), 52.0f, 7.0f, Gdiplus::Color(200, 255, 255, 255));
        Heart(g, float(m_width - 30), float(header - 26), 18.0f, Gdiplus::Color(200, 232, 69, 139));
    }

    void Form::Render()
    {
        BitBlt(m_canvasDc, 0, 0, m_width, m_height, m_backgroundDc, 0, 0, SRCCOPY);
        for (const Section& section : m_sections)
        {
            const RECT& r = section.rect;
            RECT card{ r.left - 10, r.top - 4, r.right + 10, r.bottom + 6 };
            RoundBox(m_canvasDc, card, 12, RGB(255, 250, 252), SOFT);
            RECT titleRect{ r.left + 18, r.top, r.right, r.top + 22 };
            {
                Gdiplus::Graphics g(m_canvasDc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                Heart(g, float(r.left + 6), float(r.top + 12), 11.0f, Gdiplus::Color(255, 232, 69, 139));
            }
            DrawTextIn(m_canvasDc, section.title, titleRect, BERRY, Font::Section, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            FillSolid(m_canvasDc, { r.left, r.top + 24, r.right, r.top + 25 }, SOFT);
        }
        for (const RECT& field : m_fields)
            RoundBox(m_canvasDc, field, 6, FIELD, SOFT);
        for (const Label& label : m_labels)
            DrawTextIn(m_canvasDc, label.text, label.rect, label.color, label.font, label.format);
        m_stale = false;
    }

    void Form::Invalidate()
    {
        m_stale = true;
        if (m_window != nullptr)
            InvalidateRect(m_window, nullptr, TRUE);
    }

    int Form::AddLabel(int x, int y, int width, int height, const std::wstring& text, COLORREF color, Font font, UINT format)
    {
        m_labels.push_back({ { x, y, x + width, y + height }, text, color, font, format });
        Invalidate();
        return int(m_labels.size()) - 1;
    }

    void Form::SetLabel(int label, const std::wstring& text, COLORREF color)
    {
        if (label < 0 || label >= int(m_labels.size()))
            return;
        Label& item = m_labels[label];
        if (item.text == text && item.color == color)
            return;
        item.text = text;
        item.color = color;
        m_stale = true;
        RECT r = item.rect;
        InvalidateRect(m_window, &r, FALSE);
    }

    void Form::AddSection(int x, int y, int width, int height, const wchar_t* title)
    {
        m_sections.push_back({ { x, y, x + width, y + height }, title });
        Invalidate();
    }

    HWND Form::AddCombo(int id, int x, int y, int width, const wchar_t* const* items, size_t count, int selected)
    {
        HWND combo = CreateWindowExW(0, WC_COMBOBOXW, nullptr, WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS,
            x, y, width, 300, m_window, HMENU(INT_PTR(id)), nullptr, nullptr);
        SendMessageW(combo, WM_SETFONT, WPARAM(GetFont(Font::Body)), TRUE);
        for (size_t i = 0; i < count; i++)
            SendMessageW(combo, CB_ADDSTRING, 0, LPARAM(items[i]));
        SendMessageW(combo, CB_SETITEMHEIGHT, WPARAM(-1), FIELD_HEIGHT - 6);
        SendMessageW(combo, CB_SETITEMHEIGHT, 0, ITEM_HEIGHT);
        SendMessageW(combo, CB_SETCURSEL, selected, 0);
        SetWindowSubclass(combo, ComboProc, 1, 0);
        return combo;
    }

    HWND Form::AddEdit(int id, int x, int y, int width, const std::wstring& text)
    {
        m_fields.push_back({ x, y, x + width, y + FIELD_HEIGHT });
        HWND edit = CreateWindowExW(0, L"EDIT", text.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, x + 9, y + 6, width - 16, FIELD_HEIGHT - 11, m_window,
            HMENU(INT_PTR(id)), nullptr, nullptr);
        SendMessageW(edit, WM_SETFONT, WPARAM(GetFont(Font::Body)), TRUE);
        Invalidate();
        return edit;
    }

    HWND Form::AddButton(int id, int x, int y, int width, int height, const wchar_t* text, bool primary)
    {
        HWND button = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, x, y, width, height, m_window,
            HMENU(INT_PTR(id)), nullptr, nullptr);
        if (primary)
            SetPropW(button, L"primary", HANDLE(1));
        SetWindowSubclass(button, ButtonProc, 1, 0);
        return button;
    }

    HWND Form::AddProgress(int id, int x, int y, int width, int height)
    {
        return CreateWindowExW(0, ProgressClass(), nullptr, WS_CHILD | WS_VISIBLE, x, y, width, height, m_window, HMENU(INT_PTR(id)), nullptr, nullptr);
    }

    HWND Form::AddLog(int id, int x, int y, int width, int height)
    {
        m_fields.push_back({ x, y, x + width, y + height });
        HWND log = CreateWindowExW(0, L"EDIT", nullptr, WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, x + 6, y + 5, width - 10,
            height - 10, m_window, HMENU(INT_PTR(id)), nullptr, nullptr);
        SendMessageW(log, WM_SETFONT, WPARAM(GetFont(Font::Small)), TRUE);
        Invalidate();
        return log;
    }

    bool Form::Handle(UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result)
    {
        switch (message)
        {
        case WM_ERASEBKGND:
            result = 1;
            return true;
        case WM_PAINT:
        {
            if (m_stale)
                Render();
            PAINTSTRUCT paint;
            HDC dc = BeginPaint(m_window, &paint);
            BitBlt(dc, paint.rcPaint.left, paint.rcPaint.top, paint.rcPaint.right - paint.rcPaint.left, paint.rcPaint.bottom - paint.rcPaint.top, m_canvasDc,
                paint.rcPaint.left, paint.rcPaint.top, SRCCOPY);
            EndPaint(m_window, &paint);
            result = 0;
            return true;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORLISTBOX:
        {
            HDC dc = HDC(wParam);
            SetTextColor(dc, message == WM_CTLCOLORSTATIC ? DIM : TEXT);
            SetBkColor(dc, FIELD);
            result = LRESULT(g_fieldBrush);
            return true;
        }
        case WM_MEASUREITEM:
        {
            auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
            if (measure->CtlType != ODT_COMBOBOX)
                return false;
            measure->itemHeight = ITEM_HEIGHT;
            result = TRUE;
            return true;
        }
        case WM_DRAWITEM:
        {
            auto* item = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
            if (item->CtlType == ODT_BUTTON)
                DrawButton(*item);
            else if (item->CtlType == ODT_COMBOBOX)
                DrawComboItem(*item);
            else
                return false;
            result = TRUE;
            return true;
        }
        }
        return false;
    }
}
