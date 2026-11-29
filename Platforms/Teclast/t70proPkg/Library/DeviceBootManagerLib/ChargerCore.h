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
//  - power pressed: the screen comes back; held 2 s: restart normally;
//  - charger unplugged: the screen comes back, and the tablet switches off
//    10 s later unless the charger returns.
// This file is pure logic so the host tests can drive it with fake time.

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

typedef enum {
  T70ChargerStay = 0,
  T70ChargerRestart,
  T70ChargerPowerOff
} T70_CHARGER_ACTION;

typedef struct {
  INT64   Now;            // ms since charger mode started
  BOOLEAN PowerKeyDown;
  BOOLEAN ChargerOnline;  // callers pass TRUE while the state is unknown
  UINT8   Level;          // 0..100 or T70_CHARGER_LEVEL_UNKNOWN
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

#endif
