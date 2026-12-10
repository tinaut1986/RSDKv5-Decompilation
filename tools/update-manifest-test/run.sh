#!/bin/bash
# Host test of the updater's release reader (RSDKv5/RSDK/Dev/CTR/UpdateManifest.cpp), as the 3DS's and as the Vita's:
# which release each platform takes from a list with general, 3ds- and vita- tags. Needs g++ and libjansson-dev.
# On Windows it runs itself in WSL. Usage: tools/update-manifest-test/run.sh
set -e
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        exec wsl.exe -e bash -lc 'cd "$(wslpath "$1")" && exec tools/update-manifest-test/run.sh' _ "$(cygpath -m "$(cd "$(dirname "$0")/../.." && pwd)")"
        ;;
esac
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=${WORK:-/tmp/sm-update-manifest-test}
mkdir -p "$WORK"
for platform in __3DS__ __vita__; do
    g++ -O1 -g -Wall -Werror -Wno-format-truncation -D$platform -I"$ROOT/RSDKv5" \
        "$ROOT/RSDKv5/RSDK/Dev/CTR/UpdateManifest.cpp" "$ROOT/tools/update-manifest-test/manifest_test.cpp" \
        -ljansson -o "$WORK/manifest_test$platform"
    "$WORK/manifest_test$platform"
done
