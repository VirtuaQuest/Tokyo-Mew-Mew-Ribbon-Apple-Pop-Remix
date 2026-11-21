// The GPU: GP0/GP1 commands, a software rasterizer following the hardware's rules (fill convention, Gouraud and
// texture interpolation, CLUTs, texture windows, the four blend modes, mask bits, dithering) and video timing.
//
// VRAM is kept twice: native 16 bit (what CLUT lookups, texture reads and the CPU see) and at the internal
// resolution with 8 bits per channel (what is drawn into and shown). At scale 1 without true color the two hold
// the same picture.
#include "hw.h"
#include "gpu.h"
#include "../core/sched.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace psx::gpu
{
    Options g_options;
}

namespace psx::hw
{
    using namespace psx::gpu;

    namespace
    {
        constexpr int VRAM_W = 1024, VRAM_H = 512;

        uint16_t g_vram16[VRAM_W * VRAM_H];
        std::vector<uint32_t> g_vram32;
        int S = 1;          // Scale in use.
        int W32 = VRAM_W;   // Width of g_vram32.
        bool g_trueColor;

        // Drawing state.
        uint32_t g_drawMode;   // E1 bits 0-13.
        uint32_t g_texWindow;  // E2.
        int g_areaX1, g_areaY1, g_areaX2, g_areaY2;
        int g_offsetX, g_offsetY;
        bool g_maskSet, g_maskCheck;
        bool g_textureDisableAllowed;

        // Display state.
        int g_dispX, g_dispY;
        int g_hx1 = 0x200, g_hx2 = 0xC00, g_vy1 = 0x10, g_vy2 = 0x100;
        uint32_t g_dispMode;
        bool g_dispDisabled = true;
        uint32_t g_dmaDir;
        bool g_irq;

        // Command FIFO.
        uint32_t g_cmd[16 + 256 * 2];
        int g_cmdLen, g_cmdNeeded;
        bool g_polyline;

        // CPU to VRAM / VRAM to CPU transfers.
        enum class Xfer { None, ToVram, FromVram };
        Xfer g_xfer = Xfer::None;
        int g_xX, g_xY, g_xW, g_xH, g_xI; // Rectangle and index of the next pixel.

        // Timing.
        int g_line;
        int64_t g_gpuFraction; // GPU cycles not yet turned into CPU cycles.
        bool g_field;
        bool g_inVblank;
        FrameCallback g_frameCallback;
        uint32_t g_drawCount;
        VramWriteHook g_uploadHook;

        uint32_t g_gpuReadLatch;

        // Optional: which primitive of the frame last wrote each native pixel.
        bool g_trackIds;
        std::vector<uint32_t> g_primIds;
        uint32_t g_primCounter;

        inline int SignExtend11(uint32_t v) { return int32_t(v << 21) >> 21; }

        inline uint8_t Expand5(uint32_t c5) { return uint8_t((c5 << 3) | (c5 >> 2)); }

        inline uint32_t From16(uint16_t p)
        {
            return Expand5(p & 31) | uint32_t(Expand5((p >> 5) & 31)) << 8 | uint32_t(Expand5((p >> 10) & 31)) << 16 | uint32_t(p >> 15) << 24;
        }
        inline uint16_t To16(uint32_t c)
        {
            return uint16_t(((c >> 3) & 31) | (((c >> 11) & 31) << 5) | (((c >> 19) & 31) << 10) | ((c >> 24) & 1) << 15);
        }

        // Writes one native pixel to both copies of VRAM (all its sub-pixels at higher scales).
        void PutNative(int x, int y, uint16_t p)
        {
            x &= VRAM_W - 1;
            y &= VRAM_H - 1;
            g_vram16[y * VRAM_W + x] = p;
            uint32_t c = From16(p);
            if (S == 1)
                g_vram32[y * W32 + x] = c;
            else
                for (int sy = 0; sy < S; sy++)
                {
                    uint32_t* row = &g_vram32[(y * S + sy) * W32 + x * S];
                    for (int sx = 0; sx < S; sx++)
                        row[sx] = c;
                }
        }

        const int8_t DITHER[4][4] = {
            { -4, 0, -3, 1 },
            { 2, -2, 3, -1 },
            { -3, 1, -4, 0 },
            { 3, -1, 2, -2 },
        };

        // Everything a primitive needs to know to shade a pixel.
        struct Shader
        {
            bool textured, raw, semi, dither;
            int semiMode;
            int depth;          // 0: 4 bit, 1: 8 bit, 2: 15 bit.
            int tx, ty;         // Texture page in VRAM.
            int clutX, clutY;
            uint32_t winAndU, winOrU, winAndV, winOrV;
        };

        inline uint16_t FetchTexel(const Shader& s, uint32_t u, uint32_t v)
        {
            u = ((u & 0xFF) & s.winAndU) | s.winOrU;
            v = ((v & 0xFF) & s.winAndV) | s.winOrV;
            int y = (s.ty + int(v)) & (VRAM_H - 1);
            switch (s.depth)
            {
            case 0:
            {
                uint16_t w = g_vram16[y * VRAM_W + ((s.tx + int(u >> 2)) & (VRAM_W - 1))];
                uint32_t index = (w >> ((u & 3) * 4)) & 0xF;
                return g_vram16[s.clutY * VRAM_W + ((s.clutX + int(index)) & (VRAM_W - 1))];
            }
            case 1:
            {
                uint16_t w = g_vram16[y * VRAM_W + ((s.tx + int(u >> 1)) & (VRAM_W - 1))];
                uint32_t index = (w >> ((u & 1) * 8)) & 0xFF;
                return g_vram16[s.clutY * VRAM_W + ((s.clutX + int(index)) & (VRAM_W - 1))];
            }
            default:
                return g_vram16[y * VRAM_W + ((s.tx + int(u)) & (VRAM_W - 1))];
            }
        }

