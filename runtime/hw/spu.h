#pragma once
#include <cstdint>
#include <vector>

namespace psx::spu
{
    enum class Interpolation
    {
        Gaussian, // The console's 4 tap filter (a generated kernel of the same shape).
        Cubic,    // Sharper: keeps more of the high end.
        Linear,
    };

    struct Options
    {
        Interpolation interpolation = Interpolation::Gaussian;
        bool reverb = true;
        float volume = 1.0f;
    };
    extern Options g_options;

    // Where the SPU's 44.1 kHz stereo output goes.
    using OutputFn = void (*)(const int16_t* samples, int frames);
    void SetOutput(OutputFn fn);

    // A note as the game's sound driver plays one: a sample in sound RAM, its pitch, envelope and volume (register
    // values), starting 'delay' samples in and released after 'length'.
    struct Note
    {
        uint32_t start; // Byte address in sound RAM.
        uint16_t pitch;
        uint16_t adsrLo, adsrHi;
        int16_t volL, volR;
        int delay;
        int length;
    };
    // Plays notes from the samples now in sound RAM into 44.1 kHz stereo, as the SPU would, without touching the
    // console (the host's own menu sounds, made of the game's).
    void RenderNotes(const Note* notes, int count, int frames, std::vector<int16_t>& out);
    void Reset();
}
