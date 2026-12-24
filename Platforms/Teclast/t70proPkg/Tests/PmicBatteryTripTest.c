// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../../../../Silicon/MediaTek/MediaTekPkg/Drivers/MtkUfsPrm/MtkBatteryTrip.h"
#include <stdio.h>
#include <stdlib.h>

#define ROOT       0x019EU
#define ENABLE     0x0C32U
#define STATUS     0x0C4AU
#define RAW_STATUS 0x0C4EU
#define FG_CTRL    0x0D0AU
#define CAR_LOW    0x0D14U
#define CAR_HIGH   0x0D16U
#define THRESHOLD  0x0D20U
#define LOW        0x0040U
#define HIGH       0x0020U
#define PEER       0x0100U

typedef struct {
  UINT16 Enable, Pending, Ctrl, Threshold[4];
  UINT32 Car, Latched, MoveOnEnable;
  UINT16 CrossingOnDisable, LastAck;
  UINT16 FailAddress;
  unsigned FailWrites, Writes, Acks, Delays, LatchReads, StatusReads;
  BOOLEAN ApplyBeforeError, NoLatch;
  BOOLEAN Settled, LowRead;
} PMIC_MOCK;

static const UINT16 Baseline[4] = {0x4123, 0x5678, 0x1357, 0x2468};
static PMIC_MOCK *ActiveMock;
static unsigned Checks;
#define CHECK(Condition) do { \
  ++Checks; \
  if (!(Condition)) { fprintf(stderr, "BAT1 test failed at line %d\n", __LINE__); exit(1); } \
} while (0)

static EFI_STATUS Read(VOID *Context, UINT16 Address, UINT16 *Value)
{
  PMIC_MOCK *Mock = Context;

  switch (Address) {
    case ROOT:
      *Value = (Mock->Enable & Mock->Pending) ? PMIC_BM_PENDING : 0;
      break;
    case ENABLE: *Value = Mock->Enable; break;
    case STATUS: ++Mock->StatusReads; *Value = Mock->Pending & Mock->Enable; break;
    case RAW_STATUS: *Value = Mock->Pending; break;
    case FG_CTRL:
      if (Mock->Ctrl == 1) ++Mock->LatchReads;
      *Value = Mock->Ctrl;
      break;
    case CAR_LOW:
      CHECK(!Mock->LowRead && Mock->Ctrl == 0x8001);
      Mock->LowRead = TRUE;
      *Value = (UINT16)Mock->Latched;
      break;
    case CAR_HIGH:
      CHECK(Mock->LowRead && Mock->Ctrl == 0x8001);
      *Value = (UINT16)(Mock->Latched >> 16);
      break;
    default:
      CHECK(Address >= THRESHOLD && Address <= THRESHOLD+6 && !(Address & 1U));
      *Value = Mock->Threshold[(Address-THRESHOLD)/2];
      break;
  }
  return EFI_SUCCESS;
}

