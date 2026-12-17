#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build/picco_battery_level"
BINARY="$BUILD_DIR/PiccoBatteryLevelTest"

mkdir -p "$BUILD_DIR"

SOURCES=(
  "$ROOT_DIR/test/picco_battery_level/PiccoBatteryLevelTest.cpp"
)

CXXFLAGS=(
  -std=c++20
  -O2
  -Wall
  -Wextra
  -pedantic
  -I"$ROOT_DIR"
  -I"$ROOT_DIR/freeink-sdk/libs/hardware/BatteryMonitor/include"
)

c++ "${CXXFLAGS[@]}" "${SOURCES[@]}" -o "$BINARY"

"$BINARY" "$@"