        // Shades and writes one pixel at internal resolution coordinates. r, g, b: 8 bit shading color.
        inline void Plot(const Shader& s, int px, int py, int r, int g, int b, uint32_t u, uint32_t v, bool dither)
        {
            uint32_t* dst = &g_vram32[py * W32 + px];
            uint32_t d = *dst;
            if (g_maskCheck && (d & 0x01000000))
                return;

            bool blend = s.semi;
            uint32_t maskBit = g_maskSet ? 1 : 0;
            int cr, cg, cb;
            if (s.textured)
            {
                uint16_t t = FetchTexel(s, u, v);
                if (t == 0)
                    return;
                if (s.semi)
                    blend = (t & 0x8000) != 0;
                maskBit |= t >> 15;
                int tr = t & 31, tg = (t >> 5) & 31, tb = (t >> 10) & 31;
                if (s.raw)
                {
                    cr = Expand5(tr);
                    cg = Expand5(tg);
                    cb = Expand5(tb);
                    dither = false;
                }
                else if (g_trueColor)
                {
                    cr = std::min(255, Expand5(tr) * r >> 7);
                    cg = std::min(255, Expand5(tg) * g >> 7);
                    cb = std::min(255, Expand5(tb) * b >> 7);
                }
                else
                {
                    cr = std::min(255, tr * r >> 4);
                    cg = std::min(255, tg * g >> 4);
                    cb = std::min(255, tb * b >> 4);
                }
            }
            else
            {
                cr = r;
                cg = g;
                cb = b;
            }

            if (!g_trueColor)
            {
                if (dither)
                {
                    int dx = g_options.scaledDither ? px : px / S, dy = g_options.scaledDither ? py : py / S;
                    int o = DITHER[dy & 3][dx & 3];
                    cr = std::clamp(cr + o, 0, 255);
                    cg = std::clamp(cg + o, 0, 255);
                    cb = std::clamp(cb + o, 0, 255);
                }
                cr >>= 3;
                cg >>= 3;
                cb >>= 3;
                if (blend)
                {
                    int br = (d >> 3) & 31, bg = (d >> 11) & 31, bb = (d >> 19) & 31;
                    switch (s.semiMode)
                    {
                    case 0: cr = (br + cr) >> 1; cg = (bg + cg) >> 1; cb = (bb + cb) >> 1; break;
                    case 1: cr = std::min(31, br + cr); cg = std::min(31, bg + cg); cb = std::min(31, bb + cb); break;
                    case 2: cr = std::max(0, br - cr); cg = std::max(0, bg - cg); cb = std::max(0, bb - cb); break;
                    case 3: cr = std::min(31, br + (cr >> 2)); cg = std::min(31, bg + (cg >> 2)); cb = std::min(31, bb + (cb >> 2)); break;
                    }
                }
                cr = Expand5(uint32_t(cr));
                cg = Expand5(uint32_t(cg));
                cb = Expand5(uint32_t(cb));
            }
            else if (blend)
            {
                int br = d & 0xFF, bg = (d >> 8) & 0xFF, bb = (d >> 16) & 0xFF;
                switch (s.semiMode)
                {
                case 0: cr = (br + cr) >> 1; cg = (bg + cg) >> 1; cb = (bb + cb) >> 1; break;
                case 1: cr = std::min(255, br + cr); cg = std::min(255, bg + cg); cb = std::min(255, bb + cb); break;
                case 2: cr = std::max(0, br - cr); cg = std::max(0, bg - cg); cb = std::max(0, bb - cb); break;
                case 3: cr = std::min(255, br + (cr >> 2)); cg = std::min(255, bg + (cg >> 2)); cb = std::min(255, bb + (cb >> 2)); break;
                }
            }

            uint32_t out = uint32_t(cr) | uint32_t(cg) << 8 | uint32_t(cb) << 16 | maskBit << 24;
            *dst = out;
            if (g_trackIds)
                g_primIds[(py / S) * VRAM_W + px / S] = g_primCounter;
            if (S == 1)
                g_vram16[py * VRAM_W + px] = To16(out);
            else if ((px % S) == 0 && (py % S) == 0)
                g_vram16[(py / S) * VRAM_W + px / S] = To16(out);
        }

        Shader MakeShader(bool textured, bool raw, bool semi, bool dither, uint32_t texpage, uint32_t clut)
        {
            Shader s{};
            s.textured = textured;
            s.raw = raw;
            s.semi = semi;
            s.dither = dither && !g_trueColor;
            s.semiMode = int((texpage >> 5) & 3);
            s.depth = int((texpage >> 7) & 3);
            if (s.depth == 3)
                s.depth = 2;
            s.tx = int(texpage & 0xF) * 64;
            s.ty = int((texpage >> 4) & 1) * 256;
            s.clutX = int(clut & 0x3F) * 16;
            s.clutY = int((clut >> 6) & 0x1FF);
            uint32_t maskX = g_texWindow & 0x1F, maskY = (g_texWindow >> 5) & 0x1F;
            uint32_t offX = (g_texWindow >> 10) & 0x1F, offY = (g_texWindow >> 15) & 0x1F;
            s.winAndU = ~(maskX * 8) & 0xFF;
            s.winOrU = (offX & maskX) * 8;
            s.winAndV = ~(maskY * 8) & 0xFF;
            s.winOrV = (offY & maskY) * 8;
            return s;
        }

