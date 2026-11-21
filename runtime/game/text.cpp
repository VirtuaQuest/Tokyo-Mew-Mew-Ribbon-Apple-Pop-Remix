// The game's text, and English in its place.
//
// Two kinds of text:
//  - Pictures: menus and labels are 4 bit images in 'Q'/'q' packs, unpacked by the LZSS routine at 0x8003FB0C.
//  - Strings: dialogue and the like, in the game's own encoding, drawn by DrawString (0x8005BC00) a character at a
//    time with DrawChar (0x8005C3EC) into a canvas of 64x64 cells (the table at 0x801012C0). Codes: below 0xF0 one
//    byte; 0xF0-0xFA a lead byte (code = lead << 8 | next, + 0x1100); FB toggles ASCII mode (flag 0x40), FC inserts
//    another string, FD breaks the line, FE ends a page, FF ends the string.
//
// English strings: DrawString's string is looked up by a hash of its bytes; a translation is written into an arena
// in kernel RAM (unused by the HLE BIOS) as ASCII-mode text, and DrawString draws that instead. DrawChar draws ASCII
// mode characters with this project's proportional font and advances by their width.
#include "text.h"
#include "../hw/cdrom.h"
#include "font.h"
#include "images.h"
#include "game.h"
#include "../core/exec.h"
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

namespace game::text
{
    bool g_english_enabled();

    namespace
    {
        constexpr uint32_t DECOMPRESS = 0x8003FB0C;
        constexpr uint32_t DRAW_STRING = 0x8005BC00; // First instruction: addiu sp, sp, -0x78
        constexpr uint32_t DRAW_CHAR = 0x8005C3EC;   // First instruction: addiu sp, sp, -0x38
        constexpr uint32_t MEASURE_MESSAGE = 0x8005A76C; // Width in pixels of a message, for sizing its box
        constexpr uint32_t CELLS = 0x801012C0;       // 60 bytes per row of 5 cells; the row's buffer at +0x3C
        constexpr uint32_t ARENA = 0x8000A000, ARENA_END = 0x80010000;

        fs::path g_dumpFolder;
        int g_dumped;
        std::vector<uint8_t> g_packedCopy;

        std::unordered_map<uint64_t, std::string> g_english;
        uint32_t g_arenaNext = ARENA;
        bool g_testMode; // MEW_TEXT_TEST: every string shows its hash (to check the drawing).
        bool g_drawingEnglish; // The string DrawString is drawing is one of ours (each call can be a piece of it).
        FILE* g_stringLog; // MEW_TEXT_LOG: every string drawn, as hash and bytes.

        // ---- The LZSS unpacker ----

        // What the game's routine leaves in its registers when it returns (callers may use them).
        struct UnpackRegs
        {
            uint32_t v0, v1, a3, t0;
        };

        uint32_t Unpack(uint32_t dst, uint32_t src, uint32_t& srcEnd, UnpackRegs* regs = nullptr)
        {
            uint32_t mask = 0x80, ctrl = 0;
            auto bit = [&]() -> uint32_t {
                mask = (mask << 1) & 0xFFFF;
                if (mask & 0x100)
                {
                    mask = 1;
                    ctrl = psx::Read8(src++);
                }
                ctrl = (ctrl << 1) & 0xFFFF;
                return (ctrl >> 8) & 1;
            };
            for (;;)
            {
                if (bit())
                {
                    psx::Write8(dst++, psx::Read8(src++));
                    continue;
                }
                uint32_t n;
                int32_t offset;
                if (bit())
                {
                    uint32_t hi = psx::Read8(src++), lo = psx::Read8(src++);
                    uint32_t v = hi << 8 | lo;
                    offset = int32_t(v >> 3) - 0x2000;
                    uint32_t count = v & 7;
                    if (count)
                        n = count + 2;
                    else
                    {
                        n = psx::Read8(src++);
                        if (n == 0)
                        {
                            if (regs)
                            {
                                // The end marker is a long match of length 0: v0 is still its offset, v1 where
                                // it would have copied from.
                                regs->v0 = uint32_t(offset);
                                regs->v1 = dst + uint32_t(offset);
                                regs->a3 = ctrl;
                                regs->t0 = mask;
                            }
                            break;
                        }
                        n += 1;
                    }
                }
                else
                {
                    uint32_t b1 = bit(), b2 = bit();
                    n = (b1 << 1 | b2) + 2;
                    offset = int32_t(psx::Read8(src++)) - 256;
                }
                uint32_t from = dst + uint32_t(offset);
                for (uint32_t i = 0; i < n; i++)
                    psx::Write8(dst++, psx::Read8(from + i));
            }
            srcEnd = src;
            return dst;
        }

