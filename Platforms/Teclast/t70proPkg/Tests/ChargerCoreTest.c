// SPDX-License-Identifier: BSD-2-Clause-Patent
// Power-off charging policy against the AOSP healthd charger defaults the
// stock T70 Pro runs with: 750 ms frames from the current level's frame, the
// first frame twice as long, three cycles, then dark; power 2 s restarts;
// unplugged 10 s switches off.
#include "MediaTekTest.h"
#include "../Library/DeviceBootManagerLib/ChargerCore.c"

static T70_CHARGER_STATE State;
static T70_CHARGER_INPUT In;
static T70_CHARGER_OUTPUT Out;
static unsigned Draws, Blanks;
static UINT8 Frames[64];

// Step every 10 ms from From to To (exclusive); record drawn frames.
static void Run(INT64 From, INT64 To)
{
  for (INT64 t = From; t < To; t += 10) {
    In.Now = t;
    T70ChargerStep(&State, &In, &Out);
    CHECK(Out.Action == T70ChargerStay);
    if (Out.Draw) { CHECK(Draws < sizeof(Frames)); Frames[Draws++] = Out.Frame; CHECK(Out.ScreenOn); }
    if (Out.Blank) { Blanks++; CHECK(!Out.ScreenOn); }
  }
}

static void Start(UINT8 Level, BOOLEAN Online)
{
  T70ChargerInit(&State, 0);
  memset(&In, 0, sizeof(In));
  In.Level = Level;
  In.BatteryMillivolts = 3848;
  In.Charging = Online;
  In.Supply = Online ? T70ChargerSupplyOnline : T70ChargerSupplyOffline;
  Draws = Blanks = 0;
}

static void SupplyStatus(void)
{
  CHECK(T70ChargerSupplyFromStatus(FALSE, 0) == T70ChargerSupplyOffline);
  CHECK(T70ChargerSupplyFromStatus(FALSE, 7) == T70ChargerSupplyOffline);
  CHECK(T70ChargerSupplyFromStatus(TRUE, 3) == T70ChargerSupplyOnline);
  CHECK(T70ChargerSupplyFromStatus(FALSE, 3) == T70ChargerSupplyUnknown);
  CHECK(T70ChargerSupplyFromStatus(TRUE, 0) == T70ChargerSupplyUnknown);
  CHECK(T70ChargerSupplyFromStatus(TRUE, 7) == T70ChargerSupplyUnknown);
}

static void Levels(void)
{
  CHECK(T70ChargerLevelFromMillivolts(0) == 0);
  CHECK(T70ChargerLevelFromMillivolts(3327) == 0);
  CHECK(T70ChargerLevelFromMillivolts(3400) == 1);
  CHECK(T70ChargerLevelFromMillivolts(3677) == 5);
  CHECK(T70ChargerLevelFromMillivolts(3848) == 50);
  CHECK(T70ChargerLevelFromMillivolts(4342) == 100);
  CHECK(T70ChargerLevelFromMillivolts(4500) == 100);
  for (UINT32 mv = 3000, last = 0; mv < 4500; mv++) {
    UINT8 l = T70ChargerLevelFromMillivolts(mv);
    CHECK(l >= last && l <= 100);
    last = l;
  }
}

static void Charging(void)
{
  // Level 50: frames 2, 3 and 5 (frame 4 is 80-95 only), 1500+750+750 ms per cycle.
  Start(50, TRUE);
  Run(0, 8990);
  CHECK(Draws == 9 && Blanks == 0);
  for (unsigned c = 0; c < 3; c++)
    CHECK(Frames[c*3] == 2 && Frames[c*3+1] == 3 && Frames[c*3+2] == 5);
  Run(8990, 9010);
  CHECK(Blanks == 1 && !Out.ScreenOn);
  Run(9010, 60000);                         // stays dark
  CHECK(Draws == 9 && Blanks == 1);

  // A short press brings the animation back, starting at once.
  In.PowerKeyDown = TRUE; Run(60000, 60100);
  In.PowerKeyDown = FALSE; Run(60100, 60110);
  CHECK(Draws == 10 && Frames[9] == 2);
  Run(60110, 69100);
  CHECK(Draws == 18 && Blanks == 2);

  // Full battery shows only the last frame.
  Start(100, TRUE);
  Run(0, 3000);
  CHECK(Draws == 2 && Frames[0] == 5 && Frames[1] == 5);
  // Level 10 walks every frame but 80-95.
  Start(10, TRUE);
  Run(0, 1600);
  CHECK(Draws == 2 && Frames[0] == 0 && Frames[1] == 1);
}

