#!/usr/bin/env bash
# Builds and runs the mixer test with the host compiler (CXX, g++ by default).
set -e
cd "$(dirname "$0")"
out=$(mktemp -d)
"${CXX:-g++}" -O2 -Wall -o "$out/mixer-test" main.cpp
"$out/mixer-test"
