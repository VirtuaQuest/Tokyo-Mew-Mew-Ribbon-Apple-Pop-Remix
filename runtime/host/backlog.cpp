#include "backlog.h"
#include "input.h"
#include "ui.h"
#include "../game/dialogue.h"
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
        using ui::Box;
        using ui::Canvas;
        using ui::Fill;
        using ui::Rgb;
        using ui::Scale;
        using ui::Text;
        using ui::TextWidth;
        using ui::Wrap;

        // ---- Auto and skip ----

        bool g_auto, g_skip;
        uint16_t g_previous;   // Buttons last frame (for presses).
        Keys g_previousKeys;
        int g_pressing;        // Frames left of a confirm press made for the player.
        int g_released;        // Frames to leave the button up after one.
        int g_notTalking;
        // The button hints above the message box: shown for a few seconds when a conversation starts and after each
        // use of log, skip or auto, and while skip or auto runs; otherwise they fade, so they never stay over the
        // game's own pictures (the member screen's labels sit where they go).
        int g_hintFrames;
        constexpr int HINT_SHOW = 300, HINT_FADE = 30;

        // ---- The log screen ----

        ui::Screen g_screen;
        // The bottom face button (A) plays a voice, the right one (B) or the log's own closes: Cross and Circle, or the
        // other way round with the confirm button swapped.
        uint16_t g_playButton = CROSS, g_closeButton = CIRCLE;
        std::vector<dialogue::Entry> g_entries;
        int g_selected;
        float g_scroll, g_scrollTarget;
        uint16_t g_held;
        bool g_logHeld;
        int g_repeat;
        int g_tick;
        std::string g_names[16]; // What the player presses for each of the game's buttons.
        std::string g_keyNames[3]; // And for the log, skip and auto.
        bool g_used;              // The conversation buttons are on (Filter is called).
        int g_playing = -1;       // Entry whose voice plays.

        void StopVoice()
        {
            ui::StopVoice();
            g_playing = -1;
        }

        void PlayVoice(int index)
        {
            StopVoice();
            const dialogue::Entry& e = g_entries[size_t(index)];
            std::vector<int16_t> pcm;
            // The part the game played; then, if the player had moved on before its end, on to the silence after
            // it on the disc (where the channel's next clip begins).
            bool whole = e.complete && e.sectors > 0;
            if (!psx::cdrom::DecodeClip(psx::cdrom::XaClip{ e.lba, e.file, e.channel }, std::max(e.sectors, 1), !whole, 400, pcm))
                return;
            float gain = psx::spu::g_options.volume;
            for (int16_t& v : pcm)
                v = int16_t(std::clamp(int(v * gain), -32768, 32767));
            ui::PlayVoice(std::move(pcm), 6);
            g_playing = index;
        }

        // ---- Drawing ----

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

        // Above the message box on the right, across from the speaker's name: the buttons for the log, skip and auto,
        // with skip and auto lit (and pulsing, so they read as running) while they are on.
        void DrawMarks(uint32_t* px, int w, int h)
        {
            if (!g_used || (!dialogue::InDialogue() && !g_skip))
                return;
            float alpha = g_skip || g_auto ? 1.0f : std::clamp(1.0f - float(g_hintFrames - HINT_SHOW) / HINT_FADE, 0.0f, 1.0f);
            if (alpha <= 0.0f)
                return;
            Canvas c = ui::MakeCanvas(px, w, h);
            g_rows = c.rows;
            struct Item
            {
                std::string button, label;
                bool on;
            };
            const Item items[3] = {
                { g_keyNames[0], "Log", false },
                { g_keyNames[1], g_skip ? "Skip >>" : "Skip", g_skip },
                { g_keyNames[2], "Auto", g_auto },
            };
            constexpr int GAP = 7, SPACE = 3, PAD = 7;
            int width = 0;
            for (const Item& it : items)
                if (!it.button.empty())
                    width += TextWidth(it.button) + SPACE + TextWidth(it.label) + GAP;
            if (!width)
                return;
            width += 2 * PAD - GAP;
            int x = 320 - width - 4, y = std::max(0, g_rows - 87);
            Box(c, x, y, width, 21, 1.0f, { 64, 40, 54 }, 0.75f, false, alpha);
            float pulse = 0.75f + 0.25f * std::sin(float(g_tick) * 0.12f);
            int pen = x + PAD;
            for (const Item& it : items)
            {
                if (it.button.empty())
                    continue; // Nothing is set for it.
                Text(c, pen, y + 5, it.button, it.on ? Rgb{ 255, 214, 90 } : Rgb{ 214, 178, 96 }, { 40, 16, 32 }, alpha);
                pen += TextWidth(it.button) + SPACE;
                Text(c, pen, y + 5, it.label, it.on ? Scale({ 255, 236, 244 }, pulse) : Rgb{ 168, 150, 160 }, { 40, 16, 32 }, alpha);
                pen += TextWidth(it.label) + GAP;
            }
            g_tick++;
        }
    }

    Events Filter(uint16_t& buttons, const Keys& keys)
    {
        g_used = true;
        Events ev;
        uint16_t pressed = buttons & ~g_previous;
        g_previous = buttons;
        const Keys now = { keys.log && !g_previousKeys.log, keys.skip && !g_previousKeys.skip, keys.automatic && !g_previousKeys.automatic, keys.taken };
        g_previousKeys = keys;
        bool talking = dialogue::InDialogue();
        if (!talking)
            g_hintFrames = 0; // The next conversation shows them again.
        if (talking)
        {
            g_hintFrames++;
            if (now.log || now.skip || now.automatic)
                g_hintFrames = 0;
            g_notTalking = 0;
            buttons &= uint16_t(~keys.taken);
            if (now.log)
            {
                ev.openLog = true;
                if (g_skip)
                {
                    g_skip = false;
                    ev.skipChanged = true;
                }
            }
            if (now.automatic)
            {
                g_auto = !g_auto;
                ev.autoChanged = true;
            }
            if (now.skip)
            {
                g_skip = !g_skip;
                ev.skipChanged = true;
            }
        }
        else if (g_skip)
        {
            // Between lines things happen on screen (people walk, the scene changes): skip goes on through them.
            // It ends when the player plays again (any button; skip's own is taken, as it turns skip off), or when no
            // line has come for about ten seconds of the game's time (two at five times the speed).
            if (now.skip)
                buttons &= uint16_t(~keys.taken);
            if (pressed || now.skip || ++g_notTalking > 600)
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

    void SetKeyNames(const std::string& log, const std::string& skip, const std::string& automatic)
    {
        g_keyNames[0] = log;
        g_keyNames[1] = skip;
        g_keyNames[2] = automatic;
    }

    bool AutoOn() { return g_auto; }
    bool Skipping() { return g_skip; }

    void Reset()
    {
        g_skip = false;
        g_pressing = g_released = 0;
        g_previous = 0;
        g_previousKeys = {};
    }

    void Open(controls::Style style, bool swapConfirm)
    {
        g_playButton = swapConfirm ? CIRCLE : CROSS;
        g_closeButton = swapConfirm ? CROSS : CIRCLE;
        g_screen.Open();
        (void)style; // The hints use the names the host gives (SetButtonNames).
        g_entries = dialogue::Log();
        g_selected = std::max(0, int(g_entries.size()) - 1);
        g_scroll = g_scrollTarget = 0;
        // Buttons held as it opens (the Triangle that opened it) count as pressed already.
        g_held = 0xFFFF;
        g_logHeld = true;
        g_repeat = 0;
        g_playing = -1;
        MakeLayout();
        Follow(true);
    }

    bool IsOpen() { return g_screen.IsOpen(); }

    void Update(uint16_t buttons, bool logKey)
    {
        const bool logPressed = logKey && !g_logHeld;
        g_logHeld = logKey;
        g_tick++;
        if (!ui::VoicePlaying())
            g_playing = -1;
        g_screen.Tick();
        if (!g_screen.IsOpen() || g_screen.Closing())
            return;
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
            ui::Play(ui::Sfx::Cursor);
        }
        else if ((pressed & DOWN) && g_selected + 1 < n)
        {
            g_selected++;
            ui::Play(ui::Sfx::Cursor);
        }
        if (pressed & g_playButton)
        {
            if (n > 0 && g_entries[size_t(g_selected)].voiced)
            {
                ui::Play(ui::Sfx::Confirm);
                PlayVoice(g_selected);
            }
        }
        else if ((pressed & g_closeButton) || logPressed)
        {
            StopVoice();
            g_screen.Close();
        }
        Follow(false);
        g_scroll += (g_scrollTarget - g_scroll) * 0.35f;
        if (std::abs(g_scrollTarget - g_scroll) < 0.5f)
            g_scroll = g_scrollTarget;
    }

    namespace
    {
        void DrawLog(Canvas& c, int slide);
    }

    void Draw(uint32_t* px, int w, int h)
    {
        if (!g_screen.IsOpen())
        {
            DrawMarks(px, w, h);
            return;
        }
        Canvas c = ui::MakeCanvas(px, w, h);
        g_rows = c.rows;
        g_screen.Begin(c);
        DrawLog(c, g_screen.Slide()); // The list rises into place as it comes in.
        g_screen.End(c);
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