static void ConnectedIdle(void)
{
  Start(50, TRUE);
  In.Charging = FALSE;
  Run(0, 11000);
  CHECK(Draws == 3 && Frames[0] == 2 && Frames[1] == 2 && Frames[2] == 2);
  CHECK(Blanks == 1 && State.NextPowerCheck == T70_CHARGER_NEVER);
  In.Charging = TRUE;
  Run(11000, 12600);
  CHECK(Draws == 5 && Frames[3] == 2 && Frames[4] == 3);
  In.Charging = FALSE;
  Run(12600, 14700);
  CHECK(Draws == 8 && Frames[5] == 2 && Frames[6] == 2 && Frames[7] == 2);
  CHECK(State.NextPowerCheck == T70_CHARGER_NEVER);
}

static void PowerKey(void)
{
  Start(50, TRUE);
  Run(0, 20000);
  In.PowerKeyDown = TRUE;
  Run(20000, 21990);                         // held 1.99 s: still here
  In.Now = 22000;
  T70ChargerStep(&State, &In, &Out);
  CHECK(Out.Action == T70ChargerRestart);
  Run(22010, 22500); // A returned reset must not repeat.
  Start(0, TRUE);
  In.PowerKeyDown = TRUE;
  Run(0, 2200);
  In.Level = 50;
  Run(2200, 2600);
  In.PowerKeyDown = FALSE;
  Run(2600, 2700);
  In.PowerKeyDown = TRUE;
  Run(2700, 4700);
  In.Now = 4700;
  T70ChargerStep(&State, &In, &Out);
  CHECK(Out.Action == T70ChargerRestart);
  Start(T70_CHARGER_LEVEL_UNKNOWN, TRUE);
  In.PowerKeyDown = TRUE;
  Run(0, 2500);
  Start(50, TRUE);
  In.Supply = T70ChargerSupplyUnknown;
  In.PowerKeyDown = TRUE;
  Run(0, 2500);
  In.Now = 2500;
  T70ChargerStep(&State, &In, &Out);
  CHECK(Out.Action == T70ChargerStay);
}

static void RestartVoltage(void)
{
  static const UINT16 Values[] = {0, 3327, 3400, 3450, 3499, 3500, 3501, 4342, 4600, 4601};
  for (unsigned i = 0; i < ARRAY_SIZE(Values); ++i) {
    Start(50, TRUE);
    In.PowerKeyDown = TRUE;
    Run(0, 2000);
    In.Now = 2000;
    In.BatteryMillivolts = Values[i]; // stale positive percentage cannot override low voltage
    T70ChargerStep(&State, &In, &Out);
    CHECK(Out.Action == ((Values[i] >= 3500 && Values[i] <= 4600) ? T70ChargerRestart : T70ChargerStay));
    In.BatteryMillivolts = 3800;
    Run(2010, 2200); // require a fresh key press even after voltage recovers
    In.PowerKeyDown = FALSE;
    Run(2200, 2250);
    In.PowerKeyDown = TRUE;
    Run(2250, 4250);
    In.Now = 4250;
    T70ChargerStep(&State, &In, &Out);
    CHECK(Out.Action == T70ChargerRestart);
  }
}

static void RestartSampling(void)
{
  // Key pressed 370 ms after the regular voltage sample. The last supply
  // poll also predates the decision. A failed or changed reading wins.
  for (unsigned i = 0; i < 5; ++i) {
    Start(50, TRUE);
    In.PowerKeyDown = TRUE;
    Run(370, 2370);
    CHECK(!T70ChargerRestartDue(&State, &In));
    In.Now = 2370;
    In.PowerKeyDown = FALSE;
    CHECK(!T70ChargerRestartDue(&State, &In));
    In.PowerKeyDown = TRUE;
    CHECK(T70ChargerRestartDue(&State, &In));
    if (i == 0) In.Supply = T70ChargerSupplyOffline;
    if (i == 1) In.Supply = T70ChargerSupplyUnknown;
    if (i == 2) In.Level = 0;
    if (i == 3) In.Level = T70_CHARGER_LEVEL_UNKNOWN;
    T70ChargerStep(&State, &In, &Out);
    CHECK(Out.Action == (i == 4 ? T70ChargerRestart : T70ChargerStay));
    CHECK(!T70ChargerRestartDue(&State, &In));
    In.Level = 50;
    In.Supply = T70ChargerSupplyOnline;
    Run(2380, 2500);
  }
}

