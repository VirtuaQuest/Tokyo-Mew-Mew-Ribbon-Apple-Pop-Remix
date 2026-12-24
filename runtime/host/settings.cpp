#include "settings.h"
#include "../../common/ini.h"
#include <algorithm>

namespace host
{
    const char* DefaultKey(int bit) { return controls::DefaultKeys(bit); }
    const char* ButtonName(int bit) { return controls::PsButtonName(bit); }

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
        map = f.GetBool("Game", "Map", map);
        smallMap = f.GetBool("Game", "SmallMap", smallMap);
        showFps = f.GetBool("Game", "ShowFps", showFps);
        speedUp = std::clamp(f.GetInt("Game", "SpeedUp", speedUp), 150, 800);
        deadzone = std::clamp(f.GetInt("Input", "Deadzone", deadzone), 0, 90);
        swapConfirm = f.GetBool("Input", "SwapConfirm", swapConfirm);
        prompts = controls::Style(std::clamp(f.GetInt("Input", "Prompts", int(prompts)), 0, controls::STYLE_COUNT - 1));
        backgroundInput = f.GetBool("Input", "BackgroundInput", backgroundInput);
        dialogueButtons = f.GetBool("Input", "DialogueButtons", dialogueButtons);
        holdToLoad = f.GetBool("Input", "HoldToLoad", holdToLoad);
        for (int i = 0; i < 16; i++)
        {
            keys[i] = f.Get("Keyboard", controls::PsButtonName(i), controls::DefaultKeys(i));
            pad[i] = f.Get("Controller", controls::PsButtonName(i), controls::DefaultPad(i));
        }
        for (int i = 0; i < controls::HOTKEY_COUNT; i++)
        {
            // The dialogue and map keys used to be the game's own Triangle, Start and Select: until they are set
            // themselves they go with those (on the keyboard, the map and controls screen have keys of their own).
            const int from = controls::HotkeyFollows(i);
            const bool shared = i == controls::LOG || i == controls::SKIP || i == controls::AUTO;
            hotkeyKeys[i] = f.Get("HotkeysKeyboard", controls::HotkeyId(i), shared ? keys[from] : controls::DefaultHotkeyKeys(i));
            hotkeyPad[i] = f.Get("HotkeysController", controls::HotkeyId(i), from >= 0 ? pad[from] : controls::DefaultHotkeyPad(i));
        }
    }

    void Settings::SetControls(ini::File& f) const
    {
        f.SetBool("Input", "SwapConfirm", swapConfirm);
        f.SetBool("Input", "DialogueButtons", dialogueButtons);
        f.SetBool("Game", "SmallMap", smallMap);
        for (int i = 0; i < 16; i++)
        {
            f.Set("Keyboard", controls::PsButtonName(i), keys[i]);
            f.Set("Controller", controls::PsButtonName(i), pad[i]);
        }
        for (int i = 0; i < controls::HOTKEY_COUNT; i++)
        {
            f.Set("HotkeysKeyboard", controls::HotkeyId(i), hotkeyKeys[i]);
            f.Set("HotkeysController", controls::HotkeyId(i), hotkeyPad[i]);
        }
    }

    bool Settings::SaveControls(const std::filesystem::path& path) const
    {
        ini::File f;
        f.Load(path);
        SetControls(f);
        return f.Save(path);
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
        f.SetInt("Game", "SpeedUp", speedUp);
        f.SetInt("Input", "Deadzone", deadzone);
        f.SetInt("Input", "Prompts", int(prompts));
        f.SetBool("Input", "BackgroundInput", backgroundInput);
        f.SetBool("Input", "HoldToLoad", holdToLoad);
        f.SetBool("Game", "Map", map);
        SetControls(f);
        f.Save(path);
    }
}