        struct Vertex
        {
            int x, y;
            int r, g, b;
            int u, v;
        };

        // Fixed point with 32 fraction bits.
        struct Gradient
        {
            int64_t base, dx, dy; // Value at the origin pixel and steps per internal pixel.
        };

        void DrawTriangle(const Shader& s, Vertex a, Vertex b, Vertex c, bool gouraud)
        {
            // The GPU skips polygons too large to draw.
            int minX = std::min({ a.x, b.x, c.x }), maxX = std::max({ a.x, b.x, c.x });
            int minY = std::min({ a.y, b.y, c.y }), maxY = std::max({ a.y, b.y, c.y });
            if (maxX - minX >= 1024 || maxY - minY >= 512)
                return;

            int64_t det = int64_t(b.x - a.x) * (c.y - a.y) - int64_t(c.x - a.x) * (b.y - a.y);
            if (det == 0)
                return;
            if (det < 0)
            {
                std::swap(b, c);
                det = -det;
            }
            g_drawCount++;

            // Internal resolution area to cover.
            int x0 = std::max(minX * S, g_areaX1 * S), x1 = std::min(maxX * S, (g_areaX2 + 1) * S - 1);
            int y0 = std::max(minY * S, g_areaY1 * S), y1 = std::min(maxY * S, (g_areaY2 + 1) * S - 1);
            x1 = std::min(x1, W32 - 1);
            y1 = std::min(y1, VRAM_H * S - 1);
            x0 = std::max(x0, 0);
            y0 = std::max(y0, 0);
            if (x0 > x1 || y0 > y1)
                return;

            auto grad = [&](int va, int vb, int vc) {
                Gradient gr;
                int64_t nx = int64_t(vb - va) * (c.y - a.y) - int64_t(vc - va) * (b.y - a.y);
                int64_t ny = int64_t(vc - va) * (b.x - a.x) - int64_t(vb - va) * (c.x - a.x);
                int64_t gx = (nx << 32) / det, gy = (ny << 32) / det;
                gr.dx = gx / S;
                gr.dy = gy / S;
                // Value at internal pixel (x0, y0); rounding as the hardware does, half up.
                gr.base = (int64_t(va) << 32) + (int64_t(1) << 31) + gx * (x0 - a.x * S) / S + gy * (y0 - a.y * S) / S;
                return gr;
            };

            Gradient gR{}, gG{}, gB{}, gU{}, gV{};
            if (gouraud)
            {
                gR = grad(a.r, b.r, c.r);
                gG = grad(a.g, b.g, c.g);
                gB = grad(a.b, b.b, c.b);
            }
            if (s.textured)
            {
                gU = grad(a.u, b.u, c.u);
                gV = grad(a.v, b.v, c.v);
            }

            // Edge functions at internal resolution. Inside: all >= 0 (> 0 on edges that aren't top or left).
            struct Edge
            {
                int64_t value, dx, dy;
            };
            auto edge = [&](const Vertex& p, const Vertex& q) {
                int ax = p.x * S, ay = p.y * S, bx = q.x * S, by = q.y * S;
                Edge e;
                e.dx = -(int64_t(by) - ay);
                e.dy = int64_t(bx) - ax;
                e.value = (int64_t(bx) - ax) * (y0 - ay) - (int64_t(by) - ay) * (x0 - ax);
                int ddx = q.x - p.x, ddy = q.y - p.y;
                bool topLeft = ddy < 0 || (ddy == 0 && ddx > 0);
                if (!topLeft)
                    e.value -= 1;
                return e;
            };
            Edge e0 = edge(b, c), e1 = edge(c, a), e2 = edge(a, b);

            bool flatDither = s.dither && (gouraud || (s.textured && !s.raw));
            for (int py = y0; py <= y1; py++)
            {
                int64_t w0 = e0.value, w1 = e1.value, w2 = e2.value;
                int64_t r = gR.base, g = gG.base, bl = gB.base, u = gU.base, v = gV.base;
                bool inside = false;
                for (int px = x0; px <= x1; px++)
                {
                    if ((w0 | w1 | w2) >= 0)
                    {
                        inside = true;
                        int cr = a.r, cg = a.g, cb = a.b;
                        if (gouraud)
                        {
                            cr = std::clamp(int(r >> 32), 0, 255);
                            cg = std::clamp(int(g >> 32), 0, 255);
                            cb = std::clamp(int(bl >> 32), 0, 255);
                        }
                        Plot(s, px, py, cr, cg, cb, uint32_t(u >> 32), uint32_t(v >> 32), flatDither);
                    }
                    else if (inside)
                        break; // Triangles are convex: once out again, the row is done.
                    w0 += e0.dx;
                    w1 += e1.dx;
                    w2 += e2.dx;
                    r += gR.dx;
                    g += gG.dx;
                    bl += gB.dx;
                    u += gU.dx;
                    v += gV.dx;
                }
                e0.value += e0.dy;
                e1.value += e1.dy;
                e2.value += e2.dy;
                gR.base += gR.dy;
                gG.base += gG.dy;
                gB.base += gB.dy;
                gU.base += gU.dy;
                gV.base += gV.dy;
            }
        }

