// CD-ROM controller: the command set the libraries use, the interrupt queue, sector buffering, XA-ADPCM and CD-DA.
#include "../core/state.h"
#include "hw.h"
#include "cdrom.h"
#include "../core/sched.h"
#include "../../common/disc.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

namespace psx::cdrom
{
    Options g_options;
    bool g_log;
}

namespace psx::hw
{
    using namespace psx::cdrom;

    namespace
    {
        disc::Image* g_disc;

        uint8_t g_index;
        std::vector<uint8_t> g_params;
        std::deque<uint8_t> g_response;
        uint8_t g_intEnable = 0x1F;
        uint8_t g_intFlag;
        bool g_busy;

        // A response waiting for the interrupt flag to clear.
        struct Pending
        {
            uint8_t irq;
            std::vector<uint8_t> bytes;
            int64_t delay;
        };
        std::deque<Pending> g_pending;
        bool g_pendingScheduled;

        uint8_t g_stat = 0x02; // Motor on.
        uint8_t g_mode;
        uint8_t g_filterFile, g_filterChannel;
        int g_setloc;          // Target of the next read or play.
        bool g_setlocPending;
        int g_pos;             // Sector the head is at.
        enum class State { Idle, Reading, Playing } g_state;
        bool g_muted;
        bool g_wantData;
        bool g_paused;

        uint8_t g_lastHeader[8];  // Header and subheader of the last data sector (GetlocL).
        uint8_t g_sector[disc::RAW_SECTOR]; // Last sector read.
        bool g_sectorValid;
        std::vector<uint8_t> g_data; // The data FIFO.
        size_t g_dataPos;

        // Audio: CD-DA and decoded XA at 44.1 kHz, stereo, waiting for the SPU.
        std::mutex g_audioLock;
        std::deque<int16_t> g_audio;
        uint8_t g_volLL = 0x80, g_volLR, g_volRL, g_volRR = 0x80;
        uint8_t g_nextLL = 0x80, g_nextLR, g_nextRL, g_nextRR = 0x80;

        // XA decoder history and resampler state, per channel.
        int32_t g_xaPrev[2][2];
        double g_xaPhase;
        int16_t g_xaLast[2][4];

        int g_playTrackEnd;  // CD-DA autopause point.
        int g_reportCount;

        constexpr int64_t SECTOR_1X = CPU_HZ / 75;
        constexpr int64_t ACK_DELAY = 25000;

        uint8_t Bcd(int v) { return uint8_t((v / 10) << 4 | (v % 10)); }
        int FromBcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }

        int64_t SectorTime()
        {
            int64_t t = (g_mode & 0x80) ? SECTOR_1X / 2 : SECTOR_1X;
            // Faster loading only when no audio streams with the data.
            if (g_options.fastLoading > 1 && g_state == State::Reading && !(g_mode & 0x40))
                t /= g_options.fastLoading;
            return t;
        }

        int64_t SeekTime(int from, int to)
        {
            int64_t distance = std::abs(to - from);
            int64_t t = 20000 + distance * 40;
            t = std::min<int64_t>(t, CPU_HZ / 3);
            if (g_options.fastLoading > 1)
                t /= g_options.fastLoading;
            return t;
        }

        void Deliver();
        bool g_irqLine;

        // The interrupt line is the AND of flag and enable; the controller sees its rising edge.
        void UpdateIrq()
        {
            bool line = (g_intFlag & g_intEnable & 0x1F) != 0;
            if (line && !g_irqLine)
                IrqRaise(IRQ_CDROM);
            g_irqLine = line;
        }

        void OnPending(int64_t)
        {
            g_pendingScheduled = false;
            Deliver();
        }

