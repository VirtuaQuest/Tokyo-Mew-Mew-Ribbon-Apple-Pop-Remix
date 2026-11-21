// The dispatcher. Every block the recompiler made is entered through a table indexed by address; code it never
// saw runs in the interpreter. A page of RAM holding recompiled code is checked against the image the code was
// made from whenever it has been written, so overlays and data written over code fall back safely.
#include "exec.h"
#include "mem.h"
#include "sched.h"
#include <algorithm>
#include <cstdio>
#include <mutex>
#include <set>
#include <stdexcept>
#include <vector>

extern "C" const psx::RecompModule* const g_recompModules[];
extern "C" const unsigned g_recompModuleCount;

namespace psx
{
    CpuState g_cpu;
    int g_cyclesPerInstrNum = 2 << CYCLE_SHIFT; // About 2 cycles per instruction: cache misses and memory waits averaged.
    uint64_t g_statBlocks, g_statInterpreted;

    BlockFn* g_table; // One entry per word of RAM.

    namespace
    {
        // Native functions at fixed addresses (HLE BIOS vectors, hooks). Those survive page checks.
        std::vector<std::pair<uint32_t, BlockFn>> g_natives;

        struct PageOwner
        {
            const RecompModule* module;
        };
        // Which module's code is in the table for a page (null: none matches what's in RAM).
        std::vector<const RecompModule*> g_pageModule;
        // All modules covering a page.
        std::vector<std::vector<const RecompModule*>> g_pageCandidates;

        bool g_stop;
        int g_callDepth;
        bool g_returned[64];
        constexpr uint32_t MAGIC_RETURN = 0x80000F00; // Guest calls from native code return here.

        std::set<uint32_t> g_misses;
        std::mutex g_missLock;

        // Whether the instructions a module's code was made from are in RAM on this page. Only code is compared:
        // data sharing the page changes all the time.
        bool PageMatches(const RecompModule* m, uint32_t page)
        {
            uint32_t pageStart = 0x80000000 + (page << CODE_PAGE_SHIFT), pageEnd = pageStart + (1u << CODE_PAGE_SHIFT);
            bool any = false;
            for (uint32_t r = 0; r < m->codeRangeCount; r++)
            {
                uint32_t start = std::max(pageStart, m->codeRanges[r * 2]), end = std::min(pageEnd, m->codeRanges[r * 2 + 1]);
                if (start >= end)
                    continue;
                any = true;
                if (memcmp(&g_ram[start & RAM_MASK], reinterpret_cast<const uint8_t*>(m->image) + (start - m->base), end - start) != 0)
                    return false;
            }
            return any;
        }

        void FillPage(uint32_t page, const RecompModule* m)
        {
            uint32_t first = (page << CODE_PAGE_SHIFT) >> 2, count = (1u << CODE_PAGE_SHIFT) >> 2;
            for (uint32_t i = 0; i < count; i++)
                g_table[first + i] = nullptr;
            if (m && !g_interpretOnly)
            {
                uint32_t pageStart = 0x80000000 + (page << CODE_PAGE_SHIFT);
                // Blocks are sorted by address.
                const RecompBlock* b = std::lower_bound(m->blocks, m->blocks + m->blockCount, pageStart,
                    [](const RecompBlock& x, uint32_t pc) { return x.pc < pc; });
                for (; b < m->blocks + m->blockCount && b->pc < pageStart + (1u << CODE_PAGE_SHIFT); b++)
                    g_table[(b->pc & RAM_MASK) >> 2] = b->fn;
            }
            for (auto& [address, fn] : g_natives)
                if (((address & RAM_MASK) >> CODE_PAGE_SHIFT) == page)
                    g_table[(address & RAM_MASK) >> 2] = fn;
        }

        void ValidatePage(uint32_t page)
        {
            g_codeDirty[page] = 0;
            const RecompModule* current = g_pageModule[page];
            if (current && PageMatches(current, page))
                return;
            const RecompModule* found = nullptr;
            for (const RecompModule* m : g_pageCandidates[page])
                if (PageMatches(m, page))
                {
                    found = m;
                    break;
                }
            if (found != current)
            {
                g_pageModule[page] = found;
                FillPage(page, found);
            }
        }

