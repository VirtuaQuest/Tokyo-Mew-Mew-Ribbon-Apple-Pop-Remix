#pragma once
// Running guest code: the dispatcher that picks recompiled code or the interpreter, exceptions, COP0.
#include "cpu.h"
#include <vector>

namespace psx
{
    using BlockFn = void (*)(CpuState*);

    // What the recompiler generates: modules (the main executable, overlays), each with the image it was made from
    // and an entry point for every block.
    struct RecompBlock
    {
        uint32_t pc;
        BlockFn fn;
    };
    struct RecompModule
    {
        const char* name;
        uint32_t base;   // Guest address of image[0].
        uint32_t size;   // Bytes.
        const uint32_t* image;
        const RecompBlock* blocks;
        uint32_t blockCount;
        const uint32_t* codeRanges; // [start, end) pairs of the instructions the code was made from.
        uint32_t codeRangeCount;
    };

    void ExecInit();
    // Points the table at a native function for an address (HLE vectors, hooks).
    void ExecSetNative(uint32_t address, BlockFn fn);
    // Runs until StopRequested; nested calls run until the guest returns to the magic address.
    void ExecRun();
    // Calls a guest function from native code and returns its v0. Registers are put back as they were, apart from v0.
    uint32_t CallGuest(uint32_t address, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0);
    void ExecRequestStop();
    // Runs fn once from the dispatcher's own loop, between blocks and outside any guest call (save states).
    void ExecAtSafePoint(void (*fn)());
    bool ExecStopRequested();

    // The interpreter runs from g_cpu.pc until it reaches recompiled code or an event is due. With
    // g_interpretOnly set, recompiled code is never used.
    void Interpret(CpuState* c);
    extern bool g_interpretOnly;
    extern std::vector<uint32_t> g_breakpoints; // Addresses the interpreter reports registers at (debugging).
    extern uint32_t g_watchLo, g_watchHi;
    // Interprets exactly one instruction (with its delay slot if it's a branch). For tests.
    void InterpretOne(CpuState* c);

    void RaiseException(uint32_t code, uint32_t pc, bool branchDelay);
    uint32_t Cop0Read(int reg);
    void Cop0Write(int reg, uint32_t value);
    void Rfe();

    // Called by recompiled code on a load of a word it reads in the next instruction (the R3000's load delay).
    // Statistics, for the recompiler's feedback file.
    void NoteInterpreted(uint32_t pc);
    void WriteMissLog(const char* path);

    extern uint64_t g_statBlocks, g_statInterpreted;
}
