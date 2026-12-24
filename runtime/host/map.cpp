#include "map.h"
#include "ui.h"
#include "../game/field.h"
#include "../hw/input.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <vector>

namespace host::map
{
    namespace
    {
        using namespace psx::input;
        using game::field::CELL;
        using game::field::Exit;
        using game::field::Room;
        using ui::Canvas;
        using ui::Rgb;
        using RoomPtr = std::shared_ptr<const Room>;

        std::string g_names[16], g_mapKey;
        int g_tick;

        // ---- The screen ----

        ui::Screen g_screen;
        RoomPtr g_room;
        int g_here;                    // The room the player is in.
        int g_playerX, g_playerY;
        struct Visit
        {
            int room;
            float x, y, zoom;
            int exit;
        };
        std::vector<Visit> g_back;     // The areas looked at before this one.
        int g_exit = -1;               // The way out chosen.
        float g_x, g_y, g_zoom;        // The middle of the view (area pixels) and game pixels an area pixel takes.
        float g_toX, g_toY, g_toZoom;
        uint16_t g_held;
        bool g_mapHeld;
        uint16_t g_look = CROSS, g_leave = CIRCLE; // The bottom face button and the right one.
        int g_rows = 240;

        // The picture at half, quarter... size, for zooming out.
        int g_mipRoom = -1;
        struct Mip
        {
            int w, h;
            std::vector<uint32_t> px;
        };
        std::vector<Mip> g_mips;

        // The map as last drawn, kept while the view stays the same.
        std::vector<uint32_t> g_layer;
        struct Key
        {
            int room = -1, w = 0, h = 0;
            float x = 0, y = 0, zoom = 0;
            bool operator==(const Key& o) const { return room == o.room && w == o.w && h == o.h && x == o.x && y == o.y && zoom == o.zoom; }
        } g_layerKey;

        float FitZoom(const Room& r)
        {
            return std::min({ 1.0f, 304.0f / float(r.width * CELL), float(g_rows - 56) / float(r.height * CELL) });
        }

        // Keeps the view on the map.
        void Limit(float& x, float& y, float zoom)
        {
            auto one = [](float v, float size, float view) { return size <= view ? size / 2 : std::clamp(v, view / 2, size - view / 2); };
            // Some room at the edges, for the title and the hints.
            const float margin = 34 / zoom;
            x = one(x, float(g_room->width * CELL), 320 / zoom);
            y = one(y + margin, g_room->height * CELL + 2 * margin, g_rows / zoom) - margin;
        }

        void Show(RoomPtr room, float x, float y)
        {
            g_room = std::move(room);
            g_exit = -1;
            g_toZoom = std::clamp(FitZoom(*g_room), std::min(0.25f, 1.0f), 1.0f);
            g_toX = x;
            g_toY = y;
            Limit(g_toX, g_toY, g_toZoom);
            g_x = g_toX;
            g_y = g_toY;
            g_zoom = g_toZoom;
        }

        void MakeMips(const Room& r)
        {
            if (g_mipRoom == r.id && !g_mips.empty())
                return;
            g_mipRoom = r.id;
            g_mips.clear();
            g_mips.push_back({ r.width * CELL, r.height * CELL, r.Picture() });
            while (g_mips.size() < 5)
            {
                const Mip& a = g_mips.back();
                Mip b{ a.w / 2, a.h / 2, {} };
                b.px.resize(size_t(b.w) * b.h);
                for (int y = 0; y < b.h; y++)
                    for (int x = 0; x < b.w; x++)
                    {
                        const uint32_t* p = &a.px[size_t(y) * 2 * a.w + x * 2];
                        const uint32_t v[4] = { p[0], p[1], p[a.w], p[a.w + 1] };
                        uint32_t out = 0xFF000000u;
                        for (int s = 0; s < 24; s += 8)
                            out |= ((v[0] >> s & 0xFF) + (v[1] >> s & 0xFF) + (v[2] >> s & 0xFF) + (v[3] >> s & 0xFF) + 2) / 4 << s;
                        b.px[size_t(y) * b.w + x] = out;
                    }
                g_mips.push_back(std::move(b));
            }
        }

        uint32_t Blend(uint32_t under, Rgb c, float a)
        {
            auto one = [&](int shift, int v) { const int u = int(under >> shift & 0xFF); return uint32_t(u + int((v - u) * a)) << shift; };
            return one(0, c.r) | one(8, c.g) | one(16, c.b) | 0xFF000000u;
        }