        void Dump(uint32_t dst, uint32_t end, uint32_t src, uint32_t srcEnd, uint64_t hash)
        {
            std::error_code ec;
            fs::create_directories(g_dumpFolder, ec);
            char name[64];
            snprintf(name, sizeof(name), "%016llx", (unsigned long long)hash);
            fs::path bin = g_dumpFolder / (std::string(name) + ".bin");
            if (fs::exists(bin))
                return;
            std::vector<uint8_t> out(end - dst);
            for (uint32_t i = 0; i < out.size(); i++)
                out[i] = uint8_t(psx::Read8(dst + i));
            std::vector<uint8_t> packed(g_packedCopy.begin(), g_packedCopy.begin() + std::min<size_t>(g_packedCopy.size(), srcEnd - src));
            std::ofstream(bin, std::ios::binary).write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
            std::ofstream(g_dumpFolder / (std::string(name) + ".src"), std::ios::binary)
                .write(reinterpret_cast<const char*>(packed.data()), std::streamsize(packed.size()));
            std::ofstream(g_dumpFolder / "index.txt", std::ios::app) << name << " dst " << std::hex << dst << " src " << src << " size " << std::dec << out.size()
                                                                     << " packed " << packed.size() << " ra " << std::hex << psx::g_cpu.r[psx::RA] << "\n";
            g_dumped++;
        }

        void DecompressHook(psx::CpuState* c)
        {
            uint32_t dst = c->r[psx::A0], src = c->r[psx::A1], srcEnd;
            if (!g_dumpFolder.empty())
            {
                g_packedCopy.resize(0x80000);
                for (uint32_t i = 0; i < g_packedCopy.size(); i++)
                    g_packedCopy[i] = uint8_t(psx::Read8(src + i));
            }
            UnpackRegs regs{};
            bool reading = psx::cdrom::IsReading();
            uint32_t end = Unpack(dst, src, srcEnd, &regs);
            static const bool log = getenv("MEW_LZSS_LOG") != nullptr;
            if (log)
                fprintf(stderr, "[lzss] dst %08X src %08X packed %u size %u ra %08X%s\n", dst, src, srcEnd - src, end - dst,
                    c->r[psx::RA], reading ? " (CD reading)" : "");
            if (!g_dumpFolder.empty())
            {
                std::vector<uint8_t> out(end - dst);
                for (uint32_t i = 0; i < out.size(); i++)
                    out[i] = uint8_t(psx::Read8(dst + i));
                Dump(dst, end, src, srcEnd, Hash(out.data(), out.size()));
            }
            // English in the pictures this pack holds (if it is one with Japanese drawn in).
            if (g_english_enabled())
                images::OnUnpacked(dst, end);
            // The registers as the game's routine leaves them: a0 past the output, a1 past the input, v0 the end
            // marker's offset (not a pointer).
            c->r[psx::A0] = end;
            c->r[psx::A1] = srcEnd;
            c->r[psx::A2] = 0;
            c->r[psx::A3] = regs.a3;
            c->r[psx::V0] = regs.v0;
            c->r[psx::V1] = regs.v1;
            c->r[psx::T0] = regs.t0;
            c->cycle += int64_t(end - dst) * 4;
            c->pc = c->r[psx::RA];
        }

