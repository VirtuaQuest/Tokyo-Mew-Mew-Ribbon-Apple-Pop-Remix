// GTE, after the documented behaviour of the hardware (nocash's psx-spx): 44 bit MAC accumulators, saturation
// flags, the FIFOs and the UNR divider.
#include "state.h"
#include "gte.h"
#include <algorithm>
#include <cstring>

namespace psx::gte
{
    float g_widescreenScale = 1.0f;

    namespace
    {
        struct Vec3s { int16_t x, y, z; };

        // Data registers.
        Vec3s V[3];
        uint8_t RGBC[4];
        uint16_t OTZ;
        int16_t IR[4]; // IR0..IR3
        int16_t SXY[3][2];
        uint16_t SZ[4];
        uint8_t RGB[3][4]; // Color FIFO.
        uint32_t RES1;
        int32_t MAC[4];
        uint32_t LZCS;
        uint32_t LZCR;

        // Control registers.
        int16_t RT[3][3];
        int32_t TR[3];
        int16_t LLM[3][3];
        int32_t BK[3];
        int16_t LCM[3][3];
        int32_t FC[3];
        int32_t OFX, OFY;
        uint16_t H;
        int16_t DQA;
        int32_t DQB;
        int16_t ZSF3, ZSF4;
        uint32_t FLAG;

        uint8_t g_unr[0x101];

        int g_sf;  // Shift: 0 or 12.
        bool g_lm; // Lower limit of IR saturation is 0.

        uint32_t CountLeading(uint32_t v)
        {
            // Leading zeros of a positive value, leading ones of a negative one.
            if (int32_t(v) < 0)
                v = ~v;
            if (v == 0)
                return 32;
            unsigned long index;
            _BitScanReverse(&index, v);
            return 31 - index;
        }

        void InitUnr()
        {
            for (int i = 0; i < 0x101; i++)
                g_unr[i] = uint8_t(std::max(0, (0x40000 / (i + 0x100) + 1) / 2 - 0x101));
        }

        // Checks a value against the 44 bit range of MAC1..3 and wraps it to 44 bits.
        int64_t A(int i, int64_t v)
        {
            if (v > 0x7FFFFFFFFFFLL)
                FLAG |= 1u << (31 - i);
            else if (v < -0x80000000000LL)
                FLAG |= 1u << (28 - i);
            return (v << 20) >> 20;
        }

        void SetMac(int i, int64_t v)
        {
            // i = 1..3, v already the 44 bit sum, shifted by sf.
            MAC[i] = int32_t(v >> g_sf);
        }

        int16_t LmB(int i, int32_t v, bool lm)
        {
            int32_t lo = lm ? 0 : -0x8000;
            if (v < lo)
            {
                FLAG |= 1u << (25 - i);
                return int16_t(lo);
            }
            if (v > 0x7FFF)
            {
                FLAG |= 1u << (25 - i);
                return 0x7FFF;
            }
            return int16_t(v);
        }

        // IR3 of RTPS/RTPT: the flag is checked on MAC3 >> 12 whatever sf is.
        int16_t LmB3Sf(int64_t value, bool lm)
        {
            int32_t valueSf = int32_t(value >> g_sf);
            int32_t value12 = int32_t(value >> 12);
            int32_t lo = lm ? 0 : -0x8000;
            if (value12 < -0x8000 || value12 > 0x7FFF)
                FLAG |= 1u << 22;
            return int16_t(std::clamp(valueSf, lo, 0x7FFF));
        }

        uint8_t LmC(int i, int32_t v)
        {
            if (v < 0)
            {
                FLAG |= 1u << (21 - i);
                return 0;
            }
            if (v > 0xFF)
            {
                FLAG |= 1u << (21 - i);
                return 0xFF;
            }
            return uint8_t(v);
        }

