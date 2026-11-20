#pragma once
#include <cstdint>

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
    void Reset();
}