static void Unplug(void)
{
  Start(50, TRUE);
  Run(0, 20000);
  CHECK(!Out.ScreenOn);
  In.Supply = T70ChargerSupplyOffline;
  Run(20000, 20010);
  CHECK(Out.Draw && Out.ScreenOn && Out.NextWake <= 20000 + 1000);   // shown at once
  Run(20010, 29990);
  CHECK(Blanks == 2);                        // three 1 s images, then dark
  In.Now = 30000;
  T70ChargerStep(&State, &In, &Out);
  CHECK(Out.Action == T70ChargerPowerOff);

  // Plugged back within 10 s: shutdown cancelled, full animation again.
  Start(50, TRUE);
  Run(0, 20000);
  In.Supply = T70ChargerSupplyOffline; Run(20000, 25000);
  unsigned before = Draws;
  In.Supply = T70ChargerSupplyOnline; Run(25000, 25010);
  CHECK(Draws == before + 1 && Frames[before] == 2);
  Run(25010, 40000);
  CHECK(State.NextPowerCheck == T70_CHARGER_NEVER);
}

static void UnreadableSupply(void)
{
  Start(50, TRUE);
  Run(0, 20000);
  In.Supply = T70ChargerSupplyOffline;
  Run(20000, 25000);
  CHECK(State.NextPowerCheck == 30000);
  In.Supply = T70ChargerSupplyUnknown;
  Run(25000, 31000);
  CHECK(State.NextPowerCheck == T70_CHARGER_NEVER);

  // The first new offline sample starts a full delay.
  In.Supply = T70ChargerSupplyOffline;
  Run(31000, 41000);
  CHECK(State.NextPowerCheck == 41000);
  In.Supply = T70ChargerSupplyUnknown;
  Run(41000, 41500);
  CHECK(State.NextPowerCheck == T70_CHARGER_NEVER);

  // A confirmed reconnection restarts the animation after the failed sample.
  In.Supply = T70ChargerSupplyOnline;
  unsigned Before = Draws;
  Run(41500, 41510);
  CHECK(Draws == Before + 1 && Frames[Before] == 2);
}

static void Unknown(void)
{
  Start(T70_CHARGER_LEVEL_UNKNOWN, TRUE);
  Run(0, 5990);
  CHECK(Draws == 3 && Frames[0] == T70_CHARGER_FRAMES && Blanks == 0);
  Run(5990, 6010);
  CHECK(Blanks == 1);
  // The level becomes readable: the next animation uses it.
  In.Level = 85;
  In.PowerKeyDown = TRUE; Run(7000, 7010);
  In.PowerKeyDown = FALSE; Run(7010, 7020);
  CHECK(Frames[Draws - 1] == 4);
}

static void DisplayBecomesReady(void)
{
  Start(50, TRUE);
  Run(0, 20000); // Animation was consumed while GOP/power was unavailable.
  CHECK(!Out.ScreenOn && Draws == 9 && Blanks == 1);
  T70ChargerRequestAnimation(&State, 20000);
  In.Now = 20000;
  T70ChargerStep(&State, &In, &Out);
  CHECK(Out.Draw && Out.Frame == 2 && Out.ScreenOn);
  T70ChargerRequestAnimation(&State, 20010); // The input/UI gate dropped and recovered.
  In.Now = 20010;
  T70ChargerStep(&State, &In, &Out);
  CHECK(Out.Draw && Out.Frame == 2);
  T70ChargerRequestAnimation(&State, 21000); // Delayed retry after Blt failure.
  In.Now = 20020;
  T70ChargerStep(&State, &In, &Out);
  CHECK(!Out.Draw);
  In.Now = 21000;
  T70ChargerStep(&State, &In, &Out);
  CHECK(Out.Draw && Out.Frame == 2);
}

int main(void)
{
  SupplyStatus();
  Levels();
  Charging();
  ConnectedIdle();
  PowerKey();
  RestartSampling();
  RestartVoltage();
  Unplug();
  UnreadableSupply();
  Unknown();
  DisplayBecomesReady();
  printf("ChargerCoreTest: %u checks passed\n", Checks);
  return 0;
}
