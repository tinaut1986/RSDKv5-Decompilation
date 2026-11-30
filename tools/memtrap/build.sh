#!/bin/bash
# Builds tools/memtrap/out/memtrap.cia (see main.c). Needs devkitPro (libctru, bannertool) and makerom: on Windows the
# owner's fixed makerom of ../fetch-makerom.sh, elsewhere the repository's 3ds/makerom.
set -e
cd "$(dirname "$0")"
DKP="${DEVKITPRO:-/opt/devkitpro}"
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        [ -d "$DKP" ] || DKP=/c/devkitPro
        BANNERTOOL="$DKP/tools/bin/bannertool.exe"
        MAKEROM=$(sh ../fetch-makerom.sh)
        ;;
    *)
        BANNERTOOL=../../3ds/bannertool
        MAKEROM=../../3ds/makerom
        ;;
esac
GCC="$DKP/devkitARM/bin/arm-none-eabi-gcc"

mkdir -p out
"$GCC" -specs=3dsx.specs -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -O2 -D__3DS__ \
    -I"$DKP/libctru/include" main.c -L"$DKP/libctru/lib" -lctru -o out/memtrap.elf
"$BANNERTOOL" makebanner -i banner.png -a ../../3ds/jingle.wav -o out/banner.bnr
"$BANNERTOOL" makesmdh -s "MEMORY TRAP (TEST)" -l "Test: leaves a New 3DS in 64 MB until restarted" -p "Sonic Mania 3DS tools" \
    -i icon.png -o out/icon.icn
"$MAKEROM" -f cia -o out/memtrap.cia -elf out/memtrap.elf -rsf memtrap.rsf -exefslogo -target t \
    -icon out/icon.icn -banner out/banner.bnr
echo "built tools/memtrap/out/memtrap.cia"
