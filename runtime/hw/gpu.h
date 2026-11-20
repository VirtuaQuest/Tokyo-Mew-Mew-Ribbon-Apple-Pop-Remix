#pragma once
// The GPU's state as the frontend sees it, and its options.
#include <cstdint>

namespace psx::gpu
{
    struct Options
    {
        int scale = 1;          // Internal resolution: 1 (native) to 8.
        bool trueColor = false; // Draw with 8 bits per channel and no dithering.
        bool scaledDither = false; // With dithering on at a higher resolution, dither per native pixel (false) or per output pixel.
        bool bilinear = false;  // Smooth textures (only above native resolution).
    };
    extern Options g_options;
    // Applies g_options.scale (rebuilds the high resolution VRAM from the native one).
    void ApplyScale();

    struct Display
    {
        bool enabled;
        bool is24;
        bool interlaced;
        int x, y;          // Top left in native VRAM pixels.
        int width, height; // Native size shown.
        int scale;
        const uint32_t* vram; // RGBA (A: mask bit), (1024 * scale) x (512 * scale).
        const uint16_t* vram16; // Native 16 bit VRAM.
        double aspect;     // Display aspect ratio of the picture (4:3 normally).
    };
    Display GetDisplay();

    // Called at the start of each vblank, with the frame to show.
    using FrameCallback = void (*)();
    void SetFrameCallback(FrameCallback cb);

    void Reset();
    // How many primitives were drawn since the last call (for the overlay).
    uint32_t TakeDrawCount();

    // Hooks for enhancements and translation: called for every textured polygon or rectangle.
    // 2D overlay hook: lets native code draw into VRAM after the game's frame (subtitles, English text).
    using VramWriteHook = void (*)(int x, int y, int w, int h);
    void SetUploadHook(VramWriteHook hook);
    void WriteVramNative(int x, int y, int w, int h, const uint16_t* pixels);
    // For taking pictures out of the game's frames: records which primitive (counted from 1, never reset) last wrote each
    // native VRAM pixel.
    void TrackPrimitives(bool on);
    const uint32_t* PrimitiveIds();
    void ReadVramNative(int x, int y, int w, int h, uint16_t* out);
}
