#include "dialogue.h"
#include "../core/mem.h"
#include "../hw/cdrom.h"
#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>

namespace game::dialogue
{
    namespace
    {
        constexpr uint32_t WINDOW_STATE = 0x800FF504;
        constexpr uint16_t STATE_IDLE = 0, STATE_WAITING = 5;
        // The window idle this long: the conversation is over (between lines it idles 2 or 3 frames, loading).
        constexpr int END_FRAMES = 8;
        // A conversation that starts this long after the last one ended begins a new log.
        constexpr int NEW_LOG_FRAMES = 600;
        constexpr size_t MAX_ENTRIES = 400;

        // MEW_DIALOGUE_LOG: what the tracking sees, on the console.
        const bool g_debug = getenv("MEW_DIALOGUE_LOG") != nullptr;

        std::vector<Entry> g_log;
        int64_t g_now;               // Frames.
        bool g_inScene;
        int64_t g_sceneEnded = INT64_MIN / 2;
        int g_idleFrames;
        int g_waitingFrames;
        uint16_t g_lastState;
        int64_t g_lastAdvance = INT64_MIN / 2; // The window left the waiting state (the player moved on).

        std::string g_name;          // Drawn for the next line.
        int64_t g_nameAt = INT64_MIN / 2;

        // Voice clips: the one playing, and one that started before its line was drawn.
        bool g_voice;
        int64_t g_voiceStopped = INT64_MIN / 2;
        int g_voiceEntry = -1;
        bool g_pending;
        psx::cdrom::XaClip g_pendingClip;
        int64_t g_pendingAt;
        int64_t g_lineAt = INT64_MIN / 2;

        void Attach(int index, const psx::cdrom::XaClip& clip)
        {
            Entry& e = g_log[size_t(index)];
            e.voiced = true;
            e.lba = clip.lba;
            e.file = clip.file;
            e.channel = clip.channel;
            e.sectors = 0;
            e.complete = false;
            g_voiceEntry = index;
        }

        void OnClipStart(const psx::cdrom::XaClip& clip)
        {
            if (g_debug)
                fprintf(stderr, "[dialogue] %lld clip start lba %d file %d channel %d\n", (long long)g_now, clip.lba, clip.file, clip.channel);
            g_voice = true;
            g_voiceEntry = -1;
            // A clip normally starts just before its line is drawn; if the line is already there (and has no
            // voice yet), it is that line's.
            if (!g_log.empty() && g_now - g_lineAt <= 20 && !g_log.back().voiced)
            {
                Attach(int(g_log.size() - 1), clip);
                g_pending = false;
                return;
            }
            g_pending = true;
            g_pendingClip = clip;
            g_pendingAt = g_now;
        }

        void OnClipStop(int sectors)
        {
            if (g_debug)
                fprintf(stderr, "[dialogue] %lld clip stop after %d sectors (entry %d, last advance %lld)\n", (long long)g_now, sectors, g_voiceEntry, (long long)g_lastAdvance);
            g_voice = false;
            g_voiceStopped = g_now;
            if (g_voiceEntry >= 0 && size_t(g_voiceEntry) < g_log.size())
            {
                Entry& e = g_log[size_t(g_voiceEntry)];
                e.sectors = std::max(e.sectors, sectors);
                // Stopped by the game at the clip's end, or because the player moved on (then the rest of it is
                // found on the disc when it is played again).
                e.complete = g_now - g_lastAdvance > 10;
            }
            g_voiceEntry = -1;
        }
    }

    void Install()
    {
        psx::cdrom::g_onClipStart = OnClipStart;
        psx::cdrom::g_onClipStop = OnClipStop;
    }

    void OnName(const std::string& name)
    {
        g_name = name;
        g_nameAt = g_now;
    }

    void OnLine(const std::string& text)
    {
        if (!g_inScene && g_now - g_sceneEnded > NEW_LOG_FRAMES)
        {
            if (g_debug)
                fprintf(stderr, "[dialogue] %lld new conversation (last ended %lld)\n", (long long)g_now, (long long)g_sceneEnded);
            g_log.clear();
        }
        g_inScene = true;
        g_idleFrames = 0;
        Entry e;
        // The name box is drawn just before the line (none for narration).
        if (g_now - g_nameAt <= 60)
            e.name = g_name;
        g_name.clear();
        g_nameAt = INT64_MIN / 2;
        e.text = text;
        if (g_log.size() >= MAX_ENTRIES)
        {
            g_log.erase(g_log.begin());
            if (g_voiceEntry >= 0)
                g_voiceEntry--;
        }
        g_log.push_back(e);
        g_lineAt = g_now;
        if (g_pending && g_now - g_pendingAt <= 90)
            Attach(int(g_log.size() - 1), g_pendingClip);
        g_pending = false;
        if (g_debug)
            fprintf(stderr, "[dialogue] %lld line %zu%s: %s: %s\n", (long long)g_now, g_log.size() - 1, g_log.back().voiced ? " (voiced)" : "",
                g_log.back().name.c_str(), text.c_str());
    }

    void OnFrame()
    {
        g_now++;
        uint16_t state = psx::Read16(WINDOW_STATE);
        g_idleFrames = state == STATE_IDLE ? g_idleFrames + 1 : 0;
        if (g_inScene && g_idleFrames > END_FRAMES)
        {
            if (g_debug)
                fprintf(stderr, "[dialogue] %lld window idle: conversation over\n", (long long)g_now);
            g_inScene = false;
            g_sceneEnded = g_now;
        }
        if (g_inScene && state == STATE_WAITING)
            g_waitingFrames++;
        else
            g_waitingFrames = 0;
        if (g_lastState == STATE_WAITING && state != STATE_WAITING)
            g_lastAdvance = g_now;
        g_lastState = state;
    }

    void Reset()
    {
        g_log.clear();
        g_inScene = false;
        g_idleFrames = 0;
        g_waitingFrames = 0;
        g_voice = false;
        g_voiceEntry = -1;
        g_pending = false;
        g_name.clear();
    }

    const std::vector<Entry>& Log() { return g_log; }
    bool InDialogue() { return g_inScene; }
    // A frame or two at state 5 also happens while a line loads; waiting means it stays there.
    int WaitingFrames() { return g_waitingFrames >= 3 ? g_waitingFrames : 0; }
    bool VoicePlaying() { return g_voice && psx::cdrom::ClipPlaying(); }

    int FramesSinceVoice()
    {
        if (!CurrentVoiced())
            return INT_MAX / 2;
        if (VoicePlaying())
            return 0;
        return int(std::min<int64_t>(g_now - g_voiceStopped, INT_MAX / 2));
    }

    bool CurrentVoiced() { return !g_log.empty() && g_log.back().voiced; }
    size_t CurrentLength() { return g_log.empty() ? 0 : g_log.back().text.size(); }
}
