// SPU: 24 ADPCM voices with ADSR envelopes, pitch modulation, noise, reverb, the SPU IRQ and CD audio.
#include "../core/state.h"
#include "hw.h"
#include "spu.h"
#include "../core/sched.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace psx::spu
{
    Options g_options;
}

namespace psx::hw
{
    using namespace psx::spu;

    namespace
    {
        constexpr int SPU_RAM_WORDS = 256 * 1024; // 512 KB in halfwords.
        uint16_t g_ram16[SPU_RAM_WORDS];
        uint16_t g_regs[0x200]; // Raw register file (halfwords), for reads.

        enum class Phase { Off, Attack, Decay, Sustain, Release };

        struct Voice
        {
            int16_t volL, volR;
            uint16_t pitch;
            uint32_t start;   // Halfword address.
            uint32_t repeat;
            uint32_t current;
            uint32_t adsrLo, adsrHi;
            int32_t level;    // 0..0x7FFF
            Phase phase;
            int32_t envCounter;
            uint32_t counter; // Pitch counter, 12 fraction bits within the block.
            int16_t block[28];
            int16_t history[4]; // The three samples before block[0], newest last, for interpolation.
            int32_t prev1, prev2; // ADPCM filter history.
            bool blockLoaded;
            bool repeatSet;   // Repeat address written since the key on.
            int16_t lastOut;  // For pitch modulation of the next voice.
            int32_t outL, outR;
        };
        Voice g_v[24];

        uint16_t g_spucnt, g_spustat;
        int16_t g_mainL, g_mainR, g_revOutL, g_revOutR, g_cdVolL, g_cdVolR, g_extVolL, g_extVolR;
        uint32_t g_pmon, g_non, g_eon, g_endx;
        uint32_t g_reverbBase; // Halfword address.
        uint32_t g_reverbPos;
        uint32_t g_irqAddress;
        uint32_t g_transferAddress;
        uint16_t g_transferControl;
        int16_t g_rev[32];     // Reverb configuration registers 0x1C0..0x1FE.
        int32_t g_noiseTimer;
        uint16_t g_noiseLevel = 1;
        uint32_t g_captureIndex;
        int32_t g_revInL, g_revInR;
        int32_t g_revOutLast[2], g_revOutPrev[2];
        bool g_revOdd;

        int16_t g_gauss[512];
        OutputFn g_output;

        void BuildGauss()
        {
            // A symmetric bell over 4 taps: weight 0.70 at the sample itself, about 0.15 one sample away, nearly 0 at
            // two (as the console's table).
            for (int j = 0; j < 512; j++)
            {
                double d = (511 - j) / 256.0;
                g_gauss[j] = int16_t(std::lround(32768.0 * 0.7008 * std::exp(-1.558 * d * d)));
            }
        }

        bool g_rendering; // RenderNotes is playing samples for the host: no interrupts, no flags.

        void CheckIrq(uint32_t halfwordAddress)
        {
            if (!g_rendering && (g_spucnt & 0x40) && !(g_spustat & 0x40) && (halfwordAddress & ~3u) == (g_irqAddress & ~3u))
            {
                g_spustat |= 0x40;
                IrqRaise(IRQ_SPU);
            }
        }

        const int ADPCM_K0[5] = { 0, 60, 115, 98, 122 };
        const int ADPCM_K1[5] = { 0, 0, -52, -55, -60 };

        void DecodeBlock(Voice& v)
        {
            uint32_t a = v.current & (SPU_RAM_WORDS - 1);
            CheckIrq(a);
            uint16_t header = g_ram16[a];
            int shift = header & 0xF;
            int filter = (header >> 4) & 7;
            if (shift > 12)
                shift = 9;
            if (filter > 4)
                filter = 4;
            int k0 = ADPCM_K0[filter], k1 = ADPCM_K1[filter];
            for (int i = 0; i < 28; i++)
            {
                uint16_t w = g_ram16[(a + 1 + i / 4) & (SPU_RAM_WORDS - 1)];
                int nibble = (w >> ((i & 3) * 4)) & 0xF;
                int32_t s = int16_t(nibble << 12) >> shift;
                s += (v.prev1 * k0 + v.prev2 * k1 + 32) >> 6;
                s = std::clamp(s, -32768, 32767);
                v.prev2 = v.prev1;
                v.prev1 = s;
                v.block[i] = int16_t(s);
            }
            uint8_t flags = uint8_t(header >> 8);
            if ((flags & 4) && !v.repeatSet)
                v.repeat = a;
            v.blockLoaded = true;
        }