static EFI_STATUS Write(VOID *Context, UINT16 Address, UINT16 Value)
{
  PMIC_MOCK *Mock = Context;
  BOOLEAN Fail = Address == Mock->FailAddress && Mock->FailWrites != 0;

  ++Mock->Writes;
  if (Fail) {
    --Mock->FailWrites;
    if (!Mock->ApplyBeforeError) return EFI_DEVICE_ERROR;
  }
  switch (Address) {
    case ENABLE:
      CHECK(((Mock->Enable ^ Value) & ~(LOW | HIGH)) == 0);
      if ((Value & ~Mock->Enable) & (LOW | HIGH)) {
        CHECK(Mock->Settled);
        if (Mock->MoveOnEnable) Mock->Car = Mock->MoveOnEnable;
      }
      Mock->Pending |= (UINT16)(Mock->Enable & ~Value & Mock->CrossingOnDisable);
      Mock->Enable = Value;
      break;
    case STATUS:
      CHECK(Value != 0 && !(Value & ~(LOW | HIGH)) && !(Mock->Enable & Value));
      ++Mock->Acks;
      Mock->LastAck = Value;
      Mock->Pending &= (UINT16)~Value;
      break;
    case FG_CTRL:
      CHECK(Value == 0 || Value == 1 || Value == 8);
      Mock->Ctrl = Value;
      if (Value == 1) {
        Mock->LowRead = FALSE;
        Mock->Latched = Mock->Car;
        if (!Mock->NoLatch) Mock->Ctrl |= 0x8000;
      }
      break;
    default:
      CHECK(Address >= THRESHOLD && Address <= THRESHOLD+6 && !(Address & 1U));
      CHECK(!(Mock->Enable & (Address < THRESHOLD+4 ? LOW : HIGH)));
      Mock->Threshold[(Address-THRESHOLD)/2] = Value;
      Mock->Settled = FALSE;
      break;
  }
  return Fail ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

UINTN EFIAPI MicroSecondDelay(UINTN MicroSeconds)
{
  ++ActiveMock->Delays;
  CHECK(MicroSeconds >= 1000);
  ActiveMock->Settled = TRUE;
  return MicroSeconds;
}
UINT64 EFIAPI GetPerformanceCounter(VOID) { return 0; }
UINT64 EFIAPI GetPerformanceCounterProperties(UINT64 *Start, UINT64 *End)
{
  *Start = 0;
  *End = MAX_UINT64;
  return 1000000000U;
}
UINT64 EFIAPI GetTimeInNanoSecond(UINT64 Ticks) { return Ticks; }

static EFI_STATUS Call(MTK_PMIC_BATTERY_TRIP_CORE *Core, PMIC_MOCK *Mock,
                       UINT32 Command, MTK_PMIC_BATTERY_TRIP *Data)
{
  const MTK_RTC_IO Io = {Mock, Read, Write};
  ActiveMock = Mock;
  return MtkPmicBatteryTripControl(Core, &Io, Command, Data);
}

static PMIC_MOCK NewMock(VOID)
{
  return (PMIC_MOCK){.Enable=PEER, .Pending=PEER, .Car=0x10000,
                    .Threshold={0x4123, 0x5678, 0x1357, 0x2468}};
}

static UINT32 Bound(const PMIC_MOCK *Mock, unsigned Index)
{
  return ((UINT32)Mock->Threshold[Index+1] << 16) | Mock->Threshold[Index];
}

static VOID CheckRestored(const PMIC_MOCK *Mock)
{
  CHECK(Mock->Enable == PEER && Mock->Pending == PEER && Mock->Ctrl == 0);
  for (UINTN Index = 0; Index < 4; ++Index) CHECK(Mock->Threshold[Index] == Baseline[Index]);
  CHECK(Mock->StatusReads == 0);
}

static VOID ServiceAndReplay(VOID)
{
  MTK_PMIC_BATTERY_TRIP_CORE Core = {0};
  PMIC_MOCK Mock = NewMock();
  MTK_PMIC_BATTERY_TRIP Data = {.Program={0, 10, 300, 0}};
  UINT32 Token, First, Second;
  unsigned Writes;

  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripProgram, &Data) == EFI_SUCCESS);
  Token = Data.Program.Token;
  CHECK(Token && Data.Program.LowMahTenth == 10 && Data.Program.HighMahTenth == 300);
  CHECK(Bound(&Mock, 0) == 65536U-9343U && Bound(&Mock, 2) == 65536U+280306U);
  CHECK(Mock.Enable == (PEER | LOW | HIGH) && Mock.Delays == 1 && Mock.Ctrl == 0);
  Writes = Mock.Writes;
  Data.Program.Token = 0;
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripProgram, &Data) == EFI_SUCCESS);
  CHECK(Data.Program.Token == Token && Mock.Writes == Writes);
  Data = (MTK_PMIC_BATTERY_TRIP){.Program={0, 11, 300, 0}};
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripProgram, &Data) == EFI_ACCESS_DENIED);

  /* The W1C reached the PMIC, but the transport lost completion. Regular
   * status now hides the masked cause. Retry preserves the captured mask
   * and also drains any later trip on the other owned comparator. */
  Mock.Pending |= LOW;
  Mock.Acks = 0;
  Mock.FailAddress = STATUS;
  Mock.FailWrites = 1;
  Mock.ApplyBeforeError = TRUE;
  Data = (MTK_PMIC_BATTERY_TRIP){0};
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripService, &Data) == EFI_DEVICE_ERROR);
  CHECK(Data.Event.Token == 0 && Mock.Enable == (PEER | HIGH) &&
        Mock.Pending == PEER && Mock.Acks == 1 && Mock.LastAck == LOW);
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripRead, &Data) == EFI_SUCCESS);
  CHECK(Data.Event.Causes == MTK_BATTERY_TRIP_LOW && Data.Event.Token == Token);
  First = Data.Event.Generation;
  CHECK(First && Data.Event.Summary == PMIC_BM_PENDING);
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripAcknowledge, &Data) == EFI_NOT_READY);

  Mock.Pending |= HIGH;
  Data = (MTK_PMIC_BATTERY_TRIP){0};
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripService, &Data) == EFI_SUCCESS);
  CHECK(Data.Event.Generation == First && Data.Event.Causes == MTK_BATTERY_TRIP_LOW);
  CHECK(Mock.Enable == PEER && Mock.Pending == PEER && Mock.Acks == 2 && Mock.LastAck == (LOW | HIGH));
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripRelease, &Data) == EFI_NOT_READY);
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripAcknowledge, &Data) == EFI_SUCCESS);
  CHECK(Data.Event.Token == Token && Data.Event.Causes == MTK_BATTERY_TRIP_HIGH &&
        Data.Event.Generation > First);
  Second = Data.Event.Generation;

  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripService, &Data) == EFI_SUCCESS);
  CHECK(Data.Event.Causes == MTK_BATTERY_TRIP_HIGH && Data.Event.Generation == Second);
  CHECK(Mock.Acks == 2 && Mock.Pending == PEER);
  Data.Event.Generation = First;
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripAcknowledge, &Data) == EFI_SUCCESS);
  CHECK(Data.Event.Generation == Second && Data.Event.Causes == MTK_BATTERY_TRIP_HIGH);
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripAcknowledge, &Data) == EFI_SUCCESS);

  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripRelease, &Data) == EFI_SUCCESS);
  CHECK(Data.Event.Token == 0);
  CheckRestored(&Mock);
  Writes = Mock.Writes;
  Data.Event.Token = Token;
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripRelease, &Data) == EFI_SUCCESS);
  CHECK(Mock.Writes == Writes);
}

