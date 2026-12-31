#!/bin/bash
set -e

CMDLINE="$(cat /proc/cmdline)"
SLOT="$(echo "$CMDLINE" | sed -e 's/^.*androidboot.slot_suffix=//' -e 's/ .*$//')"
SERIAL="$(echo "$CMDLINE" | sed -e 's/^.*androidboot.serialno=//' -e 's/ .*$//')"
[[ "$SERIAL" =~ ^[0-9a-fA-F]{1,8}$ ]] || { echo "unexpected serial '$SERIAL'"; exit 1; }
SERIAL="$(printf '%08s' "$SERIAL" | tr ' ' '0')"
# locally administered, unique per device
ADDR="02:00:${SERIAL:0:2}:${SERIAL:2:2}:${SERIAL:4:2}:${SERIAL:6:2}"

if ! mountpoint -q /bt_firmware; then
  UEVENT="$(grep -lx "PARTNAME=bluetooth$SLOT" /sys/class/block/sd*/uevent)"
  UEVENT="${UEVENT%/uevent}"
  mount -o ro "/dev/${UEVENT##*/}" /bt_firmware
fi
mkdir -p -m 700 /data/bluetooth
# the controller stays unconfigured until it has an address; firmware loads first, in 1 to 4 s.
# A failed patch download only times out after 10 s, so retry from a power cycle instead of waiting.
attach() {
  rfkill unblock bluetooth
  btattach -B /dev/ttyHS1 -P qca &
  BTATTACH=$!
  local deadline=$((SECONDS + 7))
  while [ "$SECONDS" -lt "$deadline" ]; do
    # btmgmt never sends the command when stdin is already at EOF (systemd gives /dev/null)
    sleep 1 | timeout 3 btmgmt --index 0 public-addr "$ADDR" && return 0
    sleep 1
  done
  return 1
}

for attempt in 1 2 3 4 5; do
  if attach; then
    wait "$BTATTACH"
    exit $?
  fi
  echo "controller not ready, attempt $attempt"
  # unpowered first: closing the line discipline waits on a controller that stopped answering
  rfkill block bluetooth
  kill "$BTATTACH" 2>/dev/null || true
  wait "$BTATTACH" 2>/dev/null || true
  sleep 1
done
exit 1
