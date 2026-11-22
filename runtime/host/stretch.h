#pragma once
// Sound played faster without its pitch going up (WSOLA): pieces of 1024 samples, half overlapping, taken from the
// input `speed` times further apart than they are put down, each one from the place within 256 samples that best
// continues the last, so the joins don't beat. For the battles' speed up.
#include <cstdint>
#include <vector>

namespace host
{
    class TimeStretch
    {
    public:
        TimeStretch();
        void Reset();
        // Takes 44.1 kHz stereo; appends what it can make of it (about frames / speed samples) to out.
        void Process(const int16_t* in, int frames, double speed, std::vector<int16_t>& out);

    private:
        static constexpr int N = 1024, HOP = N / 2, SEEK = 256;
        std::vector<float> m_in;   // Stereo samples not used up yet.
        double m_next = 0;         // Where the next piece would start without the search (in m_in, in samples).
        int m_last = -1;           // Where the last piece started.
        std::vector<float> m_tail; // The last piece's second half, windowed: overlaps the next one's first.
        float m_window[N];
    };
}
