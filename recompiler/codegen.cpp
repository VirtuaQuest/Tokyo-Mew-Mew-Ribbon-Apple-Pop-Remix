// C++ from MIPS. Each function of the game becomes one C++ function with a label per block; branches inside it
// are gotos (checking the clock so hardware gets its turn), calls and returns go back through the dispatcher.
#include "codegen.h"
#include "mips.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

namespace fs = std::filesystem;

namespace recomp
{
    using namespace mips;

    namespace
    {
        std::string Hex(uint32_t v)
        {
            char b[16];
            snprintf(b, sizeof(b), "0x%08X", v);
            return b;
        }
        std::string Label(uint32_t a)
        {
            char b[16];
            snprintf(b, sizeof(b), "L_%08X", a);
            return b;
        }
        std::string FnName(uint32_t a)
        {
            char b[16];
            snprintf(b, sizeof(b), "F_%08X", a);
            return b;
        }

        struct Emitter
        {
            const Image& image;
            const Analysis& a;
            const Function* fn = nullptr;
            std::ostringstream out;
            CodegenStats& stats;

            // A register read through a local instead (the old value during a load delay).
            int overrideReg = -1;
            std::string overrideName;

            Emitter(const Image& img, const Analysis& an, CodegenStats& s) : image(img), a(an), stats(s) {}

            std::string Rd(uint32_t r) const
            {
                if (r == 0)
                    return "0u";
                if (int(r) == overrideReg)
                    return overrideName;
                return "R(" + std::to_string(r) + ")";
            }

            bool Local(uint32_t target) const { return fn->blocks.count(target) != 0; }

            // Continue at a target: a goto when it's in this function, otherwise back to the dispatcher.
            void Continue(uint32_t target, int n, const char* indent)
            {
                if (Local(target))
                    out << indent << "GOTO(" << Hex(target) << ", " << Label(target) << ", " << n << ");\n";
                else
                    out << indent << "EXIT(" << Hex(target) << ", " << n << ");\n";
            }

            void Write(uint32_t r, const std::string& value)
            {
                if (r == 0)
                    out << "    (void)(" << value << ");\n";
                else
                    out << "    R(" << r << ") = " << value << ";\n";
            }