        uint16_t LmD(int64_t v)
        {
            if (v < 0)
            {
                FLAG |= 1u << 18;
                return 0;
            }
            if (v > 0xFFFF)
            {
                FLAG |= 1u << 18;
                return 0xFFFF;
            }
            return uint16_t(v);
        }

        int64_t F(int64_t v)
        {
            if (v > 0x7FFFFFFFLL)
                FLAG |= 1u << 16;
            else if (v < -0x80000000LL)
                FLAG |= 1u << 15;
            return v;
        }

        int16_t LmG(int i, int64_t v)
        {
            if (v < -0x400)
            {
                FLAG |= 1u << (14 - i);
                return -0x400;
            }
            if (v > 0x3FF)
            {
                FLAG |= 1u << (14 - i);
                return 0x3FF;
            }
            return int16_t(v);
        }

        int16_t LmH(int64_t v)
        {
            if (v < 0)
            {
                FLAG |= 1u << 12;
                return 0;
            }
            if (v > 0x1000)
            {
                FLAG |= 1u << 12;
                return 0x1000;
            }
            return int16_t(v);
        }

        uint32_t Divide(uint16_t h, uint16_t sz)
        {
            if (h < sz * 2)
            {
                uint32_t z = CountLeading(sz) - 16;
                uint32_t n = uint32_t(h) << z;
                uint32_t d = uint32_t(sz) << z;
                uint32_t u = g_unr[(d - 0x7FC0) >> 7] + 0x101;
                d = (0x2000080 - d * u) >> 8;
                d = (0x0000080 + d * u) >> 8;
                uint64_t r = (uint64_t(n) * d + 0x8000) >> 16;
                return uint32_t(std::min<uint64_t>(r, 0x1FFFF));
            }
            FLAG |= 1u << 17;
            return 0x1FFFF;
        }

        void PushSz(uint16_t z)
        {
            SZ[0] = SZ[1];
            SZ[1] = SZ[2];
            SZ[2] = SZ[3];
            SZ[3] = z;
        }

        void PushSxy(int16_t x, int16_t y)
        {
            SXY[0][0] = SXY[1][0];
            SXY[0][1] = SXY[1][1];
            SXY[1][0] = SXY[2][0];
            SXY[1][1] = SXY[2][1];
            SXY[2][0] = x;
            SXY[2][1] = y;
        }

        void PushColor()
        {
            memcpy(RGB[0], RGB[1], 4);
            memcpy(RGB[1], RGB[2], 4);
            RGB[2][0] = LmC(0, MAC[1] >> 4);
            RGB[2][1] = LmC(1, MAC[2] >> 4);
            RGB[2][2] = LmC(2, MAC[3] >> 4);
            RGB[2][3] = RGBC[3];
        }

        void SetIrFromMac(bool lm)
        {
            IR[1] = LmB(0, MAC[1], lm);
            IR[2] = LmB(1, MAC[2], lm);
            IR[3] = LmB(2, MAC[3], lm);
        }

        // MAC = (T*0x1000 + M*v) >> sf, the 44 bit checks done after each step.
        void MatrixMultiply(const int16_t m[3][3], const int16_t v[3], const int32_t t[3], bool lm)
        {
            for (int i = 0; i < 3; i++)
            {
                int64_t acc = int64_t(t[i]) << 12;
                acc = A(i, acc + int64_t(m[i][0]) * v[0]);
                acc = A(i, acc + int64_t(m[i][1]) * v[1]);
                acc = A(i, acc + int64_t(m[i][2]) * v[2]);
                SetMac(i + 1, acc);
            }
            SetIrFromMac(lm);
        }