        // The flags of the block just played: end of the sample, loop.
        void EndOfBlock(Voice& v, int index)
        {
            uint32_t a = v.current & (SPU_RAM_WORDS - 1);
            uint8_t flags = uint8_t(g_ram16[a] >> 8);
            if (flags & 1)
            {
                if (!g_rendering)
                    g_endx |= 1u << index;
                v.current = v.repeat;
                if (!(flags & 2))
                {
                    v.phase = Phase::Release;
                    v.level = 0;
                }
            }
            else
                v.current = (a + 8) & (SPU_RAM_WORDS - 1);
        }

        // One envelope step at 44.1 kHz.
        void Envelope(Voice& v)
        {
            if (v.phase == Phase::Off)
                return;
            bool exponential, decrease;
            int shift, step;
            int32_t target = -1;
            switch (v.phase)
            {
            case Phase::Attack:
                exponential = (v.adsrLo >> 15) & 1;
                decrease = false;
                shift = (v.adsrLo >> 10) & 0x1F;
                step = 7 - int((v.adsrLo >> 8) & 3);
                break;
            case Phase::Decay:
                exponential = true;
                decrease = true;
                shift = (v.adsrLo >> 4) & 0xF;
                step = -8;
                target = int32_t(((v.adsrLo & 0xF) + 1) * 0x800);
                break;
            case Phase::Sustain:
                exponential = (v.adsrHi >> 15) & 1;
                decrease = (v.adsrHi >> 14) & 1;
                shift = (v.adsrHi >> 8) & 0x1F;
                step = decrease ? -8 + int((v.adsrHi >> 6) & 3) : 7 - int((v.adsrHi >> 6) & 3);
                break;
            case Phase::Release:
            default:
                exponential = (v.adsrHi >> 5) & 1;
                decrease = true;
                shift = v.adsrHi & 0x1F;
                step = -8;
                break;
            }
            int32_t cycles = 1 << std::max(0, shift - 11);
            int32_t delta = step << std::max(0, 11 - shift);
            if (exponential && !decrease && v.level > 0x6000)
                cycles *= 4;
            if (exponential && decrease)
                delta = delta * v.level >> 15;
            if (--v.envCounter > 0)
                return;
            v.envCounter = cycles;
            v.level = std::clamp(v.level + delta, 0, 0x7FFF);
            if (v.phase == Phase::Attack && v.level >= 0x7FFF)
                v.phase = Phase::Decay;
            else if (v.phase == Phase::Decay && v.level <= target)
                v.phase = Phase::Sustain;
            else if (v.phase == Phase::Release && v.level == 0)
                v.phase = Phase::Off;
        }

        int16_t Interpolate(const Voice& v, int index)
        {
            // Samples s[-3] .. s[0] around the playing position.
            auto at = [&](int i) -> int32_t {
                int k = index + i;
                if (k >= 0)
                    return v.block[k];
                return v.history[4 + k];
            };
            uint32_t frac = (v.counter >> 4) & 0xFF;
            int32_t s0 = at(0), s1 = at(-1), s2 = at(-2), s3 = at(-3);
            switch (g_options.interpolation)
            {
            case Interpolation::Linear:
            {
                return int16_t(s1 + ((s0 - s1) * int32_t(frac) >> 8));
            }
            case Interpolation::Cubic:
            {
                // Catmull-Rom between s[-2] and s[-1], where the console's filter is centered.
                double t = frac / 256.0;
                double p0 = s3, p1 = s2, p2 = s1, p3 = s0;
                double out = p1 + 0.5 * t * (p2 - p0 + t * (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3 + t * (3.0 * (p1 - p2) + p3 - p0)));
                return int16_t(std::clamp(int(out), -32768, 32767));
            }
            default:
            {
                int32_t out = (g_gauss[0xFF - frac] * s3 + g_gauss[0x1FF - frac] * s2 + g_gauss[0x100 + frac] * s1 + g_gauss[frac] * s0) >> 15;
                return int16_t(std::clamp(out, -32768, 32767));
            }
            }
        }

