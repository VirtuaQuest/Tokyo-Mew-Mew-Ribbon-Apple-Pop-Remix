#include "images.h"
#include "font.h"
#include "text.h"
#include "../core/mem.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace game::images
{
    namespace
    {
        struct Patch
        {
            int index;
            int x, y, w, h;           // Box the Japanese is in (image pixels).
            int fill, outline;        // Colour indices to draw the English with.
            std::vector<int> text;    // Colour indices that are the Japanese (erased inside the box).
            int scaleX = 1, scaleY = 1; // "2", or "1x2" for tall lettering.
            int dx = 0, dy = 0, dw = 0, dh = 0; // Where to draw the English, if not the box ("@x,y,w,h").
            int background = -1;                 // What erased pixels become, if one colour ("#n").
            bool columns = false;                // Rebuild the background by columns ("v").
            bool mini = false;                   // Scale "m": 3x5 capitals, for labels only 8 pixels tall.
            bool bold8 = false;                  // Scale "b": 6 pixel letters with an edge all round, as the game's
                                                 // 8 pixel labels: "^n" above and left, the outline below and right.
            int highlight = -1;
            // "~i,j": the indices only the writing has, for writing over a figure: the writing is those and the other
            // text indices next to them (a few steps out); it is filled in from the pixels around it.
            std::vector<int> sure;
            // "g<row>,<edge>": writing over a garland that starts at that row (the member screen's labels). Above it
            // the writing and the edge colour around it become transparent; from it down, the writing becomes the
            // edge colour (the garland's top line where the writing covered it).
            int garlandRow = -1, garlandEdge = 0;
            std::string english;      // "|" breaks a line.
        };

        std::unordered_map<uint64_t, std::vector<Patch>> g_patches;
        int g_count;

        uint8_t* Ram(uint32_t address) { return psx::g_ram + (address & psx::RAM_MASK); }

        struct Image
        {
            uint8_t* pixels;
            int w, h;
            bool four; // 4 bit (two pixels a byte, low nibble first) or 8 bit.
            int Get(int x, int y) const
            {
                if (four)
                {
                    uint8_t b = pixels[(y * w + x) / 2];
                    return (x & 1) ? b >> 4 : b & 15;
                }
                return pixels[y * w + x];
            }
            void Set(int x, int y, int v)
            {
                if (x < 0 || y < 0 || x >= w || y >= h)
                    return;
                if (four)
                {
                    uint8_t& b = pixels[(y * w + x) / 2];
                    b = (x & 1) ? uint8_t((b & 0x0F) | (v << 4)) : uint8_t((b & 0xF0) | (v & 15));
                }
                else
                    pixels[y * w + x] = uint8_t(v);
            }
        };

        // The English as a bitmap: bold strokes of the dialogue font, lines centred, at the patch's scale.
        struct Bitmap
        {
            int w = 0, h = 0;
            std::vector<uint8_t> ink;
        };

        Bitmap Render(const std::string& english, bool bold, int scaleX, int scaleY)
        {
            std::vector<std::string> lines;
            std::stringstream in(english);
            std::string line;
            while (std::getline(in, line, '|'))
                lines.push_back(line);
            auto lineWidth = [&](const std::string& l) {
                int w = 0;
                for (char ch : l)
                    w += font::Get(ch).width + 1 + (bold ? 1 : 0);
                return std::max(0, w - 1);
            };
            Bitmap b;
            for (auto& l : lines)
                b.w = std::max(b.w, lineWidth(l));
            const int lineH = font::HEIGHT;
            b.h = int(lines.size()) * lineH;
            b.ink.assign(size_t(b.w) * b.h, 0);
            for (size_t li = 0; li < lines.size(); li++)
            {
                int x = (b.w - lineWidth(lines[li])) / 2;
                int y0 = int(li) * lineH;
                for (char ch : lines[li])
                {
                    const font::Glyph& g = font::Get(ch);
                    for (int r = 0; r < font::HEIGHT; r++)
                        for (int c = 0; c < g.width; c++)
                            if (g.rows[r] & (1 << c))
                            {
                                b.ink[size_t(y0 + r) * b.w + x + c] = 1;
                                if (bold && x + c + 1 < b.w)
                                    b.ink[size_t(y0 + r) * b.w + x + c + 1] = 1;
                            }
                    x += g.width + 1 + (bold ? 1 : 0);
                }
            }
            if (scaleX > 1 || scaleY > 1)
            {
                Bitmap s;
                s.w = b.w * scaleX;
                s.h = b.h * scaleY;
                s.ink.assign(size_t(s.w) * s.h, 0);
                for (int y = 0; y < s.h; y++)
                    for (int x = 0; x < s.w; x++)
                        s.ink[size_t(y) * s.w + x] = b.ink[size_t(y / scaleY) * b.w + x / scaleX];
                return s;
            }
            return b;
        }

        // A 3x5 font of capitals (lower case drawn as capitals), digits and a little punctuation: rows top to bottom,
        // "#" ink. For the 8 pixel tall labels (button hints), where the dialogue font does not fit.
        const char* MiniGlyph(char c)
        {
            // Five rows of three, written out row by row.
            static const std::unordered_map<char, const char*> glyphs = {
                { 'A', ".#." "#.#" "###" "#.#" "#.#" }, { 'B', "##." "#.#" "##." "#.#" "##." },
                { 'C', ".##" "#.." "#.." "#.." ".##" }, { 'D', "##." "#.#" "#.#" "#.#" "##." },
                { 'E', "###" "#.." "##." "#.." "###" }, { 'F', "###" "#.." "##." "#.." "#.." },
                { 'G', ".##" "#.." "#.#" "#.#" ".##" }, { 'H', "#.#" "#.#" "###" "#.#" "#.#" },
                { 'I', "###" ".#." ".#." ".#." "###" }, { 'J', "..#" "..#" "..#" "#.#" ".#." },
                { 'K', "#.#" "#.#" "##." "#.#" "#.#" }, { 'L', "#.." "#.." "#.." "#.." "###" },
                { 'M', "#.#" "###" "###" "#.#" "#.#" }, { 'N', "##." "#.#" "#.#" "#.#" "#.#" },
                { 'O', ".#." "#.#" "#.#" "#.#" ".#." }, { 'P', "##." "#.#" "##." "#.." "#.." },
                { 'Q', ".#." "#.#" "#.#" "###" ".##" }, { 'R', "##." "#.#" "##." "#.#" "#.#" },
                { 'S', ".##" "#.." ".#." "..#" "##." }, { 'T', "###" ".#." ".#." ".#." ".#." },
                { 'U', "#.#" "#.#" "#.#" "#.#" "###" }, { 'V', "#.#" "#.#" "#.#" "#.#" ".#." },
                { 'W', "#.#" "#.#" "###" "###" "#.#" }, { 'X', "#.#" "#.#" ".#." "#.#" "#.#" },
                { 'Y', "#.#" "#.#" ".#." ".#." ".#." }, { 'Z', "###" "..#" ".#." "#.." "###" },
                { '0', "###" "#.#" "#.#" "#.#" "###" }, { '1', ".#." "##." ".#." ".#." "###" },
                { '2', "##." "..#" ".#." "#.." "###" }, { '3', "##." "..#" ".#." "..#" "##." },
                { '4', "#.#" "#.#" "###" "..#" "..#" }, { '5', "###" "#.." "##." "..#" "##." },
                { '6', ".##" "#.." "###" "#.#" "###" }, { '7', "###" "..#" ".#." ".#." ".#." },
                { '8', "###" "#.#" "###" "#.#" "###" }, { '9', "###" "#.#" "###" "..#" "##." },
                { '.', "..." "..." "..." "..." ".#." }, { '-', "..." "..." "###" "..." "..." },
                { '!', ".#." ".#." ".#." "..." ".#." }, { '?', "##." "..#" ".#." "..." ".#." },
                { '\'', ".#." ".#." "..." "..." "..." }, { '/', "..#" "..#" ".#." "#.." "#.." },
                { ':', "..." ".#." "..." ".#." "..." },
            };
            if (c >= 'a' && c <= 'z')
                c = char(c - 'a' + 'A');
            auto it = glyphs.find(c);
            return it == glyphs.end() ? nullptr : it->second;
        }

        // Letters for the game's 8 pixel labels (battle: "tairyoku", "reberu"): strokes one pixel wide, six rows, drawn
        // with an edge all round as the game's kana are (6 + 2 rows).
        const char* LabelGlyph(char c, int& width)
        {
            struct Glyph
            {
                char c;
                int width;
                const char* rows; // 6 rows of 'width' each.
            };
            static const Glyph glyphs[] = {
                { 'S', 5, ".####" "#...." ".###." "....#" "....#" "####." },
                { 'T', 5, "#####" "..#.." "..#.." "..#.." "..#.." "..#.." },
                { 'P', 5, "####." "#...#" "#...#" "####." "#...." "#...." },
                { 'L', 4, "#..." "#..." "#..." "#..." "#..." "####" },
                { 'H', 5, "#...#" "#...#" "#####" "#...#" "#...#" "#...#" },
                { 'E', 4, "####" "#..." "###." "#..." "#..." "####" },
                { 'X', 5, "#...#" ".#.#." "..#.." "..#.." ".#.#." "#...#" },
                { 'M', 5, "#...#" "##.##" "#.#.#" "#...#" "#...#" "#...#" },
                { 'A', 5, ".###." "#...#" "#...#" "#####" "#...#" "#...#" },
                { 'V', 5, "#...#" "#...#" "#...#" ".#.#." ".#.#." "..#.." },
                { 'v', 5, "....." "....." "#...#" "#...#" ".#.#." "..#.." },
                { 'p', 4, "...." "###." "#..#" "###." "#..." "#..." },
                { '.', 1, "." "." "." "." "." "#" },
            };
            for (const Glyph& g : glyphs)
                if (g.c == c)
                {
                    width = g.width;
                    return g.rows;
                }
            if (c >= 'a' && c <= 'z')
                return LabelGlyph(char(c - 'a' + 'A'), width);
            return nullptr;
        }

        Bitmap RenderLabel(const std::string& english)
        {
            Bitmap b;
            b.h = 6;
            for (char ch : english)
            {
                int w = 2;
                if (ch != ' ')
                    LabelGlyph(ch, w);
                b.w += w + 1;
            }
            b.w = std::max(1, b.w - 1);
            b.ink.assign(size_t(b.w) * b.h, 0);
            int x = 0;
            for (char ch : english)
            {
                int w = 2;
                const char* g = ch == ' ' ? nullptr : LabelGlyph(ch, w);
                if (g)
                    for (int r = 0; r < 6; r++)
                        for (int c = 0; c < w; c++)
                            if (g[r * w + c] == '#')
                                b.ink[size_t(r) * b.w + x + c] = 1;
                x += w + 1;
            }
            return b;
        }

        Bitmap RenderMini(const std::string& english)
        {
            Bitmap b;
            for (char ch : english)
                b.w += ch == ' ' ? 2 : 4;
            b.w = std::max(0, b.w - 1);
            b.h = 5;
            b.ink.assign(size_t(std::max(1, b.w)) * b.h, 0);
            int x = 0;
            for (char ch : english)
            {
                if (ch == ' ')
                {
                    x += 2;
                    continue;
                }
                if (const char* g = MiniGlyph(ch))
                    for (int r = 0; r < 5; r++)
                        for (int c = 0; c < 3; c++)
                            if (g[r * 3 + c] == '#' && x + c < b.w)
                                b.ink[size_t(r) * b.w + x + c] = 1;
                x += 4;
            }
            return b;
        }

        // Writing over a figure (the start-up notice's caption over Ichigo): the writing is the pixels of the indices
        // only it has, and those of its other indices reached from them in a few steps (its fill, which the figure
        // shares); each is then filled with the commonest of the pixels around it that aren't writing, from the edges in, so
        // the background, the stars and the figure's colours close over it.
        void EraseOverFigure(Image& im, const Patch& p, int x0, int y0, int x1, int y1)
        {
            auto in = [&](const std::vector<int>& list, int v) { return std::find(list.begin(), list.end(), v) != list.end(); };
            const int w = x1 - x0, h = y1 - y0;
            if (w <= 0 || h <= 0)
                return;
            std::vector<uint8_t> sure(size_t(w) * h), marked(size_t(w) * h);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    sure[size_t(y) * w + x] = in(p.sure, im.Get(x0 + x, y0 + y));
            // From the sure pixels outwards through the other text indices, a few steps (the strokes' width): far
            // enough for the writing's fill, not into the figure beyond where the writing touches it.
            constexpr int STEPS = 8;
            std::vector<size_t> front;
            for (size_t i = 0; i < sure.size(); i++)
                if (sure[i])
                {
                    marked[i] = 1;
                    front.push_back(i);
                }
            for (int step = 0; step < STEPS && !front.empty(); step++)
            {
                std::vector<size_t> next;
                for (size_t i : front)
                {
                    int x = int(i % w), y = int(i / w);
                    for (int dy = -1; dy <= 1; dy++)
                        for (int dx = -1; dx <= 1; dx++)
                        {
                            int xx = x + dx, yy = y + dy;
                            if (xx < 0 || yy < 0 || xx >= w || yy >= h)
                                continue;
                            size_t j = size_t(yy) * w + xx;
                            if (!marked[j] && in(p.text, im.Get(x0 + xx, y0 + yy)))
                            {
                                marked[j] = 1;
                                next.push_back(j);
                            }
                        }
                }
                front = std::move(next);
            }
            for (int pass = 0; pass < 256; pass++)
            {
                std::vector<std::pair<size_t, int>> filled;
                for (int y = 0; y < h; y++)
                    for (int x = 0; x < w; x++)
                    {
                        if (!marked[size_t(y) * w + x])
                            continue;
                        int counts[256] = {}, best = -1, n = 0;
                        for (int dy = -1; dy <= 1; dy++)
                            for (int dx = -1; dx <= 1; dx++)
                            {
                                int xx = x0 + x + dx, yy = y0 + y + dy;
                                if ((dx || dy) && xx >= 0 && yy >= 0 && xx < im.w && yy < im.h)
                                {
                                    bool inside = xx >= x0 && yy >= y0 && xx < x1 && yy < y1;
                                    if (inside && marked[size_t(yy - y0) * w + (xx - x0)])
                                        continue;
                                    int v = im.Get(xx, yy);
                                    if (++counts[v] > n)
                                    {
                                        n = counts[v];
                                        best = v;
                                    }
                                }
                            }
                        if (best >= 0)
                            filled.push_back({ size_t(y) * w + x, best });
                    }
                if (filled.empty())
                    break;
                for (auto& f : filled)
                {
                    im.Set(x0 + int(f.first % w), y0 + int(f.first / w), f.second);
                    marked[f.first] = 0;
                }
            }
        }

        void Apply(Image& im, const Patch& p)
        {
            int x0 = std::clamp(p.x, 0, im.w), y0 = std::clamp(p.y, 0, im.h);
            int x1 = std::clamp(p.x + p.w, 0, im.w), y1 = std::clamp(p.y + p.h, 0, im.h);
            auto isText = [&](int v) { return std::find(p.text.begin(), p.text.end(), v) != p.text.end(); };

            // Erase: each text pixel in the box takes the nearest other pixel in its row (outside the text), which
            // rebuilds bars and plain backgrounds behind the writing.
            // With no text indices listed, the whole box is cleared that way.
            std::vector<uint8_t> marked(size_t(im.w) * im.h, 0);
            if (p.garlandRow >= 0)
            {
                std::vector<std::pair<int, int>> clear, edge;
                for (int y = y0; y < y1; y++)
                    for (int x = x0; x < x1; x++)
                    {
                        int v = im.Get(x, y);
                        bool nextToWriting = false;
                        for (int dy = -1; dy <= 1 && !nextToWriting; dy++)
                            for (int dx = -1; dx <= 1; dx++)
                                if (x + dx >= 0 && y + dy >= 0 && x + dx < im.w && y + dy < im.h && isText(im.Get(x + dx, y + dy)))
                                {
                                    nextToWriting = true;
                                    break;
                                }
                        if (y < p.garlandRow && (isText(v) || (v == p.garlandEdge && nextToWriting)))
                            clear.push_back({ x, y });
                        else if (y >= p.garlandRow && isText(v))
                            edge.push_back({ x, y });
                    }
                for (auto [x, y] : clear)
                    im.Set(x, y, 0);
                for (auto [x, y] : edge)
                    im.Set(x, y, p.garlandEdge);
                x1 = x0; // Nothing left for the rows.
            }
            else if (!p.sure.empty())
            {
                EraseOverFigure(im, p, x0, y0, x1, y1);
                x1 = x0; // Nothing left for the rows.
            }
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++)
                    if (p.text.empty() || isText(im.Get(x, y)))
                        marked[size_t(y) * im.w + x] = 1;
            // The colour put back is the commonest one the row has in the box apart from the writing (transparent
            // above a bar, the bar's colour along it); a row that is all writing takes the commonest colour of the
            // whole row outside it.
            // "v": by columns instead (backgrounds of vertical stripes).
            auto commonest = [](const int* c) {
                int best = -1, n = 0;
                for (int v = 0; v < 256; v++)
                    if (c[v] > n)
                    {
                        n = c[v];
                        best = v;
                    }
                return best;
            };
            int lines = p.columns ? x1 - x0 : y1 - y0;
            for (int l = 0; l < lines; l++)
            {
                int counts[256] = {}, outside[256] = {};
                // Only near the box: 24 pixels either side of it along the line.
                int length = p.columns ? im.h : im.w;
                int near0 = std::max(0, (p.columns ? y0 : x0) - 24), near1 = std::min(length, (p.columns ? y1 : x1) + 24);
                for (int k = near0; k < near1; k++)
                {
                    int x = p.columns ? x0 + l : k, y = p.columns ? k : y0 + l;
                    if (marked[size_t(y) * im.w + x])
                        continue;
                    bool in = p.columns ? (y >= y0 && y < y1) : (x >= x0 && x < x1);
                    (in ? counts : outside)[im.Get(x, y)]++;
                }
                int value = p.background >= 0 ? p.background : commonest(counts);
                if (value < 0)
                    value = commonest(outside);
                if (value < 0)
                    value = 0;
                int from = p.columns ? y0 : x0, to = p.columns ? y1 : x1;
                for (int k = from; k < to; k++)
                {
                    int x = p.columns ? x0 + l : k, y = p.columns ? k : y0 + l;
                    if (marked[size_t(y) * im.w + x])
                        im.Set(x, y, value);
                }
            }

            // Draw: bold if it fits the box, centred on it; outlined all round.
            // A patch with no English only erases.
            if (p.english.empty())
                return;
            int ax = p.x, ay = p.y, aw = p.w, ah = p.h;
            if (p.dw > 0 && p.dh > 0)
            {
                ax = p.dx;
                ay = p.dy;
                aw = p.dw;
                ah = p.dh;
            }
            Bitmap b;
            if (p.bold8)
            {
                // From the drawing box's top left, an edge all round: the light colour above and left of the
                // letters, the shadow below and right (the game's labels: dark, yellow, red in battle).
                b = RenderLabel(p.english);
                auto ink = [&](int xx, int yy) {
                    return xx >= 0 && yy >= 0 && xx < b.w && yy < b.h && b.ink[size_t(yy) * b.w + xx];
                };
                int edge = p.highlight >= 0 ? p.highlight : p.outline;
                for (int y = -1; y <= b.h; y++)
                    for (int x = -1; x <= b.w; x++)
                    {
                        int at = 0;
                        if (ink(x, y))
                            at = p.fill;
                        else if (ink(x - 1, y) || ink(x, y - 1) || ink(x - 1, y - 1) || ink(x + 1, y - 1))
                            at = p.outline;
                        else if (ink(x + 1, y) || ink(x, y + 1) || ink(x + 1, y + 1) || ink(x - 1, y + 1))
                            at = edge;
                        if (at)
                            im.Set(ax + 1 + x, ay + 1 + y, at);
                    }
                return;
            }
            if (p.mini)
                b = RenderMini(p.english);
            else
            {
                b = Render(p.english, true, p.scaleX, p.scaleY);
                if (b.w + 2 > aw)
                    b = Render(p.english, false, p.scaleX, p.scaleY);
            }
            int bx = ax + (aw - b.w) / 2, by = ay + (ah - b.h) / 2;
            bx = std::clamp(bx, 1, std::max(1, im.w - b.w - 1));
            for (int y = -1; y <= b.h; y++)
                for (int x = -1; x <= b.w; x++)
                {
                    auto at = [&](int xx, int yy) {
                        return xx >= 0 && yy >= 0 && xx < b.w && yy < b.h && b.ink[size_t(yy) * b.w + xx];
                    };
                    if (at(x, y))
                        im.Set(bx + x, by + y, p.fill);
                    else if (at(x - 1, y) || at(x + 1, y) || at(x, y - 1) || at(x, y + 1) || at(x - 1, y - 1) ||
                        at(x + 1, y - 1) || at(x - 1, y + 1) || at(x + 1, y + 1))
                        im.Set(bx + x, by + y, p.outline);
                }
        }
    }

    int Load(const fs::path& folder)
    {
        g_patches.clear();
        g_count = 0;
        std::ifstream in(folder / "images.txt");
        if (!in)
            return 0;
        std::string line;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty() || line[0] == '#')
                continue;
            size_t bar = line.find(" |");
            if (bar == std::string::npos)
                continue;
            std::istringstream fields(line.substr(0, bar));
            std::string hash, text, scale;
            Patch p;
            fields >> hash >> p.index >> p.x >> p.y >> p.w >> p.h >> p.fill >> p.outline >> text >> scale;
            if (!fields)
                continue;
            p.mini = scale == "m";
            p.bold8 = scale == "b";
            p.scaleX = std::max(1, atoi(scale.c_str()));
            size_t cross = scale.find('x');
            p.scaleY = cross == std::string::npos ? p.scaleX : std::max(1, atoi(scale.c_str() + cross + 1));
            std::string extra;
            while (fields >> extra)
            {
                if (extra.size() > 1 && extra[0] == '@')
                    sscanf(extra.c_str() + 1, "%d,%d,%d,%d", &p.dx, &p.dy, &p.dw, &p.dh);
                else if (extra.size() > 1 && extra[0] == '#')
                    p.background = atoi(extra.c_str() + 1);
                else if (extra == "v")
                    p.columns = true;
                else if (extra.size() > 1 && extra[0] == 'g')
                    sscanf(extra.c_str() + 1, "%d,%d", &p.garlandRow, &p.garlandEdge);
                else if (extra.size() > 1 && extra[0] == '^')
                    p.highlight = atoi(extra.c_str() + 1);
                else if (extra.size() > 1 && extra[0] == '~')
                {
                    std::stringstream sure(extra.substr(1));
                    std::string v;
                    while (std::getline(sure, v, ','))
                        p.sure.push_back(atoi(v.c_str()));
                }
            }
            // "*": no particular indices, the whole box is cleared.
            std::stringstream list(text == "*" ? std::string() : text);
            std::string item;
            while (std::getline(list, item, ','))
                p.text.push_back(atoi(item.c_str()));
            p.english = bar + 3 <= line.size() ? line.substr(bar + 3) : std::string();
            // The font's own codes for the two symbols it has.
            for (auto [utf8, code] : { std::pair<const char*, char>{ "\xE2\x99\xAA", '\x80' }, { "\xE2\x99\xA5", '\x7F' } })
                for (size_t at; (at = p.english.find(utf8)) != std::string::npos;)
                    p.english.replace(at, 3, 1, code);
            g_patches[strtoull(hash.c_str(), nullptr, 16)].push_back(p);
            g_count++;
        }
        fprintf(stderr, "[images] %d picture patches\n", g_count);
        return g_count;
    }

    namespace
    {
        Prompts g_prompts;

        // The pack with the in-game menus' button pictures (D_SYSTEM.BIN, the pack at 452) and its icons.
        constexpr uint64_t ICON_PACK = 0x63aadc00d8996a98ull;
        constexpr int ICON_CIRCLE = 153, ICON_TRIANGLE = 154, ICON_CROSS = 156, ICON_R1 = 130, ICON_L1 = 152;

        // 5x6 pictures for the round button icons: letters and the PlayStation shapes.
        const char* RoundGlyph(char c)
        {
            switch (c)
            {
            case 'A': return ".###." "#...#" "#...#" "#####" "#...#" "#...#";
            case 'B': return "####." "#...#" "####." "#...#" "#...#" "####.";
            case 'X': return "#...#" ".#.#." "..#.." "..#.." ".#.#." "#...#";
            case 'Y': return "#...#" ".#.#." "..#.." "..#.." "..#.." "..#..";
            case 'o': return ".###." "#...#" "#...#" "#...#" "#...#" ".###.";
            case 'x': return "#...#" ".#.#." "..#.." "..#.." ".#.#." "#...#";
            case '^': return "..#.." "..#.." ".#.#." ".#.#." "#...#" "#####";
            case '#': return "#####" "#...#" "#...#" "#...#" "#...#" "#####";
            default: return nullptr;
            }
        }

        // What a controller input looks like on a round icon, and in which of the pack's colours: green (6, the
        // triangle's), bright red (8, the circle's), light blue (13, the cross's) or white (5, the L1/R1 lettering).
        bool RoundLook(int input, controls::Style style, char& glyph, int& colour)
        {
            using namespace controls;
            int face = input == SOUTH ? 0 : input == EAST ? 1 : input == WEST ? 2 : input == NORTH ? 3 : -1;
            if (face < 0)
                return false;
            if (style == Style::PlayStation)
            {
                static const char g[4] = { 'x', 'o', '#', '^' };
                static const int c[4] = { 13, 8, 5, 6 };
                glyph = g[face];
                colour = c[face];
            }
            else if (style == Style::Nintendo)
            {
                static const char g[4] = { 'B', 'A', 'Y', 'X' };
                glyph = g[face];
                colour = 5;
            }
            else
            {
                static const char g[4] = { 'A', 'B', 'X', 'Y' };
                static const int c[4] = { 6, 8, 13, 5 };
                glyph = g[face];
                colour = c[face];
            }
            return true;
        }

        Image IconAt(const uint8_t* d, uint32_t start, uint32_t size, int index)
        {
            uint32_t count = uint32_t(d[2]) | uint32_t(d[3]) << 8;
            if (uint32_t(index) >= count)
                return Image{ nullptr, 0, 0, true };
            const uint8_t* e = d + 4 + index * 16;
            uint32_t offset = uint32_t(e[0]) | uint32_t(e[1]) << 8 | uint32_t(e[2]) << 16 | uint32_t(e[3]) << 24;
            int w = e[8] | e[9] << 8, h = e[10] | e[11] << 8;
            if (offset + uint32_t(w * h / 2) > size)
                return Image{ nullptr, 0, 0, true };
            return Image{ Ram(start + offset), w, h, true };
        }

        // A 12x12 round icon: the face keeps its ring, the symbol inside is replaced.
        void RedrawRound(Image im, int input, controls::Style style, int original)
        {
            char glyph;
            int colour;
            if (!im.pixels || im.w != 12 || im.h != 12 || !RoundLook(input, style, glyph, colour))
                return;
            if (style == controls::Style::PlayStation && input == original)
                return; // As the game draws it.
            for (int y = 2; y < 10; y++)
                for (int x = 2; x < 10; x++)
                {
                    int v = im.Get(x, y);
                    if (v != 0 && v != 10 && v != 11 && v != 12)
                        im.Set(x, y, 10);
                }
            const char* g = RoundGlyph(glyph);
            for (int r = 0; r < 6; r++)
                for (int c = 0; c < 5; c++)
                    if (g[r * 5 + c] == '#')
                        im.Set(3 + c, 3 + r, colour);
        }

        // The 16x16 shoulder icons: "R1" becomes RB (Xbox) or R (Nintendo), in the mini capitals.
        void RedrawShoulder(Image im, int input, controls::Style style, bool right)
        {
            if (!im.pixels || im.w != 16 || im.h != 16 || style == controls::Style::PlayStation)
                return;
            std::string label = controls::PadInputName(input, style);
            if (label.empty() || label.size() > 2)
                return;
            int x0 = right ? 2 : 4, x1 = right ? 13 : 15;
            for (int y = 6; y <= 10; y++)
                for (int x = x0; x < x1; x++)
                {
                    int v = im.Get(x, y);
                    if (v == 5 || v == 11)
                        im.Set(x, y, 10);
                }
            Bitmap b = RenderMini(label);
            int bx = x0 + (x1 - x0 - b.w) / 2;
            for (int y = 0; y < b.h; y++)
                for (int x = 0; x < b.w; x++)
                    if (b.ink[size_t(y) * b.w + x])
                    {
                        im.Set(bx + x, 6 + y, 5);
                        if (im.Get(bx + x + 1, 6 + y) == 10)
                            im.Set(bx + x + 1, 6 + y, 11);
                    }
        }

        void ApplyPrompts(const uint8_t* d, uint32_t start, uint32_t size)
        {
            using namespace controls;
            const Prompts& p = g_prompts;
            RedrawRound(IconAt(d, start, size, ICON_CIRCLE), p.circle, p.style, EAST);
            RedrawRound(IconAt(d, start, size, ICON_CROSS), p.cross, p.style, SOUTH);
            RedrawRound(IconAt(d, start, size, ICON_TRIANGLE), p.triangle, p.style, NORTH);
            RedrawShoulder(IconAt(d, start, size, ICON_R1), p.r1, p.style, true);
            RedrawShoulder(IconAt(d, start, size, ICON_L1), p.l1, p.style, false);
        }
    }

    void SetPrompts(const Prompts& prompts) { g_prompts = prompts; }

    int Count() { return g_count; }

    void OnUnpacked(uint32_t start, uint32_t end)
    {
        if (end <= start + 24 || end - start > 0x100000)
            return;
        const uint8_t* d = Ram(start);
        bool four = d[0] == 'q', eight = d[0] == 'Q';
        if (!(four || eight) || (d[1] != '_' && d[1] != 'X'))
            return;
        uint32_t size = end - start;
        // The pack's bytes are contiguous in RAM (it is unpacked to one block).
        if ((start & psx::RAM_MASK) + size > psx::RAM_SIZE)
            return;
        uint64_t hash = text::Hash(d, size);
        if (hash == ICON_PACK)
            ApplyPrompts(d, start, size);
        auto it = g_patches.find(hash);
        if (it == g_patches.end())
            return;
        uint32_t count = uint32_t(d[2]) | uint32_t(d[3]) << 8;
        for (const Patch& p : it->second)
        {
            if (p.index < 0 || uint32_t(p.index) >= count)
                continue;
            const uint8_t* e = d + 4 + p.index * 16;
            uint32_t offset = uint32_t(e[0]) | uint32_t(e[1]) << 8 | uint32_t(e[2]) << 16 | uint32_t(e[3]) << 24;
            int w = e[8] | e[9] << 8, h = e[10] | e[11] << 8;
            uint32_t bytes = four ? uint32_t(w * h / 2) : uint32_t(w * h);
            if (offset + bytes > size)
                continue;
            Image im{ Ram(start + offset), w, h, four };
            Apply(im, p);
        }
    }
}