            // One instruction that isn't a branch. Returns false if it ends the block (exception).
            bool Simple(uint32_t pc, uint32_t i, int n)
            {
                uint32_t rs = Rs(i), rt = Rt(i), rd = mips::Rd(i), sa = Sa(i);
                std::string s = Rd(rs), t = Rd(rt);
                std::string imm = std::to_string(Imm(i)) + "u";
                std::string simm = "uint32_t(" + std::to_string(SImm(i)) + ")";
                std::string addr = "(" + s + " + " + simm + ")";
                switch (Op(i))
                {
                case 0x00:
                    switch (Funct(i))
                    {
                    case 0x00: if (i) Write(rd, t + " << " + std::to_string(sa)); return true;
                    case 0x02: Write(rd, t + " >> " + std::to_string(sa)); return true;
                    case 0x03: Write(rd, "uint32_t(int32_t(" + t + ") >> " + std::to_string(sa) + ")"); return true;
                    case 0x04: Write(rd, t + " << (" + s + " & 31)"); return true;
                    case 0x06: Write(rd, t + " >> (" + s + " & 31)"); return true;
                    case 0x07: Write(rd, "uint32_t(int32_t(" + t + ") >> (" + s + " & 31))"); return true;
                    case 0x0C: out << "    c->pc = " << Hex(pc) << ";\n"; out << "    EXCEPTION(8, " << Hex(pc) << ", " << n << ");\n"; return false;
                    case 0x0D: out << "    c->pc = " << Hex(pc) << ";\n"; out << "    EXCEPTION(9, " << Hex(pc) << ", " << n << ");\n"; return false;
                    case 0x10: Write(rd, "c->hi"); return true;
                    case 0x11: out << "    c->hi = " << s << ";\n"; return true;
                    case 0x12: Write(rd, "c->lo"); return true;
                    case 0x13: out << "    c->lo = " << s << ";\n"; return true;
                    case 0x18:
                        out << "    { int64_t p = int64_t(int32_t(" << s << ")) * int32_t(" << t << "); c->lo = uint32_t(p); c->hi = uint32_t(uint64_t(p) >> 32); }\n";
                        return true;
                    case 0x19:
                        out << "    { uint64_t p = uint64_t(" << s << ") * uint64_t(" << t << "); c->lo = uint32_t(p); c->hi = uint32_t(p >> 32); }\n";
                        return true;
                    case 0x1A: out << "    psx::Div(c, " << s << ", " << t << ");\n"; return true;
                    case 0x1B: out << "    psx::Divu(c, " << s << ", " << t << ");\n"; return true;
                    case 0x20:
                    case 0x22:
                    {
                        bool add = Funct(i) == 0x20;
                        out << "    { uint32_t x = " << s << ", y = " << t << ", r = x " << (add ? "+" : "-") << " y; ";
                        if (add)
                            out << "if (((x ^ r) & (y ^ r)) >> 31) ";
                        else
                            out << "if (((x ^ y) & (x ^ r)) >> 31) ";
                        out << "EXCEPTION(12, " << Hex(pc) << ", " << n << "); ";
                        if (rd)
                            out << "R(" << rd << ") = r; ";
                        out << "}\n";
                        return true;
                    }
                    case 0x21: Write(rd, s + " + " + t); return true;
                    case 0x23: Write(rd, s + " - " + t); return true;
                    case 0x24: Write(rd, s + " & " + t); return true;
                    case 0x25: Write(rd, s + " | " + t); return true;
                    case 0x26: Write(rd, s + " ^ " + t); return true;
                    case 0x27: Write(rd, "~(" + s + " | " + t + ")"); return true;
                    case 0x2A: Write(rd, "(int32_t(" + s + ") < int32_t(" + t + ") ? 1u : 0u)"); return true;
                    case 0x2B: Write(rd, "(" + s + " < " + t + " ? 1u : 0u)"); return true;
                    }
                    break;
                case 0x08:
                    out << "    { uint32_t x = " << s << ", y = " << simm << ", r = x + y; if (((x ^ r) & (y ^ r)) >> 31) EXCEPTION(12, " << Hex(pc) << ", " << n << "); ";
                    if (rt)
                        out << "R(" << rt << ") = r; ";
                    out << "}\n";
                    return true;
                case 0x09: Write(rt, s + " + " + simm); return true;
                case 0x0A: Write(rt, "(int32_t(" + s + ") < " + std::to_string(SImm(i)) + " ? 1u : 0u)"); return true;
                case 0x0B: Write(rt, "(" + s + " < " + simm + " ? 1u : 0u)"); return true;
                case 0x0C: Write(rt, s + " & " + imm); return true;
                case 0x0D: Write(rt, s + " | " + imm); return true;
                case 0x0E: Write(rt, s + " ^ " + imm); return true;
                case 0x0F: Write(rt, Hex(Imm(i) << 16) + "u"); return true;
                case 0x10:
                    if (Rs(i) == 0x00) { Write(rt, "psx::Cop0Read(" + std::to_string(rd) + ")"); return true; }
                    if (Rs(i) == 0x04) { out << "    psx::Cop0Write(" << rd << ", " << t << ");\n"; return true; }
                    if (Rs(i) == 0x10) { out << "    psx::Rfe();\n"; return true; }
                    break;
                case 0x12:
                    if (Rs(i) & 0x10) { out << "    psx::gte::Execute(" << Hex(i) << "u);\n"; return true; }
                    if (Rs(i) == 0x00) { Write(rt, "psx::gte::ReadData(" + std::to_string(rd) + ")"); return true; }
                    if (Rs(i) == 0x02) { Write(rt, "psx::gte::ReadControl(" + std::to_string(rd) + ")"); return true; }
                    if (Rs(i) == 0x04) { out << "    psx::gte::WriteData(" << rd << ", " << t << ");\n"; return true; }
                    if (Rs(i) == 0x06) { out << "    psx::gte::WriteControl(" << rd << ", " << t << ");\n"; return true; }
                    break;
                case 0x20: Write(rt, "uint32_t(int32_t(int8_t(psx::Read8" + addr + ")))"); return true;
                case 0x21: Write(rt, "uint32_t(int32_t(int16_t(psx::Read16" + addr + ")))"); return true;
                case 0x22: Write(rt, "psx::Lwl(" + addr + ", " + t + ")"); return true;
                case 0x23: Write(rt, "psx::Read32" + addr); return true;
                case 0x24: Write(rt, "psx::Read8" + addr); return true;
                case 0x25: Write(rt, "psx::Read16" + addr); return true;
                case 0x26: Write(rt, "psx::Lwr(" + addr + ", " + t + ")"); return true;
                case 0x28: out << "    psx::Write8(" << addr << ", " << t << ");\n"; return true;
                case 0x29: out << "    psx::Write16(" << addr << ", " << t << ");\n"; return true;
                case 0x2A: out << "    psx::Swl(" << addr << ", " << t << ");\n"; return true;
                case 0x2B: out << "    psx::Write32(" << addr << ", " << t << ");\n"; return true;
                case 0x2E: out << "    psx::Swr(" << addr << ", " << t << ");\n"; return true;
                case 0x32: out << "    psx::gte::WriteData(" << rt << ", psx::Read32" << addr << ");\n"; return true;
                case 0x3A: out << "    psx::Write32(" << addr << ", psx::gte::ReadData(" << rt << "));\n"; return true;
                }
                out << "    c->pc = " << Hex(pc) << ";\n";
                out << "    EXCEPTION(10, " << Hex(pc) << ", " << n << ");\n";
                return false;
            }

