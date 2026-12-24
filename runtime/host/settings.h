#pragma once
// The settings the launcher writes (settings.ini next to the game) and the game reads.
#include "../../common/controls.h"
#include <filesystem>
#include <string>

namespace ini { class File; }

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
        bool map = true;          // The map: its screen, and Map in the game's menu everywhere.
        bool smallMap = true;     // The small map in the corner while walking.
        int speedUp = 300;        // Percent: how fast the speed up hotkey runs the game (battles).

        // Input: for each pad button (bit of psx::input::Button), keyboard keys (SDL's names) and controller inputs
        // (controls::PadInputId), comma separated. Hotkeys likewise.
        std::string keys[16];
        std::string pad[16];
        std::string hotkeyKeys[controls::HOTKEY_COUNT];
        std::string hotkeyPad[controls::HOTKEY_COUNT];
        int deadzone = 25;        // Percent.
        bool swapConfirm = false; // Controllers: the bottom button (Xbox A) confirms and the right one (B) cancels.
        controls::Style prompts = controls::Style::Auto; // Button pictures in the game.
        bool backgroundInput = false; // Read the controls while the window isn't in front.
        bool dialogueButtons = true;  // In conversations: Triangle the log, Select auto, Start skip.
        bool holdToLoad = false;      // Load a state only once its button is held for a moment (the Deck's back
                                      // grips are easily squeezed, and a load loses the play since the save).

        void Load(const std::filesystem::path& path);
        void Save(const std::filesystem::path& path) const;
        // Only what the game's own controls screen changes; the rest of the file stays as it is.
        bool SaveControls(const std::filesystem::path& path) const;

    private:
        void SetControls(ini::File& f) const;
    };

    // The default key for each PlayStation button (indexed by bit of psx::input::Button).
    const char* DefaultKey(int bit);
    const char* ButtonName(int bit);
}
