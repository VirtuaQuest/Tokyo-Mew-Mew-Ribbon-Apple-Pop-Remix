#pragma once
// Guest memory access. The fast paths (main RAM, scratchpad) are inline so the recompiled code stays quick;
// everything else goes to the bus.
#include "cpu.h"
#include <cstring>

namespace psx
{
    constexpr uint32_t RAM_SIZE = 2 * 1024 * 1024;
    constexpr uint32_t RAM_MASK = RAM_SIZE - 1;
    constexpr uint32_t CODE_PAGE_SHIFT = 12;
    constexpr uint32_t CODE_PAGES = RAM_SIZE >> CODE_PAGE_SHIFT;

    extern uint8_t g_ram[RAM_SIZE + 16];
    extern uint8_t g_scratch[1024 + 16];
    extern uint8_t g_bios[512 * 1024];

    // Pages of RAM that hold recompiled code, and which of those have been written since the code was checked.
    extern uint8_t g_codePage[CODE_PAGES];
    extern uint8_t g_codeDirty[CODE_PAGES];

    uint32_t BusRead8(uint32_t address);
    uint32_t BusRead16(uint32_t address);
    uint32_t BusRead32(uint32_t address);
    void BusWrite8(uint32_t address, uint32_t value);
    void BusWrite16(uint32_t address, uint32_t value);
    void BusWrite32(uint32_t address, uint32_t value);

    inline uint32_t Physical(uint32_t address) { return address & 0x1FFFFFFF; }

    inline void MarkWrite(uint32_t ramOffset)
    {
        uint32_t page = ramOffset >> CODE_PAGE_SHIFT;
        if (g_codePage[page])
            g_codeDirty[page] = 1;
    }

    // Cache isolation (SR bit 16): stores go to the cache, not memory. The BIOS's FlushCache does this.
    inline bool CacheIsolated() { return (g_cpu.cop0[COP0_SR] & 0x10000) != 0; }

    inline uint32_t Read8(uint32_t a)
    {
        uint32_t p = Physical(a);
        if (p < 0x800000)
            return g_ram[p & RAM_MASK];
        if ((p & 0xFFFFFC00) == 0x1F800000 && a < 0xA0000000)
            return g_scratch[p & 0x3FF];
        return BusRead8(a);
    }
    inline uint32_t Read16(uint32_t a)
    {
        uint32_t p = Physical(a);
        uint16_t v;
        if (p < 0x800000)
        {
            memcpy(&v, &g_ram[p & RAM_MASK], 2);
            return v;
        }
        if ((p & 0xFFFFFC00) == 0x1F800000 && a < 0xA0000000)
        {
            memcpy(&v, &g_scratch[p & 0x3FF], 2);
            return v;
        }
        return BusRead16(a);
    }
    inline uint32_t Read32(uint32_t a)
    {
        uint32_t p = Physical(a);
        uint32_t v;
        if (p < 0x800000)
        {
            memcpy(&v, &g_ram[p & RAM_MASK], 4);
            return v;
        }
        if ((p & 0xFFFFFC00) == 0x1F800000 && a < 0xA0000000)
        {
            memcpy(&v, &g_scratch[p & 0x3FF], 4);
            return v;
        }
        return BusRead32(a);
    }
    inline void Write8(uint32_t a, uint32_t v)
    {
        uint32_t p = Physical(a);
        if (p < 0x800000)
        {
            if (CacheIsolated())
                return;
            uint32_t o = p & RAM_MASK;
            g_ram[o] = uint8_t(v);
            MarkWrite(o);
            return;
        }
        if ((p & 0xFFFFFC00) == 0x1F800000 && a < 0xA0000000)
        {
            g_scratch[p & 0x3FF] = uint8_t(v);
            return;
        }
        BusWrite8(a, v);
    }
    inline void Write16(uint32_t a, uint32_t v)
    {
        uint32_t p = Physical(a);
        if (p < 0x800000)
        {
            if (CacheIsolated())
                return;
            uint32_t o = p & RAM_MASK;
            uint16_t x = uint16_t(v);
            memcpy(&g_ram[o], &x, 2);
            MarkWrite(o);
            return;
        }
        if ((p & 0xFFFFFC00) == 0x1F800000 && a < 0xA0000000)
        {
            uint16_t x = uint16_t(v);
            memcpy(&g_scratch[p & 0x3FF], &x, 2);
            return;
        }
        BusWrite16(a, v);
    }
    inline void Write32(uint32_t a, uint32_t v)
    {
        uint32_t p = Physical(a);
        if (p < 0x800000)
        {
            if (CacheIsolated())
                return;
            uint32_t o = p & RAM_MASK;
            memcpy(&g_ram[o], &v, 4);
            MarkWrite(o);
            return;
        }
        if ((p & 0xFFFFFC00) == 0x1F800000 && a < 0xA0000000)
        {
            memcpy(&g_scratch[p & 0x3FF], &v, 4);
            return;
        }
        BusWrite32(a, v);
    }

    // Unaligned word loads and stores (lwl/lwr/swl/swr), little endian.
    inline uint32_t Lwl(uint32_t a, uint32_t old)
    {
        uint32_t w = Read32(a & ~3u);
        switch (a & 3)
        {
        case 0: return (old & 0x00FFFFFF) | (w << 24);
        case 1: return (old & 0x0000FFFF) | (w << 16);
        case 2: return (old & 0x000000FF) | (w << 8);
        default: return w;
        }
    }
    inline uint32_t Lwr(uint32_t a, uint32_t old)
    {
        uint32_t w = Read32(a & ~3u);
        switch (a & 3)
        {
        case 0: return w;
        case 1: return (old & 0xFF000000) | (w >> 8);
        case 2: return (old & 0xFFFF0000) | (w >> 16);
        default: return (old & 0xFFFFFF00) | (w >> 24);
        }
    }
    inline void Swl(uint32_t a, uint32_t v)
    {
        uint32_t al = a & ~3u;
        uint32_t w = Read32(al);
        switch (a & 3)
        {
        case 0: w = (w & 0xFFFFFF00) | (v >> 24); break;
        case 1: w = (w & 0xFFFF0000) | (v >> 16); break;
        case 2: w = (w & 0xFF000000) | (v >> 8); break;
        default: w = v; break;
        }
        Write32(al, w);
    }
    inline void Swr(uint32_t a, uint32_t v)
    {
        uint32_t al = a & ~3u;
        uint32_t w = Read32(al);
        switch (a & 3)
        {
        case 0: w = v; break;
        case 1: w = (w & 0x000000FF) | (v << 8); break;
        case 2: w = (w & 0x0000FFFF) | (v << 16); break;
        default: w = (w & 0x00FFFFFF) | (v << 24); break;
        }
        Write32(al, w);
    }

    // Host pointer to guest RAM, for HLE code. Null outside RAM.
    inline uint8_t* RamPtr(uint32_t a)
    {
        uint32_t p = Physical(a);
        if (p < 0x800000)
            return &g_ram[p & RAM_MASK];
        if ((p & 0xFFFFFC00) == 0x1F800000)
            return &g_scratch[p & 0x3FF];
        return nullptr;
    }
}