        void Polygon()
        {
            uint32_t c = g_cmd[0];
            bool gouraud = (c >> 28) & 1;
            bool quad = (c >> 27) & 1;
            bool textured = (c >> 26) & 1;
            bool semi = (c >> 25) & 1;
            bool raw = (c >> 24) & 1;
            int n = quad ? 4 : 3;
            Vertex v[4];
            int i = 1;
            uint32_t clut = 0, texpage = g_drawMode;
            for (int k = 0; k < n; k++)
            {
                uint32_t color = (k == 0) ? c : (gouraud ? g_cmd[i++] : c);
                uint32_t pos = g_cmd[i++];
                v[k].r = color & 0xFF;
                v[k].g = (color >> 8) & 0xFF;
                v[k].b = (color >> 16) & 0xFF;
                v[k].x = SignExtend11(pos) + g_offsetX;
                v[k].y = SignExtend11(pos >> 16) + g_offsetY;
                v[k].u = v[k].v = 0;
                if (textured)
                {
                    uint32_t uv = g_cmd[i++];
                    v[k].u = uv & 0xFF;
                    v[k].v = (uv >> 8) & 0xFF;
                    if (k == 0)
                        clut = uv >> 16;
                    else if (k == 1)
                        texpage = uv >> 16;
                }
            }
            if (textured)
            {
                // A polygon's texture page becomes the current one.
                g_drawMode = (g_drawMode & ~0x9FFu) | (texpage & 0x9FF);
            }
            bool dither = (g_drawMode >> 9) & 1;
            if (!textured)
                raw = false;
            Shader s = MakeShader(textured, raw, semi, dither, textured ? texpage : g_drawMode, clut);
            DrawTriangle(s, v[0], v[1], v[2], gouraud);
            if (quad)
                DrawTriangle(s, v[1], v[2], v[3], gouraud);
        }

        void Rectangle()
        {
            uint32_t c = g_cmd[0];
            bool textured = (c >> 26) & 1;
            bool semi = (c >> 25) & 1;
            bool raw = (c >> 24) & 1;
            int size = (c >> 27) & 3;
            int i = 1;
            uint32_t pos = g_cmd[i++];
            int x = SignExtend11(pos) + g_offsetX, y = SignExtend11(pos >> 16) + g_offsetY;
            uint32_t u0 = 0, v0 = 0, clut = 0;
            if (textured)
            {
                uint32_t uv = g_cmd[i++];
                u0 = uv & 0xFF;
                v0 = (uv >> 8) & 0xFF;
                clut = uv >> 16;
            }
            int w, h;
            switch (size)
            {
            case 0:
            {
                uint32_t wh = g_cmd[i++];
                w = int(wh & 0x3FF);
                h = int((wh >> 16) & 0x1FF);
                break;
            }
            case 1: w = h = 1; break;
            case 2: w = h = 8; break;
            default: w = h = 16; break;
            }
            if (w == 0 || h == 0)
                return;
            g_drawCount++;
            if (!textured)
                raw = false;
            Shader s = MakeShader(textured, raw, semi, false, g_drawMode, clut);
            bool flipX = (g_drawMode >> 12) & 1, flipY = (g_drawMode >> 13) & 1;
            int r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;

            int x0 = std::max(x * S, g_areaX1 * S), x1 = std::min((x + w) * S, (g_areaX2 + 1) * S) - 1;
            int y0 = std::max(y * S, g_areaY1 * S), y1 = std::min((y + h) * S, (g_areaY2 + 1) * S) - 1;
            x0 = std::max(x0, 0);
            y0 = std::max(y0, 0);
            x1 = std::min(x1, W32 - 1);
            y1 = std::min(y1, VRAM_H * S - 1);
            for (int py = y0; py <= y1; py++)
            {
                int dy = py / S - y;
                uint32_t v = flipY ? v0 - uint32_t(dy) : v0 + uint32_t(dy);
                for (int px = x0; px <= x1; px++)
                {
                    int dx = px / S - x;
                    uint32_t u = flipX ? u0 - uint32_t(dx) : u0 + uint32_t(dx);
                    Plot(s, px, py, r, g, b, u, v, false);
                }
            }
        }

