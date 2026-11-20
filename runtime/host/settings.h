#pragma once
// The settings the launcher writes (settings.ini next to the game) and the game reads.
#include <filesystem>
#include <string>

namespace host
{
    enum class Aspect { Auto, Widescreen, Stretch };
    enum class Filter { Sharp, Smooth, Pixels, Crt };

    struct Settings
    {
        // Display.
        bool fullscreen = false;
        int windowScale = 3;      // Window size in multiples of 320x240.
        bool vsync = true;
        Aspect aspect = Aspect::Auto;
        Filter filter = Filter::Sharp;
        bool integerScale = false;

        // Rendering.
        int renderScale = 2;      // Internal resolution.
        bool trueColor = true;    // No dithering, 24 bit color.
        bool widescreenHack = false; // Wider 3D view (with Aspect::Widescreen).

        // Audio.
        int volume = 100;
        int interpolation = 0;    // 0 gaussian, 1 cubic, 2 linear.
        bool reverb = true;

        // Game.
        bool english = true;      // The translation.
        int fastLoading = 2;      // 1 = as the console.
        int cpuSpeed = 100;       // Percent of the console's speed for the game code.
        bool showFps = false;

        // Input: SDL scancode names for each pad button, comma separated.
        std::string keys[16];
        int deadzone = 25;        // Percent.

        void Load(const std::filesystem::path& path);
        void Save(const std::filesystem::path& path) const;
    };

    // The default key for each PlayStation button (indexed by bit of psx::input::Button).
    const char* DefaultKey(int bit);
    const char* ButtonName(int bit);
}
