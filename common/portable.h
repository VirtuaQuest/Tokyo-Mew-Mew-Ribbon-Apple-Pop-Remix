#pragma once
// The few things that differ between Windows and Linux (the Steam Deck) where the code touches the system: opening a
// file by its path, 64 bit seeks, and the folder the program is in.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace portable
{
    // fopen for a path with any characters in it (wide on Windows, UTF-8 bytes on Linux).
    inline FILE* Open(const std::filesystem::path& path, const char* mode)
    {
#ifdef _WIN32
        FILE* f = nullptr;
        std::wstring m(mode, mode + strlen(mode));
        _wfopen_s(&f, path.c_str(), m.c_str());
        return f;
#else
        return fopen(path.c_str(), mode);
#endif
    }

    inline int Seek(FILE* f, int64_t offset, int whence)
    {
#ifdef _WIN32
        return _fseeki64(f, offset, whence);
#else
        return fseeko(f, off_t(offset), whence);
#endif
    }

    inline int64_t Tell(FILE* f)
    {
#ifdef _WIN32
        return _ftelli64(f);
#else
        return int64_t(ftello(f));
#endif
    }

    // The folder the running program is in.
    inline std::filesystem::path ExeDir()
    {
#ifdef _WIN32
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        return std::filesystem::path(path).parent_path();
#else
        std::error_code ec;
        std::filesystem::path p = std::filesystem::read_symlink("/proc/self/exe", ec);
        return ec ? std::filesystem::current_path() : p.parent_path();
#endif
    }

    // Linux tells names apart by case, and a .cue sheet's file names often don't match the files' own: the file in
    // the same folder whose name matches without regard to case, if the exact one isn't there.
    inline std::filesystem::path FindIgnoringCase(const std::filesystem::path& path)
    {
#ifndef _WIN32
        std::error_code ec;
        if (std::filesystem::exists(path, ec))
            return path;
        auto lower = [](std::string s) {
            for (char& c : s)
                if (c >= 'A' && c <= 'Z')
                    c = char(c - 'A' + 'a');
            return s;
        };
        std::string want = lower(path.filename().string());
        std::filesystem::path dir = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
        for (const auto& e : std::filesystem::directory_iterator(dir, ec))
            if (lower(e.path().filename().string()) == want)
                return e.path();
#endif
        return path;
    }
}
