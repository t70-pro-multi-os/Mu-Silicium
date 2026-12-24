// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <Library/MtkHusb311TypecCore.h>

#define TEST_MAX_UPDATES 64U

static unsigned Checks;

#define CHECK(Expression) do { \
  ++Checks; \
  if (!(Expression)) { \
    fprintf(stderr, "%s:%d: check failed: %s\n", \
            __FILE__, __LINE__, #Expression); \
    abort(); \
  } \
} while (0)

typedef struct {
  MTK_HUSB311_U8 Registers[256];
  MTK_HUSB311_TYPEC_GUARDS Guards;
  MTK_HUSB311_TYPEC_STATUS GuardStatus;
  MTK_HUSB311_U8 UpdateRegister[TEST_MAX_UPDATES];
  MTK_HUSB311_U8 UpdateMask[TEST_MAX_UPDATES];
  MTK_HUSB311_U8 UpdateValue[TEST_MAX_UPDATES];
  unsigned UpdateCount;
  MTK_HUSB311_U32 NowMs;
  MTK_HUSB311_U32 AttachAfterMs;
  MTK_HUSB311_U32 CcLookingUntilMs[2];
  MTK_HUSB311_U32 StaleOpenCcAfterMs;
  MTK_HUSB311_U32 TxAlertAfterMs;
  MTK_HUSB311_U32 DelayCalls;
  MTK_HUSB311_U32 FailDelayNumber;
  MTK_HUSB311_U32 ChangeRoleOnDelayNumber;
  MTK_HUSB311_U32 RoleReadCount;
  MTK_HUSB311_U32 MutateRoleReadNumber;
  MTK_HUSB311_U32 FailReadMatchNumber;
  MTK_HUSB311_U32 FailReadMatchCount;
  MTK_HUSB311_U8 FailReadEnabled;
  MTK_HUSB311_U8 FailReadTriggered;
  MTK_HUSB311_U8 FailReadRegister;
  MTK_HUSB311_U8 MutateRoleReadMask;
  MTK_HUSB311_U8 MutateRoleReadValue;
  MTK_HUSB311_U8 ChangeRoleOnDelayMask;
  MTK_HUSB311_U8 ChangeRoleOnDelayValue;
  MTK_HUSB311_U8 ToggleTxAlertEnabled;
  MTK_HUSB311_U8 ToggleTxAlertState;
  MTK_HUSB311_U32 ToggleTxAlertAfterMs;
  MTK_HUSB311_U8 AttachPin;
  MTK_HUSB311_U8 TxAlert;
  unsigned FailUpdateNumber;
  unsigned IgnoreUpdateNumber;
  unsigned IgnoreOpenWrites;
  unsigned PartialOpenWrites;
  unsigned DropCombinedSourcePulls;
  unsigned IgnoreSourceWrites;
  unsigned VbusOnUpdateNumber;
  unsigned VbusOnDelay;
  MTK_HUSB311_U8 ApplyFailedUpdate;
  MTK_HUSB311_U8 VendorAfterAck;
  MTK_HUSB311_U8 AlertAfterAck;
  MTK_HUSB311_U8 VbusOnAfterAck;
  /* Power-up model: TCPC still initialising for this many delays, a fault
   * that does not clear, and the commands received. */
  MTK_HUSB311_U32 UninitDelays;
  MTK_HUSB311_U8 StickyFault;
  unsigned CommandWrites;
  MTK_HUSB311_U8 LastCommand;
  /* VCONN partner model: Ra on this pin while it presents Rp, and VCONN
   * that trips the over-current fault as soon as it is turned on. */
  MTK_HUSB311_U8 RaPin;
  MTK_HUSB311_U8 VconnOverload;
  /* Source model: its Rp, as a sink reads it (1 default, 2 1.5 A, 3 3.0 A),
   * on this pin while the pin presents Rd. */
  MTK_HUSB311_U8 SourcePin;
  MTK_HUSB311_U8 SourceLevel;
} FAKE_TCPC;

static MTK_HUSB311_TYPEC_STATUS
FakeReadRegisters(
  void *Context,
  MTK_HUSB311_U8 FirstRegister,
  MTK_HUSB311_U8 Length,
  MTK_HUSB311_U8 *Bytes
  )
{
  FAKE_TCPC *Fake;
  unsigned Index;
  MTK_HUSB311_U8 CcStatus;

  Fake = (FAKE_TCPC *)Context;
  CHECK(Fake != 0 && Bytes != 0 && Length != 0U);
  CHECK(((unsigned)FirstRegister + Length) <= sizeof(Fake->Registers));
  if ((unsigned)MTK_HUSB311_TYPEC_REG_ROLE_CONTROL >=
      (unsigned)FirstRegister &&
      (unsigned)MTK_HUSB311_TYPEC_REG_ROLE_CONTROL <
        ((unsigned)FirstRegister + (unsigned)Length)) {
    ++Fake->RoleReadCount;
    if (Fake->MutateRoleReadNumber == Fake->RoleReadCount) {
      Fake->Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] =
        (MTK_HUSB311_U8)(
          (Fake->Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] &
           (MTK_HUSB311_U8)~Fake->MutateRoleReadMask) |
          (Fake->MutateRoleReadValue & Fake->MutateRoleReadMask));
    }
  }
  if (Fake->FailReadEnabled && !Fake->FailReadTriggered &&
      ((unsigned)Fake->FailReadRegister >= (unsigned)FirstRegister) &&
      ((unsigned)Fake->FailReadRegister <
       ((unsigned)FirstRegister + (unsigned)Length))) {
    ++Fake->FailReadMatchCount;
    if ((Fake->FailReadMatchNumber == 0U) ||
        (Fake->FailReadMatchCount == Fake->FailReadMatchNumber)) {
      Fake->FailReadTriggered = 1U;
      return MtkHusb311TypecIoError;
    }
  }
  if ((FirstRegister == MTK_HUSB311_TYPEC_REG_CC_STATUS) && (Length == 1U)) {
    unsigned Open = (Fake->Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] &
        MTK_HUSB311_TYPEC_ROLE_CC_MASK) == MTK_HUSB311_TYPEC_ROLE_OPEN_FIELDS;
    if (Fake->NowMs < Fake->CcLookingUntilMs[Open]) {
      CcStatus = 0x20U;
    } else if ((Fake->SourcePin != MTK_HUSB311_TYPEC_CC_PIN_NONE) &&
               (((Fake->Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] >>
                  ((Fake->SourcePin - 1U) * 2U)) & 3U) == MTK_HUSB311_TYPEC_CC_RD)) {
      CcStatus = (MTK_HUSB311_U8)(Fake->SourceLevel << ((Fake->SourcePin - 1U) * 2U));
    } else if (Open) {
      CcStatus = ((Fake->StaleOpenCcAfterMs != 0U) &&
                  (Fake->NowMs >= Fake->StaleOpenCcAfterMs)) ?
                 MTK_HUSB311_TYPEC_CC_RD : 0U;
    } else if ((Fake->AttachPin != MTK_HUSB311_TYPEC_CC_PIN_NONE) &&
               (Fake->NowMs >= Fake->AttachAfterMs)) {
      CcStatus = (Fake->AttachPin == MTK_HUSB311_TYPEC_CC_PIN_1) ?
        MTK_HUSB311_TYPEC_CC_RD :
        (Fake->AttachPin == MTK_HUSB311_TYPEC_CC_PIN_2) ?
        (MTK_HUSB311_U8)(MTK_HUSB311_TYPEC_CC_RD << 2) :
        (MTK_HUSB311_U8)(MTK_HUSB311_TYPEC_CC_RD | (MTK_HUSB311_TYPEC_CC_RD << 2));
    } else {
      CcStatus = 0U;
    }
    /* Ra on a pin that presents Rp; RaPin 3 is both pins. */
    for (Index = 1U; !Open && Index <= 2U; ++Index) {
      if (((Fake->RaPin == Index) || (Fake->RaPin == 3U)) &&
          (Fake->NowMs >= Fake->AttachAfterMs) &&
          (((Fake->Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] >>
             ((Index - 1U) * 2U)) & 3U) == 1U)) {
        CcStatus |= (MTK_HUSB311_U8)(MTK_HUSB311_TYPEC_CC_RA << ((Index - 1U) * 2U));
      }
    }
    Bytes[0] = CcStatus;
    return MtkHusb311TypecSuccess;
  }
  for (Index = 0U; Index < Length; ++Index) {
    Bytes[Index] = Fake->Registers[(unsigned)FirstRegister + Index];
  }
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
FakeUpdateRegister(
  void *Context,
  MTK_HUSB311_U8 Register,
  MTK_HUSB311_U8 Mask,
  MTK_HUSB311_U8 Value
  )
{
  FAKE_TCPC *Fake;
  unsigned Index;

  Fake = (FAKE_TCPC *)Context;
  CHECK(Fake != 0);
  CHECK(Fake->UpdateCount < TEST_MAX_UPDATES);
  Index = Fake->UpdateCount++;
  Fake->UpdateRegister[Index] = Register;
  Fake->UpdateMask[Index] = Mask;
  Fake->UpdateValue[Index] = Value;
  if ((Fake->FailUpdateNumber == Fake->UpdateCount) &&
      !Fake->ApplyFailedUpdate) {
    return MtkHusb311TypecIoError;
  }
  if ((Fake->IgnoreUpdateNumber == Fake->UpdateCount) ||
      (Fake->IgnoreOpenWrites && (Register == 0x1aU) && (Value == 0x2fU))) {
    return MtkHusb311TypecSuccess;
  }
  if (Fake->PartialOpenWrites != 0U && Register == 0x1aU && Value == 0x2fU) {
    --Fake->PartialOpenWrites;
    Mask &= MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK;
  }
  if (Register == MTK_HUSB311_TYPEC_REG_ROLE_CONTROL &&
      Value == MTK_HUSB311_TYPEC_ROLE_SOURCE_RP_DFT) {
    if (Fake->IgnoreSourceWrites) {
      return MtkHusb311TypecSuccess;
    }
    const MTK_HUSB311_U8 Changed = (Fake->Registers[Register] ^ Value) & Mask;
    if (Fake->DropCombinedSourcePulls &&
        (Changed & MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK) &&
        (Changed & MTK_HUSB311_TYPEC_ROLE_CC_MASK)) {
      Mask &= MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK;
    }
  }
  if (Mask == 0xFFU &&
      (Register == MTK_HUSB311_TYPEC_REG_ALERT ||
       Register == MTK_HUSB311_TYPEC_REG_ALERT_HIGH ||
       Register == MTK_HUSB311_TYPEC_REG_FAULT_STATUS ||
       Register == MTK_HUSB311_TYPEC_REG_VENDOR_ALERT)) {
    /* Write one to clear, as power-up uses these. */
    CHECK(Value != 0U);
    if (!(Register == MTK_HUSB311_TYPEC_REG_FAULT_STATUS && Fake->StickyFault)) {
      Fake->Registers[Register] &= (MTK_HUSB311_U8)~Value;
    }
    return MtkHusb311TypecSuccess;
  }
  if (Register == MTK_HUSB311_TYPEC_REG_COMMAND) {
    CHECK(Mask == 0xFFU);
    ++Fake->CommandWrites;
    Fake->LastCommand = Value;
    if (Value == MTK_HUSB311_TYPEC_CMD_ENABLE_VBUS_DETECT) {
      Fake->Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] |=
        MTK_HUSB311_TYPEC_POWER_VBUS_DETECT_MASK;
    }
    return MtkHusb311TypecSuccess;
  }
  if ((Register == MTK_HUSB311_TYPEC_REG_FAULT_STATUS) && (Mask != 0xFFU)) {
    /* The VCONN over-current clear, or at run time the faults just read. */
    CHECK(Value == Mask && Value != 0U && (Value & (MTK_HUSB311_U8)~Fake->Registers[Register]) == 0U);
    if (!Fake->StickyFault) {
      Fake->Registers[Register] &= (MTK_HUSB311_U8)~Value;
    }
    return MtkHusb311TypecSuccess;
  }
  if (Register == MTK_HUSB311_TYPEC_REG_ALERT_HIGH) {
    CHECK(Mask == 0x02U && Value == Mask);
    Fake->Registers[Register] &= (MTK_HUSB311_U8)~Value;
    return MtkHusb311TypecSuccess;
  }
  if (Register == MTK_HUSB311_TYPEC_REG_VENDOR_ALERT) {
    CHECK(Mask == Value && Value != 0U && (Value & (MTK_HUSB311_U8)~Fake->Registers[Register]) == 0U);
    Fake->Registers[Register] = (MTK_HUSB311_U8)(
      (Fake->Registers[Register] & (MTK_HUSB311_U8)~Value) | Fake->VendorAfterAck);
    Fake->Registers[MTK_HUSB311_TYPEC_REG_ALERT] |= Fake->AlertAfterAck;
    if (Fake->VbusOnAfterAck) {
      Fake->Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] |= 4U;
      Fake->Registers[MTK_HUSB311_TYPEC_REG_VENDOR_STATUS] &= (MTK_HUSB311_U8)~2U;
      Fake->Guards.ScBoostEnabled = 1U;
      Fake->Guards.HusbVbusSafe0V = 0U;
    }
  } else {
    Fake->Registers[Register] = (MTK_HUSB311_U8)(
      (Fake->Registers[Register] & (MTK_HUSB311_U8)~Mask) | (Value & Mask));
    if ((Register == MTK_HUSB311_TYPEC_REG_POWER_CONTROL) && Fake->VconnOverload &&
        (Fake->Registers[Register] & MTK_HUSB311_TYPEC_POWER_VCONN_MASK)) {
      Fake->Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] |= MTK_HUSB311_TYPEC_FAULT_VCONN_OC_MASK;
    }
  }
  if (Fake->VbusOnUpdateNumber == Fake->UpdateCount) {
    Fake->Guards.HusbVbusSafe0V = 0U;
    Fake->Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] |= 4U;
    Fake->Registers[MTK_HUSB311_TYPEC_REG_VENDOR_STATUS] &= (MTK_HUSB311_U8)~2U;
  }
  if (Fake->FailUpdateNumber == Fake->UpdateCount) {
    return MtkHusb311TypecIoError;
  }
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
FakeDelayMs(
  void *Context,
  MTK_HUSB311_U32 Milliseconds
  )
{
  FAKE_TCPC *Fake;

  Fake = (FAKE_TCPC *)Context;
  CHECK(Fake != 0);
  ++Fake->DelayCalls;
  if (Fake->FailDelayNumber == Fake->DelayCalls) {
    return MtkHusb311TypecIoError;
  }
  Fake->NowMs += Milliseconds;
  if (Fake->UninitDelays != 0U && --Fake->UninitDelays == 0U) {
    Fake->Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] &=
      (MTK_HUSB311_U8)~MTK_HUSB311_TYPEC_POWER_UNINIT_MASK;
  }
  if (Fake->VbusOnDelay == Fake->DelayCalls) {
    Fake->Guards.HusbVbusSafe0V = 0U;
    Fake->Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] |= 4U;
    Fake->Registers[MTK_HUSB311_TYPEC_REG_VENDOR_STATUS] &= (MTK_HUSB311_U8)~2U;
  }
  if (Fake->ChangeRoleOnDelayNumber == Fake->DelayCalls) {
    Fake->Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] =
      (MTK_HUSB311_U8)(
        (Fake->Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] &
         (MTK_HUSB311_U8)~Fake->ChangeRoleOnDelayMask) |
        (Fake->ChangeRoleOnDelayValue & Fake->ChangeRoleOnDelayMask));
  }
  if (Fake->ToggleTxAlertEnabled &&
      (Fake->NowMs >= Fake->ToggleTxAlertAfterMs)) {
    Fake->ToggleTxAlertState = (MTK_HUSB311_U8)(
      Fake->ToggleTxAlertState == 0U ? 1U : 0U);
    Fake->Registers[MTK_HUSB311_TYPEC_REG_ALERT] =
      Fake->ToggleTxAlertState != 0U ? 0x10U : 0x20U;
  }
  if ((Fake->TxAlertAfterMs != 0U) &&
      (Fake->NowMs >= Fake->TxAlertAfterMs)) {
    Fake->Registers[MTK_HUSB311_TYPEC_REG_ALERT] =
      (MTK_HUSB311_U8)(Fake->Registers[MTK_HUSB311_TYPEC_REG_ALERT] |
                       Fake->TxAlert);
  }
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
FakeReadGuards(
  void *Context,
  MTK_HUSB311_TYPEC_GUARDS *Guards
  )
{
  FAKE_TCPC *Fake;

  Fake = (FAKE_TCPC *)Context;
  CHECK(Fake != 0 && Guards != 0);
  if (Fake->GuardStatus != MtkHusb311TypecSuccess) return Fake->GuardStatus;
  *Guards = Fake->Guards;
  return MtkHusb311TypecSuccess;
}

