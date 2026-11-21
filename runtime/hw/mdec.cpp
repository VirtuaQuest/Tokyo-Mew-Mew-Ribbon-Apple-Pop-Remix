// MDEC: run length decoding, dequantization, IDCT (with the table the game uploads) and YUV to RGB.
#include "../core/state.h"
#include "hw.h"
#include <algorithm>
#include <cstring>
#include <vector>

namespace psx::hw
{
    namespace
    {
        const uint8_t ZIGZAG[64] = {
            0, 1, 5, 6, 14, 15, 27, 28,
            2, 4, 7, 13, 16, 26, 29, 42,
            3, 8, 12, 17, 25, 30, 41, 43,
            9, 11, 18, 24, 31, 40, 44, 53,
            10, 19, 23, 32, 39, 45, 52, 54,
            20, 22, 33, 38, 46, 51, 55, 60,
            21, 34, 37, 47, 50, 56, 59, 61,
            35, 36, 48, 49, 57, 58, 62, 63,
        };
        uint8_t g_zagzig[64];

        uint8_t g_qtY[64], g_qtC[64];
        int16_t g_scale[64];

        // Command in progress.
        enum class Cmd { None, Decode, Quant, Scale } g_cmd;
        uint32_t g_cmdWord;
        uint32_t g_remaining; // Parameter words still expected.
        std::vector<uint16_t> g_in;
        std::vector<uint32_t> g_out;
        size_t g_outPos;
        bool g_dmaIn, g_dmaOut;
        int g_depth;      // 0: 4 bit, 1: 8 bit, 2: 24 bit, 3: 15 bit.
        bool g_signed, g_bit15;

        int32_t Signed10(uint32_t v) { return int32_t(v << 22) >> 22; }

        // Decodes one 8x8 block. Returns false when the input runs out.
        bool RlDecode(int16_t* blk, size_t& pos, const uint8_t* qt)
        {
            std::fill(blk, blk + 64, int16_t(0));
            uint16_t n;
            do
            {
                if (pos >= g_in.size())
                    return false;
                n = g_in[pos++];
            } while (n == 0xFE00);
            int k = 0;
            int qscale = (n >> 10) & 0x3F;
            int32_t val = Signed10(n & 0x3FF) * qt[0];
            for (;;)
            {
                if (qscale == 0)
                    val = Signed10(n & 0x3FF) * 2;
                val = std::clamp(val, -0x400, 0x3FF);
                if (qscale > 0)
                    blk[g_zagzig[k]] = int16_t(val);
                else
                    blk[k] = int16_t(val);
                if (pos >= g_in.size())
                    return true;
                n = g_in[pos++];
                k += ((n >> 10) & 0x3F) + 1;
                if (k > 63)
                    break;
                val = (Signed10(n & 0x3FF) * qt[k] * qscale + 4) / 8;
            }
            return true;
        }

        void Idct(int16_t* blk)
        {
            int64_t tmp[64];
            int64_t src[64];
            for (int i = 0; i < 64; i++)
                src[i] = blk[i];
            for (int pass = 0; pass < 2; pass++)
            {
                for (int x = 0; x < 8; x++)
                    for (int y = 0; y < 8; y++)
                    {
                        int64_t sum = 0;
                        for (int z = 0; z < 8; z++)
                            sum += src[y + z * 8] * (g_scale[x + z * 8] / 8);
                        tmp[x + y * 8] = (sum + 0xFFF) / 0x2000;
                    }
                memcpy(src, tmp, sizeof(src));
            }
            for (int i = 0; i < 64; i++)
                blk[i] = int16_t(std::clamp<int64_t>(src[i], -32768, 32767));
        }