        // ---- The canvas ----

        struct Cell
        {
            uint32_t address;
            uint16_t right, down;
            uint8_t xoff, yoff, width, height;
        };

        Cell ReadCell(uint32_t a, uint32_t b)
        {
            Cell c;
            c.address = CELLS + a * 60 + b * 12;
            c.right = uint16_t(psx::Read16(c.address + 8));
            c.down = uint16_t(psx::Read16(c.address + 0xA));
            c.xoff = uint8_t(psx::Read8(c.address + 0xC));
            c.yoff = uint8_t(psx::Read8(c.address + 0xD));
            c.width = uint8_t(psx::Read8(c.address + 0xE));
            c.height = uint8_t(psx::Read8(c.address + 0xF));
            return c;
        }

        uint32_t CellBuffer(uint32_t a) { return psx::Read32(CELLS + 0x3C + a * 60); }

        // Sets one 4 bit pixel at canvas position (x, y) of cell (a, b), following the links when it falls outside.
        void PutPixel(uint32_t a, uint32_t b, int x, int y, uint8_t value, bool onlyIfEmpty)
        {
            for (int guard = 0; guard < 16; guard++)
            {
                Cell c = ReadCell(a, b);
                if (c.width == 0 || c.height == 0)
                    return;
                if (x >= c.width)
                {
                    if (c.right == 0xFFFF)
                        return;
                    x -= c.width;
                    a = c.right >> 8;
                    b = c.right & 0xFF;
                    continue;
                }
                if (y >= c.height)
                {
                    if (c.down == 0xFFFF)
                        return;
                    y -= c.height;
                    a = c.down >> 8;
                    b = c.down & 0xFF;
                    continue;
                }
                if (x < 0 || y < 0)
                    return;
                uint32_t buffer = CellBuffer(a);
                int px = x + c.xoff, py = y + c.yoff;
                uint32_t byte = buffer + uint32_t(px >> 1) + uint32_t(py) * 32;
                uint32_t old = psx::Read8(byte);
                int shift = (px & 1) * 4;
                if (onlyIfEmpty && ((old >> shift) & 0xF))
                    return;
                psx::Write8(byte, (old & ~(0xFu << shift)) | (uint32_t(value & 0xF) << shift));
                return;
            }
        }

        // DrawChar for ASCII mode: this project's font, drawn with the game's two colors (1: text, 2: shadow, both plus
        // the color in bits 1-3 of the flags), advancing by the glyph's width.
        void DrawEnglishChar(uint32_t ctx, uint8_t code)
        {
            uint32_t x = psx::Read16(ctx), y = psx::Read16(ctx + 2);
            uint8_t flags = uint8_t(psx::Read8(ctx + 4));
            uint32_t a = psx::Read8(ctx + 5), b = psx::Read8(ctx + 6);
            uint8_t color = flags & 0xE;
            const font::Glyph& g = font::Get(char(code));
            // Shadow first (right and below), then the text over it.
            for (int row = 0; row < font::HEIGHT; row++)
                for (int col = 0; col < g.width; col++)
                    if (g.rows[row] & (1 << col))
                    {
                        PutPixel(a, b, int(x) + col + 1, int(y) + row + 1, uint8_t(2 + color), true);
                        PutPixel(a, b, int(x) + col + 1, int(y) + row, uint8_t(2 + color), true);
                    }
            for (int row = 0; row < font::HEIGHT; row++)
                for (int col = 0; col < g.width; col++)
                    if (g.rows[row] & (1 << col))
                        PutPixel(a, b, int(x) + col, int(y) + row, uint8_t(1 + color), false);

            // Advance, moving to the next cell when past this one (as the game does).
            x += uint32_t(font::Advance(char(code)));
            Cell c = ReadCell(a, b);
            if (c.width && x >= c.width && c.right != 0xFFFF)
            {
                x -= c.width;
                psx::Write8(ctx + 5, c.right >> 8);
                psx::Write8(ctx + 6, c.right & 0xFF);
            }
            psx::Write16(ctx, x);
        }