static void
InitializeFake(
  FAKE_TCPC *Fake,
  MTK_HUSB311_TYPEC_CORE *Core
  )
{
  MTK_HUSB311_TYPEC_IO Io;

  memset(Fake, 0, sizeof(*Fake));
  memset(Core, 0, sizeof(*Core));
  Fake->Registers[0x00U] = 0x99U;
  Fake->Registers[0x01U] = 0x2EU;
  Fake->Registers[0x02U] = 0x11U;
  Fake->Registers[0x03U] = 0x03U;
  Fake->Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = 0x52U;
  Fake->Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] = 0x07U;
  Fake->Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] = 0x06U;
  Fake->Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] = 0x00U;
  Fake->Registers[MTK_HUSB311_TYPEC_REG_VENDOR_STATUS] = 0x02U;
  Fake->Guards.PowerBusLeaseHeld = 1U;
  Fake->Guards.TcpcInitialized = 1U;
  Fake->Guards.CcDetectionEnabled = 1U;
  Fake->Guards.HusbVbusSafe0V = 1U;
  Fake->Guards.MusbControllerIdle = 1U;
  Io.Context = Fake;
  Io.ReadRegisters = FakeReadRegisters;
  Io.UpdateRegister = FakeUpdateRegister;
  Io.DelayMs = FakeDelayMs;
  Io.ReadGuards = FakeReadGuards;
  CHECK(MtkHusb311TypecInitialize(Core, &Io) == MtkHusb311TypecSuccess);
}

static void
CheckUpdate(
  const FAKE_TCPC *Fake,
  unsigned Index,
  MTK_HUSB311_U8 Register
  )
{
  CHECK(Index < Fake->UpdateCount);
  CHECK(Fake->UpdateRegister[Index] == Register);
}

static void
CheckAcquireAndRelease(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  MTK_HUSB311_TOKEN Stale;

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.AttachAfterMs = 100U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecSuccess);
  CHECK(Token != 0U && MtkHusb311TypecTokenActive(&Core, Token));
  CHECK(Fake.NowMs >= (MTK_HUSB311_TYPEC_TX_QUIESCENCE_MS +
                       MTK_HUSB311_TYPEC_ATTACH_DEBOUNCE_MS));
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x05U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x0FU);
  CHECK(Core.AttachedCcPin == MTK_HUSB311_TYPEC_CC_PIN_1);
  CHECK(Core.TxResultBaseline == 0U);
  CheckUpdate(&Fake, 0U, MTK_HUSB311_TYPEC_REG_RX_DETECT);
  CheckUpdate(&Fake, 1U, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL);
  CheckUpdate(&Fake, 2U, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL);
  CheckUpdate(&Fake, 3U, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL);
  CheckUpdate(&Fake, 4U, MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER);

  Fake.Guards.ScBoostEnabled = 1U;
  Fake.Guards.HusbVbusSafe0V = 0U;
  Fake.Guards.MusbDevCtl = MTK_HUSB311_TYPEC_MUSB_SESSION_MASK;
  Fake.Guards.MusbControllerIdle = 0U;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] = 0x04U;
  CHECK(MtkHusb311TypecValidateSource(&Core, Token) ==
        MtkHusb311TypecSuccess);
  Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] |=
    MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK;
  CHECK(MtkHusb311TypecValidateSource(&Core, Token) ==
        MtkHusb311TypecConflict);
  Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] &=
    (MTK_HUSB311_U8)~MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT] = 0x20U;
  CHECK(MtkHusb311TypecValidateSource(&Core, Token) ==
        MtkHusb311TypecConflict);
  Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT] = 0U;

  Fake.Guards.ScBoostEnabled = 0U;
  Fake.Guards.HusbVbusSafe0V = 1U;
  Fake.Guards.MusbDevCtl = 0U;
  Fake.Guards.MusbControllerIdle = 1U;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] = 0x00U;
  Stale = Token + 1U;
  CHECK(MtkHusb311TypecReleaseSource(&Core, Stale) ==
        MtkHusb311TypecStaleToken);
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) ==
        MtkHusb311TypecSuccess);
  CHECK(!MtkHusb311TypecTokenActive(&Core, Token));
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
  CHECK(Fake.UpdateRegister[5U] == MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER);
  CHECK(Fake.UpdateRegister[6U] == MTK_HUSB311_TYPEC_REG_ROLE_CONTROL);
  CHECK(Fake.UpdateRegister[7U] == MTK_HUSB311_TYPEC_REG_ROLE_CONTROL);
  CHECK(Fake.UpdateRegister[8U] == MTK_HUSB311_TYPEC_REG_RX_DETECT);
}

static void
CheckRejectsUnsafeInputs(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  unsigned Case;

  for (Case = 0U; Case < 6U; ++Case) {
    InitializeFake(&Fake, &Core);
    if (Case == 0U) Fake.Guards.PowerBusLeaseHeld = 0U;
    if (Case == 1U) Fake.Guards.TcpcInitialized = 0U;
    if (Case == 2U) Fake.Guards.CcDetectionEnabled = 0U;
    if (Case == 3U) Fake.Guards.ScBoostEnabled = 1U;
    if (Case == 4U) Fake.Guards.MusbDevCtl =
                      MTK_HUSB311_TYPEC_MUSB_SESSION_MASK;
    if (Case == 5U) Fake.Guards.MusbControllerIdle = 0U;
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
          MtkHusb311TypecNotReady);
    CHECK(Fake.UpdateCount == 0U);
    CHECK(Core.State == MtkHusb311TypecStateIdle);
  }

  for (Case = 0U; Case < 8U; ++Case) {
    InitializeFake(&Fake, &Core);
    if (Case == 0U) Fake.Guards.HusbVbusSafe0V = 0U;
    if (Case == 1U) Fake.Registers[0x00U] = 0U;
    if (Case == 2U) Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] =
                      MTK_HUSB311_TYPEC_TCPC_BIST_MASK;
    if (Case == 3U) Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] =
                      MTK_HUSB311_TYPEC_POWER_VCONN_MASK;
    if (Case == 4U) Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] = 1U;
    if (Case == 5U) Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT] = 0x04U;
    if (Case == 6U) Fake.Registers[MTK_HUSB311_TYPEC_REG_VENDOR_ALERT] = 1U;
    if (Case == 7U) Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] =
                      0xD2U;
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) !=
          MtkHusb311TypecSuccess);
    CHECK(Fake.UpdateCount == 0U);
    CHECK(Core.State == MtkHusb311TypecStateIdle);
  }
}

static int
PowerUpTouched(const FAKE_TCPC *Fake, MTK_HUSB311_U8 Register)
{
  unsigned Index;

  for (Index = 0U; Index < Fake->UpdateCount; ++Index) {
    if (Fake->UpdateRegister[Index] == Register) return 1;
  }
  return 0;
}

static void
CheckPowerUp(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  unsigned Case;
  unsigned Fail;

  /* Parked by the stock shutdown: front end and VBUS detection off, TCPC
   * still initialising, plus each state the probe rejects. Power-up gives
   * the stock running state, after which the probe sources the sink. */
  for (Case = 0U; Case < 7U; ++Case) {
    InitializeFake(&Fake, &Core);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_BMC_CTRL] = 0U;
    Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] = 0x3AU;
    Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] = 0x40U;
    Fake.UninitDelays = 2U;
    if (Case == 0U || Case == 6U) Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] =
                                    MTK_HUSB311_TYPEC_TCPC_BIST_MASK | 0x01U;
    if (Case == 1U || Case == 6U) Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] =
                                    MTK_HUSB311_TYPEC_POWER_VCONN_MASK | 0x60U;
    if (Case == 2U || Case == 6U) Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] = 0x80U;
    if (Case == 3U || Case == 6U) {
      Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT] = 0x04U;
      Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT_HIGH] = 0x02U;
    }
    if (Case == 4U || Case == 6U) Fake.Registers[MTK_HUSB311_TYPEC_REG_VENDOR_ALERT] = 0x23U;
    CHECK(MtkHusb311TypecPowerUp(&Core) == MtkHusb311TypecSuccess);
    CHECK(Core.PowerUpStep == 9U && Core.PowerUpStatus == MtkHusb311TypecSuccess);
    CHECK(Core.PowerUpEntryPower == 0x40U);
    CHECK(Core.PowerUpEntryFault == ((Case == 2U || Case == 6U) ? 0x80U : 0U));
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_BMC_CTRL] == MTK_HUSB311_TYPEC_BMC_RUN);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] == MTK_HUSB311_TYPEC_IDLE_RUN);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_TTCPC_FILTER] == MTK_HUSB311_TYPEC_TTCPC_FILTER_RUN);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_VCONN_CLIMITEN] == MTK_HUSB311_TYPEC_VCONN_CLIMIT_RUN);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] ==
          ((Case == 1U || Case == 6U) ? 0x60U : 0U));
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] ==
          ((Case == 0U || Case == 6U) ? 0x01U : 0U));
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] == 0U);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT] == 0U &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT_HIGH] == 0U &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_VENDOR_ALERT] == 0U);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] ==
          MTK_HUSB311_TYPEC_POWER_VBUS_DETECT_MASK);
    CHECK(Fake.CommandWrites == 1U &&
          Fake.LastCommand == MTK_HUSB311_TYPEC_CMD_ENABLE_VBUS_DETECT);
    CHECK(Fake.DelayCalls == 2U);
    CHECK(!PowerUpTouched(&Fake, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL) &&
          !PowerUpTouched(&Fake, MTK_HUSB311_TYPEC_REG_RX_DETECT) &&
          !PowerUpTouched(&Fake, MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER));
    Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_2;
    Fake.AttachAfterMs = Fake.NowMs + 50U;
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
    CHECK(Core.AttachedCcPin == MTK_HUSB311_TYPEC_CC_PIN_2);
    /* Power-up is not allowed while the source is owned. */
    Fail = Fake.UpdateCount;
    CHECK(MtkHusb311TypecPowerUp(&Core) == MtkHusb311TypecBusy && Fake.UpdateCount == Fail);
  }

  /* A running chip: the run values are written again, nothing else. */
  InitializeFake(&Fake, &Core);
  Fake.Registers[MTK_HUSB311_TYPEC_REG_BMC_CTRL] = MTK_HUSB311_TYPEC_BMC_RUN;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] = MTK_HUSB311_TYPEC_IDLE_RUN;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] = MTK_HUSB311_TYPEC_POWER_VBUS_DETECT_MASK;
  CHECK(MtkHusb311TypecPowerUp(&Core) == MtkHusb311TypecSuccess);
  CHECK(Fake.UpdateCount == 6U && Fake.CommandWrites == 0U && Fake.DelayCalls == 0U);
  CHECK(Core.PowerUpEntryPower == MTK_HUSB311_TYPEC_POWER_VBUS_DETECT_MASK &&
        Core.PowerUpEntryFault == 0U);
  CHECK(MtkHusb311TypecPowerUp(&Core) == MtkHusb311TypecSuccess && Fake.UpdateCount == 12U);

  /* A fault that stays: stop at the fault, report it, clear nothing after. */
  InitializeFake(&Fake, &Core);
  Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] = 0x01U;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT_HIGH] = 0x02U;
  Fake.StickyFault = 1U;
  CHECK(MtkHusb311TypecPowerUp(&Core) == MtkHusb311TypecNotReady);
  CHECK(Core.PowerUpStep == 6U && Core.PowerUpStatus == MtkHusb311TypecNotReady);
  CHECK(Core.Diagnostic.Register == MTK_HUSB311_TYPEC_REG_FAULT_STATUS &&
        Core.Diagnostic.Value == 0x01U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT_HIGH] == 0x02U);
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) != MtkHusb311TypecSuccess);

  /* VBUS detection never reports on: a bounded wait, then NotReady. */
  InitializeFake(&Fake, &Core);
  Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] = 0x40U;
  Fake.UninitDelays = 1000U;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] = 0x80U;
  CHECK(MtkHusb311TypecPowerUp(&Core) == MtkHusb311TypecNotReady);
  CHECK(Core.PowerUpStep == 5U && Fake.DelayCalls == MTK_HUSB311_TYPEC_POWER_UP_POLLS);
  CHECK(Fake.NowMs == MTK_HUSB311_TYPEC_POWER_UP_POLLS * MTK_HUSB311_TYPEC_POWER_UP_POLL_MS);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] == 0x80U);

  /* Not a HUSB311: nothing is written. */
  InitializeFake(&Fake, &Core);
  Fake.Registers[0x02U] = 0x12U;
  CHECK(MtkHusb311TypecPowerUp(&Core) != MtkHusb311TypecSuccess);
  CHECK(Core.PowerUpStep == 1U && Fake.UpdateCount == 0U);

  /* Every write can fail: the failure is reported and nothing follows it. */
  for (Fail = 1U; Fail <= 6U; ++Fail) {
    InitializeFake(&Fake, &Core);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] = 0x00U;
    Fake.FailUpdateNumber = Fail;
    CHECK(MtkHusb311TypecPowerUp(&Core) == MtkHusb311TypecIoError);
    CHECK(Core.PowerUpStatus == MtkHusb311TypecIoError && Fake.UpdateCount == Fail);
    CHECK(Core.PowerUpStep == (Fail <= 4U ? 2U : 3U));
  }
  CHECK(MtkHusb311TypecPowerUp(0) == MtkHusb311TypecInvalid);
}