        void MagicReturn(CpuState*)
        {
            g_returned[g_callDepth] = true;
        }

        inline void Dispatch()
        {
            CpuState* c = &g_cpu;
            uint32_t p = Physical(c->pc);
            if (p < 0x800000)
            {
                uint32_t offset = p & RAM_MASK;
                uint32_t page = offset >> CODE_PAGE_SHIFT;
                if (g_codeDirty[page])
                    ValidatePage(page);
                BlockFn fn = g_table[offset >> 2];
                if (fn)
                {
                    g_statBlocks++;
                    fn(c);
                    return;
                }
            }
            else if (p >= 0x1FC00000 && p < 0x1FC80000)
            {
                fprintf(stderr, "[cpu] jump into the BIOS ROM at %08X (ra %08X), not supported\n", c->pc, c->r[RA]);
                throw std::runtime_error("jump into BIOS ROM");
            }
            Interpret(c);
        }
    }

    void ExecInit()
    {
        if (!g_table)
            g_table = new BlockFn[RAM_SIZE / 4];
        std::fill(g_table, g_table + RAM_SIZE / 4, nullptr);
        g_pageModule.assign(CODE_PAGES, nullptr);
        g_pageCandidates.assign(CODE_PAGES, {});
        memset(g_codePage, 0, sizeof(g_codePage));
        memset(g_codeDirty, 0, sizeof(g_codeDirty));
        g_natives.clear();

        for (unsigned i = 0; i < g_recompModuleCount; i++)
        {
            const RecompModule* m = g_recompModules[i];
            // Only pages with code in them are watched.
            for (uint32_t r = 0; r < m->codeRangeCount; r++)
            {
                uint32_t first = (m->codeRanges[r * 2] & RAM_MASK) >> CODE_PAGE_SHIFT;
                uint32_t last = ((m->codeRanges[r * 2 + 1] - 1) & RAM_MASK) >> CODE_PAGE_SHIFT;
                for (uint32_t page = first; page <= last; page++)
                {
                    if (std::find(g_pageCandidates[page].begin(), g_pageCandidates[page].end(), m) == g_pageCandidates[page].end())
                        g_pageCandidates[page].push_back(m);
                    g_codePage[page] = 1;
                    g_codeDirty[page] = 1; // Checked on first use.
                }
            }
        }
        ExecSetNative(MAGIC_RETURN, MagicReturn);
        g_stop = false;
        g_callDepth = 0;
    }

    void ExecSetNative(uint32_t address, BlockFn fn)
    {
        g_natives.emplace_back(address, fn);
        uint32_t offset = address & RAM_MASK;
        g_table[offset >> 2] = fn;
        // Native functions live in the kernel area; mark the page so a validation refills it correctly.
    }

    void ExecRequestStop() { g_stop = true; SchedBreak(); }

    namespace
    {
        void (*g_safePoint)();
    }

    void ExecAtSafePoint(void (*fn)())
    {
        g_safePoint = fn;
        SchedBreak();
    }
    bool ExecStopRequested() { return g_stop; }

    void ExecRun()
    {
        CpuState* c = &g_cpu;
        while (!g_stop)
        {
            if (c->cycle >= c->nextEvent)
            {
                if (g_safePoint)
                {
                    auto fn = g_safePoint;
                    g_safePoint = nullptr;
                    fn();
                    continue;
                }
                SchedRun();
                if (IrqDeliverable())
                    RaiseException(EXC_INT, c->pc, false);
                continue;
            }
            Dispatch();
        }
    }