        void Rtp(int n, bool last)
        {
            const int16_t v[3] = { V[n].x, V[n].y, V[n].z };
            int64_t mac3 = 0;
            for (int i = 0; i < 3; i++)
            {
                int64_t acc = int64_t(TR[i]) << 12;
                acc = A(i, acc + int64_t(RT[i][0]) * v[0]);
                acc = A(i, acc + int64_t(RT[i][1]) * v[1]);
                acc = A(i, acc + int64_t(RT[i][2]) * v[2]);
                SetMac(i + 1, acc);
                if (i == 2)
                    mac3 = acc;
            }
            IR[1] = LmB(0, MAC[1], g_lm);
            IR[2] = LmB(1, MAC[2], g_lm);
            IR[3] = LmB3Sf(mac3, g_lm);
            PushSz(LmD(mac3 >> 12));
            int64_t div = Divide(H, SZ[3]);
            int64_t x = div * IR[1];
            if (g_widescreenScale != 1.0f)
                x = int64_t(double(x) * g_widescreenScale);
            int64_t sx = F(x + OFX) >> 16;
            int64_t sy = F(div * IR[2] + OFY) >> 16;
            PushSxy(LmG(0, sx), LmG(1, sy));
            if (last)
            {
                int64_t m0 = F(div * DQA + DQB);
                MAC[0] = int32_t(m0);
                IR[0] = LmH(m0 >> 12);
            }
        }

        // Interpolates MAC1..3 towards the far color by IR0 (the second half of DPCS, NCDS and the like).
        // MAC1..3 hold the unshifted color (color * IR SHL 4, or color SHL 16).
        void InterpolateFrom(const int64_t mac[3])
        {
            int16_t ir[3];
            for (int i = 0; i < 3; i++)
                ir[i] = LmB(i, int32_t(A(i, (int64_t(FC[i]) << 12) - mac[i]) >> g_sf), false);
            for (int i = 0; i < 3; i++)
                SetMac(i + 1, A(i, int64_t(ir[i]) * IR[0] + mac[i]));
        }

        void InterpolateFarColor()
        {
            const int64_t mac[3] = { MAC[1], MAC[2], MAC[3] };
            InterpolateFrom(mac);
        }

        void NormalToLight(int n)
        {
            const int16_t v[3] = { V[n].x, V[n].y, V[n].z };
            const int32_t zero[3] = { 0, 0, 0 };
            MatrixMultiply(LLM, v, zero, g_lm);
            const int16_t ir[3] = { IR[1], IR[2], IR[3] };
            MatrixMultiply(LCM, ir, BK, g_lm);
        }

        void ColorTimesIr()
        {
            for (int i = 0; i < 3; i++)
            {
                int64_t acc = A(i, (int64_t(RGBC[i]) * IR[i + 1]) << 4);
                MAC[i + 1] = int32_t(acc);
            }
        }

        void ShiftMac()
        {
            for (int i = 1; i <= 3; i++)
                MAC[i] = int32_t(int64_t(MAC[i]) >> g_sf);
        }

        void Ncds(int n)
        {
            NormalToLight(n);
            ColorTimesIr();
            InterpolateFarColor();
            PushColor();
            SetIrFromMac(g_lm);
        }

        void Nccs(int n)
        {
            NormalToLight(n);
            ColorTimesIr();
            ShiftMac();
            PushColor();
            SetIrFromMac(g_lm);
        }

        void Ncs(int n)
        {
            NormalToLight(n);
            PushColor();
            SetIrFromMac(g_lm);
        }

        void Dpcs(const uint8_t color[4])
        {
            const int64_t mac[3] = { int64_t(color[0]) << 16, int64_t(color[1]) << 16, int64_t(color[2]) << 16 };
            InterpolateFrom(mac);
            PushColor();
            SetIrFromMac(g_lm);
        }
    }

    void Reset()
    {
        InitUnr();
        memset(V, 0, sizeof(V));
        memset(RGBC, 0, sizeof(RGBC));
        OTZ = 0;
        memset(IR, 0, sizeof(IR));
        memset(SXY, 0, sizeof(SXY));
        memset(SZ, 0, sizeof(SZ));
        memset(RGB, 0, sizeof(RGB));
        RES1 = 0;
        memset(MAC, 0, sizeof(MAC));
        LZCS = 0;
        LZCR = 32;
        memset(RT, 0, sizeof(RT));
        memset(TR, 0, sizeof(TR));
        memset(LLM, 0, sizeof(LLM));
        memset(BK, 0, sizeof(BK));
        memset(LCM, 0, sizeof(LCM));
        memset(FC, 0, sizeof(FC));
        OFX = OFY = 0;
        H = 0;
        DQA = 0;
        DQB = 0;
        ZSF3 = ZSF4 = 0;
        FLAG = 0;
    }