static void
CheckTxCompletionQuarantineAndRecovery(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.AttachAfterMs = 100U;
  Fake.TxAlertAfterMs = 10U;
  Fake.TxAlert = 0x10U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecNotReady);
  CHECK(Token == 0U);
  CHECK(Core.State == MtkHusb311TypecStateIdle);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
}

static void
CheckNoAttachAndReverseCleanup(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;

  InitializeFake(&Fake, &Core);
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecTimeout);
  CHECK(Token == 0U);
  CHECK(Core.State == MtkHusb311TypecStateIdle);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
  CHECK(Fake.UpdateRegister[0U] == MTK_HUSB311_TYPEC_REG_RX_DETECT);
  CHECK(Fake.UpdateRegister[1U] == MTK_HUSB311_TYPEC_REG_ROLE_CONTROL);
  CHECK(Fake.UpdateRegister[2U] == MTK_HUSB311_TYPEC_REG_ROLE_CONTROL);
  CHECK(Fake.UpdateRegister[3U] == MTK_HUSB311_TYPEC_REG_ROLE_CONTROL);
  CHECK(Fake.UpdateRegister[4U] == MTK_HUSB311_TYPEC_REG_ROLE_CONTROL);
  CHECK(Fake.UpdateRegister[5U] == MTK_HUSB311_TYPEC_REG_ROLE_CONTROL);
  CHECK(Fake.UpdateRegister[6U] == MTK_HUSB311_TYPEC_REG_RX_DETECT);
}

static void
CheckWriteFailureSideEffects(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;

  InitializeFake(&Fake, &Core);
  Fake.FailUpdateNumber = 1U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecIoError);
  CHECK(Core.State == MtkHusb311TypecStateIdle);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);

  InitializeFake(&Fake, &Core);
  Fake.FailUpdateNumber = 1U;
  Fake.ApplyFailedUpdate = 1U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecIoError);
  CHECK(Core.State == MtkHusb311TypecStateIdle);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_2;
  Fake.AttachAfterMs = 100U;
  Fake.FailUpdateNumber = 5U;
  Fake.ApplyFailedUpdate = 1U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecIoError);
  CHECK(Core.State == MtkHusb311TypecStateIdle);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
}

static void
CheckReadAndDelayFailures(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;

  InitializeFake(&Fake, &Core);
  Fake.FailReadEnabled = 1U;
  Fake.FailReadRegister = MTK_HUSB311_TYPEC_REG_CC_STATUS;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecIoError);
  CHECK(Fake.FailReadTriggered != 0U);
  CHECK(Core.State == MtkHusb311TypecStateIdle);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);

  InitializeFake(&Fake, &Core);
  Fake.FailDelayNumber = 1U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecIoError);
  CHECK(Fake.DelayCalls > 1U);
  CHECK(Core.State == MtkHusb311TypecStateIdle);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
}

static void
CheckChangingTxResultHasBoundedQuarantine(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;

  InitializeFake(&Fake, &Core);
  Fake.ToggleTxAlertEnabled = 1U;
  Fake.ToggleTxAlertAfterMs = MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecQuarantined);
  CHECK(Token == 0U);
  CHECK(Core.State == MtkHusb311TypecStateQuarantined);
  CHECK(Core.LastError == MtkHusb311TypecTimeout);
  CHECK(Core.OwnedFields != 0U);
  CHECK(Fake.NowMs >= MTK_HUSB311_TYPEC_TX_QUIESCENCE_TIMEOUT_MS);
  CHECK(Fake.NowMs <= (MTK_HUSB311_TYPEC_TX_QUIESCENCE_TIMEOUT_MS +
                       2U * MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS));
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0U);
  CHECK((Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] &
         (MTK_HUSB311_TYPEC_ROLE_DRP_MASK |
          MTK_HUSB311_TYPEC_ROLE_CC_MASK)) ==
        MTK_HUSB311_TYPEC_ROLE_OPEN_FIELDS);
}

static void
CheckRoleDriftDuringOpenWait(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;

  InitializeFake(&Fake, &Core);
  Fake.ChangeRoleOnDelayNumber = 1U;
  Fake.ChangeRoleOnDelayMask = MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK;
  Fake.ChangeRoleOnDelayValue = MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecQuarantined);
  CHECK(Token == 0U);
  CHECK(Core.State == MtkHusb311TypecStateQuarantined);
  CHECK(Core.ConflictActive != 0U);
  CHECK((Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] &
         MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK) != 0U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0U);

  Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] &=
    (MTK_HUSB311_U8)~MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK;
  CHECK(MtkHusb311TypecRetryCleanup(&Core) == MtkHusb311TypecSuccess);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
}

static void
CheckRoleDriftAfterOpenWait(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  MTK_HUSB311_U8 ExpectedOpenRole;

  InitializeFake(&Fake, &Core);
  Fake.MutateRoleReadNumber = 24U;
  Fake.MutateRoleReadMask = MTK_HUSB311_TYPEC_ROLE_DRP_MASK;
  Fake.MutateRoleReadValue = MTK_HUSB311_TYPEC_ROLE_DRP_MASK;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecQuarantined);
  CHECK(Token == 0U);
  CHECK(Core.State == MtkHusb311TypecStateQuarantined);
  CHECK(Core.ConflictActive != 0U);
  CHECK(Fake.UpdateCount == 2U);
  CHECK((Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] &
         MTK_HUSB311_TYPEC_ROLE_DRP_MASK) != 0U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0U);

  ExpectedOpenRole = Core.ExpectedRoleControl;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = ExpectedOpenRole;
  CHECK(MtkHusb311TypecRetryCleanup(&Core) == MtkHusb311TypecSuccess);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
}

static void
CheckApplyUpdateReadbackAndOwnership(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  MTK_HUSB311_U8 ExpectedRole;
  unsigned BeforeUpdates;

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.AttachAfterMs = 100U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecSuccess);
  ExpectedRole = Core.ExpectedRoleControl;
  BeforeUpdates = Fake.UpdateCount;
  Fake.MutateRoleReadNumber = Fake.RoleReadCount + 3U;
  Fake.MutateRoleReadMask = MTK_HUSB311_TYPEC_ROLE_CC_MASK;
  Fake.MutateRoleReadValue = (MTK_HUSB311_U8)(ExpectedRole ^ 0x01U);
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) ==
        MtkHusb311TypecQuarantined);
  CHECK(Core.ConflictActive != 0U);
  CHECK(Core.ConflictWriteAttempted == 0U);
  CHECK(Core.ExpectedRoleControl == ExpectedRole);
  CHECK(Fake.UpdateCount == BeforeUpdates + 1U);
  CHECK(Fake.UpdateRegister[BeforeUpdates] ==
        MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] != ExpectedRole);

  Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = ExpectedRole;
  CHECK(MtkHusb311TypecRetryCleanup(&Core) == MtkHusb311TypecSuccess);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.AttachAfterMs = 100U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecSuccess);
  ExpectedRole = Core.ExpectedRoleControl;
  BeforeUpdates = Fake.UpdateCount;
  Fake.FailReadEnabled = 1U;
  Fake.FailReadRegister = MTK_HUSB311_TYPEC_REG_ROLE_CONTROL;
  Fake.FailReadMatchNumber = 3U;
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) ==
        MtkHusb311TypecQuarantined);
  CHECK(Fake.FailReadTriggered != 0U);
  CHECK(Core.ExpectedRoleControl == ExpectedRole);
  CHECK(Fake.UpdateCount == BeforeUpdates + 1U);
  CHECK(Fake.UpdateRegister[BeforeUpdates] ==
        MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER);
  CHECK(MtkHusb311TypecRetryCleanup(&Core) == MtkHusb311TypecSuccess);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_2;
  Fake.AttachAfterMs = 100U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecSuccess);
  ExpectedRole = Core.ExpectedRoleControl;
  BeforeUpdates = Fake.UpdateCount;
  Fake.IgnoreUpdateNumber = BeforeUpdates + 1U;
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) ==
        MtkHusb311TypecQuarantined);
  CHECK(Core.State == MtkHusb311TypecStateQuarantined);
  CHECK((Core.OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_HEADER) != 0U);
  CHECK(Core.ExpectedRoleControl == ExpectedRole);
  CHECK(Core.ExpectedMessageHeader == 0x0FU);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x0FU);
  Fake.IgnoreUpdateNumber = 0U;
  CHECK(MtkHusb311TypecRetryCleanup(&Core) == MtkHusb311TypecSuccess);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_2;
  Fake.AttachAfterMs = 100U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecSuccess);
  BeforeUpdates = Fake.UpdateCount;
  Fake.FailUpdateNumber = BeforeUpdates + 1U;
  Fake.ApplyFailedUpdate = 1U;
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) ==
        MtkHusb311TypecIoError);
  CHECK(Core.State == MtkHusb311TypecStateIdle);
  CHECK(Core.OwnedFields == 0U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
}

static void
CheckReservedRoleDriftStaysQuarantined(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  unsigned BeforeUpdates;

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.AttachAfterMs = 100U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecSuccess);
  BeforeUpdates = Fake.UpdateCount;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] |=
    MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK;
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) ==
        MtkHusb311TypecQuarantined);
  CHECK(Core.State == MtkHusb311TypecStateQuarantined);
  CHECK(Core.ConflictActive != 0U);
  CHECK(Core.OwnedFields != 0U);
  CHECK(Fake.UpdateCount == BeforeUpdates);
  CHECK((Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] &
         MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK) != 0U);

  Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] &=
    (MTK_HUSB311_U8)~MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK;
  CHECK(MtkHusb311TypecRetryCleanup(&Core) == MtkHusb311TypecSuccess);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
}

static void
CheckDriftDoesNotGetOverwritten(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  unsigned BeforeDriftUpdates;

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.AttachAfterMs = 100U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
        MtkHusb311TypecSuccess);
  BeforeDriftUpdates = Fake.UpdateCount;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] ^= 0x01U;
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) ==
        MtkHusb311TypecQuarantined);
  CHECK(Core.State == MtkHusb311TypecStateQuarantined);
  CHECK((Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] & 0x01U) == 0U);
  CHECK(Fake.UpdateCount == BeforeDriftUpdates + 1U);
  CHECK(Fake.UpdateRegister[BeforeDriftUpdates] ==
        MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER);

  Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] =
    Core.ExpectedRoleControl;
  CHECK(MtkHusb311TypecRetryCleanup(&Core) == MtkHusb311TypecSuccess);
  CHECK(Core.State == MtkHusb311TypecStateIdle);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
}

