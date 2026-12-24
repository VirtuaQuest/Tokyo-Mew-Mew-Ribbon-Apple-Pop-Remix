// The game program: a window, sound and controllers around the recompiled game.
//
// Options (the launcher passes the first two):
//   --game <cue or bin>   The disc image.
//   --settings <ini>      Settings file (default: settings.ini next to this program).
//   --interpreter         Run the game's code in the interpreter only (for comparing with the recompiled code).
//   --gpu-threads <n>     Threads for drawing large primitives (1: draw on the emulation thread only).
//   --no-sprite-quads     Draw every quad as two triangles (to compare with the sprite path for screen aligned quads).
//   --headless            No window or sound; runs as fast as it can (tests).
//   --frames <n>          Quit after n frames.
//   --shot <frame>[,...]  Save a screenshot at these frames (into --out, default "shots").
//   --out <folder>        Where test screenshots go.
//   --script <file>       Lines of "<first frame> <frames> <buttons...>" pressed automatically (tests).
//   --log-bios            Log the BIOS calls.
//   --speed <percent>     Start sped up (tests).
//   --save-state-at <frame>, --load-state-at <frame>   Save or load state slot 1 at a frame (tests).
//   --user <folder>       Where memory cards, save states and screenshots go (default: "user" next to this program).
#include "settings.h"
#include "video.h"
#include "png.h"
#include "assets.h"
#include "input.h"
#include "backlog.h"
#include "map.h"
#include "options.h"
#include "ui.h"
#include "../game/field.h"
#include "stretch.h"
#include "../bios/bios.h"
#include "../bios/memcard.h"
#include "../core/exec.h"
#include "../core/gte.h"
#include "../core/mem.h"
#include "../core/sched.h"
#include "../core/state.h"
#include "../hw/cdrom.h"
#include "../hw/gpu.h"
#include "../hw/hw.h"
#include "../hw/input.h"
#include "../hw/spu.h"
#include "../game/game.h"
#include "../game/text.h"
#include "../game/images.h"
#include "../game/dialogue.h"
#include "../game/battle.h"
#include "../../common/disc.h"
#include "../../common/ini.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "../../common/lz.h"
#include "../../common/portable.h"
#ifdef _WIN32
#include <compressapi.h>
#endif
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "cabinet.lib")

namespace fs = std::filesystem;

namespace
{
    host::Settings g_settings;
    fs::path g_exeDir, g_userDir, g_settingsPath;
    SDL_Window* g_window;
    SDL_AudioStream* g_audio;
    bool g_headless;
    uint64_t g_frame;
    uint64_t g_quitAt;
    std::set<uint64_t> g_shotFrames, g_dumpVramFrames;
    fs::path g_shotDir = "shots";
    bool g_fastForward;
    int g_tracePc; // Log the CPU's position every n frames.
    fs::path g_extractDir; // Taking the icon and logo from the game (Setup).
    std::vector<SDL_Gamepad*> g_gamepads;
    bool g_hotkeysHeld[controls::HOTKEY_COUNT];
    int g_speed = 100;     // Percent of the console's speed (the speed up hotkey).
    int g_speedBeforeSkip = 100;
    // This frame's: the speed (battles go at most twice as fast), fast forward (not in battles), and whether the
    // sound is stretched to keep its pitch (battles).
    int g_runSpeed = 100;
    bool g_fastForwardNow;
    bool g_stretch;
    host::TimeStretch g_stretcher;
    std::vector<int16_t> g_stretched;
    // A screen of ours asked for: opens once the frame is done.
    enum class Open { None, Log, Map, Controls };
    Open g_open = Open::None;
    uint16_t g_swallow;    // The game's buttons that don't reach it until they are let go.
    int g_stateSlot = 1;   // 1-9.
    bool g_stateBusy;      // A save or load waits for the dispatcher.
    int g_promptCheck;     // Frames until the button pictures' style is looked at again.
    controls::Style g_promptStyle = controls::Style::Auto;
    uint64_t g_saveStateAt, g_loadStateAt; // Tests.

    struct ScriptLine
    {
        uint64_t from, frames;
        uint16_t buttons;
        host::input::Raw raw;
    };
    std::vector<ScriptLine> g_script;

    using Clock = std::chrono::steady_clock;
    Clock::time_point g_nextFrame;
    bool g_paceByVsync;
    int g_fpsFrames;
    Clock::time_point g_fpsStart;

    // Waits for the next frame's time: asleep for most of it, then exactly.
    void WaitUntil(Clock::time_point t)
    {
#ifdef _WIN32
        // Windows sleeps in whole timer ticks (1 ms at best).
        while (Clock::now() < t - std::chrono::microseconds(1500))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
#else
        // Linux wakes within tens of microseconds: sleeping nearly to the end saves the CPU (and a Deck's battery).
        std::this_thread::sleep_until(t - std::chrono::microseconds(250));
#endif
        while (Clock::now() < t)
            std::this_thread::yield();
    }

    // Vsync paces the game only if presenting really waits for a 60 Hz screen. Some compositors and virtual screens
    // return at once, or run faster than the rate they report: over a second of frames shown much faster than 60 a
    // second, the game goes back to keeping its own time (as it does anyway on screens not at 60 Hz).
    void CheckVsyncPacing()
    {
        static Clock::time_point since;
        static int shown;
        if (!g_paceByVsync)
        {
            shown = 0;
            return;
        }
        auto now = Clock::now();
        if (shown++ == 0)
            since = now;
        if (shown <= 60)
            return;
        double ms = std::chrono::duration<double, std::milli>(now - since).count() / 60;
        shown = 0;
        if (ms < 14.0)
        {
            g_paceByVsync = false;
            g_nextFrame = now;
            fprintf(stderr, "[video] the screen doesn't hold frames back to 60 a second (%.1f ms each): the game keeps its own time\n", ms);
        }
    }

    fs::path ExeDir() { return portable::ExeDir(); }