        // Where the area is in the picture.
        struct View
        {
            float scale;   // Picture pixels an area pixel takes.
            float left, top; // The area pixel at the picture's top left.
            float X(float ax) const { return (ax - left) * scale; }
            float Y(float ay) const { return (ay - top) * scale; }
        };

        View ViewOf(const Canvas& c)
        {
            const float scale = g_zoom * float(c.k);
            return { scale, g_x - float(c.ox + 160 * c.k) / scale, g_y - float(c.h) / 2 / scale };
        }

        void DrawArea(Canvas& c, const View& v)
        {
            const Key key{ g_room->id, c.w, c.h, g_x, g_y, g_zoom };
            if (key == g_layerKey && g_layer.size() == size_t(c.w) * c.h)
            {
                std::copy(g_layer.begin(), g_layer.end(), c.px);
                return;
            }
            const Room& r = *g_room;
            MakeMips(r);
            const int level = std::clamp(int(std::floor(std::log2(1.0f / v.scale) + 0.25f)), 0, int(g_mips.size()) - 1);
            const Mip& mip = g_mips[size_t(level)];
            const int w = r.width * CELL, h = r.height * CELL;
            const int edge = std::max(game::field::GRAIN, int(std::lround(1.0f / g_zoom)));
            std::vector<int> ax(size_t(c.w));
            for (int x = 0; x < c.w; x++)
                ax[size_t(x)] = int(std::floor(v.left + (float(x) + 0.5f) / v.scale));
            for (int y = 0; y < c.h; y++)
            {
                const int ay = int(std::floor(v.top + (float(y) + 0.5f) / v.scale));
                if (ay < 0 || ay >= h)
                    continue;
                const uint32_t* row = &mip.px[size_t(std::min(ay >> level, mip.h - 1)) * mip.w];
                uint32_t* out = c.px + size_t(y) * c.w;
                for (int x = 0; x < c.w; x++)
                {
                    const int a = ax[size_t(x)];
                    if (a < 0 || a >= w)
                        continue;
                    const uint32_t p = row[std::min(a >> level, mip.w - 1)];
                    const int red = p & 0xFF, green = p >> 8 & 0xFF, blue = p >> 16 & 0xFF;
                    if (r.Reach(a, ay))
                        out[x] = ui::Pack({ red * 5 / 4 + 14, green * 5 / 4 + 12, blue * 5 / 4 + 14 });
                    else if (r.Reach(a - edge, ay) || r.Reach(a + edge, ay) || r.Reach(a, ay - edge) || r.Reach(a, ay + edge))
                        out[x] = ui::Pack({ 255, 196, 222 });
                    else
                        out[x] = ui::Pack({ red * 2 / 5 + 8, green * 2 / 5, blue * 2 / 5 + 6 });
                }
            }
            g_layer.assign(c.px, c.px + size_t(c.w) * c.h);
            g_layerKey = key;
        }

        struct Rect
        {
            int x, y, w, h;
            bool Hits(const Rect& o) const { return x < o.x + o.w && o.x < x + w && y < o.y + o.h && o.y < y + h; }
        };