static VOID LateTripAfterService(VOID)
{
  MTK_PMIC_BATTERY_TRIP_CORE Core = {0};
  PMIC_MOCK Mock = NewMock();
  MTK_PMIC_BATTERY_TRIP Data = {.Program={0, 10, 300, 0}};
  UINT32 First, Token;

  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripProgram, &Data) == EFI_SUCCESS);
  Token = Data.Program.Token;
  Mock.Pending |= LOW;
  Mock.Acks = 0;
  Data = (MTK_PMIC_BATTERY_TRIP){0};
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripService, &Data) == EFI_SUCCESS);
  First = Data.Event.Generation;
  CHECK(First && Data.Event.Causes == MTK_BATTERY_TRIP_LOW && Mock.Acks == 1);

  Mock.Pending |= HIGH;
  Mock.FailAddress = STATUS;
  Mock.FailWrites = 1;
  Mock.ApplyBeforeError = TRUE;
  Data = (MTK_PMIC_BATTERY_TRIP){0};
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripService, &Data) == EFI_DEVICE_ERROR);
  CHECK(Mock.Enable == PEER && Mock.Pending == PEER && Mock.LastAck == HIGH);
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripService, &Data) == EFI_SUCCESS);
  CHECK(Data.Event.Generation == First && Data.Event.Causes == MTK_BATTERY_TRIP_LOW);
  CHECK(Mock.Pending == PEER && Mock.Acks == 3);

  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripAcknowledge, &Data) == EFI_SUCCESS);
  CHECK(Data.Event.Token == Token && Data.Event.Generation > First &&
        Data.Event.Causes == MTK_BATTERY_TRIP_HIGH);
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripAcknowledge, &Data) == EFI_SUCCESS);
  CHECK(Data.Event.Generation == 0 && Mock.Acks == 3);
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripRelease, &Data) == EFI_SUCCESS);
  CheckRestored(&Mock);
}

