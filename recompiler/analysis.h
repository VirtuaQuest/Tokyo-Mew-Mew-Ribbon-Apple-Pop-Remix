#pragma once
// Finds the code in an executable: functions, blocks, jump tables, code pointers in data.
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace recomp
{
    struct Image
    {
        std::string name;
        uint32_t base = 0;              // Load address.
        std::vector<uint32_t> words;
        uint32_t entry = 0;

        bool Contains(uint32_t a) const { return a >= base && a < base + uint32_t(words.size()) * 4 && (a & 3) == 0; }
        uint32_t At(uint32_t a) const { return words[(a - base) / 4]; }
        uint32_t End() const { return base + uint32_t(words.size()) * 4; }
    };

    struct Function
    {
        uint32_t start;
        std::set<uint32_t> blocks; // Block starts that belong to it (its own code, branch targets, return points).
    };

    struct Analysis
    {
        std::set<uint32_t> code;           // Every instruction address found to be code.
        std::set<uint32_t> blockStarts;    // Addresses execution can enter at.
        std::set<uint32_t> functionStarts;
        std::map<uint32_t, std::vector<uint32_t>> jumpTables; // jr address -> targets.
        std::vector<Function> functions;
        std::set<uint32_t> loadDelayUses;  // Loads whose next instruction reads the old value.
        int rejectedPointers = 0;
    };

    using Progress = void (*)(double fraction, const char* text);

    // extraEntries: from the runtime's log of code that ran in the interpreter.
    Analysis Analyze(const Image& image, const std::set<uint32_t>& extraEntries, Progress progress);
}