        int16_t VolumeOf(int16_t reg)
        {
            // Bit 15 set: a sweep, which this keeps at its current level.
            if (reg & 0x8000)
                return 0x7FFF;
            return int16_t(reg << 1);
        }

        void KeyOn(int i)
        {
            Voice& v = g_v[i];
            static const bool logKeyOn = getenv("MEW_LOG_KEYON") != nullptr;
            if (logKeyOn)
                fprintf(stderr, "[spu] key on %d: start %05X pitch %04X adsr %08X %08X vol %04X %04X frame %lld\n", i, unsigned(v.start * 2),
                    v.pitch, unsigned(v.adsrLo), unsigned(v.adsrHi), uint16_t(g_regs[i * 8]), uint16_t(g_regs[i * 8 + 1]), (long long)(g_cpu.cycle / 564480));
            v.current = v.start;
            v.repeatSet = false;
            v.counter = 0;
            v.level = 0;
            v.envCounter = 0;
            v.phase = Phase::Attack;
            v.prev1 = v.prev2 = 0;
            memset(v.history, 0, sizeof(v.history));
            v.blockLoaded = false;
            g_endx &= ~(1u << i);
        }

        void KeyOff(int i)
        {
            if (g_v[i].phase != Phase::Off)
                g_v[i].phase = Phase::Release;
            g_v[i].envCounter = 0;
        }

        int16_t NextNoise()
        {
            int step = 4 + ((g_spucnt >> 8) & 3);
            int shift = (g_spucnt >> 10) & 0xF;
            g_noiseTimer -= step;
            int parity = ((g_noiseLevel >> 15) ^ (g_noiseLevel >> 12) ^ (g_noiseLevel >> 11) ^ (g_noiseLevel >> 10) ^ 1) & 1;
            if (g_noiseTimer < 0)
            {
                g_noiseLevel = uint16_t(g_noiseLevel * 2 + parity);
                g_noiseTimer += 0x20000 >> shift;
                if (g_noiseTimer < 0)
                    g_noiseTimer += 0x20000 >> shift;
            }
            return int16_t(g_noiseLevel);
        }

        // ---- Reverb ----
        enum RevReg
        {
            dAPF1, dAPF2, vIIR, vCOMB1, vCOMB2, vCOMB3, vCOMB4, vWALL, vAPF1, vAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1,
            mLCOMB2, mRCOMB2, dLSAME, dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4, dLDIFF, dRDIFF,
            mLAPF1, mRAPF1, mLAPF2, mRAPF2, vLIN, vRIN,
        };

        uint32_t RevAddr(int32_t offsetHalfwords)
        {
            uint32_t size = SPU_RAM_WORDS - g_reverbBase;
            if (size == 0)
                return g_reverbBase;
            int64_t a = int64_t(g_reverbPos) + offsetHalfwords - g_reverbBase;
            a %= size;
            if (a < 0)
                a += size;
            return uint32_t(g_reverbBase + a);
        }
        int32_t RevRead(int reg, int32_t extra = 0) { return int16_t(g_ram16[RevAddr(int32_t(uint16_t(g_rev[reg])) * 4 + extra)]); }
        void RevWrite(int reg, int32_t value)
        {
            if (!(g_spucnt & 0x80))
                return;
            uint32_t a = RevAddr(int32_t(uint16_t(g_rev[reg])) * 4);
            CheckIrq(a);
            g_ram16[a] = uint16_t(std::clamp(value, -32768, 32767));
        }
        int32_t Mul(int32_t a, int32_t b) { return (a * b) >> 15; }