        void DrawLine(const Shader& s, Vertex a, Vertex b, bool gouraud)
        {
            int dx = b.x - a.x, dy = b.y - a.y;
            if (std::abs(dx) >= 1024 || std::abs(dy) >= 512)
                return;
            g_drawCount++;
            int steps = std::max(std::abs(dx), std::abs(dy));
            bool dither = s.dither && gouraud;
            for (int i = 0; i <= steps; i++)
            {
                int x, y;
                if (steps == 0)
                {
                    x = a.x;
                    y = a.y;
                }
                else
                {
                    // Rounded positions along the major axis, as the hardware's DDA lands.
                    x = a.x + int((int64_t(dx) * i * 2 + (dx >= 0 ? steps : -steps)) / (2 * steps));
                    y = a.y + int((int64_t(dy) * i * 2 + (dy >= 0 ? steps : -steps)) / (2 * steps));
                    if (std::abs(dx) >= std::abs(dy))
                        x = a.x + (dx >= 0 ? i : -i);
                    else
                        y = a.y + (dy >= 0 ? i : -i);
                }
                if (x < g_areaX1 || x > g_areaX2 || y < g_areaY1 || y > g_areaY2)
                    continue;
                int r = a.r, g = a.g, bl = a.b;
                if (gouraud && steps)
                {
                    r = a.r + (b.r - a.r) * i / steps;
                    g = a.g + (b.g - a.g) * i / steps;
                    bl = a.b + (b.b - a.b) * i / steps;
                }
                for (int sy = 0; sy < S; sy++)
                    for (int sx = 0; sx < S; sx++)
                    {
                        int px = (x & (VRAM_W - 1)) * S + sx, py = (y & (VRAM_H - 1)) * S + sy;
                        Plot(s, px, py, r, g, bl, 0, 0, dither);
                    }
            }
        }

        void Line()
        {
            uint32_t c = g_cmd[0];
            bool gouraud = (c >> 28) & 1;
            bool semi = (c >> 25) & 1;
            Shader s = MakeShader(false, false, semi, (g_drawMode >> 9) & 1, g_drawMode, 0);
            std::vector<Vertex> pts;
            auto isEnd = [](uint32_t w) { return (w & 0xF000F000) == 0x50005000; };
            auto push = [&](uint32_t color, uint32_t pos) {
                Vertex v{};
                v.r = color & 0xFF;
                v.g = (color >> 8) & 0xFF;
                v.b = (color >> 16) & 0xFF;
                v.x = SignExtend11(pos) + g_offsetX;
                v.y = SignExtend11(pos >> 16) + g_offsetY;
                pts.push_back(v);
            };
            int i = 1;
            uint32_t color = c;
            if (i < g_cmdLen)
                push(color, g_cmd[i++]);
            while (i < g_cmdLen)
            {
                if (gouraud)
                {
                    if (g_polyline && isEnd(g_cmd[i]))
                        break;
                    color = g_cmd[i++];
                    if (i >= g_cmdLen)
                        break;
                }
                uint32_t pos = g_cmd[i++];
                if (g_polyline && isEnd(pos))
                    break;
                push(color, pos);
                if (!g_polyline && pts.size() == 2)
                    break;
            }
            for (size_t k = 1; k < pts.size(); k++)
                DrawLine(s, pts[k - 1], pts[k], gouraud);
        }

        void Fill()
        {
            uint32_t c = g_cmd[0];
            int x = int(g_cmd[1] & 0x3F0), y = int((g_cmd[1] >> 16) & 0x1FF);
            int w = int(((g_cmd[2] & 0x3FF) + 15) & ~15), h = int((g_cmd[2] >> 16) & 0x1FF);
            uint32_t r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
            uint16_t p16 = uint16_t((r >> 3) | (g >> 3) << 5 | (b >> 3) << 10);
            uint32_t p32 = g_trueColor ? (r | g << 8 | b << 16) : From16(p16);
            g_drawCount++;
            for (int yy = 0; yy < h; yy++)
            {
                int vy = (y + yy) & (VRAM_H - 1);
                for (int xx = 0; xx < w; xx++)
                {
                    int vx = (x + xx) & (VRAM_W - 1);
                    g_vram16[vy * VRAM_W + vx] = p16;
                    if (g_trackIds)
                        g_primIds[vy * VRAM_W + vx] = g_primCounter;
                }
                for (int sy = 0; sy < S; sy++)
                {
                    uint32_t* row = &g_vram32[(vy * S + sy) * W32];
                    for (int xx = 0; xx < w; xx++)
                    {
                        int vx = (x + xx) & (VRAM_W - 1);
                        for (int sx = 0; sx < S; sx++)
                            row[vx * S + sx] = p32;
                    }
                }
            }
        }

