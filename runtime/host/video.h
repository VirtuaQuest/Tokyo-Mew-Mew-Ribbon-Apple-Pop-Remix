#pragma once
#include "settings.h"
#include <cstdint>
#include <vector>

struct SDL_Window;

namespace host::video
{
    bool Init(SDL_Window* window, const Settings& settings);
    void Shutdown();
    // Shows the GPU's current display picture.
    void Present();
    void Resize();
    // The last picture shown, RGBA, for screenshots and the window icon.
    void Capture(std::vector<uint8_t>& rgba, int& width, int& height);
    void SetOverlayText(const char* text);
    // Draws over each picture before it is shown (and in screenshots): RGBA pixels, w x h.
    void SetDrawHook(void (*hook)(uint32_t* pixels, int w, int h));
}
