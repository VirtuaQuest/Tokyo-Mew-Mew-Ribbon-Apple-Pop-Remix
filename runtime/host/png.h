#pragma once
// Writes an RGBA image as a PNG (stored, uncompressed deflate: no zlib needed).
#include <cstdint>
#include <cstdio>
#include "../../common/portable.h"
#include <filesystem>
#include <vector>

namespace host
{
    inline uint32_t Crc32(const uint8_t* data, size_t n, uint32_t crc = 0)
    {
        static uint32_t table[256];
        static bool made;
        if (!made)
        {
            for (uint32_t i = 0; i < 256; i++)
            {
                uint32_t c = i;
                for (int k = 0; k < 8; k++)
                    c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                table[i] = c;
            }
            made = true;
        }
        crc = ~crc;
        for (size_t i = 0; i < n; i++)
            crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
        return ~crc;
    }

    inline bool WritePng(const std::filesystem::path& path, const uint8_t* rgba, int w, int h)
    {
        std::vector<uint8_t> raw;
        raw.reserve(size_t(h) * (w * 4 + 1));
        for (int y = 0; y < h; y++)
        {
            raw.push_back(0);
            raw.insert(raw.end(), rgba + size_t(y) * w * 4, rgba + size_t(y + 1) * w * 4);
        }
        std::vector<uint8_t> z = { 0x78, 0x01 };
        size_t pos = 0;
        while (pos < raw.size() || raw.empty())
        {
            size_t n = std::min<size_t>(65535, raw.size() - pos);
            bool last = pos + n >= raw.size();
            z.push_back(last ? 1 : 0);
            z.push_back(uint8_t(n));
            z.push_back(uint8_t(n >> 8));
            z.push_back(uint8_t(~n));
            z.push_back(uint8_t(~n >> 8));
            z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
            pos += n;
            if (raw.empty())
                break;
        }
        uint32_t a = 1, b = 0;
        for (uint8_t v : raw)
        {
            a = (a + v) % 65521;
            b = (b + a) % 65521;
        }
        uint32_t adler = (b << 16) | a;
        z.push_back(uint8_t(adler >> 24));
        z.push_back(uint8_t(adler >> 16));
        z.push_back(uint8_t(adler >> 8));
        z.push_back(uint8_t(adler));

        FILE* f = portable::Open(path, "wb");
        if (!f)
            return false;
        auto be32 = [&](uint32_t v) {
            uint8_t b4[4] = { uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v) };
            fwrite(b4, 1, 4, f);
        };
        auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
            be32(uint32_t(data.size()));
            std::vector<uint8_t> body(type, type + 4);
            body.insert(body.end(), data.begin(), data.end());
            fwrite(body.data(), 1, body.size(), f);
            be32(Crc32(body.data(), body.size()));
        };
        const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
        fwrite(sig, 1, 8, f);
        std::vector<uint8_t> ihdr = {
            uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w),
            uint8_t(h >> 24), uint8_t(h >> 16), uint8_t(h >> 8), uint8_t(h),
            8, 6, 0, 0, 0,
        };
        chunk("IHDR", ihdr);
        chunk("IDAT", z);
        chunk("IEND", {});
        fclose(f);
        return true;
    }
}
