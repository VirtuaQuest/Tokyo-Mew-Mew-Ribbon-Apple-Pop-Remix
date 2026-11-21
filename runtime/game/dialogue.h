#pragma once
// The game's dialogue as it goes by, for the dialogue log, auto mode and skip.
//
// What the game does (found by tracing it): a line of dialogue is drawn by DrawString called from 0x800ADD90, the
// speaker's name just before it from 0x8005E16C into text cell 5. The message window's state is the halfword at
// 0x800FF504: 5 while a line is shown in full and the game waits for the confirm button (Circle or Cross), 0 when
// the window is idle (closed, or a moment between lines). A voiced line starts an XA read (the clip's channel
// through the filter, VOICE.STR) as it begins; the game pauses the drive when the clip ends, or when the player
// moves on.
#include <cstdint>
#include <string>
#include <vector>

namespace game::dialogue
{
    struct Entry
    {
        std::string name;      // Who speaks ("" for narration).
        std::string text;      // In the game font's codes (ASCII, 0x7F heart, 0x80 note), lines joined by spaces.
        bool voiced = false;
        int lba = 0;           // The voice clip: where it starts, its XA file and channel.
        uint8_t file = 0, channel = 0;
        int sectors = 0;       // Sectors of it the game played.
        bool complete = false; // Played to its end (else it was cut short by the player moving on).
    };

    // Follows the CD drive's voice clips.
    void Install();
    // From the text hooks: a name drawn for the next line, a line of dialogue.
    void OnName(const std::string& name);
    void OnLine(const std::string& text);
    // Once a frame.
    void OnFrame();
    // A save state was loaded: what was seen before no longer applies.
    void Reset();

    // The lines of the current conversation, oldest first.
    const std::vector<Entry>& Log();
    // A conversation's message window is up (its buttons are the log's, auto's and skip's then).
    bool InDialogue();
    // The line is shown in full and the game waits for the button: for how many frames (0 if not).
    int WaitingFrames();
    bool VoicePlaying();
    // Frames since the voice of the line shown stopped (a large number when it had none).
    int FramesSinceVoice();
    // The line shown: whether it has a voice, and its length in characters.
    bool CurrentVoiced();
    size_t CurrentLength();
}
