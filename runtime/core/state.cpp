#include "state.h"
#include "exec.h"
#include "gte.h"
#include "mem.h"
#include "sched.h"
#include "../hw/hw.h"
#include "../bios/bios.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace psx
{
    void SchedState(state::Stream& s);
    void BusState(state::Stream& s);
}

namespace psx::state
{
    void (*g_gameState)(Stream& s);

    namespace
    {
        // The layout of a state. Raise it whenever a part's State function saves something new or in another way:
        // older states are then refused instead of being read wrong. (Builds don't matter: a state holds the
        // console, not this program.) Version 1 also kept the build's identity and its scheduled events' addresses,
        // which are skipped.
        constexpr uint32_t MAGIC = Tag("MEWS"), VERSION = 2, OLDEST = 1;

        void All(Stream& s)
        {
            uint32_t magic = MAGIC, version = VERSION;
            s.Do(magic);
            s.Do(version);
            if (s.Loading() && (magic != MAGIC || version < OLDEST || version > VERSION))
            {
                s.Fail();
                return;
            }
            s.SetVersion(version);
            if (version == 1)
            {
                uint64_t build = 0;
                s.Do(build);
            }
            s.Section(Tag("CPU "));
            s.Do(g_cpu);
            gte::State(s);
            BusState(s);
            SchedState(s);
            hw::TimersState(s);
            hw::DmaState(s);
            hw::MdecState(s);
            hw::SioState(s);
            hw::GpuState(s);
            hw::CdState(s);
            hw::SpuState(s);
            bios::State(s);
            if (g_gameState)
                g_gameState(s);
            s.Section(Tag("END "));
            if (s.Loading() && !SchedHandlersOk())
                s.Fail();
        }
    }

    void SaveAll(std::vector<uint8_t>& out)
    {
        out.clear();
        Stream s(out, false);
        All(s);
    }

    bool LoadAll(const std::vector<uint8_t>& in)
    {
        std::vector<uint8_t> copy = in;
        {
            // The header first: a state from another build is refused without touching anything.
            Stream probe(copy, true);
            uint32_t magic = 0, version = 0;
            probe.Do(magic);
            probe.Do(version);
            if (!probe.Ok() || magic != MAGIC || version < OLDEST || version > VERSION)
                return false;
        }
        // The parts are read in place; if one turns out damaged, the console goes back to where it was.
        std::vector<uint8_t> before;
        SaveAll(before);
        Stream s(copy, true);
        All(s);
        if (!s.Ok())
        {
            Stream undo(before, true);
            All(undo);
        }
        SchedRecompute();
        return s.Ok();
    }
}