    // The disc when the settings don't name one that is there (the Steam Deck has no launcher): a relative path is
    // taken from the game's folder; failing that, the first .cue (else .bin) in the game's folder or its "disc" folder.
    fs::path FindDisc(const fs::path& given)
    {
        std::error_code ec;
        if (!given.empty())
        {
            if (fs::exists(disc::LongPath(given), ec))
                return given;
            if (given.is_relative() && fs::exists(g_exeDir / given, ec))
                return g_exeDir / given;
        }
        for (const char* ext : { ".cue", ".bin" })
            for (const fs::path& dir : { g_exeDir, g_exeDir / "disc", g_exeDir / "Disc" })
            {
                std::vector<fs::path> found;
                for (const auto& e : fs::directory_iterator(dir, ec))
                {
                    std::string x = e.path().extension().string();
                    for (char& c : x)
                        c = char(tolower(uint8_t(c)));
                    if (e.is_regular_file(ec) && x == ext)
                        found.push_back(e.path());
                }
                std::sort(found.begin(), found.end());
                if (!found.empty())
                    return found.front();
            }
        return given;
    }

    uint16_t ButtonByName(const std::string& n)
    {
        static const char* names[16] = { "SELECT", "L3", "R3", "START", "UP", "RIGHT", "DOWN", "LEFT", "L2", "R2", "L1", "R1", "TRIANGLE", "CIRCLE", "CROSS", "SQUARE" };
        std::string u = n;
        for (char& ch : u)
            ch = char(toupper(uint8_t(ch)));
        for (int i = 0; i < 16; i++)
            if (u == names[i])
                return uint16_t(1 << i);
        return 0;
    }

