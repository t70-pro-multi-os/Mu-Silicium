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
  In.ChargerOnline = Online;
  Draws = Blanks = 0;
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

static void PowerKey(void)
{
  Start(50, TRUE);
  Run(0, 20000);
  In.PowerKeyDown = TRUE;
  Run(20000, 21990);                         // held 1.99 s: still here
  In.Now = 22000;
  T70ChargerStep(&State, &In, &Out);
  CHECK(Out.Action == T70ChargerRestart);
  // An unreadable level must not keep the tablet in this mode.
  Start(T70_CHARGER_LEVEL_UNKNOWN, TRUE);
  In.PowerKeyDown = TRUE;
  Run(0, 2000);
  In.Now = 2000;
  T70ChargerStep(&State, &In, &Out);
  CHECK(Out.Action == T70ChargerRestart);
}

static void Unplug(void)
{
  Start(50, TRUE);
  Run(0, 20000);
  CHECK(!Out.ScreenOn);
  In.ChargerOnline = FALSE;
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
  In.ChargerOnline = FALSE; Run(20000, 25000);
  unsigned before = Draws;
  In.ChargerOnline = TRUE; Run(25000, 25010);
  CHECK(Draws == before + 1 && Frames[before] == 2);
  Run(25010, 40000);
  CHECK(State.NextPowerCheck == T70_CHARGER_NEVER);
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

int main(void)
{
  Levels();
  Charging();
  PowerKey();
  Unplug();
  Unknown();
  printf("ChargerCoreTest: %u checks passed\n", Checks);
  return 0;
}