        void EmitPixels(const uint8_t (*rgb)[3], int count)
        {
            if (g_depth == 2)
            {
                std::vector<uint8_t> bytes(size_t(count) * 3);
                for (int i = 0; i < count; i++)
                    memcpy(&bytes[i * 3], rgb[i], 3);
                for (size_t i = 0; i < bytes.size(); i += 4)
                {
                    uint32_t w = 0;
                    for (int k = 0; k < 4 && i + k < bytes.size(); k++)
                        w |= uint32_t(bytes[i + k]) << (8 * k);
                    g_out.push_back(w);
                }
            }
            else
            {
                for (int i = 0; i < count; i += 2)
                {
                    uint32_t w = 0;
                    for (int k = 0; k < 2; k++)
                    {
                        const uint8_t* p = rgb[i + k];
                        uint16_t c = uint16_t((p[0] >> 3) | (p[1] >> 3) << 5 | (p[2] >> 3) << 10 | (g_bit15 ? 0x8000 : 0));
                        w |= uint32_t(c) << (16 * k);
                    }
                    g_out.push_back(w);
                }
            }
        }

        void DecodeAll()
        {
            size_t pos = 0;
            if (g_depth <= 1)
            {
                // Monochrome: one Y block per 8x8.
                while (pos < g_in.size())
                {
                    int16_t y[64];
                    if (!RlDecode(y, pos, g_qtY))
                        break;
                    Idct(y);
                    if (g_depth == 1)
                    {
                        for (int i = 0; i < 64; i += 4)
                        {
                            uint32_t w = 0;
                            for (int k = 0; k < 4; k++)
                            {
                                int v = std::clamp(int(y[i + k]), -128, 127);
                                if (!g_signed)
                                    v += 128;
                                w |= uint32_t(uint8_t(v)) << (8 * k);
                            }
                            g_out.push_back(w);
                        }
                    }
                    else
                    {
                        for (int i = 0; i < 64; i += 8)
                        {
                            uint32_t w = 0;
                            for (int k = 0; k < 8; k++)
                            {
                                int v = std::clamp(int(y[i + k]), -128, 127);
                                if (!g_signed)
                                    v += 128;
                                w |= uint32_t((v >> 4) & 15) << (4 * k);
                            }
                            g_out.push_back(w);
                        }
                    }
                }
                return;
            }
            while (pos < g_in.size())
            {
                int16_t cr[64], cb[64], ys[4][64];
                if (!RlDecode(cr, pos, g_qtC) || !RlDecode(cb, pos, g_qtC))
                    break;
                bool ok = true;
                for (int b = 0; b < 4 && ok; b++)
                    ok = RlDecode(ys[b], pos, g_qtY);
                if (!ok)
                    break;
                Idct(cr);
                Idct(cb);
                for (auto& yb : ys)
                    Idct(yb);
                uint8_t rgb[256][3];
                for (int b = 0; b < 4; b++)
                {
                    int xx = (b & 1) * 8, yy = (b >> 1) * 8;
                    for (int y = 0; y < 8; y++)
                        for (int x = 0; x < 8; x++)
                        {
                            int ci = ((x + xx) >> 1) + ((y + yy) >> 1) * 8;
                            double R = cr[ci], B = cb[ci];
                            double G = -0.3437 * B - 0.7143 * R;
                            R = 1.402 * R;
                            B = 1.772 * B;
                            int Y = ys[b][x + y * 8];
                            int r = std::clamp(int(Y + R), -128, 127);
                            int g = std::clamp(int(Y + G), -128, 127);
                            int bl = std::clamp(int(Y + B), -128, 127);
                            if (!g_signed)
                            {
                                r += 128;
                                g += 128;
                                bl += 128;
                            }
                            uint8_t* p = rgb[(x + xx) + (y + yy) * 16];
                            p[0] = uint8_t(r);
                            p[1] = uint8_t(g);
                            p[2] = uint8_t(bl);
                        }
                }
                EmitPixels(rgb, 256);
            }
        }

        void Finish()
        {
            switch (g_cmd)
            {
            case Cmd::Decode:
                g_out.clear();
                g_outPos = 0;
                DecodeAll();
                g_in.clear();
                DmaKick(1);
                break;
            case Cmd::Quant:
            {
                for (int i = 0; i < 64; i++)
                    g_qtY[i] = uint8_t(g_in[i / 2] >> ((i & 1) * 8));
                if (g_cmdWord & 1)
                    for (int i = 0; i < 64; i++)
                        g_qtC[i] = uint8_t(g_in[32 + i / 2] >> ((i & 1) * 8));
                g_in.clear();
                break;
            }
            case Cmd::Scale:
                for (int i = 0; i < 64; i++)
                    g_scale[i] = int16_t(g_in[i]);
                g_in.clear();
                break;
            default:
                break;
            }
            g_cmd = Cmd::None;
        }

