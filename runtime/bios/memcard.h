#pragma once
// A 128 KB memory card image in the standard raw format (.mcd), so saves work with other emulators too.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace psx::memcard
{
    constexpr int FRAME = 128;
    constexpr int FRAMES = 1024;
    constexpr int SIZE = FRAME * FRAMES;
    constexpr int BLOCK = 8192;

    struct Card
    {
        std::filesystem::path path;
        std::vector<uint8_t> data;
        bool present = true;
        bool fresh = true; // Not seen by the game yet ("new card" once).
        bool dirty = false;

        bool Load(const std::filesystem::path& file);
        void Save();
        void Format();
        uint8_t* Frame(int n) { return &data[size_t(n) * FRAME]; }

        // File level, as the BIOS's "bu" device sees it.
        struct DirEntry
        {
            std::string name;
            uint32_t size;
            int firstBlock; // 1..15
        };
        std::vector<DirEntry> List();
        int Find(const std::string& name);                   // First block, or -1.
        int Create(const std::string& name, int blocks);       // First block, or -1.
        bool Delete(const std::string& name);
        // Byte offset in the image of a position in a file (following the block chain), or -1.
        int64_t Offset(int firstBlock, uint32_t position);
    };

    extern Card g_cards[2];
}