        void DrawExits(Canvas& c, const View& v)
        {
            const float pulse = 0.5f + 0.5f * std::sin(float(g_tick) * 0.1f);
            std::vector<Rect> used;
            // The chosen one's name first, so it always has its place; its box last, over the others.
            std::vector<int> order;
            if (g_exit >= 0)
                order.push_back(g_exit);
            for (int i = 0; i < int(g_room->exits.size()); i++)
                if (i != g_exit)
                    order.push_back(i);
            struct Label
            {
                Rect at;
                std::string text;
                bool chosen;
            };
            std::vector<Label> labels;
            for (int i : order)
            {
                const Exit& e = g_room->exits[size_t(i)];
                const bool chosen = i == g_exit;
                for (auto [cx, cy] : e.cells)
                {
                    const int x0 = std::max(0, int(v.X(float(cx * CELL)))), x1 = std::min(c.w, int(v.X(float((cx + 1) * CELL))));
                    const int y0 = std::max(0, int(v.Y(float(cy * CELL)))), y1 = std::min(c.h, int(v.Y(float((cy + 1) * CELL))));
                    for (int y = y0; y < y1; y++)
                        for (int x = x0; x < x1; x++)
                        {
                            uint32_t& p = c.px[size_t(y) * c.w + x];
                            p = Blend(p, { 255, 214, 90 }, chosen ? 0.45f + 0.3f * pulse : 0.35f);
                        }
                }
                const std::string name = game::field::PlaceName(e.room);
                if (name.empty())
                    continue;
                const int mx = (int(v.X(float(e.x))) - c.ox) / c.k, my = int(v.Y(float(e.y))) / c.k;
                if (!chosen && (mx < 0 || mx >= 320 || my < 26 || my >= g_rows - 22))
                    continue;
                const int tw = ui::TextWidth(name) + (chosen ? 18 : 6), th = chosen ? 21 : 13;
                Rect at{ 0, 0, tw, th };
                bool placed = false;
                for (int dy : { -th - 5, 6, -2 * th - 7, th + 8 })
                {
                    at.x = std::clamp(mx - tw / 2, 3, 317 - tw);
                    at.y = std::clamp(my + dy, 30, g_rows - 22 - th);
                    if (std::none_of(used.begin(), used.end(), [&](const Rect& u) { return u.Hits(at); }))
                    {
                        placed = true;
                        break;
                    }
                }
                if (!placed)
                    continue;
                used.push_back(at);
                labels.push_back({ at, name, chosen });
            }
            for (size_t i = labels.size(); i-- > 0;)
            {
                const Label& l = labels[i];
                if (l.chosen)
                {
                    ui::Box(c, l.at.x, l.at.y, l.at.w, l.at.h, 1.0f, { 96, 50, 76 }, 0.9f, true);
                    ui::Text(c, l.at.x + 9, l.at.y + 5, l.text, { 255, 236, 150 });
                }
                else
                {
                    ui::Fill(c, l.at.x, l.at.y, l.at.w, l.at.h, { 40, 20, 32 }, 0.7f);
                    ui::Text(c, l.at.x + 3, l.at.y + 1, l.text, { 255, 226, 140 });
                }
            }
        }

        std::string ButtonName(int bit, const char* fallback) { return g_names[bit].empty() ? fallback : g_names[bit]; }
        std::string Pair(int a, const char* fa, int b, const char* fb) { return ButtonName(a, fa) + "/" + ButtonName(b, fb); }
    }

    void SetButtonNames(const std::string names[16], const std::string& mapKey)
    {
        for (int i = 0; i < 16; i++)
            g_names[i] = names[i];
        g_mapKey = mapKey;
    }

    bool IsOpen() { return g_screen.IsOpen(); }

    bool Open(bool swapConfirm)
    {
        g_here = game::field::CurrentRoom();
        // MEW_MAP_ROOM=n: the map of any room (tests).
        if (const char* test = getenv("MEW_MAP_ROOM"))
            g_here = atoi(test);
        RoomPtr room = game::field::GetRoom(g_here);
        if (!room)
            return false;
        g_look = swapConfirm ? CIRCLE : CROSS;
        g_leave = swapConfirm ? CROSS : CIRCLE;
        game::field::PlayerPosition(g_playerX, g_playerY);
        game::field::StandsAt(*room, g_playerX, g_playerY);
        g_back.clear();
        Show(room, float(g_playerX), float(g_playerY));
        g_held = 0xFFFF; // Buttons held as it opens count as pressed already.
        g_mapHeld = true;
        g_screen.Open();
        return true;
    }

