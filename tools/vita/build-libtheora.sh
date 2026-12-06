#!/bin/bash
# Builds libtheora 1.2.0's decoder for the Vita WITH its ARM NEON assembly (VitaSDK's package has none: the C code
# alone decodes the 1024x512 intro at 18-30 ms a frame, 90 ms at worst, against 41.7 ms a frame).
# Run in WSL: bash tools/vita/build-libtheora.sh   -> .deps/vita/lib/libtheoradec.a (Vita.cmake prefers it)
set -e
VITASDK=${VITASDK:-$HOME/vitasdk}
export PATH=$VITASDK/bin:$PATH
REPO=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$REPO/.deps/vita
WORK=${WORK:-$HOME/build-theora}
mkdir -p "$WORK" "$OUT"
cd "$WORK"
[ -f libtheora-1.2.0.tar.gz ] || curl -sSLO https://downloads.xiph.org/releases/theora/libtheora-1.2.0.tar.gz
rm -rf libtheora-1.2.0
tar xzf libtheora-1.2.0.tar.gz
# the 1.2.0 tarball lacks lib/arm/armloop.s (the loop filter): the tag's copy
[ -f armloop.s ] || curl -sSfL -o armloop.s https://raw.githubusercontent.com/xiph/theora/v1.2.0/lib/arm/armloop.s
cp armloop.s libtheora-1.2.0/lib/arm/
cd libtheora-1.2.0

# The asm's CPU detection has no Vita branch: the Vita's Cortex-A9 always has EDSP, ARMv6 media and NEON.
python3 - <<'EOF'
p = "lib/arm/armcpu.c"
s = open(p).read()
s = s.replace("#elif defined(__linux__)\n",
              "#elif defined(__vita__)\n"
              "/*PS Vita: Cortex-A9 with NEON.*/\n"
              "ogg_uint32_t oc_cpu_flags_get(void){\n"
              "  return OC_CPU_ARM_EDSP|OC_CPU_ARM_MEDIA|OC_CPU_ARM_NEON;\n"
              "}\n\n"
              "#elif defined(__linux__)\n", 1)
open(p, "w").write(s)
EOF

CFLAGS="-O3 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -D__vita__" \
CCASFLAGS="-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard" \
PKG_CONFIG_PATH=$VITASDK/arm-vita-eabi/lib/pkgconfig \
./configure --host=arm-vita-eabi --prefix="$WORK/out" --disable-shared --enable-static \
    --disable-examples --disable-encode --disable-spec --with-ogg="$VITASDK/arm-vita-eabi" > configure.log 2>&1 \
    || { tail -30 configure.log; exit 1; }
grep -E "OC_ARM_ASM" config.h || { echo "configure did not enable the ARM asm"; exit 1; }
# the generated *-gnu.S first: with -j the rules race
make -C lib armbits-gnu.S armopts-gnu.S armfrag-gnu.S armidct-gnu.S armloop-gnu.S > make.log 2>&1
make -C lib -j4 libtheoradec.la >> make.log 2>&1 || { tail -30 make.log; exit 1; }
mkdir -p "$OUT/lib"
cp lib/.libs/libtheoradec.a "$OUT/lib/"
echo "built $OUT/lib/libtheoradec.a"
arm-vita-eabi-nm "$OUT/lib/libtheoradec.a" | grep -c -i neon