        void Copy()
        {
            int sx = int(g_cmd[1] & 0x3FF), sy = int((g_cmd[1] >> 16) & 0x1FF);
            int dx = int(g_cmd[2] & 0x3FF), dy = int((g_cmd[2] >> 16) & 0x1FF);
            int w = int(((g_cmd[3] & 0xFFFF) - 1) & 0x3FF) + 1, h = int((((g_cmd[3] >> 16) & 0xFFFF) - 1) & 0x1FF) + 1;
            g_drawCount++;
            // Through a buffer, so overlapping copies read the source as it was.
            std::vector<uint16_t> n(size_t(w) * h);
            std::vector<uint32_t> hi(size_t(w) * S * h * S);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    int vx = (sx + x) & (VRAM_W - 1), vy = (sy + y) & (VRAM_H - 1);
                    n[y * w + x] = g_vram16[vy * VRAM_W + vx];
                    for (int yy = 0; yy < S; yy++)
                        for (int xx = 0; xx < S; xx++)
                            hi[(size_t(y) * S + yy) * w * S + x * S + xx] = g_vram32[(vy * S + yy) * W32 + vx * S + xx];
                }
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    int vx = (dx + x) & (VRAM_W - 1), vy = (dy + y) & (VRAM_H - 1);
                    uint16_t& d16 = g_vram16[vy * VRAM_W + vx];
                    if (g_maskCheck && (d16 & 0x8000))
                        continue;
                    d16 = n[y * w + x] | (g_maskSet ? 0x8000 : 0);
                    for (int yy = 0; yy < S; yy++)
                        for (int xx = 0; xx < S; xx++)
                            g_vram32[(vy * S + yy) * W32 + vx * S + xx] = hi[(size_t(y) * S + yy) * w * S + x * S + xx] | (g_maskSet ? 0x01000000 : 0);
                }
        }

        void UploadPixel(uint16_t p)
        {
            int x = (g_xX + g_xI % g_xW) & (VRAM_W - 1);
            int y = (g_xY + g_xI / g_xW) & (VRAM_H - 1);
            g_xI++;
            if (g_maskCheck && (g_vram16[y * VRAM_W + x] & 0x8000))
                return;
            if (g_maskSet)
                p |= 0x8000;
            PutNative(x, y, p);
        }

        void EndUpload()
        {
            if (g_uploadHook)
                g_uploadHook(g_xX, g_xY, g_xW, g_xH);
        }

        // Number of words a command takes, from its first word. 0: unknown.
        int CommandLength(uint32_t c)
        {
            uint32_t op = c >> 24;
            if (op >= 0x20 && op < 0x40)
            {
                bool gouraud = (op >> 4) & 1, quad = (op >> 3) & 1, textured = (op >> 2) & 1;
                int n = quad ? 4 : 3;
                return 1 + n * (textured ? 2 : 1) + (gouraud ? n - 1 : 0);
            }
            if (op >= 0x40 && op < 0x60)
            {
                bool gouraud = (op >> 4) & 1;
                if ((op >> 3) & 1)
                    return -1; // Polyline: until the terminator.
                return gouraud ? 4 : 3;
            }
            if (op >= 0x60 && op < 0x80)
            {
                bool textured = (op >> 2) & 1;
                int size = (op >> 3) & 3;
                return 2 + (textured ? 1 : 0) + (size == 0 ? 1 : 0);
            }
            if (op >= 0x80 && op < 0xA0)
                return 4;
            if (op >= 0xA0 && op < 0xC0)
                return 3;
            if (op >= 0xC0 && op < 0xE0)
                return 3;
            if (op == 0x02)
                return 3;
            return 1;
        }

        void Execute()
        {
            uint32_t c = g_cmd[0];
            uint32_t op = c >> 24;
            g_primCounter++;
            if (op >= 0x20 && op < 0x40)
                Polygon();
            else if (op >= 0x40 && op < 0x60)
                Line();
            else if (op >= 0x60 && op < 0x80)
                Rectangle();
            else if (op >= 0x80 && op < 0xA0)
                Copy();
            else if (op >= 0xA0 && op < 0xC0)
            {
                g_xX = int(g_cmd[1] & 0x3FF);
                g_xY = int((g_cmd[1] >> 16) & 0x1FF);
                g_xW = int(((g_cmd[2] & 0xFFFF) - 1) & 0x3FF) + 1;
                g_xH = int((((g_cmd[2] >> 16) & 0xFFFF) - 1) & 0x1FF) + 1;
                g_xI = 0;
                g_xfer = Xfer::ToVram;
                if (g_dmaLog)
                    fprintf(stderr, "[gpu] upload %d,%d %dx%d (pc %08X)\n", g_xX, g_xY, g_xW, g_xH, g_cpu.pc);
            }
            else if (op >= 0xC0 && op < 0xE0)
            {
                g_xX = int(g_cmd[1] & 0x3FF);
                g_xY = int((g_cmd[1] >> 16) & 0x1FF);
                g_xW = int(((g_cmd[2] & 0xFFFF) - 1) & 0x3FF) + 1;
                g_xH = int((((g_cmd[2] >> 16) & 0xFFFF) - 1) & 0x1FF) + 1;
                g_xI = 0;
                g_xfer = Xfer::FromVram;
            }
            else
                switch (op)
                {
                case 0x00: case 0x01: break;
                case 0x02: Fill(); break;
                case 0x1F:
                    g_irq = true;
                    IrqRaise(IRQ_GPU);
                    break;
                case 0xE1: g_drawMode = c & 0x3FFF; break;
                case 0xE2: g_texWindow = c & 0xFFFFF; break;
                case 0xE3: g_areaX1 = int(c & 0x3FF); g_areaY1 = int((c >> 10) & 0x3FF); break;
                case 0xE4: g_areaX2 = int(c & 0x3FF); g_areaY2 = int((c >> 10) & 0x3FF); break;
                case 0xE5: g_offsetX = SignExtend11(c); g_offsetY = SignExtend11(c >> 11); break;
                case 0xE6: g_maskSet = c & 1; g_maskCheck = (c >> 1) & 1; break;
                default: break;
                }
        }

        void Gp0(uint32_t v)
        {
            if (g_xfer == Xfer::ToVram)
            {
                int total = g_xW * g_xH;
                UploadPixel(uint16_t(v));
                if (g_xI < total)
                    UploadPixel(uint16_t(v >> 16));
                if (g_xI >= total)
                {
                    g_xfer = Xfer::None;
                    EndUpload();
                }
                return;
            }
            if (g_cmdLen == 0)
            {
                g_cmdNeeded = CommandLength(v);
                g_polyline = g_cmdNeeded < 0;
            }
            if (g_cmdLen < int(sizeof(g_cmd) / sizeof(g_cmd[0])))
                g_cmd[g_cmdLen++] = v;
            bool done;
            if (g_polyline)
            {
                // Done at a terminator once at least two vertices are in.
                bool gouraud = (g_cmd[0] >> 28) & 1;
                int minWords = gouraud ? 4 : 3;
                done = g_cmdLen > minWords && (v & 0xF000F000) == 0x50005000;
                if (g_cmdLen >= int(sizeof(g_cmd) / sizeof(g_cmd[0])))
                    done = true;
            }
            else
                done = g_cmdLen >= g_cmdNeeded;
            if (done)
            {
                Execute();
                g_cmdLen = 0;
            }
        }

        // ---- Timing ----
        constexpr int LINES_NTSC = 263, LINES_PAL = 314;
        constexpr int GPU_CYCLES_PER_LINE_NTSC = 3413, GPU_CYCLES_PER_LINE_PAL = 3406;

        bool Pal() { return (g_dispMode >> 3) & 1; }
        bool Interlaced480() { return ((g_dispMode >> 5) & 1) && ((g_dispMode >> 2) & 1); }

        int VblankStartLine()
        {
            int lines = Pal() ? LINES_PAL : LINES_NTSC;
            int start = std::clamp(g_vy2, 16, lines - 2);
            return start;
        }

        void ScheduleLine(int64_t late);

        void OnLine(int64_t late)
        {
            int lines = Pal() ? LINES_PAL : LINES_NTSC;
            g_line++;
            if (g_line >= lines)
                g_line = 0;
            TimersOnHblank(1);
            int vblankStart = VblankStartLine();
            int vblankEnd = std::clamp(g_vy1, 0, vblankStart - 1);
            if (g_line == vblankStart)
            {
                g_inVblank = true;
                TimersSetBlanking(false, true);
                IrqRaise(IRQ_VBLANK);
                if ((g_dispMode >> 5) & 1)
                    g_field = !g_field;
                if (g_frameCallback)
                    g_frameCallback();
            }
            else if (g_line == vblankEnd)
            {
                g_inVblank = false;
                TimersSetBlanking(false, false);
            }
            ScheduleLine(late);
        }

        void ScheduleLine(int64_t late)
        {
            int perLine = Pal() ? GPU_CYCLES_PER_LINE_PAL : GPU_CYCLES_PER_LINE_NTSC;
            // CPU cycles = GPU cycles * 7 / 11.
            g_gpuFraction += int64_t(perLine) * 7;
            int64_t cpu = g_gpuFraction / 11;
            g_gpuFraction -= cpu * 11;
            SchedSet(EV_GPU, std::max<int64_t>(1, cpu - late), OnLine);
        }
    }

    void GpuStartTiming()
    {
        g_line = 0;
        g_gpuFraction = 0;
        ScheduleLine(0);
    }

    uint32_t GpuReadStat()
    {
        uint32_t s = g_drawMode & 0x7FF;
        s |= (g_drawMode & 0x800) ? (1u << 15) : 0;
        s |= g_maskSet ? 1u << 11 : 0;
        s |= g_maskCheck ? 1u << 12 : 0;
        s |= 1u << 13; // Interlace field (always 1 when not interlaced).
        if (((g_dispMode >> 5) & 1) && !g_field)
            s &= ~(1u << 13);
        s |= ((g_dispMode >> 6) & 1) << 16;
        s |= (g_dispMode & 3) << 17;
        s |= ((g_dispMode >> 2) & 1) << 19;
        s |= ((g_dispMode >> 3) & 1) << 20;
        s |= ((g_dispMode >> 4) & 1) << 21;
        s |= ((g_dispMode >> 5) & 1) << 22;
        s |= g_dispDisabled ? 1u << 23 : 0;
        s |= g_irq ? 1u << 24 : 0;
        bool sending = g_xfer == Xfer::FromVram;
        s |= 1u << 26;                    // Ready for a command.
        s |= sending ? 1u << 27 : 0;      // Ready to send VRAM.
        s |= 1u << 28;                    // Ready for a DMA block.
        s |= g_dmaDir << 29;
        switch (g_dmaDir)
        {
        case 1: s |= 1u << 25; break;
        case 2: s |= 1u << 25; break;
        case 3: s |= sending ? 1u << 25 : 0; break;
        }
        // Even/odd line: per field in 480 line interlace, per line otherwise.
        if (Interlaced480())
            s |= (g_field ? 1u : 0) << 31;
        else if (!g_inVblank)
            s |= uint32_t(g_line & 1) << 31;
        return s;
    }

    uint32_t GpuReadData()
    {
        if (g_xfer == Xfer::FromVram)
        {
            uint32_t v = 0;
            int total = g_xW * g_xH;
            for (int k = 0; k < 2; k++)
            {
                if (g_xI >= total)
                    break;
                int x = (g_xX + g_xI % g_xW) & (VRAM_W - 1);
                int y = (g_xY + g_xI / g_xW) & (VRAM_H - 1);
                v |= uint32_t(g_vram16[y * VRAM_W + x]) << (16 * k);
                g_xI++;
            }
            if (g_xI >= total)
                g_xfer = Xfer::None;
            g_gpuReadLatch = v;
            return v;
        }
        return g_gpuReadLatch;
    }

    void GpuWriteGp0(uint32_t v) { Gp0(v); }

    void GpuWriteGp1(uint32_t v)
    {
        uint32_t op = (v >> 24) & 0x3F;
        switch (op)
        {
        case 0x00:
            g_cmdLen = 0;
            g_xfer = Xfer::None;
            g_irq = false;
            g_drawMode = 0;
            g_texWindow = 0;
            g_areaX1 = g_areaY1 = g_areaX2 = g_areaY2 = 0;
            g_offsetX = g_offsetY = 0;
            g_maskSet = g_maskCheck = false;
            g_dispDisabled = true;
            g_dmaDir = 0;
            g_dispX = g_dispY = 0;
            g_hx1 = 0x200;
            g_hx2 = 0xC00;
            g_vy1 = 0x10;
            g_vy2 = 0x100;
            g_dispMode = 0;
            break;
        case 0x01:
            g_cmdLen = 0;
            if (g_xfer == Xfer::ToVram)
                EndUpload();
            g_xfer = Xfer::None;
            break;
        case 0x02: g_irq = false; break;
        case 0x03: g_dispDisabled = v & 1; break;
        case 0x04: g_dmaDir = v & 3; break;
        case 0x05: g_dispX = int(v & 0x3FE); g_dispY = int((v >> 10) & 0x1FF); break;
        case 0x06: g_hx1 = int(v & 0xFFF); g_hx2 = int((v >> 12) & 0xFFF); break;
        case 0x07: g_vy1 = int(v & 0x3FF); g_vy2 = int((v >> 10) & 0x3FF); break;
        case 0x08: g_dispMode = (v & 0x3F) | ((v >> 6) & 1) << 6; break;
        case 0x09: g_textureDisableAllowed = v & 1; break;
        default:
            if (op >= 0x10 && op < 0x20)
            {
                switch (v & 7)
                {
                case 2: g_gpuReadLatch = g_texWindow; break;
                case 3: g_gpuReadLatch = uint32_t(g_areaX1 | g_areaY1 << 10); break;
                case 4: g_gpuReadLatch = uint32_t(g_areaX2 | g_areaY2 << 10); break;
                case 5: g_gpuReadLatch = uint32_t((g_offsetX & 0x7FF) | (g_offsetY & 0x7FF) << 11); break;
                case 7: g_gpuReadLatch = 2; break;
                default: break;
                }
            }
            break;
        }
    }

    void GpuDmaWrite(const uint32_t* words, uint32_t count)
    {
        for (uint32_t i = 0; i < count; i++)
            Gp0(words[i]);
    }

    void GpuDmaRead(uint32_t* words, uint32_t count)
    {
        for (uint32_t i = 0; i < count; i++)
            words[i] = GpuReadData();
    }
}

