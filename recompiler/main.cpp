// psxrecomp: turns a PlayStation game's executable into C++ that the runtime runs natively.
//
//   psxrecomp --disc <game.cue> --out <folder> [--extra <entries.txt>] [--files <n>]
//
// Prints "progress <0..1> <text>" lines for Setup's progress bar. Everything it writes is made from the player's own
// copy of the game and stays on their PC.
#include "analysis.h"
#include "codegen.h"
#include "../common/disc.h"
#include "../common/sha1.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace
{
    // The executable this project's hooks (translation, enhancements) were made for.
    constexpr const char* KNOWN_EXE = "SLPM_871.78";
    constexpr const char* KNOWN_SHA1 = "4daf125b0bb3f99436b9fc490f4a975c80f28148";

    void Progress(double fraction, const char* text)
    {
        printf("progress %.3f %s\n", fraction, text);
        fflush(stdout);
    }

    int Fail(const std::string& message)
    {
        printf("error %s\n", message.c_str());
        fflush(stdout);
        return 1;
    }
}

int main(int argc, char** argv)
{
    fs::path discPath, outDir;
    std::vector<fs::path> extraPaths;
    int files = 32;
    bool any = false;
    for (int i = 1; i < argc; i++)
    {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--disc")
            discPath = fs::u8path(next());
        else if (a == "--out")
            outDir = fs::u8path(next());
        else if (a == "--extra")
            extraPaths.push_back(fs::u8path(next())); // May be given more than once.
        else if (a == "--files")
            files = std::max(1, std::stoi(next()));
        else if (a == "--any")
            any = true; // Recompile even an executable this project doesn't know.
    }
    if (discPath.empty() || outDir.empty())
    {
        fprintf(stderr, "usage: psxrecomp --disc <game.cue> --out <folder> [--extra <entries.txt>] [--files <n>] [--any]\n");
        return 2;
    }
    auto started = std::chrono::steady_clock::now();

    Progress(0.0, "Reading the disc");
    disc::Image image;
    if (!image.Open(discPath))
        return Fail(image.error());
    std::vector<disc::FileEntry> entries;
    if (!disc::ListRoot(image, entries))
        return Fail("The disc image has no PlayStation file system. Is it the game's data track (Track 1)?");

    // The executable SYSTEM.CNF boots.
    std::string bootName = "PSX.EXE";
    if (const disc::FileEntry* cnf = disc::Find(entries, "SYSTEM.CNF"))
    {
        std::vector<uint8_t> text;
        disc::ReadFile(image, *cnf, text);
        std::string s(text.begin(), text.end());
        size_t b = s.find("BOOT");
        size_t start = b == std::string::npos ? b : s.find_first_of("\\:", b);
        if (start != std::string::npos)
        {
            size_t end = s.find_first_of(";\r\n", start + 1);
            bootName = s.substr(start + 1, end - start - 1);
            while (!bootName.empty() && (bootName[0] == '\\' || bootName[0] == ':'))
                bootName.erase(0, 1);
        }
    }
    const disc::FileEntry* exe = disc::Find(entries, bootName);
    if (!exe)
        return Fail("The disc has no " + bootName);
    std::vector<uint8_t> data;
    if (!disc::ReadFile(image, *exe, data) || data.size() < 0x800 || memcmp(data.data(), "PS-X EXE", 8) != 0)
        return Fail(bootName + " isn't a PlayStation executable");

    std::string hash = sha1::Hex(data.data(), data.size());
    bool known = bootName == KNOWN_EXE && hash == KNOWN_SHA1;
    if (!known && !any)
        return Fail("This copy's executable (" + bootName + ", " + hash + ") isn't the Japanese release of Tokyo Mew Mew - Toujou! Shin Mew Mew this project was made for.");

    recomp::Image img;
    img.name = bootName;
    uint32_t tAddr, tSize;
    memcpy(&img.entry, &data[0x10], 4);
    memcpy(&tAddr, &data[0x18], 4);
    memcpy(&tSize, &data[0x1C], 4);
    img.base = tAddr;
    tSize = std::min<uint32_t>(tSize, uint32_t(data.size() - 0x800)) & ~3u;
    img.words.resize(tSize / 4);
    memcpy(img.words.data(), &data[0x800], tSize);
    printf("info %s: %u bytes at %08X, entry %08X, sha1 %s\n", bootName.c_str(), tSize, tAddr, img.entry, hash.c_str());

    std::set<uint32_t> extra;
    for (const fs::path& extraPath : extraPaths)
    {
        std::ifstream in(extraPath);
        std::string line;
        size_t before = extra.size();
        while (std::getline(in, line))
        {
            if (line.empty() || line[0] == '#')
                continue;
            uint32_t a = uint32_t(strtoul(line.c_str(), nullptr, 16));
            if (img.Contains(a))
                extra.insert(a);
        }
        printf("info %zu extra entry points from %s\n", extra.size() - before, extraPath.string().c_str());
    }

    Progress(0.02, "Finding the game's code");
    recomp::Analysis analysis = recomp::Analyze(img, extra, Progress);
    printf("info %zu functions, %zu blocks, %zu instructions of code, %zu jump tables, %d data words rejected as code pointers\n",
        analysis.functionStarts.size(), analysis.blockStarts.size(), analysis.code.size(), analysis.jumpTables.size(), analysis.rejectedPointers);

    recomp::CodegenStats stats;
    std::string error;
    if (!recomp::Generate(img, analysis, outDir, files, Progress, stats, error))
        return Fail(error);

    std::ofstream info(outDir / "recomp_info.txt");
    info << "executable " << bootName << "\nsha1 " << hash << "\nknown " << (known ? 1 : 0) << "\nfunctions " << stats.functions << "\nblocks " << stats.blocks
         << "\ninstructions " << stats.instructions << "\nload_delay_fixes " << stats.loadDelayFixes << "\n";
    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    printf("info wrote %zu files: %zu functions, %zu blocks, %zu instructions emitted, %zu load delay fixes, %.1f s\n", stats.files, stats.functions,
        stats.blocks, stats.instructions, stats.loadDelayFixes, seconds);
    Progress(1.0, "Recompiled");
    return 0;
}
