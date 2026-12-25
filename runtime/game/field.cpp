// What the game does (found by tracing it and reading its code):
//
// The area in memory: 0x800FEAA4 points to it, 0x800FEAB0 to the characters (60 bytes each, the player first: x and y
// of the feet in pixels at +12 and +14). The room's number is at 0x800FF708; the byte at 0x800FF50D is the field
// script's command (3 the player walks, 10 the menu) and the halfword at 0x800FF504 that command's step.
//
// D_FIELD.BIN: a table of 192 offsets; room i is at table[i] + 4 * i, its unpacked size and then the same packing as
// the game's pictures. Unpacked: a count at +4 and records of 10 bytes from +6 (tag, element size, count, u32 offset):
//   0100 the tile array's width and height   0110 for each layer its size and place in the array
//   0130 tiles: bits 0-7 the tile, 8-10 its page, 14-15 set where something happens
//   2000 what happens, for each such cell in order: bit 15 a way out, to room (bits 0-9) at entry (bits 10-13)
//   2020 where one arrives: direction, x, y (cells)
//   0200 page attributes: bits 4-12 palette row, bit 15 256 colours
//   0210+page tile attributes: bits 8-11 palette, 12-15 which part of the cell is blocked
//   0220+page pictures, a tile (16x16, 4 or 8 bits a pixel) after another   1000 palettes
#include "field.h"
#include "text.h"
#include "../core/exec.h"
#include "../core/mem.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

namespace game::field
{
    struct Room::Data
    {
        std::vector<uint8_t> bytes;
        struct Record
        {
            uint32_t size = 0, count = 0, offset = 0;
        };
        std::map<int, Record> records;
        struct Layer
        {
            int w, h, x, y;
        };
        std::vector<Layer> layers;
        int stride = 0, rows = 0;

        const Record* Find(int tag) const
        {
            auto it = records.find(tag);
            return it == records.end() ? nullptr : &it->second;
        }
        uint32_t U16(size_t at) const { return at + 1 < bytes.size() ? uint32_t(bytes[at] | bytes[at + 1] << 8) : 0; }
        uint32_t U32(size_t at) const { return U16(at) | U16(at + 2) << 16; }
        // The n-th halfword of a record, 0 past its end.
        uint32_t Item(const Record* r, uint32_t n) const { return r && n < r->count * r->size / 2 ? U16(r->offset + n * 2) : 0; }
        uint32_t Tile(int x, int y) const { return x < stride && y < rows ? Item(Find(0x130), uint32_t(y * stride + x)) : 0; }
    };

    namespace
    {
        constexpr int ROOMS = 192;
        constexpr uint32_t CHARACTERS = 0x800FEAB0, ROOM = 0x800FF708, COMMAND = 0x800FF50D, STEP = 0x800FF504;
        constexpr uint32_t FLAG_SET = 0x80071DD0;      // Is an event flag set?
        constexpr uint32_t MENU_ASKS = 0x80083500;     // Where the menu asks it which items to show (flags 64-73).
        constexpr uint32_t MENU_COUNT = 0x801077BC, MENU_CURSOR = 0x801077BD, MENU_ITEMS = 0x801077C2;
        constexpr int FLAG_MAP = 72, ITEM_MAP = 8;
        constexpr uint32_t MODE = 0x800FEB28;          // The top bit: a battle, whose menu the same code builds.
        constexpr uint32_t FLAGS = 0x800FF722;         // The event flags, a bit each.
        // The list the game shows choices in: the cursor (halfword), how many (+2), which list (+6), how many
        // fit (+8, and lines at +14).
        constexpr uint32_t LIST = 0x80102940;
        constexpr int LIST_SETTINGS = 0x11, SETTINGS_ROWS = 6;
        constexpr int COMMAND_WALK = 3, COMMAND_MENU = 10;