        void DrawCharHook(psx::CpuState* c)
        {
            uint32_t ctx = c->r[psx::A0], code = c->r[psx::A1] & 0xFFFF;
            uint8_t flags = uint8_t(psx::Read8(ctx + 4));
            if (g_drawingEnglish && code < 0x100)
            {
                DrawEnglishChar(ctx, uint8_t(code));
                c->cycle += 400;
                c->pc = c->r[psx::RA];
                return;
            }
            if (g_stringLog && getenv("MEW_TEXT_LOG_CHARS"))
                fprintf(g_stringLog, "  char %04X at x %u y %u cell %u.%u\n", code, psx::Read16(ctx), psx::Read16(ctx + 2), psx::Read8(ctx + 5), psx::Read8(ctx + 6));
            // The game's own drawing: its first instruction, then the rest of it.
            c->r[psx::SP] -= 0x38;
            c->pc = DRAW_CHAR + 4;
        }

        // ---- Strings ----

        // The bytes of a string, to its end (FF outside an inserted string; pages, FE, are part of it).
        std::vector<uint8_t> ReadString(uint32_t p)
        {
            std::vector<uint8_t> s;
            for (int i = 0; i < 4096; i++)
            {
                uint8_t b = uint8_t(psx::Read8(p + uint32_t(i)));
                s.push_back(b);
                if (b >= 0xF0 && b <= 0xFA)
                {
                    s.push_back(uint8_t(psx::Read8(p + uint32_t(++i))));
                    continue;
                }
                if (b == 0xFC)
                {
                    s.push_back(uint8_t(psx::Read8(p + uint32_t(++i))));
                    s.push_back(uint8_t(psx::Read8(p + uint32_t(++i))));
                    continue;
                }
                if (b == 0xFF)
                    break;
            }
            return s;
        }

        struct Original
        {
            int widestLine = 0;     // Pixels.
            int lines = 1;
            uint8_t typing[3] = {}; // The insertion the game types with (FC xx yy between characters), if any.
            bool typed = false;
        };

        Original Measure(const std::vector<uint8_t>& s)
        {
            Original o;
            int line = 0;
            std::unordered_map<uint32_t, int> fcCounts;
            for (size_t i = 0; i < s.size(); i++)
            {
                uint8_t b = s[i];
                if (b >= 0xF0 && b <= 0xFA)
                {
                    line += 12;
                    i++;
                }
                else if (b == 0xFC && i + 2 < s.size())
                {
                    fcCounts[uint32_t(s[i + 1]) << 8 | s[i + 2]]++;
                    i += 2;
                }
                else if (b == 0xFD || b == 0xFE)
                {
                    o.widestLine = std::max(o.widestLine, line);
                    line = 0;
                    o.lines++;
                }
                else if (b == 0xFF)
                    break;
                else if (b < 0xF0)
                    line += 8;
            }
            o.widestLine = std::max(o.widestLine, line);
            // Typing: one insertion used between most characters.
            for (auto& [v, n] : fcCounts)
                if (n >= 3 && (v & 0xFF) >= 0x20)
                {
                    o.typed = true;
                    o.typing[0] = 0xFC;
                    o.typing[1] = uint8_t(v >> 8);
                    o.typing[2] = uint8_t(v);
                }
            return o;
        }

        // Width in pixels available from a cell along its row of linked cells.
        int RowWidth(uint32_t a, uint32_t b, int x)
        {
            int total = 0;
            for (int guard = 0; guard < 16; guard++)
            {
                Cell c = ReadCell(a, b);
                total += c.width;
                if (c.right == 0xFFFF)
                    break;
                a = c.right >> 8;
                b = c.right & 0xFF;
            }
            return std::max(0, total - x);
        }

