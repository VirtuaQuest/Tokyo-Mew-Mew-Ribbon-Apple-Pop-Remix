#!/bin/bash
# Builds the Linux (Steam Deck) version and puts it together in out/steamdeck/TokyoMewMew, with a .tar.gz of it
# (which keeps the program's permission to run). Run it in Linux or WSL from anywhere; SteamDeck.bat runs it in WSL.
#
# It uses the code Setup recompiled from your disc (out/generated), so run Setup on Windows first. Ubuntu 22.04 is a
# good choice: what it builds runs on SteamOS, whose libraries are newer. Run as root (or with sudo) the first time
# and it installs the compilers and the libraries SDL builds against.
set -e
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="${MEW_LINUX_BUILD:-$HOME/mewbuild}"   # Outside /mnt/c: much faster to build in.
OUT="$REPO/out/steamdeck/TokyoMewMew"

if [ ! -d "$REPO/out/generated" ]; then
    echo "No recompiled code in out/generated: run Setup on Windows first." >&2
    exit 1
fi

if ! command -v clang++-15 >/dev/null || ! command -v wayland-scanner >/dev/null; then
    if [ "$(id -u)" = 0 ]; then
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -qq
        apt-get install -y -qq build-essential cmake ninja-build clang-15 pkg-config libwayland-bin \
            libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxfixes-dev libxtst-dev \
            libxinerama-dev libxkbcommon-dev libegl1-mesa-dev libgl1-mesa-dev libgles2-mesa-dev libvulkan-dev \
            libasound2-dev libpulse-dev libpipewire-0.3-dev libdbus-1-dev libudev-dev libdrm-dev libgbm-dev \
            libusb-1.0-0-dev libibus-1.0-dev libsamplerate0-dev >/dev/null
    else
        echo "The compilers aren't installed: run this once as root (wsl -u root) to install them." >&2
        exit 1
    fi
fi

cmake -S "$REPO" -B "$BUILD" -G Ninja -DCMAKE_C_COMPILER=clang-15 -DCMAKE_CXX_COMPILER=clang++-15 \
    -DCMAKE_BUILD_TYPE=Release >"$BUILD.config.log" 2>&1 || { tail -30 "$BUILD.config.log"; exit 1; }
ninja -C "$BUILD" MewMew

echo "Putting it together in $OUT"
# Put together on Linux's own disk, where files keep their permissions (everything looks runnable on /mnt/c).
STAGE="$BUILD/package/TokyoMewMew"
rm -rf "$BUILD/package"
mkdir -p "$STAGE/disc" "$STAGE/user/memcards" "$STAGE/assets"
cp "$BUILD/TokyoMewMew" "$STAGE/"
strip "$STAGE/TokyoMewMew"
cp -r "$REPO/translation" "$STAGE/translation"
# The icon Setup took from the game, for the window (if Setup made it).
for f in icon.png logo.png; do
    [ -f "$REPO/out/build/assets/$f" ] && cp "$REPO/out/build/assets/$f" "$STAGE/assets/"
done
cp "$REPO/tools/steamdeck/settings.ini" "$STAGE/settings.ini"
cp "$REPO/tools/steamdeck/README.txt" "$STAGE/README.txt"
# What an earlier package had that is the player's: cards, states (the disc stays where it is), and the settings if
# they were changed from the ones that package came with (unchanged ones take this version's defaults).
if [ -d "$OUT" ]; then
    if [ -f "$OUT/settings.ini" ] && ! cmp -s "$OUT/settings.ini" "$BUILD/settings.shipped.ini"; then
        echo "Keeping the settings.ini changed in $OUT"
        cp "$OUT/settings.ini" "$STAGE/settings.ini"
    fi
    cp -r "$OUT/user/." "$STAGE/user/" 2>/dev/null || true
fi
cp "$REPO/tools/steamdeck/settings.ini" "$BUILD/settings.shipped.ini"
find "$STAGE" -type d -exec chmod 755 {} +
find "$STAGE" -type f -exec chmod 644 {} +
chmod 755 "$STAGE/TokyoMewMew"
mkdir -p "$REPO/out/steamdeck"
tar -czf "$REPO/out/steamdeck/TokyoMewMew-SteamDeck.tar.gz" -C "$BUILD/package" TokyoMewMew
# The same folder next to it, to look at or copy as it is (with the disc, if one was put in it).
mkdir -p "$OUT/disc"
cp -r "$STAGE/." "$OUT/"
echo "Done: out/steamdeck/TokyoMewMew-SteamDeck.tar.gz, and the folder out/steamdeck/TokyoMewMew"