        disc::Image* g_image;
        disc::FileEntry g_file;
        std::vector<uint32_t> g_table;
        std::vector<std::shared_ptr<const Room>> g_rooms; // Latest first.
        bool g_mapInMenu;
        int g_walking;  // Frames the player has been in control.

        std::vector<uint8_t> ReadPart(uint32_t offset, uint32_t size)
        {
            std::vector<uint8_t> out;
            if (offset >= g_file.size)
                return out;
            size = std::min(size, g_file.size - offset);
            uint8_t sector[2048];
            for (uint32_t s = offset / 2048; s <= (offset + size - 1) / 2048; s++)
            {
                if (!g_image->ReadData(g_file.lba + int(s), sector))
                    return {};
                out.insert(out.end(), sector, sector + 2048);
            }
            out.erase(out.begin(), out.begin() + offset % 2048);
            out.resize(size);
            return out;
        }

        // The game's packing (text.cpp has the routine for the game's memory).
        bool Unpack(const std::vector<uint8_t>& in, size_t at, size_t size, std::vector<uint8_t>& out)
        {
            uint32_t mask = 0x80, ctrl = 0;
            bool ok = true;
            auto byte = [&]() -> uint32_t {
                if (at >= in.size())
                {
                    ok = false;
                    return 0;
                }
                return in[at++];
            };
            auto bit = [&]() -> uint32_t {
                mask = (mask << 1) & 0xFFFF;
                if (mask & 0x100)
                {
                    mask = 1;
                    ctrl = byte();
                }
                ctrl = (ctrl << 1) & 0xFFFF;
                return (ctrl >> 8) & 1;
            };
            out.clear();
            out.reserve(size);
            while (ok && out.size() <= size)
            {
                if (bit())
                {
                    out.push_back(uint8_t(byte()));
                    continue;
                }
                uint32_t n;
                int32_t back;
                if (bit())
                {
                    uint32_t v = byte() << 8;
                    v |= byte();
                    back = int32_t(v >> 3) - 0x2000;
                    n = v & 7;
                    if (n)
                        n += 2;
                    else
                    {
                        n = byte();
                        if (n == 0)
                            break;
                        n++;
                    }
                }
                else
                {
                    n = bit() << 1;
                    n |= bit();
                    n += 2;
                    back = int32_t(byte()) - 256;
                }
                for (uint32_t i = 0; i < n; i++)
                {
                    int64_t from = int64_t(out.size()) + back;
                    out.push_back(from >= 0 ? out[size_t(from)] : 0);
                }
            }
            return ok && out.size() == size;
        }

        // Which part of a cell is blocked: its shape (0-15), and a pixel in it.
        bool Blocked(int shape, int x, int y)
        {
            const int m = 15 - x; // Mirrored.
            switch (shape)
            {
            case 0: return false;
            case 1: return true;
            case 2: return y < 8 || y - 8 < m >> 1;
            case 3: return y < 8 && y < m >> 1;
            case 4: return y < 8 && y < x >> 1;
            case 5: return y < 8 || y - 8 < x >> 1;
            case 6: return y >= 8 || x >> 1 < y;
            case 7: return y >= 8 && x >> 1 < y - 8;
            case 8: return y >= 8 && m >> 1 < y - 8;
            case 9: return y >= 8 || m >> 1 < y;
            case 10: return y < m;
            case 11: return y < x;
            case 12: return x < y;
            case 13: return m < y;
            case 14: return y < 8;
            default: return y >= 8;
            }
        }