static void
CheckCleanupRetryAndBaselineTxAlert(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  static const MTK_HUSB311_U8 TxAlerts[] = { 0x10U, 0x20U, 0x40U };
  unsigned Index;

  for (Index = 0U; Index < sizeof(TxAlerts) / sizeof(TxAlerts[0]); ++Index) {
    InitializeFake(&Fake, &Core);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT] = TxAlerts[Index];
    Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_2;
    Fake.AttachAfterMs = 100U;
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) ==
          MtkHusb311TypecSuccess);
    CHECK(Core.TxResultBaseline == TxAlerts[Index]);
    CHECK(Core.AttachedCcPin == MTK_HUSB311_TYPEC_CC_PIN_2);

    Fake.FailUpdateNumber = Fake.UpdateCount + 1U;
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) ==
          MtkHusb311TypecQuarantined);
    CHECK(Core.State == MtkHusb311TypecStateQuarantined);
    Fake.FailUpdateNumber = 0U;
    CHECK(MtkHusb311TypecRetryCleanup(&Core) == MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
  }
}


static void
CheckFirstFailureSurvivesCleanup(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  MTK_HUSB311_TYPEC_DIAGNOSTIC First;
  unsigned Case;

  /* One failed safety condition must be distinguishable without TCPC writes. */
  for (Case = 0U; Case < 7U; ++Case) {
    InitializeFake(&Fake, &Core);
    if (Case == 0U) Fake.Guards.PowerBusLeaseHeld = 0U;
    if (Case == 1U) Fake.Guards.TcpcInitialized = 0U;
    if (Case == 2U) Fake.Guards.CcDetectionEnabled = 0U;
    if (Case == 3U) Fake.Guards.ScBoostEnabled = 1U;
    if (Case == 4U) Fake.Guards.HusbVbusSafe0V = 0U;
    if (Case == 5U) Fake.Guards.MusbDevCtl = 1U;
    if (Case == 6U) Fake.Guards.MusbControllerIdle = 0U;
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecNotReady);
    CHECK(Token == 0U && Fake.UpdateCount == 0U);
    CHECK(Core.FirstFailure.Step == 1U && Core.FirstFailure.Length == 0U);
    CHECK(Core.FirstFailure.Status == MtkHusb311TypecNotReady);
    CHECK(Core.FirstFailure.GuardFlags == (MTK_HUSB311_U8)(0x7fU & ~(1U << Case)));
  }
  InitializeFake(&Fake, &Core);
  Fake.GuardStatus = MtkHusb311TypecIoError;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecIoError);
  CHECK(Core.FirstFailure.Step == 1U && Core.FirstFailure.GuardFlags == 0xffU &&
        Core.FirstFailure.Length == 0U && Fake.UpdateCount == 0U);

  /* ALERT is 16-bit and a later vendor read must not hide the rejected bit. */
  static const struct {
    MTK_HUSB311_U8 WriteRegister, WriteValue, Step, Register, Length;
    MTK_HUSB311_U16 Value;
  } Rejected[] = {
    { 0x00U, 0x98U, 2U, 0x00U, 2U, 0x2e98U },
    { 0x02U, 0x10U, 2U, 0x02U, 2U, 0x0310U },
    { 0x1eU, 0x04U, 3U, 0x1eU, 1U, 0x0004U },
    { 0x97U, 0x00U, 3U, 0x97U, 1U, 0x0000U },
    { 0x19U, 0x02U, 4U, 0x19U, 1U, 0x0002U },
    { 0x1cU, 0x01U, 4U, 0x1cU, 1U, 0x0001U },
    { 0x1fU, 0x01U, 5U, 0x1fU, 1U, 0x0001U },
    { 0x10U, 0x04U, 6U, 0x10U, 2U, 0x0004U },
    { 0x11U, 0x80U, 6U, 0x10U, 2U, 0x8000U },
    { 0x98U, 0x01U, 6U, 0x98U, 1U, 0x0001U },
    { 0x1aU, 0xd2U, 7U, 0x1aU, 1U, 0x00d2U }
  };
  for (Case = 0U; Case < sizeof(Rejected) / sizeof(Rejected[0]); ++Case) {
    InitializeFake(&Fake, &Core);
    Fake.Registers[Rejected[Case].WriteRegister] = Rejected[Case].WriteValue;
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecNotReady);
    CHECK(Core.State == MtkHusb311TypecStateIdle && Core.OwnedFields == 0U &&
          Fake.UpdateCount == 0U);
    CHECK(Core.FirstFailure.Step == Rejected[Case].Step &&
          Core.FirstFailure.Register == Rejected[Case].Register &&
          Core.FirstFailure.Length == Rejected[Case].Length &&
          Core.FirstFailure.Value == Rejected[Case].Value &&
          Core.FirstFailure.ReadStatus == MtkHusb311TypecSuccess &&
          Core.FirstFailure.Status == MtkHusb311TypecNotReady);
    First = Core.FirstFailure;
    CHECK(MtkHusb311TypecRetryCleanup(&Core) == MtkHusb311TypecNotReady);
    CHECK(memcmp(&First, &Core.FirstFailure, sizeof(First)) == 0);
  }

  /* A bus read failure is not a valid register value, even after rollback. */
  static const struct { MTK_HUSB311_U8 Register, Step; } ReadFailures[] = {
    { 0x00U, 2U }, { 0x02U, 2U }, { 0x1eU, 3U }, { 0x97U, 3U },
    { 0x19U, 4U }, { 0x1cU, 4U }, { 0x1fU, 5U }, { 0x10U, 6U },
    { 0x98U, 6U }, { 0x1aU, 7U }, { 0x2fU, 7U }, { 0x2eU, 7U },
    { 0x1dU, 12U }
  };
  for (Case = 0U; Case < sizeof(ReadFailures) / sizeof(ReadFailures[0]); ++Case) {
    InitializeFake(&Fake, &Core);
    Fake.FailReadEnabled = 1U;
    Fake.FailReadRegister = ReadFailures[Case].Register;
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecIoError);
    CHECK(Fake.FailReadTriggered && Core.State == MtkHusb311TypecStateIdle);
    CHECK(Core.FirstFailure.Step == ReadFailures[Case].Step &&
          Core.FirstFailure.Register == ReadFailures[Case].Register &&
          Core.FirstFailure.Value == 0xffffU &&
          Core.FirstFailure.ReadStatus == MtkHusb311TypecIoError &&
          Core.FirstFailure.Status == MtkHusb311TypecIoError);
  }

  /* Cleanup and later acquires must never replace the first physical cause. */
  InitializeFake(&Fake, &Core);
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecTimeout);
  CHECK(Core.FirstFailure.Step == 12U && Core.FirstFailure.Status == MtkHusb311TypecTimeout);
  CHECK(Core.State == MtkHusb311TypecStateIdle && Core.OwnedFields == 0U);
  CHECK(Fake.Registers[0x1aU] == 0x52U && Fake.Registers[0x2fU] == 7U);
  First = Core.FirstFailure;
  Fake.Registers[0x98U] = 1U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecNotReady);
  CHECK(memcmp(&First, &Core.FirstFailure, sizeof(First)) == 0);
  Fake.Registers[0x98U] = 0U;
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
  CHECK(memcmp(&First, &Core.FirstFailure, sizeof(First)) == 0);

  /* A cleanup timeout must not overwrite the original TX-change rejection. */
  InitializeFake(&Fake, &Core);
  Fake.ToggleTxAlertEnabled = 1U;
  Fake.ToggleTxAlertAfterMs = MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecQuarantined);
  CHECK(Core.FirstFailure.Step == 10U && Core.FirstFailure.Status == MtkHusb311TypecNotReady);
  First = Core.FirstFailure;
  Fake.ToggleTxAlertEnabled = 0U;
  Fake.Registers[0x10U] = (MTK_HUSB311_U8)Core.TxResultBaseline;
  CHECK(MtkHusb311TypecRetryCleanup(&Core) == MtkHusb311TypecSuccess);
  CHECK(memcmp(&First, &Core.FirstFailure, sizeof(First)) == 0);

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
  CHECK(Core.FirstFailure.Step == 0U);
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
}

static void
CheckVbusEventAck(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  unsigned Case;

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.Registers[0x98] = 2U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
  CHECK(Token != 0U && Fake.Registers[0x98] == 0U && Core.FirstFailure.Step == 0U);
  CheckUpdate(&Fake, 0U, 0x98U);
  CHECK(Fake.UpdateMask[0] == 2U && Fake.UpdateValue[0] == 2U);
  /* Active-source validation may see an old event; it must not require safe0V. */
  Fake.Guards.ScBoostEnabled = 1U; Fake.Guards.HusbVbusSafe0V = 0U;
  Fake.Guards.MusbDevCtl = 1U; Fake.Guards.MusbControllerIdle = 0U;
  Fake.Registers[0x1e] = 4U; Fake.Registers[0x97] = 0U;
  Fake.Registers[0x98] = 2U;
  CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
  CHECK(Fake.Registers[0x98] == 0U);
  Fake.Guards.ScBoostEnabled = 0U; Fake.Guards.HusbVbusSafe0V = 1U;
  Fake.Guards.MusbDevCtl = 0U; Fake.Guards.MusbControllerIdle = 1U;
  Fake.Registers[0x1e] = 0U; Fake.Registers[0x97] = 2U;
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);

  for (Case = 0U; Case < 3U; ++Case) {
    InitializeFake(&Fake, &Core); Fake.Registers[0x98] = Case == 0U ? 1U : Case == 1U ? 3U : 0x80U;
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecNotReady);
    CHECK(Token == 0U && Fake.UpdateCount == 0U);
  }
  InitializeFake(&Fake, &Core); Fake.Registers[0x98] = 2U; Fake.Registers[0x10] = 4U;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecNotReady);
  CHECK(Fake.UpdateCount == 0U && Core.FirstFailure.Register == 0x10U);

  for (Case = 0U; Case < 7U; ++Case) {
    InitializeFake(&Fake, &Core); Fake.AttachPin = 1U; Fake.Registers[0x98] = 2U;
    if (Case == 0U) Fake.IgnoreUpdateNumber = 1U;
    if (Case == 1U) Fake.FailUpdateNumber = 1U;
    if (Case == 2U) {
      Fake.FailReadEnabled = 1U; Fake.FailReadRegister = 0x98U; Fake.FailReadMatchNumber = 2U;
    }
    if (Case == 3U) Fake.VendorAfterAck = 1U;
    if (Case == 4U) Fake.AlertAfterAck = 4U;
    if (Case == 5U) Fake.AlertAfterAck = 0x10U;
    if (Case == 6U) Fake.VbusOnAfterAck = 1U;
    MTK_HUSB311_TYPEC_STATUS Result = MtkHusb311TypecAcquireSource(&Core, &Token);
    if (Result != ((Case == 1U || Case == 2U) ? MtkHusb311TypecIoError : MtkHusb311TypecNotReady))
      fprintf(stderr, "VBUS ack case=%u status=%u step=%u owned=%u conflict=%u updates=%u\n",
              Case, Result, Core.FirstFailure.Step, Core.OwnedFields, Core.ConflictActive, Fake.UpdateCount);
    CHECK(Result == ((Case == 1U || Case == 2U) ? MtkHusb311TypecIoError : MtkHusb311TypecNotReady));
    CHECK(Token == 0U && Fake.UpdateCount == 1U && Core.OwnedFields == 0U &&
          Core.State == MtkHusb311TypecStateIdle);
    CheckUpdate(&Fake, 0U, 0x98U);
    if (Case == 0U || Case == 3U) CHECK(Core.FirstFailure.Register == 0x98U);
    if (Case == 4U || Case == 5U) CHECK(Core.FirstFailure.Register == 0x10U);
    if (Case != 6U) CHECK(Core.FirstFailure.Step == 6U);
  }
}

static void
CheckTimerDrivenProbeDoesNotDelay(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  MTK_HUSB311_TYPEC_STATUS Status;
  unsigned Ticks;
  unsigned Limit = (MTK_HUSB311_TYPEC_ATTACH_TIMEOUT_MS +
                    MTK_HUSB311_TYPEC_TX_QUIESCENCE_TIMEOUT_MS) /
                   MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS + 32U;

  InitializeFake(&Fake, &Core);
  CHECK(MtkHusb311TypecBeginSourceProbe(&Core) == MtkHusb311TypecPending);
  CHECK(Fake.DelayCalls == 0U);
  Token = 0U;
  for (Ticks = 0U; Ticks < Limit; ++Ticks) {
    Fake.NowMs += MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
    Status = MtkHusb311TypecPollSourceProbe(&Core, &Token);
    CHECK(Fake.DelayCalls == 0U);
    if (Status != MtkHusb311TypecPending) break;
  }
  CHECK(Ticks < Limit && Status == MtkHusb311TypecTimeout && Token == 0U &&
        Core.State == MtkHusb311TypecStateIdle && Core.OwnedFields == 0U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U &&
        Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U &&
        Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.AttachAfterMs = 40U;
  CHECK(MtkHusb311TypecBeginSourceProbe(&Core) == MtkHusb311TypecPending);
  CHECK(Fake.DelayCalls == 0U);
  Token = 0U;
  for (Ticks = 0U; Ticks < Limit; ++Ticks) {
    Fake.NowMs += MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
    Status = MtkHusb311TypecPollSourceProbe(&Core, &Token);
    CHECK(Fake.DelayCalls == 0U);
    if (Status != MtkHusb311TypecPending) break;
  }
  CHECK(Ticks < Limit && Status == MtkHusb311TypecSuccess && Token != 0U &&
        Core.AttachedCcPin == MTK_HUSB311_TYPEC_CC_PIN_1);
  Status = MtkHusb311TypecStepCleanup(&Core, Token);
  for (Ticks = 0U; Status == MtkHusb311TypecPending && Ticks < Limit; ++Ticks) {
    Fake.NowMs += MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
    Status = MtkHusb311TypecStepCleanup(&Core, Token);
    CHECK(Fake.DelayCalls == 0U);
  }
  CHECK(Ticks < Limit && Status == MtkHusb311TypecSuccess &&
        Core.State == MtkHusb311TypecStateIdle && Core.OwnedFields == 0U);
  CHECK(Fake.DelayCalls == 0U &&
        Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U &&
        Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U &&
        Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
}

static void
CheckBoundedSourceProbe(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  InitializeFake(&Fake, &Core);
  CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecTimeout);
  CHECK(Fake.NowMs < 500U && Token == 0U && Core.OwnedFields == 0U &&
        Core.State == MtkHusb311TypecStateIdle);
  CHECK(Fake.Registers[0x1aU] == 0x52U && Fake.Registers[0x2fU] == 7U &&
        Fake.Registers[0x2eU] == 6U);
  for (unsigned Pin = 1U; Pin <= 2U; ++Pin) {
    InitializeFake(&Fake, &Core); Fake.AttachPin = (MTK_HUSB311_U8)Pin;
    CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecSuccess);
    CHECK(Token != 0U && Core.AttachedCcPin == Pin &&
          Fake.NowMs >= MTK_HUSB311_TYPEC_ATTACH_DEBOUNCE_MS && Fake.NowMs < 500U);
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
  }
  InitializeFake(&Fake, &Core); Fake.FailUpdateNumber = 1U;
  CHECK(MtkHusb311TypecProbeSource(&Core, &Token) != MtkHusb311TypecSuccess);
  CHECK(Token == 0U);
}

