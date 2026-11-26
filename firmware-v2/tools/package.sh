#!/bin/sh
# Pack a release build into the firmware package the PC program brings along:
# flasher_args.json (offsets and flash settings, written by ESP-IDF), the bootloader, the
# partition table, the firmware, and a VERSION file.
# Usage: sh tools/package.sh [BUILD_DIR] [OUT.tgz]   (defaults: build, out/firmware.tgz)
set -e
cd "$(dirname "$0")/.."
build=${1:-build}
out=${2:-out/firmware.tgz}
mkdir -p "$(dirname "$out")"
cp VERSION "$build/VERSION"
tar czf "$out" -C "$build" flasher_args.json VERSION bootloader/bootloader.bin \
    partition_table/partition-table.bin c5_airdrop_v2.bin
echo "$out: firmware $(cat VERSION)"
