#pragma once
// Hardware events on the CPU's clock. Each piece of hardware owns one slot.
#include "cpu.h"

namespace psx
{
    constexpr int64_t CPU_HZ = 33868800;

    enum EventSlot
    {
        EV_GPU,     // Scanlines and vblank.
        EV_TIMER0,
        EV_TIMER1,
        EV_TIMER2,
        EV_CDROM,   // Command responses.
        EV_CDREAD,  // Sector reads and CD audio.
        EV_SPU,     // Audio samples.
        EV_DMA,
        EV_MDEC,
        EV_SIO,
        EV_BIOS,    // HLE BIOS jobs (memory card completion).
        EV_COUNT,
    };

    using EventFn = void (*)(int64_t late);

    void SchedInit();
    void SchedSet(EventSlot slot, int64_t cyclesFromNow, EventFn fn);
    // Each slot always runs the same function; its part of the console names it when a state is saved or loaded
    // (states keep slots, not addresses, so they work in every build). False if an active slot has no function.
    void SchedHandler(EventSlot slot, EventFn fn);
    bool SchedHandlersOk();
    void SchedCancel(EventSlot slot);
    bool SchedActive(EventSlot slot);
    int64_t SchedRemaining(EventSlot slot);
    // Runs every event that is due, then works out the next one.
    void SchedRun();
    // Makes running code come back to the dispatcher at its next check.
    inline void SchedBreak() { g_cpu.nextEvent = g_cpu.cycle; }
    void SchedRecompute();

    // ---- Interrupt controller ----
    enum Irq
    {
        IRQ_VBLANK = 0, IRQ_GPU = 1, IRQ_CDROM = 2, IRQ_DMA = 3, IRQ_TIMER0 = 4, IRQ_TIMER1 = 5, IRQ_TIMER2 = 6,
        IRQ_SIO0 = 7, IRQ_SIO1 = 8, IRQ_SPU = 9, IRQ_LIGHTPEN = 10,
    };
    extern uint32_t g_iStat, g_iMask;
    void IrqRaise(Irq irq);
    void IrqUpdate(); // Recomputes CAUSE.IP2 and breaks to the dispatcher if an interrupt is now deliverable.
    bool IrqDeliverable();
}