            std::string Condition(uint32_t i)
            {
                std::string s = Rd(Rs(i)), t = Rd(Rt(i));
                switch (Op(i))
                {
                case 0x01: return (Rt(i) & 1) ? "int32_t(" + s + ") >= 0" : "int32_t(" + s + ") < 0";
                case 0x04: return s + " == " + t;
                case 0x05: return s + " != " + t;
                case 0x06: return "int32_t(" + s + ") <= 0";
                case 0x07: return "int32_t(" + s + ") > 0";
                }
                return "false";
            }

            // The delay slot of a branch at pc.
            void Delay(uint32_t pc, int n)
            {
                uint32_t d = pc + 4;
                if (!image.Contains(d))
                    return;
                uint32_t di = image.At(d);
                if (HasDelaySlot(Classify(di)))
                {
                    out << "    // branch in a delay slot at " << Hex(d) << ": run as a plain instruction\n";
                    return;
                }
                Simple(d, di, n);
            }

            // Emits a block from start until it ends; returns the number of instructions.
            void Block(uint32_t start)
            {
                out << Label(start) << ":\n";
                stats.blocks++;
                int n = 0;
                for (uint32_t pc = start;; pc += 4)
                {
                    if (!image.Contains(pc))
                    {
                        out << "    EXIT(" << Hex(pc) << ", " << n << ");\n";
                        return;
                    }
                    if (pc != start && a.blockStarts.count(pc))
                    {
                        Continue(pc, n, "    ");
                        return;
                    }
                    uint32_t i = image.At(pc);
                    Kind kind = Classify(i);
                    n++;
                    stats.instructions++;

                    if (kind == Kind::Invalid)
                    {
                        out << "    c->pc = " << Hex(pc) << ";\n";
                        out << "    EXCEPTION(10, " << Hex(pc) << ", " << n << ");\n";
                        return;
                    }
                    if (kind == Kind::Normal || kind == Kind::Syscall)
                    {
                        bool delayFix = a.loadDelayUses.count(pc) && image.Contains(pc + 4) && !a.blockStarts.count(pc + 4);
                        if (delayFix)
                        {
                            stats.loadDelayFixes++;
                            uint32_t reg = DelayedLoadTarget(i);
                            out << "    { const uint32_t ldOld = R(" << reg << ");\n";
                            if (!Simple(pc, i, n))
                            {
                                out << "    }\n";
                                return;
                            }
                            overrideReg = int(reg);
                            overrideName = "ldOld";
                            // The next instruction sees the old value; then the block goes on normally.
                            pc += 4;
                            uint32_t next = image.At(pc);
                            Kind nextKind = Classify(next);
                            n++;
                            stats.instructions++;
                            if (nextKind == Kind::Normal || nextKind == Kind::Syscall || nextKind == Kind::Invalid)
                            {
                                bool ok = nextKind != Kind::Invalid && Simple(pc, next, n);
                                if (nextKind == Kind::Invalid)
                                {
                                    out << "    c->pc = " << Hex(pc) << ";\n";
                                    out << "    EXCEPTION(10, " << Hex(pc) << ", " << n << ");\n";
                                }
                                overrideReg = -1;
                                out << "    }\n";
                                if (!ok || nextKind == Kind::Syscall)
                                    return;
                                continue;
                            }
                            bool ended = Control(pc, next, nextKind, n + 1);
                            overrideReg = -1;
                            out << "    }\n";
                            if (ended)
                                return;
                            continue;
                        }
                        if (!Simple(pc, i, n))
                            return;
                        if (kind == Kind::Syscall)
                            return;
                        continue;
                    }
                    if (Control(pc, i, kind, n + 1))
                        return;
                }
            }