    void LoadScript(const fs::path& path)
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line))
        {
            std::istringstream s(line);
            ScriptLine l{};
            if (!(s >> l.from >> l.frames))
                continue;
            std::string b;
            // Buttons of the game by name; for the controls screen, keys and controller inputs: KEY:F9, PAD:west.
            while (s >> b)
                if (b.rfind("KEY:", 0) == 0)
                    l.raw.keys.push_back(b.substr(4));
                else if (b.rfind("PAD:", 0) == 0)
                    l.raw.pads.push_back(controls::PadInputFromId(b.substr(4)));
                else
                    l.buttons |= ButtonByName(b);
            g_script.push_back(l);
        }
    }

    FILE* g_wav;
    uint32_t g_wavFrames;

    void WavHeader(FILE* f, uint32_t frames)
    {
        uint32_t bytes = frames * 4, riff = 36 + bytes, fmtSize = 16, rate = 44100, byteRate = 44100 * 4;
        uint16_t pcm = 1, channels = 2, align = 4, bits = 16;
        fseek(f, 0, SEEK_SET);
        fwrite("RIFF", 1, 4, f);
        fwrite(&riff, 4, 1, f);
        fwrite("WAVEfmt ", 1, 8, f);
        fwrite(&fmtSize, 4, 1, f);
        fwrite(&pcm, 2, 1, f);
        fwrite(&channels, 2, 1, f);
        fwrite(&rate, 4, 1, f);
        fwrite(&byteRate, 4, 1, f);
        fwrite(&align, 2, 1, f);
        fwrite(&bits, 2, 1, f);
        fwrite("data", 1, 4, f);
        fwrite(&bytes, 4, 1, f);
    }

    void AudioOut(const int16_t* samples, int frames)
    {
        if (g_wav)
        {
            fwrite(samples, 4, size_t(frames), g_wav);
            g_wavFrames += uint32_t(frames);
        }
        if (!g_audio || g_fastForwardNow)
            return;
        // Into or out of stretching, the queue (as long as the other rate wanted) starts again, so the sound neither
        // lags behind nor runs dry.
        static bool stretching;
        if (g_stretch != stretching)
        {
            stretching = g_stretch;
            g_stretcher.Reset();
            SDL_ClearAudioStream(g_audio);
            std::vector<int16_t> zero(size_t(4410 * (g_stretch ? 100 : g_runSpeed) / 100) * 2, 0);
            SDL_PutAudioStreamData(g_audio, zero.data(), int(zero.size() * 2));
        }
        if (g_stretch)
        {
            g_stretched.clear();
            g_stretcher.Process(samples, frames, g_runSpeed / 100.0, g_stretched);
            if (!g_stretched.empty())
                SDL_PutAudioStreamData(g_audio, g_stretched.data(), int(g_stretched.size() * 2));
            return;
        }
        SDL_PutAudioStreamData(g_audio, samples, frames * 4);
        static const bool stats = getenv("MEW_AUDIO_STATS") != nullptr;
        if (stats)
        {
            // Sound made per second of real time (should be 44100).
            static Clock::time_point start = Clock::now();
            static uint64_t made;
            made += uint64_t(frames);
            double seconds = std::chrono::duration<double>(Clock::now() - start).count();
            static int reported;
            if (seconds >= 10.0 * (reported + 1))
            {
                reported++;
                fprintf(stderr, "[audio] %.0f samples a second made over %.0f s\n", made / seconds, seconds);
            }
        }
    }

    // Silence put in front of what comes next, so the queue starts full instead of refilling over many seconds
    // (after a state is loaded, or a long pause such as a slow disc or memory card access).
    void QueueSilence(int frames)
    {
        if (!g_audio || frames <= 0)
            return;
        std::vector<int16_t> zero(size_t(frames) * 2, 0);
        SDL_PutAudioStreamData(g_audio, zero.data(), frames * 4);
    }

    // Keeps about 100 ms of sound queued by playing very slightly faster or slower: enough that a frame which takes
    // longer than usual doesn't run the queue dry (which is heard as crackling). The rate only moves by 0.6%, which
    // would take some 17 s to refill an empty queue, crackling all the while: when it is nearly empty, a short
    // silence fills it at once instead.
    void AdjustAudioRate()
    {
        if (!g_audio)
            return;
        int queued = SDL_GetAudioStreamQueued(g_audio) / 4;
        // Stretched sound comes at the usual rate.
        const int audioSpeed = g_stretch ? 100 : g_runSpeed;
        const int target = 44100 * 100 / 1000 * audioSpeed / 100;
        // MEW_AUDIO_STATS: report when the queue runs (nearly) dry or is flushed, which is heard as stutter.
        static const bool stats = getenv("MEW_AUDIO_STATS") != nullptr;
        if (stats && g_frame % 10 == 0)
        {
            static Clock::time_point last = Clock::now();
            auto now = Clock::now();
            fprintf(stderr, "[audio] frame %llu: %d queued, %.1f ms for 10 frames, vsync pacing %d\n", (unsigned long long)g_frame, queued,
                std::chrono::duration<double, std::milli>(now - last).count(), int(g_paceByVsync));
            last = now;
        }
        if (stats && queued < 44100 / 100)
            fprintf(stderr, "[audio] frame %llu: only %d samples queued\n", (unsigned long long)g_frame, queued);
        if (queued > target * 4)
        {
            if (stats)
                fprintf(stderr, "[audio] frame %llu: %d samples queued, flushed\n", (unsigned long long)g_frame, queued);
            SDL_ClearAudioStream(g_audio);
            return;
        }
        if (queued < target / 4 && !g_fastForwardNow)
        {
            if (stats)
                fprintf(stderr, "[audio] frame %llu: %d samples queued, filled with silence\n", (unsigned long long)g_frame, queued);
            QueueSilence(target - queued);
            queued = target;
        }
        float error = float(queued - target) / target;
        float ratio = 1.0f + std::clamp(error * 0.01f, -0.006f, 0.006f);
        SDL_SetAudioStreamFrequencyRatio(g_audio, ratio * float(audioSpeed) / 100.0f);
    }

    // ---- Save states ----
    // user/states/slotN.state: the whole console, compressed (Windows' XPRESS). Only good for the build that made
    // it: a state from an older build is refused with a message, and the game carries on.

    fs::path StatePath(int slot) { return g_userDir / "states" / ("slot" + std::to_string(slot) + ".state"); }

    void Message(const std::string& text)
    {
        fprintf(stderr, "[main] %s\n", text.c_str());
        host::video::SetOverlayText(text.c_str());
    }

    void SaveStateNow()
    {
        g_stateBusy = false;
        std::vector<uint8_t> raw;
        psx::state::SaveAll(raw);
        // "MEWL": the same on Windows and Linux, so states go between the PC and a Steam Deck.
        std::vector<uint8_t> packed = lz::Compress(raw.data(), raw.size());
        bool ok = true;
        std::error_code ec;
        fs::create_directories(StatePath(g_stateSlot).parent_path(), ec);
        fs::path temp = StatePath(g_stateSlot);
        temp += ".tmp";
        if (ok)
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            uint64_t rawSize = raw.size();
            out.write("MEWL", 4);
            out.write(reinterpret_cast<const char*>(&rawSize), 8);
            out.write(reinterpret_cast<const char*>(packed.data()), std::streamsize(packed.size()));
            ok = bool(out);
        }
        if (ok)
        {
            fs::rename(temp, StatePath(g_stateSlot), ec);
            ok = !ec;
        }
        Message(ok ? "Saved state " + std::to_string(g_stateSlot) : "Couldn't save state " + std::to_string(g_stateSlot));
    }

    void LoadStateNow()
    {
        g_stateBusy = false;
        std::ifstream in(StatePath(g_stateSlot), std::ios::binary);
        if (!in)
        {
            Message("State " + std::to_string(g_stateSlot) + " is empty");
            return;
        }
        std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        uint64_t rawSize = 0;
        // "MEWL" (portable), or "MEWZ" from earlier Windows builds (Windows' own XPRESS compression).
        const bool portableFormat = file.size() > 12 && memcmp(file.data(), "MEWL", 4) == 0;
        bool ok = file.size() > 12 && (portableFormat || memcmp(file.data(), "MEWZ", 4) == 0);
        std::vector<uint8_t> raw;
        if (ok)
        {
            memcpy(&rawSize, file.data() + 4, 8);
            ok = rawSize > 0 && rawSize < (256ull << 20);
        }
        if (ok)
        {
            raw.resize(size_t(rawSize));
            if (portableFormat)
                ok = lz::Decompress(file.data() + 12, file.size() - 12, raw.data(), raw.size());
            else
            {
#ifdef _WIN32
                DECOMPRESSOR_HANDLE decompressor = nullptr;
                SIZE_T size = 0;
                ok = CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &decompressor) &&
                    Decompress(decompressor, file.data() + 12, file.size() - 12, raw.data(), raw.size(), &size) && size == rawSize;
                if (decompressor)
                    CloseDecompressor(decompressor);
#else
                ok = false; // Made by an earlier Windows build: only Windows can unpack it.
#endif
            }
        }
        if (ok)
            ok = psx::state::LoadAll(raw);
        if (ok)
        {
            // What the conversation tracking saw belongs to the moment left behind.
            if (host::backlog::Skipping())
                g_speed = g_speedBeforeSkip;
            host::backlog::Reset();
            game::dialogue::Reset();
            game::battle::Reset();
            game::field::Reset();
        }
        if (ok && g_audio)
        {
            // The sound queued before is from the old moment: drop it, and start again with the usual cushion.
            SDL_ClearAudioStream(g_audio);
            QueueSilence(44100 * 100 / 1000 * g_runSpeed / 100);
        }
        Message(ok ? "Loaded state " + std::to_string(g_stateSlot) : "State " + std::to_string(g_stateSlot) + " is from another version of the game program");
    }

    // ---- Controls ----

    void Hotkey(int h)
    {
        switch (h)
        {
        case controls::SAVE_STATE:
            if (!g_stateBusy)
            {
                g_stateBusy = true;
                psx::ExecAtSafePoint(SaveStateNow);
            }
            break;
        case controls::LOAD_STATE:
            if (!g_stateBusy)
            {
                g_stateBusy = true;
                psx::ExecAtSafePoint(LoadStateNow);
            }
            break;
        case controls::NEXT_SLOT:
        case controls::PREVIOUS_SLOT:
        {
            g_stateSlot = (g_stateSlot + (h == controls::NEXT_SLOT ? 1 : 7)) % 9 + 1;
            std::error_code ec;
            bool used = fs::exists(StatePath(g_stateSlot), ec);
            Message("State slot " + std::to_string(g_stateSlot) + (used ? "" : " (empty)"));
            break;
        }
        case controls::SPEED_TOGGLE:
            g_speed = g_speed == 100 ? g_settings.speedUp : 100;
            Message(g_speed == 100 ? "Normal speed" : "Speed " + std::to_string(g_speed / 100) + (g_speed % 100 ? "." + std::to_string(g_speed % 100 / 10) : "") + "x");
            break;
        default:
            break;
        }
    }

    void UpdatePrompts(bool now = false)
    {
        controls::Style style = host::input::ActiveStyle(g_gamepads);
        // With no controller connected, text names the keys.
        const bool keyboard = g_gamepads.empty() && !g_headless;
        static bool s_keyboard;
        if (style == g_promptStyle && keyboard == s_keyboard && !now)
            return;
        g_promptStyle = style;
        s_keyboard = keyboard;
        std::string names[16];
        for (int b = 0; b < 16; b++)
            names[b] = host::input::ButtonName(b, style, keyboard);
        game::text::SetButtonNames(names);
        host::backlog::SetButtonNames(names);
        auto key = [&](int h) { return host::input::HotkeyLabel(h, style, keyboard); };
        host::backlog::SetKeyNames(key(controls::LOG), key(controls::SKIP), key(controls::AUTO));
        host::map::SetButtonNames(names, key(controls::MAP));
        using psx::input::Button;
        auto bit = [](uint16_t b) { int n = 0; while (!(b & 1)) { b >>= 1; n++; } return n; };
        game::images::Prompts p;
        p.style = style;
        auto pick = [&](int& out, uint16_t button) {
            int in = host::input::PadInputFor(bit(button));
            if (in >= 0)
                out = in;
        };
        pick(p.circle, psx::input::CIRCLE);
        pick(p.cross, psx::input::CROSS);
        pick(p.triangle, psx::input::TRIANGLE);
        pick(p.l1, psx::input::L1);
        pick(p.r1, psx::input::R1);
        game::images::SetPrompts(p);
    }

    bool Focused() { return !g_headless && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS) != 0; }

    // The player's controls and a test script's. In a script the game's buttons are the hotkeys they are by default.
    host::input::Frame ReadControls()
    {
        using namespace psx::input;
        host::input::Frame f;
        if (!g_headless)
            f = host::input::Read(g_gamepads, Focused());
        for (const ScriptLine& l : g_script)
        {
            if (g_frame < l.from || g_frame >= l.from + l.frames)
                continue;
            f.buttons[0] |= l.buttons;
            for (int h = controls::LOG; h < controls::HOTKEY_COUNT; h++)
                if (const uint16_t bit = uint16_t(1 << controls::HotkeyFollows(h)); l.buttons & bit)
                {
                    f.hotkeys[h] = true;
                    f.taken[h] |= bit;
                }
        }
        return f;
    }

    // The map, and the controls screen: their buttons while the player walks around, and their places in the game's
    // menus (its Map item, a row in its Settings).
    void OurScreens(uint16_t& buttons, const host::input::Frame& f)
    {
        using namespace psx::input;
        static uint16_t before;
        static bool mapHeld, controlsHeld;
        g_swallow &= buttons;
        buttons &= uint16_t(~g_swallow);
        const uint16_t pressed = buttons & ~before;
        before = buttons;
        const bool mapKey = f.hotkeys[controls::MAP] && g_settings.map, controlsKey = f.hotkeys[controls::OPTIONS];
        if (game::field::Walking())
        {
            if (mapKey && !mapHeld)
                g_open = Open::Map;
            else if (controlsKey && !controlsHeld)
                g_open = Open::Controls;
            if (mapKey)
                buttons &= uint16_t(~f.taken[controls::MAP]);
            if (controlsKey)
                buttons &= uint16_t(~f.taken[controls::OPTIONS]);
        }
        else if (game::field::MapChosen() && (pressed & CIRCLE))
            g_open = Open::Map;
        else if (game::field::ControlsChosen())
        {
            buttons &= uint16_t(~(LEFT | RIGHT)); // There is nothing to set in this row.
            if (pressed & CIRCLE)
                g_open = Open::Controls;
        }
        mapHeld = mapKey;
        controlsHeld = controlsKey;
        if (g_open == Open::Map || g_open == Open::Controls)
        {
            g_swallow = 0xFFFF; // What opens and closes the screen isn't for the game.
            buttons = 0;
        }
    }

    void ReadInput()
    {
        using namespace psx::input;
        const host::input::Frame f = ReadControls();
        uint16_t buttons[2] = { f.buttons[0], f.buttons[1] };
        if (!g_headless)
        {
            for (int h = 0; h < controls::HOTKEY_COUNT; h++)
            {
                if (h == controls::LOAD_STATE && g_settings.holdToLoad)
                {
                    // Held for a moment first (HoldToLoad): a grip squeezed by accident doesn't throw the play away.
                    static Clock::time_point pressedAt;
                    static bool loaded;
                    if (f.hotkeys[h] && !g_hotkeysHeld[h])
                    {
                        pressedAt = Clock::now();
                        loaded = false;
                        Message("Keep holding to load state " + std::to_string(g_stateSlot));
                    }
                    else if (f.hotkeys[h] && !loaded && Clock::now() - pressedAt >= std::chrono::milliseconds(700))
                    {
                        loaded = true;
                        Hotkey(h);
                    }
                }
                else if (f.hotkeys[h] && !g_hotkeysHeld[h])
                    Hotkey(h);
                g_hotkeysHeld[h] = f.hotkeys[h];
            }
            g_fastForward = f.hotkeys[controls::FAST_FORWARD];
        }
        if (--g_promptCheck <= 0)
        {
            g_promptCheck = 30;
            UpdatePrompts();
        }
        OurScreens(buttons[0], f);
        // In conversations: the log, auto and skip.
        host::backlog::Events ev;
        if (g_settings.dialogueButtons)
        {
            host::backlog::Keys keys{ f.hotkeys[controls::LOG], f.hotkeys[controls::SKIP], f.hotkeys[controls::AUTO] };
            keys.taken = uint16_t(f.taken[controls::LOG] | f.taken[controls::SKIP] | f.taken[controls::AUTO]);
            ev = host::backlog::Filter(buttons[0], keys);
        }
        if (ev.autoChanged)
            Message(host::backlog::AutoOn() ? "Auto: on" : "Auto: off");
        if (ev.skipChanged)
        {
            if (host::backlog::Skipping())
            {
                g_speedBeforeSkip = g_speed;
                g_speed = 500;
                Message("Skip: on");
            }
            else
            {
                g_speed = g_speedBeforeSkip;
                Message("Skip: off");
            }
        }
        if (ev.openLog)
            g_open = Open::Log;
        g_pads[0].buttons = buttons[0];
        g_pads[1].buttons = buttons[1];
        g_pads[1].connected = g_gamepads.size() > 1;

        // Vibration, passed on to the controller (refreshed each frame so it stops when the game stops it).
        for (size_t i = 0; i < g_gamepads.size() && i < 2; i++)
        {
            const Pad& p = g_pads[i];
            uint16_t low = uint16_t(p.motorLarge * 257), high = p.motorSmall ? 0xC000 : 0;
            SDL_RumbleGamepad(g_gamepads[i], low, high, (low || high) ? 100 : 0);
        }
    }

    void SaveShot(const fs::path& path)
    {
        std::vector<uint8_t> rgba;
        int w, h;
        host::video::Capture(rgba, w, h);
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        host::WritePng(path, rgba.data(), w, h);
    }

    // No mouse pointer over the picture in fullscreen (on a Steam Deck a touch of the trackpad would show one).
    void ShowCursorIfWindowed()
    {
        if (g_settings.fullscreen)
            SDL_HideCursor();
        else
            SDL_ShowCursor();
    }

    void ToggleFullscreen()
    {
        g_settings.fullscreen = !g_settings.fullscreen;
        SDL_SetWindowFullscreen(g_window, g_settings.fullscreen);
        ShowCursorIfWindowed();
    }

    void PumpEvents()
    {
        SDL_Event e;
        while (SDL_PollEvent(&e))
        {
            switch (e.type)
            {
            case SDL_EVENT_QUIT:
                psx::ExecRequestStop();
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                host::video::Resize();
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                if (SDL_Gamepad* gp = SDL_OpenGamepad(e.gdevice.which))
                    g_gamepads.push_back(gp);
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                for (size_t i = 0; i < g_gamepads.size(); i++)
                    if (SDL_GetGamepadID(g_gamepads[i]) == e.gdevice.which)
                    {
                        SDL_CloseGamepad(g_gamepads[i]);
                        g_gamepads.erase(g_gamepads.begin() + i);
                        break;
                    }
                break;
            case SDL_EVENT_KEY_DOWN:
                if (e.key.repeat)
                    break;
                if (e.key.scancode == SDL_SCANCODE_F11 || (e.key.scancode == SDL_SCANCODE_RETURN && (e.key.mod & SDL_KMOD_ALT)))
                    ToggleFullscreen();
                else if (e.key.scancode == SDL_SCANCODE_F12)
                {
                    auto now = std::chrono::system_clock::now().time_since_epoch();
                    SaveShot(g_userDir / "screenshots" / ("shot_" + std::to_string(std::chrono::duration_cast<std::chrono::seconds>(now).count()) + ".png"));
                }
                break;
            default:
                break;
            }
        }
    }

    // Called by the GPU at the start of each vblank: show the frame, read the controls, keep time.
    // Headless runs: how long each frame took to emulate, to find frames too slow for real time.
    Clock::time_point g_lastFrameAt;
    double g_slowestFrameMs;
    uint64_t g_slowFrames; // Slower than a frame at 59.8 Hz.

    // The controls screen changed something: it counts at once, and is kept.
    void ApplyControls()
    {
        host::input::Init(g_settings);
        UpdatePrompts(true);
        if (!g_settings.SaveControls(g_settingsPath))
            Message("Couldn't save the settings");
    }

    // One of our screens (the dialogue log, the map, the controls): the game waits (this runs inside its frame)
    // while the screen has its own frames, sound and pace. Its frames count as frames, so test scripts and
    // screenshots go on through it.
    void RunScreen()
    {
        const Open which = g_open;
        g_open = Open::None;
        if (which == Open::Log)
            host::backlog::Open(host::input::ActiveStyle(g_gamepads), g_settings.swapConfirm);
        else if (which == Open::Controls)
            host::options::Open(g_settings);
        else if (!host::map::Open(g_settings.swapConfirm))
        {
            Message("There is no map of this place");
            return;
        }
        auto isOpen = [&] { return which == Open::Log ? host::backlog::IsOpen() : which == Open::Map ? host::map::IsOpen() : host::options::IsOpen(); };
        int16_t sound[738 * 2];
        while (isOpen() && !psx::ExecStopRequested())
        {
            g_frame++;
            if (!g_headless)
                PumpEvents();
            const host::input::Frame f = ReadControls();
            if (which == Open::Log)
                host::backlog::Update(f.buttons[0], f.hotkeys[controls::LOG]);
            else if (which == Open::Map)
                host::map::Update(f.buttons[0], f.hotkeys[controls::MAP]);
            else
            {
                host::input::Raw raw;
                if (!g_headless)
                    raw = host::input::ReadRaw(g_gamepads, Focused());
                for (const ScriptLine& l : g_script)
                    if (g_frame >= l.from && g_frame < l.from + l.frames)
                    {
                        raw.keys.insert(raw.keys.end(), l.raw.keys.begin(), l.raw.keys.end());
                        raw.pads.insert(raw.pads.end(), l.raw.pads.begin(), l.raw.pads.end());
                    }
                host::options::Update(raw, host::input::ActiveStyle(g_gamepads), g_headless || !g_gamepads.empty());
                if (host::options::TakeChanged())
                    ApplyControls();
            }
            // About 44100 / 59.8 samples a frame.
            int frames = (g_frame % 5) == 0 ? 738 : 737;
            host::ui::Mix(sound, frames);
            AudioOut(sound, frames);
            if (g_shotFrames.count(g_frame))
                SaveShot(g_shotDir / ("frame_" + std::to_string(g_frame) + ".png"));
            if (g_quitAt && g_frame >= g_quitAt)
                psx::ExecRequestStop();
            if (g_headless)
                continue;
            host::video::Present();
            CheckVsyncPacing();
            AdjustAudioRate();
            g_nextFrame += std::chrono::nanoseconds(16715000);
            auto now = Clock::now();
            if (g_nextFrame < now - std::chrono::milliseconds(100))
                g_nextFrame = now;
            if (!g_paceByVsync)
                WaitUntil(g_nextFrame);
        }
        // The buttons held to close it shouldn't reach the game as a press, nor work as a hotkey.
        g_swallow = 0xFFFF;
        std::fill(std::begin(g_hotkeysHeld), std::end(g_hotkeysHeld), true);
    }

    // Over the game's picture before it is shown.
    void DrawOver(uint32_t* pixels, int w, int h)
    {
        if (host::map::IsOpen())
            host::map::Draw(pixels, w, h);
        else if (host::options::IsOpen())
            host::options::Draw(pixels, w, h);
        else
        {
            if (!host::backlog::IsOpen())
            {
                host::options::DrawSettingsRow(pixels, w, h);
                if (g_settings.map && g_settings.smallMap)
                    host::map::DrawSmall(pixels, w, h);
            }
            host::backlog::Draw(pixels, w, h);
        }
    }

    void OnFrame()
    {
        g_frame++;
        if (g_headless)
        {
            // MEW_SLOW_LOG: list the slow frames, with where the GPU's time went.
            static const bool log = (psx::gpu::g_options.profile = getenv("MEW_SLOW_LOG") != nullptr);
            double prof[5];
            psx::gpu::TakeProfile(prof);
            uint32_t draws = log ? psx::gpu::TakeDrawCount() : 0; // (--trace-pc counts draws itself otherwise)
            auto t = Clock::now();
            if (g_frame > 1)
            {
                double ms = std::chrono::duration<double, std::milli>(t - g_lastFrameAt).count();
                g_slowestFrameMs = std::max(g_slowestFrameMs, ms);
                if (ms > 16.7)
                {
                    g_slowFrames++;
                    if (log)
                        fprintf(stderr, "[slow] frame %llu %.1f ms, %u draws; gpu ms: poly %.1f sprite-quad %.1f rect %.1f copy/fill %.1f upload %.1f\n",
                            (unsigned long long)g_frame, ms, draws, prof[0], prof[1], prof[2], prof[3], prof[4]);
                }
            }
            g_lastFrameAt = t;
        }
        if (!g_extractDir.empty())
        {
            host::assets::OnFrame(g_frame, g_extractDir);
            psx::input::g_pads[0].buttons = host::assets::ScriptedButtons(g_frame);
            if (g_frame >= host::assets::LAST_FRAME)
                psx::ExecRequestStop();
            return;
        }
        if (g_tracePc && g_frame % g_tracePc == 0)
            fprintf(stderr, "[frame %llu] pc %08X ra %08X sp %08X sr %08X istat %03X imask %03X draws %u\n", (unsigned long long)g_frame, psx::g_cpu.pc,
                psx::g_cpu.r[psx::RA], psx::g_cpu.r[psx::SP], psx::g_cpu.cop0[psx::COP0_SR], psx::g_iStat, psx::g_iMask, psx::gpu::TakeDrawCount());
        game::OnFrame(g_frame);
        if (g_dumpVramFrames.count(g_frame))
        {
            // Debugging: the native VRAM as raw 16 bit words.
            std::vector<uint16_t> vram(1024 * 512);
            psx::gpu::ReadVramNative(0, 0, 1024, 512, vram.data());
            std::error_code ec;
            fs::create_directories(g_shotDir, ec);
            std::ofstream f(g_shotDir / ("vram_" + std::to_string(g_frame) + ".bin"), std::ios::binary);
            f.write(reinterpret_cast<const char*>(vram.data()), std::streamsize(vram.size() * 2));
            std::ofstream r(g_shotDir / ("ram_" + std::to_string(g_frame) + ".bin"), std::ios::binary);
            r.write(reinterpret_cast<const char*>(psx::g_ram), psx::RAM_SIZE);
        }
        if (g_shotFrames.count(g_frame))
            SaveShot(g_shotDir / ("frame_" + std::to_string(g_frame) + ".png"));
        if (g_quitAt && g_frame >= g_quitAt)
            psx::ExecRequestStop();

        if (g_frame == g_saveStateAt)
            Hotkey(controls::SAVE_STATE);
        if (g_frame == g_loadStateAt)
            Hotkey(controls::LOAD_STATE);
        if (g_headless)
        {
            ReadInput();
            if (g_open != Open::None)
                RunScreen();
            return;
        }
        PumpEvents();
        ReadInput();
        if (g_open != Open::None)
            RunScreen();
        // Battles go at most twice as fast (fast forward too), with the sound stretched rather than raised.
        const bool battle = game::battle::InBattle();
        g_runSpeed = battle ? (g_fastForward ? 200 : std::min(g_speed, 200)) : g_speed;
        g_fastForwardNow = g_fastForward && !battle;
        g_stretch = battle && g_runSpeed > 100;
        // Speed up: k frames for each one shown, so a display at 60 Hz still paces it.
        int every = g_runSpeed > 100 ? (g_runSpeed + 99) / 100 : 1;
        bool show = g_fastForwardNow ? (g_frame % 4) == 0 : (g_frame % every) == 0;
        if (show)
        {
            host::video::Present();
            CheckVsyncPacing();
        }
        AdjustAudioRate();

        // Pace to the console's frame rate (times the speed up) unless vsync at about 60 Hz already does it.
        const auto frameTime = std::chrono::nanoseconds(16715000LL * 100 / g_runSpeed); // 59.826 Hz at 100%
        auto now = Clock::now();
        if (g_fastForwardNow)
            g_nextFrame = now;
        else if (!g_paceByVsync || (g_runSpeed % 100) != 0)
        {
            g_nextFrame += frameTime;
            if (g_nextFrame < now - std::chrono::milliseconds(100))
                g_nextFrame = now;
            WaitUntil(g_nextFrame);
        }

        if (g_settings.showFps)
        {
            g_fpsFrames++;
            double seconds = std::chrono::duration<double>(Clock::now() - g_fpsStart).count();
            if (seconds >= 1.0)
            {
                char title[128];
                snprintf(title, sizeof(title), "Tokyo Mew Mew - %.1f fps", g_fpsFrames / seconds);
                SDL_SetWindowTitle(g_window, title);
                g_fpsFrames = 0;
                g_fpsStart = Clock::now();
            }
        }
    }

    bool PacedByVsync()
    {
        if (!g_settings.vsync)
            return false;
        SDL_DisplayID display = SDL_GetDisplayForWindow(g_window);
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display);
        return mode && mode->refresh_rate >= 59.0f && mode->refresh_rate <= 61.0f;
    }

    void ApplySettings()
    {
        psx::gpu::g_options.scale = g_settings.renderScale;
        psx::gpu::g_options.trueColor = g_settings.trueColor;
        psx::gte::g_widescreenScale = (g_settings.widescreenHack && g_settings.aspect == host::Aspect::Widescreen) ? 0.75f : 1.0f;
        psx::spu::g_options.volume = g_settings.volume / 100.0f;
        psx::spu::g_options.interpolation = psx::spu::Interpolation(g_settings.interpolation);
        psx::spu::g_options.reverb = g_settings.reverb;
        psx::cdrom::g_options.fastLoading = g_settings.fastLoading;
        psx::g_cyclesPerInstrNum = (2 << psx::CYCLE_SHIFT) * 100 / g_settings.cpuSpeed;
        game::g_english = g_settings.english;
    }

    int Fail(const std::string& message)
    {
        fprintf(stderr, "%s\n", message.c_str());
        if (!g_headless)
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tokyo Mew Mew", message.c_str(), nullptr);
        return 1;
    }
}

