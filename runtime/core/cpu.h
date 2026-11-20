#pragma once
// The R3000A's state, shared by the interpreter, the recompiled code and the HLE BIOS.
#include <cstdint>

namespace psx
{
    enum Reg
    {
        ZERO, AT, V0, V1, A0, A1, A2, A3,
        T0, T1, T2, T3, T4, T5, T6, T7,
        S0, S1, S2, S3, S4, S5, S6, S7,
        T8, T9, K0, K1, GP, SP, FP, RA,
    };

    enum Cop0
    {
        COP0_BPC = 3, COP0_BDA = 5, COP0_JUMPDEST = 6, COP0_DCIC = 7, COP0_BADVADDR = 8, COP0_BDAM = 9,
        COP0_BPCM = 11, COP0_SR = 12, COP0_CAUSE = 13, COP0_EPC = 14, COP0_PRID = 15,
    };

    enum Exception
    {
        EXC_INT = 0, EXC_ADEL = 4, EXC_ADES = 5, EXC_IBE = 6, EXC_DBE = 7, EXC_SYSCALL = 8, EXC_BREAK = 9,
        EXC_RI = 10, EXC_CPU = 11, EXC_OVERFLOW = 12,
    };

    struct CpuState
    {
        uint32_t r[32];
        uint32_t hi, lo;
        uint32_t pc;    // Where execution continues when control returns to the dispatcher.
        uint32_t cop0[32];

        // Time, in CPU cycles (33.8688 MHz). Code adds to it; when it reaches nextEvent, hardware gets to run.
        int64_t cycle;
        int64_t nextEvent;

        // Set when something (an interrupt becoming pending, an exception) needs the dispatcher's attention now.
        uint32_t pendingCheck;
    };

    extern CpuState g_cpu;

    // Cycles each instruction costs. Lower values run more of the game's code per frame ("CPU overclock").
    extern int g_cyclesPerInstrNum;   // Numerator.
    constexpr int CYCLE_SHIFT = 8;     // cycles = instructions * num >> 8
}
