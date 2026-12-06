#!/bin/bash
# Installs build/vita/SonicMania.vpk in Vita3K and starts it (no console at hand).
# VITA3K_DIR: the emulator's folder (its config.yml sets pref-path to $VITA3K_DIR/fs/, the firmware is installed there).
# The game data goes to $VITA3K_DIR/fs/ux0/data/SonicMania/Data.rsdk. Then, with DATA=$VITA3K_DIR/fs/ux0/data/SonicMania:
#   python tools/vita-shot.py "$DATA" out.png       screenshot (+ debug/state.txt: scene and engine state)
#   echo "1 0" > "$DATA/debug/scene.txt"            load a scene (category index; 1 0 Green Hill 1, 3 0 Special Stage 1)
#   tools/vita-input.sh "$DATA" 8 3                 hold right for 3 s
# Vita3K says nothing about the console's speed: measure on the Vita.
set -e
cd "$(dirname "$0")/.."
VITA3K_DIR=${VITA3K_DIR:-/d/Users/Tinaut1986/Apps/Vita3K}
taskkill //IM Vita3K.exe //F > /dev/null 2>&1 || true
rm -f "$VITA3K_DIR/fs/ux0/data/SonicMania/log.txt"
VPK=$(cygpath -m "$PWD/build/vita/SonicMania.vpk")
( cd "$VITA3K_DIR" && : > vita3k.log && ./Vita3K.exe "$VPK" > /dev/null 2>&1 & )
echo "Vita3K started; log: $VITA3K_DIR/vita3k.log, game log: $VITA3K_DIR/fs/ux0/data/SonicMania/log.txt"
