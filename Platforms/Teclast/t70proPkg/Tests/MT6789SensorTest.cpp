// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../Xnu/Drivers/T70Platform/MT6789Sensors.h"
#include <cassert>
#include <cstdio>
#include <cstring>

int main()
{
  MTK_SCP_HANDOFF handoff = {};
  handoff.Signature = MTK_SCP_HANDOFF_SIGNATURE;
  handoff.Version = MTK_SCP_HANDOFF_VERSION;
  handoff.Bytes = sizeof(handoff);
  handoff.Step = MTK_SCP_STEP_DONE;
  handoff.Flags = MTK_SCP_HANDOFF_REQUIRED | MTK_SCP_FLAG_SENSOR_READY_SENT | MTK_SCP_FLAG_SENSOR_READY;
  handoff.ReadyValue = 0xc0000;
  handoff.ShareBase = 0x8f000000;
  handoff.ShareBytes = 0x6f0000;
  handoff.DataBase = 0x8f21a700;
  handoff.DataBytes = MTK_SCP_DATA_BYTES;
  handoff.AuxBase = 0x8f6bd800;
  handoff.AuxBytes = MTK_SCP_AUX_BYTES;
  auto valid = [](const MTK_SCP_HANDOFF &r) { return mt6789SensorWindows(r, 0x50000000, 0x10000000); };
  assert(valid(handoff));
  assert(!mt6789SensorWindows(handoff, 0x8f000000, 0x10000000));
  for (unsigned bit = 0; bit < 8; ++bit) {
    auto changed = handoff;
    changed.Flags &= ~(1u << bit);
    assert(!valid(changed));
  }
  auto other = handoff;
  other.DataBase += 0xb0000;
  other.AuxBase += 0xb0000;
  assert(!valid(other));
  other.ShareBytes = 0x800000;
  assert(valid(other));
  other.AuxBase -= 4;
  assert(!valid(other));
  other = handoff;
  other.Step = MTK_SCP_STEP_IMAGE;
  assert(!valid(other));
  other = handoff;
  other.ShareBase = 0xffff0000;
  assert(!valid(other));
  other = handoff;
  other.Status = -1;
  assert(!valid(other));

  assert(mt6789MicroUnits(-53, 1000) == -53000);
  assert(mt6789MicroUnits(INT32_MIN, 1) == -2147483648000000LL);
  assert(mt6789MicroUnits(INT32_MAX, 1) == 2147483647000000LL);
  MTK_HUB_LIST sensors = {};
  uint8_t list[MTK_HUB_LIST_ENTRY_BYTES * 3] = {};
  list[0] = MtkHubLight; // no gain
  list[40] = MtkHubAccelerometer;
  list[44] = 100;
  memcpy(list + 48, "qmi8658", 8);
  list[80] = MtkHubAccelerometer; // duplicate with conflicting gain
  list[84] = 50;
  assert(MtkHubListParse(&sensors, list, sizeof(list)) == MtkHubOk);
  assert(sensors.Count == 1 && !MtkHubListHas(&sensors, MtkHubLight));
  assert(sensors.Gain[1] == 100 && !strcmp(sensors.Name[1], "qmi8658"));
  assert(!strcmp(mt6789SensorKind(27), "Device Orientation"));
  assert(!strcmp(mt6789SensorKind(8), "Proximity"));
  puts("PASS: MT6789 handoff boundaries, integer scaling, sensor identities and zero-gain rejection");
}