static void
CheckRetryWithStaleOpenCc(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;

  InitializeFake(&Fake, &Core);
  Fake.StaleOpenCcAfterMs = MTK_HUSB311_TYPEC_TX_QUIESCENCE_MS +
                            MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
  CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecTimeout);
  CHECK(Core.FirstFailure.Step == 12U && Token == 0U &&
        Core.State == MtkHusb311TypecStateIdle && Core.OwnedFields == 0U);
  CHECK(Fake.Registers[0x1aU] == 0x52U && Fake.Registers[0x2fU] == 7U);
  for (unsigned Pin = 1U; Pin <= 2U; ++Pin) {
    Fake.AttachPin = (MTK_HUSB311_U8)Pin;
    CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecSuccess);
    CHECK(Core.AttachedCcPin == Pin && Token != 0U);
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
  }
}

static void
CheckOpenAfterDetach(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  unsigned Case;

  for (Case = 0U; Case < 6U; ++Case) {
    InitializeFake(&Fake, &Core);
    Fake.Registers[0x1aU] = 0x0aU;
    Fake.Registers[0x2fU] = 0U;
    Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
    switch (Case) {
      case 0U: Fake.IgnoreUpdateNumber = 1U; break;
      case 1U: Fake.FailUpdateNumber = 1U; break;
      case 2U:
        Fake.IgnoreUpdateNumber = 1U;
        Fake.ChangeRoleOnDelayNumber = 1U;
        Fake.ChangeRoleOnDelayMask = 0x7fU;
        Fake.ChangeRoleOnDelayValue = 0x2fU;
        break;
      case 3U: Fake.IgnoreOpenWrites = 1U; break;
      case 4U:
        Fake.IgnoreUpdateNumber = 1U;
        Fake.VbusOnDelay = 1U;
        break;
      case 5U:
        Fake.FailUpdateNumber = 1U;
        Fake.ApplyFailedUpdate = 1U;
        break;
    }
    MTK_HUSB311_TYPEC_STATUS Status = MtkHusb311TypecProbeSource(&Core, &Token);
    CHECK(Fake.UpdateRegister[0] == 0x1aU && Fake.UpdateValue[0] == 0x2fU);
    if (Case < 3U) {
      unsigned OpenAttempts = Case == 2U ? 1U : 2U;
      CHECK(Status == MtkHusb311TypecSuccess && Token != 0U);
      CHECK(Core.Diagnostic.OpenAttempts == OpenAttempts);
      if (OpenAttempts == 2U) {
        CHECK(Fake.UpdateRegister[1] == 0x1aU && Fake.UpdateValue[1] == 0x2fU);
      }
      CHECK(Fake.UpdateRegister[OpenAttempts] == 0x1aU &&
            Fake.UpdateMask[OpenAttempts] == MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK &&
            Fake.UpdateValue[OpenAttempts] == 0U);
      CHECK(Fake.UpdateRegister[OpenAttempts + 1U] == 0x1aU &&
            Fake.UpdateValue[OpenAttempts + 1U] == 0x05U);
      CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
    } else {
      unsigned Updates = Case == 3U ? 5U : (Case == 4U ? 1U : 2U);
      CHECK(Status == (Case == 4U ? MtkHusb311TypecNotReady : MtkHusb311TypecIoError));
      CHECK(Token == 0U && Fake.UpdateCount == Updates &&
            Core.State == MtkHusb311TypecStateIdle);
      CHECK(Core.FirstFailure.Step == 9U &&
            Core.FirstFailure.OpenAttempts == (Case == 3U ? 5U : 1U));
      CHECK(Core.FirstFailure.OpenWriteStatus ==
            (Case == 5U ? MtkHusb311TypecIoError : MtkHusb311TypecSuccess));
      for (unsigned I = 0U; I < Updates; ++I) {
        CHECK(Fake.UpdateRegister[I] == 0x1aU &&
              Fake.UpdateValue[I] == (Case == 5U && I == 1U ? 0x0aU : 0x2fU));
      }
    }
    CHECK(Fake.Registers[0x1aU] == 0x0aU && Core.OwnedFields == 0U);
  }
}

static void
CheckPartialOpenAfterDetach(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;

  for (unsigned Pin = 1U; Pin <= 2U; ++Pin) {
    InitializeFake(&Fake, &Core);
    Fake.Registers[0x1aU] = 0x0aU;
    Fake.Registers[0x2fU] = 0U;
    Fake.AttachPin = (MTK_HUSB311_U8)Pin;
    Fake.PartialOpenWrites = 1U;
    CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecSuccess);
    CHECK(Token != 0U && Core.AttachedCcPin == Pin);
    CHECK(Core.Diagnostic.OpenAttempts == 2U);
    CHECK(Fake.UpdateValue[0] == 0x2fU && Fake.UpdateValue[1] == 0x2fU &&
          Fake.UpdateMask[2] == MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK &&
          Fake.UpdateValue[2] == 0U && Fake.UpdateValue[3] == 0x05U);
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[0x1aU] == 0x0aU && Core.OwnedFields == 0U);
  }

  InitializeFake(&Fake, &Core);
  Fake.Registers[0x1aU] = 0x0aU;
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.PartialOpenWrites = 5U;
  CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecIoError);
  CHECK(Token == 0U && Core.State == MtkHusb311TypecStateIdle &&
        Core.OwnedFields == 0U);
  CHECK(Core.FirstFailure.Step == 9U && Core.FirstFailure.Register == 0x1aU &&
        Core.FirstFailure.Value == 0x2aU && Core.FirstFailure.OpenAttempts == 5U);
  CHECK(Fake.Registers[0x1aU] == 0x0aU && Fake.Registers[0x2fU] == 0x07U);
  CHECK(Fake.UpdateCount == 8U);
  for (unsigned Index = 1U; Index <= 5U; ++Index) {
    CHECK(Fake.UpdateRegister[Index] == 0x1aU && Fake.UpdateValue[Index] == 0x2fU);
  }
  CHECK(Fake.UpdateRegister[6] == 0x1aU &&
        Fake.UpdateMask[6] == MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK);
  CHECK(Fake.UpdateRegister[7] == 0x2fU && Fake.UpdateValue[7] == 0x07U);

  InitializeFake(&Fake, &Core);
  Fake.Registers[0x1aU] = 0x0aU;
  Fake.Registers[0x2fU] = 0U;
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.PartialOpenWrites = 1U;
  Fake.VbusOnDelay = 1U;
  CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecQuarantined);
  CHECK(Token == 0U && Fake.UpdateCount == 1U && Core.ConflictActive == 0U);
  CHECK(Fake.Registers[0x1aU] == 0x2aU);
}

static void
CheckSourcePulledAfterRpSelection(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;

  for (unsigned Pin = 1U; Pin <= 2U; ++Pin) {
    InitializeFake(&Fake, &Core);
    Fake.Registers[0x1aU] = 0x0aU;
    Fake.Registers[0x2fU] = 0U;
    Fake.AttachPin = (MTK_HUSB311_U8)Pin;
    Fake.DropCombinedSourcePulls = 1U;
    CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecSuccess);
    CHECK(Token != 0U && Core.AttachedCcPin == Pin);
    CHECK(Fake.UpdateValue[0] == 0x2fU &&
          Fake.UpdateMask[1] == MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK &&
          Fake.UpdateValue[1] == 0U && Fake.UpdateValue[2] == 0x05U);
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[0x1aU] == 0x0aU && Core.OwnedFields == 0U);
  }

  InitializeFake(&Fake, &Core);
  Fake.Registers[0x1aU] = 0x0aU;
  Fake.Registers[0x2fU] = 0U;
  Fake.IgnoreSourceWrites = 1U;
  CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecIoError);
  CHECK(Token == 0U && Core.State == MtkHusb311TypecStateIdle &&
        Core.OwnedFields == 0U);
  CHECK(Core.FirstFailure.Step == 11U && Core.FirstFailure.Register == 0x1aU &&
        Core.FirstFailure.Value == 0x0fU);
  CHECK(Fake.UpdateCount == 8U && Fake.Registers[0x1aU] == 0x0aU);

  InitializeFake(&Fake, &Core);
  Fake.Registers[0x1aU] = 0x0aU;
  Fake.Registers[0x2fU] = 0U;
  Fake.VbusOnUpdateNumber = 2U;
  CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecQuarantined);
  CHECK(Token == 0U && Fake.UpdateCount == 2U && Fake.Registers[0x1aU] == 0x0fU);
}

static void
CheckCcSearchAfterDetach(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;

  for (unsigned Pin = 1U; Pin <= 2U; ++Pin) {
    InitializeFake(&Fake, &Core);
    Fake.CcLookingUntilMs[1] = 20U;
    Fake.CcLookingUntilMs[0] = 260U;
    Fake.AttachPin = (MTK_HUSB311_U8)Pin;
    CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecSuccess);
    CHECK(Core.AttachedCcPin == Pin && Token != 0U);
    CHECK(Fake.NowMs >= 260U + MTK_HUSB311_TYPEC_ATTACH_DEBOUNCE_MS);
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
  }

  InitializeFake(&Fake, &Core);
  Fake.CcLookingUntilMs[0] = 1000U;
  CHECK(MtkHusb311TypecProbeSource(&Core, &Token) == MtkHusb311TypecTimeout);
  CHECK(Core.FirstFailure.Step == 12U && Core.FirstFailure.Value == 0x20U);
  CHECK(Token == 0U && Core.OwnedFields == 0U &&
        Core.State == MtkHusb311TypecStateIdle && Fake.NowMs < 500U);
}

static unsigned
FindUpdate(const FAKE_TCPC *Fake, unsigned From, MTK_HUSB311_U8 Register)
{
  for (; From < Fake->UpdateCount; ++From) {
    if (Fake->UpdateRegister[From] == Register) break;
  }
  return From;
}