        // One reverb step for both sides (the console alternates sides at 44.1 kHz; this runs both at 22.05 kHz).
        void Reverb(int32_t inL, int32_t inR, int32_t& outL, int32_t& outR)
        {
            int32_t lin = Mul(g_rev[vLIN], inL), rin = Mul(g_rev[vRIN], inR);
            int32_t iir = g_rev[vIIR], wall = g_rev[vWALL];

            int32_t lsame = Mul(lin + Mul(RevRead(dLSAME), wall) - RevRead(mLSAME, -1), iir) + RevRead(mLSAME, -1);
            int32_t rsame = Mul(rin + Mul(RevRead(dRSAME), wall) - RevRead(mRSAME, -1), iir) + RevRead(mRSAME, -1);
            int32_t ldiff = Mul(lin + Mul(RevRead(dRDIFF), wall) - RevRead(mLDIFF, -1), iir) + RevRead(mLDIFF, -1);
            int32_t rdiff = Mul(rin + Mul(RevRead(dLDIFF), wall) - RevRead(mRDIFF, -1), iir) + RevRead(mRDIFF, -1);
            RevWrite(mLSAME, lsame);
            RevWrite(mRSAME, rsame);
            RevWrite(mLDIFF, ldiff);
            RevWrite(mRDIFF, rdiff);

            int32_t l = Mul(g_rev[vCOMB1], RevRead(mLCOMB1)) + Mul(g_rev[vCOMB2], RevRead(mLCOMB2)) + Mul(g_rev[vCOMB3], RevRead(mLCOMB3)) + Mul(g_rev[vCOMB4], RevRead(mLCOMB4));
            int32_t r = Mul(g_rev[vCOMB1], RevRead(mRCOMB1)) + Mul(g_rev[vCOMB2], RevRead(mRCOMB2)) + Mul(g_rev[vCOMB3], RevRead(mRCOMB3)) + Mul(g_rev[vCOMB4], RevRead(mRCOMB4));

            int32_t apf1 = int32_t(uint16_t(g_rev[dAPF1])) * 4, apf2 = int32_t(uint16_t(g_rev[dAPF2])) * 4;
            int32_t lApf1 = RevRead(mLAPF1, -apf1), rApf1 = RevRead(mRAPF1, -apf1);
            l = l - Mul(g_rev[vAPF1], lApf1);
            r = r - Mul(g_rev[vAPF1], rApf1);
            RevWrite(mLAPF1, l);
            RevWrite(mRAPF1, r);
            l = Mul(l, g_rev[vAPF1]) + lApf1;
            r = Mul(r, g_rev[vAPF1]) + rApf1;

            int32_t lApf2 = RevRead(mLAPF2, -apf2), rApf2 = RevRead(mRAPF2, -apf2);
            l = l - Mul(g_rev[vAPF2], lApf2);
            r = r - Mul(g_rev[vAPF2], rApf2);
            RevWrite(mLAPF2, l);
            RevWrite(mRAPF2, r);
            l = Mul(l, g_rev[vAPF2]) + lApf2;
            r = Mul(r, g_rev[vAPF2]) + rApf2;

            outL = std::clamp(Mul(l, g_revOutL), -32768, 32767);
            outR = std::clamp(Mul(r, g_revOutR), -32768, 32767);

            g_reverbPos = RevAddr(1);
        }

        void Capture(uint32_t baseHalfword, int16_t value)
        {
            uint32_t a = baseHalfword + (g_captureIndex & 0x1FF);
            g_ram16[a] = uint16_t(value);
            CheckIrq(a);
        }