        // UTF-8 text from the translation to the game's ASCII mode bytes (♥ and ♪ have their own codes).
        std::vector<uint8_t> EncodeLine(const std::string& text)
        {
            std::vector<uint8_t> out;
            for (size_t i = 0; i < text.size(); i++)
            {
                uint8_t ch = uint8_t(text[i]);
                if (ch < 0x80)
                {
                    out.push_back(ch);
                    continue;
                }
                // Multi-byte UTF-8: the few symbols the font has.
                std::string seq(1, char(ch));
                while (i + 1 < text.size() && (uint8_t(text[i + 1]) & 0xC0) == 0x80)
                    seq += text[++i];
                if (seq == "\xE2\x99\xA5" || seq == "\xE2\x99\xA1") // ♥ ♡
                    out.push_back(0x7F);
                else if (seq == "\xE2\x99\xAA" || seq == "\xE2\x99\xAB") // ♪ ♫
                    out.push_back(0x80);
                else if (seq == "\xE2\x80\xA6") // …
                    out.insert(out.end(), { '.', '.', '.' });
                else if (seq == "\xE2\x80\x94" || seq == "\xE2\x80\x93") // — –
                    out.push_back('-');
                else if (seq == "\xE2\x80\x99" || seq == "\xE2\x80\x98") // ’ ‘
                    out.push_back('\'');
                else if (seq == "\xE2\x80\x9C" || seq == "\xE2\x80\x9D") // “ ”
                    out.push_back('"');
                else
                    out.push_back('?');
            }
            return out;
        }

        int Width(const std::vector<uint8_t>& line)
        {
            int w = 0;
            for (uint8_t ch : line)
                w += font::Advance(char(ch));
            return w;
        }

        // Breaks a paragraph into lines no wider than the space.
        std::vector<std::vector<uint8_t>> Wrap(const std::vector<uint8_t>& text, int width)
        {
            std::vector<std::vector<uint8_t>> lines(1);
            size_t i = 0;
            // A leading space stays: fragments follow a number the game draws itself ("3" + " or more").
            while (i < text.size() && text[i] == ' ')
                lines.back().push_back(text[i++]);
            while (i < text.size())
            {
                size_t j = i;
                while (j < text.size() && text[j] != ' ')
                    j++;
                std::vector<uint8_t> word(text.begin() + i, text.begin() + j);
                std::vector<uint8_t>& line = lines.back();
                std::vector<uint8_t> candidate = line;
                if (!candidate.empty())
                    candidate.push_back(' ');
                candidate.insert(candidate.end(), word.begin(), word.end());
                if (!line.empty() && width > 0 && Width(candidate) > width)
                    lines.push_back(word);
                else
                    line = candidate;
                i = j + 1;
            }
            return lines;
        }

