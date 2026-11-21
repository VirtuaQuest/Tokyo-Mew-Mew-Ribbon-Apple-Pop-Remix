// Everything that isn't main RAM or the scratchpad: hardware registers, the BIOS ROM area, expansion ports.
#include "state.h"
#include "mem.h"
#include "sched.h"
#include "../hw/hw.h"
#include <cstdio>

namespace psx
{
    alignas(16) uint8_t g_ram[RAM_SIZE + 16];
    alignas(16) uint8_t g_scratch[1024 + 16];
    alignas(16) uint8_t g_bios[512 * 1024];
    uint8_t g_codePage[CODE_PAGES];
    uint8_t g_codeDirty[CODE_PAGES];

    namespace
    {
        uint32_t g_memControl[9];
        uint32_t g_ramSize = 0x00000B88;
        uint32_t g_cacheControl;
        int g_unknownReports;

        void Unknown(const char* what, uint32_t address, uint32_t value)
        {
            if (g_unknownReports < 50)
            {
                g_unknownReports++;
                fprintf(stderr, "[bus] %s %08X = %08X (pc %08X)\n", what, address, value, g_cpu.pc);
            }
        }

        // Registers that are bytes or halfwords at their own address get the exact address and size.
        bool NarrowDevice(uint32_t o)
        {
            return (o >= 0x40 && o < 0x60) || (o >= 0x800 && o < 0x804) || (o >= 0xC00 && o < 0x1000) || o >= 0x1000;
        }

        // A 32 bit register, at its aligned offset.
        uint32_t IoRead32(uint32_t o)
        {
            if (o < 0x24)
                return g_memControl[o >> 2];
            if (o == 0x60)
                return g_ramSize;
            if (o == 0x70)
                return g_iStat;
            if (o == 0x74)
                return g_iMask;
            if (o >= 0x80 && o < 0x100)
                return hw::DmaRead(o - 0x80);
            if (o >= 0x100 && o < 0x130)
                return hw::TimerRead(o - 0x100);
            if (o == 0x810)
                return hw::GpuReadData();
            if (o == 0x814)
                return hw::GpuReadStat();
            if (o == 0x820)
                return hw::MdecReadData();
            if (o == 0x824)
                return hw::MdecReadStat();
            Unknown("read", 0x1F801000 + o, 0);
            return 0;
        }

        void IoWrite32(uint32_t o, uint32_t v)
        {
            if (o < 0x24)
                g_memControl[o >> 2] = v;
            else if (o == 0x60)
                g_ramSize = v;
            else if (o == 0x70)
            {
                g_iStat &= v; // Acknowledge: writing 0 clears.
                IrqUpdate();
            }
            else if (o == 0x74)
            {
                g_iMask = v & 0x7FF;
                IrqUpdate();
            }
            else if (o >= 0x80 && o < 0x100)
                hw::DmaWrite(o - 0x80, v);
            else if (o >= 0x100 && o < 0x130)
                hw::TimerWrite(o - 0x100, v);
            else if (o == 0x810)
                hw::GpuWriteGp0(v);
            else if (o == 0x814)
                hw::GpuWriteGp1(v);
            else if (o == 0x820)
                hw::MdecWriteCommand(v);
            else if (o == 0x824)
                hw::MdecWriteControl(v);
            else
                Unknown("write", 0x1F801000 + o, v);
        }

        uint32_t NarrowRead(uint32_t o, int size)
        {
            if (o >= 0x40 && o < 0x60)
                return hw::SioRead(o - 0x40, size);
            if (o >= 0x800 && o < 0x804)
            {
                uint32_t v = 0;
                for (int i = 0; i < size; i++)
                    v |= hw::CdRead((o - 0x800 + i) & 3) << (8 * i);
                return v;
            }
            if (o >= 0xC00 && o < 0x1000)
            {
                uint32_t v = hw::SpuRead((o - 0xC00) & ~1u);
                if (size == 4)
                    v |= hw::SpuRead((o - 0xC00 + 2) & ~1u) << 16;
                else if (size == 1)
                    v = (o & 1) ? v >> 8 : v & 0xFF;
                return v;
            }
            return 0; // Expansion 2.
        }

