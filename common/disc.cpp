#include "disc.h"
#include "portable.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace disc
{
    fs::path LongPath(const fs::path& path)
    {
#ifdef _WIN32
        // Paths past MAX_PATH (260) need the \\?\ prefix, with an absolute path and backslashes.
        std::error_code ec;
        fs::path absolute = fs::absolute(path, ec);
        if (ec)
            return path;
        std::wstring w = absolute.make_preferred().wstring();
        if (w.size() < 240 || w.rfind(L"\\\\?\\", 0) == 0)
            return absolute;
        if (w.rfind(L"\\\\", 0) == 0)
            return fs::path(L"\\\\?\\UNC\\" + w.substr(2));
        return fs::path(L"\\\\?\\" + w);
#else
        // No length limit on Linux; names differ by case there, so a near match will do.
        return portable::FindIgnoringCase(path);
#endif
    }

    namespace
    {
        int ParseMsf(const std::string& text)
        {
            int m = 0, s = 0, f = 0;
            if (sscanf(text.c_str(), "%d:%d:%d", &m, &s, &f) != 3)
                return -1;
            return (m * 60 + s) * 75 + f;
        }

        std::string Upper(std::string s)
        {
            for (char& c : s)
                c = char(toupper(uint8_t(c)));
            return s;
        }

        FILE* OpenRead(const fs::path& path)
        {
            return portable::Open(LongPath(path), "rb");
        }
    }

    Image::~Image()
    {
        for (File& f : m_files)
            if (f.handle)
                fclose(f.handle);
    }

    bool Image::Open(const fs::path& path)
    {
        std::string ext = Upper(path.extension().string());
        struct RawTrack
        {
            int file;
            int number;
            bool audio;
            int index0 = -1, index1 = -1; // In sectors from the start of the file.
        };
        std::vector<RawTrack> raw;

        auto addFile = [&](const fs::path& p) -> bool {
            FILE* h = OpenRead(p);
            if (!h)
            {
                m_error = "Can't open " + p.filename().string();
                return false;
            }
            portable::Seek(h, 0, SEEK_END);
            File f;
            f.handle = h;
            f.size = portable::Tell(h);
            m_files.push_back(f);
            return true;
        };

        if (ext == ".CUE")
        {
            std::ifstream cue(LongPath(path));
            if (!cue)
            {
                std::u8string name = path.u8string();
                m_error = "Can't open the cue sheet " + std::string(name.begin(), name.end());
                return false;
            }
            std::string line;
            while (std::getline(cue, line))
            {
                std::istringstream in(line);
                std::string word;
                in >> word;
                word = Upper(word);
                if (word == "FILE")
                {
                    size_t q0 = line.find('"'), q1 = line.rfind('"');
                    std::string name;
                    if (q0 != std::string::npos && q1 > q0)
                        name = line.substr(q0 + 1, q1 - q0 - 1);
                    else
                        in >> name;
                    if (!addFile(path.parent_path() / fs::u8path(name)))
                        return false;
                }
                else if (word == "TRACK")
                {
                    int number = 0;
                    std::string mode;
                    in >> number >> mode;
                    if (m_files.empty())
                    {
                        m_error = "TRACK before FILE in the cue sheet";
                        return false;
                    }
                    mode = Upper(mode);
                    if (mode != "AUDIO" && mode != "MODE2/2352" && mode != "MODE1/2352")
                    {
                        m_error = "Unsupported track mode " + mode + " (needs raw 2352 byte sectors)";
                        return false;
                    }
                    raw.push_back({ int(m_files.size()) - 1, number, mode == "AUDIO" });
                }
                else if (word == "INDEX" && !raw.empty())
                {
                    int index = 0;
                    std::string msf;
                    in >> index >> msf;
                    int at = ParseMsf(msf);
                    if (index == 0)
                        raw.back().index0 = at;
                    else if (index == 1)
                        raw.back().index1 = at;
                }
            }
        }
        else
        {
            if (!addFile(path))
                return false;
            raw.push_back({ 0, 1, false, -1, 0 });
        }

        if (raw.empty())
        {
            m_error = "No tracks in the cue sheet";
            return false;
        }

        // Lay the files out one after another. A track's pregap stored in its file (INDEX 00) is part of the disc;
        // the 2 second pregap before track 1 is not stored anywhere.
        int fileBase = 0; // Absolute LBA of the first sector of the current file.
        int currentFile = -1;
        for (size_t i = 0; i < raw.size(); i++)
        {
            RawTrack& r = raw[i];
            if (r.file != currentFile)
            {
                if (currentFile >= 0)
                    fileBase += int(m_files[currentFile].size / RAW_SECTOR);
                currentFile = r.file;
            }
            if (r.index1 < 0)
            {
                m_error = "Track without INDEX 01";
                return false;
            }
            Track t;
            t.number = r.number;
            t.audio = r.audio;
            t.file = r.file;
            t.start = fileBase + r.index1;
            t.pregapStart = fileBase + (r.index0 >= 0 ? r.index0 : r.index1);
            t.fileOffset = int64_t(r.index1) * RAW_SECTOR;
            m_tracks.push_back(t);
        }
        m_total = fileBase + int(m_files[currentFile].size / RAW_SECTOR);
        for (size_t i = 0; i < m_tracks.size(); i++)
        {
            int end = (i + 1 < m_tracks.size()) ? (m_tracks[i + 1].file == m_tracks[i].file ? m_tracks[i + 1].pregapStart : m_tracks[i + 1].pregapStart) : m_total;
            m_tracks[i].length = end - m_tracks[i].start;
        }
        return true;
    }

    const Track* Image::TrackAt(int lba) const
    {
        const Track* found = nullptr;
        for (const Track& t : m_tracks)
            if (lba >= t.pregapStart)
                found = &t;
        return found;
    }

    bool Image::ReadRaw(int lba, uint8_t* out)
    {
        if (lba < 0 || lba >= m_total)
        {
            memset(out, 0, RAW_SECTOR);
            return false;
        }
        const Track* t = TrackAt(lba);
        if (!t)
        {
            memset(out, 0, RAW_SECTOR);
            return false;
        }
        int64_t offset = t->fileOffset + int64_t(lba - t->start) * RAW_SECTOR;
        File& f = m_files[t->file];
        if (offset < 0 || offset + RAW_SECTOR > f.size)
        {
            memset(out, 0, RAW_SECTOR);
            return true;
        }
        portable::Seek(f.handle, offset, SEEK_SET);
        if (fread(out, 1, RAW_SECTOR, f.handle) != RAW_SECTOR)
        {
            memset(out, 0, RAW_SECTOR);
            return false;
        }
        return true;
    }

    bool Image::ReadData(int lba, uint8_t* out)
    {
        uint8_t raw[RAW_SECTOR];
        if (!ReadRaw(lba, raw))
            return false;
        // Mode 2 (XA): 12 sync, 4 header, 8 subheader. Mode 1: 12 sync, 4 header.
        if (raw[15] == 2)
            memcpy(out, raw + 24, 2048);
        else
            memcpy(out, raw + 16, 2048);
        return true;
    }

    namespace
    {
        bool ReadDirectory(Image& image, int lba, uint32_t size, const std::string& prefix, std::vector<FileEntry>& out, int depth)
        {
            if (depth > 8)
                return true;
            std::vector<uint8_t> buf((size + 2047) / 2048 * 2048);
            for (uint32_t i = 0; i < buf.size() / 2048; i++)
                if (!image.ReadData(lba + int(i), buf.data() + i * 2048))
                    return false;
            size_t o = 0;
            while (o < size)
            {
                uint8_t len = buf[o];
                if (len == 0)
                {
                    o = (o / 2048 + 1) * 2048;
                    continue;
                }
                if (o + 33 > buf.size())
                    break;
                const uint8_t* rec = &buf[o];
                FileEntry e;
                e.lba = int(rec[2] | rec[3] << 8 | rec[4] << 16 | rec[5] << 24);
                e.size = uint32_t(rec[10] | rec[11] << 8 | rec[12] << 16 | uint32_t(rec[13]) << 24);
                e.directory = (rec[25] & 2) != 0;
                uint8_t nameLen = rec[32];
                std::string name(reinterpret_cast<const char*>(rec + 33), nameLen);
                o += len;
                if (nameLen == 1 && (name[0] == 0 || name[0] == 1))
                    continue;
                size_t semi = name.find(';');
                if (semi != std::string::npos)
                    name.resize(semi);
                for (char& c : name)
                    c = char(toupper(uint8_t(c)));
                e.name = prefix + name;
                out.push_back(e);
                if (e.directory)
                    ReadDirectory(image, e.lba, e.size, e.name + "\\", out, depth + 1);
            }
            return true;
        }
    }

    bool ListRoot(Image& image, std::vector<FileEntry>& out)
    {
        uint8_t pvd[2048];
        if (!image.ReadData(16, pvd) || memcmp(pvd + 1, "CD001", 5) != 0)
            return false;
        const uint8_t* root = pvd + 156;
        int lba = int(root[2] | root[3] << 8 | root[4] << 16 | root[5] << 24);
        uint32_t size = uint32_t(root[10] | root[11] << 8 | root[12] << 16 | uint32_t(root[13]) << 24);
        return ReadDirectory(image, lba, size, "", out, 0);
    }

    bool ReadFile(Image& image, const FileEntry& entry, std::vector<uint8_t>& out)
    {
        out.resize(entry.size);
        uint8_t sector[2048];
        for (uint32_t i = 0; i * 2048 < entry.size; i++)
        {
            if (!image.ReadData(entry.lba + int(i), sector))
                return false;
            uint32_t n = std::min<uint32_t>(2048, entry.size - i * 2048);
            memcpy(out.data() + i * 2048, sector, n);
        }
        return true;
    }

    const FileEntry* Find(const std::vector<FileEntry>& entries, const std::string& name)
    {
        std::string want = name;
        for (char& c : want)
            c = char(toupper(uint8_t(c)));
        if (!want.empty() && want[0] == '\\')
            want.erase(0, 1);
        for (const FileEntry& e : entries)
            if (e.name == want)
                return &e;
        return nullptr;
    }
}
