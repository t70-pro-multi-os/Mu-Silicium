// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef T70_CHARGER_CORE_H
#define T70_CHARGER_CORE_H

// Power-off charging: LK switched the tablet on because the charger was
// plugged in (LK boot mode 8). The stock T70 Pro then runs AOSP's
// /system/bin/charger (healthd charger mode) with no animation.txt and no
// charger properties, so it uses the built-in defaults reproduced here:
//  - six battery frames of 750 ms, entered at the frame for the current
//    level, the first one shown twice as long, three cycles, then the
//    screen goes dark;
//  - power pressed: wake the screen; held 2 s: restart if power allows;
//  - charger unplugged: the screen comes back, and the tablet switches off
//    10 s later unless the charger returns.
// This file is pure logic so the host tests can drive it with fake time.

// Board policy: use the Windows low-voltage recovery point. The DT
// battery-0 warm profile gives a 3496.4 mV open-circuit cutoff. A
// voltage-derived display percentage alone is not a boot permission.
#define T70_CHARGER_RESTART_MIN_MV    3500U
#define T70_CHARGER_FRAMES            6U
#define T70_CHARGER_FRAME_MS          750U
#define T70_CHARGER_CYCLES            3U
#define T70_CHARGER_FIRST_REPEATS     2U
#define T70_CHARGER_UNKNOWN_MS        2000U
#define T70_CHARGER_POWER_ON_KEY_MS   2000U
#define T70_CHARGER_UNPLUGGED_OFF_MS  10000U
#define T70_CHARGER_UNPLUGGED_SHOW_MS 3000U
#define T70_CHARGER_LEVEL_UNKNOWN     0xFFU
#define T70_CHARGER_NEVER             (-1)
// SC8989x REG0B VBUS_STAT: 0 no input, 7 OTG (tablet supplies VBUS).
#define T70_CHARGER_SC_VBUS_NONE      0U
#define T70_CHARGER_SC_VBUS_OTG       7U

typedef enum {
  T70ChargerStay = 0,
  T70ChargerRestart,
  T70ChargerPowerOff
} T70_CHARGER_ACTION;

typedef enum {
  T70ChargerSupplyUnknown = 0,
  T70ChargerSupplyOffline,
  T70ChargerSupplyOnline,
  T70ChargerSupplyPending  // Valid Type-C sink VBUS without charger qualification
} T70_CHARGER_SUPPLY;

typedef struct {
  INT64              Now;     // ms since charger mode started
  BOOLEAN            PowerKeyDown;
  T70_CHARGER_SUPPLY Supply;
  BOOLEAN            Charging;  // charger phase, distinct from external power
  UINT16             BatteryMillivolts; // zero on ADC failure
  UINT8              Level;   // 0..100 or T70_CHARGER_LEVEL_UNKNOWN
} T70_CHARGER_INPUT;

typedef struct {
  BOOLEAN            ScreenOn;
  BOOLEAN            Draw;      // show Frame now (also turns the screen on)
  BOOLEAN            Blank;     // turn the screen off now
  UINT8              Frame;     // 0..5, or T70_CHARGER_FRAMES for "level unknown"
  T70_CHARGER_ACTION Action;
  INT64              NextWake;  // latest time Step wants to run again
} T70_CHARGER_OUTPUT;

typedef struct {
  BOOLEAN Run;
  UINT8   CurFrame;
  UINT8   CurCycle;
  UINT8   CurLevel;
  BOOLEAN ScreenOn;
  BOOLEAN RestartRequested;
  BOOLEAN ChargerOnline;
  BOOLEAN Charging;       // advance the bars only during active charging
  INT64   NextTransition;
  INT64   NextPowerCheck;
  INT64   KeyDownAt;
  UINT8   Level;
} T70_CHARGER_STATE;

VOID
T70ChargerInit (
  OUT T70_CHARGER_STATE *State,
  IN  INT64             Now
  );

// Retry the visible animation when the hardware/UI gate becomes ready after
// the initial three cycles were consumed while the display was unavailable.
VOID
T70ChargerRequestAnimation (
  IN OUT T70_CHARGER_STATE *State,
  IN     INT64             Now
  );

BOOLEAN
T70ChargerRestartDue (
  IN CONST T70_CHARGER_STATE *State,
  IN CONST T70_CHARGER_INPUT *Input
  );

VOID
T70ChargerStep (
  IN OUT T70_CHARGER_STATE       *State,
  IN     CONST T70_CHARGER_INPUT *Input,
  OUT    T70_CHARGER_OUTPUT      *Output
  );

// Battery level from the PMIC battery voltage, by the stock gauge profile.
UINT8
T70ChargerLevelFromMillivolts (
  IN UINT32 Millivolts
  );

// Conflicting PG_STAT and VBUS_STAT readings are unknown, not online/offline.
T70_CHARGER_SUPPLY
T70ChargerSupplyFromStatus (
  IN BOOLEAN PowerGood,
  IN UINT8   VbusStateCode
  );

#endif