    void Update(uint16_t buttons, bool mapKey)
    {
        g_tick++;
        g_screen.Tick();
        if (!g_screen.IsOpen() || g_screen.Closing())
            return;
        const uint16_t pressed = buttons & ~g_held;
        const bool mapPressed = mapKey && !g_mapHeld;
        g_held = buttons;
        g_mapHeld = mapKey;

        // Zoom, about the middle of the view.
        if (buttons & (L2 | R2))
            g_toZoom = std::clamp(g_toZoom * (buttons & R2 ? 1.035f : 1 / 1.035f), std::min(0.1f, FitZoom(*g_room)), 1.0f);
        // Look around: about half a second across the screen, whatever the zoom.
        const float step = 5.0f / g_toZoom;
        if (buttons & (LEFT | RIGHT | UP | DOWN))
        {
            g_toX += (buttons & RIGHT ? step : 0) - (buttons & LEFT ? step : 0);
            g_toY += (buttons & DOWN ? step : 0) - (buttons & UP ? step : 0);
        }
        const int exits = int(g_room->exits.size());
        if ((pressed & (L1 | R1)) && exits)
        {
            g_exit = g_exit < 0 ? (pressed & R1 ? 0 : exits - 1) : (g_exit + (pressed & R1 ? 1 : exits - 1)) % exits;
            g_toX = float(g_room->exits[size_t(g_exit)].x);
            g_toY = float(g_room->exits[size_t(g_exit)].y);
            ui::Play(ui::Sfx::Cursor);
        }
        Limit(g_toX, g_toY, g_toZoom);
        auto ease = [](float& v, float to, float close) { v = std::abs(to - v) < close ? to : v + (to - v) * 0.25f; };
        ease(g_zoom, g_toZoom, 0.0005f);
        ease(g_x, g_toX, 0.25f);
        ease(g_y, g_toY, 0.25f);

        if (mapPressed)
            g_screen.Close();
        else if (pressed & g_look)
        {
            if (g_exit < 0)
                return;
            const Exit e = g_room->exits[size_t(g_exit)];
            RoomPtr next = game::field::GetRoom(e.room);
            if (!next)
                return;
            ui::Play(ui::Sfx::Confirm);
            // Back where one came from goes back; it doesn't pile up.
            if (!g_back.empty() && g_back.back().room == e.room)
                g_back.pop_back();
            else
                g_back.push_back({ g_room->id, g_toX, g_toY, g_toZoom, g_exit });
            const bool here = next->id == g_here;
            const float x = here ? float(g_playerX) : float(next->entryX[e.entry]), y = here ? float(g_playerY) : float(next->entryY[e.entry]);
            Show(next, x, y);
        }
        else if (pressed & g_leave)
        {
            if (g_back.empty())
            {
                g_screen.Close();
                return;
            }
            const Visit b = g_back.back();
            g_back.pop_back();
            if (RoomPtr room = game::field::GetRoom(b.room))
            {
                ui::Play(ui::Sfx::Cursor);
                Show(room, b.x, b.y);
                g_exit = b.exit;
                g_zoom = g_toZoom = b.zoom;
                g_x = g_toX = b.x;
                g_y = g_toY = b.y;
            }
        }
    }

    void Draw(uint32_t* px, int w, int h)
    {
        Canvas c = ui::MakeCanvas(px, w, h);
        g_rows = c.rows;
        g_screen.Begin(c);
        const View v = ViewOf(c);
        DrawArea(c, v);
        DrawExits(c, v);
        const bool here = g_room->id == g_here;
        if (here && !getenv("MEW_MAP_ROOM"))
        {
            // The player: a heart, bobbing.
            const int x = (int(v.X(float(g_playerX))) - c.ox) / c.k, y = int(v.Y(float(g_playerY))) / c.k;
            const int bob = int(std::lround(std::abs(std::sin(float(g_tick) * 0.08f)) * 3));
            const int half = ui::TextWidth("\x7F") / 2;
            ui::Fill(c, x - 2, y, 5, 1, { 30, 10, 20 }, 0.6f);
            for (auto [dx, dy] : { std::pair{ -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } })
                ui::Glyph(c, x - half + dx, y - 11 - bob + dy, '\x7F', { 255, 255, 255 });
            ui::Glyph(c, x - half, y - 11 - bob, '\x7F', { 255, 60, 140 });
        }

        std::string title = game::field::PlaceName(g_room->id);
        if (title.empty())
            title = "Map";
        const int tw = ui::TextWidth(title) + 28, slide = g_screen.Slide() / 2;
        ui::Box(c, (320 - tw) / 2, 5 + slide, tw, 21, 1.0f, { 70, 36, 56 }, 0.9f, true);
        ui::Text(c, (320 - ui::TextWidth(title)) / 2, 10 + slide, title, { 255, 240, 246 });

        std::string hint = g_room->exits.empty() ? "" : Pair(10, "L1", 11, "R1") + ": Ways out   ";
        if (g_exit >= 0)
            hint += ButtonName(g_look == CIRCLE ? 13 : 14, "Cross") + ": Look there   ";
        hint += Pair(8, "L2", 9, "R2") + ": Zoom   " + ButtonName(g_leave == CIRCLE ? 13 : 14, "Circle") + (g_back.empty() ? ": Close" : ": Back");
        ui::Fill(c, 0, g_rows - 20, 320, 20, { 30, 16, 26 }, 0.75f);
        ui::Text(c, (320 - ui::TextWidth(hint)) / 2, g_rows - 17, hint, { 240, 214, 228 });
        g_screen.End(c);
    }

