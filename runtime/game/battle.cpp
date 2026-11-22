#include "battle.h"
#include "dialogue.h"
#include "../core/exec.h"
#include "../core/mem.h"
#include <cstdio>

namespace game::battle
{
    namespace
    {
        constexpr uint32_t ADD_PRIM = 0x800E0578;
        constexpr uint32_t BATTLE_DRAW_RETURN = 0x8006C06C;
        constexpr int QUIET_FRAMES = 1800;

        bool g_drawn;     // The battle's drawing ran this frame.
        bool g_inBattle;
        int g_quiet;      // Frames since it last did.

        // AddPrim(ot, prim): links the primitive in at the head of the ordering table entry. Native, as the game's
        // own (the registers it changes included), noting the calls from the battle's drawing.
        void AddPrimHook(psx::CpuState* c)
        {
            if (c->r[psx::RA] == BATTLE_DRAW_RETURN)
                g_drawn = true;
            uint32_t ot = c->r[psx::A0], prim = c->r[psx::A1];
            c->r[psx::A2] = 0x00FFFFFF;
            c->r[psx::A3] = 0xFF000000;
            uint32_t v1 = (psx::Read32(prim) & 0xFF000000) | (psx::Read32(ot) & 0x00FFFFFF);
            psx::Write32(prim, v1);
            c->r[psx::V1] = v1;
            uint32_t v0 = (psx::Read32(ot) & 0xFF000000) | (prim & 0x00FFFFFF);
            c->r[psx::A1] = prim & 0x00FFFFFF;
            psx::Write32(ot, v0);
            c->r[psx::V0] = v0;
            // The time its 15 instructions take, as the recompiled code counts it (the game's timing stays the same).
            c->cycle += int64_t((int64_t(15) * psx::g_cyclesPerInstrNum) >> psx::CYCLE_SHIFT);
            c->pc = c->r[psx::RA];
        }
    }

    void Install() { psx::ExecSetNative(ADD_PRIM, AddPrimHook); }

    void OnFrame()
    {
        bool was = g_inBattle;
        if (g_drawn)
        {
            g_inBattle = true;
            g_quiet = 0;
        }
        else if (g_inBattle && (++g_quiet > QUIET_FRAMES || (dialogue::InDialogue() && g_quiet > 60)))
            g_inBattle = false;
        if (g_inBattle != was)
            fprintf(stderr, "[battle] %s\n", g_inBattle ? "started" : "over");
        g_drawn = false;
    }

    bool InBattle() { return g_inBattle; }

    void Reset()
    {
        g_drawn = false;
        g_inBattle = false;
        g_quiet = 0;
    }
}
