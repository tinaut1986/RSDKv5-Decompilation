#!/bin/bash
# Holds keys in the running Vita dev build (Vita3K): tools/vita-input.sh DATA_DIR MASK [SECONDS]
# MASK is hex KEYMASK_*: 1 up, 2 down, 4 left, 8 right, 10 start, 1000 A, 2000 B. 0 releases.
# With SECONDS the keys are released after that long.
set -e
mkdir -p "$1/debug"
if [ "$2" = 0 ]; then rm -f "$1/debug/input.txt"; exit 0; fi
echo "$2" > "$1/debug/input.txt"
if [ -n "$3" ]; then sleep "$3"; rm -f "$1/debug/input.txt"; fi