    // ---- The small map ----

    void DrawSmall(uint32_t* px, int w, int h)
    {
        static float shown;
        static RoomPtr room;
        static int px0, py0;
        const bool walking = game::field::Walking();
        shown = std::clamp(shown + (walking ? 0.08f : -0.2f), 0.0f, 1.0f);
        if (walking)
        {
            const int id = game::field::CurrentRoom();
            if (!room || room->id != id)
                room = game::field::GetRoom(id);
            game::field::PlayerPosition(px0, py0);
            if (room)
                game::field::StandsAt(*room, px0, py0);
        }
        if (shown <= 0.0f || !room)
            return;
        g_tick++;
        Canvas c = ui::MakeCanvas(px, w, h);
        constexpr int MW = 76, MH = 56;
        const int left = 320 - MW - 7, top = 7;
        const float aw = float(room->width * CELL), ah = float(room->height * CELL);
        const float zoom = std::clamp(std::min(float(MW) / aw, float(MH) / ah), 0.11f, 0.2f);
        auto middle = [](float v, float size, float view) { return size <= view ? size / 2 : std::clamp(v, view / 2, size - view / 2); };
        const float scale = zoom * float(c.k);
        const float ax = middle(float(px0), aw, MW / zoom) - MW / zoom / 2, ay = middle(float(py0), ah, MH / zoom) - MH / zoom / 2;
        const int x0 = c.ox + left * c.k, y0 = top * c.k;
        const int edge = std::max(2, int(std::lround(0.8f / zoom)));

        // A thin frame in the colours of the game's boxes.
        for (int i = 1; i <= 2; i++)
        {
            const Rgb col = i == 1 ? Rgb{ 231, 148, 189 } : Rgb{ 99, 0, 0 };
            ui::Fill(c, left - i, top - i, MW + 2 * i, 1, col, shown * 0.9f);
            ui::Fill(c, left - i, top + MH + i - 1, MW + 2 * i, 1, col, shown * 0.9f);
            ui::Fill(c, left - i, top - i + 1, 1, MH + 2 * i - 2, col, shown * 0.9f);
            ui::Fill(c, left + MW + i - 1, top - i + 1, 1, MH + 2 * i - 2, col, shown * 0.9f);
        }
        for (int y = 0; y < MH * c.k && y0 + y < c.h; y++)
        {
            const int ry = int(std::floor(ay + (float(y) + 0.5f) / scale));
            uint32_t* row = c.px + size_t(y0 + y) * c.w + x0;
            for (int x = 0; x < MW * c.k && x0 + x < c.w; x++)
            {
                const int rx = int(std::floor(ax + (float(x) + 0.5f) / scale));
                if (room->Reach(rx, ry))
                    row[x] = Blend(row[x], { 226, 150, 184 }, 0.62f * shown);
                else if (room->Reach(rx - edge, ry) || room->Reach(rx + edge, ry) || room->Reach(rx, ry - edge) || room->Reach(rx, ry + edge))
                    row[x] = Blend(row[x], { 255, 236, 244 }, 0.95f * shown);
                else
                    row[x] = Blend(row[x], { 40, 18, 32 }, 0.62f * shown);
            }
        }
        auto dot = [&](float mx, float my, int size, Rgb col, float alpha) {
            const int x = left + int(std::lround((mx - ax) * zoom)) - size / 2, y = top + int(std::lround((my - ay) * zoom)) - size / 2;
            if (x >= left && y >= top && x + size <= left + MW && y + size <= top + MH)
                ui::Fill(c, x, y, size, size, col, alpha);
        };
        for (const Exit& e : room->exits)
        {
            // Kept inside, so ways out at the very edge still show.
            const float ex = std::clamp(float(e.x), 2 / zoom, aw - 2 / zoom), ey = std::clamp(float(e.y), 2 / zoom, ah - 2 / zoom);
            dot(ex, ey, 5, { 90, 40, 0 }, 0.8f * shown);
            dot(ex, ey, 3, { 255, 214, 90 }, shown);
        }
        const float pulse = 0.5f + 0.5f * std::sin(float(g_tick) * 0.12f);
        dot(float(px0), float(py0), 5, { 255, 255, 255 }, shown);
        dot(float(px0), float(py0), 3, { 255, int(40 + 60 * pulse), int(130 + 40 * pulse) }, shown);
    }
}
