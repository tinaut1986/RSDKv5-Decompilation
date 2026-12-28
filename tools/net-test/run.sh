#!/bin/sh
# Host tests of the netplay code (RSDKv5/RSDK/Net): the protocol over a simulated network, how a match feels between two
# consoles or with an emulator, two whole consoles (NetPlay.cpp) through sessions where everything goes wrong, the real sockets, and
# the internet link through every pair of routers.
#   tools/net-test/run.sh            everything on this machine
#   SESSIONS=10000 tools/net-test/run.sh   a longer run of the whole consoles (300 otherwise)
#   tools/net-test/run.sh internet   also two players finding each other by a code (uses public STUN and MQTT servers)
# SAN=address,undefined adds AddressSanitizer: with GCC 12 on a recent kernel it sometimes dies at start-up, any program does
# (an endless "AddressSanitizer:DEADLYSIGNAL"): run it again.
set -e
cd "$(dirname "$0")"
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
CXX="${CXX:-g++}"
FLAGS="-std=c++17 -O1 -g -Wall -Wextra -Wno-missing-field-initializers -fsanitize=${SAN:-undefined} -fno-sanitize-recover=undefined -pthread -DNET_TEST"
NET=../../RSDKv5/RSDK/Net
$CXX $FLAGS lockstep.cpp $NET/NetLink.cpp -o "$OUT/lockstep"
"$OUT/lockstep"
PLAIN="-std=c++17 -O1 -g -w -fpermissive -DNET_TEST"
$CXX $PLAIN -fPIC -shared -fvisibility=hidden -fno-gnu-unique -Wl,-Bsymbolic -I stubs -I ../../RSDKv5 stubs/console.cpp $NET/NetLink.cpp -o "$OUT/a.so"
cp "$OUT/a.so" "$OUT/b.so" # two copies: each console has its own variables
$CXX $PLAIN -I stubs netplay.cpp -o "$OUT/netplay" -ldl
"$OUT/netplay" "$OUT/a.so" "$OUT/b.so" "${SESSIONS:-300}"
$CXX $FLAGS nat.cpp -o "$OUT/nat"
"$OUT/nat"
$CXX $FLAGS sockets.cpp $NET/NetLink.cpp -o "$OUT/sockets"
"$OUT/sockets"
if command -v python3 > /dev/null; then # the dedicated server, the real one
    python3 ../server/test_server.py
    python3 ../server/server.py --port 35919 > /dev/null &
    SERVER=$!
    sleep 1
    "$OUT/sockets" server 127.0.0.1:35919 || { kill $SERVER; exit 1; }
    kill $SERVER
    if [ "${1:-}" = internet ]; then # through a TURN relay (a small one here), and nothing else
        python3 turn_server.py 35920 player "se:cret" &
        SERVER=$!
        sleep 1
        A="127.0.0.1:35920 player se:cret"
        { "$OUT/sockets" turn "$A" "" && "$OUT/sockets" turn "" "$A" && "$OUT/sockets" turn "$A" "$A"; } || { kill $SERVER; exit 1; }
        kill $SERVER
    fi
fi
[ "${1:-}" != internet ] || "$OUT/sockets" internet