        // One 44.1 kHz output sample.
        void Tick(int16_t cdL, int16_t cdR, int16_t* out)
        {
            int32_t sumL = 0, sumR = 0, revL = 0, revR = 0;
            int16_t noise = (g_non != 0) ? NextNoise() : 0;
            for (int i = 0; i < 24; i++)
            {
                Voice& v = g_v[i];
                if (v.phase == Phase::Off)
                {
                    v.lastOut = 0;
                    continue;
                }
                if (!v.blockLoaded)
                    DecodeBlock(v);
                int index = int(v.counter >> 12);
                int16_t sample = ((g_non >> i) & 1) ? noise : Interpolate(v, index);
                Envelope(v);
                int32_t s = (sample * v.level) >> 15;
                v.lastOut = int16_t(s);
                int32_t l = (s * VolumeOf(v.volL)) >> 15, r = (s * VolumeOf(v.volR)) >> 15;
                v.outL = l;
                v.outR = r;
                sumL += l;
                sumR += r;
                if ((g_eon >> i) & 1)
                {
                    revL += l;
                    revR += r;
                }
                if (i == 1)
                    Capture(0x400, int16_t(std::clamp(s, -32768, 32767)));
                if (i == 3)
                    Capture(0x600, int16_t(std::clamp(s, -32768, 32767)));

                // Advance the pitch counter.
                int32_t step = v.pitch;
                if (i > 0 && ((g_pmon >> i) & 1))
                    step = (step * (int32_t(g_v[i - 1].lastOut) + 0x8000)) >> 15;
                step = std::min(step, 0x3FFF);
                v.counter += uint32_t(step);
                while ((v.counter >> 12) >= 28)
                {
                    v.counter -= 28 << 12;
                    v.history[1] = v.block[25];
                    v.history[2] = v.block[26];
                    v.history[3] = v.block[27];
                    EndOfBlock(v, i);
                    DecodeBlock(v);
                }
            }

            // CD audio.
            int32_t cdl = 0, cdr = 0;
            if (g_spucnt & 1)
            {
                cdl = (cdL * int32_t(g_cdVolL)) >> 15;
                cdr = (cdR * int32_t(g_cdVolR)) >> 15;
                sumL += cdl;
                sumR += cdr;
                if (g_spucnt & 4)
                {
                    revL += cdl;
                    revR += cdr;
                }
            }
            Capture(0x000, cdL);
            Capture(0x200, cdR);
            g_captureIndex++;

            // Reverb at half rate, held in between.
            g_revInL += revL;
            g_revInR += revR;
            if (g_revOdd)
            {
                int32_t ol = 0, orr = 0;
                if (g_options.reverb)
                    Reverb(g_revInL / 2, g_revInR / 2, ol, orr);
                else if (g_spucnt & 0x80)
                    g_reverbPos = RevAddr(1);
                g_revOutPrev[0] = g_revOutLast[0];
                g_revOutPrev[1] = g_revOutLast[1];
                g_revOutLast[0] = ol;
                g_revOutLast[1] = orr;
                g_revInL = g_revInR = 0;
            }
            int32_t rl = g_revOdd ? g_revOutLast[0] : (g_revOutLast[0] + g_revOutPrev[0]) / 2;
            int32_t rr = g_revOdd ? g_revOutLast[1] : (g_revOutLast[1] + g_revOutPrev[1]) / 2;
            g_revOdd = !g_revOdd;
            if (g_spucnt & 0x80)
            {
                sumL += rl;
                sumR += rr;
            }

            sumL = std::clamp(sumL, -32768, 32767);
            sumR = std::clamp(sumR, -32768, 32767);
            int32_t l = (sumL * VolumeOf(g_mainL)) >> 15, r = (sumR * VolumeOf(g_mainR)) >> 15;
            if (!(g_spucnt & 0x4000) || !(g_spucnt & 0x8000))
                l = r = 0;
            float vol = g_options.volume;
            out[0] = int16_t(std::clamp(int(l * vol), -32768, 32767));
            out[1] = int16_t(std::clamp(int(r * vol), -32768, 32767));
        }

        constexpr int BATCH = 32;
        constexpr int64_t CYCLES_PER_SAMPLE = 768; // 33.8688 MHz / 44.1 kHz

        void OnBatch(int64_t late)
        {
            int16_t cd[BATCH * 2];
            int16_t out[BATCH * 2];
            CdGetAudio(cd, BATCH);
            for (int i = 0; i < BATCH; i++)
                Tick(cd[i * 2], cd[i * 2 + 1], &out[i * 2]);
            if (g_output)
                g_output(out, BATCH);
            SchedSet(EV_SPU, std::max<int64_t>(1, BATCH * CYCLES_PER_SAMPLE - late), OnBatch);
        }

        void TransferWrite(uint16_t v)
        {
            uint32_t a = g_transferAddress & (SPU_RAM_WORDS - 1);
            CheckIrq(a);
            g_ram16[a] = v;
            g_transferAddress = (a + 1) & (SPU_RAM_WORDS - 1);
        }
    }

    uint16_t SpuRead(uint32_t o)
    {
        o &= 0x3FE;
        if (o < 0x180)
        {
            int i = int(o >> 4);
            switch (o & 0xF)
            {
            case 0xC: return uint16_t(g_v[i].level);
            default: return g_regs[o >> 1];
            }
        }
        switch (o)
        {
        case 0x19C: return uint16_t(g_endx);
        case 0x19E: return uint16_t(g_endx >> 16);
        case 0x1A6: return uint16_t(g_transferAddress >> 2);
        case 0x1AA: return g_spucnt;
        case 0x1AC: return g_transferControl;
        case 0x1AE:
        {
            uint16_t s = uint16_t((g_spucnt & 0x3F) | (g_spustat & 0x40));
            if (g_captureIndex & 0x100)
                s |= 0x800;
            return s;
        }
        }
        if (o >= 0x200 && o < 0x260)
        {
            int i = int((o - 0x200) >> 2);
            return uint16_t(((o & 2) ? g_v[i].outR : g_v[i].outL));
        }
        return g_regs[o >> 1];
    }

