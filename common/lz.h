#pragma once
// A small LZ77 compressor for save states, the same on Windows and Linux so a state made on one loads on the other.
//
// The stream is a list of sequences, each: a byte (literal count in the high 4 bits, match length - 4 in the low 4;
// 15 means more follows, in bytes of 255 and a last one below), the literal bytes, then a 2 byte offset back (1 to
// 65535) and the rest of the match length. The last sequence has literals only: it ends where the input ends.
#include <cstdint>
#include <cstring>
#include <vector>

namespace lz
{
    inline std::vector<uint8_t> Compress(const uint8_t* in, size_t size)
    {
        constexpr int HASH_BITS = 16;
        std::vector<uint8_t> out;
        out.reserve(size / 4 + 64);
        std::vector<uint32_t> table(size_t(1) << HASH_BITS, UINT32_MAX);
        auto hash = [&](size_t at) {
            uint32_t v;
            memcpy(&v, in + at, 4);
            return (v * 2654435761u) >> (32 - HASH_BITS);
        };
        auto length = [&](size_t n) {
            for (; n >= 255; n -= 255)
                out.push_back(255);
            out.push_back(uint8_t(n));
        };
        size_t anchor = 0;
        auto sequence = [&](size_t literalsEnd, size_t match, size_t offset) {
            size_t literals = literalsEnd - anchor;
            size_t extra = match ? match - 4 : 0;
            out.push_back(uint8_t((literals < 15 ? literals : 15) << 4 | (extra < 15 ? extra : 15)));
            if (literals >= 15)
                length(literals - 15);
            out.insert(out.end(), in + anchor, in + literalsEnd);
            if (match)
            {
                out.push_back(uint8_t(offset));
                out.push_back(uint8_t(offset >> 8));
                if (extra >= 15)
                    length(extra - 15);
            }
        };
        size_t i = 0;
        while (i + 4 <= size)
        {
            uint32_t h = hash(i);
            size_t candidate = table[h];
            table[h] = uint32_t(i);
            if (candidate != UINT32_MAX && i - candidate <= 65535 && memcmp(in + candidate, in + i, 4) == 0)
            {
                size_t match = 4;
                while (i + match < size && in[candidate + match] == in[i + match])
                    match++;
                sequence(i, match, i - candidate);
                i += match;
                anchor = i;
            }
            else
                i++;
        }
        sequence(size, 0, 0);
        return out;
    }

    // False if the stream is damaged or doesn't make exactly `size` bytes.
    inline bool Decompress(const uint8_t* in, size_t inSize, uint8_t* out, size_t size)
    {
        size_t ip = 0, op = 0;
        auto length = [&](size_t& n) {
            for (;;)
            {
                if (ip >= inSize)
                    return false;
                uint8_t b = in[ip++];
                n += b;
                if (b != 255)
                    return true;
            }
        };
        while (ip < inSize)
        {
            uint8_t token = in[ip++];
            size_t literals = token >> 4, match = token & 15;
            if (literals == 15 && !length(literals))
                return false;
            if (literals > inSize - ip || literals > size - op)
                return false;
            memcpy(out + op, in + ip, literals);
            ip += literals;
            op += literals;
            if (ip == inSize)
                break; // The last sequence.
            if (inSize - ip < 2)
                return false;
            size_t offset = size_t(in[ip]) | size_t(in[ip + 1]) << 8;
            ip += 2;
            if (match == 15 && !length(match))
                return false;
            match += 4;
            if (offset == 0 || offset > op || match > size - op)
                return false;
            for (size_t k = 0; k < match; k++, op++)
                out[op] = out[op - offset];
        }
        return op == size;
    }
}