        // From these places (pixels), everywhere one can walk to becomes 2.
        void Spread(const Room& r, const std::vector<std::pair<int, int>>& starts)
        {
            const int w = r.OpenWidth(), h = r.height * GRAINS;
            std::vector<int> stack;
            auto add = [&](int x, int y) {
                if (x < 0 || y < 0 || x >= w || y >= h || r.open[size_t(y) * w + x] != 1)
                    return;
                r.open[size_t(y) * w + x] = 2;
                stack.push_back(y * w + x);
            };
            // The nearest free spot within a cell (some arrive in a doorway, on a blocked one).
            for (auto [x, y] : starts)
            {
                int best = CELL * CELL + 1, bx = -1, by = -1;
                for (int dy = -CELL; dy <= CELL; dy += GRAIN)
                    for (int dx = -CELL; dx <= CELL; dx += GRAIN)
                    {
                        const int gx = (x + dx) / GRAIN, gy = (y + dy) / GRAIN;
                        if (dx * dx + dy * dy < best && gx >= 0 && gy >= 0 && gx < w && gy < h && r.open[size_t(gy) * w + gx])
                        {
                            best = dx * dx + dy * dy;
                            bx = gx;
                            by = gy;
                        }
                    }
                add(bx, by);
            }
            while (!stack.empty())
            {
                int at = stack.back();
                stack.pop_back();
                add(at % w - 1, at / w);
                add(at % w + 1, at / w);
                add(at % w, at / w - 1);
                add(at % w, at / w + 1);
            }
        }

        bool Battle() { return psx::Read32(MODE) >> 31; }

        // Is an event flag set? As the game's own, except that the menu is told to show Map (not a battle's menu, which
        // has no such item: it would get one too many, a second Run over the help box).
        void FlagSetHook(psx::CpuState* c)
        {
            const uint32_t flag = c->r[psx::A0] & 0xFFFF;
            c->r[psx::V1] = flag;
            c->r[psx::A1] = 0x80100000;
            c->r[psx::V0] = 0;
            int instructions = 8;
            if (flag < 1536)
            {
                const uint32_t byte = 0x800FF520 + (flag >> 3), bit = c->r[psx::GP] + 212 + (flag & 7);
                c->r[psx::A1] = byte;
                c->r[psx::V1] = bit;
                c->r[psx::A2] = psx::Read8(bit);
                c->r[psx::A0] = psx::Read8(byte + 514) & c->r[psx::A2];
                c->r[psx::V0] = c->r[psx::A0] ? 1 : 0;
                instructions = 20;
            }
            if (g_mapInMenu && flag == uint32_t(FLAG_MAP) && c->r[psx::RA] == MENU_ASKS && !Battle())
                c->r[psx::V0] = 1;
            c->cycle += int64_t((int64_t(instructions) * psx::g_cyclesPerInstrNum) >> psx::CYCLE_SHIFT);
            c->pc = c->r[psx::RA];
        }

        bool FlagSet(int flag) { return psx::Read8(FLAGS + uint32_t(flag >> 3)) >> (flag & 7) & 1; }
        int Command() { return int(psx::Read8(COMMAND)); }
        int Step() { return int(psx::Read16(STEP)); }
    }

