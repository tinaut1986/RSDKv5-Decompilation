#!/bin/bash
# Builds the PS Vita port: build/vita/SonicMania.vpk (and eboot.bin).
# Needs VitaSDK (default ~/vitasdk) with sdl2, libogg, libvorbis and libtheora (vdpm).
# On Windows it runs itself in WSL, where the SDK lives. JOBS (default 4) keeps the PC usable.
set -euo pipefail
cd "$(dirname "$0")"

case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        exec wsl.exe -e bash -lc 'cd "$(wslpath "$1")" && shift && exec ./build_vita.sh "$@"' _ "$(cygpath -m "$PWD")" "$@"
        ;;
esac

export VITASDK=${VITASDK:-$HOME/vitasdk}
export PATH=$VITASDK/bin:$PATH
JOBS=${JOBS:-4}

# Build in the Linux file system: /mnt drives make every object much slower to write.
BUILD_DIR=${VITA_BUILD_DIR:-$HOME/.cache/mania-vita/$(basename "$PWD")}
mkdir -p "$BUILD_DIR"

cmake -S . -B "$BUILD_DIR" -G "Unix Makefiles" \
    -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
    -DPLATFORM=Vita -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build "$BUILD_DIR" --parallel "$JOBS"

mkdir -p build/vita
cp "$BUILD_DIR/SonicMania.vpk" "$BUILD_DIR/eboot.bin" "$BUILD_DIR/RetroEngine" build/vita/
ls -l build/vita