        void NarrowWrite(uint32_t o, uint32_t v, int size)
        {
            if (o >= 0x40 && o < 0x60)
                hw::SioWrite(o - 0x40, v, size);
            else if (o >= 0x800 && o < 0x804)
            {
                for (int i = 0; i < size; i++)
                    hw::CdWrite((o - 0x800 + i) & 3, uint8_t(v >> (8 * i)));
            }
            else if (o >= 0xC00 && o < 0x1000)
            {
                hw::SpuWrite((o - 0xC00) & ~1u, uint16_t(v));
                if (size == 4)
                    hw::SpuWrite((o - 0xC00 + 2) & ~1u, uint16_t(v >> 16));
            }
            else if (o >= 0x1000)
            {
                // Expansion 2: the DUART's transmit register carries debug text on dev kits.
                if (o == 0x1023 || o == 0x1080)
                    fputc(int(v & 0xFF), stderr);
            }
        }

        uint32_t Read(uint32_t a, int size)
        {
            if (a == 0xFFFE0130)
                return g_cacheControl;
            uint32_t p = Physical(a);
            if (p >= 0x1F801000 && p < 0x1F803000)
            {
                uint32_t o = p - 0x1F801000;
                if (NarrowDevice(o))
                    return NarrowRead(o, size);
                uint32_t v = IoRead32(o & ~3u) >> ((o & 3) * 8);
                return size == 4 ? v : (size == 2 ? v & 0xFFFF : v & 0xFF);
            }
            if (p >= 0x1FC00000 && p < 0x1FC80000)
            {
                uint32_t o = p - 0x1FC00000;
                uint32_t v = 0;
                for (int i = 0; i < size; i++)
                    v |= uint32_t(g_bios[o + i]) << (8 * i);
                return v;
            }
            if (p >= 0x1F000000 && p < 0x1F800000)
                return size == 4 ? 0xFFFFFFFF : (size == 2 ? 0xFFFF : 0xFF); // Expansion 1: nothing there.
            if ((p & 0xFFFFFC00) == 0x1F800000)
                return 0; // The scratchpad isn't reachable through KSEG1.
            Unknown("read (unmapped)", a, 0);
            return 0;
        }

        void Write(uint32_t a, uint32_t v, int size)
        {
            if (a == 0xFFFE0130)
            {
                g_cacheControl = v;
                return;
            }
            uint32_t p = Physical(a);
            if (p >= 0x1F801000 && p < 0x1F803000)
            {
                uint32_t o = p - 0x1F801000;
                if (NarrowDevice(o))
                    NarrowWrite(o, v, size);
                else
                    IoWrite32(o & ~3u, size == 4 ? v : v << ((o & 3) * 8));
                return;
            }
            if (p >= 0x1FC00000 && p < 0x1FC80000)
                return;
            if (p >= 0x1F000000 && p < 0x1F800000)
                return;
            Unknown("write (unmapped)", a, v);
        }
    }

    uint32_t BusRead8(uint32_t a) { return Read(a, 1); }
    uint32_t BusRead16(uint32_t a) { return Read(a, 2); }
    uint32_t BusRead32(uint32_t a) { return Read(a, 4); }
    void BusWrite8(uint32_t a, uint32_t v) { Write(a, v, 1); }
    void BusWrite16(uint32_t a, uint32_t v) { Write(a, v, 2); }
    void BusWrite32(uint32_t a, uint32_t v) { Write(a, v, 4); }

    void BusState(state::Stream& s)
    {
        s.Section(state::Tag("BUS "));
        s.Bytes(g_ram, RAM_SIZE);
        s.Bytes(g_scratch, 1024);
        s.Do(g_memControl);
        s.Do(g_ramSize);
        s.Do(g_cacheControl);
        if (s.Loading())
        {
            // The code in RAM may be different: check every page against the recompiled code again.
            for (uint32_t page = 0; page < CODE_PAGES; page++)
                if (g_codePage[page])
                    g_codeDirty[page] = 1;
        }
    }
}
