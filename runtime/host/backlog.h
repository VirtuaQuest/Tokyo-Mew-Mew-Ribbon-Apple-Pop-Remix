#pragma once
// Reading enhancements for the game's conversations, as visual novels have them:
//  - Log (Triangle; Y on an Xbox controller): the conversation so far over the paused game; Up and Down go through
//    the lines, the bottom face button (A) plays a line's voice again, the right one (B) or Log closes it.
//  - Auto (Select): the next line once the voice has ended (or after time to read one without).
//  - Skip (Start): the conversation at five times the speed, each line as soon as it is shown.
// The buttons are the player's choice (the controls screen); these do nothing in the game's conversations, so they are
// only taken while one is up.
#include "../../common/controls.h"
#include <cstdint>
#include <string>

namespace host::backlog
{
    struct Events
    {
        bool openLog = false;
        bool autoChanged = false;
        bool skipChanged = false;
    };
    // The log, skip and auto held now, and the game's buttons that the same inputs also press.
    struct Keys
    {
        bool log = false, skip = false, automatic = false;
        uint16_t taken = 0;
    };
    // Each emulated frame, with the game's buttons (the player's bindings applied): takes the log, auto and skip
    // buttons out during a conversation, and adds the confirm presses that auto and skip make.
    Events Filter(uint16_t& buttons, const Keys& keys);
    // What the player presses for each of the game's buttons (bit number), for the hints and the log's help.
    void SetButtonNames(const std::string names[16]);
    void SetKeyNames(const std::string& log, const std::string& skip, const std::string& automatic);
    bool AutoOn();
    bool Skipping();
    // A save state was loaded.
    void Reset();

    // The log screen. While it is open the game waits: Update once a frame with the buttons held.
    void Open(controls::Style style, bool swapConfirm);
    bool IsOpen();
    void Update(uint16_t buttons, bool logKey);
    // Over the picture before it is shown: the log, or the Auto and Skip marks during a conversation.
    void Draw(uint32_t* pixels, int w, int h);
}
