#pragma once
#include "analysis.h"
#include <filesystem>
#include <string>

namespace recomp
{
    struct CodegenStats
    {
        size_t functions = 0, blocks = 0, instructions = 0, files = 0, loadDelayFixes = 0;
    };

    // Writes the C++ for an image into outDir: recomp_NN.cpp files and recomp_module.cpp (tables).
    bool Generate(const Image& image, const Analysis& analysis, const std::filesystem::path& outDir, int fileCount, Progress progress,
        CodegenStats& stats, std::string& error);
}
