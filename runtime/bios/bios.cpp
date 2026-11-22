// HLE BIOS. The kernel's data lives in the low 64 KB of RAM where the real one keeps it (tables at 0x100, TCBs,
// event blocks), so code that peeks at it finds it; the functions themselves are native.
#include "../core/state.h"
#include "bios.h"
#include "memcard.h"
#include "../core/exec.h"
#include "../core/mem.h"
#include "../core/sched.h"
#include "../hw/hw.h"
#include "../hw/input.h"
#include "../../common/disc.h"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace psx::bios
{
    bool g_logCalls;

    namespace
    {
        constexpr uint32_t K_VARS = 0x80000100;
        constexpr uint32_t K_EXCB = 0x80001000;  // 4 interrupt chains (8 bytes each).
        constexpr uint32_t K_PCB = 0x80001020;
        constexpr uint32_t K_TCB = 0x80001100;   // 4 TCBs of 0xC0 bytes.
        constexpr int TCB_COUNT = 4;
        constexpr uint32_t TCB_SIZE = 0xC0;
        constexpr uint32_t K_EVCB = 0x80001400;  // Event control blocks of 0x1C bytes.
        constexpr int EVCB_COUNT = 32;
        constexpr uint32_t EVCB_SIZE = 0x1C;
        constexpr uint32_t K_ATABLE = 0x80000200, K_BTABLE = 0x80000874, K_CTABLE = 0x80000674;
        constexpr uint32_t K_DCB = 0x80001600;          // Device control blocks.
        constexpr uint32_t K_DCB_STRINGS = 0x80001800;

        // Event status and modes.
        constexpr uint32_t EV_FREE = 0, EV_DISABLED = 0x1000, EV_ENABLED = 0x2000, EV_READY = 0x4000;
        constexpr uint32_t EVMODE_CALLBACK = 0x1000, EVMODE_READY = 0x2000;
        constexpr uint32_t CLASS_HWCARD = 0xF0000011, CLASS_SWCARD = 0xF4000001;
        constexpr uint32_t SPEC_IOE = 0x0004, SPEC_ERROR = 0x8000, SPEC_TIMEOUT = 0x0100, SPEC_NEW = 0x2000;

        uint32_t g_customExit;
        bool g_clearPad = true;
        bool g_clearRCnt[4] = { true, true, true, true };
        uint32_t g_padBuf[2], g_padSize[2];
        bool g_padStarted;
        uint32_t g_padOutdated; // B(15h)'s destination.
        uint32_t g_randSeed = 0x24040001;
        uint32_t g_heapStart, g_heapSize;

        struct CardEvent
        {
            uint32_t cls, spec;
            int64_t when;
        };
        std::deque<CardEvent> g_cardEvents;

        struct OpenFile
        {
            bool used = false;
            int port = 0;
            int firstBlock = 0;
            uint32_t pos = 0;
            uint32_t size = 0;
            uint32_t mode = 0;
        };
        OpenFile g_files[16];
        // firstfile/nextfile state.
        std::vector<memcard::Card::DirEntry> g_listing;
        size_t g_listingNext;
        int g_listingPort;
        std::string g_listingPattern;

        inline uint32_t R32(uint32_t a) { return Read32(a); }
        inline void W32(uint32_t a, uint32_t v)
        {
            uint8_t* p = RamPtr(a);
            if (p)
                memcpy(p, &v, 4);
        }

        std::string ReadString(uint32_t a, size_t max = 256)
        {
            std::string s;
            for (size_t i = 0; i < max; i++)
            {
                char ch = char(Read8(a + uint32_t(i)));
                if (!ch)
                    break;
                s += ch;
            }
            return s;
        }

        void Log(const char* fmt, ...)
        {
            if (!g_logCalls)
                return;
            va_list args;
            va_start(args, fmt);
            fprintf(stderr, "[bios] ");
            vfprintf(stderr, fmt, args);
            fprintf(stderr, "\n");
            va_end(args);
        }

        // ---- Context ----

        uint32_t CurrentTcb() { return R32(K_PCB); }

        void SaveContext()
        {
            uint32_t tcb = CurrentTcb();
            CpuState* c = &g_cpu;
            for (int i = 0; i < 32; i++)
                W32(tcb + 8 + i * 4, c->r[i]);
            W32(tcb + 0x88, c->cop0[COP0_EPC]);
            W32(tcb + 0x8C, c->hi);
            W32(tcb + 0x90, c->lo);
            W32(tcb + 0x94, c->cop0[COP0_SR]);
            W32(tcb + 0x98, c->cop0[COP0_CAUSE]);
        }

        void RestoreContext()
        {
            uint32_t tcb = CurrentTcb();
            CpuState* c = &g_cpu;
            for (int i = 1; i < 32; i++)
                c->r[i] = R32(tcb + 8 + i * 4);
            c->r[0] = 0;
            c->hi = R32(tcb + 0x8C);
            c->lo = R32(tcb + 0x90);
            c->cop0[COP0_SR] = R32(tcb + 0x94);
            c->pc = R32(tcb + 0x88);
            Rfe();
        }

        // ---- Events ----

        uint32_t EvAddr(uint32_t handle) { return K_EVCB + (handle & 0xFFFF) * EVCB_SIZE; }
        bool ValidHandle(uint32_t h) { return (h & 0xFFFF0000) == 0xF1000000 && (h & 0xFFFF) < EVCB_COUNT; }

        void DeliverEvent(uint32_t cls, uint32_t spec)
        {
            for (int i = 0; i < EVCB_COUNT; i++)
            {
                uint32_t e = K_EVCB + uint32_t(i) * EVCB_SIZE;
                if (R32(e + 4) != EV_ENABLED || R32(e) != cls || R32(e + 8) != spec)
                    continue;
                uint32_t mode = R32(e + 0xC), func = R32(e + 0x10);
                if (mode == EVMODE_READY)
                    W32(e + 4, EV_READY);
                else if (mode == EVMODE_CALLBACK && func)
                    CallGuest(func);
            }
        }

        void QueueCardEvent(uint32_t cls, uint32_t spec)
        {
            // Card operations take a few milliseconds on the console; the libraries wait on the event.
            g_cardEvents.push_back({ cls, spec, g_cpu.cycle + 40000 });
        }

        void DeliverCardEvents()
        {
            while (!g_cardEvents.empty() && g_cardEvents.front().when <= g_cpu.cycle)
            {
                CardEvent e = g_cardEvents.front();
                g_cardEvents.pop_front();
                DeliverEvent(e.cls, e.spec);
            }
        }

        // ---- Interrupts ----

        void PollPads()
        {
            for (int port = 0; port < 2; port++)
            {
                if (!g_padStarted || !g_padBuf[port] || g_padSize[port] < 2)
                    continue;
                uint8_t reply[8];
                int n = input::PollReply(port, reply);
                uint8_t* buf = RamPtr(g_padBuf[port]);
                if (!buf)
                    continue;
                if (!input::g_pads[port].connected)
                {
                    buf[0] = 0xFF;
                    continue;
                }
                buf[0] = 0x00;
                // reply: id, 0x5A, data...; the buffer gets id then data.
                buf[1] = reply[0];
                for (int i = 2; i < n && uint32_t(i) < g_padSize[port]; i++)
                    buf[i] = reply[i];
            }
            if (g_padOutdated)
            {
                uint32_t v = 0;
                for (int port = 0; port < 2; port++)
                {
                    uint8_t reply[8];
                    input::PollReply(port, reply);
                    uint32_t word = uint32_t(reply[2]) << 8 | reply[3];
                    if (!input::g_pads[port].connected)
                        word = 0xFFFF;
                    v |= word << (16 * port);
                }
                W32(g_padOutdated, v);
            }
        }

        void HandleInterrupt()
        {
            uint32_t pending = g_iStat & g_iMask;

            // The BIOS's own handlers: pads and the vblank counter at vblank, the root counters.
            if (pending & 1)
            {
                PollPads();
                DeliverEvent(0xF2000003, 0x0002);
                if (g_clearPad && g_clearRCnt[3])
                    g_iStat &= ~1u;
            }
            for (int t = 0; t < 3; t++)
                if (pending & (1u << (4 + t)))
                {
                    DeliverEvent(0xF2000000 + uint32_t(t), 0x0002);
                    if (g_clearRCnt[t])
                        g_iStat &= ~(1u << (4 + t));
                }
            DeliverCardEvents();

            // The chains installed with SysEnqIntRP, by priority.
            for (int prio = 0; prio < 4; prio++)
            {
                uint32_t entry = R32(K_EXCB + uint32_t(prio) * 8);
                for (int guard = 0; entry && guard < 32; guard++)
                {
                    uint32_t next = R32(entry);
                    uint32_t handler = R32(entry + 4), verifier = R32(entry + 8);
                    if (verifier)
                    {
                        uint32_t r = CallGuest(verifier);
                        if (r && handler)
                            CallGuest(handler, r);
                    }
                    entry = next;
                }
            }
            IrqUpdate();
        }

        void ReturnFromException()
        {
            RestoreContext();
        }

        void ExceptionHandler(CpuState* c)
        {
            SaveContext();
            uint32_t code = (c->cop0[COP0_CAUSE] >> 2) & 0x1F;
            uint32_t tcb = CurrentTcb();
            static int logged;
            if (g_logCalls && logged < 40)
            {
                logged++;
                Log("exception %u at %08X, istat %03X imask %03X, custom exit %08X -> %08X", code, c->cop0[COP0_EPC], g_iStat, g_iMask, g_customExit,
                    g_customExit ? R32(g_customExit) : 0);
            }
            if (code == EXC_INT)
            {
                HandleInterrupt();
                if (g_customExit)
                {
                    // Like LongJmp to the hook's buffer, returning 1.
                    uint32_t b = g_customExit;
                    c->pc = R32(b);
                    c->r[RA] = R32(b);
                    c->r[SP] = R32(b + 4);
                    c->r[FP] = R32(b + 8);
                    for (int i = 0; i < 8; i++)
                        c->r[S0 + i] = R32(b + 0xC + uint32_t(i) * 4);
                    c->r[GP] = R32(b + 0x2C);
                    c->r[V0] = 1;
                    return;
                }
                ReturnFromException();
                return;
            }
            if (code == EXC_SYSCALL)
            {
                uint32_t a0 = c->r[A0];
                uint32_t sr = R32(tcb + 0x94);
                switch (a0)
                {
                case 1: // EnterCriticalSection
                    W32(tcb + 8 + V0 * 4, (sr & 0x404) == 0x404 ? 1 : 0);
                    W32(tcb + 0x94, sr & ~0x404u);
                    break;
                case 2: // ExitCriticalSection
                    W32(tcb + 0x94, sr | 0x404);
                    break;
                default:
                    break;
                }
                W32(tcb + 0x88, R32(tcb + 0x88) + 4);
                ReturnFromException();
                return;
            }
            fprintf(stderr, "[bios] exception %u at %08X (bad address %08X), skipped\n", code, c->cop0[COP0_EPC], c->cop0[COP0_BADVADDR]);
            W32(tcb + 0x88, R32(tcb + 0x88) + 4);
            ReturnFromException();
        }

        // ---- Memory cards: files ----

        bool ParseCardPath(const std::string& path, int& port, std::string& name)
        {
            if (path.size() < 5 || (path.compare(0, 2, "bu") != 0 && path.compare(0, 2, "BU") != 0))
                return false;
            port = (path[2] == '1') ? 1 : 0;
            size_t colon = path.find(':');
            if (colon == std::string::npos)
                return false;
            name = path.substr(colon + 1);
            return true;
        }

        bool Match(const std::string& pattern, const std::string& name)
        {
            size_t p = 0, n = 0;
            while (p < pattern.size())
            {
                if (pattern[p] == '*')
                    return true;
                if (n >= name.size())
                    return false;
                if (pattern[p] != '?' && pattern[p] != name[n])
                    return false;
                p++;
                n++;
            }
            return n == name.size();
        }

        uint32_t FileOpen(const std::string& path, uint32_t mode)
        {
            int port;
            std::string name;
            if (!ParseCardPath(path, port, name))
            {
                Log("open %s: only memory card files are supported", path.c_str());
                return 0xFFFFFFFF;
            }
            memcard::Card& card = memcard::g_cards[port];
            if (!card.present)
                return 0xFFFFFFFF;
            int block = card.Find(name);
            if (mode & 0x200)
            {
                if (block >= 0)
                    return 0xFFFFFFFF;
                block = card.Create(name, int(mode >> 16));
                if (block < 0)
                    return 0xFFFFFFFF;
                card.Save();
            }
            else if (block < 0)
                return 0xFFFFFFFF;
            for (int fd = 2; fd < 16; fd++)
                if (!g_files[fd].used)
                {
                    OpenFile& f = g_files[fd];
                    f = OpenFile{};
                    f.used = true;
                    f.port = port;
                    f.firstBlock = block;
                    f.mode = mode;
                    for (auto& e : card.List())
                        if (e.firstBlock == block)
                            f.size = e.size;
                    Log("open %s (mode %X) = %d", path.c_str(), mode, fd);
                    return uint32_t(fd);
                }
            return 0xFFFFFFFF;
        }

        uint32_t FileIo(uint32_t fd, uint32_t addr, uint32_t length, bool write)
        {
            if (fd >= 16 || !g_files[fd].used)
                return 0xFFFFFFFF;
            OpenFile& f = g_files[fd];
            memcard::Card& card = memcard::g_cards[f.port];
            uint32_t done = 0;
            // A transfer that starts in the file and runs past its end goes on from the file's start (reads) or is
            // dropped (writes). The game saves and checks its 8192 byte file with 8320 byte transfers, then compares
            // the 8320 bytes: the check passes only if the extra frame read is the file's first frame again, and
            // stopping at the end made every save report "Saving the data failed" although it was written.
            const bool overrun = f.pos < f.size;
            while (done < length && (f.pos < f.size || overrun))
            {
                const bool past = f.pos >= f.size;
                int64_t o = card.Offset(f.firstBlock, past ? f.pos % std::max<uint32_t>(f.size, 1) : f.pos);
                if (o < 0)
                    break;
                uint8_t* p = RamPtr(addr + done);
                if (!p)
                    break;
                if (write)
                {
                    if (!past)
                    {
                        card.data[size_t(o)] = *p;
                        card.dirty = true;
                    }
                }
                else
                {
                    *p = card.data[size_t(o)];
                    MarkWrite((addr + done) & RAM_MASK);
                }
                done++;
                f.pos++;
            }
            if (write && card.dirty)
                card.Save();
            Log("%s fd %u %u bytes at %08X: %u", write ? "write" : "read", fd, length, addr, done);
            if (f.mode & 0x8000)
            {
                // Asynchronous: the call only starts the transfer and returns 0 ("accepted"); the result comes with
                // the event. The game's card library repeats read()/write() until it returns 0, so returning the byte
                // count made it carry on through the rest of the file: a 256 byte read got the file's last 256 bytes
                // (blank, so "damaged"), and a 256 byte write copied the slot over every slot after it.
                QueueCardEvent(CLASS_SWCARD, done ? SPEC_IOE : SPEC_ERROR);
                return 0;
            }
            return done;
        }

        void FillDirEntry(uint32_t dst, const memcard::Card::DirEntry& e)
        {
            uint8_t* p = RamPtr(dst);
            if (!p)
                return;
            memset(p, 0, 0x28);
            memcpy(p, e.name.c_str(), std::min<size_t>(e.name.size(), 19));
            uint32_t attr = 0x50, size = e.size, head = uint32_t(e.firstBlock);
            memcpy(p + 0x14, &attr, 4);
            memcpy(p + 0x18, &size, 4);
            memcpy(p + 0x20, &head, 4);
        }

        uint32_t NextFile(uint32_t dirent)
        {
            while (g_listingNext < g_listing.size())
            {
                const auto& e = g_listing[g_listingNext++];
                if (Match(g_listingPattern, e.name))
                {
                    FillDirEntry(dirent, e);
                    return dirent;
                }
            }
            return 0;
        }

        // ---- printf ----

        std::string Format(uint32_t fmtAddr, uint32_t firstArgReg)
        {
            std::string fmt = ReadString(fmtAddr, 1024), out;
            int arg = int(firstArgReg);
            uint32_t stackArgs = g_cpu.r[SP] + 0x10 + (firstArgReg - A0) * 4;
            auto next = [&]() -> uint32_t {
                if (arg <= A3)
                    return g_cpu.r[arg++];
                uint32_t v = R32(stackArgs);
                stackArgs += 4;
                arg++;
                return v;
            };
            for (size_t i = 0; i < fmt.size(); i++)
            {
                if (fmt[i] != '%')
                {
                    out += fmt[i];
                    continue;
                }
                std::string spec = "%";
                i++;
                while (i < fmt.size() && strchr("-+ #0123456789.l", fmt[i]))
                    spec += fmt[i++];
                if (i >= fmt.size())
                    break;
                char conv = fmt[i];
                char buf[512];
                spec.erase(std::remove(spec.begin(), spec.end(), 'l'), spec.end());
                switch (conv)
                {
                case 'd': case 'i': snprintf(buf, sizeof(buf), (spec + "d").c_str(), int32_t(next())); out += buf; break;
                case 'u': snprintf(buf, sizeof(buf), (spec + "u").c_str(), next()); out += buf; break;
                case 'x': case 'X': case 'o': case 'c':
                    snprintf(buf, sizeof(buf), (spec + conv).c_str(), next());
                    out += buf;
                    break;
                case 'p': snprintf(buf, sizeof(buf), "%08X", next()); out += buf; break;
                case 's': out += ReadString(next()); break;
                case '%': out += '%'; break;
                default: out += spec + conv; break;
                }
            }
            return out;
        }

        // ---- The function tables ----

        void Return(CpuState* c, uint32_t v)
        {
            c->r[V0] = v;
            c->pc = c->r[RA];
            c->cycle += 20;
        }

        void FunctionA(CpuState* c)
        {
            uint32_t fn = c->r[T1] & 0xFF;
            uint32_t a0 = c->r[A0], a1 = c->r[A1], a2 = c->r[A2];
            Log("A(%02X) %08X %08X %08X from %08X", fn, a0, a1, a2, c->r[RA]);
            switch (fn)
            {
            case 0x00: Return(c, FileOpen(ReadString(a0), a1)); return;
            case 0x02: Return(c, FileIo(a0, a1, a2, false)); return;
            case 0x03: Return(c, FileIo(a0, a1, a2, true)); return;
            case 0x04: if (a0 < 16) g_files[a0].used = false; Return(c, a0); return;
            case 0x13: // SetJmp
            {
                W32(a0, c->r[RA]);
                W32(a0 + 4, c->r[SP]);
                W32(a0 + 8, c->r[FP]);
                for (int i = 0; i < 8; i++)
                    W32(a0 + 0xC + uint32_t(i) * 4, c->r[S0 + i]);
                W32(a0 + 0x2C, c->r[GP]);
                Return(c, 0);
                return;
            }
            case 0x14: // LongJmp
            {
                c->r[RA] = R32(a0);
                c->r[SP] = R32(a0 + 4);
                c->r[FP] = R32(a0 + 8);
                for (int i = 0; i < 8; i++)
                    c->r[S0 + i] = R32(a0 + 0xC + uint32_t(i) * 4);
                c->r[GP] = R32(a0 + 0x2C);
                Return(c, a1);
                return;
            }
            case 0x15: // strcat
            {
                std::string s = ReadString(a0, 4096) + ReadString(a1, 4096);
                for (size_t i = 0; i <= s.size(); i++)
                    Write8(a0 + uint32_t(i), i < s.size() ? uint8_t(s[i]) : 0);
                Return(c, a0);
                return;
            }
            case 0x17: // strcmp
            case 0x18: // strncmp
            {
                uint32_t n = fn == 0x18 ? a2 : 0xFFFFFFFF;
                int r = 0;
                for (uint32_t i = 0; i < n; i++)
                {
                    uint8_t x = uint8_t(Read8(a0 + i)), y = uint8_t(Read8(a1 + i));
                    if (x != y)
                    {
                        r = x - y;
                        break;
                    }
                    if (!x)
                        break;
                }
                Return(c, uint32_t(r));
                return;
            }
            case 0x19: // strcpy
            {
                uint32_t i = 0;
                for (;; i++)
                {
                    uint32_t ch = Read8(a1 + i);
                    Write8(a0 + i, ch);
                    if (!ch)
                        break;
                }
                Return(c, a0);
                return;
            }
            case 0x1A: // strncpy
            {
                bool ended = false;
                for (uint32_t i = 0; i < a2; i++)
                {
                    uint32_t ch = ended ? 0 : Read8(a1 + i);
                    if (!ch)
                        ended = true;
                    Write8(a0 + i, ch);
                }
                Return(c, a0);
                return;
            }
            case 0x1B: Return(c, uint32_t(ReadString(a0, 1 << 20).size())); return; // strlen
            case 0x25: Return(c, uint32_t(toupper(int(a0 & 0xFF)))); return;
            case 0x26: Return(c, uint32_t(tolower(int(a0 & 0xFF)))); return;
            case 0x27: // bcopy(src, dst, n)
                for (uint32_t i = 0; i < a2; i++)
                    Write8(a1 + i, Read8(a0 + i));
                Return(c, a1);
                return;
            case 0x28: // bzero
                for (uint32_t i = 0; i < a1; i++)
                    Write8(a0 + i, 0);
                Return(c, a0);
                return;
            case 0x2A: // memcpy
                for (uint32_t i = 0; i < a2; i++)
                    Write8(a0 + i, Read8(a1 + i));
                Return(c, a0);
                return;
            case 0x2B: // memset
                for (uint32_t i = 0; i < a2; i++)
                    Write8(a0 + i, a1);
                Return(c, a0);
                return;
            case 0x2C: // memmove
            {
                std::vector<uint8_t> tmp(a2);
                for (uint32_t i = 0; i < a2; i++)
                    tmp[i] = uint8_t(Read8(a1 + i));
                for (uint32_t i = 0; i < a2; i++)
                    Write8(a0 + i, tmp[i]);
                Return(c, a0);
                return;
            }
            case 0x2D: // memcmp
            {
                int r = 0;
                for (uint32_t i = 0; i < a2 && !r; i++)
                    r = int(Read8(a0 + i)) - int(Read8(a1 + i));
                Return(c, uint32_t(r));
                return;
            }
            case 0x2F: // rand
                g_randSeed = g_randSeed * 0x41C64E6D + 0x3039;
                Return(c, (g_randSeed >> 16) & 0x7FFF);
                return;
            case 0x30: g_randSeed = a0; Return(c, 0); return; // srand
            case 0x39: g_heapStart = a0; g_heapSize = a1; Return(c, 0); return; // InitHeap
            case 0x3F: // printf
                fprintf(stderr, "%s", Format(a0, A1).c_str());
                Return(c, 0);
                return;
            case 0x44: Return(c, 0); return; // FlushCache: recompiled code checks itself.
            case 0x49: hw::GpuWriteGp0(a0); Return(c, 0); return; // GPU_cw
            case 0x70: Return(c, 0); return; // _bu_init
            case 0x72: Return(c, 0); return; // CdRemove
            case 0xAB: // _card_info
            case 0xAC: // _card_load
            {
                int port = (a0 >> 4) & 1;
                bool present = memcard::g_cards[port].present;
                // Both report through the software card events (libmcrd waits on those after _card_info).
                QueueCardEvent(CLASS_SWCARD, present ? SPEC_IOE : SPEC_TIMEOUT);
                Return(c, 1);
                return;
            }
            default:
                fprintf(stderr, "[bios] A(%02X) not implemented (from %08X)\n", fn, c->r[RA]);
                Return(c, 0);
                return;
            }
        }

        void FunctionB(CpuState* c)
        {
            uint32_t fn = c->r[T1] & 0xFF;
            uint32_t a0 = c->r[A0], a1 = c->r[A1], a2 = c->r[A2], a3 = c->r[A3];
            if (fn != 0x0B && fn != 0x17)
                Log("B(%02X) %08X %08X %08X %08X from %08X", fn, a0, a1, a2, a3, c->r[RA]);
            switch (fn)
            {
            case 0x07: // DeliverEvent
            {
                uint32_t ra = c->r[RA];
                DeliverEvent(a0, a1);
                c->r[RA] = ra;
                Return(c, 0);
                return;
            }
            case 0x08: // OpenEvent
                for (int i = 0; i < EVCB_COUNT; i++)
                {
                    uint32_t e = K_EVCB + uint32_t(i) * EVCB_SIZE;
                    if (R32(e + 4) == EV_FREE)
                    {
                        W32(e, a0);
                        W32(e + 4, EV_DISABLED);
                        W32(e + 8, a1);
                        W32(e + 0xC, a2);
                        W32(e + 0x10, a3);
                        Return(c, 0xF1000000 | uint32_t(i));
                        return;
                    }
                }
                Return(c, 0xFFFFFFFF);
                return;
            case 0x09: // CloseEvent
                if (ValidHandle(a0))
                    W32(EvAddr(a0) + 4, EV_FREE);
                Return(c, 1);
                return;
            case 0x0A: // WaitEvent
            {
                if (!ValidHandle(a0))
                {
                    Return(c, 0);
                    return;
                }
                uint32_t e = EvAddr(a0);
                uint32_t s = R32(e + 4);
                if (s == EV_READY)
                {
                    W32(e + 4, EV_ENABLED);
                    Return(c, 1);
                    return;
                }
                if (s != EV_ENABLED)
                {
                    Return(c, 0);
                    return;
                }
                // Still waiting: come back here, letting time and interrupts pass.
                c->cycle += 200;
                c->pc = 0xB0;
                return;
            }
            case 0x0B: // TestEvent
            {
                if (!ValidHandle(a0))
                {
                    Return(c, 0);
                    return;
                }
                uint32_t e = EvAddr(a0);
                if (R32(e + 4) == EV_READY)
                {
                    W32(e + 4, EV_ENABLED);
                    Return(c, 1);
                }
                else
                    Return(c, 0);
                c->cycle += 50;
                return;
            }
            case 0x0C: if (ValidHandle(a0)) W32(EvAddr(a0) + 4, EV_ENABLED); Return(c, 1); return;
            case 0x0D: if (ValidHandle(a0)) W32(EvAddr(a0) + 4, EV_DISABLED); Return(c, 1); return;
            case 0x12: // InitPad
                g_padBuf[0] = a0;
                g_padSize[0] = a1;
                g_padBuf[1] = a2;
                g_padSize[1] = a3;
                for (int p = 0; p < 2; p++)
                    if (uint8_t* b = RamPtr(g_padBuf[p]))
                        memset(b, 0xFF, std::min<uint32_t>(g_padSize[p], 34));
                Return(c, 2);
                return;
            case 0x13: g_padStarted = true; g_iMask |= 1; IrqUpdate(); Return(c, 1); return; // StartPad
            case 0x14: g_padStarted = false; Return(c, 1); return;
            case 0x15: // OutdatedPadInitAndStart
                g_padOutdated = a1;
                W32(a1, 0xFFFFFFFF);
                g_iMask |= 1;
                IrqUpdate();
                Return(c, 2);
                return;
            case 0x16: // OutdatedPadGetButtons
            {
                uint32_t v = g_padOutdated ? R32(g_padOutdated) : 0xFFFFFFFF;
                Return(c, ~v);
                return;
            }
            case 0x17: // ReturnFromException
                ReturnFromException();
                return;
            case 0x18: g_customExit = 0; Return(c, 0); return;
            case 0x19: g_customExit = a0; Return(c, 0); return;
            case 0x20: // UnDeliverEvent
                for (int i = 0; i < EVCB_COUNT; i++)
                {
                    uint32_t e = K_EVCB + uint32_t(i) * EVCB_SIZE;
                    if (R32(e) == a0 && R32(e + 8) == a1 && R32(e + 4) == EV_READY && R32(e + 0xC) == EVMODE_READY)
                        W32(e + 4, EV_ENABLED);
                }
                Return(c, 0);
                return;
            case 0x32: Return(c, FileOpen(ReadString(a0), a1)); return;
            case 0x33: // FileSeek
                if (a0 < 16 && g_files[a0].used)
                {
                    OpenFile& f = g_files[a0];
                    if (a2 == 0)
                        f.pos = a1;
                    else if (a2 == 1)
                        f.pos += a1;
                    Return(c, f.pos);
                }
                else
                    Return(c, 0xFFFFFFFF);
                return;
            case 0x34: Return(c, FileIo(a0, a1, a2, false)); return;
            case 0x35: Return(c, FileIo(a0, a1, a2, true)); return;
            case 0x36: if (a0 < 16) g_files[a0].used = false; Return(c, a0); return;
            case 0x38: // exit
                fprintf(stderr, "[bios] the game called exit(%d)\n", int(a0));
                ExecRequestStop();
                Return(c, 0);
                return;
            case 0x3D: fputc(int(a0 & 0xFF), stderr); Return(c, 0); return;
            case 0x3F: fprintf(stderr, "%s", ReadString(a0, 1024).c_str()); Return(c, 0); return;
            case 0x42: // firstfile
            {
                std::string name;
                int port;
                if (!ParseCardPath(ReadString(a0), port, name) || !memcard::g_cards[port].present)
                {
                    Return(c, 0);
                    return;
                }
                g_listing = memcard::g_cards[port].List();
                g_listingNext = 0;
                g_listingPort = port;
                g_listingPattern = name;
                uint32_t found = NextFile(a1);
                // Reading the directory from the card ends with the hardware card event.
                QueueCardEvent(CLASS_HWCARD, SPEC_IOE);
                Log("firstfile %s -> %08X", ReadString(a0).c_str(), found);
                Return(c, found);
                return;
            }
            case 0x43: // nextfile
            {
                uint32_t found = NextFile(a0);
                QueueCardEvent(CLASS_HWCARD, SPEC_IOE);
                Return(c, found);
                return;
            }
            case 0x44: // FileRename
            {
                std::string from, to;
                int p1, p2;
                if (ParseCardPath(ReadString(a0), p1, from) && ParseCardPath(ReadString(a1), p2, to) && p1 == p2)
                {
                    memcard::Card& card = memcard::g_cards[p1];
                    int block = card.Find(from);
                    if (block >= 0 && card.Find(to) < 0)
                    {
                        uint8_t* f = card.Frame(block);
                        memset(f + 0x0A, 0, 21);
                        memcpy(f + 0x0A, to.c_str(), std::min<size_t>(to.size(), 20));
                        uint8_t x = 0;
                        for (int i = 0; i < 127; i++)
                            x ^= f[i];
                        f[127] = x;
                        card.dirty = true;
                        card.Save();
                        Return(c, 1);
                        return;
                    }
                }
                Return(c, 0);
                return;
            }
            case 0x45: // FileDelete
            {
                std::string name;
                int port;
                bool ok = ParseCardPath(ReadString(a0), port, name) && memcard::g_cards[port].Delete(name);
                if (ok)
                    memcard::g_cards[port].Save();
                Return(c, ok ? 1 : 0);
                return;
            }
            case 0x4A: case 0x4B: case 0x4C: case 0x50: Return(c, 1); return; // InitCard, StartCard, StopCard, allow_new_card
            case 0x4E: // write_card_sector
            case 0x4F: // read_card_sector
            {
                int port = (a0 >> 4) & 1;
                memcard::Card& card = memcard::g_cards[port];
                if (!card.present || a1 >= uint32_t(memcard::FRAMES))
                {
                    QueueCardEvent(CLASS_HWCARD, SPEC_TIMEOUT);
                    Return(c, 0);
                    return;
                }
                uint8_t* frame = card.Frame(int(a1));
                for (int i = 0; i < memcard::FRAME; i++)
                {
                    if (fn == 0x4E)
                        frame[i] = uint8_t(Read8(a2 + uint32_t(i)));
                    else
                        Write8(a2 + uint32_t(i), frame[i]);
                }
                if (fn == 0x4E)
                {
                    card.dirty = true;
                    card.Save();
                }
                QueueCardEvent(CLASS_HWCARD, SPEC_IOE);
                Return(c, 1);
                return;
            }
            case 0x5B: g_clearPad = a0 != 0; Return(c, 0); return; // ChangeClearPad
            case 0x56: Return(c, K_CTABLE); return;
            case 0x57: Return(c, K_BTABLE); return;
            default:
                fprintf(stderr, "[bios] B(%02X) not implemented (from %08X)\n", fn, c->r[RA]);
                Return(c, 0);
                return;
            }
        }

        void FunctionC(CpuState* c)
        {
            uint32_t fn = c->r[T1] & 0xFF;
            uint32_t a0 = c->r[A0], a1 = c->r[A1];
            Log("C(%02X) %08X %08X from %08X", fn, a0, a1, c->r[RA]);
            switch (fn)
            {
            case 0x02: // SysEnqIntRP: in front of the chain.
            {
                uint32_t head = K_EXCB + (a0 & 3) * 8;
                W32(a1, R32(head));
                W32(head, a1);
                Return(c, 0);
                return;
            }
            case 0x03: // SysDeqIntRP
            {
                uint32_t prev = K_EXCB + (a0 & 3) * 8;
                for (int guard = 0; guard < 64; guard++)
                {
                    uint32_t e = R32(prev);
                    if (!e)
                        break;
                    if (e == a1)
                    {
                        W32(prev, R32(e));
                        break;
                    }
                    prev = e;
                }
                Return(c, 0);
                return;
            }
            case 0x0A: // ChangeClearRCnt
            {
                uint32_t t = a0 & 3;
                uint32_t old = g_clearRCnt[t] ? 1 : 0;
                g_clearRCnt[t] = a1 != 0;
                Return(c, old);
                return;
            }
            default:
                fprintf(stderr, "[bios] C(%02X) not implemented (from %08X)\n", fn, c->r[RA]);
                Return(c, 0);
                return;
            }
        }
    }

    void Install()
    {
        // Kernel variables: pointers and sizes of the kernel's tables.
        memset(g_ram, 0, 0x10000);
        W32(K_VARS + 0x00, K_EXCB);
        W32(K_VARS + 0x04, 4 * 8);
        W32(K_VARS + 0x08, K_PCB);
        W32(K_VARS + 0x0C, 4);
        W32(K_VARS + 0x10, K_TCB);
        W32(K_VARS + 0x14, TCB_COUNT * TCB_SIZE);
        W32(K_VARS + 0x20, K_EVCB);
        W32(K_VARS + 0x24, EVCB_COUNT * EVCB_SIZE);
        W32(K_PCB, K_TCB);
        W32(K_TCB, 0x4000); // TCB 0 in use.
        for (int i = 1; i < TCB_COUNT; i++)
            W32(K_TCB + uint32_t(i) * TCB_SIZE, 0x1000);
        // The function tables point at the vectors (code that reads them finds something callable).
        for (uint32_t i = 0; i < 0xC0; i++)
            W32(K_ATABLE + i * 4, 0xA0);
        for (uint32_t i = 0; i < 0x60; i++)
            W32(K_BTABLE + i * 4, 0xB0);
        for (uint32_t i = 0; i < 0x20; i++)
            W32(K_CTABLE + i * 4, 0xC0);

        ExecSetNative(0x80000080, ExceptionHandler);
        ExecSetNative(0x800000A0, FunctionA);
        ExecSetNative(0x800000B0, FunctionB);
        ExecSetNative(0x800000C0, FunctionC);

        // Device control blocks (0x50 bytes each), which libraries walk to find a device's driver: the memory card
        // library looks for "bu" and patches its firstfile entry before calling the BIOS's firstfile.
        {
            const char* names[3] = { "tty", "cdrom", "bu" };
            const char* descriptions[3] = { "CONSOLE", "CD-ROM", "MEMORY CARD" };
            const uint32_t sectorSizes[3] = { 1, 0x800, 0x80 };
            uint32_t strings = K_DCB_STRINGS;
            for (int i = 0; i < 3; i++)
            {
                uint32_t dcb = K_DCB + uint32_t(i) * 0x50;
                uint32_t name = strings;
                for (const char* p = names[i]; *p; p++)
                    g_ram[(strings++) & RAM_MASK] = uint8_t(*p);
                g_ram[(strings++) & RAM_MASK] = 0;
                uint32_t description = strings;
                for (const char* p = descriptions[i]; *p; p++)
                    g_ram[(strings++) & RAM_MASK] = uint8_t(*p);
                g_ram[(strings++) & RAM_MASK] = 0;
                W32(dcb + 0x00, name);
                W32(dcb + 0x04, i == 0 ? 3 : 0x14);
                W32(dcb + 0x08, sectorSizes[i]);
                W32(dcb + 0x0C, description);
            }
            W32(0x80000150, K_DCB);
            W32(0x80000154, 3 * 0x50);
        }

        g_customExit = 0;
        g_clearPad = true;
        for (bool& b : g_clearRCnt)
            b = true;
        g_padStarted = false;
        g_padOutdated = 0;
        g_cardEvents.clear();
        for (OpenFile& f : g_files)
            f = OpenFile{};

        // A BIOS ROM with nothing in it but its version text, for code that looks.
        memset(g_bios, 0, sizeof(g_bios));
        const char* version = "System ROM Version 4.0 08/18/97 J";
        memcpy(g_bios + 0x7FF32, version, strlen(version));
        const char* copyright = "Sony Computer Entertainment Inc.";
        memcpy(g_bios + 0x108, copyright, strlen(copyright));
    }

    void FlushCards()
    {
        for (memcard::Card& card : memcard::g_cards)
            if (card.dirty)
                card.Save();
    }

    bool Boot(disc::Image& image, std::string& error)
    {
        std::vector<disc::FileEntry> files;
        if (!disc::ListRoot(image, files))
        {
            error = "The disc has no ISO9660 file system";
            return false;
        }
        const disc::FileEntry* cnf = disc::Find(files, "SYSTEM.CNF");
        std::string bootName = "PSX.EXE";
        uint32_t stack = 0x801FFF00;
        if (cnf)
        {
            std::vector<uint8_t> text;
            disc::ReadFile(image, *cnf, text);
            std::string s(text.begin(), text.end());
            size_t b = s.find("BOOT");
            if (b != std::string::npos)
            {
                size_t start = s.find_first_of("\\:", b);
                size_t end = s.find_first_of(";\r\n", start);
                if (start != std::string::npos)
                {
                    bootName = s.substr(start + 1, end - start - 1);
                    if (!bootName.empty() && bootName[0] == '\\')
                        bootName.erase(0, 1);
                }
            }
            size_t st = s.find("STACK");
            if (st != std::string::npos)
            {
                size_t eq = s.find('=', st);
                if (eq != std::string::npos)
                    stack = uint32_t(strtoul(s.c_str() + eq + 1, nullptr, 16));
            }
        }
        const disc::FileEntry* exe = disc::Find(files, bootName);
        if (!exe)
        {
            error = "The disc has no " + bootName;
            return false;
        }
        std::vector<uint8_t> data;
        disc::ReadFile(image, *exe, data);
        if (data.size() < 0x800 || memcmp(data.data(), "PS-X EXE", 8) != 0)
        {
            error = bootName + " is not a PlayStation executable";
            return false;
        }
        auto h = [&](size_t o) {
            uint32_t v;
            memcpy(&v, &data[o], 4);
            return v;
        };
        uint32_t pc = h(0x10), gp = h(0x14), tAddr = h(0x18), tSize = h(0x1C), bAddr = h(0x28), bSize = h(0x2C);
        uint32_t sAddr = h(0x30), sSize = h(0x34);
        for (uint32_t i = 0; i < tSize && 0x800 + i < data.size(); i++)
            g_ram[(tAddr + i) & RAM_MASK] = data[0x800 + i];
        for (uint32_t i = 0; i < bSize; i++)
            g_ram[(bAddr + i) & RAM_MASK] = 0;
        for (uint32_t page = 0; page < CODE_PAGES; page++)
            if (g_codePage[page])
                g_codeDirty[page] = 1;

        CpuState* c = &g_cpu;
        memset(c->r, 0, sizeof(c->r));
        c->pc = pc;
        c->r[GP] = gp;
        uint32_t sp = sAddr ? sAddr + sSize : stack;
        c->r[SP] = sp;
        c->r[FP] = sp;
        c->cop0[COP0_SR] = 0x40000401; // COP2 usable, interrupts on (none are unmasked yet).
        fprintf(stderr, "[bios] booting %s: entry %08X, %u bytes at %08X, stack %08X\n", bootName.c_str(), pc, tSize, tAddr, sp);
        return true;
    }

    void State(state::Stream& s)
    {
        s.Section(state::Tag("BIOS"));
        s.Do(g_customExit);
        s.Do(g_clearPad);
        s.Do(g_clearRCnt);
        s.Do(g_padBuf);
        s.Do(g_padSize);
        s.Do(g_padStarted);
        s.Do(g_padOutdated);
        s.Do(g_randSeed);
        s.Do(g_heapStart);
        s.Do(g_heapSize);
        s.Do(g_cardEvents);
        s.Do(g_files);
        uint32_t n = uint32_t(g_listing.size());
        s.Do(n);
        if (s.Loading())
            g_listing.assign(std::min<uint32_t>(n, 16), {});
        for (auto& e : g_listing)
        {
            s.Do(e.name);
            s.Do(e.size);
            s.Do(e.firstBlock);
        }
        uint64_t next = g_listingNext;
        s.Do(next);
        g_listingNext = size_t(next);
        s.Do(g_listingPort);
        s.Do(g_listingPattern);
    }
}
