#include "stretch.h"
#include <algorithm>
#include <cmath>

namespace host
{
    TimeStretch::TimeStretch()
    {
        // Periodic Hann: two halves overlapping by half add up to one.
        for (int i = 0; i < N; i++)
            m_window[i] = 0.5f - 0.5f * std::cos(6.2831853f * float(i) / float(N));
        Reset();
    }

    void TimeStretch::Reset()
    {
        m_in.clear();
        m_next = SEEK;
        m_last = -1;
        m_tail.assign(size_t(HOP) * 2, 0.0f);
    }

    void TimeStretch::Process(const int16_t* in, int frames, double speed, std::vector<int16_t>& out)
    {
        for (int i = 0; i < frames * 2; i++)
            m_in.push_back(float(in[i]));
        auto have = [&] { return int(m_in.size() / 2); };
        for (;;)
        {
            int nominal = int(m_next);
            if (nominal + SEEK + N > have() || (m_last >= 0 && m_last + HOP + N > have()))
                break;
            int best = nominal;
            if (m_last >= 0)
            {
                // The piece that best matches how the last one would have gone on (mono, every other sample).
                const float* target = &m_in[size_t(m_last + HOP) * 2];
                double bestScore = -1e300;
                for (int start = std::max(0, nominal - SEEK); start <= nominal + SEEK; start++)
                {
                    const float* cand = &m_in[size_t(start) * 2];
                    double dot = 0, energy = 1e-3;
                    for (int i = 0; i < HOP; i += 2)
                    {
                        float t = target[i * 2] + target[i * 2 + 1], c = cand[i * 2] + cand[i * 2 + 1];
                        dot += double(t) * c;
                        energy += double(c) * c;
                    }
                    double score = dot / std::sqrt(energy);
                    if (score > bestScore)
                    {
                        bestScore = score;
                        best = start;
                    }
                }
            }
            const float* piece = &m_in[size_t(best) * 2];
            for (int i = 0; i < HOP; i++)
                for (int ch = 0; ch < 2; ch++)
                {
                    float v = m_tail[size_t(i) * 2 + ch] + m_window[i] * piece[size_t(i) * 2 + ch];
                    out.push_back(int16_t(std::clamp(std::lround(v), -32768L, 32767L)));
                    m_tail[size_t(i) * 2 + ch] = m_window[HOP + i] * piece[size_t(HOP + i) * 2 + ch];
                }
            m_last = best;
            m_next += HOP * speed;
            // Drop what no piece can start in any more.
            int drop = std::min(m_last, int(m_next) - SEEK);
            if (drop > 4096)
            {
                m_in.erase(m_in.begin(), m_in.begin() + size_t(drop) * 2);
                m_last -= drop;
                m_next -= drop;
            }
        }
    }
}
