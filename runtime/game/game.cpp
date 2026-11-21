#include "game.h"
#include "text.h"
#include "../../common/disc.h"

namespace game
{
    bool g_english = true;

    void Install(disc::Image&)
    {
        // The message pictures go through native code, which can put English in their place.
        text::Install();
    }

    void OnFrame(uint64_t)
    {
    }
}
