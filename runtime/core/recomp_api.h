#pragma once
// What the recompiled code uses. psxrecomp writes C++ against this header.
#include "cpu.h"
#include "exec.h"
#include "gte.h"
#include "mem.h"

#define R(n) c->r[n]
#define CYC(n) (int64_t((int64_t(n) * psx::g_cyclesPerInstrNum) >> psx::CYCLE_SHIFT))
// Leaves to the dispatcher, which goes on at target.
#define EXIT(target, n) do { c->cycle += CYC(n); c->pc = (target); return; } while (0)
// Goes on at a label of this function, unless the hardware needs to run first.
#define GOTO(target, label, n) do { c->cycle += CYC(n); if (c->cycle >= c->nextEvent) { c->pc = (target); return; } goto label; } while (0)
// An exception (syscall, break, overflow, reserved instruction) at pc.
#define EXCEPTION(code, at, n) do { c->cycle += CYC(n); psx::RaiseException((code), (at), false); return; } while (0)

namespace psx
{
    void RecompBadEntry(CpuState* c);

    inline void Div(CpuState* c, uint32_t a, uint32_t b)
    {
        int32_t n = int32_t(a), d = int32_t(b);
        if (d == 0)
        {
            c->hi = uint32_t(n);
            c->lo = n >= 0 ? 0xFFFFFFFFu : 1u;
        }
        else if (a == 0x80000000u && d == -1)
        {
            c->hi = 0;
            c->lo = 0x80000000u;
        }
        else
        {
            c->lo = uint32_t(n / d);
            c->hi = uint32_t(n % d);
        }
    }

    inline void Divu(CpuState* c, uint32_t a, uint32_t b)
    {
        if (b == 0)
        {
            c->hi = a;
            c->lo = 0xFFFFFFFFu;
        }
        else
        {
            c->lo = a / b;
            c->hi = a % b;
        }
    }
}
