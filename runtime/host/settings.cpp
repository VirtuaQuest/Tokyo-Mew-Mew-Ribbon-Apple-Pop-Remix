#include "settings.h"
#include "../../common/ini.h"
#include <algorithm>

namespace host
{
    namespace
    {
        const char* KEYS[16] = {
            "Backspace",   // SELECT
            "",            // L3
            "",            // R3
            "Return",      // START
            "Up",          // UP
            "Right",       // RIGHT
            "Down",        // DOWN
            "Left",        // LEFT
            "Q",           // L2
            "E",           // R2
            "1",           // L1
            "3",           // R1
            "W",           // TRIANGLE
            "D",           // CIRCLE
            "S",           // CROSS
            "A",           // SQUARE
        };
        const char* NAMES[16] = {
            "Select", "L3", "R3", "Start", "Up", "Right", "Down", "Left",
            "L2", "R2", "L1", "R1", "Triangle", "Circle", "Cross", "Square",
        };
    }

    const char* DefaultKey(int bit) { return KEYS[bit & 15]; }
    const char* ButtonName(int bit) { return NAMES[bit & 15]; }

    void Settings::Load(const std::filesystem::path& path)
    {
        ini::File f;
        f.Load(path);
        fullscreen = f.GetBool("Display", "Fullscreen", fullscreen);
        windowScale = std::clamp(f.GetInt("Display", "WindowScale", windowScale), 1, 8);
        vsync = f.GetBool("Display", "VSync", vsync);
        aspect = Aspect(std::clamp(f.GetInt("Display", "Aspect", int(aspect)), 0, 2));
        filter = Filter(std::clamp(f.GetInt("Display", "Filter", int(filter)), 0, 3));
        integerScale = f.GetBool("Display", "IntegerScale", integerScale);
        renderScale = std::clamp(f.GetInt("Graphics", "RenderScale", renderScale), 1, 8);
        trueColor = f.GetBool("Graphics", "TrueColor", trueColor);
        widescreenHack = f.GetBool("Graphics", "Widescreen", widescreenHack);
        volume = std::clamp(f.GetInt("Audio", "Volume", volume), 0, 100);
        interpolation = std::clamp(f.GetInt("Audio", "Interpolation", interpolation), 0, 2);
        reverb = f.GetBool("Audio", "Reverb", reverb);
        english = f.GetBool("Game", "English", english);
        fastLoading = std::clamp(f.GetInt("Game", "FastLoading", fastLoading), 1, 8);
        cpuSpeed = std::clamp(f.GetInt("Game", "CpuSpeed", cpuSpeed), 100, 400);
        showFps = f.GetBool("Game", "ShowFps", showFps);
        deadzone = std::clamp(f.GetInt("Input", "Deadzone", deadzone), 0, 90);
        for (int i = 0; i < 16; i++)
            keys[i] = f.Get("Keyboard", NAMES[i], KEYS[i]);
    }

    void Settings::Save(const std::filesystem::path& path) const
    {
        ini::File f;
        f.Load(path);
        f.SetBool("Display", "Fullscreen", fullscreen);
        f.SetInt("Display", "WindowScale", windowScale);
        f.SetBool("Display", "VSync", vsync);
        f.SetInt("Display", "Aspect", int(aspect));
        f.SetInt("Display", "Filter", int(filter));
        f.SetBool("Display", "IntegerScale", integerScale);
        f.SetInt("Graphics", "RenderScale", renderScale);
        f.SetBool("Graphics", "TrueColor", trueColor);
        f.SetBool("Graphics", "Widescreen", widescreenHack);
        f.SetInt("Audio", "Volume", volume);
        f.SetInt("Audio", "Interpolation", interpolation);
        f.SetBool("Audio", "Reverb", reverb);
        f.SetBool("Game", "English", english);
        f.SetInt("Game", "FastLoading", fastLoading);
        f.SetInt("Game", "CpuSpeed", cpuSpeed);
        f.SetBool("Game", "ShowFps", showFps);
        f.SetInt("Input", "Deadzone", deadzone);
        for (int i = 0; i < 16; i++)
            f.Set("Keyboard", NAMES[i], keys[i]);
        f.Save(path);
    }
}
