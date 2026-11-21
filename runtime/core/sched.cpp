#include "state.h"
#include "sched.h"
#include <climits>

namespace psx
{
    namespace
    {
        struct Event
        {
            int64_t when = INT64_MAX;
            EventFn fn = nullptr;
            bool active = false;
        };
        Event g_events[EV_COUNT];
    }

    uint32_t g_iStat, g_iMask;

    void SchedInit()
    {
        for (Event& e : g_events)
            e = Event{};
        g_cpu.nextEvent = INT64_MAX;
    }

    void SchedRecompute()
    {
        int64_t next = INT64_MAX;
        for (const Event& e : g_events)
            if (e.active && e.when < next)
                next = e.when;
        if (IrqDeliverable())
            next = g_cpu.cycle;
        g_cpu.nextEvent = next;
    }

    void SchedSet(EventSlot slot, int64_t cyclesFromNow, EventFn fn)
    {
        Event& e = g_events[slot];
        e.when = g_cpu.cycle + (cyclesFromNow < 1 ? 1 : cyclesFromNow);
        e.fn = fn;
        e.active = true;
        if (e.when < g_cpu.nextEvent)
            g_cpu.nextEvent = e.when;
    }

    void SchedCancel(EventSlot slot)
    {
        g_events[slot].active = false;
    }

    void SchedHandler(EventSlot slot, EventFn fn)
    {
        g_events[slot].fn = fn;
    }

    bool SchedHandlersOk()
    {
        for (const Event& e : g_events)
            if (e.active && !e.fn)
                return false;
        return true;
    }

    bool SchedActive(EventSlot slot)
    {
        return g_events[slot].active;
    }

    int64_t SchedRemaining(EventSlot slot)
    {
        return g_events[slot].active ? g_events[slot].when - g_cpu.cycle : 0;
    }

    void SchedRun()
    {
        for (int guard = 0; guard < 64; guard++)
        {
            bool ran = false;
            for (int i = 0; i < EV_COUNT; i++)
            {
                Event& e = g_events[i];
                if (e.active && e.when <= g_cpu.cycle)
                {
                    e.active = false;
                    int64_t late = g_cpu.cycle - e.when;
                    e.fn(late);
                    ran = true;
                }
            }
            if (!ran)
                break;
        }
        SchedRecompute();
    }

    bool IrqDeliverable()
    {
        uint32_t sr = g_cpu.cop0[COP0_SR];
        return (g_iStat & g_iMask) != 0 && (sr & 1) && (sr & 0x400);
    }

    void IrqUpdate()
    {
        if (g_iStat & g_iMask)
            g_cpu.cop0[COP0_CAUSE] |= 0x400;
        else
            g_cpu.cop0[COP0_CAUSE] &= ~0x400u;
        if (IrqDeliverable())
            SchedBreak();
    }

    void IrqRaise(Irq irq)
    {
        g_iStat |= 1u << irq;
        IrqUpdate();
    }

    void SchedState(state::Stream& s)
    {
        s.Section(state::Tag("SCHD"));
        for (Event& e : g_events)
        {
            s.Do(e.when);
            s.Do(e.active);
            if (s.Version() == 1)
            {
                int64_t oldAddress = 0;
                s.Do(oldAddress);
            }
        }
        s.Do(g_iStat);
        s.Do(g_iMask);
        if (s.Loading())
            SchedRecompute();
    }
}