        // Puts the next queued response out if the game has acknowledged the last one.
        void Deliver()
        {
            if (g_pending.empty() || (g_intFlag & 7))
                return;
            if (g_pendingScheduled)
                return;
            Pending& p = g_pending.front();
            if (p.delay > 0)
            {
                int64_t d = p.delay;
                p.delay = 0;
                g_pendingScheduled = true;
                SchedSet(EV_CDROM, d, OnPending);
                return;
            }
            g_response.assign(p.bytes.begin(), p.bytes.end());
            g_intFlag = (g_intFlag & ~7u) | p.irq;
            if (g_log)
                fprintf(stderr, "[cdrom] INT%d (%zu bytes, first %02X) enable %02X\n", p.irq, p.bytes.size(), p.bytes.empty() ? 0 : p.bytes[0], g_intEnable);
            g_busy = false;
            g_pending.pop_front();
            UpdateIrq();
        }

        void Queue(uint8_t irq, std::vector<uint8_t> bytes, int64_t delay)
        {
            g_pending.push_back({ irq, std::move(bytes), delay });
            Deliver();
        }

        void Error(uint8_t code, int64_t delay = ACK_DELAY)
        {
            Queue(5, { uint8_t(g_stat | 1), code }, delay);
        }

        // ---- Audio ----

        void PushAudio(int16_t l, int16_t r)
        {
            if (g_muted)
                l = r = 0;
            // The SPU takes about 1/10 s of headroom; drop the oldest beyond that.
            g_audio.push_back(l);
            g_audio.push_back(r);
            static const bool log = getenv("MEW_AUDIO_LOG") != nullptr;
            if (g_audio.size() > 44100 && log)
                fprintf(stderr, "[cd audio] overflow: dropping samples\n");
            while (g_audio.size() > 44100)
                g_audio.pop_front();
        }

        const int XA_K0[4] = { 0, 60, 115, 98 };
        const int XA_K1[4] = { 0, 0, -52, -55 };

        // Resamples decoded XA samples to 44.1 kHz.
        void XaOutput(const std::vector<int16_t>& left, const std::vector<int16_t>& right, int rate)
        {
            double step = double(rate) / 44100.0;
            size_t n = left.size();
            std::lock_guard lock(g_audioLock);
            // Linear interpolation over the decoded block, carrying the phase and last sample across blocks.
            for (size_t i = 0; i < n; i++)
            {
                for (int ch = 0; ch < 2; ch++)
                {
                    g_xaLast[ch][0] = g_xaLast[ch][1];
                    g_xaLast[ch][1] = ch == 0 ? left[i] : right[i];
                }
                while (g_xaPhase < 1.0)
                {
                    double f = g_xaPhase;
                    int16_t l = int16_t(g_xaLast[0][0] + (g_xaLast[0][1] - g_xaLast[0][0]) * f);
                    int16_t r = int16_t(g_xaLast[1][0] + (g_xaLast[1][1] - g_xaLast[1][0]) * f);
                    PushAudio(l, r);
                    g_xaPhase += step;
                }
                g_xaPhase -= 1.0;
            }
        }

        // Decodes one XA-ADPCM sector into samples at its own rate (prev: the decoder history per channel).
        int DecodeXaSector(const uint8_t* raw, int32_t prev[2][2], std::vector<int16_t>& left, std::vector<int16_t>& right)
        {
            const uint8_t* sub = raw + 16;
            uint8_t coding = sub[3];
            bool stereo = (coding & 1) != 0;
            int rate = (coding & 4) ? 18900 : 37800;
            bool eightBit = (coding & 0x10) != 0;
            const uint8_t* data = raw + 24;
            left.clear();
            right.clear();
            for (int group = 0; group < 18; group++)
            {
                const uint8_t* g = data + group * 128;
                int units = eightBit ? 4 : 8;
                for (int unit = 0; unit < units; unit++)
                {
                    uint8_t header = g[4 + unit];
                    int shift = header & 0x0F;
                    int filter = (header >> 4) & 3;
                    if (shift > 12)
                        shift = 9;
                    int ch = stereo ? (unit & 1) : 0;
                    int k0 = XA_K0[filter], k1 = XA_K1[filter];
                    for (int s = 0; s < 28; s++)
                    {
                        int32_t sample;
                        if (eightBit)
                            sample = int8_t(g[16 + unit + s * 4]) << 8;
                        else
                        {
                            uint8_t b = g[16 + (unit >> 1) + s * 4];
                            int nibble = (unit & 1) ? (b >> 4) : (b & 15);
                            sample = int16_t(nibble << 12);
                        }
                        sample >>= shift;
                        sample += (prev[ch][0] * k0 + prev[ch][1] * k1 + 32) >> 6;
                        sample = std::clamp(sample, -32768, 32767);
                        prev[ch][1] = prev[ch][0];
                        prev[ch][0] = sample;
                        if (stereo)
                            (ch == 0 ? left : right).push_back(int16_t(sample));
                        else
                        {
                            left.push_back(int16_t(sample));
                            right.push_back(int16_t(sample));
                        }
                    }
                }
            }
            size_t n = std::min(left.size(), right.size());
            left.resize(n);
            right.resize(n);
            return rate;
        }