namespace psx::gpu
{
    using namespace psx::hw;

    void ApplyScale()
    {
        int scale = std::clamp(g_options.scale, 1, 8);
        S = scale;
        W32 = VRAM_W * S;
        g_trueColor = g_options.trueColor;
        g_vram32.assign(size_t(W32) * VRAM_H * S, 0);
        for (int y = 0; y < VRAM_H; y++)
            for (int x = 0; x < VRAM_W; x++)
                PutNative(x, y, g_vram16[y * VRAM_W + x]);
    }

    void Reset()
    {
        memset(g_vram16, 0, sizeof(g_vram16));
        ApplyScale();
        GpuWriteGp1(0);
    }

    Display GetDisplay()
    {
        Display d{};
        d.enabled = !g_dispDisabled;
        d.is24 = (g_dispMode >> 4) & 1;
        d.interlaced = Interlaced480();
        d.x = g_dispX;
        d.y = g_dispY;
        static const int widths[4] = { 256, 320, 512, 640 };
        d.width = ((g_dispMode >> 6) & 1) ? 368 : widths[g_dispMode & 3];
        int lines = std::clamp(g_vy2 - g_vy1, 0, Pal() ? 288 : 240);
        if (lines < 16)
            lines = Pal() ? 256 : 240;
        d.height = d.interlaced ? lines * 2 : lines;
        d.scale = S;
        d.vram = g_vram32.data();
        d.vram16 = g_vram16;
        d.aspect = 4.0 / 3.0;
        return d;
    }

    void SetFrameCallback(FrameCallback cb) { g_frameCallback = cb; }

    uint32_t TakeDrawCount()
    {
        uint32_t n = g_drawCount;
        g_drawCount = 0;
        return n;
    }

    void SetUploadHook(VramWriteHook hook) { g_uploadHook = hook; }

    void TrackPrimitives(bool on)
    {
        g_trackIds = on;
        g_primIds.assign(size_t(VRAM_W) * VRAM_H, 0);
        g_primCounter = 0;
    }

    const uint32_t* PrimitiveIds() { return g_primIds.data(); }

    void WriteVramNative(int x, int y, int w, int h, const uint16_t* pixels)
    {
        for (int yy = 0; yy < h; yy++)
            for (int xx = 0; xx < w; xx++)
                PutNative(x + xx, y + yy, pixels[yy * w + xx]);
    }

    void ReadVramNative(int x, int y, int w, int h, uint16_t* out)
    {
        for (int yy = 0; yy < h; yy++)
            for (int xx = 0; xx < w; xx++)
                out[yy * w + xx] = g_vram16[((y + yy) & (VRAM_H - 1)) * VRAM_W + ((x + xx) & (VRAM_W - 1))];
    }
}
