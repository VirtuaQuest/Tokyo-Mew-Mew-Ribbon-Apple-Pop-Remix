#pragma once
#include <cstdint>
#include <vector>

namespace psx::cdrom
{
    struct Options
    {
        // Divides seek and data read times (1 = as the console). Never applies while XA audio streams.
        int fastLoading = 1;
    };
    extern Options g_options;
    extern bool g_log;
    // True while the drive is reading sectors (data or audio).
    bool IsReading();

    // Voice clips: XA audio played through the channel filter, from a read the game starts (the dialogue log and
    // auto mode follow them).
    struct XaClip
    {
        int lba;
        uint8_t file, channel;
    };
    extern void (*g_onClipStart)(const XaClip& clip);
    // The drive stopped (pause, stop or another read): how many of the clip's sectors were played.
    extern void (*g_onClipStop)(int sectorsPlayed);
    bool ClipPlaying();
    // A clip straight from the disc at 44.1 kHz stereo: 'sectors' of its sectors, then with untilSilence on until
    // three silent ones (where the next clip on the channel starts); silent sectors at the end are left out.
    bool DecodeClip(const XaClip& clip, int sectors, bool untilSilence, int maxSectors, std::vector<int16_t>& out);
}