    static uint32_t Pack16(int16_t lo, int16_t hi) { return uint16_t(lo) | uint32_t(uint16_t(hi)) << 16; }

    uint32_t ReadData(int reg)
    {
        switch (reg)
        {
        case 0: return Pack16(V[0].x, V[0].y);
        case 1: return uint32_t(int32_t(V[0].z));
        case 2: return Pack16(V[1].x, V[1].y);
        case 3: return uint32_t(int32_t(V[1].z));
        case 4: return Pack16(V[2].x, V[2].y);
        case 5: return uint32_t(int32_t(V[2].z));
        case 6: return RGBC[0] | RGBC[1] << 8 | RGBC[2] << 16 | uint32_t(RGBC[3]) << 24;
        case 7: return OTZ;
        case 8: case 9: case 10: case 11: return uint32_t(int32_t(IR[reg - 8]));
        case 12: case 13: case 14: return Pack16(SXY[reg - 12][0], SXY[reg - 12][1]);
        case 15: return Pack16(SXY[2][0], SXY[2][1]);
        case 16: case 17: case 18: case 19: return SZ[reg - 16];
        case 20: case 21: case 22: return RGB[reg - 20][0] | RGB[reg - 20][1] << 8 | RGB[reg - 20][2] << 16 | uint32_t(RGB[reg - 20][3]) << 24;
        case 23: return RES1;
        case 24: case 25: case 26: case 27: return uint32_t(MAC[reg - 24]);
        case 28: case 29:
        {
            auto c = [](int16_t ir) { return uint32_t(std::clamp(ir / 0x80, 0, 0x1F)); };
            return c(IR[1]) | c(IR[2]) << 5 | c(IR[3]) << 10;
        }
        case 30: return LZCS;
        case 31: return LZCR;
        }
        return 0;
    }

    void WriteData(int reg, uint32_t v)
    {
        switch (reg)
        {
        case 0: V[0].x = int16_t(v); V[0].y = int16_t(v >> 16); break;
        case 1: V[0].z = int16_t(v); break;
        case 2: V[1].x = int16_t(v); V[1].y = int16_t(v >> 16); break;
        case 3: V[1].z = int16_t(v); break;
        case 4: V[2].x = int16_t(v); V[2].y = int16_t(v >> 16); break;
        case 5: V[2].z = int16_t(v); break;
        case 6: RGBC[0] = uint8_t(v); RGBC[1] = uint8_t(v >> 8); RGBC[2] = uint8_t(v >> 16); RGBC[3] = uint8_t(v >> 24); break;
        case 7: OTZ = uint16_t(v); break;
        case 8: case 9: case 10: case 11: IR[reg - 8] = int16_t(v); break;
        case 12: case 13: case 14: SXY[reg - 12][0] = int16_t(v); SXY[reg - 12][1] = int16_t(v >> 16); break;
        case 15: PushSxy(int16_t(v), int16_t(v >> 16)); break;
        case 16: case 17: case 18: case 19: SZ[reg - 16] = uint16_t(v); break;
        case 20: case 21: case 22:
            RGB[reg - 20][0] = uint8_t(v); RGB[reg - 20][1] = uint8_t(v >> 8); RGB[reg - 20][2] = uint8_t(v >> 16); RGB[reg - 20][3] = uint8_t(v >> 24);
            break;
        case 23: RES1 = v; break;
        case 24: case 25: case 26: case 27: MAC[reg - 24] = int32_t(v); break;
        case 28:
            IR[1] = int16_t((v & 0x1F) * 0x80);
            IR[2] = int16_t(((v >> 5) & 0x1F) * 0x80);
            IR[3] = int16_t(((v >> 10) & 0x1F) * 0x80);
            break;
        case 29: break;
        case 30: LZCS = v; LZCR = CountLeading(v); break;
        case 31: break;
        }
    }

