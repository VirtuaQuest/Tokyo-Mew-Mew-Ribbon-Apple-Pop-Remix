#pragma once
// Whether a battle is on, for the speed up: battles run at most twice as fast, with their sound kept at its pitch.
//
// Found by comparing the code that runs in battles with the rest of the game: a battle draws its scene through a
// loop in 0x80069B98 that calls AddPrim (0x800E0578, libgpu's) from 0x8006C064 every frame, which nothing else does.
// A special move's sequence (a cut-in, sometimes a movie) doesn't, for up to some 1300 frames, so the battle is taken
// to go on until 1800 frames have passed without it, or a conversation goes on a second (60 frames) without it
// (battles draw every other frame, and their own messages count as conversation).
namespace game::battle
{
    void Install();
    void OnFrame();
    bool InBattle();
    // A save state was loaded.
    void Reset();
}