    uint32_t CallGuest(uint32_t address, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
    {
        CpuState saved = g_cpu;
        CpuState* c = &g_cpu;
        c->r[A0] = a0;
        c->r[A1] = a1;
        c->r[A2] = a2;
        c->r[A3] = a3;
        c->r[RA] = MAGIC_RETURN;
        c->r[SP] -= 0x40;
        c->pc = address;
        if (++g_callDepth >= 64)
            throw std::runtime_error("guest calls nested too deeply");
        g_returned[g_callDepth] = false;
        while (!g_returned[g_callDepth])
        {
            if (g_stop)
                throw std::runtime_error("stopped");
            if (c->cycle >= c->nextEvent)
            {
                SchedRun();
                if (IrqDeliverable())
                    RaiseException(EXC_INT, c->pc, false);
                continue;
            }
            Dispatch();
        }
        g_callDepth--;
        uint32_t result = c->r[V0];
        int64_t cycle = c->cycle, nextEvent = c->nextEvent;
        uint32_t sr = c->cop0[COP0_SR], cause = c->cop0[COP0_CAUSE], epc = c->cop0[COP0_EPC];
        *c = saved;
        c->cycle = cycle;
        c->nextEvent = nextEvent;
        c->cop0[COP0_SR] = sr;
        c->cop0[COP0_CAUSE] = cause;
        c->cop0[COP0_EPC] = epc;
        c->r[V0] = result;
        return result;
    }

    void RaiseException(uint32_t code, uint32_t pc, bool branchDelay)
    {
        CpuState* c = &g_cpu;
        c->cop0[COP0_EPC] = pc;
        uint32_t cause = c->cop0[COP0_CAUSE] & ~(0x8000007Cu);
        cause |= code << 2;
        if (branchDelay)
            cause |= 0x80000000;
        c->cop0[COP0_CAUSE] = cause;
        uint32_t sr = c->cop0[COP0_SR];
        c->cop0[COP0_SR] = (sr & ~0x3Fu) | ((sr << 2) & 0x3F);
        c->pc = (sr & (1 << 22)) ? 0xBFC00180 : 0x80000080;
    }

    void Rfe()
    {
        uint32_t sr = g_cpu.cop0[COP0_SR];
        g_cpu.cop0[COP0_SR] = (sr & ~0xFu) | ((sr >> 2) & 0xF);
        IrqUpdate();
    }

    uint32_t Cop0Read(int reg)
    {
        if (reg == COP0_PRID)
            return 2;
        if (reg == COP0_CAUSE)
            return g_cpu.cop0[COP0_CAUSE] | ((g_iStat & g_iMask) ? 0x400 : 0);
        return g_cpu.cop0[reg];
    }

    void Cop0Write(int reg, uint32_t value)
    {
        if (reg == COP0_CAUSE)
        {
            // Only the two software interrupt bits are writable.
            g_cpu.cop0[COP0_CAUSE] = (g_cpu.cop0[COP0_CAUSE] & ~0x300u) | (value & 0x300);
            return;
        }
        g_cpu.cop0[reg] = value;
        if (reg == COP0_SR)
            IrqUpdate();
    }

    void RecompBadEntry(CpuState* c)
    {
        // The table sent an address to a function that doesn't have it: run it in the interpreter instead.
        fprintf(stderr, "[cpu] recompiled code entered at %08X, which it has no label for\n", c->pc);
        Interpret(c);
    }

    uint32_t g_interpreterStoppedAt = 0xFFFFFFFF;

    void NoteInterpreted(uint32_t pc)
    {
        if (g_recompModuleCount == 0 || g_interpretOnly)
            return;
        // Coming back to where the interpreter paused for an event isn't code the recompiler missed.
        if (pc == g_interpreterStoppedAt)
            return;
        // Only addresses inside a module's image are interesting: code the recompiler should have found.
        for (unsigned i = 0; i < g_recompModuleCount; i++)
        {
            const RecompModule* m = g_recompModules[i];
            if (pc >= m->base && pc < m->base + m->size)
            {
                std::lock_guard lock(g_missLock);
                if (g_misses.size() < 100000)
                    g_misses.insert(pc);
                return;
            }
        }
    }

    void WriteMissLog(const char* path)
    {
        std::lock_guard lock(g_missLock);
        if (g_misses.empty())
            return;
        FILE* f = nullptr;
        fopen_s(&f, path, "w");
        if (!f)
            return;
        for (uint32_t pc : g_misses)
            fprintf(f, "%08X\n", pc);
        fclose(f);
    }
}