        void Word(uint32_t v)
        {
            if (g_cmd == Cmd::None)
            {
                g_cmdWord = v;
                uint32_t op = v >> 29;
                g_in.clear();
                switch (op)
                {
                case 1:
                    g_cmd = Cmd::Decode;
                    g_remaining = v & 0xFFFF;
                    g_depth = (v >> 27) & 3;
                    g_signed = (v >> 26) & 1;
                    g_bit15 = (v >> 25) & 1;
                    break;
                case 2:
                    g_cmd = Cmd::Quant;
                    g_remaining = (v & 1) ? 32 : 16;
                    break;
                case 3:
                    g_cmd = Cmd::Scale;
                    g_remaining = 32;
                    break;
                default:
                    g_remaining = 0;
                    return;
                }
                if (g_remaining == 0)
                    Finish();
                return;
            }
            g_in.push_back(uint16_t(v));
            g_in.push_back(uint16_t(v >> 16));
            if (--g_remaining == 0)
                Finish();
        }
    }

    uint32_t MdecReadData()
    {
        if (g_outPos < g_out.size())
            return g_out[g_outPos++];
        return 0;
    }

    uint32_t MdecReadStat()
    {
        uint32_t s = 0;
        bool outEmpty = g_outPos >= g_out.size();
        if (outEmpty)
            s |= 1u << 31;
        if (g_cmd != Cmd::None || !outEmpty)
            s |= 1u << 29;
        if (g_dmaIn && g_cmd != Cmd::None)
            s |= 1u << 28;
        if (g_dmaOut && !outEmpty)
            s |= 1u << 27;
        s |= uint32_t(g_depth) << 25;
        s |= g_signed ? 1u << 24 : 0;
        s |= g_bit15 ? 1u << 23 : 0;
        s |= (g_remaining - 1) & 0xFFFF;
        return s;
    }

    void MdecWriteCommand(uint32_t v) { Word(v); }

    void MdecWriteControl(uint32_t v)
    {
        if (v & 0x80000000)
        {
            g_cmd = Cmd::None;
            g_remaining = 0;
            g_in.clear();
            g_out.clear();
            g_outPos = 0;
            g_depth = 0;
            g_signed = g_bit15 = false;
        }
        g_dmaIn = (v >> 30) & 1;
        g_dmaOut = (v >> 29) & 1;
        if (g_dmaIn)
            DmaKick(0);
        if (g_dmaOut)
            DmaKick(1);
    }

    uint32_t MdecDmaIn(const uint32_t* words, uint32_t count)
    {
        for (uint32_t i = 0; i < count; i++)
            Word(words[i]);
        return count;
    }

    uint32_t MdecDmaOut(uint32_t* words, uint32_t count)
    {
        for (uint32_t i = 0; i < count; i++)
            words[i] = g_outPos < g_out.size() ? g_out[g_outPos++] : 0;
        return count;
    }

    bool MdecInReady() { return true; }
    bool MdecOutReady() { return g_outPos < g_out.size(); }

    void MdecReset()
    {
        for (int i = 0; i < 64; i++)
            g_zagzig[ZIGZAG[i]] = uint8_t(i);
        g_cmd = Cmd::None;
        g_remaining = 0;
        g_in.clear();
        g_out.clear();
        g_outPos = 0;
    }
}

namespace psx::hw
{
    void MdecState(state::Stream& s)
    {
        s.Section(state::Tag("MDEC"));
        s.Do(g_qtY);
        s.Do(g_qtC);
        s.Do(g_scale);
        s.Do(g_cmd);
        s.Do(g_cmdWord);
        s.Do(g_remaining);
        s.Do(g_in);
        s.Do(g_out);
        uint64_t outPos = g_outPos;
        s.Do(outPos);
        g_outPos = size_t(outPos);
        s.Do(g_dmaIn);
        s.Do(g_dmaOut);
        s.Do(g_depth);
        s.Do(g_signed);
        s.Do(g_bit15);
    }
}