        void DecodeXa(const uint8_t* raw)
        {
            std::vector<int16_t> left, right;
            left.reserve(18 * 224);
            right.reserve(18 * 224);
            int rate = DecodeXaSector(raw, g_xaPrev, left, right);
            XaOutput(left, right, rate);
        }

        // The voice clip playing now: XA audio through the channel filter, from a read the game started.
        bool g_clipActive;
        int g_clipSectors;

        void ClipStopped()
        {
            if (!g_clipActive)
                return;
            g_clipActive = false;
            if (cdrom::g_onClipStop)
                cdrom::g_onClipStop(g_clipSectors);
        }

        void PlayCdda(const uint8_t* raw)
        {
            std::lock_guard lock(g_audioLock);
            for (int i = 0; i < 588; i++)
            {
                int16_t l, r;
                memcpy(&l, raw + i * 4, 2);
                memcpy(&r, raw + i * 4 + 2, 2);
                PushAudio(l, r);
            }
        }

        // ---- Reading ----

        void OnSector(int64_t late);

        void StartReading(int64_t initialDelay)
        {
            g_state = State::Reading;
            g_stat = (g_stat & ~0xE0u) | 0x20;
            SchedSet(EV_CDREAD, initialDelay, OnSector);
        }

        void StopDrive()
        {
            ClipStopped();
            SchedCancel(EV_CDREAD);
            g_state = State::Idle;
            g_stat &= ~0xE0u;
        }

        void Report()
        {
            // CD-DA report: track, index, relative and absolute position.
            const disc::Track* t = g_disc ? g_disc->TrackAt(g_pos) : nullptr;
            int rel = t ? g_pos - t->start : g_pos;
            if (rel < 0)
                rel = -rel;
            uint8_t m, s, f;
            disc::LbaToMsf(g_pos, m, s, f);
            int rm = rel / (75 * 60), rs = (rel / 75) % 60, rf = rel % 75;
            bool absolute = (g_reportCount & 0x10) == 0;
            std::vector<uint8_t> r = { g_stat, Bcd(t ? t->number : 1), 0x01 };
            if (absolute)
            {
                r.push_back(Bcd(m));
                r.push_back(Bcd(s));
                r.push_back(Bcd(f));
            }
            else
            {
                r.push_back(Bcd(rm));
                r.push_back(uint8_t(Bcd(rs) | 0x80));
                r.push_back(Bcd(rf));
            }
            r.push_back(0);
            r.push_back(0);
            if (g_pending.empty())
                Queue(1, r, 0);
        }

