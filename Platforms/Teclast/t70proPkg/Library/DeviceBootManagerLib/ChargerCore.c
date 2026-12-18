// SPDX-License-Identifier: BSD-2-Clause-Patent
// Power-off charging policy, after AOSP system/core/healthd/
// healthd_mode_charger.cpp (ProcessKey, HandlePowerSupplyState,
// UpdateScreenState) with the defaults the stock T70 Pro charger runs with.
#include <Base.h>
#include "ChargerCore.h"

typedef struct {
  UINT8 Min;
  UINT8 Max;
} T70_CHARGER_FRAME;

// AOSP default_animation_frames (battery_scale.png, six frames).
STATIC CONST T70_CHARGER_FRAME mFrames[T70_CHARGER_FRAMES] = {
  { 0, 19 }, { 0, 39 }, { 0, 59 }, { 0, 79 }, { 80, 95 }, { 0, 100 }
};

// Stock gauge profile: DT mtk-gauge battery0-profile-t2 (t0..t5 are the same
// table), 100 rows over 10502 mAh. Open-circuit voltage in mV at 0, 5, ...,
// 100 percent, interpolated between its rows.
STATIC CONST UINT16 mOcvMv[21] = {
  3327, 3677, 3694, 3725, 3749, 3769, 3783, 3795, 3808, 3826, 3848,
  3884, 3929, 3967, 4006, 4050, 4097, 4149, 4203, 4263, 4342
};

T70_CHARGER_SUPPLY
T70ChargerSupplyFromStatus (
  IN BOOLEAN PowerGood,
  IN UINT8   VbusStateCode
  )
{
  if (PowerGood &&
      (VbusStateCode != T70_CHARGER_SC_VBUS_NONE) &&
      (VbusStateCode != T70_CHARGER_SC_VBUS_OTG)) {
    return T70ChargerSupplyOnline;
  }
  if (!PowerGood &&
      ((VbusStateCode == T70_CHARGER_SC_VBUS_NONE) ||
       (VbusStateCode == T70_CHARGER_SC_VBUS_OTG))) {
    return T70ChargerSupplyOffline;
  }
  return T70ChargerSupplyUnknown;
}

UINT8
T70ChargerLevelFromMillivolts (
  IN UINT32 Millivolts
  )
{
  UINTN Index;

  if (Millivolts <= mOcvMv[0]) {
    return 0;
  }
  for (Index = 1; Index < ARRAY_SIZE (mOcvMv); Index++) {
    if (Millivolts < mOcvMv[Index]) {
      return (UINT8)((Index - 1) * 5 +
        ((Millivolts - mOcvMv[Index - 1]) * 5) / (mOcvMv[Index] - mOcvMv[Index - 1]));
    }
  }
  return 100;
}

STATIC VOID
ResetAnimation (T70_CHARGER_STATE *State)
{
  State->CurCycle = 0;
  State->CurFrame = 0;
  State->Run = FALSE;
}

STATIC BOOLEAN
LevelInFrame (UINT8 Level, UINT8 Frame)
{
  return Level >= mFrames[Frame].Min && Level <= mFrames[Frame].Max;
}

STATIC VOID
EarliestWake (INT64 *Wake, INT64 Candidate)
{
  if (*Wake == T70_CHARGER_NEVER || Candidate < *Wake) {
    *Wake = Candidate;
  }
}

VOID
T70ChargerInit (
  OUT T70_CHARGER_STATE *State,
  IN  INT64             Now
  )
{
  ResetAnimation (State);
  State->CurLevel = T70_CHARGER_LEVEL_UNKNOWN;
  State->Level = T70_CHARGER_LEVEL_UNKNOWN;
  // The screen starts blank and the first frame turns it on.
  State->ScreenOn = FALSE;
  State->RestartRequested = FALSE;
  State->ChargerOnline = TRUE;
  State->Charging = FALSE;
  State->NextTransition = Now - 1;
  State->NextPowerCheck = T70_CHARGER_NEVER;
  State->KeyDownAt = T70_CHARGER_NEVER;
  State->Run = TRUE;
}

VOID
T70ChargerRequestAnimation (
  IN OUT T70_CHARGER_STATE *State,
  IN     INT64             Now
  )
{
  ResetAnimation (State);
  State->ScreenOn = FALSE;
  State->NextTransition = Now;
  State->Run = TRUE;
}

BOOLEAN
T70ChargerRestartDue (
  IN CONST T70_CHARGER_STATE *State,
  IN CONST T70_CHARGER_INPUT *Input
  )
{
  return Input->PowerKeyDown && !State->RestartRequested &&
         State->KeyDownAt != T70_CHARGER_NEVER &&
         Input->Now >= State->KeyDownAt + T70_CHARGER_POWER_ON_KEY_MS;
}