        // The translation as the game's bytes: pages (a line "--" or a form feed) end with FE, lines with FD, the
        // text in ASCII mode. {FC xxyy} keeps an insertion from the original.
        std::vector<uint8_t> Encode(const std::string& english, bool asciiAlready, int width, const Original& original)
        {
            std::vector<uint8_t> out;
            (void)asciiAlready;
            auto setAscii = [&](bool) {};
            std::istringstream in(english);
            std::string line;
            bool firstLine = true;
            while (std::getline(in, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                if (line == "--")
                {
                    setAscii(asciiAlready);
                    out.push_back(0xFE);
                    firstLine = true;
                    continue;
                }
                // Insertions kept from the original.
                std::vector<uint8_t> bytes;
                for (size_t p = 0; p < line.size();)
                {
                    // {X n}: spaces up to n pixels from the start of the line, to line up with the original's columns
                    // (menus whose cursor sits at fixed places).
                    if (line.compare(p, 3, "{X ") == 0 && line.find('}', p) != std::string::npos)
                    {
                        size_t close = line.find('}', p);
                        int to = atoi(line.substr(p + 3, close - p - 3).c_str());
                        int w = 0;
                        for (size_t k = 0; k < bytes.size(); k++)
                        {
                            if (bytes[k] == 0xFC)
                                k += 2;
                            else
                                w += font::Advance(char(bytes[k]));
                        }
                        while (w < to)
                        {
                            bytes.push_back(' ');
                            w += font::Advance(' ');
                        }
                        p = close + 1;
                        continue;
                    }
                    if (line.compare(p, 4, "{FC ") == 0 && p + 9 <= line.size() && line[p + 8] == '}')
                    {
                        unsigned v = unsigned(strtoul(line.substr(p + 4, 4).c_str(), nullptr, 16));
                        bytes.push_back(0xFC);
                        bytes.push_back(uint8_t(v >> 8));
                        bytes.push_back(uint8_t(v));
                        p += 9;
                        continue;
                    }
                    size_t q = std::min(line.find("{FC ", p), line.find("{X ", p));
                    std::string chunk = line.substr(p, q == std::string::npos ? std::string::npos : q - p);
                    auto encoded = EncodeLine(chunk);
                    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
                    p += chunk.size();
                }
                bool hasInsert = std::find(bytes.begin(), bytes.end(), uint8_t(0xFC)) != bytes.end() || line.find("{X ") != std::string::npos;
                std::vector<std::vector<uint8_t>> lines = hasInsert ? std::vector<std::vector<uint8_t>>{ bytes } : Wrap(bytes, width);
                for (auto& l : lines)
                {
                    if (!firstLine)
                        out.push_back(0xFD); // 16 pixels down.
                    firstLine = false;
                    setAscii(true);
                    if (original.typed)
                    {
                        // Typed out like the original: a pause every second character.
                        for (size_t k = 0; k < l.size(); k++)
                        {
                            out.push_back(l[k]);
                            if (k % 2 == 1 && l[k] != ' ' && k + 1 < l.size())
                                out.insert(out.end(), original.typing, original.typing + 3);
                        }
                    }
                    else
                        out.insert(out.end(), l.begin(), l.end());
                }
            }
            setAscii(asciiAlready);
            out.push_back(0xFF);
            return out;
        }

        uint32_t Store(const std::vector<uint8_t>& bytes)
        {
            if (g_arenaNext + bytes.size() + 4 > ARENA_END)
                g_arenaNext = ARENA;
            uint32_t at = g_arenaNext;
            for (size_t i = 0; i < bytes.size(); i++)
                psx::Write8(at + uint32_t(i), bytes[i]);
            g_arenaNext = (at + uint32_t(bytes.size()) + 3) & ~3u;
            return at;
        }

        // The translation's key for a string as the game has it in memory. It ignores the typing pauses the game adds
        // to dialogue when it shows it (FC 00 3E): with them removed, the bytes are the message as stored on the disc.
        // Whatever comes before the first two-byte character (one-byte codes, insertions, the pause the game puts
        // before the first letter) is left out too, so the key starts where the extractor finds the string.
        uint64_t KeyOf(const std::vector<uint8_t>& bytes)
        {
            std::vector<uint8_t> key;
            size_t first = 0;
            while (first < bytes.size() && !(bytes[first] >= 0xF0 && bytes[first] <= 0xFA))
            {
                if (bytes[first] == 0xFF)
                    return Hash(nullptr, 0);
                first += bytes[first] == 0xFC ? 3 : 1;
            }
            for (size_t i = first; i < bytes.size(); i++)
            {
                if (bytes[i] == 0xFC && i + 2 < bytes.size() && bytes[i + 1] == 0x00 && bytes[i + 2] == 0x3E)
                {
                    i += 2;
                    continue;
                }
                key.push_back(bytes[i]);
                if (bytes[i] >= 0xF0 && bytes[i] <= 0xFC && i + 1 < bytes.size())
                {
                    key.push_back(bytes[++i]);
                    if (bytes[i - 1] == 0xFC && i + 1 < bytes.size())
                        key.push_back(bytes[++i]);
                }
            }
            return Hash(key.data(), key.size());
        }

        // The English for a string, if there is one (and English is on).
        const std::string* EnglishFor(uint32_t string)
        {
            if (g_english.empty() || !g_english_enabled())
                return nullptr;
            auto it = g_english.find(KeyOf(ReadString(string)));
            return it == g_english.end() ? nullptr : &it->second;
        }

        // Width in pixels of the widest line of some English, as it will be drawn.
        int EnglishWidth(const std::string& english)
        {
            int widest = 0;
            std::istringstream in(english);
            std::string line;
            while (std::getline(in, line))
            {
                if (line == "--")
                    continue;
                std::string plain;
                for (size_t p = 0; p < line.size(); p++)
                {
                    if (line[p] == '{')
                    {
                        size_t close = line.find('}', p);
                        if (close != std::string::npos)
                        {
                            p = close;
                            continue;
                        }
                    }
                    plain += line[p];
                }
                std::vector<uint8_t> bytes = EncodeLine(plain);
                widest = std::max(widest, Width(bytes));
            }
            return widest;
        }

        // 0x8005A76C: the pixel width of a message (a0: its number), which the game uses to size the box around
        // it (the speaker's name tab, some windows). The original counts 12 pixels for every Japanese character;
        // with English in place, the box is sized to the English.
        void MeasureMessageHook(psx::CpuState* c)
        {
            uint32_t id = c->r[psx::A0] & 0xFFFF;
            uint32_t group = (id >> 6) & 0x3C, index = (id & 0xFF) * 4;
            uint32_t table = psx::Read32(0x8001E770);
            uint32_t base = table + psx::Read32(table + group) + group;
            uint32_t entry = base + index;
            uint32_t offset = uint32_t(psx::Read8(entry)) | uint32_t(psx::Read8(entry + 1)) << 8 |
                uint32_t(psx::Read8(entry + 2)) << 16 | uint32_t(psx::Read8(entry + 3)) << 24;
            uint32_t string = base + offset + index;
            if (const std::string* english = EnglishFor(string))
            {
                c->r[psx::V0] = uint32_t(std::min(EnglishWidth(*english), 0x140));
                c->pc = c->r[psx::RA];
                return;
            }
            // Not translated: what the original routine works out. 8 pixels a one-byte code, 12 a character,
            // FC xx yy skipped (two more bytes when yy is 3C), other control codes skipped, to the end (FF). A
            // message 320 pixels wide or more gives 0.
            uint32_t width = 0, p = string;
            for (;;)
            {
                if (width >= 0x140)
                {
                    width = 0;
                    break;
                }
                uint8_t b = psx::Read8(p);
                if (b < 0xF0)
                {
                    width += 8;
                    p += 1;
                }
                else if (b < 0xFA)
                {
                    width += 12;
                    p += 2;
                }
                else if (b == 0xFF)
                    break;
                else if (b == 0xFC)
                    p += psx::Read8(p + 2) == 0x3C ? 5 : 3;
                else
                    p += 1;
            }
            c->r[psx::V0] = width;
            c->pc = c->r[psx::RA];
        }

        void DrawStringHook(psx::CpuState* c)
        {
            uint32_t sp = c->r[psx::SP];
            uint32_t string = psx::Read32(sp + 0x10);
            uint32_t flags = c->r[psx::A1] & 0xFF;
            bool inArena = string >= ARENA && string < ARENA_END;
            if (!inArena && (g_english.size() || g_testMode || g_stringLog))
            {
                std::vector<uint8_t> bytes = ReadString(string);
                uint64_t h = KeyOf(bytes);
                if (g_stringLog)
                {
                    fprintf(g_stringLog, "%016llx ra %08X cell %u x %u y %u flags %02X chain %d |", (unsigned long long)h, c->r[psx::RA], c->r[psx::A0] & 0xFF,
                        c->r[psx::A2] & 0xFFFF, c->r[psx::A3] & 0xFFFF, flags, RowWidth(c->r[psx::A0] & 0xFF, 0, int(c->r[psx::A2] & 0xFFFF)));
                    for (uint8_t b : bytes)
                        fprintf(g_stringLog, " %02X", b);
                    fprintf(g_stringLog, "\n");
                    fflush(g_stringLog);
                }
                std::string english;
                auto it = g_english.find(h);
                if (it != g_english.end() && g_english_enabled())
                    english = it->second;
                else if (g_testMode)
                {
                    char t[64];
                    snprintf(t, sizeof(t), "Text %016llx, and some more words to wrap.", (unsigned long long)h);
                    english = t;
                }
                // Flag 0x20 continues a string drawn in pieces (typed dialogue): only its first piece is replaced, and the
                // rest then comes from the English the game keeps reading.
                if (!english.empty() && !(flags & 0x20))
                {
                    uint32_t a = c->r[psx::A0] & 0xFF;
                    int x = int(c->r[psx::A2] & 0xFFFF);
                    Original original = Measure(bytes);
                    int chain = RowWidth(a, 0, x);
                    // Text of several lines (and dialogue) wraps at the original's widest line, at least the usual
                    // dialogue width; a one-line label is never wrapped, only kept within the canvas.
                    int width = original.lines > 1 || original.typed ? std::max(original.widestLine, 240) : chain;
                    width = std::min(std::max(width, 24), chain);
                    std::vector<uint8_t> encoded = Encode(english, (flags & 0x40) != 0, width, original);
                    string = Store(encoded);
                    psx::Write32(sp + 0x10, string);
                }
            }
            g_drawingEnglish = string >= ARENA && string < ARENA_END;
            c->r[psx::SP] -= 0x78;
            c->pc = DRAW_STRING + 4;
        }
    }