    void SpuWrite(uint32_t o, uint16_t v)
    {
        o &= 0x3FE;
        g_regs[o >> 1] = v;
        if (o < 0x180)
        {
            Voice& voice = g_v[o >> 4];
            switch (o & 0xF)
            {
            case 0x0: voice.volL = int16_t(v); break;
            case 0x2: voice.volR = int16_t(v); break;
            case 0x4: voice.pitch = v; break;
            case 0x6: voice.start = uint32_t(v) * 4; break;
            case 0x8: voice.adsrLo = v; break;
            case 0xA: voice.adsrHi = v; break;
            case 0xC: voice.level = int16_t(v); break;
            case 0xE: voice.repeat = uint32_t(v) * 4; voice.repeatSet = true; break;
            }
            return;
        }
        if (o >= 0x1C0 && o < 0x200)
        {
            g_rev[(o - 0x1C0) >> 1] = int16_t(v);
            return;
        }
        switch (o)
        {
        case 0x180: g_mainL = int16_t(v); break;
        case 0x182: g_mainR = int16_t(v); break;
        case 0x184: g_revOutL = int16_t(v); break;
        case 0x186: g_revOutR = int16_t(v); break;
        case 0x188: for (int i = 0; i < 16; i++) if (v & (1 << i)) KeyOn(i); break;
        case 0x18A: for (int i = 0; i < 8; i++) if (v & (1 << i)) KeyOn(16 + i); break;
        case 0x18C: for (int i = 0; i < 16; i++) if (v & (1 << i)) KeyOff(i); break;
        case 0x18E: for (int i = 0; i < 8; i++) if (v & (1 << i)) KeyOff(16 + i); break;
        case 0x190: g_pmon = (g_pmon & 0xFFFF0000) | v; break;
        case 0x192: g_pmon = (g_pmon & 0xFFFF) | uint32_t(v) << 16; break;
        case 0x194: g_non = (g_non & 0xFFFF0000) | v; break;
        case 0x196: g_non = (g_non & 0xFFFF) | uint32_t(v) << 16; break;
        case 0x198: g_eon = (g_eon & 0xFFFF0000) | v; break;
        case 0x19A: g_eon = (g_eon & 0xFFFF) | uint32_t(v) << 16; break;
        case 0x1A2: g_reverbBase = uint32_t(v) * 4; g_reverbPos = g_reverbBase; break;
        case 0x1A4: g_irqAddress = uint32_t(v) * 4; break;
        case 0x1A6: g_transferAddress = uint32_t(v) * 4; break;
        case 0x1A8: TransferWrite(v); break;
        case 0x1AA:
            g_spucnt = v;
            if (!(v & 0x40))
                g_spustat &= ~0x40;
            break;
        case 0x1AC: g_transferControl = v; break;
        case 0x1B0: g_cdVolL = int16_t(v); break;
        case 0x1B2: g_cdVolR = int16_t(v); break;
        case 0x1B4: g_extVolL = int16_t(v); break;
        case 0x1B6: g_extVolR = int16_t(v); break;
        default: break;
        }
    }

    void SpuDmaWrite(const uint16_t* data, uint32_t count)
    {
        for (uint32_t i = 0; i < count; i++)
            TransferWrite(data[i]);
    }

    void SpuDmaRead(uint16_t* data, uint32_t count)
    {
        for (uint32_t i = 0; i < count; i++)
        {
            uint32_t a = g_transferAddress & (SPU_RAM_WORDS - 1);
            CheckIrq(a);
            data[i] = g_ram16[a];
            g_transferAddress = (a + 1) & (SPU_RAM_WORDS - 1);
        }
    }

    void SpuStart()
    {
        SchedSet(EV_SPU, BATCH * CYCLES_PER_SAMPLE, OnBatch);
    }
}

namespace psx::spu
{
    using namespace psx::hw;