    uint32_t ReadControl(int reg)
    {
        switch (reg)
        {
        case 0: return Pack16(RT[0][0], RT[0][1]);
        case 1: return Pack16(RT[0][2], RT[1][0]);
        case 2: return Pack16(RT[1][1], RT[1][2]);
        case 3: return Pack16(RT[2][0], RT[2][1]);
        case 4: return uint32_t(int32_t(RT[2][2]));
        case 5: case 6: case 7: return uint32_t(TR[reg - 5]);
        case 8: return Pack16(LLM[0][0], LLM[0][1]);
        case 9: return Pack16(LLM[0][2], LLM[1][0]);
        case 10: return Pack16(LLM[1][1], LLM[1][2]);
        case 11: return Pack16(LLM[2][0], LLM[2][1]);
        case 12: return uint32_t(int32_t(LLM[2][2]));
        case 13: case 14: case 15: return uint32_t(BK[reg - 13]);
        case 16: return Pack16(LCM[0][0], LCM[0][1]);
        case 17: return Pack16(LCM[0][2], LCM[1][0]);
        case 18: return Pack16(LCM[1][1], LCM[1][2]);
        case 19: return Pack16(LCM[2][0], LCM[2][1]);
        case 20: return uint32_t(int32_t(LCM[2][2]));
        case 21: case 22: case 23: return uint32_t(FC[reg - 21]);
        case 24: return uint32_t(OFX);
        case 25: return uint32_t(OFY);
        case 26: return uint32_t(int32_t(int16_t(H))); // Reads back sign extended, a hardware quirk.
        case 27: return uint32_t(int32_t(DQA));
        case 28: return uint32_t(DQB);
        case 29: return uint32_t(int32_t(ZSF3));
        case 30: return uint32_t(int32_t(ZSF4));
        case 31: return FLAG;
        }
        return 0;
    }

    void WriteControl(int reg, uint32_t v)
    {
        int16_t lo = int16_t(v), hi = int16_t(v >> 16);
        switch (reg)
        {
        case 0: RT[0][0] = lo; RT[0][1] = hi; break;
        case 1: RT[0][2] = lo; RT[1][0] = hi; break;
        case 2: RT[1][1] = lo; RT[1][2] = hi; break;
        case 3: RT[2][0] = lo; RT[2][1] = hi; break;
        case 4: RT[2][2] = lo; break;
        case 5: case 6: case 7: TR[reg - 5] = int32_t(v); break;
        case 8: LLM[0][0] = lo; LLM[0][1] = hi; break;
        case 9: LLM[0][2] = lo; LLM[1][0] = hi; break;
        case 10: LLM[1][1] = lo; LLM[1][2] = hi; break;
        case 11: LLM[2][0] = lo; LLM[2][1] = hi; break;
        case 12: LLM[2][2] = lo; break;
        case 13: case 14: case 15: BK[reg - 13] = int32_t(v); break;
        case 16: LCM[0][0] = lo; LCM[0][1] = hi; break;
        case 17: LCM[0][2] = lo; LCM[1][0] = hi; break;
        case 18: LCM[1][1] = lo; LCM[1][2] = hi; break;
        case 19: LCM[2][0] = lo; LCM[2][1] = hi; break;
        case 20: LCM[2][2] = lo; break;
        case 21: case 22: case 23: FC[reg - 21] = int32_t(v); break;
        case 24: OFX = int32_t(v); break;
        case 25: OFY = int32_t(v); break;
        case 26: H = uint16_t(v); break;
        case 27: DQA = lo; break;
        case 28: DQB = int32_t(v); break;
        case 29: ZSF3 = lo; break;
        case 30: ZSF4 = lo; break;
        case 31:
            FLAG = v & 0x7FFFF000;
            if (FLAG & 0x7F87E000)
                FLAG |= 0x80000000;
            break;
        }
    }