    bool g_english_enabled() { return game::g_english; }

    uint64_t Hash(const uint8_t* data, size_t size)
    {
        // FNV-1a, 64 bit.
        uint64_t h = 0xCBF29CE484222325ull;
        for (size_t i = 0; i < size; i++)
        {
            h ^= data[i];
            h *= 0x100000001B3ull;
        }
        return h;
    }

    void SetDumpFolder(const fs::path& folder) { g_dumpFolder = folder; }

    // translation/english.txt: an entry is a line "@<hash>" and the English after it, up to the next "@" line.
    // Lines of the English are kept as forced line breaks; a line "--" starts a new page; lines starting with '#'
    // are comments.
    bool LoadTranslation(const fs::path& folder)
    {
        g_english.clear();
        std::ifstream in(folder / "english.txt");
        if (!in)
            return false;
        std::string line, text;
        uint64_t key = 0;
        bool have = false;
        auto flush = [&]() {
            if (!have)
                return;
            while (!text.empty() && (text.back() == '\n' || text.back() == ' '))
                text.pop_back();
            if (!text.empty())
                g_english[key] = text;
            text.clear();
        };
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (!line.empty() && line[0] == '#')
                continue;
            if (!line.empty() && line[0] == '@')
            {
                flush();
                key = strtoull(line.c_str() + 1, nullptr, 16);
                have = true;
                continue;
            }
            if (have)
                text += line + "\n";
        }
        flush();
        fprintf(stderr, "[text] %zu translated strings\n", g_english.size());
        return true;
    }

    void Install()
    {
        // MEW_GAME_LZSS: leave the game's own decompressor in place (to compare).
        if (!getenv("MEW_GAME_LZSS"))
            psx::ExecSetNative(DECOMPRESS, DecompressHook);
        psx::ExecSetNative(DRAW_STRING, DrawStringHook);
        psx::ExecSetNative(MEASURE_MESSAGE, MeasureMessageHook);
        psx::ExecSetNative(DRAW_CHAR, DrawCharHook);
        g_testMode = getenv("MEW_TEXT_TEST") != nullptr;
        if (const char* log = getenv("MEW_TEXT_LOG"))
            fopen_s(&g_stringLog, log, "a");
    }
}