        void OnSector(int64_t late)
        {
            if (!g_disc)
                return;
            if (g_state == State::Playing)
            {
                uint8_t raw[disc::RAW_SECTOR];
                const disc::Track* t = g_disc->TrackAt(g_pos);
                if (g_pos >= g_disc->totalSectors() || (t && !t->audio))
                {
                    // End of the disc or of the audio: data end.
                    StopDrive();
                    Queue(4, { g_stat }, 0);
                    return;
                }
                if (g_mode & 2)
                {
                    // Autopause at the end of the track.
                    if (g_pos >= g_playTrackEnd)
                    {
                        StopDrive();
                        Queue(4, { g_stat }, 0);
                        return;
                    }
                }
                g_disc->ReadRaw(g_pos, raw);
                PlayCdda(raw);
                if ((g_mode & 4) && (g_reportCount++ % 10) == 0)
                    Report();
                g_pos++;
                SchedSet(EV_CDREAD, std::max<int64_t>(1, SECTOR_1X - late), OnSector);
                return;
            }
            if (g_state != State::Reading)
                return;

            // The game hasn't taken the last sector's interrupt yet: wait for it rather than lose data.
            if ((g_intFlag & 7) == 1 || (!g_pending.empty() && g_pending.back().irq == 1))
            {
                SchedSet(EV_CDREAD, 2000, OnSector);
                return;
            }

            uint8_t raw[disc::RAW_SECTOR];
            g_disc->ReadRaw(g_pos, raw);
            g_pos++;
            // GetlocL reports the last sector the head read, audio ones included (games follow XA playback that way).
            memcpy(g_lastHeader, raw + 12, 8);
            const uint8_t* sub = raw + 16;
            bool mode2 = raw[15] == 2;
            bool audio = mode2 && (sub[2] & 0x04) && (sub[2] & 0x20);
            bool deliver = true;
            if (mode2 && (g_mode & 0x40) && audio)
            {
                // XA-ADPCM: played, never handed to the game.
                deliver = false;
                bool match = !(g_mode & 0x08) || (sub[0] == g_filterFile && sub[1] == g_filterChannel);
                if (match && !(g_paused))
                {
                    DecodeXa(raw);
                    if (g_clipActive)
                        g_clipSectors++;
                }
            }
            else if (mode2 && (g_mode & 0x08) && (sub[2] & 0x04))
                deliver = false; // Audio sectors of other channels are skipped with the filter on.
            if (deliver)
            {
                memcpy(g_sector, raw, sizeof(g_sector));
                g_sectorValid = true;
                Queue(1, { g_stat }, 0);
            }
            SchedSet(EV_CDREAD, std::max<int64_t>(1, SectorTime() - late), OnSector);
        }

        void LoadData()
        {
            g_data.clear();
            g_dataPos = 0;
            if (!g_sectorValid)
                return;
            if (g_mode & 0x20)
                g_data.assign(g_sector + 12, g_sector + 12 + 0x924);
            else
            {
                bool mode2 = g_sector[15] == 2;
                const uint8_t* start = g_sector + (mode2 ? 24 : 16);
                g_data.assign(start, start + 0x800);
            }
        }