static void
CheckVconnPartner(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  unsigned Orient, Role, Vconn, Idle, Pin, Before;

  /* Without the option Rd+Ra is refused as before, and the record names
   * the CC sample, not the role the cleanup restored. */
  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_2;
  Fake.RaPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecNotReady);
  CHECK(Core.State == MtkHusb311TypecStateIdle && Token == 0U);
  CHECK(Core.ProbeAbort.Step == 12U &&
        Core.ProbeAbort.Register == MTK_HUSB311_TYPEC_REG_CC_STATUS &&
        Core.ProbeAbort.Value == 0x09U && Core.ProbeAbort.Status == MtkHusb311TypecNotReady);
  CHECK(Core.ProbePartner == MTK_HUSB311_TYPEC_PARTNER_VCONN_SINK && Core.ProbeCcStatus == 0x09U);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
  CHECK(FindUpdate(&Fake, 0U, MTK_HUSB311_TYPEC_REG_POWER_CONTROL) == Fake.UpdateCount);

  /* Options: only known bits, only while idle. */
  InitializeFake(&Fake, &Core);
  CHECK(MtkHusb311TypecSetOptions(&Core, 0x10U) == MtkHusb311TypecInvalid);
  CHECK(MtkHusb311TypecSetOptions(0, 0U) == MtkHusb311TypecInvalid);
  CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN |
                                  MTK_HUSB311_TYPEC_OPTION_RUNTIME) == MtkHusb311TypecSuccess);
  CHECK(MtkHusb311TypecStopVconn(&Core, 1U) == MtkHusb311TypecStaleToken);

  for (Pin = MTK_HUSB311_TYPEC_CC_PIN_1; Pin <= MTK_HUSB311_TYPEC_CC_PIN_2; ++Pin) {
    /* The adapter: orientation, Rp only on the Rd pin, VCONN, auto idle
     * off, in that order (stock typec_source_attached_entry). */
    InitializeFake(&Fake, &Core);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] = MTK_HUSB311_TYPEC_IDLE_RUN;
    Fake.AttachPin = (MTK_HUSB311_U8)Pin;
    Fake.RaPin = (MTK_HUSB311_U8)(3U - Pin);
    Fake.AttachAfterMs = 50U;
    CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN) == MtkHusb311TypecSuccess);
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
    CHECK(Core.Partner == MTK_HUSB311_TYPEC_PARTNER_VCONN_SINK && Core.AttachedCcPin == Pin);
    /* CC1 is the plug pin already: no orientation write then. */
    Orient = FindUpdate(&Fake, 0U, MTK_HUSB311_TYPEC_REG_TCPC_CONTROL);
    Vconn = FindUpdate(&Fake, 0U, MTK_HUSB311_TYPEC_REG_POWER_CONTROL);
    Idle = FindUpdate(&Fake, Vconn, MTK_HUSB311_TYPEC_REG_IDLE_CTRL);
    for (Role = Vconn; Role > 0U && Fake.UpdateRegister[Role - 1U] != MTK_HUSB311_TYPEC_REG_ROLE_CONTROL; --Role) {
    }
    CHECK(Role > 0U && Idle < Fake.UpdateCount);
    Role--;
    CHECK(Fake.UpdateValue[Role] ==
          (Pin == 1U ? MTK_HUSB311_TYPEC_ROLE_VCONN_CC1 : MTK_HUSB311_TYPEC_ROLE_VCONN_CC2));
    CHECK(Pin == 1U ? (Orient == Fake.UpdateCount) :
          (Orient < Role && Fake.UpdateMask[Orient] == MTK_HUSB311_TYPEC_TCPC_ORIENT_MASK));
    CHECK(Fake.UpdateMask[Vconn] == MTK_HUSB311_TYPEC_POWER_VCONN_MASK &&
          Fake.UpdateMask[Idle] == MTK_HUSB311_TYPEC_IDLE_AUTO_MASK);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] == (Pin == 2U ? 1U : 0U));
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] ==
          (Pin == 1U ? MTK_HUSB311_TYPEC_ROLE_VCONN_CC1 : MTK_HUSB311_TYPEC_ROLE_VCONN_CC2));
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] == MTK_HUSB311_TYPEC_POWER_VCONN_MASK);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] == MTK_HUSB311_TYPEC_IDLE_VCONN);
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    /* Detach: VCONN off again, then the release restores the rest. */
    Before = Fake.UpdateCount;
    CHECK(MtkHusb311TypecStopVconn(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Core.Diagnostic.Step == 19U);
    CHECK(Fake.UpdateRegister[Before] == MTK_HUSB311_TYPEC_REG_POWER_CONTROL);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] == 0U &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] == MTK_HUSB311_TYPEC_IDLE_RUN &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] == 0U);
    /* The source stays valid with VCONN off (VCONN_Swap, PD hard reset),
     * but not with VCONN on behind the core's back. */
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] = MTK_HUSB311_TYPEC_POWER_VCONN_MASK;
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) != MtkHusb311TypecSuccess);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] = 0U;
    Before = Fake.UpdateCount;
    CHECK(MtkHusb311TypecStopVconn(&Core, Token) == MtkHusb311TypecSuccess &&
          Fake.UpdateCount == Before);
    /* And back on, as after a PD hard reset. */
    CHECK(MtkHusb311TypecResumeVconn(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] == MTK_HUSB311_TYPEC_POWER_VCONN_MASK &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] == MTK_HUSB311_TYPEC_IDLE_VCONN);
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(MtkHusb311TypecStopVconn(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Core.State == MtkHusb311TypecStateIdle && !Core.VbusExternal);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);

    /* Released with VCONN still on: VCONN goes off first. */
    InitializeFake(&Fake, &Core);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] = MTK_HUSB311_TYPEC_IDLE_RUN;
    Fake.AttachPin = (MTK_HUSB311_U8)Pin;
    Fake.RaPin = (MTK_HUSB311_U8)(3U - Pin);
    CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN) == MtkHusb311TypecSuccess);
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
    Before = Fake.UpdateCount;
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Fake.UpdateRegister[Before] == MTK_HUSB311_TYPEC_REG_POWER_CONTROL);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] == 0U &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] == MTK_HUSB311_TYPEC_IDLE_RUN &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] == 0U &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
    CHECK(Core.State == MtkHusb311TypecStateIdle);
  }

  /* VCONN over-current: the fault is counted and cleared and the port goes
   * on, as stock tcpci_alert_fault does. */
  InitializeFake(&Fake, &Core);
  Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] = MTK_HUSB311_TYPEC_IDLE_RUN;
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.RaPin = MTK_HUSB311_TYPEC_CC_PIN_2;
  Fake.VconnOverload = 1U;
  CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN |
                                  MTK_HUSB311_TYPEC_OPTION_RUNTIME) == MtkHusb311TypecSuccess);
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
  CHECK(Core.Partner == MTK_HUSB311_TYPEC_PARTNER_VCONN_SINK && Core.Faults == 1U &&
        Core.FaultBits == MTK_HUSB311_TYPEC_FAULT_VCONN_OC_MASK);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] == MTK_HUSB311_TYPEC_POWER_VCONN_MASK);
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] == 0U &&
        Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] == 0U &&
        Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] == MTK_HUSB311_TYPEC_IDLE_RUN &&
        Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] == 0U &&
        Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);

  /* Without the accessory option Ra alone, Ra+Ra and Rd+Rd stay unattached
   * and never get VCONN. */
  for (Pin = 0U; Pin < 3U; ++Pin) {
    InitializeFake(&Fake, &Core);
    Fake.RaPin = Pin == 0U ? MTK_HUSB311_TYPEC_CC_PIN_1 : Pin == 1U ? 3U : 0U;
    Fake.AttachPin = Pin == 2U ? 3U : MTK_HUSB311_TYPEC_CC_PIN_NONE;
    CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN) == MtkHusb311TypecSuccess);
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecTimeout);
    CHECK(Core.State == MtkHusb311TypecStateIdle && Token == 0U);
    CHECK(Core.ProbePartner == (Pin == 0U ? MTK_HUSB311_TYPEC_PARTNER_CABLE :
                                Pin == 1U ? MTK_HUSB311_TYPEC_PARTNER_AUDIO :
                                            MTK_HUSB311_TYPEC_PARTNER_DEBUG));
    CHECK(FindUpdate(&Fake, 0U, MTK_HUSB311_TYPEC_REG_POWER_CONTROL) == Fake.UpdateCount);
    CHECK(FindUpdate(&Fake, 0U, MTK_HUSB311_TYPEC_REG_TCPC_CONTROL) == Fake.UpdateCount);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
  }
}

/* The PD option: a plain sink gets the plug orientation too, a PD layer can
 * run message reception on the owned source, and a release that finds it
 * still running stops it before the role opens. */
static void
CheckPdReceive(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  unsigned Round;

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_2;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] == 0U);
  CHECK(MtkHusb311TypecSetPdRx(&Core, Token, MTK_HUSB311_TYPEC_RX_PD_SOP) ==
        MtkHusb311TypecInvalid);
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);

  for (Round = 0U; Round < 2U; ++Round) {
    InitializeFake(&Fake, &Core);
    /* Round 1: the RX field was not changed by the probe (found off). */
    if (Round == 1U) Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] = 0U;
    Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_2;
    CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN |
                                    MTK_HUSB311_TYPEC_OPTION_PD) == MtkHusb311TypecSuccess);
    CHECK(MtkHusb311TypecSetPdRx(&Core, 1U, MTK_HUSB311_TYPEC_RX_PD_SOP) ==
          MtkHusb311TypecStaleToken);
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
    CHECK(Core.Partner == MTK_HUSB311_TYPEC_PARTNER_SINK &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] == MTK_HUSB311_TYPEC_TCPC_ORIENT_MASK &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] == 0U);
    CHECK(MtkHusb311TypecSetPdRx(&Core, Token, 0x22U) == MtkHusb311TypecInvalid);
    CHECK(MtkHusb311TypecSetPdRx(&Core, Token, MTK_HUSB311_TYPEC_RX_PD_HARD_RESET) ==
          MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == MTK_HUSB311_TYPEC_RX_PD_HARD_RESET);
    CHECK(MtkHusb311TypecSetPdRx(&Core, Token, MTK_HUSB311_TYPEC_RX_PD_SOP) ==
          MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == MTK_HUSB311_TYPEC_RX_PD_SOP);
    /* Messages, transmit results and a received Hard Reset are the PD
     * layer's; a TCPC that cleared RECEIVE_DETECT on the Hard Reset is fine. */
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT] = 0x4CU;
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT_HIGH] = 0x04U;
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT] = 0x30U;
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] = 0U;
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    /* Anything else in RECEIVE_DETECT, or a fault alert, is not. */
    Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] = 0x07U;
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) != MtkHusb311TypecSuccess);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] = 0U;
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT_HIGH] = 0x02U;
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) != MtkHusb311TypecSuccess);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT_HIGH] = 0U;
    /* Back on after the Hard Reset, with SOP' for a VCONN source. */
    CHECK(MtkHusb311TypecSetPdRx(&Core, Token, MTK_HUSB311_TYPEC_RX_PD_SOP_CABLE) ==
          MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == MTK_HUSB311_TYPEC_RX_PD_SOP_CABLE);
    if (Round == 0U) {
      /* The PD layer stops: alerts cleared, then reception off and a new
       * transmit baseline. */
      Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT] = 0x40U;
      CHECK(MtkHusb311TypecSetPdRx(&Core, Token, 0U) == MtkHusb311TypecSuccess);
      CHECK(Core.PdRx == 0U && Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0U);
      CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
      Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT] = 0x44U;
      CHECK(MtkHusb311TypecValidateSource(&Core, Token) != MtkHusb311TypecSuccess);
      Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT] = 0x40U;
    }
    /* The release turns reception off before the role opens, then gives
     * every field back. */
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Core.State == MtkHusb311TypecStateIdle && Core.PdRx == 0U);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == (Round == 0U ? 0x07U : 0U) &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] == 0U);
  }
}

/* The Rp level of the owned source (stock pd_set_sink_tx and
 * pd_notify_pe_src_explicit_contract): the level field only, held by the
 * source checks, given back by the release. */
/* The sink lease: the charger's Rp on one pin of the sink presentation. */
static void
InitializeSinkFake(
  FAKE_TCPC *Fake,
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Pin
  )
{
  InitializeFake(Fake, Core);
  Fake->Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = MTK_HUSB311_TYPEC_ROLE_SINK;
  Fake->Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] = 0x0CU;
  Fake->Guards.HusbVbusSafe0V = 0U;
  Fake->SourcePin = Pin;
  Fake->SourceLevel = 3U;
  CHECK(MtkHusb311TypecSetOptions(Core, MTK_HUSB311_TYPEC_OPTION_VCONN |
                                  MTK_HUSB311_TYPEC_OPTION_PD) == MtkHusb311TypecSuccess);
}

