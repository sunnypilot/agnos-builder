#!/usr/bin/env bash
set -e

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null && pwd)"
cd $DIR

# Guard against accidentally flashing 3X/four bootloaders onto an original comma 3 (tici).
if [ "${ALLOW_NON_TICI_FIRMWARE:-0}" != "1" ]; then
  echo "WARNING: flash_all.sh flashes 3X/four XBL/ABL/AOP/DEVCFG firmware images." >&2
  echo "Do NOT flash these bootloaders onto a comma 3 (tici)! Use ./flash_kernel.sh and ./flash_system.sh" >&2
  echo "instead, or see firmware/tici-manifest-reference.json for the last known-good tici firmware hashes." >&2
  echo "Set ALLOW_NON_TICI_FIRMWARE=1 to run flash_all.sh on a 3X/four." >&2
  exit 1
fi

tools/qdl setactiveslot a

for part in aop abl xbl xbl_config devcfg; do
  tools/qdl flash ${part}_a $DIR/firmware/$part.img
  tools/qdl flash ${part}_b $DIR/firmware/$part.img
done

tools/qdl flash boot $DIR/output/boot.img
tools/qdl flash system $DIR/output/system.img
tools/qdl reset
