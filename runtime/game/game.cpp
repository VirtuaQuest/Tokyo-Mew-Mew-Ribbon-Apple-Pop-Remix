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