VOID
T70ChargerStep (
  IN OUT T70_CHARGER_STATE       *State,
  IN     CONST T70_CHARGER_INPUT *Input,
  OUT    T70_CHARGER_OUTPUT      *Output
  )
{
  INT64  Now;
  UINT32 DisplayMs;
  UINT8  Index;

  Now = Input->Now;
  Output->Action = T70ChargerStay;
  Output->Draw = FALSE;
  Output->Blank = FALSE;
  Output->Frame = 0;
  if (Input->Level <= 100) {
    State->Level = Input->Level;
  }

  // Consume the long press once, even if the firmware reset returns.
  // A low or unreadable sample requires a fresh press after recovery.
  if (Input->PowerKeyDown) {
    if (State->KeyDownAt == T70_CHARGER_NEVER) {
      State->KeyDownAt = Now;
    }
    if (T70ChargerRestartDue (State, Input)) {
      State->RestartRequested = TRUE;
      if (Input->Level > 0 && Input->Level <= 100 &&
          Input->Supply == T70ChargerSupplyOnline &&
          Input->BatteryMillivolts >= T70_CHARGER_RESTART_MIN_MV &&
          Input->BatteryMillivolts <= 4600U) {
        Output->Action = T70ChargerRestart;
        goto Done;
      }
    }
    State->Run = TRUE;
  } else if (State->KeyDownAt != T70_CHARGER_NEVER) {
    State->KeyDownAt = T70_CHARGER_NEVER;
    State->RestartRequested = FALSE;
    State->Run = TRUE;
  }

  // Keep the last known animation state until the charger can classify input.
  if ((Input->Supply == T70ChargerSupplyOnline) || (Input->Supply == T70ChargerSupplyOffline)) {
    BOOLEAN Online = Input->Supply == T70ChargerSupplyOnline;

    BOOLEAN Charging = Online && Input->Charging;
    if (Online != State->ChargerOnline || Charging != State->Charging) {
      State->ChargerOnline = Online;
      State->Charging = Charging;
      State->NextTransition = Now - 1;
      ResetAnimation (State);
      State->Run = TRUE;
    }
  }

  // Only a run of confirmed offline samples can arm and expire shutdown.
  if (Input->Supply != T70ChargerSupplyOffline) {
    State->NextPowerCheck = T70_CHARGER_NEVER;
  } else if (State->NextPowerCheck == T70_CHARGER_NEVER) {
    State->NextPowerCheck = Now + T70_CHARGER_UNPLUGGED_OFF_MS;
  } else if (Now >= State->NextPowerCheck) {
    Output->Action = T70ChargerPowerOff;
    goto Done;
  }

  // UpdateScreenState.
  if (State->Run && Now >= State->NextTransition) {
    if (State->CurCycle == T70_CHARGER_CYCLES) {
      ResetAnimation (State);
      State->NextTransition = T70_CHARGER_NEVER;
      State->ScreenOn = FALSE;
      Output->Blank = TRUE;
      goto Done;
    }
    DisplayMs = T70_CHARGER_FRAME_MS;
    if (State->CurFrame == 0) {
      State->CurLevel = State->Level;
      if (State->CurLevel <= 100) {
        for (Index = 0; Index < T70_CHARGER_FRAMES; Index++) {
          if (LevelInFrame (State->CurLevel, Index)) {
            State->CurFrame = Index;
            break;
          }
        }
        DisplayMs = State->Charging ?
          T70_CHARGER_FRAME_MS * T70_CHARGER_FIRST_REPEATS :
          T70_CHARGER_UNPLUGGED_SHOW_MS / T70_CHARGER_CYCLES;
      }
    }
    State->ScreenOn = TRUE;
    Output->Draw = TRUE;
    if (State->CurLevel > 100) {
      // Level unknown: one image per cycle.
      Output->Frame = T70_CHARGER_FRAMES;
      State->NextTransition = Now + T70_CHARGER_UNKNOWN_MS;
      State->CurCycle++;
      goto Done;
    }
    Output->Frame = State->CurFrame;
    State->NextTransition = Now + DisplayMs;
    if (State->Charging) {
      State->CurFrame++;
      while (State->CurFrame < T70_CHARGER_FRAMES &&
             !LevelInFrame (State->CurLevel, State->CurFrame)) {
        State->CurFrame++;
      }
      if (State->CurFrame >= T70_CHARGER_FRAMES) {
        State->CurCycle++;
        State->CurFrame = 0;
      }
    } else {
      // Not charging: stop after this image instead of mid-animation.
      State->CurFrame = 0;
      State->CurCycle++;
    }
  }

Done:
  Output->ScreenOn = State->ScreenOn;
  Output->NextWake = T70_CHARGER_NEVER;
  if (State->Run && State->NextTransition != T70_CHARGER_NEVER) {
    EarliestWake (&Output->NextWake, State->NextTransition);
  }
  if (State->NextPowerCheck != T70_CHARGER_NEVER) {
    EarliestWake (&Output->NextWake, State->NextPowerCheck);
  }
  if (State->KeyDownAt != T70_CHARGER_NEVER) {
    EarliestWake (&Output->NextWake, State->KeyDownAt + T70_CHARGER_POWER_ON_KEY_MS);
  }
}
