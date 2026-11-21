#include "game.h"
#include <cstdio>
#include "text.h"
#include "images.h"
#include "../../common/disc.h"
#include "../core/state.h"

namespace game
{
    bool g_english = true;

    void Install(disc::Image&, const std::filesystem::path& translation)
    {
        // The game's text drawing goes through native code, which puts the English in place of the Japanese.
        text::Install();
        psx::state::g_gameState = text::State;
        if (!text::LoadTranslation(translation))
            fprintf(stderr, "[text] no translation in %s\n", translation.u8string().c_str());
        images::Load(translation);
    }

    void OnFrame(uint64_t)
    {
    }
}
