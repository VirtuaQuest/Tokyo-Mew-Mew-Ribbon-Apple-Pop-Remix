// Code discovery by recursive descent: from the entry point and every call target, through branches, jump tables
// and the return points of calls; then code pointers found in data, kept only when they look like function starts.
#include "analysis.h"
#include "mips.h"
#include <algorithm>
#include <cstdio>
#include <deque>

namespace recomp
{
    using namespace mips;

    namespace
    {
        struct Explorer
        {
            const Image& image;
            Analysis& a;
            std::deque<uint32_t> pendingFunctions;

            explicit Explorer(const Image& img, Analysis& an) : image(img), a(an) {}

            void AddFunction(uint32_t f)
            {
                if (!image.Contains(f))
                    return;
                if (a.functionStarts.insert(f).second)
                {
                    a.blockStarts.insert(f);
                    pendingFunctions.push_back(f);
                }
            }

            // The instruction defining register r before address 'before', looking back at most 'limit' words.
            bool FindDef(uint32_t before, uint32_t r, uint32_t& at, uint32_t& instr, int limit = 16)
            {
                for (int k = 1; k <= limit; k++)
                {
                    uint32_t pc = before - uint32_t(k) * 4;
                    if (!image.Contains(pc))
                        return false;
                    uint32_t i = image.At(pc);
                    Kind kind = Classify(i);
                    if (kind == Kind::Invalid)
                        return false;
                    uint32_t writes = 0;
                    uint32_t op = Op(i);
                    if (op == 0x00 && kind == Kind::Normal && Funct(i) != 0x18 && Funct(i) != 0x19 && Funct(i) != 0x1A && Funct(i) != 0x1B &&
                        Funct(i) != 0x11 && Funct(i) != 0x13)
                        writes = Rd(i);
                    else if ((op >= 0x08 && op <= 0x0F) || (op >= 0x20 && op <= 0x26))
                        writes = Rt(i);
                    if (writes == r && r != 0)
                    {
                        at = pc;
                        instr = i;
                        return true;
                    }
                }
                return false;
            }

            // The value of a register built from constants before an address: lui, lui + addiu, lui + ori.
            bool Constant(uint32_t before, uint32_t reg, uint32_t& value)
            {
                uint32_t pc, i;
                if (!FindDef(before, reg, pc, i, 24))
                    return false;
                if (Op(i) == 0x0F)
                {
                    value = Imm(i) << 16;
                    return true;
                }
                if ((Op(i) == 0x09 || Op(i) == 0x0D) && Rs(i) != 0)
                {
                    uint32_t base;
                    if (!Constant(pc, Rs(i), base))
                        return false;
                    value = Op(i) == 0x09 ? base + uint32_t(SImm(i)) : (base | Imm(i));
                    return true;
                }
                return false;
            }

            // A switch's jump table: a constant base plus a scaled index feeding a lw and the jr, bounded by an sltiu.
            void FindJumpTable(uint32_t jrPc, uint32_t jr)
            {
                uint32_t target = Rs(jr);
                uint32_t lwPc, lw;
                if (!FindDef(jrPc, target, lwPc, lw) || Op(lw) != 0x23)
                    return;
                uint32_t base = Rs(lw);
                int32_t lo = SImm(lw);
                uint32_t addPc, add;
                if (!FindDef(lwPc, base, addPc, add))
                    return;
                uint32_t tableHi = 0;
                bool found = false;
                if (Op(add) == 0x00 && Funct(add) == 0x21)
                {
                    for (uint32_t reg : { Rs(add), Rt(add) })
                        if (Constant(addPc, reg, tableHi))
                        {
                            found = true;
                            break;
                        }
                }
                else if (Op(add) == 0x0F)
                {
                    // lw from (lui) directly with an index already folded in: not a table.
                    return;
                }
                if (!found)
                    return;
                uint32_t table = tableHi + uint32_t(lo);
                // The bound, from an sltiu in the few instructions before.
                uint32_t count = 0;
                for (int k = 1; k <= 24 && !count; k++)
                {
                    uint32_t pc = lwPc - uint32_t(k) * 4;
                    if (!image.Contains(pc))
                        break;
                    uint32_t i = image.At(pc);
                    if (Op(i) == 0x0B && Imm(i) > 0 && Imm(i) <= 1024)
                        count = Imm(i);
                }
                std::vector<uint32_t> targets;
                uint32_t limit = count ? count : 512;
                for (uint32_t n = 0; n < limit; n++)
                {
                    uint32_t entryAddr = table + n * 4;
                    if (!image.Contains(entryAddr))
                        break;
                    uint32_t t = image.At(entryAddr);
                    if (!image.Contains(t) || Classify(image.At(t)) == Kind::Invalid)
                    {
                        if (count)
                            continue;
                        break;
                    }
                    targets.push_back(t);
                }
                if (!targets.empty())
                    a.jumpTables[jrPc] = targets;
            }