            // A branch or jump with its delay slot. n counts both. Returns true (they always end the block).
            bool Control(uint32_t pc, uint32_t i, Kind kind, int n)
            {
                stats.instructions++;
                uint32_t next = pc + 8;
                switch (kind)
                {
                case Kind::Branch:
                {
                    uint32_t t = Target(i, pc);
                    out << "    {\n    const bool take = " << Condition(i) << ";\n";
                    int saved = overrideReg;
                    overrideReg = -1;
                    Delay(pc, n);
                    overrideReg = saved;
                    out << "    if (take)\n";
                    Continue(t, n, "        ");
                    Continue(next, n, "    ");
                    out << "    }\n";
                    return true;
                }
                case Kind::Jump:
                {
                    uint32_t t = Target(i, pc);
                    Delay(pc, n);
                    Continue(t, n, "    ");
                    return true;
                }
                case Kind::Call:
                {
                    uint32_t t = Target(i, pc);
                    if (Op(i) == 0x01)
                    {
                        // bltzal / bgezal: link always, call if the condition holds.
                        out << "    {\n    const bool take = " << Condition(i) << ";\n";
                        out << "    R(31) = " << Hex(next) << ";\n";
                        Delay(pc, n);
                        out << "    if (take)\n        EXIT(" << Hex(t) << ", " << n << ");\n";
                        Continue(next, n, "    ");
                        out << "    }\n";
                        return true;
                    }
                    out << "    R(31) = " << Hex(next) << ";\n";
                    Delay(pc, n);
                    out << "    EXIT(" << Hex(t) << ", " << n << ");\n";
                    return true;
                }
                case Kind::JumpReg:
                {
                    out << "    {\n    const uint32_t target = " << Rd(Rs(i)) << ";\n";
                    int saved = overrideReg;
                    overrideReg = -1;
                    Delay(pc, n);
                    overrideReg = saved;
                    auto jt = a.jumpTables.find(pc);
                    if (jt != a.jumpTables.end())
                    {
                        std::set<uint32_t> seen;
                        out << "    switch (target)\n    {\n";
                        for (uint32_t t : jt->second)
                            if (Local(t) && seen.insert(t).second)
                                out << "    case " << Hex(t) << ": GOTO(" << Hex(t) << ", " << Label(t) << ", " << n << ");\n";
                        out << "    default: break;\n    }\n";
                    }
                    out << "    EXIT(target, " << n << ");\n    }\n";
                    return true;
                }
                case Kind::CallReg:
                {
                    out << "    {\n    const uint32_t target = " << Rd(Rs(i)) << ";\n";
                    if (mips::Rd(i))
                        out << "    R(" << mips::Rd(i) << ") = " << Hex(next) << ";\n";
                    int saved = overrideReg;
                    overrideReg = -1;
                    Delay(pc, n);
                    overrideReg = saved;
                    out << "    EXIT(target, " << n << ");\n    }\n";
                    return true;
                }
                default:
                    return true;
                }
            }

            void Function(const recomp::Function& f)
            {
                fn = &f;
                stats.functions++;
                out << "void " << FnName(f.start) << "(psx::CpuState* c)\n{\n";
                out << "    switch (c->pc)\n    {\n";
                for (uint32_t b : f.blocks)
                    if (a.code.count(b))
                        out << "    case " << Hex(b) << ": goto " << Label(b) << ";\n";
                out << "    default: psx::RecompBadEntry(c); return;\n    }\n";
                for (uint32_t b : f.blocks)
                    if (a.code.count(b))
                        Block(b);
                out << "}\n\n";
            }
        };