int main(int argc, char** argv)
{
    g_exeDir = ExeDir();
    fs::path gamePath, settingsPath = g_exeDir / "settings.ini";
    for (int i = 1; i < argc; i++)
    {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--game")
            gamePath = fs::u8path(next());
        else if (a == "--settings")
            settingsPath = fs::u8path(next());
        else if (a == "--gpu-threads")
            psx::gpu::g_options.threads = std::clamp(atoi(next().c_str()), 1, 16);
        else if (a == "--no-sprite-quads")
            psx::gpu::g_options.spriteQuads = false;
        else if (a == "--interpreter")
            psx::g_interpretOnly = true;
        else if (a == "--headless")
            g_headless = true;
        else if (a == "--frames")
            g_quitAt = std::stoull(next());
        else if (a == "--shot")
        {
            std::stringstream s(next());
            std::string n;
            while (std::getline(s, n, ','))
                g_shotFrames.insert(std::stoull(n));
        }
        else if (a == "--dump-vram")
        {
            std::stringstream s(next());
            std::string n;
            while (std::getline(s, n, ','))
                g_dumpVramFrames.insert(std::stoull(n));
        }
        else if (a == "--out")
            g_shotDir = fs::u8path(next());
        else if (a == "--script")
            LoadScript(fs::u8path(next()));
        else if (a == "--break")
        {
            std::stringstream s(next());
            std::string n;
            while (std::getline(s, n, ','))
                psx::g_breakpoints.push_back(uint32_t(std::stoul(n, nullptr, 16)));
        }
        else if (a == "--wav")
        {
            g_wav = portable::Open(fs::u8path(next()), "wb");
            if (g_wav)
                WavHeader(g_wav, 0);
        }
        else if (a == "--log-sio")
            psx::hw::g_sioLog = true;
        else if (a == "--log-dma")
            psx::hw::g_dmaLog = true;
        else if (a == "--log-cd")
            psx::cdrom::g_log = true;
        else if (a == "--extract-assets")
        {
            g_extractDir = fs::u8path(next());
            g_headless = true;
        }
        else if (a == "--watch")
        {
            std::string range = next();
            size_t dash = range.find('-');
            psx::g_watchLo = uint32_t(std::stoul(range.substr(0, dash), nullptr, 16));
            psx::g_watchHi = uint32_t(std::stoul(range.substr(dash + 1), nullptr, 16));
        }
        else if (a == "--dump-text")
            game::text::SetDumpFolder(fs::u8path(next()));
        else if (a == "--trace-pc")
            g_tracePc = std::stoi(next());
        else if (a == "--log-bios")
            psx::bios::g_logCalls = true;
        else if (a == "--speed")
            g_speed = std::clamp(atoi(next().c_str()), 100, 800);
        else if (a == "--save-state-at")
            g_saveStateAt = std::stoull(next());
        else if (a == "--load-state-at")
            g_loadStateAt = std::stoull(next());
        else if (a == "--user")
            g_userDir = fs::u8path(next());
    }

    g_settings.Load(settingsPath);
    g_settingsPath = settingsPath;
    if (!g_extractDir.empty())
    {
        // Fixed settings, so the frames are the same on every PC.
        g_settings = host::Settings{};
        g_settings.renderScale = 1;
        g_settings.trueColor = false;
        g_settings.fastLoading = 1;
        g_settings.cpuSpeed = 100;
        g_settings.english = false;
        g_settings.volume = 0;
    }
    else if (const char* mode = getenv("RECOMPLAUNCHER_MODE"); mode && std::string(mode) == "bigpicture")
        g_settings.fullscreen = true;  // started from RecompLauncher's Big Picture mode (F11 still toggles it)
    if (g_userDir.empty())
        g_userDir = g_exeDir / "user";
    std::error_code ec;
    fs::create_directories(g_userDir, ec);
    if (gamePath.empty())
    {
        ini::File f;
        if (f.Load(settingsPath))
            gamePath = fs::u8path(f.Get("Game", "Disc"));
    }

    // The window takes the program's icon (the one Setup made from the game) from its resources.
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON, "1");
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON_SMALL, "1");
    // Controllers keep working while another window is in front only if the player asked for that.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, g_settings.backgroundInput ? "1" : "0");
    if (!SDL_Init(g_headless ? 0 : (SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)))
        return Fail(std::string("SDL: ") + SDL_GetError());

    gamePath = FindDisc(gamePath);
    disc::Image image;
    if (gamePath.empty() || !image.Open(gamePath))
        return Fail("Can't open the game's disc image" + (gamePath.empty()
            ? std::string(": none was found. Put the disc's .cue and .bin files in the game's folder (or a folder named disc in it), "
                          "or name it as Disc= in settings.ini.")
            : ": " + image.error()));

    if (!g_headless)
    {
        int w = 320 * g_settings.windowScale * (g_settings.aspect == host::Aspect::Widescreen ? 4 : 1) / (g_settings.aspect == host::Aspect::Widescreen ? 3 : 1);
        int h = 240 * g_settings.windowScale;
        // MEW_HIDDEN_WINDOW: the full game loop (pacing, presenting, sound) without showing the window (tests).
        bool hidden = getenv("MEW_HIDDEN_WINDOW") != nullptr;
        g_window = SDL_CreateWindow("Tokyo Mew Mew", w, h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
            (hidden ? SDL_WINDOW_HIDDEN : (g_settings.fullscreen ? SDL_WINDOW_FULLSCREEN : 0)));
        if (!g_window)
            return Fail(std::string("Can't open a window: ") + SDL_GetError());
#ifndef _WIN32
        // The window's icon (on Windows it comes from the program's resources): the one Setup took from the game.
        if (SDL_Surface* icon = SDL_LoadPNG((g_exeDir / "assets" / "icon.png").string().c_str()))
        {
            SDL_SetWindowIcon(g_window, icon);
            SDL_DestroySurface(icon);
        }
#endif
        if (!host::video::Init(g_window, g_settings))
            return Fail(std::string("The picture can't be shown: ") + SDL_GetError());
        ShowCursorIfWindowed();
        SDL_AudioSpec spec{ SDL_AUDIO_S16, 2, 44100 };
        g_audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (g_audio)
            SDL_ResumeAudioStreamDevice(g_audio);
        int count = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&count);
        for (int i = 0; i < count; i++)
            if (SDL_Gamepad* gp = SDL_OpenGamepad(ids[i]))
                g_gamepads.push_back(gp);
        SDL_free(ids);
        g_paceByVsync = PacedByVsync();
    }

    host::input::Init(g_settings);

    // The console.
    ApplySettings();
    psx::SchedInit();
    psx::g_cpu = {};
    psx::ExecInit();
    psx::hw::Reset();
    psx::gpu::ApplyScale();
    psx::bios::Install();
    psx::hw::CdInsert(&image);
    psx::gpu::SetFrameCallback(OnFrame);
    if (!g_extractDir.empty())
        psx::gpu::TrackPrimitives(true);
    psx::spu::SetOutput(AudioOut);
    host::video::SetDrawHook(DrawOver);
    psx::memcard::g_cards[0].Load(g_userDir / "memcards" / "card1.mcd");
    psx::memcard::g_cards[1].Load(g_userDir / "memcards" / "card2.mcd");
    std::string error;
    if (!psx::bios::Boot(image, error))
        return Fail(error);
    game::Install(image, g_exeDir / "translation");
    if (g_extractDir.empty())
        game::field::SetMapInMenu(g_settings.map);

    g_nextFrame = Clock::now();
    g_fpsStart = g_nextFrame;
    auto started = Clock::now();
    try
    {
        psx::ExecRun();
    }
    catch (const std::exception& e)
    {
        fprintf(stderr, "[main] stopped: %s at pc %08X\n", e.what(), psx::g_cpu.pc);
    }
    double seconds = std::chrono::duration<double>(Clock::now() - started).count();
    fprintf(stderr, "[main] %llu frames in %.1f s (%.1f fps), %llu blocks, %llu interpreter entries\n", (unsigned long long)g_frame, seconds,
        g_frame / std::max(seconds, 0.001), (unsigned long long)psx::g_statBlocks, (unsigned long long)psx::g_statInterpreted);
    if (g_headless)
        fprintf(stderr, "[main] slowest frame %.1f ms, %llu frames slower than real time\n", g_slowestFrameMs,
            (unsigned long long)g_slowFrames);

    if (g_wav)
    {
        WavHeader(g_wav, g_wavFrames);
        fclose(g_wav);
    }
    psx::bios::FlushCards();
    psx::WriteMissLog((g_userDir / "recomp_misses.txt").string().c_str());
    if (g_window)
    {
        host::video::Shutdown();
        SDL_DestroyWindow(g_window);
    }
    if (g_audio)
        SDL_DestroyAudioStream(g_audio);
    SDL_Quit();
    return 0;
}
