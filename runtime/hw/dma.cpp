// DMA controller. Transfers finish at once (with a short delay before the interrupt), which is what games written
// against the libraries expect: they wait on the channel's busy bit or its interrupt.
#include "../core/state.h"
#include "hw.h"
#include "../core/mem.h"
#include "../core/sched.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace psx::hw
{
    bool g_dmaLog;

    namespace
    {
        struct Channel
        {
            uint32_t madr, bcr, chcr;
        };
        Channel g_ch[7];
        uint32_t g_dpcr = 0x07654321;
        uint32_t g_dicr;
        uint32_t g_pendingDone; // Channels whose completion interrupt is waiting.

        uint32_t* RamWord(uint32_t a) { return reinterpret_cast<uint32_t*>(&g_ram[a & 0x1FFFFC]); }

        void UpdateMasterFlag()
        {
            bool force = (g_dicr >> 15) & 1;
            bool enable = (g_dicr >> 23) & 1;
            uint32_t flags = (g_dicr >> 24) & 0x7F, mask = (g_dicr >> 16) & 0x7F;
            bool master = force || (enable && (flags & mask));
            bool was = (g_dicr >> 31) & 1;
            g_dicr = (g_dicr & 0x7FFFFFFF) | (master ? 0x80000000 : 0);
            if (master && !was)
                IrqRaise(IRQ_DMA);
        }

        void Done(int ch)
        {
            g_ch[ch].chcr &= ~0x11000000u;
            if (g_dicr & (1u << (16 + ch)))
                g_dicr |= 1u << (24 + ch);
            UpdateMasterFlag();
        }

        int64_t g_due[7]; // When each pending channel finishes (CPU cycles).

        void ScheduleNext();

        void OnDoneEvent(int64_t)
        {
            uint32_t pending = g_pendingDone;
            for (int ch = 0; ch < 7; ch++)
                if ((pending & (1u << ch)) && g_due[ch] <= g_cpu.cycle)
                {
                    g_pendingDone &= ~(1u << ch);
                    Done(ch);
                }
            ScheduleNext();
        }

        // Each channel finishes at its own time: one shared deadline let a quick transfer finish a slow one early
        // (or the other way round), which put the movie player's decode and upload of picture slices out of order.
        void ScheduleNext()
        {
            int64_t next = INT64_MAX;
            for (int ch = 0; ch < 7; ch++)
                if (g_pendingDone & (1u << ch))
                    next = std::min(next, g_due[ch]);
            if (next != INT64_MAX)
                SchedSet(EV_DMA, next - g_cpu.cycle, OnDoneEvent);
        }

        void FinishLater(int ch, int64_t cycles)
        {
            g_pendingDone |= 1u << ch;
            g_due[ch] = g_cpu.cycle + cycles;
            ScheduleNext();
        }

        void BlockTransfer(int ch, uint32_t words)
        {
            Channel& c = g_ch[ch];
            bool toRam = (c.chcr & 1) == 0;
            int step = (c.chcr & 2) ? -4 : 4;
            uint32_t a = c.madr & 0x1FFFFC;
            switch (ch)
            {
            case 0: // MDEC in
            {
                std::vector<uint32_t> buf(words);
                for (uint32_t i = 0; i < words; i++, a += step)
                    buf[i] = *RamWord(a);
                MdecDmaIn(buf.data(), words);
                break;
            }
            case 1: // MDEC out
            {
                std::vector<uint32_t> buf(words);
                MdecDmaOut(buf.data(), words);
                for (uint32_t i = 0; i < words; i++, a += step)
                {
                    *RamWord(a) = buf[i];
                    MarkWrite(a & 0x1FFFFC);
                }
                break;
            }
            case 2: // GPU
                if (toRam)
                {
                    std::vector<uint32_t> buf(words);
                    GpuDmaRead(buf.data(), words);
                    for (uint32_t i = 0; i < words; i++, a += step)
                    {
                        *RamWord(a) = buf[i];
                        MarkWrite(a & 0x1FFFFC);
                    }
                }
                else
                {
                    std::vector<uint32_t> buf(words);
                    for (uint32_t i = 0; i < words; i++, a += step)
                        buf[i] = *RamWord(a);
                    GpuDmaWrite(buf.data(), words);
                }
                break;
            case 3: // CD-ROM
            {
                std::vector<uint8_t> buf(words * 4);
                CdDmaRead(buf.data(), words * 4);
                for (uint32_t i = 0; i < words; i++, a += step)
                {
                    memcpy(RamWord(a), &buf[i * 4], 4);
                    MarkWrite(a & 0x1FFFFC);
                }
                break;
            }
            case 4: // SPU
            {
                std::vector<uint16_t> buf(words * 2);
                if (toRam)
                {
                    SpuDmaRead(buf.data(), words * 2);
                    for (uint32_t i = 0; i < words; i++, a += step)
                    {
                        memcpy(RamWord(a), &buf[i * 2], 4);
                        MarkWrite(a & 0x1FFFFC);
                    }
                }
                else
                {
                    for (uint32_t i = 0; i < words; i++, a += step)
                        memcpy(&buf[i * 2], RamWord(a), 4);
                    SpuDmaWrite(buf.data(), words * 2);
                }
                break;
            }
            case 6: // OTC: clears an ordering table, backwards.
            {
                for (uint32_t i = 0; i < words; i++)
                {
                    uint32_t v = (i == words - 1) ? 0x00FFFFFF : ((a - 4) & 0x1FFFFF);
                    *RamWord(a) = v;
                    MarkWrite(a & 0x1FFFFC);
                    a -= 4;
                }
                break;
            }
            default:
                break;
            }
            c.madr = (c.madr & 0xFF000000) | (a & 0xFFFFFF);
        }

        void Start(int ch)
        {
            Channel& c = g_ch[ch];
            uint32_t mode = (c.chcr >> 9) & 3;
            if (g_dmaLog && (ch != 2 || mode == 1))
                fprintf(stderr, "[dma] channel %d: madr %08X bcr %08X chcr %08X (pc %08X)\n", ch, c.madr, c.bcr, c.chcr, g_cpu.pc);
            if (mode == 2 && ch == 2)
            {
                // Linked list to the GPU.
                uint32_t a = c.madr & 0x1FFFFC;
                uint32_t total = 0;
                for (int guard = 0; guard < 0x100000; guard++)
                {
                    uint32_t header = *RamWord(a);
                    uint32_t n = header >> 24;
                    if (n)
                        GpuDmaWrite(RamWord(a + 4), n);
                    total += n + 1;
                    if (header & 0x800000)
                        break;
                    a = header & 0x1FFFFC;
                }
                c.madr = 0x00FFFFFF;
                FinishLater(ch, 16 + total);
                return;
            }
            uint32_t words;
            if (mode == 0)
            {
                words = c.bcr & 0xFFFF;
                if (words == 0)
                    words = 0x10000;
            }
            else
            {
                uint32_t blockSize = c.bcr & 0xFFFF, blocks = c.bcr >> 16;
                words = blockSize * blocks;
                c.bcr &= 0xFFFF; // Block count reaches 0.
            }
            BlockTransfer(ch, words);
            // The MDEC and CD-ROM transfers take their time on the real console; the libraries poll for the end.
            // The MDEC's output comes as fast as it decodes: about 2700 cycles for a 16x16 macroblock (192 words at
            // 24 bit, 128 at 15 bit). Movie players decode a slice into one buffer while the previous slice goes to
            // VRAM from the other, and count on the upload being the quicker of the two.
            int64_t cycles = 16 + words;
            if (ch == 1)
                cycles = 16 + int64_t(words) * 16;
            FinishLater(ch, cycles);
        }

        bool Enabled(int ch) { return (g_dpcr >> (ch * 4 + 3)) & 1; }

        void TryStart(int ch)
        {
            Channel& c = g_ch[ch];
            if (!(c.chcr & 0x01000000) || !Enabled(ch))
                return;
            uint32_t mode = (c.chcr >> 9) & 3;
            if (mode == 0 && !(c.chcr & 0x10000000))
                return; // Manual mode waits for the trigger bit.
            if (ch == 0 && !MdecInReady())
                return;
            if (ch == 1 && !MdecOutReady())
                return;
            Start(ch);
        }
    }

    uint32_t DmaRead(uint32_t o)
    {
        if (o < 0x70)
        {
            Channel& c = g_ch[o >> 4];
            switch (o & 0xF)
            {
            case 0: return c.madr;
            case 4: return c.bcr;
            case 8: return c.chcr;
            }
            return 0;
        }
        if (o == 0x70)
            return g_dpcr;
        if (o == 0x74)
            return g_dicr;
        return 0;
    }

    void DmaWrite(uint32_t o, uint32_t v)
    {
        if (o < 0x70)
        {
            int ch = int(o >> 4);
            Channel& c = g_ch[ch];
            switch (o & 0xF)
            {
            case 0: c.madr = v & 0xFFFFFF; break;
            case 4: c.bcr = v; break;
            case 8:
                if (ch == 6)
                    c.chcr = (v & 0x51000000) | 2;
                else
                    c.chcr = v;
                TryStart(ch);
                break;
            }
            return;
        }
        if (o == 0x70)
        {
            g_dpcr = v;
            // Enabling a channel starts a transfer that was waiting for it. Not one that has already run and only
            // waits to report its end (its busy bit is still set until then): starting that again would send the
            // rest of its memory (its block count is 0 now) and end it early, which upsets the libraries' queue of
            // GPU transfers (the CD-ROM driver writes DPCR while one is finishing: the status screen broke).
            for (int ch = 0; ch < 7; ch++)
                if (!(g_pendingDone & (1u << ch)))
                    TryStart(ch);
            return;
        }
        if (o == 0x74)
        {
            // Bits 24-30 acknowledge on writing 1.
            uint32_t ack = v & 0x7F000000;
            g_dicr = (g_dicr & ~ack & 0x7F000000) | (v & 0x00FF803F);
            UpdateMasterFlag();
            // The master flag drops when nothing is left.
            uint32_t flags = (g_dicr >> 24) & 0x7F, mask = (g_dicr >> 16) & 0x7F;
            if (!((g_dicr >> 15) & 1) && !(((g_dicr >> 23) & 1) && (flags & mask)))
                g_dicr &= 0x7FFFFFFF;
        }
    }

    void DmaKick(int ch)
    {
        TryStart(ch);
    }

    void DmaReset()
    {
        for (Channel& c : g_ch)
            c = {};
        g_dpcr = 0x07654321;
        g_dicr = 0;
        g_pendingDone = 0;
    }
}

namespace psx::hw
{
    void DmaState(state::Stream& s)
    {
        s.Section(state::Tag("DMA "));
        SchedHandler(EV_DMA, OnDoneEvent);
        s.Do(g_ch);
        s.Do(g_dpcr);
        s.Do(g_dicr);
        s.Do(g_pendingDone);
        s.Do(g_due);
    }
}