            void ExploreFunction(uint32_t start)
            {
                Function fn;
                fn.start = start;
                std::deque<uint32_t> stack = { start };
                while (!stack.empty())
                {
                    uint32_t b = stack.back();
                    stack.pop_back();
                    if (!image.Contains(b) || !fn.blocks.insert(b).second)
                        continue;
                    a.blockStarts.insert(b);
                    for (uint32_t pc = b;; pc += 4)
                    {
                        if (!image.Contains(pc))
                            break;
                        if (pc != b && a.blockStarts.count(pc))
                        {
                            stack.push_back(pc); // Falls into another block.
                            break;
                        }
                        uint32_t i = image.At(pc);
                        Kind kind = Classify(i);
                        if (kind == Kind::Invalid)
                            break; // Data, or code the CPU would trap on: the code generator raises the exception.
                        a.code.insert(pc);
                        if (kind == Kind::Syscall)
                        {
                            // The exception handler comes back after it.
                            a.blockStarts.insert(pc + 4);
                            stack.push_back(pc + 4);
                            break;
                        }
                        if (!HasDelaySlot(kind))
                            continue;
                        if (image.Contains(pc + 4) && Classify(image.At(pc + 4)) != Kind::Invalid)
                            a.code.insert(pc + 4);
                        uint32_t next = pc + 8;
                        switch (kind)
                        {
                        case Kind::Branch:
                        {
                            uint32_t t = Target(i, pc);
                            a.blockStarts.insert(t);
                            a.blockStarts.insert(next);
                            stack.push_back(t);
                            stack.push_back(next);
                            break;
                        }
                        case Kind::Jump:
                        {
                            uint32_t t = Target(i, pc);
                            a.blockStarts.insert(t);
                            if (!a.functionStarts.count(t))
                                stack.push_back(t); // Inside the function; a jump to another function's start is a tail call.
                            break;
                        }
                        case Kind::Call:
                        {
                            uint32_t t = Target(i, pc);
                            AddFunction(t);
                            a.blockStarts.insert(next);
                            stack.push_back(next); // Where the call returns to.
                            break;
                        }
                        case Kind::JumpReg:
                            if (Rs(i) != 31)
                            {
                                FindJumpTable(pc, i);
                                auto it = a.jumpTables.find(pc);
                                if (it != a.jumpTables.end())
                                    for (uint32_t t : it->second)
                                    {
                                        a.blockStarts.insert(t);
                                        stack.push_back(t);
                                    }
                            }
                            break;
                        case Kind::CallReg:
                            a.blockStarts.insert(next);
                            stack.push_back(next);
                            break;
                        default:
                            break;
                        }
                        break;
                    }
                }
                a.functions.push_back(std::move(fn));
            }

            void Run(Progress progress, double from, double to)
            {
                size_t done = 0;
                while (!pendingFunctions.empty())
                {
                    uint32_t f = pendingFunctions.front();
                    pendingFunctions.pop_front();
                    ExploreFunction(f);
                    if (progress && (++done % 200) == 0)
                    {
                        double frac = from + (to - from) * std::min(1.0, double(done) / (done + pendingFunctions.size() + 1));
                        progress(frac, "Finding the game's code");
                    }
                }
            }

            // A code pointer in data is believed when it lands on a function boundary and decodes as code up to a
            // return.
            bool PlausibleFunction(uint32_t t)
            {
                if (!image.Contains(t))
                    return false;
                uint32_t first = image.At(t);
                bool prologue = (first >> 16) == 0x27BD && (first & 0x8000);
                // Right after a return (its delay slot), possibly padded with nops.
                bool afterReturn = false;
                for (uint32_t j = t - 8; j + 40 >= t && image.Contains(j); j -= 4)
                {
                    if (image.At(j) == 0x03E00008)
                    {
                        afterReturn = true;
                        break;
                    }
                    if (image.At(j + 4) != 0)
                        break;
                }
                if (!prologue && !afterReturn)
                    return false;
                for (uint32_t pc = t; pc < t + 4 * 2048; pc += 4)
                {
                    if (!image.Contains(pc))
                        return false;
                    uint32_t i = image.At(pc);
                    Kind kind = Classify(i);
                    if (kind == Kind::Invalid)
                        return false;
                    if (kind == Kind::JumpReg && Rs(i) == 31)
                        return true;
                    if (kind == Kind::Jump)
                        return true;
                }
                return false;
            }
        };
    }

