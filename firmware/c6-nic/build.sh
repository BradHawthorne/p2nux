#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (C) 2026 Brad Hawthorne
# c6-nic's product image: ESP-IDF at its pinned commit (esp-idf.pin.json), built twice in fresh directories outside
# the repository; the two must match byte for byte, and match product.pin.json's regions.
#     bash firmware/c6-nic/build.sh OUT_DIR
# OUT_DIR/build-a holds bootloader/bootloader.bin, partition_table/partition-table.bin and c6-nic.bin, and
# OUT_DIR/SHA256SUMS their digests; OUT_DIR/release is the download published with a release. The identity the image
# reports to the host is product.pin.json's "build".
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:?usage: build.sh OUT_DIR}
B=${P2NUX_BUILD:-$HOME/p2linux-build}
PIN=$HERE/esp-idf.pin.json
PROD=$HERE/product.pin.json
pin() { python3 -c "import json,sys;print(json.load(open(sys.argv[1]))[sys.argv[2]])" "$1" "$2"; }
export IDF_PATH=$B/$(pin "$PIN" idf_path) IDF_TOOLS_PATH=$B/$(pin "$PIN" idf_tools_path)
want=$(pin "$PIN" esp_idf_commit)
have=$(git -C "$IDF_PATH" rev-parse HEAD)
[ "$have" = "$want" ] || { echo "ESP-IDF at $have, the pin says $want"; exit 2; }
NIC_BUILD=$(pin "$PROD" build)
export NIC_BUILD
. "$IDF_PATH/export.sh" > /dev/null
rm -rf "$OUT" && mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
for k in a b; do
  mkdir "$OUT/src-$k"
  (cd "$HERE" && tar cf - CMakeLists.txt sdkconfig.defaults main) | (cd "$OUT/src-$k" && tar xf -)
  (cd "$OUT/src-$k" && idf.py -B "$OUT/build-$k" set-target esp32c6 > "$OUT/$k.log" 2>&1 && \
      idf.py -B "$OUT/build-$k" build >> "$OUT/$k.log" 2>&1) || { echo "build $k failed"; tail -20 "$OUT/$k.log"; exit 1; }
done
cd "$OUT"
for f in bootloader/bootloader.bin partition_table/partition-table.bin c6-nic.bin; do
  cmp -s "build-a/$f" "build-b/$f" || { echo "reproducible: NO ($f)"; exit 3; }
done
(cd build-a && sha256sum bootloader/bootloader.bin partition_table/partition-table.bin c6-nic.bin) > SHA256SUMS
python3 - "$PROD" <<'PY'
import hashlib, json, sys
want = {r["name"]: r for r in json.load(open(sys.argv[1]))["regions"]}
files = {"bootloader": "bootloader/bootloader.bin", "partition-table": "partition_table/partition-table.bin",
         "c6-nic": "c6-nic.bin"}
bad = 0
for name, rel in files.items():
    data = open("build-a/" + rel, "rb").read()
    ok = hashlib.sha256(data).hexdigest() == want[name]["sha256"] and len(data) == want[name]["bytes"]
    print(f"{name:16} {want[name]['offset']:#08x} {len(data):7} B  {'matches the pin' if ok else 'DIFFERS from the pin'}")
    bad += not ok
sys.exit(1 if bad else 0)
PY
# the download: the three regions, their sums, the pin, and ESP-IDF's licence and its components' notices
mkdir release
cp build-a/bootloader/bootloader.bin build-a/partition_table/partition-table.bin build-a/c6-nic.bin "$PROD" release/
(cd release && sha256sum bootloader.bin partition-table.bin c6-nic.bin > SHA256SUMS)
cp "$IDF_PATH/LICENSE" release/LICENSE-esp-idf
cp "$IDF_PATH/docs/en/COPYRIGHT.rst" release/COPYRIGHT-esp-idf.rst
echo "build $NIC_BUILD: reproducible, and the pin's image; the download is $OUT/release"
