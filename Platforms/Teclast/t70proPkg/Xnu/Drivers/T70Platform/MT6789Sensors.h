// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Library/MtkScpHandoff.h>
#include "../T70Ufs/T70UfsMemory.h"
extern "C" {
#include "ScpHub.h"
}

// Both dump-prefix layouts are used: the factory DT and LK's smaller DRAM
// dump reservation. Only the subranges explicitly released by ScpBootDxe
// may be mapped by the sensor driver.
inline bool mt6789SensorWindows(const MTK_SCP_HANDOFF &r, uint64_t ram, uint64_t bytes)
{
  if (r.Signature != MTK_SCP_HANDOFF_SIGNATURE || r.Version != MTK_SCP_HANDOFF_VERSION ||
      r.Bytes != sizeof(r) || r.Step != MTK_SCP_STEP_DONE || r.Status ||
      (r.Flags & MTK_SCP_HANDOFF_REQUIRED) != MTK_SCP_HANDOFF_REQUIRED ||
      r.ReadyValue != 0xc0000 || !r.ShareBytes || r.ShareBase < 0x40000000 ||
      (r.ShareBase | r.ShareBytes) & 0xffff || uint64_t(r.ShareBase) + r.ShareBytes > (1ULL << 32) ||
      !T70UfsRangeOutsideOwnedRam(r.ShareBase, r.ShareBytes, ram, bytes) ||
      !T70UfsRangeOutsideOwnedRam(r.ShareBase, r.ShareBytes, 0x43f7f000, 0x1000) ||
      r.DataBytes != MTK_SCP_DATA_BYTES || r.AuxBytes != MTK_SCP_AUX_BYTES ||
      r.DataBase < r.ShareBase || r.AuxBase < r.DataBase ||
      uint64_t(r.AuxBase) + r.AuxBytes > uint64_t(r.ShareBase) + r.ShareBytes) return false;
  uint32_t dataOffset = r.DataBase - r.ShareBase;
  return (dataOffset == 0x21a700 || dataOffset == 0x2ca700) &&
         r.AuxBase - r.DataBase == 0x4a3100;
}

inline const char *mt6789SensorKind(uint8_t type)
{
  switch (type) {
    case MtkHubAccelerometer: return "Accelerometer";
    case MtkHubMagnetometer: return "Magnetometer";
    case MtkHubOrientation: return "Orientation";
    case MtkHubGyroscope: return "Gyroscope";
    case MtkHubLight: return "Ambient Light";
    case MtkHubBarometer: return "Barometer";
    case MtkHubProximity: return "Proximity";
    case MtkHubGravity: return "Gravity";
    case MtkHubLinearAcceleration: return "Linear Acceleration";
    case MtkHubRotationVector: return "Rotation Vector";
    case MtkHubMagnetometerUncalibrated: return "Uncalibrated Magnetometer";
    case MtkHubGameRotationVector: return "Game Rotation Vector";
    case MtkHubGyroscopeUncalibrated: return "Uncalibrated Gyroscope";
    case MtkHubSignificantMotion: return "Significant Motion";
    case MtkHubStepDetector: return "Step Detector";
    case MtkHubStepCounter: return "Step Counter";
    case MtkHubGeomagneticRotationVector: return "Geomagnetic Rotation";
    case MtkHubTilt: return "Tilt";
    case MtkHubWakeGesture: return "Wake Gesture";
    case MtkHubGlance: return "Glance";
    case MtkHubPickup: return "Pickup";
    case MtkHubDeviceOrientation: return "Device Orientation";
    case MtkHubStationary: return "Stationary";
    case MtkHubMotion: return "Motion";
    case MtkHubAccelerometerUncalibrated: return "Uncalibrated Acceleration";
    case MtkHubHinge: return "Hinge Angle";
    case MtkHubRgbw: return "RGBW";
    case MtkHubGyroTemperature: return "Gyroscope Temperature";
    case MtkHubSar: return "SAR Proximity";
    default: return "Sensor";
  }
}

// Fixed-point conversion keeps the arm64 kernel free of floating point.
inline int64_t mt6789MicroUnits(int32_t raw, uint32_t gain)
{
  return gain ? int64_t(raw) * 1000000 / gain : 0;
}
