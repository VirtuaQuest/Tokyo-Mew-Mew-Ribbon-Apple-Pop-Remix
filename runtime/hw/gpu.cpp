// The GPU: GP0/GP1 commands, a software rasterizer following the hardware's rules (fill convention, Gouraud and
// texture interpolation, CLUTs, texture windows, the four blend modes, mask bits, dithering) and video timing.
//
// VRAM is kept twice: native 16 bit (what CLUT lookups, texture reads and the CPU see) and at the internal
// resolution with 8 bits per channel (what is drawn into and shown). At scale 1 without true color the two hold
// the same picture.
#include "../core/state.h"
#include "hw.h"
#include "gpu.h"
#include "../core/sched.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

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

        // Profiling (g_options.profile): TSC ticks per kind of command.
        uint64_t g_profTicks[5];
        int g_profKind;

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

        // A pixel's color before it meets what is already there: the texel (if any) shaded by the vertex color.
        struct Source
        {
            int r, g, b;
            bool blend, dither;
            uint32_t maskBit;
        };

        // False when the texel is transparent (nothing is drawn).
        inline bool Shade(const Shader& s, int r, int g, int b, uint32_t u, uint32_t v, bool dither, Source& o)
        {
            o.blend = s.semi;
            o.maskBit = g_maskSet ? 1 : 0;
            o.dither = dither;
            if (s.textured)
            {
                uint16_t t = FetchTexel(s, u, v);
                if (t == 0)
                    return false;
                if (s.semi)
                    o.blend = (t & 0x8000) != 0;
                o.maskBit |= t >> 15;
                int tr = t & 31, tg = (t >> 5) & 31, tb = (t >> 10) & 31;
                if (s.raw)
                {
                    o.r = Expand5(tr);
                    o.g = Expand5(tg);
                    o.b = Expand5(tb);
                    o.dither = false;
                }
                else if (g_trueColor)
                {
                    o.r = std::min(255, Expand5(tr) * r >> 7);
                    o.g = std::min(255, Expand5(tg) * g >> 7);
                    o.b = std::min(255, Expand5(tb) * b >> 7);
                }
                else
                {
                    o.r = std::min(255, tr * r >> 4);
                    o.g = std::min(255, tg * g >> 4);
                    o.b = std::min(255, tb * b >> 4);
                }
            }
            else
            {
                o.r = r;
                o.g = g;
                o.b = b;
            }
            return true;
        }

        // Blends a shaded color into one pixel at internal resolution coordinates.
        inline void Write(const Shader& s, int px, int py, const Source& src)
        {
            uint32_t* dst = &g_vram32[py * W32 + px];
            uint32_t d = *dst;
            if (g_maskCheck && (d & 0x01000000))
                return;
            int cr = src.r, cg = src.g, cb = src.b;
            bool blend = src.blend, dither = src.dither;
            uint32_t maskBit = src.maskBit;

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

        // The four blend modes over what is there (d), as Write does them without dithering; mask bit left out.
        inline uint32_t Blend(int mode, uint32_t d, int r, int g, int b)
        {
            int cr, cg, cb;
            if (!g_trueColor)
            {
                r >>= 3;
                g >>= 3;
                b >>= 3;
                int br = (d >> 3) & 31, bg = (d >> 11) & 31, bb = (d >> 19) & 31;
                switch (mode)
                {
                case 0: cr = (br + r) >> 1; cg = (bg + g) >> 1; cb = (bb + b) >> 1; break;
                case 1: cr = std::min(31, br + r); cg = std::min(31, bg + g); cb = std::min(31, bb + b); break;
                case 2: cr = std::max(0, br - r); cg = std::max(0, bg - g); cb = std::max(0, bb - b); break;
                default: cr = std::min(31, br + (r >> 2)); cg = std::min(31, bg + (g >> 2)); cb = std::min(31, bb + (b >> 2)); break;
                }
                return uint32_t(Expand5(uint32_t(cr))) | uint32_t(Expand5(uint32_t(cg))) << 8 | uint32_t(Expand5(uint32_t(cb))) << 16;
            }
            int br = d & 0xFF, bg = (d >> 8) & 0xFF, bb = (d >> 16) & 0xFF;
            switch (mode)
            {
            case 0: cr = (br + r) >> 1; cg = (bg + g) >> 1; cb = (bb + b) >> 1; break;
            case 1: cr = std::min(255, br + r); cg = std::min(255, bg + g); cb = std::min(255, bb + b); break;
            case 2: cr = std::max(0, br - r); cg = std::max(0, bg - g); cb = std::max(0, bb - b); break;
            default: cr = std::min(255, br + (r >> 2)); cg = std::min(255, bg + (g >> 2)); cb = std::min(255, bb + (b >> 2)); break;
            }
            return uint32_t(cr) | uint32_t(cg) << 8 | uint32_t(cb) << 16;
        }

        // Shades and writes one pixel at internal resolution coordinates. r, g, b: 8 bit shading color.
        inline void Plot(const Shader& s, int px, int py, int r, int g, int b, uint32_t u, uint32_t v, bool dither)
        {
            if (g_maskCheck && (g_vram32[py * W32 + px] & 0x01000000))
                return;
            Source src;
            if (Shade(s, r, g, b, u, v, dither, src))
                Write(s, px, py, src);
        }

        void ParallelRows(int a, int b, const std::function<void(int, int)>& fn);

        // A screen-aligned block of texels mapped one to one (a sprite, or a quad drawn like one). Each texel is
        // fetched and shaded once and then written to all its sub-pixels, which at higher scales is most of the
        // work saved, and neighbouring texels can't bleed in at the edges.
        void DrawSprite(const Shader& s, int x, int y, int w, int h, uint32_t u0, uint32_t v0, bool flipX, bool flipY,
            int r, int g, int b, bool dither)
        {
            int nx0 = std::max(x, g_areaX1), nx1 = std::min(x + w, g_areaX2 + 1) - 1;
            int ny0 = std::max(y, g_areaY1), ny1 = std::min(y + h, g_areaY2 + 1) - 1;
            nx0 = std::max(nx0, 0);
            ny0 = std::max(ny0, 0);
            nx1 = std::min(nx1, VRAM_W - 1);
            ny1 = std::min(ny1, VRAM_H - 1);
            if (nx0 > nx1 || ny0 > ny1)
                return;
            static const bool exact = getenv("MEW_GPU_EXACT") != nullptr;
            bool opaqueFast = !g_maskCheck && !g_trackIds && !(dither && !g_trueColor) && !exact;
            auto rows = [&](int ra, int rb) {
                for (int ny = ra; ny <= rb; ny++)
                {
                    int dy = ny - y;
                    uint32_t v = flipY ? v0 - uint32_t(dy) : v0 + uint32_t(dy);
                    for (int nx = nx0; nx <= nx1; nx++)
                    {
                        int dx = nx - x;
                        uint32_t u = flipX ? u0 - uint32_t(dx) : u0 + uint32_t(dx);
                        Source src;
                        if (!Shade(s, r, g, b, u, v, dither, src))
                            continue;
                        if (opaqueFast && !src.blend)
                        {
                            // Not blended, no dithering, no mask test: the color doesn't depend on what is there, so
                            // it is worked out once and the block filled.
                            uint32_t out;
                            if (g_trueColor)
                                out = uint32_t(src.r) | uint32_t(src.g) << 8 | uint32_t(src.b) << 16 | src.maskBit << 24;
                            else
                                out = uint32_t(Expand5(uint32_t(src.r) >> 3)) | uint32_t(Expand5(uint32_t(src.g) >> 3)) << 8 |
                                    uint32_t(Expand5(uint32_t(src.b) >> 3)) << 16 | src.maskBit << 24;
                            uint32_t* row = &g_vram32[size_t(ny) * S * W32 + size_t(nx) * S];
                            for (int sy = 0; sy < S; sy++, row += W32)
                                for (int sx = 0; sx < S; sx++)
                                    row[sx] = out;
                            g_vram16[ny * VRAM_W + nx] = To16(out);
                            continue;
                        }
                        if (opaqueFast)
                        {
                            // Blended, nothing else to test: the blend inline over the block.
                            uint32_t* row = &g_vram32[size_t(ny) * S * W32 + size_t(nx) * S];
                            uint32_t mask = src.maskBit << 24;
                            for (int sy = 0; sy < S; sy++, row += W32)
                                for (int sx = 0; sx < S; sx++)
                                    row[sx] = Blend(s.semiMode, row[sx], src.r, src.g, src.b) | mask;
                            g_vram16[ny * VRAM_W + nx] = To16(g_vram32[size_t(ny) * S * W32 + size_t(nx) * S]);
                            continue;
                        }
                        for (int sy = 0; sy < S; sy++)
                            for (int sx = 0; sx < S; sx++)
                                Write(s, nx * S + sx, ny * S + sy, src);
                    }
                }
            };
            // Large sprites at higher scales are split among threads by native rows.
            int64_t area = int64_t(nx1 - nx0 + 1) * (ny1 - ny0 + 1) * S * S;
            if (S > 1 && area >= 60000 && g_options.threads > 1)
                ParallelRows(ny0, ny1, rows);
            else
                rows(ny0, ny1);
        }

        // A quad that is really a sprite or a box: screen aligned, one color, and if textured, one texel per pixel. Fills the
        // arguments for DrawSprite. The pixels covered and the texels read are the same as the polygon rules give.
        struct QuadVertex
        {
            int x, y, u, v, r, g, b;
        };
        bool AsSprite(const QuadVertex* q, bool textured, int& x, int& y, int& w, int& h, int& u0, int& v0, bool& flipX, bool& flipY)
        {
            for (int k = 1; k < 4; k++)
                if (q[k].r != q[0].r || q[k].g != q[0].g || q[k].b != q[0].b)
                    return false;
            int minX = std::min({ q[0].x, q[1].x, q[2].x, q[3].x }), maxX = std::max({ q[0].x, q[1].x, q[2].x, q[3].x });
            int minY = std::min({ q[0].y, q[1].y, q[2].y, q[3].y }), maxY = std::max({ q[0].y, q[1].y, q[2].y, q[3].y });
            if (maxX <= minX || maxY <= minY || maxX - minX >= 1024 || maxY - minY >= 512)
                return false;
            const QuadVertex *tl = nullptr, *tr = nullptr, *bl = nullptr, *br = nullptr;
            for (int k = 0; k < 4; k++)
            {
                const QuadVertex& p = q[k];
                if (p.x != minX && p.x != maxX)
                    return false;
                if (p.y != minY && p.y != maxY)
                    return false;
                const QuadVertex*& slot = p.y == minY ? (p.x == minX ? tl : tr) : (p.x == minX ? bl : br);
                if (slot)
                    return false;
                slot = &p;
            }
            // The quad is split into triangles 0-1-2 and 1-2-3: together they must cover the rectangle, so the
            // diagonal 1-2 must join opposite corners.
            bool diag12 = (&q[1] == tl && &q[2] == br) || (&q[1] == br && &q[2] == tl) || (&q[1] == tr && &q[2] == bl) ||
                (&q[1] == bl && &q[2] == tr);
            if (!diag12)
                return false;
            int width = maxX - minX, height = maxY - minY;
            x = minX;
            y = minY;
            w = width;
            h = height;
            if (!textured)
            {
                u0 = v0 = 0;
                flipX = flipY = false;
                return true;
            }
            if (tr->v != tl->v || bl->u != tl->u || br->u != tr->u || br->v != bl->v)
                return false;
            if (std::abs(tr->u - tl->u) != width || std::abs(bl->v - tl->v) != height)
                return false;
            u0 = tl->u;
            v0 = tl->v;
            flipX = tr->u < tl->u;
            flipY = bl->v < tl->v;
            return true;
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

        // Draws rows [a, b] of a large primitive on several threads (the rows touch different pixels). The calling
        // thread takes part and returns when all rows are done.
        class RowPool
        {
        public:
            explicit RowPool(int workers)
            {
                for (int i = 0; i < workers; i++)
                    m_threads.emplace_back([this] { Work(); });
            }
            ~RowPool()
            {
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_quit = true;
                }
                m_wake.notify_all();
                for (auto& t : m_threads)
                    t.join();
            }
            int Workers() const { return int(m_threads.size()); }
            void Run(int a, int b, int chunk, const std::function<void(int, int)>& fn)
            {
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_fn = &fn;
                    m_a = a;
                    m_b = b;
                    m_chunk = chunk;
                    m_next = a;
                    m_busy = int(m_threads.size());
                    m_generation++;
                }
                m_wake.notify_all();
                Take();
                std::unique_lock<std::mutex> lock(m_mutex);
                m_done.wait(lock, [this] { return m_busy == 0; });
                m_fn = nullptr;
            }

        private:
            void Take()
            {
                for (;;)
                {
                    int start = m_next.fetch_add(m_chunk);
                    if (start > m_b)
                        return;
                    (*m_fn)(start, std::min(start + m_chunk - 1, m_b));
                }
            }
            void Work()
            {
                uint64_t seen = 0;
                for (;;)
                {
                    {
                        std::unique_lock<std::mutex> lock(m_mutex);
                        m_wake.wait(lock, [&] { return m_quit || m_generation != seen; });
                        if (m_quit)
                            return;
                        seen = m_generation;
                    }
                    Take();
                    {
                        std::lock_guard<std::mutex> lock(m_mutex);
                        m_busy--;
                    }
                    m_done.notify_one();
                }
            }
            std::vector<std::thread> m_threads;
            std::mutex m_mutex;
            std::condition_variable m_wake, m_done;
            const std::function<void(int, int)>* m_fn = nullptr;
            int m_a = 0, m_b = 0, m_chunk = 1, m_busy = 0;
            std::atomic<int> m_next{ 0 };
            uint64_t m_generation = 0;
            bool m_quit = false;
        };

        void ParallelRows(int a, int b, const std::function<void(int, int)>& fn)
        {
            static RowPool pool(std::max(1, g_options.threads - 1));
            int rows = b - a + 1;
            int parts = (pool.Workers() + 1) * 3;
            pool.Run(a, b, std::max(S, (rows + parts - 1) / parts), fn);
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
                // Value at internal pixel (x0, y0); rounding as the hardware does, half up. Above scale 1 each
                // sub-pixel samples at its own centre within the native pixel (offsets -(S-1)/2S .. +(S-1)/2S), so
                // rounding never reaches past the texels the native pixel would read: sampling at the sub-pixel's
                // corner instead reaches the next texel at the far edge, which shows tile seams as lines.
                gr.base = (int64_t(va) << 32) + (int64_t(1) << 31) + gx * (2 * (x0 - a.x * S) + 1 - S) / (2 * S) +
                    gy * (2 * (y0 - a.y * S) + 1 - S) / (2 * S);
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
            // MEW_GPU_EXACT: every pixel through Write (to check the shortcuts draw the same).
            static const bool exact = getenv("MEW_GPU_EXACT") != nullptr;
            bool opaqueFast = !g_maskCheck && !g_trackIds && !exact;
            // Rows [ra, rb] of the triangle. Rows are independent, so large triangles are split among threads.
            auto rows = [&](int ra, int rb) {
                int64_t k = ra - y0;
                Edge f0 = e0, f1 = e1, f2 = e2;
                f0.value += f0.dy * k;
                f1.value += f1.dy * k;
                f2.value += f2.dy * k;
                int64_t rBase = gR.base + gR.dy * k, gBase = gG.base + gG.dy * k, bBase = gB.base + gB.dy * k;
                int64_t uBase = gU.base + gU.dy * k, vBase = gV.base + gV.dy * k;
                for (int py = ra; py <= rb; py++)
                {
                    int64_t w0 = f0.value, w1 = f1.value, w2 = f2.value;
                    int64_t r = rBase, g = gBase, bl = bBase, u = uBase, v = vBase;
                    bool inside = false;
                    // At higher scales neighbouring sub-pixels usually read the same texel: shade it once.
                    uint32_t lastU = ~0u, lastV = ~0u;
                    bool lastShown = false, lastDirect = false;
                    uint32_t lastOut = 0;
                    Source last{};
                    for (int px = x0; px <= x1; px++)
                    {
                        if ((w0 | w1 | w2) >= 0)
                        {
                            inside = true;
                            if (gouraud)
                            {
                                int cr = std::clamp(int(r >> 32), 0, 255);
                                int cg = std::clamp(int(g >> 32), 0, 255);
                                int cb = std::clamp(int(bl >> 32), 0, 255);
                                Plot(s, px, py, cr, cg, cb, uint32_t(u >> 32), uint32_t(v >> 32), flatDither);
                            }
                            else
                            {
                                uint32_t tu = uint32_t(u >> 32), tv = uint32_t(v >> 32);
                                if (tu != lastU || tv != lastV)
                                {
                                    lastU = tu;
                                    lastV = tv;
                                    lastShown = Shade(s, a.r, a.g, a.b, tu, tv, flatDither, last);
                                    // Opaque and nothing to test: the final colour is the same for every sub-pixel
                                    // of this texel.
                                    lastDirect = lastShown && opaqueFast && !last.blend && !(last.dither && !g_trueColor);
                                    if (lastDirect)
                                        lastOut = g_trueColor
                                            ? uint32_t(last.r) | uint32_t(last.g) << 8 | uint32_t(last.b) << 16 | last.maskBit << 24
                                            : uint32_t(Expand5(uint32_t(last.r) >> 3)) | uint32_t(Expand5(uint32_t(last.g) >> 3)) << 8 |
                                                  uint32_t(Expand5(uint32_t(last.b) >> 3)) << 16 | last.maskBit << 24;
                                }
                                if (lastDirect)
                                {
                                    g_vram32[size_t(py) * W32 + px] = lastOut;
                                    if (S == 1)
                                        g_vram16[py * VRAM_W + px] = To16(lastOut);
                                    else if ((px % S) == 0 && (py % S) == 0)
                                        g_vram16[(py / S) * VRAM_W + px / S] = To16(lastOut);
                                }
                                else if (lastShown && opaqueFast && !(last.dither && !g_trueColor))
                                {
                                    // Blended, nothing else to test.
                                    uint32_t& dst = g_vram32[size_t(py) * W32 + px];
                                    dst = Blend(s.semiMode, dst, last.r, last.g, last.b) | last.maskBit << 24;
                                    if (S == 1)
                                        g_vram16[py * VRAM_W + px] = To16(dst);
                                    else if ((px % S) == 0 && (py % S) == 0)
                                        g_vram16[(py / S) * VRAM_W + px / S] = To16(dst);
                                }
                                else if (lastShown)
                                    Write(s, px, py, last);
                            }
                        }
                        else if (inside)
                            break; // Triangles are convex: once out again, the row is done.
                        w0 += f0.dx;
                        w1 += f1.dx;
                        w2 += f2.dx;
                        r += gR.dx;
                        g += gG.dx;
                        bl += gB.dx;
                        u += gU.dx;
                        v += gV.dx;
                    }
                    f0.value += f0.dy;
                    f1.value += f1.dy;
                    f2.value += f2.dy;
                    rBase += gR.dy;
                    gBase += gG.dy;
                    bBase += gB.dy;
                    uBase += gU.dy;
                    vBase += gV.dy;
                }
            };
            int64_t area = int64_t(x1 - x0 + 1) * (y1 - y0 + 1);
            if (area >= 60000 && g_options.threads > 1)
                ParallelRows(y0, y1, rows);
            else
                rows(y0, y1);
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
            if (quad && g_options.spriteQuads)
            {
                QuadVertex q[4];
                for (int k = 0; k < 4; k++)
                    q[k] = { v[k].x, v[k].y, v[k].u, v[k].v, v[k].r, v[k].g, v[k].b };
                int x, y, w, h, u0, v0;
                bool flipX, flipY;
                if (AsSprite(q, textured, x, y, w, h, u0, v0, flipX, flipY))
                {
                    g_profKind = 1;
                    g_drawCount++;
                    // Dithering as the triangles would: Gouraud shading or a modulated texture.
                    DrawSprite(s, x, y, w, h, uint32_t(u0), uint32_t(v0), flipX, flipY, v[0].r, v[0].g, v[0].b,
                        s.dither && (gouraud || (textured && !s.raw)));
                    return;
                }
            }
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
            DrawSprite(s, x, y, w, h, u0, v0, flipX, flipY, r, g, b, false);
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
            if (g_dmaLog && w * h >= 4096)
                fprintf(stderr, "[gpu] fill %d,%d %dx%d %04X (pc %08X)\n", x, y, w, h, p16, g_cpu.pc);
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
            if (g_dmaLog)
                fprintf(stderr, "[gpu] copy %d,%d -> %d,%d %dx%d (pc %08X)\n", sx, sy, dx, dy, w, h, g_cpu.pc);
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
            uint64_t t = g_options.profile ? __rdtsc() : 0;
            struct Done
            {
                uint64_t t;
                ~Done()
                {
                    if (t)
                        g_profTicks[4] += __rdtsc() - t;
                }
            } done{ t };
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

        void ExecuteCommand();
        void Execute()
        {
            if (!g_options.profile)
            {
                ExecuteCommand();
                return;
            }
            uint32_t op = g_cmd[0] >> 24;
            g_profKind = op < 0x40 ? 0 : op < 0x60 ? 0 : op < 0x80 ? 2 : 3;
            uint64_t t = __rdtsc();
            ExecuteCommand();
            g_profTicks[g_profKind] += __rdtsc() - t;
        }

        void ExecuteCommand()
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
                if (g_dmaLog)
                    fprintf(stderr, "[gpu] vblank\n");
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
            // CPU cycles from GPU cycles by the real clock ratio (CPU 33.8688 MHz; GPU 53.693175 MHz NTSC,
            // 53.203425 MHz PAL), which gives 59.826 frames a second. (7/11 is close but makes frames 0.9% long, and
            // the sound, made by CPU time, then runs ahead of the frame rate the host keeps.)
            const int64_t cpuHz = 33868800, gpuHz = Pal() ? 53203425 : 53693175;
            g_gpuFraction += int64_t(perLine) * cpuHz;
            int64_t cpu = g_gpuFraction / gpuHz;
            g_gpuFraction -= cpu * gpuHz;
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
        case 0x05:
            g_dispX = int(v & 0x3FE);
            g_dispY = int((v >> 10) & 0x1FF);
            if (g_dmaLog)
                fprintf(stderr, "[gpu] display at %d,%d\n", g_dispX, g_dispY);
            break;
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

    void TakeProfile(double out[5])
    {
        // The TSC runs at the base clock (about 2.8 GHz on this kind of CPU); good enough for comparing.
        for (int i = 0; i < 5; i++)
        {
            out[i] = double(g_profTicks[i]) / 2.8e6;
            g_profTicks[i] = 0;
        }
    }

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

namespace psx::hw
{
    void GpuState(state::Stream& s)
    {
        s.Section(state::Tag("GPU "));
        SchedHandler(EV_GPU, OnLine);
        s.Bytes(g_vram16, sizeof(g_vram16));
        // The drawn picture at the resolution in use. A state made at another resolution gets the native picture
        // scaled up instead.
        int scale = S;
        s.Do(scale);
        if (s.Loading() && scale != S)
        {
            std::vector<uint32_t> skip;
            s.Do(skip);
            for (int y = 0; y < VRAM_H; y++)
                for (int x = 0; x < VRAM_W; x++)
                    PutNative(x, y, g_vram16[y * VRAM_W + x]);
        }
        else
        {
            size_t size = g_vram32.size();
            s.Do(g_vram32);
            if (s.Loading() && g_vram32.size() != size)
                s.Fail();
        }
        s.Do(g_drawMode);
        s.Do(g_texWindow);
        s.Do(g_areaX1);
        s.Do(g_areaY1);
        s.Do(g_areaX2);
        s.Do(g_areaY2);
        s.Do(g_offsetX);
        s.Do(g_offsetY);
        s.Do(g_maskSet);
        s.Do(g_maskCheck);
        s.Do(g_textureDisableAllowed);
        s.Do(g_dispX);
        s.Do(g_dispY);
        s.Do(g_hx1);
        s.Do(g_hx2);
        s.Do(g_vy1);
        s.Do(g_vy2);
        s.Do(g_dispMode);
        s.Do(g_dispDisabled);
        s.Do(g_dmaDir);
        s.Do(g_irq);
        s.Do(g_cmd);
        s.Do(g_cmdLen);
        s.Do(g_cmdNeeded);
        s.Do(g_polyline);
        s.Do(g_xfer);
        s.Do(g_xX);
        s.Do(g_xY);
        s.Do(g_xW);
        s.Do(g_xH);
        s.Do(g_xI);
        s.Do(g_line);
        s.Do(g_gpuFraction);
        s.Do(g_field);
        s.Do(g_inVblank);
        s.Do(g_gpuReadLatch);
    }
}