static VOID CrossingOnDisarm(VOID)
{
  MTK_PMIC_BATTERY_TRIP_CORE Core = {0};
  PMIC_MOCK Mock = NewMock();
  MTK_PMIC_BATTERY_TRIP Data = {.Program={0, 1, 0, 0}};

  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripProgram, &Data) == EFI_SUCCESS);
  Mock.CrossingOnDisable = LOW;
  Mock.Acks = 0;
  Data = (MTK_PMIC_BATTERY_TRIP){.Event={.Token=Data.Program.Token}};
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripRelease, &Data) == EFI_NOT_READY);
  CHECK(!(Mock.Enable & LOW) && Mock.Pending == (PEER | LOW) && Mock.Acks == 0);
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripService, &Data) == EFI_SUCCESS &&
        Data.Event.Causes == MTK_BATTERY_TRIP_LOW && Mock.LastAck == LOW);
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripAcknowledge, &Data) == EFI_SUCCESS);
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripRelease, &Data) == EFI_SUCCESS);
  CheckRestored(&Mock);
}

/* LK or another OS can leave both comparators on and one of them tripped. The
 * stock setters turn an interrupt off before they program it and refuse
 * nothing. A trip of the old threshold is no event of the new lease. */
static VOID InheritedComparators(VOID)
{
  MTK_PMIC_BATTERY_TRIP_CORE Core = {0};
  PMIC_MOCK Mock = NewMock();
  MTK_PMIC_BATTERY_TRIP Data = {.Program={0, 1, 0, 0}};

  Mock.Enable |= LOW | HIGH;
  Mock.Pending |= LOW;
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripProgram, &Data) == EFI_SUCCESS);
  CHECK(Mock.Enable == (PEER | LOW) && Mock.Pending == PEER);
  Data = (MTK_PMIC_BATTERY_TRIP){.Event={.Token=Data.Program.Token}};
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripService, &Data) == EFI_SUCCESS && !Data.Event.Generation);
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripRelease, &Data) == EFI_SUCCESS);
  CheckRestored(&Mock);
}

static VOID FailureAndRecovery(VOID)
{
  MTK_PMIC_BATTERY_TRIP_CORE Core = {0};
  PMIC_MOCK Mock = NewMock();
  MTK_PMIC_BATTERY_TRIP Data = {.Program={0, 1, 0, 0}};
  UINT32 Token;

  Mock.NoLatch = TRUE;
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripProgram, &Data) == EFI_TIMEOUT);
  CHECK(Mock.LatchReads == 1000 && Mock.Ctrl == 0 && Core.Token == 0);
  CheckRestored(&Mock);
  Mock.NoLatch = FALSE;

  /* Fail the second threshold write and its rollback. A read retrieves
   * the retained provisional token, which can retry the restoration. */
  Mock.FailAddress = THRESHOLD+2;
  Mock.FailWrites = 2;
  Mock.ApplyBeforeError = TRUE;
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripProgram, &Data) == EFI_DEVICE_ERROR);
  CHECK(Data.Program.Token == 0 && Core.Token && Core.RestorePending &&
        Mock.Enable == PEER && Mock.Pending == PEER);
  Data = (MTK_PMIC_BATTERY_TRIP){0};
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripRead, &Data) == EFI_SUCCESS &&
        Data.Event.Token == Core.Token && Data.Event.Generation == 0);
  Token = Data.Event.Token;
  Data = (MTK_PMIC_BATTERY_TRIP){.Program={Token, 1, 0, 0}};
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripProgram, &Data) == EFI_SUCCESS &&
        Data.Program.Token == Token && Mock.Enable == (PEER | LOW));
  Data = (MTK_PMIC_BATTERY_TRIP){.Event={.Token=Token}};
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripRelease, &Data) == EFI_SUCCESS);
  CheckRestored(&Mock);

  Data = (MTK_PMIC_BATTERY_TRIP){.Program={0, 1, 0, 0}};
  Mock.Car = 0x80000000U;
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripProgram, &Data) == EFI_NOT_READY);
  CHECK(Data.Program.Token == 0 && Mock.Enable == PEER && Core.Token == 0);
  Mock.Car = 65536U;
  Mock.MoveOnEnable = 64000U;
  CHECK(Call(&Core, &Mock, MtkPmicBatteryTripProgram, &Data) == EFI_NOT_READY);
  CHECK(Data.Program.Token == 0 && Core.Token == 0);
  CheckRestored(&Mock);
}

int main(void)
{
  ServiceAndReplay();
  LateTripAfterService();
  CrossingOnDisarm();
  InheritedComparators();
  FailureAndRecovery();
  printf("MT6366 BAT1 comparator: %u checks passed\n", Checks);
  return 0;
}