    std::shared_ptr<const Room> LoadRoom(int id)
    {
        if (id < 0 || id >= ROOMS || g_table.size() != ROOMS)
            return nullptr;
        const uint32_t at = g_table[size_t(id)] + 4 * uint32_t(id);
        const uint32_t end = id + 1 < ROOMS ? g_table[size_t(id) + 1] + 4 * uint32_t(id + 1) : g_file.size;
        if (end <= at + 4)
            return nullptr;
        std::vector<uint8_t> packed = ReadPart(at, end - at);
        if (packed.size() < 8)
            return nullptr;
        uint32_t size;
        memcpy(&size, packed.data(), 4);
        auto d = std::make_shared<Room::Data>();
        if (size < 256 || size > (4u << 20) || !Unpack(packed, 4, size, d->bytes))
            return nullptr;
        for (uint32_t i = 0, n = d->U16(4); i < n; i++)
        {
            Room::Data::Record rec{ d->U16(8 + i * 10), d->U16(10 + i * 10), d->U32(12 + i * 10) };
            if (size_t(rec.offset) + size_t(rec.size) * rec.count > d->bytes.size())
                return nullptr;
            d->records[int(d->U16(6 + i * 10))] = rec;
        }
        const auto* array = d->Find(0x100);
        const auto* layers = d->Find(0x110);
        if (!array || !layers || !layers->count || layers->size < 4 || !d->Find(0x130))
            return nullptr;
        d->stride = int(d->U16(array->offset));
        d->rows = int(d->U16(array->offset + 2));
        for (uint32_t i = 0; i < layers->count; i++)
        {
            const uint8_t* p = &d->bytes[layers->offset + i * layers->size];
            d->layers.push_back({ p[0], p[1], p[2], p[3] });
        }

        auto r = std::make_shared<Room>();
        r->id = id;
        r->width = d->layers[0].w;
        r->height = d->layers[0].h;
        r->data = d;
        if (!r->width || !r->height)
            return nullptr;

        // Where one can walk: the first layer's tiles say.
        r->open.assign(size_t(r->width) * GRAINS * r->height * GRAINS, 0);
        for (int y = 0; y < r->height; y++)
            for (int x = 0; x < r->width; x++)
            {
                const uint32_t tile = d->Tile(d->layers[0].x + x, d->layers[0].y + y);
                const int shape = int(d->Item(d->Find(0x210 + int(tile >> 8 & 7)), tile & 255) >> 12);
                for (int gy = 0; gy < GRAINS; gy++)
                    for (int gx = 0; gx < GRAINS; gx++)
                        if (!Blocked(shape, gx * GRAIN + 1, gy * GRAIN + 1))
                            r->open[size_t(y * GRAINS + gy) * r->OpenWidth() + x * GRAINS + gx] = 1;
            }

        std::vector<std::pair<int, int>> starts;
        if (const auto* e = d->Find(0x2020); e && e->size == 3)
            for (uint32_t i = 0; i < std::min(e->count, 16u); i++)
            {
                const int x = d->bytes[e->offset + i * 3 + 1], y = d->bytes[e->offset + i * 3 + 2];
                if (!x && !y)
                    continue;
                r->entryX[i] = x * CELL + CELL / 2;
                r->entryY[i] = y * CELL + CELL / 2;
                starts.push_back({ r->entryX[i], r->entryY[i] });
            }

        // The ways out: neighbouring cells that lead to the same place are one.
        std::map<std::pair<int, int>, uint32_t> out;
        uint32_t next = 0;
        const auto* events = d->Find(0x2000);
        for (int y = 0; y < d->rows; y++)
            for (int x = 0; x < d->stride; x++)
                if (d->Tile(x, y) >> 14)
                {
                    const uint32_t event = d->Item(events, next++);
                    if ((event & 0x8000) && x < r->width && y < r->height && int(event & 1023) < ROOMS)
                        out[{ x, y }] = event;
                }
        while (!out.empty())
        {
            const uint32_t event = out.begin()->second;
            Exit exit{ int(event & 1023), int(event >> 10 & 15), 0, 0, {} };
            std::vector<std::pair<int, int>> stack{ out.begin()->first };
            out.erase(out.begin());
            while (!stack.empty())
            {
                const auto [x, y] = stack.back();
                stack.pop_back();
                exit.cells.push_back({ x, y });
                for (int dy = -2; dy <= 2; dy++)
                    for (int dx = -2; dx <= 2; dx++)
                        if (auto it = out.find({ x + dx, y + dy }); it != out.end() && (it->second & 1023) == (event & 1023))
                        {
                            stack.push_back(it->first);
                            out.erase(it);
                        }
            }
            r->exits.push_back(std::move(exit));
        }
        Spread(*r, starts);
        // Rooms entered only in scenes have no such place: from the ways out, then.
        if (std::find(r->open.begin(), r->open.end(), uint8_t(2)) == r->open.end())
        {
            starts.clear();
            for (const Exit& e : r->exits)
                for (auto [x, y] : e.cells)
                    starts.push_back({ x * CELL + CELL / 2, y * CELL + CELL / 2 });
            Spread(*r, starts);
        }

        // An exit's mark: the middle of the part one can walk to (all of it if none is).
        for (Exit& e : r->exits)
            for (int pass = 0; pass < 2 && !e.x; pass++)
            {
                int64_t sx = 0, sy = 0, n = 0;
                for (auto [x, y] : e.cells)
                    if (pass || r->Reach(x * CELL + 8, y * CELL + 8))
                    {
                        sx += x * CELL + 8;
                        sy += y * CELL + 8;
                        n++;
                    }
                if (n)
                {
                    e.x = int(sx / n);
                    e.y = int(sy / n);
                }
            }
        // Left to right, then down.
        std::sort(r->exits.begin(), r->exits.end(), [](const Exit& a, const Exit& b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });
        return r;
    }

