#pragma once
// Reads a CD image given as a .cue sheet with its .bin files (raw 2352 byte sectors), or a single .bin.
// Shared by the recompiler, the runtime's CD-ROM drive and Setup.
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace disc
{
    // A path Windows opens even past MAX_PATH (adds the \?\ prefix when it's long).
    std::filesystem::path LongPath(const std::filesystem::path& path);

    constexpr int RAW_SECTOR = 2352;
    constexpr int PREGAP = 150; // LBA 0 is MSF 00:02:00.

    struct Track
    {
        int number = 0;
        bool audio = false;
        int start = 0;      // Absolute LBA of INDEX 01.
        int pregapStart = 0; // Absolute LBA of INDEX 00 (== start without one).
        int length = 0;     // Sectors from start to the next track or the end.
        int file = 0;
        int64_t fileOffset = 0; // Byte offset of LBA "start" in its file.
    };

    class Image
    {
    public:
        ~Image();
        // Opens a .cue (or a lone .bin). Returns false with a reason in error().
        bool Open(const std::filesystem::path& path);
        const std::string& error() const { return m_error; }

        // Raw 2352 byte sector at an absolute LBA (0 = first sector of track 1). False past the end of the disc;
        // sectors in pregaps that aren't in any file read as zeros.
        bool ReadRaw(int lba, uint8_t* out);
        // The 2048 bytes of user data of a Mode 1 / Mode 2 Form 1 sector.
        bool ReadData(int lba, uint8_t* out);

        const std::vector<Track>& tracks() const { return m_tracks; }
        int totalSectors() const { return m_total; }
        const Track* TrackAt(int lba) const;

    private:
        struct File
        {
            FILE* handle = nullptr;
            int64_t size = 0;
        };
        std::vector<File> m_files;
        std::vector<Track> m_tracks;
        int m_total = 0;
        std::string m_error;
    };

    // Minimal ISO9660 reader over an Image, for finding files on data discs.
    struct FileEntry
    {
        std::string name; // Upper case, without ";1".
        int lba = 0;
        uint32_t size = 0;
        bool directory = false;
    };

    bool ListRoot(Image& image, std::vector<FileEntry>& out);
    bool ReadFile(Image& image, const FileEntry& entry, std::vector<uint8_t>& out);
    const FileEntry* Find(const std::vector<FileEntry>& entries, const std::string& name);

    inline void LbaToMsf(int lba, uint8_t& m, uint8_t& s, uint8_t& f)
    {
        lba += PREGAP;
        m = uint8_t(lba / (75 * 60));
        s = uint8_t((lba / 75) % 60);
        f = uint8_t(lba % 75);
    }
    inline int MsfToLba(int m, int s, int f) { return (m * 60 + s) * 75 + f - PREGAP; }
}