    void Execute(uint32_t instr)
    {
        FLAG = 0;
        g_sf = (instr & (1 << 19)) ? 12 : 0;
        g_lm = (instr & (1 << 10)) != 0;
        int op = instr & 0x3F;

        switch (op)
        {
        case 0x01: // RTPS
            Rtp(0, true);
            break;
        case 0x30: // RTPT
            Rtp(0, false);
            Rtp(1, false);
            Rtp(2, true);
            break;
        case 0x06: // NCLIP
        {
            int64_t v = int64_t(SXY[0][0]) * SXY[1][1] + int64_t(SXY[1][0]) * SXY[2][1] + int64_t(SXY[2][0]) * SXY[0][1] -
                        int64_t(SXY[0][0]) * SXY[2][1] - int64_t(SXY[1][0]) * SXY[0][1] - int64_t(SXY[2][0]) * SXY[1][1];
            MAC[0] = int32_t(F(v));
            break;
        }
        case 0x0C: // OP
        {
            int64_t d1 = RT[0][0], d2 = RT[1][1], d3 = RT[2][2];
            SetMac(1, A(0, IR[3] * d2 - IR[2] * d3));
            SetMac(2, A(1, IR[1] * d3 - IR[3] * d1));
            SetMac(3, A(2, IR[2] * d1 - IR[1] * d2));
            SetIrFromMac(g_lm);
            break;
        }
        case 0x10: // DPCS
            Dpcs(RGBC);
            break;
        case 0x11: // INTPL
        {
            const int64_t mac[3] = { int64_t(IR[1]) << 12, int64_t(IR[2]) << 12, int64_t(IR[3]) << 12 };
            InterpolateFrom(mac);
            PushColor();
            SetIrFromMac(g_lm);
            break;
        }
        case 0x12: // MVMVA
        {
            int mx = (instr >> 17) & 3, vi = (instr >> 15) & 3, cv = (instr >> 13) & 3;
            int16_t m[3][3];
            if (mx == 0)
                memcpy(m, RT, sizeof(m));
            else if (mx == 1)
                memcpy(m, LLM, sizeof(m));
            else if (mx == 2)
                memcpy(m, LCM, sizeof(m));
            else
            {
                // The undefined matrix: what the hardware happens to read.
                int16_t r = int16_t(RGBC[0] << 4);
                m[0][0] = int16_t(-r); m[0][1] = r; m[0][2] = IR[0];
                m[1][0] = m[1][1] = m[1][2] = RT[0][2];
                m[2][0] = m[2][1] = m[2][2] = RT[1][1];
            }
            int16_t v[3];
            if (vi == 3)
            {
                v[0] = IR[1]; v[1] = IR[2]; v[2] = IR[3];
            }
            else
            {
                v[0] = V[vi].x; v[1] = V[vi].y; v[2] = V[vi].z;
            }
            int32_t t[3] = { 0, 0, 0 };
            if (cv == 0)
                memcpy(t, TR, sizeof(t));
            else if (cv == 1)
                memcpy(t, BK, sizeof(t));
            if (cv == 2)
            {
                // The far color bug: the first column only reaches the flags, the result is the other two.
                for (int i = 0; i < 3; i++)
                {
                    int64_t first = A(i, (int64_t(FC[i]) << 12) + int64_t(m[i][0]) * v[0]);
                    LmB(i, int32_t(first >> g_sf), false);
                    int64_t acc = A(i, int64_t(m[i][1]) * v[1]);
                    acc = A(i, acc + int64_t(m[i][2]) * v[2]);
                    SetMac(i + 1, acc);
                }
                SetIrFromMac(g_lm);
            }
            else
                MatrixMultiply(m, v, t, g_lm);
            break;
        }
        case 0x13: // NCDS
            Ncds(0);
            break;
        case 0x14: // CDP
        {
            const int16_t ir[3] = { IR[1], IR[2], IR[3] };
            MatrixMultiply(LCM, ir, BK, g_lm);
            ColorTimesIr();
            InterpolateFarColor();
            PushColor();
            SetIrFromMac(g_lm);
            break;
        }
        case 0x16: // NCDT
            Ncds(0);
            Ncds(1);
            Ncds(2);
            break;
        case 0x1B: // NCCS
            Nccs(0);
            break;
        case 0x1C: // CC
        {
            const int16_t ir[3] = { IR[1], IR[2], IR[3] };
            MatrixMultiply(LCM, ir, BK, g_lm);
            ColorTimesIr();
            ShiftMac();
            PushColor();
            SetIrFromMac(g_lm);
            break;
        }
        case 0x1E: // NCS
            Ncs(0);
            break;
        case 0x20: // NCT
            Ncs(0);
            Ncs(1);
            Ncs(2);
            break;
        case 0x28: // SQR
            for (int i = 0; i < 3; i++)
                SetMac(i + 1, A(i, int64_t(IR[i + 1]) * IR[i + 1]));
            SetIrFromMac(g_lm);
            break;
        case 0x29: // DCPL
            ColorTimesIr();
            InterpolateFarColor();
            PushColor();
            SetIrFromMac(g_lm);
            break;
        case 0x2A: // DPCT
            for (int n = 0; n < 3; n++)
            {
                uint8_t c[4];
                memcpy(c, RGB[0], 4);
                Dpcs(c);
            }
            break;
        case 0x2D: // AVSZ3
        {
            int64_t v = F(int64_t(ZSF3) * (int64_t(SZ[1]) + SZ[2] + SZ[3]));
            MAC[0] = int32_t(v);
            OTZ = LmD(v >> 12);
            break;
        }
        case 0x2E: // AVSZ4
        {
            int64_t v = F(int64_t(ZSF4) * (int64_t(SZ[0]) + SZ[1] + SZ[2] + SZ[3]));
            MAC[0] = int32_t(v);
            OTZ = LmD(v >> 12);
            break;
        }
        case 0x3D: // GPF
            for (int i = 0; i < 3; i++)
                SetMac(i + 1, A(i, int64_t(IR[i + 1]) * IR[0]));
            PushColor();
            SetIrFromMac(g_lm);
            break;
        case 0x3E: // GPL
            for (int i = 0; i < 3; i++)
                SetMac(i + 1, A(i, (int64_t(MAC[i + 1]) << g_sf) + int64_t(IR[i + 1]) * IR[0]));
            PushColor();
            SetIrFromMac(g_lm);
            break;
        case 0x3F: // NCCT
            Nccs(0);
            Nccs(1);
            Nccs(2);
            break;
        default:
            break;
        }

        if (FLAG & 0x7F87E000)
            FLAG |= 0x80000000;
    }

    void State(state::Stream& s)
    {
        s.Section(state::Tag("GTE "));
        s.Do(V);
        s.Do(RGBC);
        s.Do(OTZ);
        s.Do(IR);
        s.Do(SXY);
        s.Do(SZ);
        s.Do(RGB);
        s.Do(RES1);
        s.Do(MAC);
        s.Do(LZCS);
        s.Do(LZCR);
        s.Do(RT);
        s.Do(TR);
        s.Do(LLM);
        s.Do(BK);
        s.Do(LCM);
        s.Do(FC);
        s.Do(OFX);
        s.Do(OFY);
        s.Do(H);
        s.Do(DQA);
        s.Do(DQB);
        s.Do(ZSF3);
        s.Do(ZSF4);
        s.Do(FLAG);
        s.Do(g_sf);
        s.Do(g_lm);
    }
}
