#include "text.h"
#include "game.h"
#include "../core/exec.h"
#include "../core/mem.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace game::text
{
    namespace
    {
        constexpr uint32_t DECOMPRESS = 0x8003FB0C;
        fs::path g_dumpFolder;
        int g_dumped;

        // The game's LZSS: flag bits MSB first, 1 = literal; 01 = long match (13 bit offset, 3-9 bytes or a length
        // byte, 0 ends); 00 = short match (2 bit length + 2, 8 bit offset). Matches may reach before the destination:
        // the memory there serves as a dictionary.
        uint32_t Unpack(uint32_t dst, uint32_t src, uint32_t& srcEnd)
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
                            break;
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

        // The packed data, copied before unpacking: the game unpacks in place, over the end of its own source.
        std::vector<uint8_t> g_packedCopy;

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
            uint32_t end = Unpack(dst, src, srcEnd);
            if (!g_dumpFolder.empty())
            {
                std::vector<uint8_t> out(end - dst);
                for (uint32_t i = 0; i < out.size(); i++)
                    out[i] = uint8_t(psx::Read8(dst + i));
                Dump(dst, end, src, srcEnd, Hash(out.data(), out.size()));
            }
            c->r[psx::V0] = end;
            c->cycle += int64_t(end - dst) * 4;
            c->pc = c->r[psx::RA];
        }
    }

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

    bool LoadTranslation(const fs::path&) { return false; }

    void Install()
    {
        psx::ExecSetNative(DECOMPRESS, DecompressHook);
    }
}