        void Command(uint8_t cmd)
        {
            std::vector<uint8_t> p = g_params;
            g_params.clear();
            g_busy = true;
            if (g_log && cmd != 0x01)
            {
                fprintf(stderr, "[cdrom] cycle %lld command %02X", (long long)g_cpu.cycle, cmd);
                for (uint8_t b : p)
                    fprintf(stderr, " %02X", b);
                fprintf(stderr, "\n");
            }
            auto param = [&](size_t i) -> uint8_t { return i < p.size() ? p[i] : 0; };

            switch (cmd)
            {
            case 0x01: // Getstat
                Queue(3, { g_stat }, ACK_DELAY);
                g_stat &= ~0x10u; // Shell open clears once reported.
                break;
            case 0x02: // Setloc
                g_setloc = disc::MsfToLba(FromBcd(param(0)), FromBcd(param(1)), FromBcd(param(2)));
                g_setlocPending = true;
                Queue(3, { g_stat }, ACK_DELAY);
                break;
            case 0x03: // Play
            {
                int track = FromBcd(param(0));
                if (track > 0 && g_disc)
                {
                    for (const disc::Track& t : g_disc->tracks())
                        if (t.number == track)
                            g_setloc = t.start;
                    g_setlocPending = true;
                }
                if (g_setlocPending)
                {
                    g_pos = g_setloc;
                    g_setlocPending = false;
                }
                const disc::Track* t = g_disc ? g_disc->TrackAt(g_pos) : nullptr;
                g_playTrackEnd = t ? t->start + t->length : 0x7FFFFFFF;
                SchedCancel(EV_CDREAD);
                g_state = State::Playing;
                g_stat = (g_stat & ~0xE0u) | 0x80;
                g_reportCount = 0;
                g_paused = false;
                Queue(3, { g_stat }, ACK_DELAY);
                SchedSet(EV_CDREAD, SECTOR_1X, OnSector);
                break;
            }
            case 0x04: // Forward
            case 0x05: // Backward
                g_pos += (cmd == 0x04) ? 75 : -75;
                Queue(3, { g_stat }, ACK_DELAY);
                break;
            case 0x06: // ReadN
            case 0x1B: // ReadS
            {
                int from = g_pos;
                if (g_setlocPending)
                {
                    g_pos = g_setloc;
                    g_setlocPending = false;
                }
                g_paused = false;
                g_sectorValid = false;
                SchedCancel(EV_CDREAD);
                ClipStopped();
                if ((g_mode & 0x48) == 0x48)
                {
                    g_clipActive = true;
                    g_clipSectors = 0;
                    if (cdrom::g_onClipStart)
                        cdrom::g_onClipStart(cdrom::XaClip{ g_pos, g_filterFile, g_filterChannel });
                }
                g_stat = (g_stat & ~0xE0u) | 0x02;
                Queue(3, { g_stat }, ACK_DELAY);
                StartReading(SeekTime(from, g_pos) + SectorTime());
                break;
            }
            case 0x07: // MotorOn
                g_stat |= 0x02;
                Queue(3, { g_stat }, ACK_DELAY);
                Queue(2, { g_stat }, 400000);
                break;
            case 0x08: // Stop
            {
                StopDrive();
                Queue(3, { g_stat }, ACK_DELAY);
                g_stat &= ~0x02u;
                Queue(2, { g_stat }, 1000000);
                break;
            }
            case 0x09: // Pause
            {
                bool wasActive = g_state != State::Idle;
                Queue(3, { g_stat }, ACK_DELAY);
                StopDrive();
                g_paused = true;
                ClipStopped();
                Queue(2, { g_stat }, wasActive ? SECTOR_1X * ((g_mode & 0x80) ? 1 : 2) : 7000);
                break;
            }
            case 0x0A: // Init
                StopDrive();
                g_mode = 0;
                g_stat = 0x02;
                g_muted = false;
                Queue(3, { g_stat }, 80000);
                Queue(2, { g_stat }, 100000);
                break;
            case 0x0B: // Mute
                g_muted = true;
                Queue(3, { g_stat }, ACK_DELAY);
                break;
            case 0x0C: // Demute
                g_muted = false;
                Queue(3, { g_stat }, ACK_DELAY);
                break;
            case 0x0D: // Setfilter
                g_filterFile = param(0);
                g_filterChannel = param(1);
                Queue(3, { g_stat }, ACK_DELAY);
                break;
            case 0x0E: // Setmode
                g_mode = param(0);
                Queue(3, { g_stat }, ACK_DELAY);
                break;
            case 0x0F: // Getparam
                Queue(3, { g_stat, g_mode, 0, g_filterFile, g_filterChannel }, ACK_DELAY);
                break;
            case 0x10: // GetlocL
                Queue(3, std::vector<uint8_t>(g_lastHeader, g_lastHeader + 8), ACK_DELAY);
                break;
            case 0x11: // GetlocP
            {
                const disc::Track* t = g_disc ? g_disc->TrackAt(g_pos) : nullptr;
                int rel = t ? g_pos - t->start : g_pos;
                if (rel < 0)
                    rel = -rel;
                uint8_t m, s, f;
                disc::LbaToMsf(g_pos, m, s, f);
                Queue(3, { Bcd(t ? t->number : 1), 0x01, Bcd(rel / 4500), Bcd((rel / 75) % 60), Bcd(rel % 75), Bcd(m), Bcd(s), Bcd(f) }, ACK_DELAY);
                break;
            }
            case 0x12: // SetSession
                Queue(3, { g_stat }, ACK_DELAY);
                Queue(2, { g_stat }, 300000);
                break;
            case 0x13: // GetTN
            {
                int last = g_disc ? int(g_disc->tracks().size()) : 1;
                Queue(3, { g_stat, 0x01, Bcd(last) }, ACK_DELAY);
                break;
            }
            case 0x14: // GetTD
            {
                int track = FromBcd(param(0));
                int lba = 0;
                if (g_disc)
                {
                    if (track == 0)
                        lba = g_disc->totalSectors();
                    else
                        for (const disc::Track& t : g_disc->tracks())
                            if (t.number == track)
                                lba = t.start;
                }
                uint8_t m, s, f;
                disc::LbaToMsf(lba, m, s, f);
                Queue(3, { g_stat, Bcd(m), Bcd(s) }, ACK_DELAY);
                break;
            }
            case 0x15: // SeekL
            case 0x16: // SeekP
            {
                int from = g_pos;
                if (g_setlocPending)
                {
                    g_pos = g_setloc;
                    g_setlocPending = false;
                }
                StopDrive();
                g_stat |= 0x40;
                Queue(3, { g_stat }, ACK_DELAY);
                g_stat &= ~0x40u;
                Queue(2, { g_stat }, SeekTime(from, g_pos));
                break;
            }
            case 0x19: // Test
                if (param(0) == 0x20)
                    Queue(3, { 0x94, 0x09, 0x19, 0xC0 }, ACK_DELAY);
                else
                    Queue(3, { g_stat }, ACK_DELAY);
                break;
            case 0x1A: // GetID
                Queue(3, { g_stat }, ACK_DELAY);
                if (g_disc)
                    Queue(2, { g_stat, 0x00, 0x20, 0x00, 'S', 'C', 'E', 'I' }, 20000);
                else
                    Queue(5, { 0x08, 0x40, 0, 0, 0, 0, 0, 0 }, 20000);
                break;
            case 0x1C: // Reset
                StopDrive();
                g_mode = 0;
                Queue(3, { g_stat }, ACK_DELAY);
                break;
            case 0x1E: // ReadTOC
                Queue(3, { g_stat }, ACK_DELAY);
                Queue(2, { g_stat }, 500000);
                break;
            default:
                fprintf(stderr, "[cdrom] unknown command %02X\n", cmd);
                Error(0x40);
                break;
            }
        }
    }

    uint8_t CdRead(uint32_t o)
    {
        switch (o)
        {
        case 0:
        {
            uint8_t s = g_index;
            if (g_params.empty())
                s |= 0x08;
            if (g_params.size() < 16)
                s |= 0x10;
            if (!g_response.empty())
                s |= 0x20;
            if (g_dataPos < g_data.size())
                s |= 0x40;
            if (g_busy)
                s |= 0x80;
            return s;
        }
        case 1:
        {
            if (g_response.empty())
                return 0;
            uint8_t v = g_response.front();
            g_response.pop_front();
            return v;
        }
        case 2:
            if (g_dataPos < g_data.size())
                return g_data[g_dataPos++];
            return 0;
        case 3:
            if (g_index & 1)
                return g_intFlag | 0xE0;
            return g_intEnable | 0xE0;
        }
        return 0;
    }

    void CdWrite(uint32_t o, uint8_t v)
    {
        if (g_log && o != 0)
            fprintf(stderr, "[cdrom] write reg %u.%u = %02X (pc %08X)\n", o, g_index, v, g_cpu.pc);
        switch (o)
        {
        case 0:
            g_index = v & 3;
            return;
        case 1:
            switch (g_index)
            {
            case 0: Command(v); break;
            case 3: g_nextRR = v; break;
            default: break;
            }
            return;
        case 2:
            switch (g_index)
            {
            case 0:
                if (g_params.size() < 16)
                    g_params.push_back(v);
                break;
            case 1:
                g_intEnable = v & 0x1F;
                UpdateIrq();
                break;
            case 2: g_nextLL = v; break;
            case 3: g_nextRL = v; break;
            }
            return;
        case 3:
            switch (g_index)
            {
            case 0:
                g_wantData = (v & 0x80) != 0;
                // Asking again while data is still in the FIFO keeps reading where it was (libcd reads the header,
                // then the rest).
                if (g_wantData)
                {
                    if (g_dataPos >= g_data.size())
                        LoadData();
                }
                else
                {
                    g_data.clear();
                    g_dataPos = 0;
                }
                break;
            case 1:
                g_intFlag &= ~(v & 0x1F);
                UpdateIrq();
                if (v & 0x40)
                    g_params.clear();
                if ((g_intFlag & 7) == 0)
                {
                    g_response.clear();
                    Deliver();
                }
                break;
            case 2: g_nextLR = v; break;
            case 3:
                if (v & 0x20)
                {
                    g_volLL = g_nextLL;
                    g_volLR = g_nextLR;
                    g_volRL = g_nextRL;
                    g_volRR = g_nextRR;
                }
                break;
            }
            return;
        }
    }

    void CdDmaRead(uint8_t* out, uint32_t bytes)
    {
        for (uint32_t i = 0; i < bytes; i++)
            out[i] = g_dataPos < g_data.size() ? g_data[g_dataPos++] : 0;
    }

    void CdInsert(disc::Image* image)
    {
        g_disc = image;
        g_stat = 0x02;
    }

    void CdGetAudio(int16_t* out, int frames)
    {
        std::lock_guard lock(g_audioLock);
        static const bool log = getenv("MEW_AUDIO_LOG") != nullptr;
        static bool playing;
        static int64_t silentFrames;
        if (log)
        {
            bool enough = g_audio.size() >= size_t(frames) * 2;
            if (playing && !enough && g_state == State::Reading)
                fprintf(stderr, "[cd audio] underrun: %zu of %d frames while reading\n", g_audio.size() / 2, frames);
            if (!playing && enough && silentFrames)
                fprintf(stderr, "[cd audio] resumed after %.1f ms of silence\n", silentFrames * 1000.0 / 44100);
            silentFrames = enough ? 0 : silentFrames + frames;
            playing = enough;
        }
        for (int i = 0; i < frames; i++)
        {
            int16_t l = 0, r = 0;
            if (g_audio.size() >= 2)
            {
                l = g_audio.front();
                g_audio.pop_front();
                r = g_audio.front();
                g_audio.pop_front();
            }
            int ol = (l * g_volLL + r * g_volRL) >> 7;
            int orr = (r * g_volRR + l * g_volLR) >> 7;
            out[i * 2] = int16_t(std::clamp(ol, -32768, 32767));
            out[i * 2 + 1] = int16_t(std::clamp(orr, -32768, 32767));
        }
    }

    void CdReset()
    {
        g_index = 0;
        g_params.clear();
        g_response.clear();
        g_pending.clear();
        g_pendingScheduled = false;
        g_intEnable = 0x1F; // As the BIOS leaves it after reading the disc; libcd relies on that.
        g_intFlag = 0;
        g_irqLine = false;
        g_busy = false;
        g_stat = 0x02;
        g_mode = 0;
        g_state = State::Idle;
        g_pos = 0;
        g_setlocPending = false;
        g_data.clear();
        g_dataPos = 0;
        g_sectorValid = false;
        memset(g_xaPrev, 0, sizeof(g_xaPrev));
        g_xaPhase = 0;
        std::lock_guard lock(g_audioLock);
        g_audio.clear();
    }
}

