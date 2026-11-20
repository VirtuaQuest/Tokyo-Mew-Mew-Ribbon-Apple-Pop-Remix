#pragma once
// R3000A instruction decoding for the recompiler.
#include <cstdint>

namespace mips
{
    inline uint32_t Op(uint32_t i) { return i >> 26; }
    inline uint32_t Rs(uint32_t i) { return (i >> 21) & 31; }
    inline uint32_t Rt(uint32_t i) { return (i >> 16) & 31; }
    inline uint32_t Rd(uint32_t i) { return (i >> 11) & 31; }
    inline uint32_t Sa(uint32_t i) { return (i >> 6) & 31; }
    inline uint32_t Funct(uint32_t i) { return i & 63; }
    inline uint32_t Imm(uint32_t i) { return i & 0xFFFF; }
    inline int32_t SImm(uint32_t i) { return int16_t(i & 0xFFFF); }

    enum class Kind
    {
        Normal,
        Branch,      // Conditional, with a delay slot.
        Jump,        // j
        Call,        // jal, bltzal, bgezal (also conditional for the REGIMM ones)
        JumpReg,     // jr
        CallReg,     // jalr
        Syscall,     // syscall, break
        Invalid,
    };

    inline bool IsRegimmLink(uint32_t i) { return Op(i) == 1 && (Rt(i) & 0x1E) == 0x10; }

    inline Kind Classify(uint32_t i)
    {
        switch (Op(i))
        {
        case 0x00:
            switch (Funct(i))
            {
            case 0x00: case 0x02: case 0x03: case 0x04: case 0x06: case 0x07:
            case 0x10: case 0x11: case 0x12: case 0x13: case 0x18: case 0x19: case 0x1A: case 0x1B:
            case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: case 0x2A: case 0x2B:
                return Kind::Normal;
            case 0x08: return Kind::JumpReg;
            case 0x09: return Kind::CallReg;
            case 0x0C: case 0x0D: return Kind::Syscall;
            default: return Kind::Invalid;
            }
        case 0x01:
        {
            uint32_t rt = Rt(i);
            if (rt == 0x00 || rt == 0x01)
                return Kind::Branch;
            if (rt == 0x10 || rt == 0x11)
                return Kind::Call; // bltzal / bgezal: conditional calls.
            // Other REGIMM encodings behave like bltz/bgez on the R3000 (bit 0 picks) without linking.
            return Kind::Branch;
        }
        case 0x02: return Kind::Jump;
        case 0x03: return Kind::Call;
        case 0x04: case 0x05: case 0x06: case 0x07: return Kind::Branch;
        case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F:
            return Kind::Normal;
        case 0x10: // COP0
            switch (Rs(i))
            {
            case 0x00: case 0x04: return Kind::Normal;
            case 0x10: return (Funct(i) == 0x10) ? Kind::Normal : Kind::Invalid;
            default: return Kind::Invalid;
            }
        case 0x12: // COP2
            if (Rs(i) & 0x10)
                return Kind::Normal;
            switch (Rs(i))
            {
            case 0x00: case 0x02: case 0x04: case 0x06: return Kind::Normal;
            default: return Kind::Invalid;
            }
        case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26:
        case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2E:
        case 0x32: case 0x3A:
            return Kind::Normal;
        default:
            return Kind::Invalid;
        }
    }

    inline bool HasDelaySlot(Kind k)
    {
        return k == Kind::Branch || k == Kind::Jump || k == Kind::Call || k == Kind::JumpReg || k == Kind::CallReg;
    }

    // Target of a branch or jump at pc (not register jumps).
    inline uint32_t Target(uint32_t i, uint32_t pc)
    {
        if (Op(i) == 0x02 || Op(i) == 0x03)
            return (pc & 0xF0000000) | ((i & 0x3FFFFFF) << 2);
        return pc + 4 + (uint32_t(SImm(i)) << 2);
    }

    // Register a load writes after its delay (loads, mfc0, mfc2, cfc2), or 0.
    inline uint32_t DelayedLoadTarget(uint32_t i)
    {
        uint32_t op = Op(i);
        if (op >= 0x20 && op <= 0x26)
            return Rt(i);
        if (op == 0x10 && Rs(i) == 0x00)
            return Rt(i);
        if (op == 0x12 && (Rs(i) == 0x00 || Rs(i) == 0x02))
            return Rt(i);
        return 0;
    }

    // Registers an instruction reads, as a bit mask.
    inline uint32_t Reads(uint32_t i)
    {
        uint32_t rs = 1u << Rs(i), rt = 1u << Rt(i);
        switch (Op(i))
        {
        case 0x00:
            switch (Funct(i))
            {
            case 0x00: case 0x02: case 0x03: return rt;
            case 0x08: case 0x09: return rs;
            case 0x10: case 0x12: case 0x0C: case 0x0D: return 0;
            case 0x11: case 0x13: return rs;
            default: return rs | rt;
            }
        case 0x01: return rs;
        case 0x02: case 0x03: case 0x0F: return 0;
        case 0x04: case 0x05: return rs | rt;
        case 0x06: case 0x07: return rs;
        case 0x10: return Rs(i) == 0x04 ? rt : 0;
        case 0x12:
            if (Rs(i) & 0x10)
                return 0;
            return (Rs(i) == 0x04 || Rs(i) == 0x06) ? rt : 0;
        case 0x22: case 0x26: return rs | rt; // lwl/lwr merge with the old value.
        case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2E: return rs | rt;
        default: return rs; // Immediate ALU ops, loads, lwc2, swc2.
        }
    }
}
