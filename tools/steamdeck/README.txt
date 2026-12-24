Tokyo Mew Mew - in English, for the Steam Deck (and other Linux PCs)
=====================================================================

This folder is the whole game program. It needs your copy of the game's disc, and nothing else.

Setting it up
-------------
1. Copy this folder to the Deck, for example to /home/deck/Games/TokyoMewMew.
   (A USB stick or microSD card works; so does KDE Connect or Warpinator over Wi-Fi.)
   If you copied the .tar.gz, open it in Desktop Mode (Dolphin, right-click > Extract) so the program keeps its
   permission to run.
2. Put the disc's .cue file and its .bin file(s) in the "disc" folder in here.
3. In Desktop Mode, open Steam > Games > "Add a Non-Steam Game to My Library..." > Browse, choose "All files" at the
   bottom of the dialog, and pick TokyoMewMew in this folder. Rename the entry to "Tokyo Mew Mew" if you like.
4. Go back to Gaming Mode and start it from your library. The Deck's controls work as they are: A confirms,
   B cancels, Y is Triangle (and the dialogue log in conversations), X is Square, Menu is Start, View is Select.

If the program doesn't start from Dolphin or Steam: right-click it > Properties > Permissions > tick "Is executable".

Buttons
-------
In conversations:   Y  dialogue log,  Menu  skip,  View  auto.
Walking around:     View  the map,  Menu  the controls screen, where every button here can be changed (it is also in
                    the game's menu, under Settings).
Anywhere:           R3 (click the right stick)  speed up on/off;  L3 (click the left stick)  fast forward while held.
Save states:        F5 saves, F8 loads, F7/F6 pick the next/previous slot. Loading needs the button held for a
                    moment (a message says so), so a grip squeezed by accident doesn't throw your play away.
                    The text in the game names the Deck's buttons (A, B, Y, Menu...), as you have them set.

Save states on the back grips
-----------------------------
Steam hands the game a standard controller, without the back grips, so give them keys (once; Steam remembers):
  Steam button > Controller settings > Edit layout > Back grips, and set
    R4  to the keyboard key F5 (save)      L4  to F8 (load: hold it)
    R5  to F7 (next slot)                  L5  to F6 (previous slot)
Or instead turn Steam Input off for this game (its Properties > Controller > Disable Steam Input): the game then
reads the Deck's controller itself, and the grips already do the same as above.

The Deck OLED
-------------
Its screen runs at 90 Hz, where the game's 60 frames a second look a little uneven when the picture scrolls. In the
Quick Access menu (the ... button) > Performance, tick "Use per-game profile" and set the refresh rate to 60.

Settings
--------
settings.ini, in this folder (open it with Kate in Desktop Mode). The useful ones:
  [Display] Aspect=0  the original 4:3 picture; 1 stretches it to 16:9; 2 fills the screen.
  [Display] Filter=0  sharp; 1 smooth; 2 pixels; 3 CRT scanlines.
  [Graphics] RenderScale=3  the 3D at 3 times the console's resolution; 2 if it is ever slow.
  [Game] SpeedUp=300  how fast R3's speed up is (battles always go at most twice as fast).
On a Windows PC the launcher writes this file; the same file works here.

Your saves
----------
user/memcards/card1.mcd and card2.mcd are the memory cards: copy them between the PC (out\build\user\memcards)
and the Deck to carry your game on either. Save states (user/states) made by this version load on both too.
