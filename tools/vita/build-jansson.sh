#!/bin/bash
# Builds jansson (the updater's JSON, Dev/CTR/UpdateManifest.cpp) for the Vita without -fPIC: VitaSDK's package has
# R_ARM_BASE_PREL relocations (_GLOBAL_OFFSET_TABLE_), which vita-elf-create refuses ("Invalid relocation type 25").
# Run in WSL: bash tools/vita/build-jansson.sh   -> .deps/vita/lib/libjansson.a + include/ (Vita.cmake prefers it)
set -e
VITASDK=${VITASDK:-$HOME/vitasdk}
export PATH=$VITASDK/bin:$PATH
REPO=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$REPO/.deps/vita
WORK=${WORK:-$HOME/build-jansson}
V=2.14
mkdir -p "$WORK" "$OUT"
cd "$WORK"
[ -f jansson-$V.tar.gz ] || curl -sSfLO https://github.com/akheron/jansson/releases/download/v$V/jansson-$V.tar.gz
rm -rf jansson-$V build
tar xzf jansson-$V.tar.gz
# its static library asks for position-independent code by itself
sed -i "s/POSITION_INDEPENDENT_CODE true/POSITION_INDEPENDENT_CODE false/" jansson-$V/CMakeLists.txt
cmake -S jansson-$V -B build -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POSITION_INDEPENDENT_CODE=OFF -DJANSSON_BUILD_SHARED_LIBS=OFF -DJANSSON_BUILD_DOCS=OFF \
    -DJANSSON_EXAMPLES=OFF -DJANSSON_WITHOUT_TESTS=ON -DCMAKE_INSTALL_PREFIX="$OUT" > configure.log 2>&1 \
    || { tail -30 configure.log; exit 1; }
cmake --build build --target install -j4 > make.log 2>&1 || { tail -30 make.log; exit 1; }
n=$(arm-vita-eabi-readelf -r "$OUT/lib/libjansson.a" | grep -c R_ARM_BASE_PREL || true)
echo "built $OUT/lib/libjansson.a ($n GOT relocations)"
[ "$n" = 0 ]