    Analysis Analyze(const Image& image, const std::set<uint32_t>& extraEntries, Progress progress)
    {
        Analysis a;
        Explorer ex(image, a);
        ex.AddFunction(image.entry);
        ex.Run(progress, 0.0, 0.3);
        // Entries the runtime saw run in the interpreter: labels in known code, or new functions.
        for (uint32_t e : extraEntries)
        {
            if (a.code.count(e))
                a.blockStarts.insert(e);
            else
                ex.AddFunction(e);
        }
        ex.Run(progress, 0.3, 0.5);

        // Code pointers in data (function tables, callbacks), then whatever they lead to.
        uint32_t codeLo = a.code.empty() ? image.base : *a.code.begin();
        uint32_t codeHi = a.code.empty() ? image.End() : *a.code.rbegin() + 4;
        for (int pass = 0; pass < 6; pass++)
        {
            size_t before = a.functionStarts.size();
            for (size_t n = 0; n < image.words.size(); n++)
            {
                uint32_t v = image.words[n];
                if (v < codeLo || v >= codeHi + 0x1000 || (v & 3) || !image.Contains(v))
                    continue;
                if (a.functionStarts.count(v) || a.blockStarts.count(v))
                    continue;
                if (a.code.count(v))
                {
                    // Points inside code already found (a label in a state machine): it becomes a way in there.
                    if (ex.PlausibleFunction(v))
                        a.blockStarts.insert(v);
                    continue;
                }
                if (ex.PlausibleFunction(v))
                    ex.AddFunction(v);
                else
                    a.rejectedPointers++;
            }
            // Addresses built in code (lui + addiu/ori), how callbacks are usually handed over.
            std::vector<uint32_t> codeList(a.code.begin(), a.code.end());
            for (uint32_t pc : codeList)
            {
                uint32_t i = image.At(pc);
                if (Op(i) != 0x0F)
                    continue;
                uint32_t reg = Rt(i), hi = Imm(i) << 16;
                for (int k = 1; k <= 8; k++)
                {
                    uint32_t q = pc + uint32_t(k) * 4;
                    if (!a.code.count(q))
                        break;
                    uint32_t j = image.At(q);
                    if ((Op(j) == 0x09 || Op(j) == 0x0D) && Rs(j) == reg)
                    {
                        uint32_t v = Op(j) == 0x09 ? hi + uint32_t(SImm(j)) : (hi | Imm(j));
                        if (image.Contains(v) && !a.functionStarts.count(v) && !a.blockStarts.count(v))
                        {
                            if (a.code.count(v))
                                a.blockStarts.insert(v);
                            else if (ex.PlausibleFunction(v))
                                ex.AddFunction(v);
                        }
                        break;
                    }
                    // Stop once the register is written by something else.
                    uint32_t op = Op(j);
                    bool writesReg = (op >= 0x08 && op <= 0x0F && Rt(j) == reg) || (op >= 0x20 && op <= 0x26 && Rt(j) == reg) ||
                                     (op == 0x00 && mips::Rd(j) == reg);
                    if (writesReg || HasDelaySlot(Classify(j)))
                        break;
                }
            }
            ex.Run(progress, 0.5 + pass * 0.05, 0.55 + pass * 0.05);
            if (a.functionStarts.size() == before)
                break;
        }

        // Labels made inside code after it was explored: each function that runs into one by falling through gets it,
        // so it stays a goto there.
        for (Function& fn : a.functions)
        {
            std::deque<uint32_t> work(fn.blocks.begin(), fn.blocks.end());
            while (!work.empty())
            {
                uint32_t b = work.front();
                work.pop_front();
                for (uint32_t pc = b;; pc += 4)
                {
                    if (!image.Contains(pc) || !a.code.count(pc))
                        break;
                    if (pc != b && a.blockStarts.count(pc))
                    {
                        if (fn.blocks.insert(pc).second)
                            work.push_back(pc);
                        break;
                    }
                    Kind kind = Classify(image.At(pc));
                    if (kind == Kind::Syscall)
                    {
                        if (a.code.count(pc + 4) && fn.blocks.insert(pc + 4).second)
                            work.push_back(pc + 4);
                        break;
                    }
                    if (HasDelaySlot(kind))
                        break;
                }
            }
        }

        // Loads whose next instruction reads the register being loaded: on the R3000 it still sees the old value.
        for (uint32_t pc : a.code)
        {
            uint32_t i = image.At(pc);
            uint32_t t = DelayedLoadTarget(i);
            if (!t || !a.code.count(pc + 4))
                continue;
            uint32_t next = image.At(pc + 4);
            if (!(Reads(next) & (1u << t)))
                continue;
            bool mergePair = (Op(i) == 0x22 || Op(i) == 0x26) && (Op(next) == 0x22 || Op(next) == 0x26) && Rt(next) == t;
            if (!mergePair)
                a.loadDelayUses.insert(pc);
        }
        if (progress)
            progress(0.8, "Found the code");
        return a;
    }
}
