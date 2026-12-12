#include "memcard.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace psx::memcard
{
    Card g_cards[2];

    namespace
    {
        void Checksum(uint8_t* frame)
        {
            uint8_t x = 0;
            for (int i = 0; i < 127; i++)
                x ^= frame[i];
            frame[127] = x;
        }
    }

    bool Card::Load(const std::filesystem::path& file)
    {
        path = file;
        data.assign(SIZE, 0);
        std::ifstream in(file, std::ios::binary);
        if (in)
        {
            in.read(reinterpret_cast<char*>(data.data()), SIZE);
            if (in.gcount() == SIZE && data[0] == 'M' && data[1] == 'C')
                return true;
        }
        Format();
        Save();
        return false;
    }

    void Card::Save()
    {
        if (path.empty())
            return;
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::filesystem::path temp = path;
        temp += ".tmp";
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(data.data()), SIZE);
            if (!out)
                return;
        }
        std::filesystem::rename(temp, path, ec);
        if (ec)
        {
            std::filesystem::remove(path, ec);
            std::filesystem::rename(temp, path, ec);
        }
        dirty = false;
    }

    void Card::Format()
    {
        data.assign(SIZE, 0);
        uint8_t* f0 = Frame(0);
        f0[0] = 'M';
        f0[1] = 'C';
        Checksum(f0);
        for (int i = 1; i < 16; i++)
        {
            uint8_t* f = Frame(i);
            f[0] = 0xA0;
            f[8] = 0xFF;
            f[9] = 0xFF;
            Checksum(f);
        }
        for (int i = 16; i < 36; i++)
        {
            uint8_t* f = Frame(i);
            memset(f, 0xFF, 4);
            f[8] = 0xFF;
            f[9] = 0xFF;
            Checksum(f);
        }
        // The last frame of block 0 copies frame 0, as formatted cards have.
        memcpy(Frame(63), Frame(0), FRAME);
        dirty = true;
    }

    std::vector<Card::DirEntry> Card::List()
    {
        std::vector<DirEntry> out;
        for (int i = 1; i < 16; i++)
        {
            uint8_t* f = Frame(i);
            if (f[0] != 0x51)
                continue;
            DirEntry e;
            char name[21] = {};
            memcpy(name, f + 0x0A, 20);
            e.name = name;
            memcpy(&e.size, f + 4, 4);
            e.firstBlock = i;
            out.push_back(e);
        }
        return out;
    }

    int Card::Find(const std::string& name)
    {
        for (const DirEntry& e : List())
            if (e.name == name)
                return e.firstBlock;
        return -1;
    }

    int Card::Create(const std::string& name, int blocks)
    {
        if (blocks < 1)
            blocks = 1;
        std::vector<int> freeBlocks;
        for (int i = 1; i < 16 && int(freeBlocks.size()) < blocks; i++)
        {
            uint8_t s = Frame(i)[0];
            if (s == 0xA0 || s == 0xA1 || s == 0xA2 || s == 0xA3)
                freeBlocks.push_back(i);
        }
        if (int(freeBlocks.size()) < blocks)
            return -1;
        for (size_t k = 0; k < freeBlocks.size(); k++)
        {
            uint8_t* f = Frame(freeBlocks[k]);
            memset(f, 0, FRAME);
            f[0] = (k == 0) ? 0x51 : (k + 1 == freeBlocks.size() ? 0x53 : 0x52);
            if (blocks == 1)
                f[0] = 0x51;
            if (k == 0)
            {
                uint32_t size = uint32_t(blocks) * BLOCK;
                memcpy(f + 4, &size, 4);
                memcpy(f + 0x0A, name.c_str(), std::min<size_t>(name.size(), 20)); // (the frame was cleared: ends with a 0)
            }
            uint16_t next = (k + 1 < freeBlocks.size()) ? uint16_t(freeBlocks[k + 1] - 1) : 0xFFFF;
            memcpy(f + 8, &next, 2);
            Checksum(f);
            memset(&data[size_t(freeBlocks[k]) * BLOCK], 0, BLOCK);
        }
        dirty = true;
        return freeBlocks[0];
    }

    bool Card::Delete(const std::string& name)
    {
        int block = Find(name);
        if (block < 0)
            return false;
        for (int guard = 0; guard < 16 && block >= 1 && block < 16; guard++)
        {
            uint8_t* f = Frame(block);
            uint16_t next;
            memcpy(&next, f + 8, 2);
            f[0] = uint8_t(0xA0 | (f[0] & 0x0F));
            Checksum(f);
            if (next == 0xFFFF)
                break;
            block = next + 1;
        }
        dirty = true;
        return true;
    }

    int64_t Card::Offset(int firstBlock, uint32_t position)
    {
        int block = firstBlock;
        uint32_t skip = position / BLOCK;
        for (uint32_t i = 0; i < skip; i++)
        {
            uint16_t next;
            memcpy(&next, Frame(block) + 8, 2);
            if (next == 0xFFFF)
                return -1;
            block = next + 1;
            if (block < 1 || block >= 16)
                return -1;
        }
        return int64_t(block) * BLOCK + position % BLOCK;
    }
}
