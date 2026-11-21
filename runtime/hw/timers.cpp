// Root counters. Counters running from the system clock are worked out from the CPU's clock when read; timer 1
// counting scanlines is stepped by the GPU.
#include "../core/state.h"
#include "hw.h"
#include "../core/sched.h"
#include <algorithm>
#include <climits>

namespace psx::hw
{
    namespace
    {
        struct Timer
        {
            uint32_t mode = 0x400;
            uint32_t target = 0;
            uint32_t value = 0;     // Counter as of 'since'.
            int64_t since = 0;      // Cycle 'value' was taken at.
            int64_t fraction = 0;   // Cycles not yet counted (for divided clocks).
            bool stopped = false;
        };
        Timer g_t[3];
        bool g_hblank, g_vblank;

        // Clock divider of a counter in CPU cycles per tick, 0 for hblank counting.
        int64_t Divider(int i)
        {
            uint32_t src = (g_t[i].mode >> 8) & 3;
            if (i == 0)
                return (src & 1) ? 5 : 1; // Dot clock: about 5 CPU cycles per dot at 320 wide (approximation).
            if (i == 1)
                return (src & 1) ? 0 : 1;
            return (src & 2) ? 8 : 1;
        }

        void TimerIrq(int i)
        {
            Timer& t = g_t[i];
            if (t.mode & 0x80)
            {
                t.mode ^= 0x400; // Toggle mode.
                if (!(t.mode & 0x400))
                    IrqRaise(psx::Irq(IRQ_TIMER0 + i));
            }
            else
            {
                t.mode &= ~0x400u;
                IrqRaise(psx::Irq(IRQ_TIMER0 + i));
                // Pulse mode: the request bit goes back up right away.
                t.mode |= 0x400;
            }
        }

        // Ticks until the counter equals its target, and until it wraps back to 0 (after the target with
        // "reset at target", after 0xFFFF otherwise).
        void Distances(const Timer& t, int64_t& toTarget, int64_t& toWrap)
        {
            toTarget = t.target > t.value ? int64_t(t.target) - t.value : INT64_MAX;
            if ((t.mode & 8) && t.value <= t.target)
                toWrap = int64_t(t.target) - t.value + 1;
            else
                toWrap = 0x10000 - int64_t(t.value);
        }

        // Adds ticks to a counter, raising its interrupts on the way.
        void AddTicks(int i, int64_t ticks)
        {
            Timer& t = g_t[i];
            if (t.stopped)
                return;
            while (ticks > 0)
            {
                int64_t toTarget, toWrap;
                Distances(t, toTarget, toWrap);
                int64_t step = std::min(ticks, std::min(toTarget, toWrap));
                bool atTarget = step == toTarget;
                bool wraps = step == toWrap;
                bool overflow = wraps && !((t.mode & 8) && t.value <= t.target);
                t.value += uint32_t(step);
                ticks -= step;
                if (atTarget)
                {
                    t.mode |= 0x800;
                    if (t.mode & 0x10)
                        TimerIrq(i);
                }
                if (wraps)
                {
                    t.value = 0;
                    if (overflow)
                    {
                        t.mode |= 0x1000;
                        if (t.mode & 0x20)
                            TimerIrq(i);
                    }
                }
            }
        }

        void Catch(int i)
        {
            Timer& t = g_t[i];
            int64_t div = Divider(i);
            int64_t now = g_cpu.cycle;
            if (div == 0)
            {
                t.since = now;
                return;
            }
            int64_t elapsed = now - t.since + t.fraction;
            t.since = now;
            t.fraction = elapsed % div;
            AddTicks(i, elapsed / div);
        }

        void Reschedule(int i);

        void OnEvent0(int64_t) { Catch(0); Reschedule(0); }
        void OnEvent1(int64_t) { Catch(1); Reschedule(1); }
        void OnEvent2(int64_t) { Catch(2); Reschedule(2); }

        void Reschedule(int i)
        {
            Timer& t = g_t[i];
            EventSlot slot = EventSlot(EV_TIMER0 + i);
            int64_t div = Divider(i);
            if (div == 0 || t.stopped || !(t.mode & 0x30))
            {
                SchedCancel(slot);
                return;
            }
            int64_t toTarget, toWrap;
            Distances(t, toTarget, toWrap);
            int64_t ticks = std::min(toTarget, toWrap);
            if (ticks == INT64_MAX)
            {
                SchedCancel(slot);
                return;
            }
            EventFn fns[3] = { OnEvent0, OnEvent1, OnEvent2 };
            SchedSet(slot, ticks * div - t.fraction, fns[i]);
        }
    }

    uint32_t TimerRead(uint32_t o)
    {
        int i = int(o >> 4);
        if (i > 2)
            return 0;
        Timer& t = g_t[i];
        Catch(i);
        switch (o & 0xF)
        {
        case 0: return t.value & 0xFFFF;
        case 4:
        {
            uint32_t m = t.mode;
            t.mode &= ~0x1800u; // Reached flags clear on reading.
            return m;
        }
        case 8: return t.target;
        }
        return 0;
    }

    void TimerWrite(uint32_t o, uint32_t v)
    {
        int i = int(o >> 4);
        if (i > 2)
            return;
        Timer& t = g_t[i];
        Catch(i);
        switch (o & 0xF)
        {
        case 0:
            t.value = v & 0xFFFF;
            t.fraction = 0;
            break;
        case 4:
            t.mode = (v & 0x3FF) | 0x400;
            t.value = 0;
            t.fraction = 0;
            // Timer 2 sync modes 0 and 3 stop the counter.
            t.stopped = (i == 2 && (t.mode & 1) && (((t.mode >> 1) & 3) == 0 || ((t.mode >> 1) & 3) == 3));
            break;
        case 8:
            t.target = v & 0xFFFF;
            break;
        }
        Reschedule(i);
    }

    void TimersOnHblank(int count)
    {
        if (Divider(1) == 0)
            AddTicks(1, count);
    }

    void TimersSetBlanking(bool hblank, bool vblank)
    {
        g_hblank = hblank;
        g_vblank = vblank;
    }

    void TimersReset()
    {
        for (Timer& t : g_t)
            t = Timer{};
        for (int i = 0; i < 3; i++)
            g_t[i].since = g_cpu.cycle;
    }
}

namespace psx::hw
{
    void TimersState(state::Stream& s)
    {
        s.Section(state::Tag("TIMR"));
        SchedHandler(EV_TIMER0, OnEvent0);
        SchedHandler(EV_TIMER1, OnEvent1);
        SchedHandler(EV_TIMER2, OnEvent2);
        s.Do(g_t);
        s.Do(g_hblank);
        s.Do(g_vblank);
    }
}
