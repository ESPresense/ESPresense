#!/usr/bin/env bash
# Host-side unit tests for logic that needs no hardware (Unity from the IDF tree, ArduinoJson
# from the managed components). Run from the repo root inside an ESP-IDF environment.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${IDF_PATH:?source export.sh first}"
UNITY="$IDF_PATH/components/unity/unity/src"
JSON=managed_components/bblanchon__arduinojson/src
[ -d "$JSON" ] || (cd test/deps && idf.py -DIDF_TARGET=esp32 reconfigure >/dev/null 2>&1 && cp -r managed_components ../../)
OUT=build/native; mkdir -p "$OUT"
cc -c -I"$UNITY" "$UNITY/unity.c" -o "$OUT/unity.o"
cc -c test/unity_stubs.c -o "$OUT/stubs.o"
rc=0
for t in test/test_native_*/*.cpp; do
  name=$(basename "$(dirname "$t")")
  sources=("$t")
  flags=(-DBLE_AXIS=1)
  if [ "$name" = test_native_ble_axis_disabled ]; then
    flags=(-DBLE_AXIS=0)
  fi
  if [ "$name" = test_native_ahtx0 ]; then
    # Compile the driver away from main/ so the host stubs take precedence for quoted includes.
    cp main/AHTX0.cpp "$OUT/AHTX0.cpp"
    sources+=("$OUT/AHTX0.cpp")
    flags+=(-DSENSORS -I"$(dirname "$t")/stubs")
  fi
  if [ "$name" = test_native_fingerprint ]; then
    # The whole advert path from its real sources, copied out of main/ so the stubs win over
    # main/'s Settings.h and mqtt.h. Each file is its own unit, as in the firmware.
    mkdir -p "$OUT/fingerprint"
    for src in main/BleFingerprint.cpp main/BleFingerprintCollection.cpp main/BleAdvert.cpp \
               components/utils/string_utils.cpp components/filtering/AdaptivePercentileRSSI.cpp; do
      cp "$src" "$OUT/fingerprint/"
      sources+=("$OUT/fingerprint/$(basename "$src")")
    done
    flags+=(-I"$(dirname "$t")/stubs" -Icomponents/utils -Icomponents/filtering)
  fi
  g++ -std=gnu++17 -Wall -Wextra -I"$UNITY" -I"$JSON" "${flags[@]}" -Imain -I"$(dirname "$t")" "${sources[@]}" "$OUT/unity.o" "$OUT/stubs.o" -o "$OUT/$name" || { rc=1; continue; }
  "$OUT/$name" || rc=1
done
exit $rc