namespace psx::cdrom
{
    bool IsReading() { return psx::hw::g_state == psx::hw::State::Reading; }

    void (*g_onClipStart)(const XaClip& clip);
    void (*g_onClipStop)(int sectorsPlayed);

    bool ClipPlaying() { return psx::hw::g_clipActive && psx::hw::g_state == psx::hw::State::Reading; }

    bool DecodeClip(const XaClip& clip, int sectors, bool untilSilence, int maxSectors, std::vector<int16_t>& out)
    {
        using namespace psx::hw;
        out.clear();
        if (!g_disc)
            return false;
        int32_t prev[2][2] = {};
        std::vector<int16_t> left, right, pcmL, pcmR;
        std::vector<size_t> ends; // Where each sector's samples end, to drop silent sectors at the end.
        int rate = 37800, got = 0, silent = 0;
        uint8_t raw[disc::RAW_SECTOR];
        // The clip's sectors are its file and channel among the others interleaved with it (16 channels here).
        for (int lba = clip.lba; got < maxSectors && lba < clip.lba + maxSectors * 32; lba++)
        {
            if (!g_disc->ReadRaw(lba, raw))
                break;
            const uint8_t* sub = raw + 16;
            if (raw[15] != 2 || sub[0] != clip.file || sub[1] != clip.channel || !(sub[2] & 0x04))
                continue;
            rate = DecodeXaSector(raw, prev, left, right);
            got++;
            bool quiet = std::all_of(left.begin(), left.end(), [](int16_t v) { return v == 0; }) &&
                std::all_of(right.begin(), right.end(), [](int16_t v) { return v == 0; });
            silent = quiet ? silent + 1 : 0;
            pcmL.insert(pcmL.end(), left.begin(), left.end());
            pcmR.insert(pcmR.end(), right.begin(), right.end());
            ends.push_back(pcmL.size());
            // Clips follow one another on a channel with a few silent sectors between them.
            if (got >= sectors && (!untilSilence || silent >= 3))
                break;
        }
        size_t keep = pcmL.size();
        for (size_t i = ends.size(); i-- > 0 && silent > 0; silent--)
            keep = i > 0 ? ends[i - 1] : 0;
        pcmL.resize(keep);
        pcmR.resize(keep);
        // To 44.1 kHz stereo.
        double step = double(rate) / 44100.0;
        for (double t = 0; t + 1 < double(pcmL.size()); t += step)
        {
            size_t i = size_t(t);
            double f = t - double(i);
            out.push_back(int16_t(pcmL[i] + (pcmL[i + 1] - pcmL[i]) * f));
            out.push_back(int16_t(pcmR[i] + (pcmR[i + 1] - pcmR[i]) * f));
        }
        return !out.empty();
    }
}

