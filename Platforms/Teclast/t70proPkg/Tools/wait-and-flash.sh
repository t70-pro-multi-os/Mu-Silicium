#!/bin/bash
# Wait (up to 60 min) for the tablet in fastboot, write only boot_b with the
# image named by T70_BOOT_B_IMG/T70_BOOT_B_SHA16 (see flash-boot-b.sh), then
# restart; the active slot stays as it is (A).
for i in $(seq 1 720); do
  fastboot devices | grep -q . && break
  sleep 5
done
fastboot devices | grep -q . || { echo "no fastboot device within 60 min"; exit 1; }
bash "$(dirname "$0")/flash-boot-b.sh" || exit 1
SLOT=$(fastboot getvar current-slot 2>&1 | awk '/current-slot/{print $2}')
[ "$SLOT" = a ] && fastboot reboot
echo "done; active slot $SLOT"
