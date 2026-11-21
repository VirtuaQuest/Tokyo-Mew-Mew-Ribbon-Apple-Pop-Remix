// The interpreter. Exact about branch and load delay slots, since it is also the reference the recompiled code is
// checked against.
#include "exec.h"
#include "gte.h"
#include "mem.h"
#include "sched.h"
#include <algorithm>
#include <cstdio>
#include <vector>

namespace psx
{
    bool g_interpretOnly = false;
    uint32_t g_watchLo = 1, g_watchHi = 0; // Logs the code that stores into [lo, hi] (interpreter only, debugging).
    int g_watchLimit = 4000;
    extern uint32_t g_interpreterStoppedAt;
    std::vector<uint32_t> g_breakpoints;
    int g_breakLimit = 200;
    extern BlockFn* g_table; // dispatch.cpp

    namespace
    {
        struct State
        {
            uint32_t npc;          // Address of the next instruction to run.
            bool delayed;          // The instruction about to run is in a branch delay slot.
            uint32_t branchTarget; // Where the branch goes after the delay slot.
            bool branchPending;
            int loadReg;           // Load waiting to land after the next instruction.
            uint32_t loadValue;
        };

        inline int32_t S16(uint32_t v) { return int16_t(v); }

        // Runs the instruction at c->pc. Returns false on an exception (pc already set to the vector).
        bool Step(CpuState* c, State& s)
        {
            uint32_t pc = c->pc;
            uint32_t op = Read32(pc);
            if (!g_breakpoints.empty() && g_breakLimit > 0 && std::find(g_breakpoints.begin(), g_breakpoints.end(), pc) != g_breakpoints.end())
            {
                g_breakLimit--;
                fprintf(stderr, "[break %08X] v0 %08X v1 %08X a0 %08X a1 %08X a2 %08X a3 %08X s0 %08X s1 %08X s2 %08X s3 %08X s4 %08X s5 %08X s6 %08X s7 %08X fp %08X sp %08X ra %08X\n",
                    pc, c->r[V0], c->r[V1], c->r[A0], c->r[A1], c->r[A2], c->r[A3], c->r[S0], c->r[S1], c->r[S2], c->r[S3], c->r[S4], c->r[S5], c->r[S6], c->r[S7],
                    c->r[FP], c->r[SP], c->r[RA]);
            }
            bool inDelay = s.branchPending;
            uint32_t branchTo = s.branchTarget;
            s.branchPending = false;

            // The load from the previous instruction lands after this one reads its operands.
            int pendingReg = s.loadReg;
            uint32_t pendingValue = s.loadValue;
            s.loadReg = 0;
            int newLoadReg = 0;
            uint32_t newLoadValue = 0;
            int written = -1; // Register this instruction writes (cancels a pending load to it).

            uint32_t rs = (op >> 21) & 31, rt = (op >> 16) & 31, rd = (op >> 11) & 31, sa = (op >> 6) & 31;
            uint32_t imm = op & 0xFFFF;
            uint32_t simm = uint32_t(S16(imm));
            uint32_t* r = c->r;
            uint32_t nextPc = pc + 4;
            bool takeBranch = false;
            uint32_t target = 0;

            auto set = [&](uint32_t reg, uint32_t v) {
                if (reg)
                    r[reg] = v;
                written = int(reg);
            };
            auto load = [&](uint32_t reg, uint32_t v) {
                newLoadReg = int(reg);
                newLoadValue = v;
            };
            auto exception = [&](uint32_t code) {
                // Pending load still lands.
                if (pendingReg)
                    r[pendingReg] = pendingValue;
                r[0] = 0;
                RaiseException(code, inDelay ? pc - 4 : pc, inDelay);
                s.loadReg = 0;
                return false;
            };

            switch (op >> 26)
            {
            case 0x00: // SPECIAL
                switch (op & 0x3F)
                {
                case 0x00: set(rd, r[rt] << sa); break;
                case 0x02: set(rd, r[rt] >> sa); break;
                case 0x03: set(rd, uint32_t(int32_t(r[rt]) >> sa)); break;
                case 0x04: set(rd, r[rt] << (r[rs] & 31)); break;
                case 0x06: set(rd, r[rt] >> (r[rs] & 31)); break;
                case 0x07: set(rd, uint32_t(int32_t(r[rt]) >> (r[rs] & 31))); break;
                case 0x08: takeBranch = true; target = r[rs]; break; // JR
                case 0x09: takeBranch = true; target = r[rs]; set(rd, pc + 8); break; // JALR
                case 0x0C: return exception(EXC_SYSCALL);
                case 0x0D: return exception(EXC_BREAK);
                case 0x10: set(rd, c->hi); break;
                case 0x11: c->hi = r[rs]; break;
                case 0x12: set(rd, c->lo); break;
                case 0x13: c->lo = r[rs]; break;
                case 0x18:
                {
                    int64_t p = int64_t(int32_t(r[rs])) * int32_t(r[rt]);
                    c->lo = uint32_t(p);
                    c->hi = uint32_t(uint64_t(p) >> 32);
                    break;
                }
                case 0x19:
                {
                    uint64_t p = uint64_t(r[rs]) * r[rt];
                    c->lo = uint32_t(p);
                    c->hi = uint32_t(p >> 32);
                    break;
                }
                case 0x1A:
                {
                    int32_t n = int32_t(r[rs]), d = int32_t(r[rt]);
                    if (d == 0)
                    {
                        c->hi = uint32_t(n);
                        c->lo = n >= 0 ? 0xFFFFFFFF : 1;
                    }
                    else if (uint32_t(n) == 0x80000000 && d == -1)
                    {
                        c->hi = 0;
                        c->lo = 0x80000000;
                    }
                    else
                    {
                        c->lo = uint32_t(n / d);
                        c->hi = uint32_t(n % d);
                    }
                    break;
                }
                case 0x1B:
                {
                    uint32_t n = r[rs], d = r[rt];
                    if (d == 0)
                    {
                        c->hi = n;
                        c->lo = 0xFFFFFFFF;
                    }
                    else
                    {
                        c->lo = n / d;
                        c->hi = n % d;
                    }
                    break;
                }
                case 0x20:
                {
                    uint32_t v = r[rs] + r[rt];
                    if (((r[rs] ^ v) & (r[rt] ^ v)) >> 31)
                        return exception(EXC_OVERFLOW);
                    set(rd, v);
                    break;
                }
                case 0x21: set(rd, r[rs] + r[rt]); break;
                case 0x22:
                {
                    uint32_t v = r[rs] - r[rt];
                    if (((r[rs] ^ r[rt]) & (r[rs] ^ v)) >> 31)
                        return exception(EXC_OVERFLOW);
                    set(rd, v);
                    break;
                }
                case 0x23: set(rd, r[rs] - r[rt]); break;
                case 0x24: set(rd, r[rs] & r[rt]); break;
                case 0x25: set(rd, r[rs] | r[rt]); break;
                case 0x26: set(rd, r[rs] ^ r[rt]); break;
                case 0x27: set(rd, ~(r[rs] | r[rt])); break;
                case 0x2A: set(rd, int32_t(r[rs]) < int32_t(r[rt]) ? 1 : 0); break;
                case 0x2B: set(rd, r[rs] < r[rt] ? 1 : 0); break;
                default: return exception(EXC_RI);
                }
                break;
            case 0x01: // REGIMM
            {
                bool link = (rt & 0x1E) == 0x10;
                bool cond = (rt & 1) ? int32_t(r[rs]) >= 0 : int32_t(r[rs]) < 0;
                if (link)
                    set(31, pc + 8);
                if (cond)
                {
                    takeBranch = true;
                    target = pc + 4 + (simm << 2);
                }
                break;
            }
            case 0x02: takeBranch = true; target = (pc & 0xF0000000) | ((op & 0x3FFFFFF) << 2); break;
            case 0x03: takeBranch = true; target = (pc & 0xF0000000) | ((op & 0x3FFFFFF) << 2); set(31, pc + 8); break;
            case 0x04: if (r[rs] == r[rt]) { takeBranch = true; target = pc + 4 + (simm << 2); } break;
            case 0x05: if (r[rs] != r[rt]) { takeBranch = true; target = pc + 4 + (simm << 2); } break;
            case 0x06: if (int32_t(r[rs]) <= 0) { takeBranch = true; target = pc + 4 + (simm << 2); } break;
            case 0x07: if (int32_t(r[rs]) > 0) { takeBranch = true; target = pc + 4 + (simm << 2); } break;
            case 0x08:
            {
                uint32_t v = r[rs] + simm;
                if (((r[rs] ^ v) & (simm ^ v)) >> 31)
                    return exception(EXC_OVERFLOW);
                set(rt, v);
                break;
            }
            case 0x09: set(rt, r[rs] + simm); break;
            case 0x0A: set(rt, int32_t(r[rs]) < int32_t(simm) ? 1 : 0); break;
            case 0x0B: set(rt, r[rs] < simm ? 1 : 0); break;
            case 0x0C: set(rt, r[rs] & imm); break;
            case 0x0D: set(rt, r[rs] | imm); break;
            case 0x0E: set(rt, r[rs] ^ imm); break;
            case 0x0F: set(rt, imm << 16); break;
            case 0x10: // COP0
                switch (rs)
                {
                case 0x00: load(rt, Cop0Read(int(rd))); break;
                case 0x04: Cop0Write(int(rd), r[rt]); break;
                case 0x10:
                    if ((op & 0x3F) == 0x10)
                        Rfe();
                    break;
                default: return exception(EXC_RI);
                }
                break;
            case 0x12: // COP2
                if (rs & 0x10)
                    gte::Execute(op);
                else
                    switch (rs)
                    {
                    case 0x00: load(rt, gte::ReadData(int(rd))); break;
                    case 0x02: load(rt, gte::ReadControl(int(rd))); break;
                    case 0x04: gte::WriteData(int(rd), r[rt]); break;
                    case 0x06: gte::WriteControl(int(rd), r[rt]); break;
                    default: return exception(EXC_RI);
                    }
                break;
            case 0x20: load(rt, uint32_t(int32_t(int8_t(Read8(r[rs] + simm))))); break;
            case 0x21: load(rt, uint32_t(int32_t(int16_t(Read16(r[rs] + simm))))); break;
            case 0x22: // LWL: merges with the pending load to the same register.
            {
                uint32_t old = (pendingReg == int(rt)) ? pendingValue : r[rt];
                load(rt, Lwl(r[rs] + simm, old));
                break;
            }
            case 0x23: load(rt, Read32(r[rs] + simm)); break;
            case 0x24: load(rt, Read8(r[rs] + simm)); break;
            case 0x25: load(rt, Read16(r[rs] + simm)); break;
            case 0x26:
            {
                uint32_t old = (pendingReg == int(rt)) ? pendingValue : r[rt];
                load(rt, Lwr(r[rs] + simm, old));
                break;
            }
            case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2E:
                if (g_watchLo <= g_watchHi)
                {
                    uint32_t a = Physical(r[rs] + simm) | 0x80000000;
                    if (a >= g_watchLo && a <= g_watchHi && g_watchLimit > 0)
                    {
                        g_watchLimit--;
                        fprintf(stderr, "[watch] %08X: store %08X to %08X (ra %08X a0 %08X a1 %08X a2 %08X)\n", pc, r[rt], a, r[RA], r[A0], r[A1], r[A2]);
                    }
                }
                switch (op >> 26)
                {
                case 0x28: Write8(r[rs] + simm, r[rt]); break;
                case 0x29: Write16(r[rs] + simm, r[rt]); break;
                case 0x2A: Swl(r[rs] + simm, r[rt]); break;
                case 0x2B: Write32(r[rs] + simm, r[rt]); break;
                case 0x2E: Swr(r[rs] + simm, r[rt]); break;
                }
                break;
            case 0x32: gte::WriteData(int(rt), Read32(r[rs] + simm)); break;  // LWC2
            case 0x3A: Write32(r[rs] + simm, gte::ReadData(int(rt))); break;   // SWC2
            default: return exception(EXC_RI);
            }

            if (pendingReg && pendingReg != written)
                r[pendingReg] = pendingValue;
            r[0] = 0;
            if (newLoadReg)
            {
                s.loadReg = newLoadReg;
                s.loadValue = newLoadValue;
            }

            if (inDelay)
                nextPc = branchTo;
            if (takeBranch)
            {
                s.branchPending = true;
                s.branchTarget = target;
            }
            c->pc = nextPc;
            static uint32_t fraction;
            fraction += uint32_t(g_cyclesPerInstrNum);
            c->cycle += fraction >> CYCLE_SHIFT;
            fraction &= (1u << CYCLE_SHIFT) - 1;
            return true;
        }

