#include "assets.h"
#include "png.h"
#include "../hw/gpu.h"
#include "../hw/input.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace host::assets
{
    namespace
    {
        struct Image
        {
            int w = 0, h = 0;
            std::vector<uint8_t> rgba;
            uint8_t* At(int x, int y) { return &rgba[(size_t(y) * w + x) * 4]; }
        };

        int g_written;

        // A region of the displayed picture, with everything drawn by the frame's first primitives (the background)
        // made transparent.
        Image Cut(int x0, int y0, int x1, int y1)
        {
            psx::gpu::Display d = psx::gpu::GetDisplay();
            const uint32_t* ids = psx::gpu::PrimitiveIds();
            // The background: whatever last wrote the corners of the picture.
            uint32_t background = 0;
            int corners[4][2] = { { 4, 4 }, { d.width - 5, 4 }, { 4, d.height - 5 }, { d.width - 5, d.height - 5 } };
            for (auto& c : corners)
            {
                int vx = (d.x + c[0]) & 1023, vy = (d.y + c[1]) & 511;
                background = std::max(background, ids[vy * 1024 + vx]);
            }
            Image img;
            img.w = x1 - x0;
            img.h = y1 - y0;
            img.rgba.assign(size_t(img.w) * img.h * 4, 0);
            for (int y = 0; y < img.h; y++)
                for (int x = 0; x < img.w; x++)
                {
                    int vx = (d.x + x0 + x) & 1023, vy = (d.y + y0 + y) & 511;
                    uint16_t p = d.vram16[vy * 1024 + vx];
                    uint8_t* o = img.At(x, y);
                    o[0] = uint8_t((p & 31) << 3 | (p & 31) >> 2);
                    o[1] = uint8_t(((p >> 5) & 31) << 3 | ((p >> 5) & 31) >> 2);
                    o[2] = uint8_t(((p >> 10) & 31) << 3 | ((p >> 10) & 31) >> 2);
                    o[3] = ids[vy * 1024 + vx] > background ? 255 : 0;
                }
            return img;
        }

        // Makes the background around a picture transparent: a flood fill from the edges over pixels that look like
        // the background (greens and yellows: more green than red), which the pink and white of Masha never are.
        void KeyOutFromEdges(Image& img)
        {
            auto background = [&](int x, int y) {
                uint8_t* p = img.At(x, y);
                return p[1] > p[0] + 8;
            };
            std::vector<uint8_t> seen(size_t(img.w) * img.h, 0);
            std::deque<std::pair<int, int>> q;
            for (int x = 0; x < img.w; x++)
            {
                q.push_back({ x, 0 });
                q.push_back({ x, img.h - 1 });
            }
            for (int y = 0; y < img.h; y++)
            {
                q.push_back({ 0, y });
                q.push_back({ img.w - 1, y });
            }
            while (!q.empty())
            {
                auto [x, y] = q.front();
                q.pop_front();
                if (x < 0 || y < 0 || x >= img.w || y >= img.h || seen[size_t(y) * img.w + x])
                    continue;
                seen[size_t(y) * img.w + x] = 1;
                if (!background(x, y))
                    continue;
                img.At(x, y)[3] = 0;
                q.push_back({ x + 1, y });
                q.push_back({ x - 1, y });
                q.push_back({ x, y + 1 });
                q.push_back({ x, y - 1 });
            }
        }

        // Keeps only the opaque part connected to the middle (drops stray stars and text at the edges).
        void KeepMiddle(Image& img)
        {
            std::vector<uint8_t> keep(size_t(img.w) * img.h, 0);
            std::deque<std::pair<int, int>> q;
            int cx = img.w / 2, cy = img.h / 2;
            // Start from the opaque pixel nearest the middle.
            for (int r = 0; r < std::max(img.w, img.h) && q.empty(); r++)
                for (int dy = -r; dy <= r && q.empty(); dy++)
                    for (int dx = -r; dx <= r && q.empty(); dx++)
                    {
                        int x = cx + dx, y = cy + dy;
                        if (x >= 0 && y >= 0 && x < img.w && y < img.h && img.At(x, y)[3])
                            q.push_back({ x, y });
                    }
            while (!q.empty())
            {
                auto [x, y] = q.front();
                q.pop_front();
                if (x < 0 || y < 0 || x >= img.w || y >= img.h || keep[size_t(y) * img.w + x] || !img.At(x, y)[3])
                    continue;
                keep[size_t(y) * img.w + x] = 1;
                q.push_back({ x + 1, y });
                q.push_back({ x - 1, y });
                q.push_back({ x, y + 1 });
                q.push_back({ x, y - 1 });
            }
            for (int y = 0; y < img.h; y++)
                for (int x = 0; x < img.w; x++)
                    if (!keep[size_t(y) * img.w + x])
                        img.At(x, y)[3] = 0;
        }

        Image Trim(Image& img, int pad, bool square)
        {
            int minX = img.w, minY = img.h, maxX = -1, maxY = -1;
            for (int y = 0; y < img.h; y++)
                for (int x = 0; x < img.w; x++)
                    if (img.At(x, y)[3])
                    {
                        minX = std::min(minX, x);
                        maxX = std::max(maxX, x);
                        minY = std::min(minY, y);
                        maxY = std::max(maxY, y);
                    }
            Image out;
            if (maxX < 0)
                return out;
            int w = maxX - minX + 1 + pad * 2, h = maxY - minY + 1 + pad * 2;
            if (square)
                w = h = std::max(w, h);
            out.w = w;
            out.h = h;
            out.rgba.assign(size_t(w) * h * 4, 0);
            int ox = (w - (maxX - minX + 1)) / 2, oy = (h - (maxY - minY + 1)) / 2;
            for (int y = minY; y <= maxY; y++)
                for (int x = minX; x <= maxX; x++)
                    memcpy(out.At(x - minX + ox, y - minY + oy), img.At(x, y), 4);
            return out;
        }

        // Resampling with premultiplied alpha: box filter down, bilinear up.
        Image Resize(Image& src, int w, int h)
        {
            Image out;
            out.w = w;
            out.h = h;
            out.rgba.assign(size_t(w) * h * 4, 0);
            double sx = double(src.w) / w, sy = double(src.h) / h;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    double acc[4] = { 0, 0, 0, 0 }, weight = 0;
                    if (sx >= 1.0)
                    {
                        int x0 = int(x * sx), x1 = std::max(x0 + 1, int((x + 1) * sx)), y0 = int(y * sy), y1 = std::max(y0 + 1, int((y + 1) * sy));
                        for (int yy = y0; yy < y1 && yy < src.h; yy++)
                            for (int xx = x0; xx < x1 && xx < src.w; xx++)
                            {
                                uint8_t* p = src.At(xx, yy);
                                double a = p[3] / 255.0;
                                acc[0] += p[0] * a;
                                acc[1] += p[1] * a;
                                acc[2] += p[2] * a;
                                acc[3] += p[3];
                                weight += 1;
                            }
                    }
                    else
                    {
                        double fx = (x + 0.5) * sx - 0.5, fy = (y + 0.5) * sy - 0.5;
                        int ix = int(std::floor(fx)), iy = int(std::floor(fy));
                        double tx = fx - ix, ty = fy - iy;
                        for (int k = 0; k < 4; k++)
                        {
                            int xx = std::clamp(ix + (k & 1), 0, src.w - 1), yy = std::clamp(iy + (k >> 1), 0, src.h - 1);
                            double wgt = ((k & 1) ? tx : 1 - tx) * ((k >> 1) ? ty : 1 - ty);
                            uint8_t* p = src.At(xx, yy);
                            double a = p[3] / 255.0;
                            acc[0] += p[0] * a * wgt;
                            acc[1] += p[1] * a * wgt;
                            acc[2] += p[2] * a * wgt;
                            acc[3] += p[3] * wgt;
                            weight += wgt;
                        }
                    }
                    uint8_t* o = out.At(x, y);
                    double alpha = acc[3] / weight;
                    double a = alpha / 255.0;
                    for (int c = 0; c < 3; c++)
                        o[c] = uint8_t(std::clamp(a > 0 ? acc[c] / weight / a : 0.0, 0.0, 255.0));
                    o[3] = uint8_t(std::clamp(alpha, 0.0, 255.0));
                }
            return out;
        }

        // Nearest neighbour enlargement, to keep pixel art sharp before smoothing.
        Image Enlarge(Image& src, int k)
        {
            Image out;
            out.w = src.w * k;
            out.h = src.h * k;
            out.rgba.resize(size_t(out.w) * out.h * 4);
            for (int y = 0; y < out.h; y++)
                for (int x = 0; x < out.w; x++)
                    memcpy(out.At(x, y), src.At(x / k, y / k), 4);
            return out;
        }

        std::vector<uint8_t> PngBytes(Image& img, const fs::path& temp)
        {
            WritePng(temp, img.rgba.data(), img.w, img.h);
            std::ifstream in(temp, std::ios::binary);
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            in.close();
            std::error_code ec;
            fs::remove(temp, ec);
            return bytes;
        }

        // An .ico of PNG images.
        void WriteIco(const fs::path& path, Image& square, const fs::path& tempDir)
        {
            const int sizes[] = { 256, 64, 48, 32, 24, 16 };
            std::vector<std::vector<uint8_t>> pngs;
            Image big = Enlarge(square, std::max(1, 512 / std::max(square.w, 1)));
            for (int s : sizes)
            {
                Image r = Resize(big, s, s);
                pngs.push_back(PngBytes(r, tempDir / "icon_tmp.png"));
            }
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            auto u16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
            auto u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
            u16(0);
            u16(1);
            u16(uint16_t(std::size(sizes)));
            uint32_t offset = 6 + 16 * uint32_t(std::size(sizes));
            for (size_t i = 0; i < std::size(sizes); i++)
            {
                uint8_t dim = sizes[i] >= 256 ? 0 : uint8_t(sizes[i]);
                out.put(char(dim));
                out.put(char(dim));
                out.put(0);
                out.put(0);
                u16(1);
                u16(32);
                u32(uint32_t(pngs[i].size()));
                u32(offset);
                offset += uint32_t(pngs[i].size());
            }
            for (auto& p : pngs)
                out.write(reinterpret_cast<const char*>(p.data()), std::streamsize(p.size()));
        }
    }

    uint16_t ScriptedButtons(uint64_t frame)
    {
        using namespace psx::input;
        // Through the warning screen and the opening, to the title.
        const struct { uint64_t at; uint16_t buttons; } presses[] = {
            { 700, START }, { 900, CIRCLE }, { 1100, START }, { 1300, CIRCLE }, { 1500, CIRCLE }, { 1700, CIRCLE }, { 1900, CROSS }, { 2100, CIRCLE },
        };
        for (auto& p : presses)
            if (frame >= p.at && frame < p.at + 6)
                return p.buttons;
        return 0;
    }

    void OnFrame(uint64_t frame, const fs::path& outDir)
    {
        if (frame == ICON_FRAME)
        {
            std::error_code ec;
            fs::create_directories(outDir, ec);
            // Masha, on the screen after the memory card check. That screen is one picture, so she is cut from its green.
            psx::gpu::Display d = psx::gpu::GetDisplay();
            Image masha = Cut(d.width * 35 / 320, d.height * 40 / 234, d.width * 108 / 320, d.height * 111 / 234);
            for (size_t i = 3; i < masha.rgba.size(); i += 4)
                masha.rgba[i] = 255;
            KeyOutFromEdges(masha);
            KeepMiddle(masha);
            Image square = Trim(masha, 2, true);
            if (square.w > 16)
            {
                WriteIco(outDir / "icon.ico", square, outDir);
                Image big = Enlarge(square, 4);
                Image r = Resize(big, 256, 256);
                WritePng(outDir / "icon.png", r.rgba.data(), r.w, r.h);
                g_written++;
                fprintf(stderr, "[assets] icon from frame %llu (%d x %d)\n", (unsigned long long)frame, square.w, square.h);
            }
            else
                fprintf(stderr, "[assets] no icon found at frame %llu\n", (unsigned long long)frame);
        }
        if ((frame == LOGO_FRAME || frame == ICON_FRAME) && getenv("MEW_DUMP_IDS"))
        {
            // Debugging the cut: the displayed picture's primitive ids.
            psx::gpu::Display d = psx::gpu::GetDisplay();
            const uint32_t* ids = psx::gpu::PrimitiveIds();
            fs::path p = outDir / ("ids_" + std::to_string(frame) + ".bin");
            std::ofstream f(p, std::ios::binary);
            int dims[2] = { d.width, d.height };
            f.write(reinterpret_cast<const char*>(dims), 8);
            for (int y = 0; y < d.height; y++)
                for (int x = 0; x < d.width; x++)
                {
                    uint32_t id = ids[((d.y + y) & 511) * 1024 + ((d.x + x) & 1023)];
                    f.write(reinterpret_cast<const char*>(&id), 4);
                }
        }
        if (frame == LOGO_FRAME)
        {
            // The logo on the title screen.
            psx::gpu::Display d = psx::gpu::GetDisplay();
            Image logo = Cut(d.width * 20 / 320, 0, d.width * 300 / 320, d.height * 182 / 234);
            KeepMiddle(logo);
            Image trimmed = Trim(logo, 2, false);
            if (trimmed.w > 64)
            {
                Image big = Enlarge(trimmed, 2);
                WritePng(outDir / "logo.png", big.rgba.data(), big.w, big.h);
                g_written++;
                fprintf(stderr, "[assets] logo from frame %llu (%d x %d)\n", (unsigned long long)frame, trimmed.w, trimmed.h);
            }
            else
                fprintf(stderr, "[assets] no logo found at frame %llu\n", (unsigned long long)frame);
        }
    }

    bool Done() { return g_written >= 2; }
}
