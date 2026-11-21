#pragma once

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
}
