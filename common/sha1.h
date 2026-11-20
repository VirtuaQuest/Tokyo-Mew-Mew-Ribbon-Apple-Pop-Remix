#pragma once
// SHA-1, for recognising the version of the game a copy is.
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace sha1
{
    inline std::string Hex(const uint8_t* data, size_t size)
    {
        uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
        std::vector<uint8_t> m(data, data + size);
        uint64_t bits = uint64_t(size) * 8;
        m.push_back(0x80);
        while (m.size() % 64 != 56)
            m.push_back(0);
        for (int i = 7; i >= 0; i--)
            m.push_back(uint8_t(bits >> (i * 8)));
        auto rol = [](uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
        for (size_t chunk = 0; chunk < m.size(); chunk += 64)
        {
            uint32_t w[80];
            for (int i = 0; i < 16; i++)
                w[i] = uint32_t(m[chunk + i * 4]) << 24 | uint32_t(m[chunk + i * 4 + 1]) << 16 | uint32_t(m[chunk + i * 4 + 2]) << 8 | m[chunk + i * 4 + 3];
            for (int i = 16; i < 80; i++)
                w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
            uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
            for (int i = 0; i < 80; i++)
            {
                uint32_t f, k;
                if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
                else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
                else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
                else { f = b ^ c ^ d; k = 0xCA62C1D6; }
                uint32_t t = rol(a, 5) + f + e + k + w[i];
                e = d;
                d = c;
                c = rol(b, 30);
                b = a;
                a = t;
            }
            h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
        }
        char out[41];
        for (int i = 0; i < 5; i++)
            snprintf(out + i * 8, 9, "%08x", h[i]);
        return out;
    }
}
