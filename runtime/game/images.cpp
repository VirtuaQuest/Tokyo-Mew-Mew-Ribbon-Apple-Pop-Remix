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

        void Apply(Image& im, const Patch& p)
        {
            int x0 = std::clamp(p.x, 0, im.w), y0 = std::clamp(p.y, 0, im.h);
            int x1 = std::clamp(p.x + p.w, 0, im.w), y1 = std::clamp(p.y + p.h, 0, im.h);
            auto isText = [&](int v) { return std::find(p.text.begin(), p.text.end(), v) != p.text.end(); };

            // Erase: each text pixel in the box takes the nearest other pixel in its row (outside the text), which
            // rebuilds bars and plain backgrounds behind the writing.
            // With no text indices listed, the whole box is cleared that way.
            std::vector<uint8_t> marked(size_t(im.w) * im.h, 0);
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
            p.scaleX = std::max(1, atoi(scale.c_str()));
            size_t cross = scale.find('x');
            p.scaleY = cross == std::string::npos ? p.scaleX : std::max(1, atoi(scale.c_str() + cross + 1));
            std::string extra;
            while (fields >> extra)
            {
                if (extra.size() > 1 && extra[0] == '@')
                    sscanf_s(extra.c_str() + 1, "%d,%d,%d,%d", &p.dx, &p.dy, &p.dw, &p.dh);
                else if (extra.size() > 1 && extra[0] == '#')
                    p.background = atoi(extra.c_str() + 1);
                else if (extra == "v")
                    p.columns = true;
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

    int Count() { return g_count; }

    void OnUnpacked(uint32_t start, uint32_t end)
    {
        if (g_patches.empty() || end <= start + 24 || end - start > 0x100000)
            return;
        const uint8_t* d = Ram(start);
        bool four = d[0] == 'q', eight = d[0] == 'Q';
        if (!(four || eight) || (d[1] != '_' && d[1] != 'X'))
            return;
        uint32_t size = end - start;
        // The pack's bytes are contiguous in RAM (it is unpacked to one block).
        if ((start & psx::RAM_MASK) + size > psx::RAM_SIZE)
            return;
        auto it = g_patches.find(text::Hash(d, size));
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