    const std::vector<uint32_t>& Room::Picture() const
    {
        if (!picture.empty())
            return picture;
        const Data& d = *data;
        const int w = width * CELL;
        picture.assign(size_t(w) * height * CELL, 0xFF000000u);
        const auto* pages = d.Find(0x200);
        const auto* palettes = d.Find(0x1000);
        for (const Data::Layer& layer : d.layers)
            for (int y = 0; y < std::min(height, layer.h); y++)
                for (int x = 0; x < std::min(width, layer.w); x++)
                {
                    const uint32_t word = d.Tile(layer.x + x, layer.y + y);
                    if (!(word & 2047))
                        continue;
                    const int page = int(word >> 8 & 7);
                    const uint32_t tile = word & 255, attribute = d.Item(pages, uint32_t(page));
                    const auto* art = d.Find(0x220 + page);
                    if (!art || tile >= art->count || (art->size != 128 && art->size != 256))
                        continue;
                    uint32_t palette = attribute >> 4 & 496;
                    if (art->size == 128)
                        palette += d.Item(d.Find(0x210 + page), tile) >> 4 & 0xF0;
                    const uint8_t* p = &d.bytes[art->offset + tile * art->size];
                    for (int i = 0; i < 256; i++)
                    {
                        const uint32_t index = art->size == 256 ? p[i] : (p[i / 2] >> (i & 1) * 4) & 15;
                        const uint32_t c = index ? d.Item(palettes, (palette & 511) + index) : 0;
                        if (!c)
                            continue;
                        auto part = [&](int shift) { return (c >> shift & 31) << 3 | (c >> shift & 31) >> 2; };
                        picture[size_t(y * CELL + i / 16) * w + size_t(x * CELL + i % 16)] = 0xFF000000u | part(0) | part(5) << 8 | part(10) << 16;
                    }
                }
        return picture;
    }

    std::shared_ptr<const Room> GetRoom(int id)
    {
        for (size_t i = 0; i < g_rooms.size(); i++)
            if (g_rooms[i]->id == id)
            {
                std::rotate(g_rooms.begin(), g_rooms.begin() + long(i), g_rooms.begin() + long(i) + 1);
                return g_rooms[0];
            }
        std::shared_ptr<const Room> r = LoadRoom(id);
        if (r)
        {
            g_rooms.insert(g_rooms.begin(), r);
            if (g_rooms.size() > 4)
                g_rooms.pop_back();
        }
        return r;
    }

    void StandsAt(const Room& room, int x, int y)
    {
        if (x >= 0 && y >= 0 && x < room.width * CELL && y < room.height * CELL && !room.Reach(x, y))
            Spread(room, { { x, y } });
    }

    std::string PlaceName(int room)
    {
        if (room < 0 || room >= ROOMS)
            return "";
        return text::MessageText(448 + psx::Read8(0x80038710 + uint32_t(room)));
    }