        bool WriteFile(const fs::path& path, const std::string& text, std::string& error)
        {
            std::ofstream f(path, std::ios::binary | std::ios::trunc);
            if (!f)
            {
                error = "Can't write " + path.string();
                return false;
            }
            f << text;
            return bool(f);
        }
    }

    bool Generate(const Image& image, const Analysis& a, const fs::path& outDir, int fileCount, Progress progress, CodegenStats& stats, std::string& error)
    {
        std::error_code ec;
        fs::create_directories(outDir, ec);
        for (auto& entry : fs::directory_iterator(outDir, ec))
            if (entry.path().extension() == ".cpp" && entry.path().filename().string().rfind("recomp_", 0) == 0)
                fs::remove(entry.path(), ec);

        // Balance the files by size.
        std::vector<size_t> order(a.functions.size());
        for (size_t k = 0; k < order.size(); k++)
            order[k] = k;
        std::vector<std::vector<size_t>> files(size_t(std::max(1, fileCount)));
        std::vector<size_t> load(files.size(), 0);
        std::sort(order.begin(), order.end(), [&](size_t x, size_t y) { return a.functions[x].blocks.size() > a.functions[y].blocks.size(); });
        for (size_t k : order)
        {
            size_t best = size_t(std::min_element(load.begin(), load.end()) - load.begin());
            files[best].push_back(k);
            load[best] += a.functions[k].blocks.size() + 4;
        }

        const char* header = "// Made by psxrecomp from the player's own copy of the game. Not to be shared.\n#include \"core/recomp_api.h\"\n\n";
        for (size_t f = 0; f < files.size(); f++)
        {
            Emitter e(image, a, stats);
            e.out << header;
            for (size_t k : files[f])
                e.Function(a.functions[k]);
            char name[32];
            snprintf(name, sizeof(name), "recomp_%02zu.cpp", f);
            if (!WriteFile(outDir / name, e.out.str(), error))
                return false;
            stats.files++;
            if (progress)
                progress(0.8 + 0.15 * double(f + 1) / files.size(), "Writing the recompiled code");
        }

        // The tables: one entry per block, the image, the ranges of code to check.
        std::map<uint32_t, uint32_t> entryFn; // block -> function start
        for (const recomp::Function& f : a.functions)
            for (uint32_t b : f.blocks)
                if (a.code.count(b) && !entryFn.count(b))
                    entryFn[b] = f.start;
        // A function's own start is entered through its own function.
        for (const recomp::Function& f : a.functions)
            if (a.code.count(f.start))
                entryFn[f.start] = f.start;

        std::ostringstream m;
        m << header << "#include <cstdint>\n\n";
        for (const recomp::Function& f : a.functions)
            m << "void " << FnName(f.start) << "(psx::CpuState* c);\n";
        m << "\nstatic const psx::RecompBlock g_blocks[] = {\n";
        for (auto& [b, f] : entryFn)
            m << "    { " << Hex(b) << ", " << FnName(f) << " },\n";
        m << "};\n\nstatic const uint32_t g_image[] = {\n";
        for (size_t k = 0; k < image.words.size(); k++)
        {
            char w[16];
            snprintf(w, sizeof(w), "0x%08X,", image.words[k]);
            m << w << ((k % 8 == 7) ? "\n" : "");
        }
        m << "\n};\n\n";
        // Code ranges, [start, end) pairs.
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        for (uint32_t pc : a.code)
        {
            if (!ranges.empty() && ranges.back().second == pc)
                ranges.back().second = pc + 4;
            else
                ranges.push_back({ pc, pc + 4 });
        }
        m << "static const uint32_t g_codeRanges[] = {\n";
        for (auto& [s, e] : ranges)
            m << "    " << Hex(s) << ", " << Hex(e) << ",\n";
        m << "};\n\n";
        m << "static const psx::RecompModule g_module = { \"" << image.name << "\", " << Hex(image.base) << ", " << image.words.size() * 4
          << "u, g_image, g_blocks, " << entryFn.size() << "u, g_codeRanges, " << ranges.size() << "u };\n";
        m << "extern \"C\" const psx::RecompModule* const g_recompModules[] = { &g_module };\n";
        m << "extern \"C\" const unsigned g_recompModuleCount = 1;\n";
        if (!WriteFile(outDir / "recomp_module.cpp", m.str(), error))
            return false;
        if (progress)
            progress(1.0, "Recompiled");
        return true;
    }
}
