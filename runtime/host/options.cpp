#include "options.h"
#include "ui.h"
#include "../game/field.h"
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace host::options
{
    namespace
    {
        using ui::Canvas;
        using ui::Rgb;
        using namespace controls;

        constexpr int CIRCLE = 13, CROSS = 14, TRIANGLE = 12; // Bits of the game's buttons.
        enum Kind { HEADING, BINDING, SMALL_MAP, DIALOGUE, DEFAULTS };
        struct Row
        {
            Kind kind;
            std::string label;
            int item = 0; // 0-15 the game's buttons, 16 + a hotkey.
        };
        std::vector<Row> g_rows;

        ui::Screen g_screen;
        Settings* g_settings;
        bool g_changed;
        int g_selected, g_column;  // Column 0 the keyboard, 1 the controller.
        float g_scroll, g_scrollTo;
        int g_tick;
        Style g_style;
        bool g_controller;
        std::string g_note;        // What just happened, at the bottom.
        int g_noteFrames;
        bool g_sure;               // Defaults asked for once.

        int g_waiting;             // Frames left to press the new key or button (0: not waiting).
        bool g_release;            // Nothing counts until everything is let go.
        input::Raw g_before;
        int g_repeat;
        unsigned g_heldActions;

        enum Action { UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8, CHOOSE = 16, LEAVE = 32, CLEAR = 64 };

        void MakeRows()
        {
            g_rows.clear();
            auto button = [&](int bit, const char* what = nullptr) {
                g_rows.push_back({ BINDING, what ? std::string(what) + " (" + PsButtonName(bit) + ")" : PsButtonName(bit), bit });
            };
            auto hotkey = [&](int h) { g_rows.push_back({ BINDING, HotkeyName(h), PS_BUTTONS + h }); };
            g_rows.push_back({ HEADING, "The game" });
            button(CIRCLE, "Confirm");
            button(CROSS, "Cancel");
            button(TRIANGLE, "Menu");
            button(15);
            for (int bit : { 4, 6, 7, 5, 10, 11, 8, 9, 3, 0 })
                button(bit);
            g_rows.push_back({ HEADING, "Walking around" });
            hotkey(MAP);
            hotkey(OPTIONS);
            g_rows.push_back({ SMALL_MAP, "Small map" });
            g_rows.push_back({ HEADING, "Conversations" });
            hotkey(LOG);
            hotkey(SKIP);
            hotkey(AUTO);
            g_rows.push_back({ DIALOGUE, "Log, skip and auto" });
            g_rows.push_back({ HEADING, "Any time" });
            hotkey(FAST_FORWARD);
            hotkey(SPEED_TOGGLE);
            hotkey(SAVE_STATE);
            hotkey(LOAD_STATE);
            hotkey(NEXT_SLOT);
            hotkey(PREVIOUS_SLOT);
            g_rows.push_back({ HEADING, "" });
            g_rows.push_back({ DEFAULTS, "Restore the default controls" });
        }

        // ---- Bindings ----

        // What the player's controller does for one of the game's buttons: with the confirm button swapped, Circle's
        // place is Cross's and the other way round.
        std::string& Binding(int item, bool pad)
        {
            if (item >= PS_BUTTONS)
                return pad ? g_settings->hotkeyPad[item - PS_BUTTONS] : g_settings->hotkeyKeys[item - PS_BUTTONS];
            if (pad && g_settings->swapConfirm && (item == CIRCLE || item == CROSS))
                item = item == CIRCLE ? CROSS : CIRCLE;
            return pad ? g_settings->pad[item] : g_settings->keys[item];
        }

        std::string Join(const std::vector<std::string>& list)
        {
            std::string out;
            for (size_t i = 0; i < list.size(); i++)
                if (std::find(list.begin(), list.begin() + long(i), list[i]) == list.begin() + long(i))
                    out += (out.empty() ? "" : ",") + list[i];
            return out;
        }

        bool Has(int item, bool pad, const std::string& input)
        {
            const std::vector<std::string> list = Split(Binding(item, pad));
            return std::find(list.begin(), list.end(), input) != list.end();
        }

        // The game can't be played without these.
        bool Needed(int item) { return (item >= 4 && item <= 7) || item == CIRCLE || item == CROSS || item == TRIANGLE; }

        std::string NameOf(int item)
        {
            for (const Row& r : g_rows)
                if (r.kind == BINDING && r.item == item)
                    return r.label;
            return item < PS_BUTTONS ? PsButtonName(item) : HotkeyName(item - PS_BUTTONS);
        }

        std::string InputName(const std::string& input, bool pad) { return pad ? PadInputName(PadInputFromId(input), g_style) : input; }

        void Note(const std::string& text)
        {
            g_note = text;
            g_noteFrames = 240;
        }

        // Gives an action a key or a controller input. If another action that is wanted at the same moments has it, the
        // two swap.
        void Bind(int item, bool pad, const std::string& input)
        {
            constexpr int ITEMS = PS_BUTTONS + HOTKEY_COUNT;
            std::vector<std::string> mine = Split(Binding(item, pad));
            const std::string old = mine.empty() || mine[0] == input ? "" : mine[0];
            std::string swapped;
            for (int pass = 0; pass < 2; pass++) // First look, then change.
                for (int other = 0; other < ITEMS; other++)
                {
                    if (!Clash(item, other) || !Has(other, pad, input))
                        continue;
                    bool give = !old.empty();
                    for (int third = 0; third < ITEMS && give; third++)
                        if (third != item && third != other && Clash(other, third) && Has(third, pad, old))
                            give = false;
                    std::vector<std::string> theirs = Split(Binding(other, pad));
                    if (pass == 0)
                    {
                        if (!give && theirs.size() == 1 && Needed(other))
                        {
                            Note(InputName(input, pad) + " is " + NameOf(other) + ": change that first");
                            return;
                        }
                        continue;
                    }
                    if (give)
                        std::replace(theirs.begin(), theirs.end(), input, old);
                    else
                        theirs.erase(std::remove(theirs.begin(), theirs.end(), input), theirs.end());
                    Binding(other, pad) = Join(theirs);
                    swapped = NameOf(other) + (give ? " is now " + InputName(old, pad) : pad ? " has no button now" : " has no key now");
                }
            // The first one is replaced; others stay (the left stick beside the d-pad).
            mine.erase(std::remove(mine.begin(), mine.end(), input), mine.end());
            if (!mine.empty() && mine[0] == old)
                mine[0] = input;
            else
                mine.insert(mine.begin(), input);
            Binding(item, pad) = Join(mine);
            g_changed = true;
            Note(swapped.empty() ? NameOf(item) + ": " + InputName(input, pad) : swapped);
        }

        void RestoreDefaults()
        {
            for (int i = 0; i < PS_BUTTONS; i++)
            {
                g_settings->keys[i] = DefaultKeys(i);
                g_settings->pad[i] = DefaultPad(i);
            }
            for (int h = 0; h < HOTKEY_COUNT; h++)
            {
                g_settings->hotkeyKeys[h] = DefaultHotkeyKeys(h);
                g_settings->hotkeyPad[h] = DefaultHotkeyPad(h);
            }
            g_changed = true;
        }

        // ---- Moving about ----

        // This screen has fixed keys, so it works however the controls are set: arrows, Enter, Escape, Delete; the
        // d-pad or left stick and the bottom, right and left face buttons. The game's own keys work too where they
        // don't mean something else here.
        unsigned Actions(const input::Raw& raw)
        {
            static const std::pair<const char*, unsigned> KEYS[] = {
                { "Up", UP }, { "Down", DOWN }, { "Left", LEFT }, { "Right", RIGHT }, { "Return", CHOOSE }, { "Keypad Enter", CHOOSE },
                { "Escape", LEAVE }, { "Backspace", LEAVE }, { "Delete", CLEAR },
            };
            unsigned out = 0;
            for (const std::string& key : raw.keys)
            {
                bool fixed = false;
                for (auto [name, action] : KEYS)
                    if (key == name)
                    {
                        out |= action;
                        fixed = true;
                    }
                if (fixed)
                    continue;
                for (auto [bit, action] : { std::pair{ 4, UP }, { 6, DOWN }, { 7, LEFT }, { 5, RIGHT }, { CIRCLE, CHOOSE }, { CROSS, LEAVE } })
                    if (Has(bit, false, key))
                        out |= unsigned(action);
            }
            for (int in : raw.pads)
                switch (in)
                {
                case DPAD_UP: case LEFTY_MINUS: out |= UP; break;
                case DPAD_DOWN: case LEFTY_PLUS: out |= DOWN; break;
                case DPAD_LEFT: case LEFTX_MINUS: out |= LEFT; break;
                case DPAD_RIGHT: case LEFTX_PLUS: out |= RIGHT; break;
                case SOUTH: out |= CHOOSE; break;
                case EAST: out |= LEAVE; break;
                case WEST: out |= CLEAR; break;
                default: break;
                }
            return out;
        }

        void WaitForInput(const input::Raw& raw)
        {
            const bool pad = g_column == 1;
            const int item = g_rows[size_t(g_selected)].item;
            auto pressed = [](const auto& now, auto& before) {
                for (const auto& v : now)
                    if (std::find(before.begin(), before.end(), v) == before.end())
                        return &v;
                return static_cast<decltype(&now[0])>(nullptr);
            };
            const std::string* key = pressed(raw.keys, g_before.keys);
            const int* in = pressed(raw.pads, g_before.pads);
            if (key && *key == "Escape")
                Note("Not changed");
            else if (!pad && key && (*key == "F11" || *key == "F12"))
                Note(*key == "F11" ? "F11 is for full screen" : "F12 is for screenshots");
            else if (!pad && key)
                Bind(item, false, *key);
            else if (pad && in && *in != GUIDE)
                Bind(item, true, PadInputId(*in));
            else
            {
                g_before = raw; // Let go and pressed again counts.
                if (--g_waiting == 0)
                    Note("Not changed");
                return;
            }
            g_waiting = 0;
            g_release = true;
        }

        void Choose(const input::Raw& raw)
        {
            const Row& r = g_rows[size_t(g_selected)];
            ui::Play(ui::Sfx::Confirm);
            switch (r.kind)
            {
            case BINDING:
                if (g_column == 1 && !g_controller)
                {
                    Note("No controller is connected");
                    return;
                }
                g_before = raw;
                g_waiting = 300;
                g_noteFrames = 0;
                break;
            case SMALL_MAP:
                g_settings->smallMap = !g_settings->smallMap;
                g_changed = true;
                break;
            case DIALOGUE:
                g_settings->dialogueButtons = !g_settings->dialogueButtons;
                g_changed = true;
                break;
            case DEFAULTS:
                if (!g_sure)
                {
                    g_sure = true;
                    Note("All of them? Choose it again to restore them");
                    return;
                }
                RestoreDefaults();
                Note("The default controls are back");
                break;
            default:
                break;
            }
            g_sure = false;
        }

        // ---- Drawing ----

        constexpr int LINE = 14, TOP = 47, LEFT_X = 18, KEY_X = 148, PAD_X = 226, COLUMN_W = 76;
        int g_lines = 240;
        int Bottom() { return g_lines - 38; }

        // Cut to a width.
        std::string Fit(std::string s, int width)
        {
            if (ui::TextWidth(s) <= width)
                return s;
            while (!s.empty() && ui::TextWidth(s + "..") > width)
                s.pop_back();
            return s + "..";
        }

        std::string Shown(int item, bool pad)
        {
            const std::vector<std::string> list = Split(Binding(item, pad));
            return list.empty() ? "-" : InputName(list[0], pad);
        }
    }

    void Open(Settings& settings)
    {
        g_settings = &settings;
        MakeRows();
        g_selected = 1;
        g_scroll = g_scrollTo = 0;
        g_waiting = 0;
        g_release = true;
        g_sure = false;
        g_noteFrames = 0;
        g_heldActions = ~0u;
        g_screen.Open();
    }

    bool IsOpen() { return g_screen.IsOpen(); }

    bool TakeChanged()
    {
        const bool changed = g_changed;
        g_changed = false;
        return changed;
    }

    void Update(const input::Raw& raw, Style style, bool controller)
    {
        g_tick++;
        g_style = style;
        g_controller = controller;
        g_screen.Tick();
        if (g_noteFrames > 0)
            g_noteFrames--;
        g_scroll += (g_scrollTo - g_scroll) * 0.35f;
        if (std::abs(g_scrollTo - g_scroll) < 0.5f)
            g_scroll = g_scrollTo;
        if (!g_screen.IsOpen() || g_screen.Closing())
            return;
        if (g_waiting > 0)
        {
            WaitForInput(raw);
            return;
        }
        if (g_release)
        {
            g_heldActions = ~0u;
            if (!raw.keys.empty() || !raw.pads.empty())
                return;
            g_release = false;
        }
        const unsigned now = Actions(raw);
        unsigned pressed = now & ~g_heldActions;
        g_heldActions = now;
        // Up and Down repeat when held.
        if ((now & (UP | DOWN)) && !(pressed & (UP | DOWN)))
        {
            if (++g_repeat >= 18 && (g_repeat - 18) % 5 == 0)
                pressed |= now & (UP | DOWN);
        }
        else
            g_repeat = 0;

        const int n = int(g_rows.size());
        if (pressed & (UP | DOWN))
        {
            const int step = pressed & DOWN ? 1 : n - 1;
            do
                g_selected = (g_selected + step) % n;
            while (g_rows[size_t(g_selected)].kind == HEADING);
            g_sure = false;
            ui::Play(ui::Sfx::Cursor);
        }
        else if ((pressed & (LEFT | RIGHT)) && g_rows[size_t(g_selected)].kind == BINDING)
        {
            g_column = 1 - g_column;
            ui::Play(ui::Sfx::Cursor);
        }
        else if (pressed & LEAVE)
            g_screen.Close();
        else if ((pressed & CHOOSE) || ((pressed & (LEFT | RIGHT)) && g_rows[size_t(g_selected)].kind != DEFAULTS))
            Choose(raw);
        else if ((pressed & CLEAR) && g_rows[size_t(g_selected)].kind == BINDING)
        {
            const Row& r = g_rows[size_t(g_selected)];
            if (Needed(r.item))
                Note("The game needs this one");
            else
            {
                Binding(r.item, g_column == 1).clear();
                g_changed = true;
                ui::Play(ui::Sfx::Cursor);
            }
        }
        // The chosen row in view, with one more past it.
        const int view = Bottom() - TOP;
        g_scrollTo = std::min(g_scrollTo, float(std::max(0, (g_selected - 1) * LINE)));
        g_scrollTo = std::max(g_scrollTo, float((g_selected + 2) * LINE - view));
        g_scrollTo = std::clamp(g_scrollTo, 0.0f, float(std::max(0, n * LINE - view)));
    }

    void Draw(uint32_t* px, int w, int h)
    {
        Canvas c = ui::MakeCanvas(px, w, h);
        g_lines = c.rows;
        g_screen.Begin(c);
        const int slide = g_screen.Slide();
        const std::string title = "Controls";
        const int tw = ui::TextWidth(title) + 28;
        ui::Box(c, (320 - tw) / 2, 5 + slide / 2, tw, 21, 1.0f, { 70, 36, 56 }, 0.8f, true);
        ui::Text(c, (320 - ui::TextWidth(title)) / 2, 10 + slide / 2, title, { 255, 240, 246 });
        ui::Box(c, 6, 28, 308, Bottom() - 28 + 8, 0.9f, { 40, 26, 36 }, 0.7f, false);
        ui::Text(c, KEY_X, 34, "Keyboard", { 255, 190, 222 });
        ui::Text(c, PAD_X, 34, "Controller", { 255, 190, 222 });

        c.clipTop = TOP;
        c.clipBottom = Bottom();
        for (int i = 0; i < int(g_rows.size()); i++)
        {
            const Row& r = g_rows[size_t(i)];
            const int y = TOP + i * LINE - int(std::lround(g_scroll)) + slide;
            if (y + LINE < TOP || y > Bottom())
                continue;
            if (r.kind == HEADING)
            {
                ui::Text(c, LEFT_X, y + 1, r.label, { 255, 214, 90 });
                if (!r.label.empty())
                    ui::Fill(c, LEFT_X + ui::TextWidth(r.label) + 5, y + 7, 284 - ui::TextWidth(r.label) - 5, 1, { 198, 107, 132 }, 0.6f);
                continue;
            }
            const bool chosen = i == g_selected;
            if (chosen)
            {
                ui::Fill(c, LEFT_X - 4, y, 292, LINE - 1, { 231, 148, 189 }, 0.3f);
                const int bob = int(std::lround(std::sin(float(g_tick) * 0.15f)));
                ui::Text(c, LEFT_X - 2 + bob, y + 1, "\x7F", { 255, 120, 172 });
            }
            const Rgb ink = chosen ? Rgb{ 255, 255, 255 } : Rgb{ 214, 202, 208 };
            ui::Text(c, LEFT_X + 9, y + 1, r.label, ink);
            if (r.kind == SMALL_MAP || r.kind == DIALOGUE)
                ui::Text(c, KEY_X, y + 1, (r.kind == SMALL_MAP ? g_settings->smallMap : g_settings->dialogueButtons) ? "On" : "Off", ink);
            if (r.kind != BINDING)
                continue;
            for (int column = 0; column < 2; column++)
            {
                const int x = column ? PAD_X : KEY_X;
                const bool cell = chosen && column == g_column;
                if (cell)
                    ui::Fill(c, x - 4, y, COLUMN_W + 2, LINE - 1, { 255, 150, 200 }, 0.45f);
                if (cell && g_waiting > 0)
                {
                    if (g_waiting / 15 % 2 == 0)
                        ui::Text(c, x, y + 1, "Press one...", { 255, 236, 150 });
                }
                else
                    ui::Text(c, x, y + 1, Fit(Shown(r.item, column == 1), COLUMN_W - 4), ink);
            }
        }
        c.clipTop = 0;
        c.clipBottom = 1 << 30;
        // A scroll bar.
        const int view = Bottom() - TOP, all = int(g_rows.size()) * LINE;
        if (all > view)
        {
            const int thumb = std::max(12, view * view / all);
            ui::Fill(c, 305, TOP, 2, view, { 90, 50, 70 }, 0.7f);
            ui::Fill(c, 305, TOP + int(float(view - thumb) * g_scroll / float(all - view)), 2, thumb, { 247, 170, 205 });
        }

        std::string hint;
        auto name = [&](int pad, const char* key) { return g_controller ? PadInputName(pad, g_style) : std::string(key); };
        if (g_waiting > 0)
            hint = (g_column ? "Press a button on the controller" : "Press a key") + std::string("   (") + std::to_string(g_waiting / 60 + 1) + ")";
        else if (g_noteFrames > 0)
            hint = g_note;
        else
            hint = name(SOUTH, "Enter") + ": Change   " + name(WEST, "Delete") + ": Clear   " + name(EAST, "Escape") + ": Done";
        ui::Fill(c, 0, g_lines - 20, 320, 20, { 30, 16, 26 }, 0.6f);
        ui::Text(c, (320 - ui::TextWidth(hint)) / 2, g_lines - 17, hint, g_waiting > 0 || g_noteFrames > 0 ? Rgb{ 255, 236, 150 } : Rgb{ 240, 214, 228 });
        g_screen.End(c);
    }

    void DrawSettingsRow(uint32_t* px, int w, int h)
    {
        if (!game::field::SettingsOpen())
            return;
        Canvas c = ui::MakeCanvas(px, w, h);
        ui::Text(c, 72, 175, "Controls", { 255, 255, 255 }, { 40, 40, 40 });
        ui::Text(c, 152, 175, "Choose buttons", { 255, 255, 255 }, { 40, 40, 40 });
    }
}
