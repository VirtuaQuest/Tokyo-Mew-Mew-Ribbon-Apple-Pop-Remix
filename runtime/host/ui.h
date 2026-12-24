#pragma once
// What this project's own screens (the dialogue log, the map, the controls) share: drawing over the game's picture
// in the game's pixels and its style, and the game's menu sounds.
#include <cstdint>
#include <string>
#include <vector>

namespace host::ui
{
    struct Rgb
    {
        int r, g, b;
    };
    Rgb Scale(Rgb c, float f);
    uint32_t Pack(Rgb c);

    // The picture, drawn on in game pixels (a picture 224 to 256 lines tall is one game screen).
    struct Canvas
    {
        uint32_t* px;
        int w, h;
        int k;        // Picture pixels per game pixel.
        int ox, oy;   // Where game pixel (0, 0) is.
        int rows;     // Game lines in the picture (234 in places, 240 in others).
        int clipTop = 0, clipBottom = 1 << 30; // Game pixels.
    };
    Canvas MakeCanvas(uint32_t* px, int w, int h);

    // Fills game pixels [x, x+w) x [y, y+h), blending with what is there (alpha 0..1).
    void Fill(Canvas& c, int x, int y, int w, int h, Rgb color, float alpha = 1.0f);
    void Glyph(Canvas& c, int x, int y, char ch, Rgb color, float alpha = 1.0f);
    int TextWidth(const std::string& s);
    // Text with the game's dark shadow to the right and below.
    void Text(Canvas& c, int x, int y, const std::string& s, Rgb color, Rgb shadow = { 40, 16, 32 }, float alpha = 1.0f);
    std::vector<std::string> Wrap(const std::string& text, int width);
    // The game's message box: a frame of five rows (dark red outside, then light pink, rose, pink, dark rose), a dark
    // see-through inside, gold stars at the corners.
    void Box(Canvas& c, int x, int y, int w, int h, float bright, Rgb inside, float insideAlpha, bool stars, float alpha = 1.0f);
    // The picture blurred and darkened, to go behind a screen.
    std::vector<uint32_t> Backdrop(const uint32_t* px, int w, int h, int k);

    // A screen over the game: the backdrop taken when it opens, and the fade between the two.
    class Screen
    {
    public:
        void Open();
        void Close();              // Fades out, then IsOpen() is false.
        bool IsOpen() const { return m_open; }
        bool Closing() const { return m_closing; }
        void Tick();               // Once a frame.
        // Puts the backdrop in the picture; draw the screen after it, then call End. Slide() is how far (game pixels)
        // the screen is from its place as it comes in.
        void Begin(Canvas& c);
        void End(Canvas& c);
        int Slide() const;

    private:
        float Shown() const;
        bool m_open = false, m_closing = false;
        int m_fade = 0;
        std::vector<uint32_t> m_backdrop, m_game;
        int m_w = 0, m_h = 0;
    };

    // The game's menu sounds. Only heard while one of the screens is open (it mixes them itself).
    enum class Sfx { Open, Cursor, Confirm, Close };
    void Play(Sfx s);
    // A voice clip, one at a time.
    void PlayVoice(std::vector<int16_t> pcm, int delayFrames);
    void StopVoice();
    bool VoicePlaying();
    void StopSounds();
    // The next frames of sound: 44.1 kHz stereo, written over 'out'.
    void Mix(int16_t* out, int frames);
}