namespace psx::hw
{
    void CdState(state::Stream& s)
    {
        s.Section(state::Tag("CD  "));
        SchedHandler(EV_CDROM, OnPending);
        SchedHandler(EV_CDREAD, OnSector);
        s.Do(g_index);
        s.Do(g_params);
        s.Do(g_response);
        s.Do(g_intEnable);
        s.Do(g_intFlag);
        s.Do(g_busy);
        uint32_t pending = uint32_t(g_pending.size());
        s.Do(pending);
        if (s.Loading())
            g_pending.assign(pending, Pending{});
        for (Pending& p : g_pending)
        {
            s.Do(p.irq);
            s.Do(p.bytes);
            s.Do(p.delay);
        }
        s.Do(g_pendingScheduled);
        s.Do(g_stat);
        s.Do(g_mode);
        s.Do(g_filterFile);
        s.Do(g_filterChannel);
        s.Do(g_setloc);
        s.Do(g_setlocPending);
        s.Do(g_pos);
        s.Do(g_state);
        s.Do(g_muted);
        s.Do(g_wantData);
        s.Do(g_paused);
        s.Do(g_lastHeader);
        s.Do(g_sector);
        s.Do(g_sectorValid);
        s.Do(g_data);
        uint64_t dataPos = g_dataPos;
        s.Do(dataPos);
        g_dataPos = size_t(dataPos);
        {
            std::lock_guard lock(g_audioLock);
            s.Do(g_audio);
        }
        s.Do(g_volLL);
        s.Do(g_volLR);
        s.Do(g_volRL);
        s.Do(g_volRR);
        s.Do(g_nextLL);
        s.Do(g_nextLR);
        s.Do(g_nextRL);
        s.Do(g_nextRR);
        s.Do(g_xaPrev);
        s.Do(g_xaPhase);
        s.Do(g_xaLast);
        s.Do(g_playTrackEnd);
        s.Do(g_reportCount);
        s.Do(g_irqLine);
    }
}