    void Install(disc::Image& image)
    {
        g_image = &image;
        std::vector<disc::FileEntry> files;
        disc::ListRoot(image, files);
        if (const disc::FileEntry* f = disc::Find(files, "D_FIELD.BIN"))
        {
            g_file = *f;
            std::vector<uint8_t> t = ReadPart(0, ROOMS * 4);
            if (t.size() == ROOMS * 4)
            {
                g_table.resize(ROOMS);
                memcpy(g_table.data(), t.data(), t.size());
            }
        }
        if (g_table.empty())
            fprintf(stderr, "[field] no areas on the disc: no map\n");
        // MEW_FIELD_CHECK: reads every area and lists what the map would show of it.
        if (getenv("MEW_FIELD_CHECK"))
            for (int i = 0; i < ROOMS; i++)
            {
                std::shared_ptr<const Room> r = LoadRoom(i);
                if (!r)
                {
                    fprintf(stderr, "[field] room %d: none\n", i);
                    continue;
                }
                int count[3] = {}, away = 0;
                for (uint8_t v : r->open)
                    count[v]++;
                for (const Exit& e : r->exits)
                    away += !r->Reach(e.x, e.y);
                fprintf(stderr, "[field] room %d: %dx%d, free %d%%, in reach %d%%, %d ways out, %d with the mark out of reach\n", i, r->width, r->height,
                    int((count[1] + count[2]) * 100ll / int(r->open.size())), int(count[2] * 100ll / int(r->open.size())), int(r->exits.size()), away);
            }
    }

    void OnFrame()
    {
        // Command 8 (the script looks at what the player stands on) comes for single frames while walking.
        const bool walking = Command() == COMMAND_WALK && Step() == 0 && (psx::Read32(0x800FEB28) >> 30 & 1);
        if (walking)
            g_walking = std::min(g_walking + 1, 1000);
        else if (g_walking > 0 && Command() != 8)
            g_walking = 0;
        else if (g_walking > 0)
            g_walking = std::max(0, std::min(g_walking, 12) - 4);
        if (SettingsOpen() && psx::Read16(LIST + 2) == uint32_t(SETTINGS_ROWS))
        {
            // One more row; the game moves its hand there by itself.
            psx::Write16(LIST + 2, SETTINGS_ROWS + 1);
            psx::Write8(LIST + 8, SETTINGS_ROWS + 1);
            psx::Write8(LIST + 14, SETTINGS_ROWS + 1);
        }
    }

    void Reset() { g_walking = 0; }

    bool Walking() { return g_walking > 4; }
    int CurrentRoom() { return int(psx::Read16(ROOM)); }

    void PlayerPosition(int& x, int& y)
    {
        const uint32_t p = psx::Read32(CHARACTERS);
        const bool ok = p >= 0x80010000 && p < 0x80200000;
        x = ok ? int16_t(psx::Read16(p + 12)) : 0;
        y = ok ? int16_t(psx::Read16(p + 14)) : 0;
    }

    void SetMapInMenu(bool on)
    {
        g_mapInMenu = on && !g_table.empty();
        if (g_mapInMenu)
            psx::ExecSetNative(FLAG_SET, FlagSetHook);
    }

    bool MapIsOurs() { return g_mapInMenu && !FlagSet(FLAG_MAP); }

    bool MapChosen()
    {
        const uint32_t cursor = psx::Read8(MENU_CURSOR);
        return MapIsOurs() && !Battle() && Command() == COMMAND_MENU && Step() == 2 && cursor < psx::Read8(MENU_COUNT) &&
            psx::Read16(MENU_ITEMS + cursor * 2) == uint32_t(ITEM_MAP);
    }

    bool SettingsOpen()
    {
        const uint32_t rows = psx::Read16(LIST + 2);
        return Command() == COMMAND_WALK && Step() == 2 && psx::Read8(LIST + 6) == uint32_t(LIST_SETTINGS) &&
            (rows == uint32_t(SETTINGS_ROWS) || rows == uint32_t(SETTINGS_ROWS) + 1);
    }

    bool ControlsChosen() { return SettingsOpen() && psx::Read16(LIST) == uint32_t(SETTINGS_ROWS); }
}
