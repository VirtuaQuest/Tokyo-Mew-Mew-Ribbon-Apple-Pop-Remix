# Tokyo Mew Mew: Ribbon Apple Pop Remix

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

A PC version of the Japanese PlayStation game *Tokyo Mew Mew - Toujou! Shin Mew Mew* (SLPM-87178), in English.
The game's code is recompiled to C++ and built on your own PC from your own disc.

**No game files are included.** This project holds only its own code, the English translation (matched to the
game's text by hashes) and open-source libraries. Everything made from the game is made on your PC and stays there.

## What you need

- Your copy of the game as a disc image: the `.cue` file with its `.bin` files (Japan, SLPM-87178).
  The game reads its CD audio from the disc image while you play, so keep it where it is.
- Windows 10 or 11, 64-bit, with a Direct3D 11 graphics card.
- Visual Studio's C++ tools, which compile the game: "Desktop development with C++" in Visual Studio 2022 or newer, or
  its free Build Tools. About 2 GB of free space for the build.

## Playing with RecompLauncher

Add the game, pick your `.cue` file, and RecompLauncher builds it (the first time takes a while) and plays it.
Settings, saves and screenshots are kept in the game's data folder.

## Playing without it

1. Run `Setup.bat`. It builds Setup, which checks your disc and builds the game into `out\build`.
2. Start `out\build\TokyoMewMewLauncher.exe` to change settings and play.

Keyboard, by default (the launcher changes them): arrow keys to move, W/A/S/D for the face buttons as they sit on the
controller (S is Cross, D is Circle), Enter is Start, Backspace is Select, 1/3 and Q/E the shoulder buttons.
Controllers work as they are. To change any of them, in the game: the menu > Settings > Controls (or Start on a
controller, O on the keyboard, while walking around). F5 saves a state, F8 loads
it, F6/F7 pick the slot, Space turns Speed up on and off, Tab fast-forwards while held, F11 switches full screen and
F12 takes a screenshot.

## Map

While you walk around, a small map in the corner shows where you can go, with the ways out in gold. Select on a
controller, M on the keyboard, or Map in the game's menu opens the full map: move to look around, L2/R2 to zoom,
L1/R1 to pick a way out, and the bottom face button to look at the area behind it. It only shows places; beside a
machine at the Forest by the Cottage, Map in the menu is still the game's own, which travels. The map is drawn from
your disc as you play. `Map=0` or `SmallMap=0` under `[Game]` in `settings.ini` turns it, or just the small one, off.

## Steam Deck and Linux

`SteamDeck.bat` builds a Linux version in WSL (Ubuntu 22.04) after Setup has run. See
[tools/steamdeck/README.txt](tools/steamdeck/README.txt). That version is tested on a Steam Deck but isn't
offered through RecompLauncher yet.

## Not tested yet

- Installing and playing it through RecompLauncher itself. Its setup and play commands were tested by hand.
- Setting it up inside RecompLauncher on Linux or a Steam Deck: the build needs Visual Studio's C++ tools, which don't
  run under Proton, so setup stops with a message saying so.
- CHD and ISO disc images: only `.cue`/`.bin` is read.

## For developers

- `Setup.bat --prepare --game <cue>` builds without a window. `TokyoMewMew.exe` in a release is that same Setup:
  `--prepare` builds (and says "Already built" when nothing changed), `--play` starts the built game, with its settings
  and saves in `--data <folder>`.
- `tools\build.bat [targets]` builds with Ninja into `out\build` once the code is recompiled into `out\generated`.
- `python tools/make_release.py vX.Y.Z` makes the release zip from the committed files and refuses anything made from
  the game.
