#include "backlog.h"
#include "input.h"
#include "../game/dialogue.h"
#include "../game/font.h"
#include "../hw/cdrom.h"
#include "../hw/input.h"
#include "../hw/spu.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace host::backlog
{
    namespace
    {
        using namespace psx::input;
        namespace dialogue = game::dialogue;

        // ---- Auto and skip ----

        bool g_auto, g_skip;
        uint16_t g_previous;   // Buttons last frame (for presses).
        int g_pressing;        // Frames left of a confirm press made for the player.
        int g_released;        // Frames to leave the button up after one.
        int g_notTalking;
        // The button hints above the message box: shown for a few seconds when a conversation starts and after each
        // use of log, skip or auto, and while skip or auto runs; otherwise they fade, so they never stay over the
        // game's own pictures (the member screen's labels sit where they go).
        int g_hintFrames;
        constexpr int HINT_SHOW = 300, HINT_FADE = 30;

        // ---- The log screen ----

        struct Sound
        {
            std::vector<int16_t> pcm; // 44.1 kHz stereo.
            size_t pos = 0;
            int delay = 0;            // Samples before it starts.
            bool voice = false;
        };

        bool g_open;
        bool g_closing;
        int g_fade;               // 0..FADE: how far the screen has come in (or gone out).
        constexpr int FADE = 8;
        // The bottom face button (A) plays a voice, the right one (B) or Triangle closes: Cross and Circle, or the
        // other way round with the confirm button swapped.
        uint16_t g_playButton = CROSS, g_closeButton = CIRCLE;
        std::vector<dialogue::Entry> g_entries;
        int g_selected;
        float g_scroll, g_scrollTarget;
        uint16_t g_held;
        int g_repeat;
        int g_tick;
        std::string g_names[16]; // What the player presses for each of the game's buttons.
        bool g_used;              // The conversation buttons are on (Filter is called).
        int g_playing = -1;       // Entry whose voice plays.
        std::vector<Sound> g_sounds;
        std::vector<int16_t> g_sfxOpen, g_sfxCursor, g_sfxConfirm, g_sfxClose;

        // The picture behind: blurred and darkened once when the log opens.
        std::vector<uint32_t> g_background;
        int g_bgW, g_bgH;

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

        void Play(const std::vector<int16_t>& pcm, int delayFrames = 0)
        {
            if (pcm.empty())
                return;
            Sound s;
            s.pcm = pcm;
            s.delay = delayFrames * FRAME;
            g_sounds.push_back(std::move(s));
        }

        void StopVoice()
        {
            g_sounds.erase(std::remove_if(g_sounds.begin(), g_sounds.end(), [](const Sound& s) { return s.voice; }), g_sounds.end());
            g_playing = -1;
        }

        void PlayVoice(int index)
        {
            StopVoice();
            const dialogue::Entry& e = g_entries[size_t(index)];
            Sound s;
            s.voice = true;
            // The part the game played; then, if the player had moved on before its end, on to the silence after
            // it on the disc (where the channel's next clip begins).
            bool whole = e.complete && e.sectors > 0;
            if (!psx::cdrom::DecodeClip(psx::cdrom::XaClip{ e.lba, e.file, e.channel }, std::max(e.sectors, 1), !whole, 400, s.pcm))
                return;
            float gain = psx::spu::g_options.volume;
            for (int16_t& v : s.pcm)
                v = int16_t(std::clamp(int(v * gain), -32768, 32767));
            s.delay = 6 * FRAME;
            g_sounds.push_back(std::move(s));
            g_playing = index;
        }

        // ---- Drawing, in the game's 320x240 pixels scaled to the picture ----

        struct Canvas
        {
            uint32_t* px;
            int w, h;
            int k;        // Picture pixels per game pixel.
            int ox, oy;   // Where game pixel (0, 0) is.
            int clipTop = 0, clipBottom = 1 << 30; // Game pixels.
        };

        struct Rgb
        {
            int r, g, b;
        };

        Rgb Scale(Rgb c, float f) { return { int(c.r * f), int(c.g * f), int(c.b * f) }; }

        uint32_t Pack(Rgb c)
        {
            return uint32_t(std::clamp(c.r, 0, 255)) | uint32_t(std::clamp(c.g, 0, 255)) << 8 | uint32_t(std::clamp(c.b, 0, 255)) << 16 | 0xFF000000u;
        }

        // Fills game pixels [x, x+w) x [y, y+h), blending with what is there (alpha 0..1).
        void Fill(Canvas& c, int x, int y, int w, int h, Rgb color, float alpha = 1.0f)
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

        void Glyph(Canvas& c, int x, int y, char ch, Rgb color, float alpha = 1.0f)
        {
            const game::font::Glyph& g = game::font::Get(ch);
            for (int r = 0; r < game::font::HEIGHT; r++)
                for (int col = 0; col < g.width; col++)
                    if (g.rows[r] & (1 << col))
                        Fill(c, x + col, y + r, 1, 1, color, alpha);
        }

        int TextWidth(const std::string& s) { return game::font::TextWidth(s.c_str(), int(s.size())); }

        // Text with the game's dark shadow to the right and below.
        void Text(Canvas& c, int x, int y, const std::string& s, Rgb color, Rgb shadow = { 40, 16, 32 }, float alpha = 1.0f)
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

        // The game's message box: a frame of five rows (dark red outside, then light pink, rose, pink, dark rose),
        // a dark see-through inside, gold stars at the corners.
        void Box(Canvas& c, int x, int y, int w, int h, float bright, Rgb inside, float insideAlpha, bool stars, float alpha = 1.0f)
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

        // Layout of the list, in game pixels.
        constexpr int LIST_X = 22, LIST_W = 276, LIST_TOP = 30;
        // The list ends above the button hints at the bottom, which depend on the picture's height (the game shows
        // 234 lines in places, 240 in others).
        int g_rows = 240;
        int ListBottom() { return g_rows - 26; }
        constexpr int LINE_H = 13, NAME_H = 10, GAP = 7;
        constexpr int TEXT_W = LIST_W - 36; // Room for the voice note at the right.

        struct Layout
        {
            int top, height;
            std::vector<std::string> lines;
        };
        std::vector<Layout> g_layout;
        int g_contentHeight;

        void MakeLayout()
        {
            g_layout.clear();
            int y = 0;
            for (const dialogue::Entry& e : g_entries)
            {
                Layout l;
                l.lines = Wrap(e.text, TEXT_W);
                l.top = y;
                l.height = (e.name.empty() ? 0 : NAME_H) + 10 + 8 + int(l.lines.size()) * LINE_H;
                y += l.height + GAP;
                g_layout.push_back(std::move(l));
            }
            g_contentHeight = std::max(0, y - GAP);
        }

        // Scroll so the selected line is in view (with the one before it showing a little when there is room).
        void Follow(bool now)
        {
            if (g_layout.empty())
                return;
            const Layout& l = g_layout[size_t(g_selected)];
            int view = ListBottom() - LIST_TOP;
            float target = g_scrollTarget;
            if (l.top - 12 < target)
                target = float(std::max(0, l.top - 12));
            if (l.top + l.height + 4 > target + view)
                target = float(l.top + l.height + 4 - view);
            target = std::clamp(target, 0.0f, float(std::max(0, g_contentHeight - view + 4)));
            g_scrollTarget = target;
            if (now)
                g_scroll = target;
        }

        std::string ButtonName(int bit, const char* fallback)
        {
            const std::string& n = g_names[bit & 15];
            return n.empty() ? fallback : n;
        }

        void MakeBackground(const uint32_t* px, int w, int h, int k)
        {
            g_bgW = w;
            g_bgH = h;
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
            g_background = std::move(a);
        }

        // Game pixels from the picture's top left, at its scale (a picture 224 to 256 lines tall is one game screen).
        Canvas MakeCanvas(uint32_t* px, int w, int h)
        {
            Canvas c{ px, w, h, std::max(1, int(std::lround(h / 240.0))), 0, 0 };
            c.ox = std::max(0, (w - 320 * c.k) / 2);
            c.oy = 0;
            g_rows = h / c.k;
            return c;
        }

        // Above the message box on the right, across from the speaker's name: the buttons for the log, skip and auto,
        // with skip and auto lit (and pulsing, so they read as running) while they are on.
        void DrawMarks(uint32_t* px, int w, int h)
        {
            if (!g_used || (!dialogue::InDialogue() && !g_skip))
                return;
            float alpha = g_skip || g_auto ? 1.0f : std::clamp(1.0f - float(g_hintFrames - HINT_SHOW) / HINT_FADE, 0.0f, 1.0f);
            if (alpha <= 0.0f)
                return;
            Canvas c = MakeCanvas(px, w, h);
            struct Item
            {
                std::string button, label;
                bool on;
            };
            const Item items[3] = {
                { ButtonName(12, "Triangle"), "Log", false },
                { ButtonName(3, "Start"), g_skip ? "Skip >>" : "Skip", g_skip },
                { ButtonName(0, "Select"), "Auto", g_auto },
            };
            constexpr int GAP = 7, SPACE = 3, PAD = 7;
            int width = 0;
            for (const Item& it : items)
                width += TextWidth(it.button) + SPACE + TextWidth(it.label) + GAP;
            width += 2 * PAD - GAP;
            int x = 320 - width - 4, y = std::max(0, g_rows - 87);
            Box(c, x, y, width, 21, 1.0f, { 64, 40, 54 }, 0.75f, false, alpha);
            float pulse = 0.75f + 0.25f * std::sin(float(g_tick) * 0.12f);
            int pen = x + PAD;
            for (const Item& it : items)
            {
                Text(c, pen, y + 5, it.button, it.on ? Rgb{ 255, 214, 90 } : Rgb{ 214, 178, 96 }, { 40, 16, 32 }, alpha);
                pen += TextWidth(it.button) + SPACE;
                Text(c, pen, y + 5, it.label, it.on ? Scale({ 255, 236, 244 }, pulse) : Rgb{ 168, 150, 160 }, { 40, 16, 32 }, alpha);
                pen += TextWidth(it.label) + GAP;
            }
            g_tick++;
        }
    }

    Events Filter(uint16_t& buttons)
    {
        g_used = true;
        Events ev;
        uint16_t pressed = buttons & ~g_previous;
        g_previous = buttons;
        bool talking = dialogue::InDialogue();
        if (!talking)
            g_hintFrames = 0; // The next conversation shows them again.
        if (talking)
        {
            g_hintFrames++;
            if (pressed & (TRIANGLE | SELECT | START))
                g_hintFrames = 0;
            g_notTalking = 0;
            buttons &= uint16_t(~(TRIANGLE | SELECT | START));
            if (pressed & TRIANGLE)
            {
                ev.openLog = true;
                if (g_skip)
                {
                    g_skip = false;
                    ev.skipChanged = true;
                }
            }
            if (pressed & SELECT)
            {
                g_auto = !g_auto;
                ev.autoChanged = true;
            }
            if (pressed & START)
            {
                g_skip = !g_skip;
                ev.skipChanged = true;
            }
        }
        else if (g_skip)
        {
            // Between lines things happen on screen (people walk, the scene changes): skip goes on through them.
            // It ends when the player plays again (any button; Start is taken, as it turns skip off), or when no
            // line has come for about ten seconds of the game's time (two at five times the speed).
            if (pressed & START)
                buttons &= uint16_t(~START);
            if (pressed || ++g_notTalking > 600)
            {
                g_skip = false;
                ev.skipChanged = true;
            }
        }

        // Confirm presses for the player: held two frames, then up for three.
        if (g_pressing > 0)
        {
            buttons |= CIRCLE;
            if (--g_pressing == 0)
                g_released = 3;
            return ev;
        }
        if (g_released > 0)
        {
            g_released--;
            return ev;
        }
        if (!talking || (!g_skip && !g_auto) || ev.openLog)
            return ev;
        int waiting = dialogue::WaitingFrames();
        bool go = false;
        if (waiting > 0)
        {
            if (g_skip)
                go = true;
            else if (dialogue::VoicePlaying())
                go = false;
            else if (dialogue::CurrentVoiced())
                go = waiting >= 30 && dialogue::FramesSinceVoice() >= 40;
            else
                go = waiting >= std::min(60 + 3 * int(dialogue::CurrentLength()), 420);
        }
        if (go && !(buttons & (CIRCLE | CROSS)))
        {
            buttons |= CIRCLE;
            g_pressing = 1;
        }
        return ev;
    }

    void SetButtonNames(const std::string names[16])
    {
        for (int i = 0; i < 16; i++)
            g_names[i] = names[i];
    }

    bool AutoOn() { return g_auto; }
    bool Skipping() { return g_skip; }

    void Reset()
    {
        g_skip = false;
        g_pressing = g_released = 0;
        g_previous = 0;
    }

    void Open(controls::Style style, bool swapConfirm)
    {
        g_playButton = swapConfirm ? CIRCLE : CROSS;
        g_closeButton = swapConfirm ? CROSS : CIRCLE;
        g_open = true;
        g_closing = false;
        g_fade = 0;
        (void)style; // The hints use the names the host gives (SetButtonNames).
        g_entries = dialogue::Log();
        g_selected = std::max(0, int(g_entries.size()) - 1);
        g_scroll = g_scrollTarget = 0;
        // Buttons held as it opens (the Triangle that opened it) count as pressed already.
        g_held = 0xFFFF;
        g_repeat = 0;
        g_playing = -1;
        g_sounds.clear();
        g_background.clear();
        MakeLayout();
        Follow(true);
        MakeSounds();
        Play(g_sfxOpen);
    }

    bool IsOpen() { return g_open; }

    void Update(uint16_t buttons)
    {
        g_tick++;
        if (g_closing)
        {
            if (--g_fade <= 0)
            {
                g_open = false;
                g_sounds.clear();
            }
            return;
        }
        g_fade = std::min(FADE, g_fade + 1);
        uint16_t pressed = buttons & ~g_held;
        g_held = buttons;
        // Up and Down repeat when held.
        uint16_t dir = buttons & (UP | DOWN);
        if (dir && !(pressed & (UP | DOWN)))
        {
            if (++g_repeat >= 18 && (g_repeat - 18) % 5 == 0)
                pressed |= dir;
        }
        else
            g_repeat = 0;

        int n = int(g_entries.size());
        if ((pressed & UP) && g_selected > 0)
        {
            g_selected--;
            Play(g_sfxCursor);
        }
        else if ((pressed & DOWN) && g_selected + 1 < n)
        {
            g_selected++;
            Play(g_sfxCursor);
        }
        if (pressed & g_playButton)
        {
            if (n > 0 && g_entries[size_t(g_selected)].voiced)
            {
                Play(g_sfxConfirm);
                PlayVoice(g_selected);
            }
        }
        else if (pressed & (g_closeButton | TRIANGLE))
        {
            StopVoice();
            Play(g_sfxClose);
            g_closing = true;
            g_fade = FADE + 10; // Long enough for the sound.
        }
        Follow(false);
        g_scroll += (g_scrollTarget - g_scroll) * 0.35f;
        if (std::abs(g_scrollTarget - g_scroll) < 0.5f)
            g_scroll = g_scrollTarget;
    }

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
        for (size_t i = g_sounds.size(); i-- > 0;)
            if (g_sounds[i].pos + 1 >= g_sounds[i].pcm.size())
            {
                if (g_sounds[i].voice)
                    g_playing = -1;
                g_sounds.erase(g_sounds.begin() + long(i));
            }
    }

    namespace
    {
        void DrawLog(Canvas& c, int slide);
    }

    void Draw(uint32_t* px, int w, int h)
    {
        if (!g_open)
        {
            DrawMarks(px, w, h);
            return;
        }
        Canvas c = MakeCanvas(px, w, h);
        if (g_background.empty() || g_bgW != w || g_bgH != h)
            MakeBackground(px, w, h, c.k);
        // The log is drawn over the blurred picture, then faded in from (or out to) the game's picture.
        float t = std::clamp(float(std::min(g_fade, FADE)) / FADE, 0.0f, 1.0f);
        std::vector<uint32_t> game;
        if (t < 1.0f)
            game.assign(px, px + g_background.size());
        std::copy(g_background.begin(), g_background.end(), px);
        DrawLog(c, int((1.0f - t) * 12)); // The list rises into place as it comes in.
        if (t < 1.0f)
            for (size_t i = 0; i < game.size(); i++)
            {
                uint32_t a = game[i], b = px[i];
                auto mixc = [&](int shift) { return uint32_t(((a >> shift) & 0xFF) + (int((b >> shift) & 0xFF) - int((a >> shift) & 0xFF)) * t) << shift; };
                px[i] = mixc(0) | mixc(8) | mixc(16) | 0xFF000000u;
            }
    }

    namespace
    {
        void DrawLog(Canvas& c, int slide)
        {
            const float ui = 1.0f;

            // Title.
            std::string title = "Dialogue Log";
            int titleW = TextWidth(title) + 28;
            Box(c, (320 - titleW) / 2, 6 + slide / 2, titleW, 21, ui, { 70, 36, 56 }, 0.8f, true);
            Text(c, (320 - TextWidth(title)) / 2, 11 + slide / 2, title, Scale({ 255, 240, 246 }, ui));

            // The lines.
            c.clipTop = LIST_TOP - 2;
            c.clipBottom = ListBottom() + 2;
            if (g_entries.empty())
                Text(c, (320 - TextWidth("Nothing said yet.")) / 2, g_rows / 2 - 6, "Nothing said yet.", Scale({ 220, 200, 210 }, ui));
            for (size_t i = 0; i < g_entries.size(); i++)
            {
                const dialogue::Entry& e = g_entries[i];
                const Layout& l = g_layout[i];
                int y = LIST_TOP + l.top - int(std::lround(g_scroll)) + slide;
                if (y > ListBottom() || y + l.height < LIST_TOP)
                    continue;
                bool sel = int(i) == g_selected;
                float bright = (sel ? 1.0f : 0.55f) * ui;
                int boxY = y + (e.name.empty() ? 0 : NAME_H);
                int boxH = l.height - (e.name.empty() ? 0 : NAME_H);
                if (sel)
                {
                    // A soft glow round the chosen line.
                    Fill(c, LIST_X - 2, boxY - 2, LIST_W + 4, boxH + 4, { 255, 150, 200 }, 0.35f * ui);
                }
                Box(c, LIST_X, boxY, LIST_W, boxH, bright, sel ? Rgb{ 96, 50, 76 } : Rgb{ 40, 26, 36 }, sel ? 0.82f : 0.7f, sel);
                if (!e.name.empty())
                {
                    int nw = TextWidth(e.name) + 16;
                    Box(c, LIST_X + 6, y, nw, 19, bright, { 70, 36, 56 }, 0.9f, false);
                    Text(c, LIST_X + 14, y + 4, e.name, Scale({ 255, 236, 244 }, sel ? 1.0f : 0.75f));
                }
                Rgb ink = sel ? Rgb{ 255, 255, 255 } : Rgb{ 196, 186, 192 };
                for (size_t k = 0; k < l.lines.size(); k++)
                    Text(c, LIST_X + 12, boxY + 9 + int(k) * LINE_H, l.lines[k], Scale(ink, ui));
                if (e.voiced)
                {
                    // A note: this line has a voice (it blinks while it plays).
                    bool on = g_playing != int(i) || (g_tick / 8) % 2 == 0;
                    if (on)
                        Text(c, LIST_X + LIST_W - 14, boxY + 7, "\x80", Scale({ 255, 190, 222 }, bright));
                }
                if (sel)
                {
                    // The game's cursor is a heart; this one bobs beside the line.
                    int bob = int(std::lround(std::sin(float(g_tick) * 0.15f) * 1.5f));
                    Text(c, LIST_X - 12 + bob, boxY + 9, "\x7F", Scale({ 255, 120, 172 }, ui));
                }
            }
            c.clipTop = 0;
            c.clipBottom = 1 << 30;

            // A scroll bar when there is more than fits.
            int view = ListBottom() - LIST_TOP;
            if (g_contentHeight > view)
            {
                int barX = LIST_X + LIST_W + 6;
                Fill(c, barX, LIST_TOP, 3, view, { 90, 50, 70 }, 0.7f * ui);
                int thumb = std::max(12, view * view / g_contentHeight);
                int at = int((view - thumb) * (g_scroll / float(std::max(1, g_contentHeight - view + 4))));
                Fill(c, barX, LIST_TOP + std::clamp(at, 0, view - thumb), 3, thumb, Scale({ 247, 170, 205 }, ui));
            }

            // What the buttons do.
            auto bit = [](uint16_t b) { return b == CIRCLE ? 13 : 14; };
            std::string hint = "Up/Down: Choose   " + ButtonName(bit(g_playButton), g_playButton == CIRCLE ? "Circle" : "Cross") + ": Play voice   " +
                ButtonName(bit(g_closeButton), g_closeButton == CIRCLE ? "Circle" : "Cross") + ": Close";
            Fill(c, 0, g_rows - 20, 320, 20, { 30, 16, 26 }, 0.6f * ui);
            Text(c, (320 - TextWidth(hint)) / 2, g_rows - 17, hint, Scale({ 240, 214, 228 }, ui));
        }
    }
}
