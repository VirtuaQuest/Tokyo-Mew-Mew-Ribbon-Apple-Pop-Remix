#include "ui.h"
#include "../game/font.h"
#include "../hw/spu.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace host::ui
{
    namespace
    {
        struct Sound
        {
            std::vector<int16_t> pcm; // 44.1 kHz stereo.
            size_t pos = 0;
            int delay = 0;            // Samples before it starts.
            bool voice = false;
        };
        std::vector<Sound> g_sounds;
        std::vector<int16_t> g_sfxOpen, g_sfxCursor, g_sfxConfirm, g_sfxClose;

        // The game's menu sounds (its sound driver plays these notes of the sample at 0x55F0 in sound RAM):
        // opening a menu and confirming, a rising arpeggio; moving the cursor, two notes; backing out, falling.
        constexpr uint32_t MENU_SAMPLE = 0x55F0;
        constexpr int FRAME = 735; // Samples in a frame.
        constexpr int NOTE = 4 * FRAME; // How long the driver holds a note before releasing it (measured).

        std::vector<int16_t> Render(std::initializer_list<psx::spu::Note> notes, int frames)
        {
            std::vector<int16_t> out;
            psx::spu::RenderNotes(notes.begin(), int(notes.size()), frames, out);
            return out;
        }

        void MakeSounds()
        {
            using psx::spu::Note;
            auto rise = [](uint16_t pitch, int frame) {
                return Note{ MENU_SAMPLE, pitch, 0x80E3, 0xD16B, 0x07C6, 0x070D, frame * FRAME, NOTE };
            };
            g_sfxOpen = Render({ rise(0x06E3, 0), rise(0x08AD, 3), rise(0x0A52, 6), rise(0x0DC6, 9) }, 44100);
            g_sfxConfirm = g_sfxOpen;
            g_sfxCursor = Render({ Note{ MENU_SAMPLE, 0x0623, 0x80E3, 0xD169, 0x0460, 0x0460, 0, NOTE },
                                     Note{ MENU_SAMPLE, 0x0831, 0x80E3, 0xD169, 0x07C6, 0x07C6, 0, NOTE } }, 22050);
            auto fall = [](uint16_t pitch, int frame, bool echo = false) {
                return echo ? Note{ MENU_SAMPLE, pitch, 0x9BE3, 0xD16B, 0x0114, 0x01F1, frame * FRAME, NOTE }
                            : Note{ MENU_SAMPLE, pitch, 0x80E3, 0xD16B, 0x07C6, 0x070D, frame * FRAME, NOTE };
            };
            g_sfxClose = Render({ fall(0x0D00, 0), fall(0x0831, 3), fall(0x0D08, 4, true), fall(0x09BD, 6), fall(0x0835, 8, true),
                                    fall(0x07BB, 9), fall(0x074B, 10), fall(0x09C3, 11, true), fall(0x07BF, 14, true) }, 44100);
            // MEW_DUMP_SFX=folder: the sounds as raw 44.1 kHz stereo files, for comparing with the game's.
            if (const char* dir = getenv("MEW_DUMP_SFX"))
                for (auto [name, pcm] : { std::pair{ "open", &g_sfxOpen }, { "cursor", &g_sfxCursor }, { "close", &g_sfxClose } })
                    if (FILE* f = fopen((std::string(dir) + "/" + name + ".raw").c_str(), "wb"))
                    {
                        fwrite(pcm->data(), 2, pcm->size(), f);
                        fclose(f);
                    }
        }
    }

    // ---- Drawing ----

    Canvas MakeCanvas(uint32_t* px, int w, int h)
    {
        Canvas c{ px, w, h, std::max(1, int(std::lround(h / 240.0))), 0, 0, 0 };
        c.ox = std::max(0, (w - 320 * c.k) / 2);
        c.rows = h / c.k;
        return c;
    }

    Rgb Scale(Rgb c, float f) { return { int(c.r * f), int(c.g * f), int(c.b * f) }; }

    uint32_t Pack(Rgb c)
    {
        return uint32_t(std::clamp(c.r, 0, 255)) | uint32_t(std::clamp(c.g, 0, 255)) << 8 | uint32_t(std::clamp(c.b, 0, 255)) << 16 | 0xFF000000u;
    }

    void Fill(Canvas& c, int x, int y, int w, int h, Rgb color, float alpha)
    {
        int y0 = std::max(y, c.clipTop), y1 = std::min(y + h, c.clipBottom);
        int px0 = std::max(0, c.ox + x * c.k), px1 = std::min(c.w, c.ox + (x + w) * c.k);
        int py0 = std::max(0, c.oy + y0 * c.k), py1 = std::min(c.h, c.oy + y1 * c.k);
        for (int py = py0; py < py1; py++)
            for (int px = px0; px < px1; px++)
            {
                uint32_t& p = c.px[size_t(py) * c.w + px];
                if (alpha >= 1.0f)
                    p = Pack(color);
                else
                {
                    Rgb under{ int(p & 0xFF), int((p >> 8) & 0xFF), int((p >> 16) & 0xFF) };
                    p = Pack({ int(under.r + (color.r - under.r) * alpha), int(under.g + (color.g - under.g) * alpha),
                        int(under.b + (color.b - under.b) * alpha) });
                }
            }
    }

    void Glyph(Canvas& c, int x, int y, char ch, Rgb color, float alpha)
    {
        const game::font::Glyph& g = game::font::Get(ch);
        for (int r = 0; r < game::font::HEIGHT; r++)
            for (int col = 0; col < g.width; col++)
                if (g.rows[r] & (1 << col))
                    Fill(c, x + col, y + r, 1, 1, color, alpha);
    }

    int TextWidth(const std::string& s) { return game::font::TextWidth(s.c_str(), int(s.size())); }

    void Text(Canvas& c, int x, int y, const std::string& s, Rgb color, Rgb shadow, float alpha)
    {
        int pen = x;
        for (char ch : s)
        {
            Glyph(c, pen + 1, y + 1, ch, shadow, alpha);
            Glyph(c, pen, y, ch, color, alpha);
            pen += game::font::Advance(ch);
        }
    }

    std::vector<std::string> Wrap(const std::string& text, int width)
    {
        std::vector<std::string> lines;
        std::string line, word;
        auto flush = [&] {
            if (word.empty())
                return;
            std::string tried = line.empty() ? word : line + " " + word;
            if (!line.empty() && TextWidth(tried) > width)
            {
                lines.push_back(line);
                line = word;
            }
            else
                line = tried;
            word.clear();
        };
        for (char ch : text)
        {
            if (ch == ' ')
                flush();
            else
                word += ch;
        }
        flush();
        if (!line.empty())
            lines.push_back(line);
        if (lines.empty())
            lines.push_back("");
        return lines;
    }

    void Box(Canvas& c, int x, int y, int w, int h, float bright, Rgb inside, float insideAlpha, bool stars, float alpha)
    {
        static const Rgb FRAME_ROWS[5] = { { 99, 0, 0 }, { 247, 206, 214 }, { 198, 107, 132 }, { 231, 148, 189 }, { 173, 57, 82 } };
        Fill(c, x + 5, y + 5, w - 10, h - 10, inside, insideAlpha * alpha);
        for (int i = 0; i < 5; i++)
        {
            Rgb col = Scale(FRAME_ROWS[i], bright);
            Fill(c, x + i, y + i, w - 2 * i, 1, col, alpha);
            Fill(c, x + i, y + h - 1 - i, w - 2 * i, 1, col, alpha);
            Fill(c, x + i, y + i + 1, 1, h - 2 * i - 2, col, alpha);
            Fill(c, x + w - 1 - i, y + i + 1, 1, h - 2 * i - 2, col, alpha);
        }
        if (!stars)
            return;
        Rgb gold = Scale({ 255, 247, 123 }, bright), dark = Scale({ 214, 189, 66 }, bright);
        for (auto [sx, sy] : { std::pair{ x + 2, y + 2 }, { x + w - 3, y + 2 }, { x + 2, y + h - 3 }, { x + w - 3, y + h - 3 } })
        {
            Fill(c, sx - 2, sy, 5, 1, dark);
            Fill(c, sx, sy - 2, 1, 5, dark);
            Fill(c, sx - 1, sy, 3, 1, gold);
            Fill(c, sx, sy - 1, 1, 3, gold);
        }
    }

    std::vector<uint32_t> Backdrop(const uint32_t* px, int w, int h, int k)
    {
        std::vector<uint32_t> a(px, px + size_t(w) * h), b(a.size());
        // A box blur, twice each way, then darker and a little rose.
        int r = 2 * k;
        for (int pass = 0; pass < 2; pass++)
        {
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    int sum[3] = {}, n = 0;
                    for (int dx = -r; dx <= r; dx++)
                    {
                        uint32_t p = a[size_t(y) * w + std::clamp(x + dx, 0, w - 1)];
                        sum[0] += p & 0xFF;
                        sum[1] += (p >> 8) & 0xFF;
                        sum[2] += (p >> 16) & 0xFF;
                        n++;
                    }
                    b[size_t(y) * w + x] = uint32_t(sum[0] / n) | uint32_t(sum[1] / n) << 8 | uint32_t(sum[2] / n) << 16;
                }
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    int sum[3] = {}, n = 0;
                    for (int dy = -r; dy <= r; dy++)
                    {
                        uint32_t p = b[size_t(std::clamp(y + dy, 0, h - 1)) * w + x];
                        sum[0] += p & 0xFF;
                        sum[1] += (p >> 8) & 0xFF;
                        sum[2] += (p >> 16) & 0xFF;
                        n++;
                    }
                    a[size_t(y) * w + x] = uint32_t(sum[0] / n) | uint32_t(sum[1] / n) << 8 | uint32_t(sum[2] / n) << 16;
                }
        }
        for (uint32_t& p : a)
            p = Pack({ int((p & 0xFF) * 0.42f) + 10, int(((p >> 8) & 0xFF) * 0.40f) + 2, int(((p >> 16) & 0xFF) * 0.42f) + 8 });
        return a;
    }

    // ---- Screens ----

    namespace
    {
        constexpr int FADE = 8;
    }

    void Screen::Open()
    {
        m_open = true;
        m_closing = false;
        m_fade = 0;
        m_backdrop.clear();
        StopSounds();
        MakeSounds();
        Play(Sfx::Open);
    }

    void Screen::Close()
    {
        Play(Sfx::Close);
        m_closing = true;
        m_fade = FADE + 10; // Long enough for the sound.
    }

    void Screen::Tick()
    {
        if (!m_closing)
            m_fade = std::min(FADE, m_fade + 1);
        else if (--m_fade <= 0)
        {
            m_open = false;
            StopSounds();
        }
    }

    float Screen::Shown() const { return std::clamp(float(std::min(m_fade, FADE)) / FADE, 0.0f, 1.0f); }
    int Screen::Slide() const { return int((1.0f - Shown()) * 12); }

    void Screen::Begin(Canvas& c)
    {
        if (m_backdrop.empty() || m_w != c.w || m_h != c.h)
        {
            m_backdrop = Backdrop(c.px, c.w, c.h, c.k);
            m_w = c.w;
            m_h = c.h;
        }
        m_game.clear();
        if (Shown() < 1.0f)
            m_game.assign(c.px, c.px + m_backdrop.size());
        std::copy(m_backdrop.begin(), m_backdrop.end(), c.px);
    }

    // Faded in from (or out to) the game's picture.
    void Screen::End(Canvas& c)
    {
        float t = Shown();
        for (size_t i = 0; i < m_game.size(); i++)
        {
            uint32_t a = m_game[i], b = c.px[i];
            auto mixc = [&](int shift) { return uint32_t(((a >> shift) & 0xFF) + (int((b >> shift) & 0xFF) - int((a >> shift) & 0xFF)) * t) << shift; };
            c.px[i] = mixc(0) | mixc(8) | mixc(16) | 0xFF000000u;
        }
    }

    // ---- Sounds ----

    void Play(Sfx s)
    {
        const std::vector<int16_t>& pcm = s == Sfx::Open ? g_sfxOpen : s == Sfx::Cursor ? g_sfxCursor : s == Sfx::Confirm ? g_sfxConfirm : g_sfxClose;
        if (pcm.empty())
            return;
        Sound sound;
        sound.pcm = pcm;
        g_sounds.push_back(std::move(sound));
    }

    void PlayVoice(std::vector<int16_t> pcm, int delayFrames)
    {
        StopVoice();
        Sound s;
        s.pcm = std::move(pcm);
        s.delay = delayFrames * FRAME;
        s.voice = true;
        g_sounds.push_back(std::move(s));
    }

    void StopVoice()
    {
        g_sounds.erase(std::remove_if(g_sounds.begin(), g_sounds.end(), [](const Sound& s) { return s.voice; }), g_sounds.end());
    }

    bool VoicePlaying()
    {
        return std::any_of(g_sounds.begin(), g_sounds.end(), [](const Sound& s) { return s.voice; });
    }

    void StopSounds() { g_sounds.clear(); }

    void Mix(int16_t* out, int frames)
    {
        std::fill(out, out + frames * 2, int16_t(0));
        for (Sound& s : g_sounds)
            for (int i = 0; i < frames; i++)
            {
                if (s.delay > 0)
                {
                    s.delay--;
                    continue;
                }
                if (s.pos + 1 >= s.pcm.size())
                    break;
                out[i * 2] = int16_t(std::clamp(out[i * 2] + s.pcm[s.pos], -32768, 32767));
                out[i * 2 + 1] = int16_t(std::clamp(out[i * 2 + 1] + s.pcm[s.pos + 1], -32768, 32767));
                s.pos += 2;
            }
        g_sounds.erase(std::remove_if(g_sounds.begin(), g_sounds.end(), [](const Sound& s) { return s.pos + 1 >= s.pcm.size(); }), g_sounds.end());
    }
}
