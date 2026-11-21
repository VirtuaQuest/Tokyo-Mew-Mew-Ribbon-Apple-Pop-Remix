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

    uintptr_t Stream::Base() { return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)); }

    namespace
    {
        constexpr uint32_t MAGIC = Tag("MEWS"), VERSION = 1;

        // Which build made a state: the program's link time and size.
        uint64_t BuildId()
        {
            auto base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
            auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            return uint64_t(nt->FileHeader.TimeDateStamp) << 32 | nt->OptionalHeader.SizeOfImage;
        }

        void All(Stream& s)
        {
            uint32_t magic = MAGIC, version = VERSION;
            uint64_t build = BuildId();
            s.Do(magic);
            s.Do(version);
            s.Do(build);
            if (s.Loading() && (magic != MAGIC || version != VERSION || build != BuildId()))
            {
                s.Fail();
                return;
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
            uint64_t build = 0;
            probe.Do(magic);
            probe.Do(version);
            probe.Do(build);
            if (!probe.Ok() || magic != MAGIC || version != VERSION || build != BuildId())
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
