#!/bin/bash
# Put a T70 UEFI boot image on boot_b (11-29: firmware 6dd4aaf4, image
# f60933a93c8b07fa). Make the image from build.sh's T70Pro-UEFI-boot.img with
#   avbtool add_hash_footer --image IMG --partition_name boot \
#     --partition_size 67108864 --algorithm NONE
# and pass it with the first 16 hex digits of its SHA-256:
#   T70_BOOT_B_IMG=... T70_BOOT_B_SHA16=... bash flash-boot-b.sh [--activate-b]
# Writing boot_b needs the owner's approval each time. Only
# boot_b is written: lk, vendor_boot, init_boot, dtbo, vbmeta, A and the SD stay as they
# are. The image covers the whole 64 MiB partition with its own unsigned AVB
# footer, the same layout as the Ubuntu boot image lk_b boots, so nothing left
# in the partition decides how LK reads it.
#   bash flash-boot-b.sh              write boot_b, restart if B is active
#   bash flash-boot-b.sh --activate-b also make B the active slot, then restart
set -u
IMG=${T70_BOOT_B_IMG:?set T70_BOOT_B_IMG to the 64 MiB boot_b image}
WANT=${T70_BOOT_B_SHA16:?set T70_BOOT_B_SHA16 to the first 16 hex digits of its SHA-256}
SHA=$(shasum -a 256 "$IMG" | cut -d' ' -f1)
[ "${SHA:0:16}" = "$WANT" ] || { echo "image hash mismatch: $SHA"; exit 1; }
[ "$(/usr/bin/stat -f %z "$IMG")" = 67108864 ] || { echo "image is not 64 MiB"; exit 1; }
fastboot devices | grep -q . || { echo "no fastboot device: start the tablet into fastboot (LK menu) first"; exit 1; }
SLOT=$(fastboot getvar current-slot 2>&1 | awk '/current-slot/{print $2}')
echo "current-slot: $SLOT"
fastboot flash boot_b "$IMG" || exit 1
if [ "${1:-}" = "--activate-b" ]; then
    fastboot --set-active=b || exit 1
    SLOT=b
fi
echo "current-slot now: $(fastboot getvar current-slot 2>&1 | awk '/current-slot/{print $2}')"
if [ "$SLOT" = b ]; then
    fastboot reboot
else
    echo "boot_b written. The active slot is still $SLOT: pick B in the LK menu to start the UEFI."
fi