        void Finish(CpuState* c, State& s)
        {
            if (s.loadReg)
            {
                c->r[s.loadReg] = s.loadValue;
                s.loadReg = 0;
            }
            c->r[0] = 0;
        }
    }

    void Interpret(CpuState* c)
    {
        State s{};
        g_statInterpreted++;
        NoteInterpreted(c->pc);
        for (;;)
        {
            if (!Step(c, s))
            {
                Finish(c, s);
                return;
            }
            if (s.branchPending)
                continue; // Never stop between a branch and its delay slot.
            if (s.loadReg)
                continue; // Nor with a load in flight.
            if (c->cycle >= c->nextEvent)
            {
                g_interpreterStoppedAt = c->pc;
                break;
            }
            // Stop where the dispatcher has something: recompiled code, or a native function (HLE BIOS, hooks).
            uint32_t p = Physical(c->pc);
            if (p >= 0x800000 || g_table[(p & RAM_MASK) >> 2] != nullptr)
                break;
        }
        Finish(c, s);
    }

    void InterpretOne(CpuState* c)
    {
        State s{};
        Step(c, s);
        while (s.branchPending || s.loadReg)
        {
            if (!Step(c, s))
                break;
            if (!s.branchPending && !s.loadReg)
                break;
        }
        Finish(c, s);
    }
}