static void
CheckSink(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  MTK_HUSB311_TOKEN Other;
  MTK_HUSB311_U8 Pin, Level;
  unsigned Case, Updates;

  /* Without the PD option there is no sink lease. */
  InitializeFake(&Fake, &Core);
  Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = MTK_HUSB311_TYPEC_ROLE_SINK;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] = 0x0CU;
  Fake.SourcePin = MTK_HUSB311_TYPEC_CC_PIN_1;
  Fake.SourceLevel = 1U;
  CHECK(MtkHusb311TypecAcquireSink(&Core, &Token) == MtkHusb311TypecInvalid);
  CHECK(Fake.UpdateCount == 0U);

  for (Pin = MTK_HUSB311_TYPEC_CC_PIN_1; Pin <= MTK_HUSB311_TYPEC_CC_PIN_2; ++Pin) {
    InitializeSinkFake(&Fake, &Core, Pin);
    CHECK(MtkHusb311TypecAcquireSink(&Core, &Token) == MtkHusb311TypecSuccess);
    CHECK(Token != 0U && Core.Sink == 1U && Core.State == MtkHusb311TypecStateOwned);
    CHECK(Core.Partner == MTK_HUSB311_TYPEC_PARTNER_SOURCE && Core.AttachedCcPin == Pin);
    CHECK(Core.ProbePartner == MTK_HUSB311_TYPEC_PARTNER_SOURCE);
    /* The role is never written; reception that was on stops; the plug
     * orientation follows the Rp pin; the header is already sink and UFP. */
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == MTK_HUSB311_TYPEC_ROLE_SINK);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0U);
    CHECK((Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] & 1U) ==
          (Pin == MTK_HUSB311_TYPEC_CC_PIN_2 ? 1U : 0U));
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
    for (Case = 0U; Case < Fake.UpdateCount; ++Case) {
      CHECK(Fake.UpdateRegister[Case] != MTK_HUSB311_TYPEC_REG_ROLE_CONTROL);
    }
    CHECK(MtkHusb311TypecAcquireSink(&Core, &Other) == MtkHusb311TypecBusy && Other == 0U);
    /* The Rp level the source shows, for SinkTxOk. */
    CHECK(MtkHusb311TypecValidateSink(&Core, Token, &Level) == MtkHusb311TypecSuccess);
    CHECK(Level == 3U);
    Fake.SourceLevel = 2U;
    CHECK(MtkHusb311TypecValidateSink(&Core, Token, &Level) == MtkHusb311TypecSuccess);
    CHECK(Level == 2U);
    CHECK(MtkHusb311TypecValidateSink(&Core, Token + 1U, &Level) == MtkHusb311TypecStaleToken);
    /* The source calls do not apply to a sink lease. */
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecInvalid);
    CHECK(MtkHusb311TypecSetSourceRp(&Core, Token, MTK_HUSB311_TYPEC_RP_3000) ==
          MtkHusb311TypecInvalid);
    /* PD reception, and a Hard Reset that cleared it. */
    CHECK(MtkHusb311TypecSetPdRx(&Core, Token, MTK_HUSB311_TYPEC_RX_PD_SOP) ==
          MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == MTK_HUSB311_TYPEC_RX_PD_SOP);
    CHECK(MtkHusb311TypecValidateSink(&Core, Token, &Level) == MtkHusb311TypecSuccess);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] = 0U;
    CHECK(MtkHusb311TypecValidateSink(&Core, Token, &Level) == MtkHusb311TypecSuccess);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] = 0x07U;
    CHECK(MtkHusb311TypecValidateSink(&Core, Token, &Level) == MtkHusb311TypecNotReady);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] = MTK_HUSB311_TYPEC_RX_PD_SOP;
    /* Rp gone from the pin: level 0, still the lease's to judge. */
    Fake.SourceLevel = 0U;
    CHECK(MtkHusb311TypecValidateSink(&Core, Token, &Level) == MtkHusb311TypecSuccess);
    CHECK(Level == 0U);
    Fake.SourceLevel = 1U;
    /* A role someone else wrote. */
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = 0x05U;
    CHECK(MtkHusb311TypecValidateSink(&Core, Token, &Level) == MtkHusb311TypecNotReady);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = MTK_HUSB311_TYPEC_ROLE_SINK;
    CHECK(MtkHusb311TypecValidateSink(&Core, Token, &Level) == MtkHusb311TypecSuccess);
    /* DR_Swap to DFP and back; a sink stays a sink. */
    CHECK(MtkHusb311TypecSetPdRoles(&Core, Token, 1U, 1U) == MtkHusb311TypecInvalid);
    CHECK(MtkHusb311TypecSetPdRoles(&Core, Token, 0U, 2U) == MtkHusb311TypecInvalid);
    CHECK(MtkHusb311TypecSetPdRoles(&Core, Token, 0U, 1U) == MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x0EU);
    Updates = Fake.UpdateCount;
    CHECK(MtkHusb311TypecSetPdRoles(&Core, Token, 0U, 1U) == MtkHusb311TypecSuccess);
    CHECK(Fake.UpdateCount == Updates);
    CHECK(MtkHusb311TypecSetPdRoles(&Core, Token, 0U, 0U) == MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
    CHECK(MtkHusb311TypecSetPdRoles(&Core, Token, 0U, 1U) == MtkHusb311TypecSuccess);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] = 0x06U;
    CHECK(MtkHusb311TypecSetPdRoles(&Core, Token, 0U, 0U) == MtkHusb311TypecNotReady);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] = 0x0EU;
    /* The release gives back what the lease took and leaves the role, with
     * VBUS still there. */
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Core.State == MtkHusb311TypecStateIdle && Core.Sink == 0U && Core.VbusExternal == 0U);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == MTK_HUSB311_TYPEC_ROLE_SINK);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
    CHECK((Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] & 1U) == 0U);
    CHECK(MtkHusb311TypecValidateSink(&Core, Token, &Level) == MtkHusb311TypecStaleToken);
    /* And again, as a reattach would. */
    CHECK(MtkHusb311TypecAcquireSink(&Core, &Other) == MtkHusb311TypecSuccess && Other != Token);
    CHECK(MtkHusb311TypecReleaseSource(&Core, Other) == MtkHusb311TypecSuccess);
  }

  /* Refused, each leaving nothing behind: no VBUS, the boost on, a role that
   * is not the sink presentation, Rp on no pin or on both, VCONN on, a fault,
   * a failed read. */
  for (Case = 0U; Case < 8U; ++Case) {
    InitializeSinkFake(&Fake, &Core, MTK_HUSB311_TYPEC_CC_PIN_1);
    if (Case == 0U) Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] = 0x08U;
    if (Case == 1U) Fake.Guards.ScBoostEnabled = 1U;
    if (Case == 2U) Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = 0x52U;
    if (Case == 3U) Fake.SourceLevel = 0U;
    if (Case == 4U) Fake.SourceLevel = 0x0BU;  /* 3.0 A on CC1, 1.5 A on CC2 */
    if (Case == 5U) Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] = 0x01U;
    if (Case == 6U) Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] = 0x02U;
    if (Case == 7U) {
      Fake.FailReadEnabled = 1U;
      Fake.FailReadRegister = MTK_HUSB311_TYPEC_REG_CC_STATUS;
    }
    CHECK(MtkHusb311TypecAcquireSink(&Core, &Token) ==
          (Case == 7U ? MtkHusb311TypecIoError : MtkHusb311TypecNotReady));
    CHECK(Token == 0U && Core.State == MtkHusb311TypecStateIdle && Core.Sink == 0U);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U);
    CHECK((Fake.Registers[MTK_HUSB311_TYPEC_REG_TCPC_CONTROL] & 1U) == 0U);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
    if (Case != 2U) {
      CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == MTK_HUSB311_TYPEC_ROLE_SINK);
    }
  }
}

/* PR_Swap of an owned source: Rd on the attached pin (and on the other one
 * unless VCONN is there), then a sink lease; the release gives the probe's
 * role back. */
static void
CheckPresentSink(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  MTK_HUSB311_U8 Level;
  unsigned Partner;
  static const MTK_HUSB311_U8 Swapped[3] = {0x0AU, 0x0EU, 0x0BU};

  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
  CHECK(MtkHusb311TypecPresentSink(&Core, Token) == MtkHusb311TypecInvalid);
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);

  for (Partner = 0U; Partner < 3U; ++Partner) {
    InitializeFake(&Fake, &Core);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] = MTK_HUSB311_TYPEC_IDLE_RUN;
    Fake.AttachPin = Partner == 2U ? MTK_HUSB311_TYPEC_CC_PIN_2 : MTK_HUSB311_TYPEC_CC_PIN_1;
    Fake.RaPin = Partner == 0U ? 0U : (MTK_HUSB311_U8)(3U - Fake.AttachPin);
    CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN |
                                    MTK_HUSB311_TYPEC_OPTION_PD) == MtkHusb311TypecSuccess);
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
    CHECK(MtkHusb311TypecPresentSink(&Core, Token + 1U) == MtkHusb311TypecStaleToken);
    /* Our VBUS must be off first. */
    Fake.Guards.ScBoostEnabled = 1U;
    CHECK(MtkHusb311TypecPresentSink(&Core, Token) == MtkHusb311TypecNotReady);
    Fake.Guards.ScBoostEnabled = 0U;
    /* A role someone else changed is not swapped. */
    Level = Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL];
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = 0x0AU;
    CHECK(MtkHusb311TypecPresentSink(&Core, Token) == MtkHusb311TypecNotReady);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = Level;
    CHECK(MtkHusb311TypecPresentSink(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == Swapped[Partner]);
    CHECK(Core.Sink == 1U && Core.Partner == MTK_HUSB311_TYPEC_PARTNER_SOURCE);
    CHECK(((Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] & 1U) != 0U) == (Partner != 0U));
    CHECK(MtkHusb311TypecPresentSink(&Core, Token) == MtkHusb311TypecInvalid);
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecInvalid);
    /* The new source's Rp on the attached pin. */
    Fake.SourcePin = Fake.AttachPin;
    Fake.SourceLevel = 2U;
    CHECK(MtkHusb311TypecValidateSink(&Core, Token, &Level) == MtkHusb311TypecSuccess && Level == 2U);
    CHECK(MtkHusb311TypecSetPdRoles(&Core, Token, 0U, 1U) == MtkHusb311TypecSuccess);
    /* Released with the new source's VBUS still on. */
    Fake.Guards.HusbVbusSafe0V = 0U;
    Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] |= 4U;
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Core.State == MtkHusb311TypecStateIdle && Core.Sink == 0U);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
    CHECK((Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] & 1U) == 0U);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
  }
}

static void
CheckSourceRp(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  MTK_HUSB311_U8 Base;
  unsigned Partner, Updates;

  /* Without the PD option the level stays. */
  InitializeFake(&Fake, &Core);
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
  CHECK(MtkHusb311TypecSetSourceRp(&Core, Token, MTK_HUSB311_TYPEC_RP_3000) ==
        MtkHusb311TypecInvalid);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == MTK_HUSB311_TYPEC_ROLE_SOURCE_RP_DFT);
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);

  for (Partner = 0U; Partner < 3U; ++Partner) {
    InitializeFake(&Fake, &Core);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] = MTK_HUSB311_TYPEC_IDLE_RUN;
    /* A sink on CC1, an Rd+Ra adapter either way round. */
    Fake.AttachPin = Partner == 2U ? MTK_HUSB311_TYPEC_CC_PIN_2 : MTK_HUSB311_TYPEC_CC_PIN_1;
    Fake.RaPin = Partner == 0U ? 0U : (MTK_HUSB311_U8)(3U - Fake.AttachPin);
    CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN |
                                    MTK_HUSB311_TYPEC_OPTION_PD) == MtkHusb311TypecSuccess);
    CHECK(MtkHusb311TypecSetSourceRp(&Core, 1U, MTK_HUSB311_TYPEC_RP_3000) ==
          MtkHusb311TypecStaleToken);
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
    Base = Partner == 0U ? MTK_HUSB311_TYPEC_ROLE_SOURCE_RP_DFT :
           Partner == 1U ? MTK_HUSB311_TYPEC_ROLE_VCONN_CC1 : MTK_HUSB311_TYPEC_ROLE_VCONN_CC2;
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == Base);
    CHECK(MtkHusb311TypecSetSourceRp(&Core, Token, 3U) == MtkHusb311TypecInvalid);
    CHECK(MtkHusb311TypecSetSourceRp(&Core, Token, MTK_HUSB311_TYPEC_RP_3000) ==
          MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == (MTK_HUSB311_U8)(Base | 0x20U));
    CHECK(Core.ExpectedRoleControl == (MTK_HUSB311_U8)(Base | 0x20U));
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    /* Unchanged level: no write. */
    Updates = Fake.UpdateCount;
    CHECK(MtkHusb311TypecSetSourceRp(&Core, Token, MTK_HUSB311_TYPEC_RP_3000) ==
          MtkHusb311TypecSuccess);
    CHECK(Fake.UpdateCount == Updates);
    /* SinkTxNG, then the default level again. */
    CHECK(MtkHusb311TypecSetSourceRp(&Core, Token, MTK_HUSB311_TYPEC_RP_1500) ==
          MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == (MTK_HUSB311_U8)(Base | 0x10U));
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    /* A level this core did not set is drift, for the checks and the call. */
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = (MTK_HUSB311_U8)(Base | 0x20U);
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecConflict);
    CHECK(MtkHusb311TypecSetSourceRp(&Core, Token, MTK_HUSB311_TYPEC_RP_DEFAULT) ==
          MtkHusb311TypecNotReady);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == (MTK_HUSB311_U8)(Base | 0x20U));
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] = (MTK_HUSB311_U8)(Base | 0x10U);
    CHECK(MtkHusb311TypecSetSourceRp(&Core, Token, MTK_HUSB311_TYPEC_RP_DEFAULT) ==
          MtkHusb311TypecSuccess);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == Base);
    CHECK(MtkHusb311TypecSetSourceRp(&Core, Token, MTK_HUSB311_TYPEC_RP_3000) ==
          MtkHusb311TypecSuccess);
    if (Partner != 0U) {
      /* VCONN off and on again for a PD Hard Reset, after which the TCPC
       * may have cleared RECEIVE_DETECT; any other value is refused and
       * leaves VCONN off. */
      CHECK(MtkHusb311TypecSetPdRx(&Core, Token, MTK_HUSB311_TYPEC_RX_PD_SOP_CABLE) ==
            MtkHusb311TypecSuccess);
      CHECK(MtkHusb311TypecStopVconn(&Core, Token) == MtkHusb311TypecSuccess);
      Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] = 0x07U;
      CHECK(MtkHusb311TypecResumeVconn(&Core, Token) != MtkHusb311TypecSuccess);
      CHECK((Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] & 0x01U) == 0U);
      Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] = 0U;
      CHECK(MtkHusb311TypecResumeVconn(&Core, Token) == MtkHusb311TypecSuccess);
      CHECK((Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_CONTROL] & 0x01U) != 0U);
      CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
      CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == (MTK_HUSB311_U8)(Base | 0x20U));
    }
    /* The release gives the probe's level back with the rest. */
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Core.State == MtkHusb311TypecStateIdle);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
    CHECK(MtkHusb311TypecSetSourceRp(&Core, Token, MTK_HUSB311_TYPEC_RP_3000) ==
          MtkHusb311TypecStaleToken);
  }

  /* An accessory keeps the default level. */
  InitializeFake(&Fake, &Core);
  Fake.RaPin = 3U;
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_NONE;
  CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN |
                                  MTK_HUSB311_TYPEC_OPTION_PD |
                                  MTK_HUSB311_TYPEC_OPTION_ACCESSORY) == MtkHusb311TypecSuccess);
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
  CHECK(Core.Partner == MTK_HUSB311_TYPEC_PARTNER_AUDIO);
  CHECK(MtkHusb311TypecSetSourceRp(&Core, Token, MTK_HUSB311_TYPEC_RP_3000) ==
        MtkHusb311TypecInvalid);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == MTK_HUSB311_TYPEC_ROLE_SOURCE_RP_DFT);
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
}

/* Accessories: Ra+Ra and Rd+Rd attach after the debounce with Rp on both
 * pins, no VCONN and no orientation, and stay until either pin opens. Ra
 * alone still attaches nothing. */
