#pragma once
// The areas the player walks around in: their pictures, where one can walk and where the ways out lead, read from the
// player's own disc (D_FIELD.BIN) for the map; and the game's field menu, which the map and the controls join.
#include "../../common/disc.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace game::field
{
    constexpr int CELL = 16;   // Pixels of a cell.
    constexpr int GRAIN = 2;   // Pixels of a step of Room::open.
    constexpr int GRAINS = CELL / GRAIN;

    struct Exit
    {
        int room, entry;       // Where it leads.
        int x, y;              // Its middle, in pixels.
        std::vector<std::pair<int, int>> cells;
    };

    struct Room
    {
        int id = 0;
        int width = 0, height = 0;     // Cells.
        int entryX[16] = {}, entryY[16] = {}; // Where one arrives, in pixels (0, 0: not used).
        std::vector<Exit> exits;
        // For each step of GRAIN pixels: 0 blocked, 1 free but out of reach, 2 the player can go there.
        mutable std::vector<uint8_t> open;
        int OpenWidth() const { return width * GRAINS; }
        bool Reach(int px, int py) const // Pixels.
        {
            return px >= 0 && py >= 0 && px < width * CELL && py < height * CELL && open[size_t(py / GRAIN) * OpenWidth() + px / GRAIN] == 2;
        }
        // The picture, CELL pixels a cell, as 0xAABBGGRR (made when first asked for).
        const std::vector<uint32_t>& Picture() const;

    private:
        friend std::shared_ptr<const Room> LoadRoom(int id);
        struct Data;
        std::shared_ptr<Data> data;
        mutable std::vector<uint32_t> picture;
    };

    void Install(disc::Image& image);
    void OnFrame();
    // A save state was loaded.
    void Reset();

    // A room by its number (null if there is no such room). The last few are kept.
    std::shared_ptr<const Room> GetRoom(int id);
    // The player stands here (pixels): everywhere one can walk to from there is in reach, if it wasn't thought so.
    void StandsAt(const Room& room, int x, int y);
    // What the game's menu calls the place.
    std::string PlaceName(int room);

    // The player is walking around, in control: no menu, conversation, scene or battle.
    bool Walking();
    int CurrentRoom();
    void PlayerPosition(int& x, int& y); // Pixels in the area.

    // The game's menu has Map only beside a machine at the Forest by the Cottage, where it travels. With this on it is
    // always there, and away from the machine it is ours: choosing it is then for the host to act on.
    void SetMapInMenu(bool on);
    bool MapChosen();           // The menu waits with the cursor on our Map.
    bool MapIsOurs();
    // The game's Settings window gets one more row under "Back", Controls, which is the host's to draw and act on.
    bool SettingsOpen();
    bool ControlsChosen();
}
