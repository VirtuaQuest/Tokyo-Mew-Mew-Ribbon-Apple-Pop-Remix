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
#include "dialogue.h"
#include "field.h"
#include "../core/exec.h"
#include "../core/mem.h"
#include "../core/state.h"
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
        std::string WithButtonNames(std::string text);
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
            {
                uint32_t start = dst & psx::RAM_MASK, size = end - dst;
                uint64_t h = start + size <= psx::RAM_SIZE ? Hash(psx::g_ram + start, size) : 0;
                fprintf(stderr, "[lzss] dst %08X src %08X packed %u size %u ra %08X hash %016llx%s\n", dst, src, srcEnd - src, size,
                    c->r[psx::RA], (unsigned long long)h, reading ? " (CD reading)" : "");
            }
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

        // The game's one-byte codes as ASCII (0 when the font has nothing for one): 00 space, 01-1A A-Z, 1B-34 a-z,
        // 36-3F 0-9, then . / = + - %.
        char GameToAscii(uint8_t b)
        {
            static const char symbols[] = "0123456789.\0\0\0\0/=+-\0%";
            if (b == 0x00)
                return ' ';
            if (b <= 0x1A)
                return char('A' + b - 0x01);
            if (b <= 0x34)
                return char('a' + b - 0x1B);
            if (b >= 0x36 && b <= 0x4A)
                return symbols[b - 0x36];
            return 0;
        }

        void DrawCharHook(psx::CpuState* c)
        {
            uint32_t ctx = c->r[psx::A0], code = c->r[psx::A1] & 0xFFFF;
            uint8_t flags = uint8_t(psx::Read8(ctx + 4));
            if (g_drawingEnglish && code < 0x100)
            {
                // A one-byte code from the game's own memory (a number or name it inserts into our English) is in
                // the game's encoding, not ASCII. DrawString (s4) has just read it.
                uint32_t from = (c->r[20] - 1) & 0x1FFFFFFF;
                if (from < (ARENA & 0x1FFFFFFF) || from >= (ARENA_END & 0x1FFFFFFF))
                {
                    char ascii = GameToAscii(uint8_t(code));
                    if (ascii)
                        code = uint8_t(ascii);
                }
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
                    // A picture (FC xx 20, xx odd): four bytes of operands, which may be anything.
                    if (s.back() == 0x20 && (s[s.size() - 2] & 1))
                        for (int k = 0; k < 4; k++)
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

        size_t InsertLength(const std::vector<uint8_t>& line, size_t i);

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
                    i += InsertLength(s, i) - 1;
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
            // Typing: one pause (FC 00 yy, in practice FC 00 3E) used between most characters. Not FC FF FF, which a
            // block of values (the status screen) repeats, nor FC 00 20, a color.
            for (auto& [v, n] : fcCounts)
                if (n >= 3 && (v >> 8) == 0 && (v & 0xFF) > 0x20)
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

        // How many bytes an insertion at line[i] takes (FC xx yy, and FC xx 20 with xx odd has four more), or 0.
        size_t InsertLength(const std::vector<uint8_t>& line, size_t i)
        {
            if (line[i] != 0xFC)
                return 0;
            size_t n = (i + 2 < line.size() && line[i + 2] == 0x20 && (line[i + 1] & 1)) ? 7 : 3;
            return std::min(n, line.size() - i);
        }

        int Width(const std::vector<uint8_t>& line)
        {
            int w = 0;
            for (size_t i = 0; i < line.size(); i++)
            {
                if (size_t n = InsertLength(line, i))
                {
                    i += n - 1; // A pause takes no room (only pauses are in text that wraps).
                    continue;
                }
                w += font::Advance(char(line[i]));
            }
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
                    j += std::max<size_t>(1, InsertLength(text, j)); // An insertion's bytes are never split.
                j = std::min(j, text.size());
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
                            if (size_t n = InsertLength(bytes, k))
                                k += n - 1;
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
                    // {FC xx20 aabbccdd}: a picture with its operands (from {LEAD}).
                    if (line.compare(p, 4, "{FC ") == 0 && p + 18 <= line.size() && line[p + 8] == ' ' && line[p + 17] == '}')
                    {
                        unsigned v = unsigned(strtoul(line.substr(p + 4, 4).c_str(), nullptr, 16));
                        bytes.push_back(0xFC);
                        bytes.push_back(uint8_t(v >> 8));
                        bytes.push_back(uint8_t(v));
                        for (int k = 0; k < 4; k++)
                            bytes.push_back(uint8_t(strtoul(line.substr(p + 9 + 2 * k, 2).c_str(), nullptr, 16)));
                        p += 18;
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
                // A line with an insertion other than a pause (a name, a number, a colour) or columns is kept as it is.
                bool hasInsert = line.find("{X ") != std::string::npos;
                for (size_t k = 0; k < bytes.size(); k++)
                    if (size_t n = InsertLength(bytes, k))
                    {
                        if (n != 3 || bytes[k + 2] != 0x3E)
                            hasInsert = true;
                        k += n - 1;
                    }
                std::vector<std::vector<uint8_t>> lines = hasInsert ? std::vector<std::vector<uint8_t>>{ bytes } : Wrap(bytes, width);
                for (auto& l : lines)
                {
                    if (!firstLine)
                        out.push_back(0xFD); // 16 pixels down.
                    firstLine = false;
                    setAscii(true);
                    if (original.typed)
                    {
                        // Typed out like the original: a pause every second character. Insertions (a pause of the
                        // translation's own, a name) go in whole and don't count.
                        int letters = 0;
                        for (size_t k = 0; k < l.size(); k++)
                        {
                            if (size_t n = InsertLength(l, k))
                            {
                                out.insert(out.end(), l.begin() + ptrdiff_t(k), l.begin() + ptrdiff_t(k + n));
                                k += n - 1;
                                continue;
                            }
                            out.push_back(l[k]);
                            if (letters++ % 2 == 1 && l[k] != ' ' && k + 1 < l.size() && l[k + 1] != 0xFC)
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

        // What a string has before its first two-byte character (which its key leaves out), as translation text: a
        // number or name the game inserts (FC xx yy, kept as {FC xxyy}) and one-byte letters and digits, so "{LEAD}" in
        // the English can put them back ("2" in "2-Person Room", a name before "'s level rose"). Typing pauses go.
        std::string LeadOf(const std::vector<uint8_t>& bytes)
        {
            std::string lead;
            for (size_t i = 0; i < bytes.size() && !(bytes[i] >= 0xF0 && bytes[i] <= 0xFA); i++)
            {
                uint8_t b = bytes[i];
                if (b == 0xFF || b == 0xFE)
                    break;
                if (b == 0xFD)
                {
                    lead += '\n';
                    continue;
                }
                if (b == 0xFC)
                {
                    if (i + 2 >= bytes.size())
                        break;
                    // A picture (FC xx 20, xx odd) keeps its four bytes of operands: {FC xx20 aabbccdd}. Read as
                    // letters they would garble the line (the item exchange's "[picture][number] points").
                    if (bytes[i + 2] == 0x20 && (bytes[i + 1] & 1) && i + 6 < bytes.size())
                    {
                        char t[32];
                        snprintf(t, sizeof(t), "{FC %02X20 %02X%02X%02X%02X}", bytes[i + 1], bytes[i + 3], bytes[i + 4], bytes[i + 5], bytes[i + 6]);
                        lead += t;
                        i += 6;
                        continue;
                    }
                    if (!(bytes[i + 1] == 0x00 && bytes[i + 2] == 0x3E))
                    {
                        char t[16];
                        snprintf(t, sizeof(t), "{FC %02X%02X}", bytes[i + 1], bytes[i + 2]);
                        lead += t;
                    }
                    i += 2;
                    continue;
                }
                if (char ascii = GameToAscii(b))
                    lead += ascii;
            }
            return lead;
        }

        // The English for a string, if there is one (and English is on).
        const std::string* EnglishFor(uint32_t string)
        {
            if (g_english.empty() || !g_english_enabled())
                return nullptr;
            auto it = g_english.find(KeyOf(ReadString(string)));
            return it == g_english.end() ? nullptr : &it->second;
        }

        // A message's string: group (0-11) and index into the table at 0x8001E770, as DrawString's insertions and
        // MeasureMessage find it.
        uint32_t MessageAddress(uint32_t group, uint32_t index)
        {
            uint32_t table = psx::Read32(0x8001E770);
            uint32_t base = table + psx::Read32(table + group * 4) + group * 4;
            uint32_t entry = base + index * 4;
            return base + psx::Read32(entry) + index * 4;
        }

        // ---- Insertions ----
        // FC xx yy inserts something: when xx or yy is FF, DrawString takes the value from a queue its caller filled
        // (the routine at 0x8003AE90: a ring of bytes at 0x80111000-0x80111400, read pointer at 0x800FFB74, count at
        // 0x800FFB78), xx first. yy below 12 inserts message xx of group yy, which DrawString draws inline, so a
        // translation of it never gets looked up. ExpandInserts takes those values from the queue itself, writes them
        // in (FC xx yy) and puts the English of the inserted messages in their place; the game then reads the same
        // values in the same order as it would have.
        constexpr uint32_t ARGS_BEGIN = 0x80111000, ARGS_END = 0x80111400, ARGS_READ = 0x800FFB74, ARGS_COUNT = 0x800FFB78;

        bool HasPop(const std::vector<uint8_t>& s)
        {
            for (size_t i = 0; i < s.size(); i++)
            {
                if (s[i] >= 0xF0 && s[i] <= 0xFA)
                    i++;
                else if (s[i] == 0xFC && i + 2 < s.size())
                {
                    if (s[i + 1] == 0xFF || s[i + 2] == 0xFF)
                        return true;
                    i += 2;
                }
                else if (s[i] == 0xFF)
                    break;
            }
            return false;
        }

        struct Queue
        {
            uint32_t read;
            int taken = 0;
            uint8_t Take()
            {
                uint8_t v = uint8_t(psx::Read8(read));
                if (++read == ARGS_END)
                    read = ARGS_BEGIN;
                taken++;
                return v;
            }
        };

        // Where DrawString is in the canvas, as far as it decides whether it goes on: a position (FC xx yy, yy from 80) or
        // a line break past the last cell ends the string there, and the values its remaining insertions would have
        // taken stay in the queue for the next string. The item exchange counts on it: its list has eight rows of
        // insertions, the canvas has room for six, and only six are queued.
        struct Place
        {
            uint32_t root, a, b = 0;
            int y = 0;
            bool small; // Flag 40 (the game's ASCII mode): lines of 8 pixels, not 16.
            bool ended = false;

            void MoveTo(int x, int newY)
            {
                a = root;
                b = 0;
                y = newY;
                for (int guard = 0; guard < 32 && !ended; guard++)
                {
                    Cell c = ReadCell(a, b);
                    const bool across = x >= c.width;
                    if (!across && y < c.height)
                        return;
                    const uint16_t next = across ? c.right : c.down;
                    (across ? x : y) -= across ? c.width : c.height;
                    Follow(next);
                }
            }

            void NewLine()
            {
                y += small ? 8 : 16;
                Cell c = ReadCell(a, b);
                if (y < c.height)
                    return;
                y -= c.height;
                Follow(c.down);
            }

            void Follow(uint16_t link)
            {
                if (link == 0xFFFF)
                    ended = true;
                a = link >> 8;
                b = link & 0xFF;
            }
        };

        // False when it can't be done exactly (a value of FF, which can't be written in; an untranslated inserted
        // message that takes values itself; nesting too deep). The result is drawn as ours (ASCII), so the game's
        // one-byte codes in "in" are turned into ASCII unless it already is.
        uint64_t g_lastMessage; // The last message inserted with English (its key).

        bool Expand(const std::vector<uint8_t>& in, bool ascii, Queue& q, Place& place, std::vector<uint8_t>& out, bool& english, int depth)
        {
            if (depth > 6)
                return false;
            for (size_t i = 0; i < in.size() && !place.ended;)
            {
                uint8_t b = in[i];
                if (b == 0xFF)
                    break;
                if (b == 0xFB)
                    place.small = !place.small;
                else if (b == 0xFD)
                {
                    place.NewLine();
                    if (place.ended)
                        break;
                }
                if (b >= 0xF0 && b <= 0xFA && i + 1 < in.size())
                {
                    out.push_back(b);
                    out.push_back(in[i + 1]);
                    i += 2;
                    continue;
                }
                if (b != 0xFC || i + 2 >= in.size())
                {
                    char a = ascii || b >= 0xF0 ? 0 : GameToAscii(b);
                    out.push_back(a ? uint8_t(a) : b);
                    i++;
                    continue;
                }
                uint8_t xx = in[i + 1], yy = in[i + 2];
                i += 3;
                if (xx == 0xFF)
                    xx = q.Take();
                if (yy == 0xFF)
                    yy = q.Take();
                // yy below 12: message xx of group yy. 12-17: a string the game put together in the buffer at
                // 0x80111600 (the memory card screens' messages, among others), found through the offsets at
                // 0x80111400 (xx a byte offset, yy's low bit the second half).
                if (yy < 18)
                {
                    uint32_t at = yy < 12 ? MessageAddress(yy, xx) : 0x80111600 + psx::Read16(0x80111400 + (((yy & 1u) << 8) | xx));
                    if (const std::string* e = EnglishFor(at))
                    {
                        if (depth == 0) // (Not a name inserted into it.)
                            g_lastMessage = KeyOf(ReadString(at));
                        std::string text = WithButtonNames(*e);
                        for (size_t p; (p = text.find("{LEAD}")) != std::string::npos;)
                            text.replace(p, 6, LeadOf(ReadString(at)));
                        std::vector<uint8_t> inner = Encode(text, true, 100000, Original{});
                        if (!Expand(inner, true, q, place, out, english, depth + 1))
                            return false;
                        english = true;
                        continue;
                    }
                    if (HasPop(ReadString(at)))
                        return false;
                }
                if (xx == 0xFF || yy == 0xFF)
                    return false;
                if (yy >= 0x80)
                {
                    place.MoveTo((xx & 63) * 8, (yy & 63) * 8);
                    if (place.ended)
                        break;
                }
                out.push_back(0xFC);
                out.push_back(xx);
                out.push_back(yy);
                // FC xx 20 with xx odd draws a picture: four bytes of operands follow, copied as they are.
                if (yy == 0x20 && (xx & 1))
                    for (int k = 0; k < 4 && i < in.size(); k++)
                        out.push_back(in[i++]);
            }
            return true;
        }

        // The string with its insertions resolved, if any inserted message has English (and nothing is taken from
        // the queue otherwise).
        bool ExpandInserts(const std::vector<uint8_t>& s, bool ascii, uint32_t cell, int x, int y, uint32_t flags, std::vector<uint8_t>& out)
        {
            if (std::find(s.begin(), s.end(), uint8_t(0xFC)) == s.end())
                return false;
            Queue q{ psx::Read32(ARGS_READ) };
            if (q.read < ARGS_BEGIN || q.read >= ARGS_END)
                return false;
            out.clear();
            bool english = false;
            Place place{ cell, cell };
            place.small = (flags & 0x40) != 0;
            place.MoveTo(x, y);
            if (!Expand(s, ascii, q, place, out, english, 0) || !english)
                return false;
            out.push_back(0xFF);
            psx::Write32(ARGS_READ, q.read);
            psx::Write16(ARGS_COUNT, uint16_t(psx::Read16(ARGS_COUNT) - q.taken));
            return true;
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

        // The game's characters are solid boxes (DrawChar writes whole bytes), so its text always covers what was
        // there before; ours only sets its ink. Before English is drawn where the game's own string was, the area
        // that string would have covered (and the English's, if wider) is cleared, so a shorter label never shows
        // the end of a longer one drawn before it (a move's power in battle, for one).
        void ClearUnder(uint32_t a, int x, int y, const Original& original, const std::vector<uint8_t>& english)
        {
            int width = original.widestLine, lines = original.lines, line = 0, pen = 0;
            for (size_t i = 0; i < english.size(); i++)
            {
                uint8_t b = english[i];
                if (b == 0xFF)
                    break;
                if (b == 0xFD || b == 0xFE)
                {
                    width = std::max(width, pen);
                    pen = 0;
                    line++;
                }
                else if (b == 0xFC)
                {
                    pen += 24; // An inserted value (a number, a name).
                    i += InsertLength(english, i) - 1;
                }
                else if (b != 0xFB)
                    pen += font::Advance(char(b));
            }
            width = std::max(width, pen) + 1;
            lines = std::max(lines, line + 1);
            for (int l = 0; l < lines; l++)
                for (int row = 0; row < 12; row++)
                    for (int col = 0; col < width; col++)
                        PutPixel(a, 0, x + col, y + l * 16 + row, 0, false);
        }

        // ---- Button names ----
        std::string g_buttonNames[16] = { "Select", "L3", "R3", "Start", "Up", "Right", "Down", "Left", "L2", "R2", "L1", "R1",
            "Triangle", "Circle", "Cross", "Square" };
        const char* const PS_BUTTONS[16] = { "Select", "L3", "R3", "Start", "Up", "Right", "Down", "Left", "L2", "R2", "L1", "R1",
            "Triangle", "Circle", "Cross", "Square" };

        // "{BTN Circle}" in the English as the name of the button the player presses for it.
        std::string WithButtonNames(std::string text)
        {
            for (size_t at; (at = text.find("{BTN ")) != std::string::npos;)
            {
                size_t close = text.find('}', at);
                if (close == std::string::npos)
                    break;
                std::string which = text.substr(at + 5, close - at - 5), name = which;
                for (int bit = 0; bit < 16; bit++)
                    if (which == PS_BUTTONS[bit] && !g_buttonNames[bit].empty())
                        name = g_buttonNames[bit];
                text.replace(at, close + 1 - at, name);
            }
            return text;
        }

        // ---- Text shown a few lines at a time (the animal encyclopedia's descriptions and the like) ----
        //
        // The game copies lines [a0, a0 + a1) of the whole text at a3 into the buffer at a2, and draws the buffer. It
        // returns 1 if more lines follow (the arrow, and scrolling on), 0 if the text ended in them, -1 if none were
        // left. The copy is no string of the translation, so with English for the whole text the lines are the
        // English's, wrapped to the box, and the answer counts them.
        constexpr uint32_t COPY_LINES = 0x8005D53C; // First instruction: addiu sp, sp, -0x28

        struct Page
        {
            uint32_t buffer = 0;
            std::string english; // Its lines, "\n" between them.
        };
        Page g_page;

        void CopyLinesHook(psx::CpuState* c)
        {
            uint32_t skip = c->r[psx::A0] & 0xFF, count = c->r[psx::A1] & 0xFF, buffer = c->r[psx::A2], text = c->r[psx::A3];
            g_page = Page{};
            if (g_english_enabled() && count > 0)
            {
                std::vector<uint8_t> whole = ReadString(text);
                auto it = g_english.find(KeyOf(whole));
                // (With an insertion the lines could not be told apart from the game's own; none of these texts has one.)
                if (it != g_english.end() && it->second.find("{FC") == std::string::npos)
                {
                    std::vector<uint8_t> encoded = Encode(WithButtonNames(it->second), true, std::max(Measure(whole).widestLine, 240), Original{});
                    std::vector<std::string> lines(1);
                    for (uint8_t b : encoded)
                    {
                        if (b == 0xFF)
                            break;
                        if (b == 0xFD || b == 0xFE)
                            lines.emplace_back();
                        else
                            lines.back() += char(b);
                    }
                    int32_t result;
                    if (skip >= lines.size())
                    {
                        psx::Write8(buffer, 0xFF);
                        result = -1;
                    }
                    else
                    {
                        for (size_t i = skip; i < std::min<size_t>(skip + count, lines.size()); i++)
                            g_page.english += (i > skip ? "\n" : "") + (lines[i].empty() ? std::string(" ") : lines[i]);
                        g_page.buffer = buffer;
                        // Something for the game to draw, replaced as it is drawn.
                        psx::Write8(buffer, 0xF1);
                        psx::Write8(buffer + 1, 0x03);
                        psx::Write8(buffer + 2, 0xFF);
                        result = skip + count < lines.size() ? 1 : 0;
                    }
                    c->r[psx::V0] = uint32_t(result);
                    c->pc = c->r[psx::RA];
                    return;
                }
            }
            c->r[psx::SP] -= 0x28;
            c->pc = COPY_LINES + 4;
        }

        // A drawn string as plain text for the dialogue log, in the font's codes: our English (ASCII mode in the
        // arena) as it is, line breaks as spaces, insertions and the typing pauses left out.
        std::string PlainText(uint32_t string)
        {
            if (string < ARENA || string >= ARENA_END)
                return "(not translated)";
            std::string out;
            for (uint32_t p = string, end = string + 4096; p < end;)
            {
                uint8_t b = psx::Read8(p);
                if (b == 0xFF)
                    break;
                if (b == 0xFC)
                {
                    p += 3;
                    continue;
                }
                p++;
                if (b == 0xFD || b == 0xFE || b == ' ')
                {
                    if (!out.empty() && out.back() != ' ')
                        out += ' ';
                }
                else if (b >= 0x21 && b <= 0x80)
                    out += char(b);
            }
            while (!out.empty() && out.back() == ' ')
                out.pop_back();
            return out;
        }

        void DrawStringHook(psx::CpuState* c)
        {
            uint32_t sp = c->r[psx::SP];
            uint32_t string = psx::Read32(sp + 0x10);
            uint32_t flags = c->r[psx::A1] & 0xFF;
            bool inArena = string >= ARENA && string < ARENA_END;
            if (inArena && g_stringLog)
                fprintf(g_stringLog, "(arena string %08X) ra %08X cell %u flags %02X\n", string, c->r[psx::RA], c->r[psx::A0] & 0xFF, flags);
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
                    // The values queued for its insertions.
                    uint32_t read = psx::Read32(0x800FFB74);
                    int queued = psx::Read16(0x800FFB78);
                    if (read >= 0x80111000 && read < 0x80111400)
                    {
                        fprintf(g_stringLog, " [queue%s", queued > 0 ? "" : " (none counted; next:");
                        for (int k = 0; k < (queued > 0 ? std::min(queued, 12) : 4); k++)
                            fprintf(g_stringLog, " %02X", psx::Read8(0x80111000 + ((read - 0x80111000 + k) & 0x3FF)));
                        fprintf(g_stringLog, "]");
                    }
                    fprintf(g_stringLog, "\n");
                    fflush(g_stringLog);
                }
                std::string english;
                auto it = g_english.find(h);
                if (it != g_english.end() && g_english_enabled())
                    english = it->second;
                if (english.empty() && g_page.buffer == string && !g_page.english.empty() && g_english_enabled())
                    english = g_page.english;
                // The menu's Map away from the machine is this project's map, which doesn't travel.
                if (h == 0x1b32970e5d530c9eull && !english.empty() && field::MapIsOurs())
                    english = "See where you can go: a map of this area and the ones around it.";
                // The save screen, after "Saving your game and system data...": the game draws its next message
                // from the insertion queue without putting anything in it, which leaves an empty box waiting for a
                // button. It is the end of the save, so it says so.
                constexpr uint64_t SAVING = 0x7c161f81644c9337ull, SAVED = 0x568785cc6735875dull;
                if (english.empty() && g_english_enabled() && g_lastMessage == SAVING && int16_t(psx::Read16(ARGS_COUNT)) <= 0 &&
                    bytes.size() >= 3 && bytes[0] == 0xFC && bytes[1] == 0xFF && bytes[2] == 0xFF && (bytes.size() == 3 || bytes[3] == 0xFF))
                {
                    auto saved = g_english.find(SAVED);
                    if (saved != g_english.end())
                        english = saved->second;
                    g_lastMessage = 0;
                }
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
                    english = WithButtonNames(english);
                    for (size_t at; (at = english.find("{LEAD}")) != std::string::npos;)
                        english.replace(at, 6, LeadOf(bytes));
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
                // Inserted messages (names, skills) in English too.
                static const bool noInserts = getenv("MEW_NO_INSERT_ENGLISH") != nullptr;
                if (!(flags & 0x20) && g_english_enabled() && !g_english.empty() && !noInserts)
                {
                    bool ours = string >= ARENA && string < ARENA_END;
                    std::vector<uint8_t> expanded;
                    if (ExpandInserts(ours ? ReadString(string) : bytes, ours, c->r[psx::A0] & 0xFF, int(c->r[psx::A2] & 0xFFFF),
                                      int(c->r[psx::A3] & 0xFFFF), flags, expanded))
                    {
                        string = Store(expanded);
                        psx::Write32(sp + 0x10, string);
                    }
                }
                if (string >= ARENA && string < ARENA_END && !(flags & 0x20))
                {
                    Original original = Measure(bytes);
                    if (!original.typed)
                        ClearUnder(c->r[psx::A0] & 0xFF, int(c->r[psx::A2] & 0xFFFF), int(c->r[psx::A3] & 0xFFFF), original, ReadString(string));
                }
                if (g_stringLog && string >= ARENA && string < ARENA_END)
                {
                    fprintf(g_stringLog, "  =>");
                    for (uint8_t b : ReadString(string))
                        fprintf(g_stringLog, " %02X", b);
                    fprintf(g_stringLog, "\n");
                }
            }
            g_drawingEnglish = string >= ARENA && string < ARENA_END;
            // Dialogue (and the speaker's name before it) for the dialogue log.
            if (!(flags & 0x20))
            {
                uint32_t ra = c->r[psx::RA];
                if (ra == 0x800ADD90)
                    dialogue::OnLine(PlainText(string));
                else if (ra == 0x8005E16C && (c->r[psx::A0] & 0xFF) == 5)
                    dialogue::OnName(PlainText(string));
            }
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

    std::string MessageText(uint32_t number)
    {
        const uint32_t string = MessageAddress(number >> 8, number & 255);
        const std::string* english = EnglishFor(string);
        if (!english)
            return "";
        std::string out = *english;
        for (size_t at; (at = out.find("{LEAD}")) != std::string::npos;)
            out.replace(at, 6, LeadOf(ReadString(string)));
        return out;
    }

    void SetButtonNames(const std::string names[16])
    {
        for (int i = 0; i < 16; i++)
            g_buttonNames[i] = names[i];
    }

    void State(psx::state::Stream& s)
    {
        s.Section(psx::state::Tag("TEXT"));
        s.Do(g_arenaNext);
        s.Do(g_drawingEnglish);
    }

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
        psx::ExecSetNative(COPY_LINES, CopyLinesHook);
        g_testMode = getenv("MEW_TEXT_TEST") != nullptr;
        if (const char* log = getenv("MEW_TEXT_LOG"))
            g_stringLog = fopen(log, "a");
    }
}