    void SetOutput(OutputFn fn) { g_output = fn; }

    void RenderNotes(const Note* notes, int count, int frames, std::vector<int16_t>& out)
    {
        std::vector<int32_t> mix(size_t(std::max(frames, 0)) * 2, 0);
        g_rendering = true;
        for (int n = 0; n < count; n++)
        {
            const Note& note = notes[n];
            Voice v{};
            v.start = (note.start / 2) & (SPU_RAM_WORDS - 1);
            v.current = v.start;
            v.pitch = note.pitch;
            v.adsrLo = note.adsrLo;
            v.adsrHi = note.adsrHi;
            v.volL = note.volL;
            v.volR = note.volR;
            v.phase = Phase::Attack;
            for (int t = std::max(0, note.delay), played = 0; t < frames && v.phase != Phase::Off; t++, played++)
            {
                if (played == note.length && v.phase != Phase::Release)
                {
                    v.phase = Phase::Release;
                    v.envCounter = 0;
                }
                if (!v.blockLoaded)
                    DecodeBlock(v);
                int16_t sample = Interpolate(v, int(v.counter >> 12));
                Envelope(v);
                int32_t x = (sample * v.level) >> 15;
                mix[size_t(t) * 2] += (x * VolumeOf(v.volL)) >> 15;
                mix[size_t(t) * 2 + 1] += (x * VolumeOf(v.volR)) >> 15;
                v.counter += uint32_t(std::min<int32_t>(v.pitch, 0x3FFF));
                while ((v.counter >> 12) >= 28)
                {
                    v.counter -= 28 << 12;
                    v.history[1] = v.block[25];
                    v.history[2] = v.block[26];
                    v.history[3] = v.block[27];
                    EndOfBlock(v, 0);
                    DecodeBlock(v);
                }
            }
        }
        g_rendering = false;
        // As the console's main volume and the player's volume setting would play it.
        float gainL = float(VolumeOf(g_mainL)) / 32768.0f * g_options.volume, gainR = float(VolumeOf(g_mainR)) / 32768.0f * g_options.volume;
        out.resize(mix.size());
        for (size_t i = 0; i < mix.size(); i++)
            out[i] = int16_t(std::clamp(int(mix[i] * ((i & 1) ? gainR : gainL)), -32768, 32767));
    }

    void Reset()
    {
        BuildGauss();
        memset(g_ram16, 0, sizeof(g_ram16));
        memset(g_regs, 0, sizeof(g_regs));
        for (Voice& v : g_v)
            v = Voice{};
        g_spucnt = g_spustat = 0;
        g_mainL = g_mainR = g_revOutL = g_revOutR = g_cdVolL = g_cdVolR = 0;
        g_pmon = g_non = g_eon = g_endx = 0;
        g_reverbBase = g_reverbPos = 0;
        g_irqAddress = g_transferAddress = 0;
        memset(g_rev, 0, sizeof(g_rev));
        g_noiseTimer = 0;
        g_noiseLevel = 1;
        g_captureIndex = 0;
    }
}

namespace psx::hw
{
    void SpuState(state::Stream& s)
    {
        s.Section(state::Tag("SPU "));
        SchedHandler(EV_SPU, OnBatch);
        s.Bytes(g_ram16, sizeof(g_ram16));
        s.Do(g_regs);
        s.Do(g_v);
        s.Do(g_spucnt);
        s.Do(g_spustat);
        s.Do(g_mainL);
        s.Do(g_mainR);
        s.Do(g_revOutL);
        s.Do(g_revOutR);
        s.Do(g_cdVolL);
        s.Do(g_cdVolR);
        s.Do(g_extVolL);
        s.Do(g_extVolR);
        s.Do(g_pmon);
        s.Do(g_non);
        s.Do(g_eon);
        s.Do(g_endx);
        s.Do(g_reverbBase);
        s.Do(g_reverbPos);
        s.Do(g_irqAddress);
        s.Do(g_transferAddress);
        s.Do(g_transferControl);
        s.Do(g_rev);
        s.Do(g_noiseTimer);
        s.Do(g_noiseLevel);
        s.Do(g_captureIndex);
        s.Do(g_revInL);
        s.Do(g_revInR);
        s.Do(g_revOutLast);
        s.Do(g_revOutPrev);
        s.Do(g_revOdd);
    }
}