static void
CheckAccessories(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  unsigned Kind;

  for (Kind = 0U; Kind < 2U; ++Kind) {
    InitializeFake(&Fake, &Core);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] = MTK_HUSB311_TYPEC_IDLE_RUN;
    Fake.RaPin = Kind == 0U ? 3U : 0U;
    Fake.AttachPin = Kind == 0U ? MTK_HUSB311_TYPEC_CC_PIN_NONE : 3U;
    Fake.AttachAfterMs = 40U;
    CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN |
                                    MTK_HUSB311_TYPEC_OPTION_RUNTIME |
                                    MTK_HUSB311_TYPEC_OPTION_PD |
                                    MTK_HUSB311_TYPEC_OPTION_ACCESSORY) == MtkHusb311TypecSuccess);
    CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
    /* The CC debounce: the same pair for a whole attach debounce. */
    CHECK(Fake.NowMs >= Fake.AttachAfterMs + MTK_HUSB311_TYPEC_ATTACH_DEBOUNCE_MS);
    CHECK(Core.Partner == (Kind == 0U ? MTK_HUSB311_TYPEC_PARTNER_AUDIO :
                                        MTK_HUSB311_TYPEC_PARTNER_DEBUG));
    CHECK(Core.AttachedCcPin == MTK_HUSB311_TYPEC_CC_PIN_BOTH);
    CHECK(Core.ProbeCcStatus == (Kind == 0U ? 0x05U : 0x0AU));
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == MTK_HUSB311_TYPEC_ROLE_SOURCE_RP_DFT);
    CHECK(FindUpdate(&Fake, 0U, MTK_HUSB311_TYPEC_REG_POWER_CONTROL) == Fake.UpdateCount);
    CHECK(FindUpdate(&Fake, 0U, MTK_HUSB311_TYPEC_REG_TCPC_CONTROL) == Fake.UpdateCount);
    CHECK(FindUpdate(&Fake, 0U, MTK_HUSB311_TYPEC_REG_IDLE_CTRL) == Fake.UpdateCount);
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    /* One pin open, or both, is a detach; Ra and Rd mixed is not (stock
     * typec_is_cc_attach). */
    Fake.RaPin = MTK_HUSB311_TYPEC_CC_PIN_1;
    Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_2;
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_NONE;
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecConflict);
    Fake.RaPin = 0U;
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecConflict);
    Fake.RaPin = Kind == 0U ? 3U : 0U;
    Fake.AttachPin = Kind == 0U ? MTK_HUSB311_TYPEC_CC_PIN_NONE : 3U;
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    /* VBUS the audio accessory supplies later holds up neither the checks
     * nor the release; for the debug accessory the source checks stay. */
    Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] |= 4U;
    Fake.Guards.HusbVbusSafe0V = 0U;
    CHECK(Core.VbusExternal == (Kind == 0U ? 1U : 0U));
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    if (Kind != 0U) {
      CHECK(MtkHusb311TypecStepCleanup(&Core, Token) == MtkHusb311TypecNotReady);
      CHECK(Core.State == MtkHusb311TypecStateOwned);
      Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] &= (MTK_HUSB311_U8)~4U;
      Fake.Guards.HusbVbusSafe0V = 1U;
    }
    CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Core.State == MtkHusb311TypecStateIdle);
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == 0x07U &&
          Fake.Registers[MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER] == 0x06U);
  }

  /* A pair that changes during the debounce starts it again. */
  InitializeFake(&Fake, &Core);
  Fake.RaPin = 3U;
  CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN |
                                  MTK_HUSB311_TYPEC_OPTION_ACCESSORY) == MtkHusb311TypecSuccess);
  CHECK(MtkHusb311TypecBeginSourceProbe(&Core) == MtkHusb311TypecPending);
  while (Fake.NowMs < 100U) {
    CHECK(MtkHusb311TypecPollSourceProbe(&Core, &Token) == MtkHusb311TypecPending);
    Fake.NowMs += MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
  }
  Fake.RaPin = 0U;
  Fake.AttachPin = 3U;
  {
    MTK_HUSB311_U32 Changed = Fake.NowMs;
    MTK_HUSB311_TYPEC_STATUS Status;
    do {
      Status = MtkHusb311TypecPollSourceProbe(&Core, &Token);
      Fake.NowMs += MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
    } while (Status == MtkHusb311TypecPending);
    CHECK(Status == MtkHusb311TypecSuccess && Core.Partner == MTK_HUSB311_TYPEC_PARTNER_DEBUG);
    CHECK(Fake.NowMs >= Changed + MTK_HUSB311_TYPEC_ATTACH_DEBOUNCE_MS);
  }
  CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);

  /* VBUS from another supply: the accessory probe attaches an audio
   * accessory, and nothing else; the plain probe refuses to start. */
  {
    unsigned Partner;

    for (Partner = 0U; Partner < 4U; ++Partner) {
      MTK_HUSB311_TYPEC_STATUS Status;

      InitializeFake(&Fake, &Core);
      Fake.Registers[MTK_HUSB311_TYPEC_REG_IDLE_CTRL] = MTK_HUSB311_TYPEC_IDLE_RUN;
      Fake.Registers[MTK_HUSB311_TYPEC_REG_POWER_STATUS] |= 4U;
      Fake.Guards.HusbVbusSafe0V = 0U;
      /* 0 audio, 1 debug, 2 a sink, 3 an alternate mode adapter */
      Fake.RaPin = Partner == 0U ? 3U : Partner == 3U ? MTK_HUSB311_TYPEC_CC_PIN_2 : 0U;
      Fake.AttachPin = Partner == 1U ? 3U : Partner >= 2U ? MTK_HUSB311_TYPEC_CC_PIN_1 :
                                                            MTK_HUSB311_TYPEC_CC_PIN_NONE;
      CHECK(MtkHusb311TypecBeginAccessoryProbe(&Core) == MtkHusb311TypecInvalid);
      CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN |
                                      MTK_HUSB311_TYPEC_OPTION_RUNTIME |
                                      MTK_HUSB311_TYPEC_OPTION_ACCESSORY) == MtkHusb311TypecSuccess);
      CHECK(MtkHusb311TypecBeginSourceProbe(&Core) == MtkHusb311TypecNotReady);
      CHECK(Core.State == MtkHusb311TypecStateIdle && !Core.VbusExternal);
      Status = MtkHusb311TypecBeginAccessoryProbe(&Core);
      CHECK(Status == MtkHusb311TypecPending && Core.VbusExternal);
      while (Status == MtkHusb311TypecPending) {
        Fake.NowMs += MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
        CHECK(Fake.NowMs < 10000U);
        Status = MtkHusb311TypecPollSourceProbe(&Core, &Token);
      }
      if (Partner == 0U) {
        CHECK(Status == MtkHusb311TypecSuccess && Core.Partner == MTK_HUSB311_TYPEC_PARTNER_AUDIO);
        CHECK(FindUpdate(&Fake, 0U, MTK_HUSB311_TYPEC_REG_POWER_CONTROL) == Fake.UpdateCount);
        CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
        /* Released with VBUS still there. */
        Fake.RaPin = 0U;
        CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecConflict);
        CHECK(MtkHusb311TypecReleaseSource(&Core, Token) == MtkHusb311TypecSuccess);
      } else {
        CHECK(Status == MtkHusb311TypecTimeout && Core.Partner == MTK_HUSB311_TYPEC_PARTNER_NONE);
        CHECK(FindUpdate(&Fake, 0U, MTK_HUSB311_TYPEC_REG_POWER_CONTROL) == Fake.UpdateCount);
      }
      CHECK(Core.State == MtkHusb311TypecStateIdle && !Core.VbusExternal);
      CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
      /* The boost is never acceptable. */
      Fake.Guards.ScBoostEnabled = 1U;
      CHECK(MtkHusb311TypecBeginAccessoryProbe(&Core) == MtkHusb311TypecNotReady);
      CHECK(Core.State == MtkHusb311TypecStateIdle && !Core.VbusExternal);
    }
  }

  /* Ra alone is a cable with nothing at the far end. */
  InitializeFake(&Fake, &Core);
  Fake.RaPin = MTK_HUSB311_TYPEC_CC_PIN_2;
  CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_VCONN |
                                  MTK_HUSB311_TYPEC_OPTION_ACCESSORY) == MtkHusb311TypecSuccess);
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecTimeout);
  CHECK(Core.State == MtkHusb311TypecStateIdle && Core.ProbePartner == MTK_HUSB311_TYPEC_PARTNER_CABLE);
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_ROLE_CONTROL] == 0x52U);
}

/* MTK_HUSB311_TYPEC_OPTION_RUNTIME, as the stock alert handler works: faults
 * and vendor alerts are written back and counted and refuse nothing. */
static void
CheckRuntime(void)
{
  FAKE_TCPC Fake;
  MTK_HUSB311_TYPEC_CORE Core;
  MTK_HUSB311_TOKEN Token;
  MTK_HUSB311_U8 Level;
  unsigned Index;

  /* The power-up: a fault that latches again does not refuse it, and
   * reception is off (PD_RX_CAP_PE_IDLE). The firmware keeps both as is. */
  for (Index = 0U; Index < 2U; ++Index) {
    InitializeFake(&Fake, &Core);
    if (Index == 0U) {
      CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_RUNTIME) == MtkHusb311TypecSuccess);
    }
    Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] = 0x80U;
    Fake.StickyFault = 1U;
    CHECK(MtkHusb311TypecPowerUp(&Core) ==
          (Index == 0U ? MtkHusb311TypecSuccess : MtkHusb311TypecNotReady));
    CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_RX_DETECT] == (Index == 0U ? 0U : 0x07U));
  }

  /* A source: a VCONN over-voltage and every vendor alert at the probe. */
  InitializeFake(&Fake, &Core);
  CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_RUNTIME) == MtkHusb311TypecSuccess);
  Fake.Registers[MTK_HUSB311_TYPEC_REG_BMC_CTRL] = 0x27U;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] = MTK_HUSB311_TYPEC_FAULT_VCONN_OV_MASK;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT_HIGH] = 0x02U;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_VENDOR_ALERT] = 0x27U;
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_1;
  CHECK(MtkHusb311TypecAcquireSource(&Core, &Token) == MtkHusb311TypecSuccess);
  CHECK(Core.Faults == 1U && Core.FaultBits == MTK_HUSB311_TYPEC_FAULT_VCONN_OV_MASK);
  /* husb311_fault_status_clear: the discharge goes off with the fault. */
  CHECK(Fake.Registers[MTK_HUSB311_TYPEC_REG_BMC_CTRL] == 0x07U);
  CHECK(!Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] &&
        !Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT_HIGH] &&
        !Fake.Registers[MTK_HUSB311_TYPEC_REG_VENDOR_ALERT]);
  /* Any fault while it is attached, and another termination on its pin. */
  for (Index = 0U; Index < 8U; ++Index) {
    Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] = (MTK_HUSB311_U8)(1U << Index);
    Fake.Registers[MTK_HUSB311_TYPEC_REG_ALERT_HIGH] = 0x02U;
    Fake.Registers[MTK_HUSB311_TYPEC_REG_VENDOR_ALERT] = (MTK_HUSB311_U8)(1U << Index);
    CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
    CHECK(Core.Faults == 2U + Index && Core.FaultBits == (0x80U | ((2U << Index) - 1U)));
  }
  Fake.AttachPin = MTK_HUSB311_TYPEC_CC_PIN_NONE;
  Fake.RaPin = 3U;
  CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecSuccess);
  Fake.RaPin = MTK_HUSB311_TYPEC_CC_PIN_2;
  CHECK(MtkHusb311TypecValidateSource(&Core, Token) == MtkHusb311TypecConflict);

  /* A sink. */
  InitializeSinkFake(&Fake, &Core, MTK_HUSB311_TYPEC_CC_PIN_1);
  CHECK(MtkHusb311TypecSetOptions(&Core, MTK_HUSB311_TYPEC_OPTION_RUNTIME |
                                  MTK_HUSB311_TYPEC_OPTION_PD) == MtkHusb311TypecSuccess);
  Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] = 0x01U;
  Fake.Registers[MTK_HUSB311_TYPEC_REG_VENDOR_ALERT] = 0x04U;
  CHECK(MtkHusb311TypecAcquireSink(&Core, &Token) == MtkHusb311TypecSuccess && Core.Faults == 1U);
  Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS] = 0x02U;
  CHECK(MtkHusb311TypecValidateSink(&Core, Token, &Level) == MtkHusb311TypecSuccess);
  CHECK(Level == 3U && Core.Faults == 2U && !Fake.Registers[MTK_HUSB311_TYPEC_REG_FAULT_STATUS]);
}

int
main(void)
{
  CheckVbusEventAck();
  CheckRetryWithStaleOpenCc();
  CheckOpenAfterDetach();
  CheckPartialOpenAfterDetach();
  CheckSourcePulledAfterRpSelection();
  CheckCcSearchAfterDetach();
  CheckTimerDrivenProbeDoesNotDelay();
  CheckBoundedSourceProbe();
  CheckFirstFailureSurvivesCleanup();
  CheckAcquireAndRelease();
  CheckRejectsUnsafeInputs();
  CheckPowerUp();
  CheckTxCompletionQuarantineAndRecovery();
  CheckNoAttachAndReverseCleanup();
  CheckWriteFailureSideEffects();
  CheckReadAndDelayFailures();
  CheckChangingTxResultHasBoundedQuarantine();
  CheckRoleDriftDuringOpenWait();
  CheckRoleDriftAfterOpenWait();
  CheckApplyUpdateReadbackAndOwnership();
  CheckReservedRoleDriftStaysQuarantined();
  CheckDriftDoesNotGetOverwritten();
  CheckCleanupRetryAndBaselineTxAlert();
  CheckVconnPartner();
  CheckPdReceive();
  CheckSourceRp();
  CheckSink();
  CheckPresentSink();
  CheckAccessories();
  CheckRuntime();
  printf("HUSB311 Type-C core: %u checks passed (stock power-up, source/DFP attach, bounded TX quiet period, guarded rollback and quarantine, VCONN partners, PD reception, source Rp level, PD sink lease and PR_Swap, audio and debug accessories, run-time faults)\n", Checks);
  return 0;
}
