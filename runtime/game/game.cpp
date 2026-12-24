#include "game.h"
#include <cstdio>
#include "text.h"
#include "images.h"
#include "dialogue.h"
#include "battle.h"
#include "field.h"
#include "../../common/disc.h"
#include "../core/state.h"
#include "../core/mem.h"
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace game
{
    bool g_english = true;

    void Install(disc::Image& image, const std::filesystem::path& translation)
    {
        // The game's text drawing goes through native code, which puts the English in place of the Japanese.
        text::Install();
        psx::state::g_gameState = text::State;
        if (!text::LoadTranslation(translation))
            fprintf(stderr, "[text] no translation in %s\n", reinterpret_cast<const char*>(translation.u8string().c_str()));
        images::Load(translation);
        dialogue::Install();
        battle::Install();
        field::Install(image);
    }

    void OnFrame(uint64_t frame)
    {
        dialogue::OnFrame();
        battle::OnFrame();
        field::OnFrame();
        // Debugging: MEW_POKE=frame:addr=hexbytes,... writes those bytes at the start of that frame; MEW_RUN_SCRIPT=frame:n
        // calls script n of the game's library (9 is the item exchange) as its own scripts do, from walking around.
        static const char* pokes = getenv("MEW_POKE");
        if (pokes)
        {
            std::stringstream s(pokes);
            std::string item;
            while (std::getline(s, item, ','))
            {
                size_t colon = item.find(':'), equal = item.find('=');
                if (colon == std::string::npos || equal == std::string::npos || std::stoull(item.substr(0, colon)) != frame)
                    continue;
                uint32_t at = uint32_t(std::stoul(item.substr(colon + 1, equal - colon - 1), nullptr, 16));
                for (size_t i = equal + 1; i + 1 < item.size(); i += 2)
                    psx::Write8(at++, uint8_t(std::stoul(item.substr(i, 2), nullptr, 16)));
            }
        }
        static const char* run = getenv("MEW_RUN_SCRIPT");
        if (run)
        {
            const char* colon = strchr(run, ':');
            if (colon && strtoull(run, nullptr, 10) == frame)
            {
                constexpr uint32_t ENGINE = 0x800FF4B8, LIBRARY = 0x800122A8;
                const uint32_t n = uint32_t(atoi(colon + 1)), depth = psx::Read16(ENGINE + 68), table = psx::Read32(LIBRARY);
                psx::Write32(ENGINE + depth * 4, psx::Read32(ENGINE + 64));
                psx::Write16(ENGINE + 68, uint16_t(depth + 1));
                psx::Write32(ENGINE + 64, table + psx::Read32(table + n * 4) + n * 4);
                psx::Write32(ENGINE + 72, 0);
                psx::Write8(ENGINE + 84, 0xFF);
            }
        }
        // Debugging: MEW_TRACE_RAM=addr:bytes,... prints those values whenever they change, with the frame.
        static const char* trace = getenv("MEW_TRACE_RAM");
        if (!trace)
            return;
        struct Watch
        {
            uint32_t address;
            int bytes;
            uint32_t last;
        };
        static std::vector<Watch> watches = [] {
            std::vector<Watch> w;
            std::stringstream s(trace);
            std::string item;
            while (std::getline(s, item, ','))
            {
                size_t colon = item.find(':');
                w.push_back({ uint32_t(std::stoul(item.substr(0, colon), nullptr, 16)), colon == std::string::npos ? 4 : std::stoi(item.substr(colon + 1)), 0xFFFFFFFF });
            }
            return w;
        }();
        for (Watch& w : watches)
        {
            uint32_t v = w.bytes == 1 ? psx::Read8(w.address) : w.bytes == 2 ? psx::Read16(w.address) : psx::Read32(w.address);
            if (v != w.last)
                fprintf(stderr, "[ram] frame %llu cycle %lld %08X = %X\n", (unsigned long long)frame, (long long)psx::g_cpu.cycle, w.address, v);
            w.last = v;
        }
    }
}
