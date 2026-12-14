// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Library/MtkHusb311TypecCore.h>
#include <Library/StockPowerCore.h>

#define HUSB311_TYPEC_SIGNATURE 0x48333131U
#define HUSB311_EXPECTED_VENDOR_ID 0x2E99U
#define HUSB311_EXPECTED_DEVICE_ID 0x0311U
#define HUSB311_ROLE_OPEN_UPDATE_MASK \
  (MTK_HUSB311_TYPEC_ROLE_DRP_MASK | MTK_HUSB311_TYPEC_ROLE_CC_MASK)
#define HUSB311_ROLE_WRITABLE_MASK 0x7FU
#define HUSB311_STOCK_OPEN_ROLE 0x2FU
#define HUSB311_SINK_RD_ROLE 0x0AU
#define HUSB311_ROLE_MAX_ATTEMPTS 5U
#define HUSB311_PARTIAL_ROLE_SETTLE_MS 20U

static void
ZeroBytes(
  void *Buffer,
  MTK_HUSB311_U32 Length
  )
{
  MTK_HUSB311_U8 *Bytes;
  MTK_HUSB311_U32 Index;

  Bytes = (MTK_HUSB311_U8 *)Buffer;
  for (Index = 0U; Index < Length; ++Index) {
    Bytes[Index] = 0U;
  }
}

static MTK_HUSB311_TYPEC_STATUS
ReadRegister(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Register,
  MTK_HUSB311_U8 Length,
  MTK_HUSB311_U8 *Bytes
  )
{
  MTK_HUSB311_TYPEC_STATUS Status;

  if ((Core == 0) || (Core->Io.ReadRegisters == 0) || (Bytes == 0) ||
      (Length == 0U)) {
    return MtkHusb311TypecInvalid;
  }
  Core->Diagnostic.Register = Register;
  Core->Diagnostic.Length = Length;
  Core->Diagnostic.Value = 0xFFFFU;
  Status = Core->Io.ReadRegisters(Core->Io.Context, Register, Length, Bytes);
  Core->Diagnostic.ReadStatus = Status;
  if (Status == MtkHusb311TypecSuccess) {
    Core->Diagnostic.Value = Bytes[0];
    if (Length > 1U) {
      Core->Diagnostic.Value |= (MTK_HUSB311_U16)Bytes[1] << 8;
    }
  }
  return Status;
}

/* Select an already-read value that actually rejected the request. No I/O. */
static MTK_HUSB311_TYPEC_STATUS
RejectRegister(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Register,
  MTK_HUSB311_U8 Length,
  MTK_HUSB311_U16 Value
  )
{
  Core->Diagnostic.Register = Register;
  Core->Diagnostic.Length = Length;
  Core->Diagnostic.Value = Value;
  Core->Diagnostic.ReadStatus = MtkHusb311TypecSuccess;
  return MtkHusb311TypecNotReady;
}

static MTK_HUSB311_TYPEC_STATUS
Read8(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Register,
  MTK_HUSB311_U8 *Value
  )
{
  MTK_HUSB311_U8 Result;
  MTK_HUSB311_TYPEC_STATUS Status;

  if (Value == 0) {
    return MtkHusb311TypecInvalid;
  }
  Status = ReadRegister(Core, Register, 1U, &Result);
  if (Status == MtkHusb311TypecSuccess) {
    *Value = Result;
  }
  return Status;
}

static SP_POWER_STATUS
ReadStockAdapter(
  void *Context,
  SP_U8 FirstRegister,
  SP_U8 Length,
  SP_U8 *Bytes
  )
{
  MTK_HUSB311_TYPEC_CORE *Core;

  Core = (MTK_HUSB311_TYPEC_CORE *)Context;
  if (ReadRegister(Core, FirstRegister, Length, Bytes) ==
      MtkHusb311TypecSuccess) {
    return SpPowerOk;
  }
  return SpPowerIoError;
}

static MTK_HUSB311_TYPEC_STATUS
ReadIdentity(
  MTK_HUSB311_TYPEC_CORE *Core
  )
{
  SP_HUSB311_IDENTITY Identity;

  if (SpReadHusb311Identity(ReadStockAdapter, Core, &Identity) != SpPowerOk) {
    return MtkHusb311TypecIoError;
  }
  if ((Identity.VendorId != HUSB311_EXPECTED_VENDOR_ID) ||
      (Identity.DeviceId != HUSB311_EXPECTED_DEVICE_ID) ||
      (Identity.StockDriverRecognizesId == 0U)) {
    return Identity.VendorId != HUSB311_EXPECTED_VENDOR_ID ?
      RejectRegister(Core, MTK_HUSB311_TYPEC_REG_VENDOR_ID, 2U, Identity.VendorId) :
      RejectRegister(Core, MTK_HUSB311_TYPEC_REG_DEVICE_ID, 2U, Identity.DeviceId);
  }
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
ReadSafe0V(
  MTK_HUSB311_TYPEC_CORE *Core,
  int *Safe
  )
{
  SP_HUSB311_POWER_STATUS Power;

  if (Safe == 0) {
    return MtkHusb311TypecInvalid;
  }
  if (SpReadHusb311PowerStatus(ReadStockAdapter, Core, &Power) != SpPowerOk) {
    return MtkHusb311TypecIoError;
  }
  *Safe = SpHusb311VbusSafe0V(Power.PowerStatus, Power.VendorStatusReg97);
  if (!*Safe) {
    (void)((Power.PowerStatus & 0x04U) != 0U ?
      RejectRegister(Core, MTK_HUSB311_TYPEC_REG_POWER_STATUS, 1U, Power.PowerStatus) :
      RejectRegister(Core, MTK_HUSB311_TYPEC_REG_VENDOR_STATUS, 1U, Power.VendorStatusReg97));
  }
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
ReadCc(
  MTK_HUSB311_TYPEC_CORE *Core,
  SP_HUSB311_CC_STATUS *Cc
  )
{
  if (Cc == 0) {
    return MtkHusb311TypecInvalid;
  }
  if (SpReadHusb311CcStatus(ReadStockAdapter, Core, Cc) != SpPowerOk) {
    return MtkHusb311TypecIoError;
  }
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
ReadAlert(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U16 *Alert
  )
{
  MTK_HUSB311_U8 Bytes[2];
  MTK_HUSB311_U8 VendorAlert;
  MTK_HUSB311_U8 Clearable;
  MTK_HUSB311_U16 TxResult = 0U;
  MTK_HUSB311_TYPEC_STATUS Status;
  unsigned Pass;

  if (Alert == 0) {
    return MtkHusb311TypecInvalid;
  }
  Clearable = (MTK_HUSB311_U8)(MTK_HUSB311_TYPEC_ALERT_VBUS_80_MASK |
    (((Core->Options & MTK_HUSB311_TYPEC_OPTION_CC_EVENTS) != 0U) ?
     MTK_HUSB311_TYPEC_VENDOR_CC_EVENTS : 0U));
  for (Pass = 0U; Pass < 2U; ++Pass) {
    Status = ReadRegister(Core, MTK_HUSB311_TYPEC_REG_ALERT, 2U, Bytes);
    if (Status != MtkHusb311TypecSuccess) {
      return Status;
    }
    *Alert = (MTK_HUSB311_U16)((MTK_HUSB311_U16)Bytes[0] |
                              ((MTK_HUSB311_U16)Bytes[1] << 8));
    Status = Read8(Core, MTK_HUSB311_TYPEC_REG_VENDOR_ALERT, &VendorAlert);
    if (Status != MtkHusb311TypecSuccess) {
      return Status;
    }
    if ((VendorAlert & (MTK_HUSB311_U8)~Clearable) != 0U) {
      return RejectRegister(Core, MTK_HUSB311_TYPEC_REG_VENDOR_ALERT, 1U, VendorAlert);
    }
    if (((*Alert & (MTK_HUSB311_U16)~(
           MTK_HUSB311_TYPEC_ALERT_ALLOWED_MASK |
           MTK_HUSB311_TYPEC_ALERT_TX_RESULT_MASK)) != 0U) ||
        ((Pass != 0U) && ((*Alert & MTK_HUSB311_TYPEC_ALERT_TX_RESULT_MASK) != TxResult))) {
      return RejectRegister(Core, MTK_HUSB311_TYPEC_REG_ALERT, 2U, *Alert);
    }
    if (VendorAlert == 0U) {
      return MtkHusb311TypecSuccess;
    }
    if (Pass != 0U) {
      return RejectRegister(Core, MTK_HUSB311_TYPEC_REG_VENDOR_ALERT, 1U, VendorAlert);
    }
    TxResult = (MTK_HUSB311_U16)(*Alert & MTK_HUSB311_TYPEC_ALERT_TX_RESULT_MASK);
    /* A latched VBUS or CC event is not a voltage sample or a source-role
     * token. Without options this is VBUS_80 alone. */
    Status = Core->Io.UpdateRegister(Core->Io.Context,
      MTK_HUSB311_TYPEC_REG_VENDOR_ALERT, VendorAlert, VendorAlert);
    if (Status != MtkHusb311TypecSuccess) {
      return Status;
    }
  }
  return MtkHusb311TypecNotReady;
}

static MTK_HUSB311_TYPEC_STATUS
ReadProtocolState(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U16 *TxResult
  )
{
  MTK_HUSB311_U8 TcpcControl;
  MTK_HUSB311_U8 PowerControl;
  MTK_HUSB311_U8 Fault;
  MTK_HUSB311_U16 Alert;
  MTK_HUSB311_TYPEC_STATUS Status;

  if (TxResult == 0) {
    return MtkHusb311TypecInvalid;
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_TCPC_CONTROL, &TcpcControl);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_POWER_CONTROL, &PowerControl);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  /* While VCONN is on, the plug orientation decides which pin gets it, so it
   * must stay what this core set or found, written or not. */
  if (((TcpcControl & MTK_HUSB311_TYPEC_TCPC_BIST_MASK) != 0U) ||
      (((Core->OwnedFields & (MTK_HUSB311_TYPEC_TOKEN_FIELD_ORIENT |
                              MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN)) != 0U) &&
       (((TcpcControl ^ Core->ExpectedTcpcControl) &
         MTK_HUSB311_TYPEC_TCPC_ORIENT_MASK) != 0U))) {
    return RejectRegister(Core, MTK_HUSB311_TYPEC_REG_TCPC_CONTROL, 1U, TcpcControl);
  }
  /* VCONN is on only while this core owns it. */
  if ((PowerControl & MTK_HUSB311_TYPEC_POWER_VCONN_MASK) !=
      (((Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN) != 0U) ?
       (Core->ExpectedPowerControl & MTK_HUSB311_TYPEC_POWER_VCONN_MASK) : 0U)) {
    return RejectRegister(Core, MTK_HUSB311_TYPEC_REG_POWER_CONTROL, 1U, PowerControl);
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_FAULT_STATUS, &Fault);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if (Fault != 0U) {
    return MtkHusb311TypecNotReady;
  }
  Status = ReadAlert(Core, &Alert);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  *TxResult = (MTK_HUSB311_U16)(Alert &
                                  MTK_HUSB311_TYPEC_ALERT_TX_RESULT_MASK);
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
CheckGuards(
  MTK_HUSB311_TYPEC_CORE *Core,
  int RequireSourceOff
  )
{
  MTK_HUSB311_TYPEC_GUARDS Guards;
  MTK_HUSB311_TYPEC_STATUS Status;

  if ((Core == 0) || (Core->Io.ReadGuards == 0)) {
    return MtkHusb311TypecInvalid;
  }
  ZeroBytes(&Guards, (MTK_HUSB311_U32)sizeof(Guards));
  Status = Core->Io.ReadGuards(Core->Io.Context, &Guards);
  Core->Diagnostic.GuardFlags = Status == MtkHusb311TypecSuccess ?
    (MTK_HUSB311_U8)((Guards.PowerBusLeaseHeld == 1U) |
      ((Guards.TcpcInitialized == 1U) << 1) |
      ((Guards.CcDetectionEnabled == 1U) << 2) |
      ((Guards.ScBoostEnabled == 0U) << 3) |
      ((Guards.HusbVbusSafe0V == 1U) << 4) |
      (((Guards.MusbDevCtl & MTK_HUSB311_TYPEC_MUSB_SESSION_MASK) == 0U) << 5) |
      ((Guards.MusbControllerIdle == 1U) << 6)) : 0xFFU;
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if ((Guards.PowerBusLeaseHeld != 1U) ||
      (Guards.TcpcInitialized != 1U) ||
      (Guards.CcDetectionEnabled != 1U)) {
    return MtkHusb311TypecNotReady;
  }
  if (RequireSourceOff) {
    if ((Guards.ScBoostEnabled != 0U) ||
        (Guards.HusbVbusSafe0V != 1U) ||
        ((Guards.IndependentControllerRole != 1U) &&
         (((Guards.MusbDevCtl & MTK_HUSB311_TYPEC_MUSB_SESSION_MASK) != 0U) ||
          (Guards.MusbControllerIdle != 1U)))) {
      return MtkHusb311TypecNotReady;
    }
  }
  return MtkHusb311TypecSuccess;
}

static void
SetConflict(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Register,
  MTK_HUSB311_U8 Mask,
  MTK_HUSB311_U8 Expected,
  MTK_HUSB311_U8 Target,
  MTK_HUSB311_U8 Field,
  MTK_HUSB311_U8 RoleMask,
  int WriteAttempted,
  int Restoring
  )
{
  if (Core->ConflictActive == 0U) {
    Core->ConflictRegister = Register;
    Core->ConflictMask = Mask;
    Core->ConflictExpected = (MTK_HUSB311_U8)(Expected & Mask);
    Core->ConflictTarget = (MTK_HUSB311_U8)(Target & Mask);
    Core->ConflictField = Field;
    Core->ConflictRoleMask = RoleMask;
    Core->ConflictWriteAttempted = (MTK_HUSB311_U8)(WriteAttempted != 0);
    Core->ConflictRestoring = (MTK_HUSB311_U8)(Restoring != 0);
    Core->ConflictActive = 1U;
  }
  Core->LastError = MtkHusb311TypecConflict;
  Core->State = MtkHusb311TypecStateQuarantined;
}

static int
OnlyRpLevelChanged(
  MTK_HUSB311_U8 Before,
  MTK_HUSB311_U8 Target,
  MTK_HUSB311_U8 Observed
  )
{
  return (Observed != Before) &&
         (((Observed ^ Before) & ~MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK) == 0U) &&
         (((Observed ^ Target) & MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK) == 0U);
}

static MTK_HUSB311_TYPEC_STATUS
UpdateExact(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Register,
  MTK_HUSB311_U8 Mask,
  MTK_HUSB311_U8 ExpectedBefore,
  MTK_HUSB311_U8 Target,
  MTK_HUSB311_U8 Field,
  MTK_HUSB311_U8 RoleMask,
  int Restoring,
  MTK_HUSB311_U8 *After,
  MTK_HUSB311_U8 *AppliedMask
  )
{
  MTK_HUSB311_U8 Before;
  MTK_HUSB311_U8 Readback;
  MTK_HUSB311_TYPEC_STATUS UpdateStatus;
  MTK_HUSB311_TYPEC_STATUS Status;
  int FullRoleWrite;
  int Opening;
  int StartingSource;
  int MayApplyRpOnly;

  if ((Core == 0) || (After == 0) || (AppliedMask == 0) ||
      (Core->Io.UpdateRegister == 0)) {
    return MtkHusb311TypecInvalid;
  }
  *AppliedMask = 0U;
  *After = ExpectedBefore;
  Status = Read8(Core, Register, &Before);
  if (Status != MtkHusb311TypecSuccess) {
    Core->State = MtkHusb311TypecStateQuarantined;
    Core->LastError = Status;
    return MtkHusb311TypecQuarantined;
  }
  *After = Before;
  if ((Before & Mask) != (ExpectedBefore & Mask)) {
    SetConflict(Core, Register, Mask, ExpectedBefore, Target, Field,
                RoleMask, 0, Restoring);
    return MtkHusb311TypecConflict;
  }
  if ((Before & Mask) == (Target & Mask)) {
    *After = Before;
    return MtkHusb311TypecSuccess;
  }

  FullRoleWrite = !Restoring &&
                  (Register == MTK_HUSB311_TYPEC_REG_ROLE_CONTROL) &&
                  (Mask == HUSB311_ROLE_WRITABLE_MASK);
  Opening = FullRoleWrite && (Target == HUSB311_STOCK_OPEN_ROLE);
  StartingSource = FullRoleWrite && (Core->State == MtkHusb311TypecStatePreparing) &&
                   (Target == MTK_HUSB311_TYPEC_ROLE_SOURCE_RP_DFT) &&
                   ((Before & ~MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK) ==
                    MTK_HUSB311_TYPEC_ROLE_OPEN_FIELDS);
  UpdateStatus = Core->Io.UpdateRegister(
                   Core->Io.Context, Register, Mask,
                   (MTK_HUSB311_U8)(Target & Mask));
  if (Opening && (Core->State == MtkHusb311TypecStatePreparing)) {
    ++Core->Diagnostic.OpenAttempts;
    Core->Diagnostic.OpenWriteStatus = (MTK_HUSB311_U8)UpdateStatus;
  }
  MayApplyRpOnly = (UpdateStatus == MtkHusb311TypecSuccess) &&
                   (Core->State == MtkHusb311TypecStatePreparing) &&
                   Opening && (Before == HUSB311_SINK_RD_ROLE);
  Status = Read8(Core, Register, &Readback);
  if ((Opening || StartingSource) && (Status == MtkHusb311TypecSuccess) &&
      ((Readback == Before) ||
       (MayApplyRpOnly && OnlyRpLevelChanged(Before, Target, Readback))) &&
      ((UpdateStatus == MtkHusb311TypecSuccess) ||
       (UpdateStatus == MtkHusb311TypecIoError))) {
    /* Let a late write become observable before deciding whether to repeat it. */
    Status = Core->Io.DelayMs(Core->Io.Context,
               Readback != Before ? HUSB311_PARTIAL_ROLE_SETTLE_MS : 1U);
    if (Status == MtkHusb311TypecSuccess) {
      Status = Read8(Core, Register, &Readback);
    }
  }
  if (Status != MtkHusb311TypecSuccess) {
    SetConflict(Core, Register, Mask, Before, Target, Field, RoleMask,
                1, Restoring);
    Core->LastError = Status;
    return MtkHusb311TypecQuarantined;
  }
  *After = Readback;
  if ((Readback & Mask) == (Target & Mask)) {
    *AppliedMask = Mask;
    if (UpdateStatus != MtkHusb311TypecSuccess) {
      Core->LastError = UpdateStatus;
      return MtkHusb311TypecIoError;
    }
    return MtkHusb311TypecSuccess;
  }
  if (MayApplyRpOnly && OnlyRpLevelChanged(Before, Target, Readback)) {
    /* The inactive Rp field changed while both CC pins stayed at Rd or Open. */
    *AppliedMask = MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK;
    Core->LastError = MtkHusb311TypecIoError;
    return Core->LastError;
  }
  if ((Readback & Mask) == (Before & Mask)) {
    Core->LastError = (Opening || StartingSource) &&
                      (UpdateStatus != MtkHusb311TypecSuccess)
                        ? UpdateStatus : MtkHusb311TypecIoError;
    return Core->LastError;
  }
  SetConflict(Core, Register, Mask, Before, Target, Field, RoleMask,
              1, Restoring);
  return MtkHusb311TypecConflict;
}

static void
RecordChangedField(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Field,
  MTK_HUSB311_U8 RoleMask,
  MTK_HUSB311_U8 After
  )
{
  Core->OwnedFields = (MTK_HUSB311_U8)(Core->OwnedFields | Field);
  if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_RX) {
    Core->ExpectedRxDetect = After;
  } else if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_ROLE) {
    Core->RoleOwnedMask = (MTK_HUSB311_U8)(Core->RoleOwnedMask | RoleMask);
    Core->ExpectedRoleControl = After;
  } else if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_HEADER) {
    Core->ExpectedMessageHeader = After;
  } else if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_ORIENT) {
    Core->ExpectedTcpcControl = After;
  } else if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN) {
    Core->ExpectedPowerControl = After;
  } else if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_IDLE) {
    Core->ExpectedIdleControl = After;
  }
}

static void
RecordRestoredField(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Field,
  MTK_HUSB311_U8 RoleMask,
  MTK_HUSB311_U8 After
  )
{
  if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_RX) {
    Core->OwnedFields = (MTK_HUSB311_U8)(Core->OwnedFields & ~Field);
    Core->ExpectedRxDetect = After;
  } else if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_ROLE) {
    Core->RoleOwnedMask = (MTK_HUSB311_U8)(Core->RoleOwnedMask & ~RoleMask);
    if (Core->RoleOwnedMask == 0U) {
      Core->OwnedFields = (MTK_HUSB311_U8)(Core->OwnedFields & ~Field);
    }
    Core->ExpectedRoleControl = After;
  } else if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_HEADER) {
    Core->OwnedFields = (MTK_HUSB311_U8)(Core->OwnedFields & ~Field);
    Core->ExpectedMessageHeader = After;
  } else if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_ORIENT) {
    Core->OwnedFields = (MTK_HUSB311_U8)(Core->OwnedFields & ~Field);
    Core->ExpectedTcpcControl = After;
  } else if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN) {
    Core->OwnedFields = (MTK_HUSB311_U8)(Core->OwnedFields & ~Field);
    Core->ExpectedPowerControl = After;
  } else if (Field == MTK_HUSB311_TYPEC_TOKEN_FIELD_IDLE) {
    Core->OwnedFields = (MTK_HUSB311_U8)(Core->OwnedFields & ~Field);
    Core->ExpectedIdleControl = After;
  }
}

static MTK_HUSB311_TYPEC_STATUS
CheckQuietState(
  MTK_HUSB311_TYPEC_CORE *Core,
  int RequireSourceOff,
  MTK_HUSB311_U16 ExpectedTxResult,
  int CompareTxResult,
  MTK_HUSB311_U16 *ObservedTxResult
  )
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U16 TxResult;
  int Safe;

  Status = CheckGuards(Core, RequireSourceOff);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = ReadIdentity(Core);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = ReadProtocolState(Core, &TxResult);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if (CompareTxResult && (TxResult != ExpectedTxResult)) {
    return MtkHusb311TypecNotReady;
  }
  if (ObservedTxResult != 0) {
    *ObservedTxResult = TxResult;
  }
  if (RequireSourceOff) {
    Status = ReadSafe0V(Core, &Safe);
    if (Status != MtkHusb311TypecSuccess) {
      return Status;
    }
    if (!Safe) {
      return MtkHusb311TypecNotReady;
    }
  }
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
CheckOpenFields(
  MTK_HUSB311_TYPEC_CORE *Core
  )
{
  MTK_HUSB311_U8 Role;
  MTK_HUSB311_U8 Rx;
  MTK_HUSB311_TYPEC_STATUS Status;

  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL, &Role);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_RX_DETECT, &Rx);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if ((Role != Core->ExpectedRoleControl) ||
      ((Role & HUSB311_ROLE_OPEN_UPDATE_MASK) !=
       MTK_HUSB311_TYPEC_ROLE_OPEN_FIELDS) || (Rx != 0U)) {
    return MtkHusb311TypecConflict;
  }
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
CheckOriginalReservedRoleBit(
  MTK_HUSB311_TYPEC_CORE *Core
  )
{
  MTK_HUSB311_U8 Role;
  MTK_HUSB311_TYPEC_STATUS Status;

  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL, &Role);
  if (Status != MtkHusb311TypecSuccess) {
    Core->LastError = Status;
    Core->State = MtkHusb311TypecStateQuarantined;
    return MtkHusb311TypecQuarantined;
  }
  if ((Role & MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK) !=
      (Core->OriginalRoleControl & MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK)) {
    SetConflict(Core, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL,
                MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK,
                Core->OriginalRoleControl, Role,
                MTK_HUSB311_TYPEC_TOKEN_FIELD_ROLE,
                MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK, 0, 0);
    return MtkHusb311TypecQuarantined;
  }
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
PollOpenAndQuiet(MTK_HUSB311_TYPEC_CORE *Core)
{
  MTK_HUSB311_U16 TxResult;
  MTK_HUSB311_TYPEC_STATUS Status;

  Status = CheckQuietState(Core, 1, 0U, 0, &TxResult);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  /* TCPCI disables CC status reporting while both verified pins are open. */
  Status = CheckOpenFields(Core);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Core->CleanupElapsedMs += MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
  if (TxResult != Core->CleanupTxResult) {
    Core->CleanupTxResult = TxResult;
    Core->CleanupQuietMs = 0U;
  } else {
    Core->CleanupQuietMs += MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
  }
  if (Core->CleanupQuietMs >= MTK_HUSB311_TYPEC_TX_QUIESCENCE_MS) {
    return MtkHusb311TypecSuccess;
  }
  return (Core->CleanupElapsedMs >= MTK_HUSB311_TYPEC_TX_QUIESCENCE_TIMEOUT_MS) ?
    MtkHusb311TypecTimeout : MtkHusb311TypecPending;
}

static MTK_HUSB311_TYPEC_STATUS
ApplyUpdate(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Register,
  MTK_HUSB311_U8 Mask,
  MTK_HUSB311_U8 Before,
  MTK_HUSB311_U8 Target,
  MTK_HUSB311_U8 Field,
  MTK_HUSB311_U8 RoleMask,
  MTK_HUSB311_U8 *Expected,
  int *Restoring
  )
{
  MTK_HUSB311_U8 After;
  MTK_HUSB311_U8 AppliedMask;
  MTK_HUSB311_TYPEC_STATUS Status;

  After = (Expected != 0) ? *Expected : Before;
  Status = UpdateExact(Core, Register, Mask, Before, Target, Field, RoleMask,
                       (Restoring != 0) && *Restoring, &After, &AppliedMask);
  if (AppliedMask != 0U) {
    if ((Restoring != 0) && *Restoring) {
      RecordRestoredField(Core, Field, RoleMask, After);
    } else {
      RecordChangedField(Core, Field, (MTK_HUSB311_U8)(RoleMask & AppliedMask), After);
    }
  } else if ((Status == MtkHusb311TypecSuccess) &&
             ((Target & Mask) == (Before & Mask)) &&
             (Restoring != 0) && *Restoring) {
    RecordRestoredField(Core, Field, RoleMask, After);
  }
  if ((Expected != 0) &&
      ((Status == MtkHusb311TypecSuccess) ||
       (Status == MtkHusb311TypecIoError))) {
    *Expected = After;
  }
  return Status;
}

static MTK_HUSB311_TYPEC_STATUS
SetRxDetect(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Before,
  MTK_HUSB311_U8 Target,
  int Restoring
  )
{
  return ApplyUpdate(Core, MTK_HUSB311_TYPEC_REG_RX_DETECT, 0xFFU,
                     Before, Target,
                     MTK_HUSB311_TYPEC_TOKEN_FIELD_RX, 0U,
                     &Core->ExpectedRxDetect, &Restoring);
}

static MTK_HUSB311_TYPEC_STATUS
SetRoleControl(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Mask,
  MTK_HUSB311_U8 Before,
  MTK_HUSB311_U8 Target,
  int Restoring
  )
{
  return ApplyUpdate(Core, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL, Mask,
                     Before, Target,
                     MTK_HUSB311_TYPEC_TOKEN_FIELD_ROLE, Mask,
                     &Core->ExpectedRoleControl, &Restoring);
}

static MTK_HUSB311_TYPEC_STATUS
SetRoleWithRetry(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Before,
  MTK_HUSB311_U8 Target
  )
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U8 Attempt;

  for (Attempt = 1U; ; ++Attempt) {
    Status = SetRoleControl(Core, HUSB311_ROLE_WRITABLE_MASK, Before, Target, 0);
    if ((Status != MtkHusb311TypecIoError) ||
        (Core->State != MtkHusb311TypecStatePreparing) ||
        (Attempt == HUSB311_ROLE_MAX_ATTEMPTS)) {
      return Status;
    }
    if ((Core->ExpectedRoleControl != Before) &&
        !OnlyRpLevelChanged(Before, Target, Core->ExpectedRoleControl)) {
      return Status;
    }
    Before = Core->ExpectedRoleControl;
    Status = CheckQuietState(Core, 1, Core->TxResultBaseline, 1, 0);
    if (Status != MtkHusb311TypecSuccess) {
      return Status;
    }
    if (Target == MTK_HUSB311_TYPEC_ROLE_SOURCE_RP_DFT) {
      Status = CheckOpenFields(Core);
      if (Status != MtkHusb311TypecSuccess) {
        return Status;
      }
    }
  }
}

static MTK_HUSB311_TYPEC_STATUS
OpenRole(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Before
  )
{
  MTK_HUSB311_U8 Target;

  if ((Before & HUSB311_ROLE_OPEN_UPDATE_MASK) ==
      MTK_HUSB311_TYPEC_ROLE_OPEN_FIELDS) {
    return SetRoleControl(Core, HUSB311_ROLE_OPEN_UPDATE_MASK, Before, Before, 0);
  }
  /* Match the stock HUSB311 set_cc(OPEN) value. */
  Target = (MTK_HUSB311_U8)((Before & MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK) |
                           HUSB311_STOCK_OPEN_ROLE);
  return SetRoleWithRetry(Core, Before, Target);
}

static MTK_HUSB311_TYPEC_STATUS
SetMessageHeader(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Before,
  MTK_HUSB311_U8 Target,
  int Restoring
  )
{
  return ApplyUpdate(Core, MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER,
                     MTK_HUSB311_TYPEC_HEADER_ROLE_MASK, Before, Target,
                     MTK_HUSB311_TYPEC_TOKEN_FIELD_HEADER, 0U,
                     &Core->ExpectedMessageHeader, &Restoring);
}

static void
ClearToIdle(
  MTK_HUSB311_TYPEC_CORE *Core
  )
{
  Core->State = MtkHusb311TypecStateIdle;
  Core->OriginalRoleControl = 0U;
  Core->OriginalRxDetect = 0U;
  Core->OriginalMessageHeader = 0U;
  Core->ExpectedRoleControl = 0U;
  Core->ExpectedRxDetect = 0U;
  Core->ExpectedMessageHeader = 0U;
  Core->RoleOwnedMask = 0U;
  Core->OwnedFields = 0U;
  Core->AttachedCcPin = MTK_HUSB311_TYPEC_CC_PIN_NONE;
  Core->TxResultBaseline = 0U;
  Core->ConflictActive = 0U;
  Core->ConflictRegister = 0U;
  Core->ConflictMask = 0U;
  Core->ConflictExpected = 0U;
  Core->ConflictTarget = 0U;
  Core->ConflictField = 0U;
  Core->ConflictRoleMask = 0U;
  Core->ConflictWriteAttempted = 0U;
  Core->ConflictRestoring = 0U;
  Core->ActiveToken = 0U;
  Core->Partner = MTK_HUSB311_TYPEC_PARTNER_NONE;
  Core->OriginalTcpcControl = 0U;
  Core->OriginalPowerControl = 0U;
  Core->OriginalIdleControl = 0U;
  Core->ExpectedTcpcControl = 0U;
  Core->ExpectedPowerControl = 0U;
  Core->ExpectedIdleControl = 0U;
}

/* Give one owned VCONN-source field back. An I/O error is accepted only when
 * the read-back already shows the original value; it is kept in First. */
static MTK_HUSB311_TYPEC_STATUS
RestoreVconnField(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Register,
  MTK_HUSB311_U8 Mask,
  MTK_HUSB311_U8 Field,
  MTK_HUSB311_U8 *Expected,
  MTK_HUSB311_U8 Original,
  MTK_HUSB311_TYPEC_STATUS *First
  )
{
  MTK_HUSB311_TYPEC_STATUS Status;
  int Restoring = 1;

  if ((Core->OwnedFields & Field) == 0U) {
    return MtkHusb311TypecSuccess;
  }
  Status = ApplyUpdate(Core, Register, Mask, *Expected, Original, Field, 0U,
                       Expected, &Restoring);
  if (Status == MtkHusb311TypecSuccess) {
    return Status;
  }
  if ((Status != MtkHusb311TypecIoError) || ((Core->OwnedFields & Field) != 0U)) {
    return Status;
  }
  if (*First == MtkHusb311TypecSuccess) {
    *First = Status;
  }
  return MtkHusb311TypecSuccess;
}

/* VCONN off, auto idle back, then the plug orientation: stock set_vconn
 * order, and mainline tcpm_reset_port turns VCONN off before it resets the
 * polarity. Removing power needs no guard. A VCONN over-current fault that
 * latched while it was on is cleared once it is off. */
static MTK_HUSB311_TYPEC_STATUS
RestoreVconnFields(
  MTK_HUSB311_TYPEC_CORE *Core
  )
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_TYPEC_STATUS First = MtkHusb311TypecSuccess;
  MTK_HUSB311_U8 Fault;
  int HadVconn;

  HadVconn = (Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN) != 0U;
  Status = RestoreVconnField(Core, MTK_HUSB311_TYPEC_REG_POWER_CONTROL,
                             MTK_HUSB311_TYPEC_POWER_VCONN_MASK,
                             MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN,
                             &Core->ExpectedPowerControl,
                             Core->OriginalPowerControl, &First);
  if (Status == MtkHusb311TypecSuccess) {
    Status = RestoreVconnField(Core, MTK_HUSB311_TYPEC_REG_IDLE_CTRL,
                               MTK_HUSB311_TYPEC_IDLE_AUTO_MASK,
                               MTK_HUSB311_TYPEC_TOKEN_FIELD_IDLE,
                               &Core->ExpectedIdleControl,
                               Core->OriginalIdleControl, &First);
  }
  if (Status == MtkHusb311TypecSuccess) {
    Status = RestoreVconnField(Core, MTK_HUSB311_TYPEC_REG_TCPC_CONTROL,
                               MTK_HUSB311_TYPEC_TCPC_ORIENT_MASK,
                               MTK_HUSB311_TYPEC_TOKEN_FIELD_ORIENT,
                               &Core->ExpectedTcpcControl,
                               Core->OriginalTcpcControl, &First);
  }
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if (HadVconn) {
    Status = Read8(Core, MTK_HUSB311_TYPEC_REG_FAULT_STATUS, &Fault);
    if ((Status == MtkHusb311TypecSuccess) &&
        ((Fault & MTK_HUSB311_TYPEC_FAULT_VCONN_OC_MASK) != 0U)) {
      if (Core->VconnFaults != 0xFFU) {
        ++Core->VconnFaults;
      }
      Status = Core->Io.UpdateRegister(Core->Io.Context,
                 MTK_HUSB311_TYPEC_REG_FAULT_STATUS,
                 MTK_HUSB311_TYPEC_FAULT_VCONN_OC_MASK,
                 MTK_HUSB311_TYPEC_FAULT_VCONN_OC_MASK);
    }
    if ((Status != MtkHusb311TypecSuccess) && (First == MtkHusb311TypecSuccess)) {
      First = Status;
    }
  }
  return First;
}

static MTK_HUSB311_TYPEC_STATUS
QuarantineCleanup(MTK_HUSB311_TYPEC_CORE *Core, MTK_HUSB311_TYPEC_STATUS Status)
{
  Core->LastError = Status;
  Core->State = MtkHusb311TypecStateQuarantined;
  return MtkHusb311TypecQuarantined;
}

static MTK_HUSB311_TYPEC_STATUS
ReadCleanupRole(MTK_HUSB311_TYPEC_CORE *Core, MTK_HUSB311_U8 *Role)
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U8 Mask;
  MTK_HUSB311_U8 Expected;

  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL, Role);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if ((Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_ROLE) == 0U) {
    Mask = HUSB311_ROLE_WRITABLE_MASK;
    Expected = Core->OriginalRoleControl;
  } else {
    Mask = (Core->RoleOwnedMask == MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK) ?
      0xFFU : Core->RoleOwnedMask;
    Expected = Core->ExpectedRoleControl;
  }
  if ((*Role & Mask) != (Expected & Mask)) {
    SetConflict(Core, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL, Mask, Expected,
                Core->OriginalRoleControl, MTK_HUSB311_TYPEC_TOKEN_FIELD_ROLE,
                Core->RoleOwnedMask, 0, 1);
    return MtkHusb311TypecConflict;
  }
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
CleanupOwned(MTK_HUSB311_TYPEC_CORE *Core)
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U8 Current;
  MTK_HUSB311_U8 Target;
  MTK_HUSB311_U16 TxResult;

  if (Core->ConflictActive != 0U) {
    Core->State = MtkHusb311TypecStateQuarantined;
    return MtkHusb311TypecQuarantined;
  }
  if (Core->OwnedFields == 0U) {
    ClearToIdle(Core);
    return MtkHusb311TypecSuccess;
  }

  Status = CheckOriginalReservedRoleBit(Core);
  if (Status != MtkHusb311TypecSuccess) {
    return MtkHusb311TypecQuarantined;
  }
  if (Core->State == MtkHusb311TypecStateCleaning) {
    Status = PollOpenAndQuiet(Core);
    if (Status == MtkHusb311TypecPending) {
      return Status;
    }
    if (Status != MtkHusb311TypecSuccess) {
      return QuarantineCleanup(Core, Status);
    }
  } else {
    Core->State = MtkHusb311TypecStateCleaning;
    Core->CleanupFirstError = MtkHusb311TypecSuccess;
    /* VCONN goes first: its fault would refuse the quiet check below. */
    Status = RestoreVconnFields(Core);
    if (Status != MtkHusb311TypecSuccess) {
      if ((Status != MtkHusb311TypecIoError) ||
          ((Core->OwnedFields & (MTK_HUSB311_TYPEC_TOKEN_FIELD_ORIENT |
                                 MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN |
                                 MTK_HUSB311_TYPEC_TOKEN_FIELD_IDLE)) != 0U)) {
        return QuarantineCleanup(Core, Status);
      }
      Core->CleanupFirstError = Status;
    }
    Status = CheckQuietState(Core, 1, 0U, 0, &TxResult);
    if (Status != MtkHusb311TypecSuccess) {
      return QuarantineCleanup(Core, Status);
    }

    if ((Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_HEADER) != 0U) {
      Target = (MTK_HUSB311_U8)(Core->OriginalMessageHeader &
                                  MTK_HUSB311_TYPEC_HEADER_ROLE_MASK);
      Status = SetMessageHeader(Core, Core->ExpectedMessageHeader, Target, 1);
      if (Status != MtkHusb311TypecSuccess) {
        if ((Status != MtkHusb311TypecIoError) ||
            ((Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_HEADER) != 0U)) {
          return QuarantineCleanup(Core, Status);
        }
        Core->CleanupFirstError = Status;
      }
    }

    if (((Core->OwnedFields & (MTK_HUSB311_TYPEC_TOKEN_FIELD_ROLE |
                               MTK_HUSB311_TYPEC_TOKEN_FIELD_RX)) != 0U) &&
        (Core->RoleOwnedMask != MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK)) {
      Status = ReadCleanupRole(Core, &Current);
      if (Status != MtkHusb311TypecSuccess) {
        return QuarantineCleanup(Core, Status);
      }
      Status = OpenRole(Core, Current);
      if (Status != MtkHusb311TypecSuccess) {
        // Accept an I/O error only if a read-back already confirmed open CC.
        if ((Status != MtkHusb311TypecIoError) ||
            (CheckOpenFields(Core) != MtkHusb311TypecSuccess)) {
          return QuarantineCleanup(Core, Status);
        }
        Core->CleanupFirstError = Status;
      }
      Status = ReadProtocolState(Core, &Core->CleanupTxResult);
      if (Status != MtkHusb311TypecSuccess) {
        return QuarantineCleanup(Core, Status);
      }
      Core->CleanupElapsedMs = 0U;
      Core->CleanupQuietMs = 0U;
      return MtkHusb311TypecPending;
    }
  }

  if ((Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_ROLE) != 0U) {
    Status = ReadCleanupRole(Core, &Current);
    if (Status != MtkHusb311TypecSuccess) {
      return QuarantineCleanup(Core, Status);
    }
    Target = (MTK_HUSB311_U8)(Core->OriginalRoleControl & Core->RoleOwnedMask);
    Status = SetRoleControl(Core, Core->RoleOwnedMask, Current, Target, 1);
    if (Status != MtkHusb311TypecSuccess) {
      if ((Status != MtkHusb311TypecIoError) ||
          ((Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_ROLE) != 0U)) {
        return QuarantineCleanup(Core, Status);
      }
      Core->CleanupFirstError = Status;
    }
  }

  if ((Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_RX) != 0U) {
    Status = SetRxDetect(Core, Core->ExpectedRxDetect, Core->OriginalRxDetect, 1);
    if (Status != MtkHusb311TypecSuccess) {
      if ((Status != MtkHusb311TypecIoError) ||
          ((Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_RX) != 0U)) {
        return QuarantineCleanup(Core, Status);
      }
      Core->CleanupFirstError = Status;
    }
  }

  if ((Core->OwnedFields != 0U) || (Core->ConflictActive != 0U)) {
    return QuarantineCleanup(Core, MtkHusb311TypecNotReady);
  }
  Status = CheckOriginalReservedRoleBit(Core);
  if (Status != MtkHusb311TypecSuccess) {
    return MtkHusb311TypecQuarantined;
  }
  ClearToIdle(Core);
  Core->LastError = Core->CleanupFirstError;
  return Core->LastError;
}

static MTK_HUSB311_TYPEC_STATUS
FinishProbeCleanup(MTK_HUSB311_TYPEC_CORE *Core)
{
  MTK_HUSB311_TYPEC_STATUS Status = CleanupOwned(Core);
  return ((Status == MtkHusb311TypecPending) ||
          (Status == MtkHusb311TypecQuarantined)) ? Status : Core->ProbeFailure;
}

static MTK_HUSB311_TYPEC_STATUS
AbortAcquire(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TYPEC_STATUS Reason
  )
{
  Core->Diagnostic.Status = Reason;
  /* The cleanup below reads on and replaces Diagnostic. */
  Core->ProbeAbort = Core->Diagnostic;
  if (Core->FirstFailure.Step == 0U) {
    Core->FirstFailure = Core->Diagnostic;
  }
  Core->ProbeFailure = Reason;
  return FinishProbeCleanup(Core);
}

static MTK_HUSB311_TYPEC_STATUS
CheckRoleAndRx(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 RoleMask,
  MTK_HUSB311_U8 ExpectedRole,
  MTK_HUSB311_U8 ExpectedRx
  )
{
  MTK_HUSB311_U8 Role;
  MTK_HUSB311_U8 Rx;
  MTK_HUSB311_TYPEC_STATUS Status;

  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL, &Role);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_RX_DETECT, &Rx);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if (((Role & RoleMask) != (ExpectedRole & RoleMask)) ||
      ((Role & MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK) !=
       (ExpectedRole & MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK)) ||
      (Rx != ExpectedRx)) {
    return MtkHusb311TypecConflict;
  }
  return MtkHusb311TypecSuccess;
}

/* Classify a CC sample taken while Rp is on both pins (SRC.Open/Ra/Rd =
 * 0/1/2), as the stock typec_handle_cc_changed_entry and mainline
 * tcpm_src_attach read them. Pin is the Rd pin of a sink, or none. */
static MTK_HUSB311_U8
ClassifyPartner(
  const SP_HUSB311_CC_STATUS *Cc,
  MTK_HUSB311_U8 *Pin
  )
{
  MTK_HUSB311_U8 Cc1 = Cc->DriverCc1Value;
  MTK_HUSB311_U8 Cc2 = Cc->DriverCc2Value;
  unsigned Rd;
  unsigned Ra;

  *Pin = MTK_HUSB311_TYPEC_CC_PIN_NONE;
  if (Cc->CcStatusBit5) {
    return MTK_HUSB311_TYPEC_PARTNER_LOOKING;
  }
  if ((Cc1 > MTK_HUSB311_TYPEC_CC_RD) || (Cc2 > MTK_HUSB311_TYPEC_CC_RD)) {
    return 0xFFU;
  }
  Rd = (unsigned)(Cc1 == MTK_HUSB311_TYPEC_CC_RD) + (unsigned)(Cc2 == MTK_HUSB311_TYPEC_CC_RD);
  Ra = (unsigned)(Cc1 == MTK_HUSB311_TYPEC_CC_RA) + (unsigned)(Cc2 == MTK_HUSB311_TYPEC_CC_RA);
  if (Rd == 2U) {
    return MTK_HUSB311_TYPEC_PARTNER_DEBUG;
  }
  if (Rd == 1U) {
    *Pin = (Cc1 == MTK_HUSB311_TYPEC_CC_RD) ? MTK_HUSB311_TYPEC_CC_PIN_1
                                            : MTK_HUSB311_TYPEC_CC_PIN_2;
    return (Ra != 0U) ? MTK_HUSB311_TYPEC_PARTNER_VCONN_SINK
                      : MTK_HUSB311_TYPEC_PARTNER_SINK;
  }
  if (Ra == 2U) {
    return MTK_HUSB311_TYPEC_PARTNER_AUDIO;
  }
  return (Ra != 0U) ? MTK_HUSB311_TYPEC_PARTNER_CABLE : MTK_HUSB311_TYPEC_PARTNER_NONE;
}

/* A VCONN source as stock tcpci_typec checks it once attached: the role this
 * core wrote, auto idle off, and Rd on the attached pin (the VCONN pin is not
 * a CC input any more; its state is not checked). */
static MTK_HUSB311_TYPEC_STATUS
CheckVconnSource(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Role,
  MTK_HUSB311_U8 Pin
  )
{
  SP_HUSB311_CC_STATUS Cc;
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U8 Idle;
  MTK_HUSB311_U8 Field;

  if (((Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN) == 0U) ||
      (Role != Core->ExpectedRoleControl) ||
      (Role != ((Pin == MTK_HUSB311_TYPEC_CC_PIN_1) ? MTK_HUSB311_TYPEC_ROLE_VCONN_CC1
                                                    : MTK_HUSB311_TYPEC_ROLE_VCONN_CC2))) {
    return MtkHusb311TypecConflict;
  }
  if ((Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_IDLE) != 0U) {
    Status = Read8(Core, MTK_HUSB311_TYPEC_REG_IDLE_CTRL, &Idle);
    if (Status != MtkHusb311TypecSuccess) {
      return Status;
    }
    if (Idle != Core->ExpectedIdleControl) {
      return MtkHusb311TypecConflict;
    }
  }
  Status = ReadCc(Core, &Cc);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  /* The stock CC getter decodes against CC1's role; this role has Rp on one
   * pin only, so read the raw field of the attached pin. */
  Field = (Pin == MTK_HUSB311_TYPEC_CC_PIN_1) ? Cc.Cc1Field : Cc.Cc2Field;
  if (Cc.CcStatusBit5 || (Field != MTK_HUSB311_TYPEC_CC_RD)) {
    return RejectRegister(Core, MTK_HUSB311_TYPEC_REG_CC_STATUS, 1U, Cc.CcStatus);
  }
  return MtkHusb311TypecSuccess;
}

/* Turn VCONN on for an Rd+Ra partner (steps 15 to 18): plug orientation
 * first, then Rp only on the Rd pin with the Ra pin open, then VCONN and auto
 * idle off, the stock husb311_set_polarity, husb311_set_cc and
 * husb311_set_vconn writes in typec_source_attached_entry order. VBUS
 * follows only after this. */
static MTK_HUSB311_TYPEC_STATUS
StartVconn(
  MTK_HUSB311_TYPEC_CORE *Core
  )
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U8 Target;
  MTK_HUSB311_U8 Idle;
  int Cc2 = Core->ProbeCcPin == MTK_HUSB311_TYPEC_CC_PIN_2;
  int Restoring = 0;

  Core->Diagnostic.Step = 15U;
  Target = (MTK_HUSB311_U8)((Core->ExpectedTcpcControl &
                             (MTK_HUSB311_U8)~MTK_HUSB311_TYPEC_TCPC_ORIENT_MASK) |
                            (Cc2 ? MTK_HUSB311_TYPEC_TCPC_ORIENT_MASK : 0U));
  Status = ApplyUpdate(Core, MTK_HUSB311_TYPEC_REG_TCPC_CONTROL,
                       MTK_HUSB311_TYPEC_TCPC_ORIENT_MASK, Core->ExpectedTcpcControl,
                       Target, MTK_HUSB311_TYPEC_TOKEN_FIELD_ORIENT, 0U,
                       &Core->ExpectedTcpcControl, &Restoring);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Core->Diagnostic.Step = 16U;
  Target = Cc2 ? MTK_HUSB311_TYPEC_ROLE_VCONN_CC2 : MTK_HUSB311_TYPEC_ROLE_VCONN_CC1;
  Status = SetRoleControl(Core, MTK_HUSB311_TYPEC_ROLE_CC_MASK,
                          Core->ExpectedRoleControl, Target, 0);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if (Core->ExpectedRoleControl != Target) {
    return MtkHusb311TypecConflict;
  }
  Core->Diagnostic.Step = 17U;
  Status = ApplyUpdate(Core, MTK_HUSB311_TYPEC_REG_POWER_CONTROL,
                       MTK_HUSB311_TYPEC_POWER_VCONN_MASK, Core->ExpectedPowerControl,
                       (MTK_HUSB311_U8)(Core->ExpectedPowerControl |
                                        MTK_HUSB311_TYPEC_POWER_VCONN_MASK),
                       MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN, 0U,
                       &Core->ExpectedPowerControl, &Restoring);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if ((Core->OwnedFields & MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN) == 0U) {
    return MtkHusb311TypecConflict;
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_IDLE_CTRL, &Idle);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Core->OriginalIdleControl = Idle;
  Core->ExpectedIdleControl = Idle;
  Status = ApplyUpdate(Core, MTK_HUSB311_TYPEC_REG_IDLE_CTRL,
                       MTK_HUSB311_TYPEC_IDLE_AUTO_MASK, Idle,
                       (MTK_HUSB311_U8)(Idle & (MTK_HUSB311_U8)~MTK_HUSB311_TYPEC_IDLE_AUTO_MASK),
                       MTK_HUSB311_TYPEC_TOKEN_FIELD_IDLE, 0U,
                       &Core->ExpectedIdleControl, &Restoring);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Core->Diagnostic.Step = 18U;
  Status = CheckQuietState(Core, 1, Core->TxResultBaseline, 1, 0);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = CheckRoleAndRx(Core, HUSB311_ROLE_WRITABLE_MASK,
                          Core->ExpectedRoleControl, Core->ExpectedRxDetect);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  return CheckVconnSource(Core, Core->ExpectedRoleControl, Core->ProbeCcPin);
}

static MTK_HUSB311_TYPEC_STATUS
SampleSourceAttach(
  MTK_HUSB311_TYPEC_CORE *Core,
  int FastOpenProbe
  )
{
  MTK_HUSB311_U8 CurrentPin;
  MTK_HUSB311_U8 Partner;
  MTK_HUSB311_U8 Previous;
  SP_HUSB311_CC_STATUS Cc;
  MTK_HUSB311_TYPEC_STATUS Status;
  int Safe;

  Status = CheckQuietState(Core, 1, Core->TxResultBaseline, 1, 0);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = CheckRoleAndRx(Core, HUSB311_ROLE_WRITABLE_MASK,
                          Core->ExpectedRoleControl,
                          Core->ExpectedRxDetect);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = ReadSafe0V(Core, &Safe);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if (!Safe) {
    return MtkHusb311TypecNotReady;
  }
  Status = ReadCc(Core, &Cc);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Previous = Core->ProbePartner;
  Partner = ClassifyPartner(&Cc, &CurrentPin);
  Core->ProbePartner = Partner;
  Core->ProbeCcStatus = Cc.CcStatus;
  if ((Partner == MTK_HUSB311_TYPEC_PARTNER_VCONN_SINK) ||
      (Partner == MTK_HUSB311_TYPEC_PARTNER_CABLE) ||
      (Partner == MTK_HUSB311_TYPEC_PARTNER_AUDIO) ||
      (Partner == MTK_HUSB311_TYPEC_PARTNER_DEBUG)) {
    /* Without the VCONN option anything but one Rd and an open pin is
     * refused, as before. With it, Ra alone, Ra+Ra and Rd+Rd stay
     * unattached: no sink to power (stock typec_handle_cc_changed_entry). */
    if ((Core->Options & MTK_HUSB311_TYPEC_OPTION_VCONN) == 0U) {
      return RejectRegister(Core, MTK_HUSB311_TYPEC_REG_CC_STATUS, 1U, Cc.CcStatus);
    }
    if (Partner != MTK_HUSB311_TYPEC_PARTNER_VCONN_SINK) {
      CurrentPin = MTK_HUSB311_TYPEC_CC_PIN_NONE;
    }
  } else if ((Partner != MTK_HUSB311_TYPEC_PARTNER_NONE) &&
             (Partner != MTK_HUSB311_TYPEC_PARTNER_LOOKING) &&
             (Partner != MTK_HUSB311_TYPEC_PARTNER_SINK)) {
    return RejectRegister(Core, MTK_HUSB311_TYPEC_REG_CC_STATUS, 1U, Cc.CcStatus);
  }
  if (CurrentPin == MTK_HUSB311_TYPEC_CC_PIN_NONE) {
    // A valid Rd must stay on the same pin for a full debounce.
    if (FastOpenProbe && Core->ProbeElapsedMs >= (Cc.CcStatusBit5 ?
        MTK_HUSB311_TYPEC_ATTACH_DEBOUNCE_MS : 100U)) {
      (void)RejectRegister(Core, MTK_HUSB311_TYPEC_REG_CC_STATUS, 1U, Cc.CcStatus);
      return MtkHusb311TypecTimeout;
    }
    Core->ProbeStableMs = 0U;
  } else if ((CurrentPin != Core->ProbeCcPin) || (Partner != Previous)) {
    Core->ProbeStableMs = 0U;
  } else {
    Core->ProbeStableMs += MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
  }
  Core->ProbeCcPin = CurrentPin;
  if (Core->ProbeStableMs >= MTK_HUSB311_TYPEC_ATTACH_DEBOUNCE_MS) {
    return MtkHusb311TypecSuccess;
  }
  Core->ProbeElapsedMs += MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
  return Core->ProbeElapsedMs < MTK_HUSB311_TYPEC_ATTACH_TIMEOUT_MS ?
    MtkHusb311TypecPending : MtkHusb311TypecTimeout;
}

static MTK_HUSB311_TYPEC_STATUS
ResolveConflict(
  MTK_HUSB311_TYPEC_CORE *Core
  )
{
  MTK_HUSB311_U8 Current;
  MTK_HUSB311_TYPEC_STATUS Status;

  if (Core->ConflictActive == 0U) {
    return MtkHusb311TypecSuccess;
  }
  Status = Read8(Core, Core->ConflictRegister, &Current);
  if (Status != MtkHusb311TypecSuccess) {
    return MtkHusb311TypecQuarantined;
  }
  if ((Current & Core->ConflictMask) ==
      (Core->ConflictExpected & Core->ConflictMask)) {
    Core->ConflictActive = 0U;
    return MtkHusb311TypecSuccess;
  }
  if (Core->ConflictWriteAttempted &&
      ((Current & Core->ConflictMask) ==
       (Core->ConflictTarget & Core->ConflictMask))) {
    if (Core->ConflictRestoring) {
      RecordRestoredField(Core, Core->ConflictField,
                          Core->ConflictRoleMask, Current);
    } else {
      RecordChangedField(Core, Core->ConflictField,
                         Core->ConflictRoleMask, Current);
    }
    Core->ConflictActive = 0U;
    return MtkHusb311TypecSuccess;
  }
  return MtkHusb311TypecQuarantined;
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecInitialize(
  MTK_HUSB311_TYPEC_CORE *Core,
  const MTK_HUSB311_TYPEC_IO *Io
  )
{
  if ((Core == 0) || (Io == 0) || (Io->ReadRegisters == 0) ||
      (Io->UpdateRegister == 0) || (Io->DelayMs == 0) ||
      (Io->ReadGuards == 0)) {
    return MtkHusb311TypecInvalid;
  }
  if (Core->Signature == HUSB311_TYPEC_SIGNATURE) {
    return MtkHusb311TypecBusy;
  }
  ZeroBytes(Core, (MTK_HUSB311_U32)sizeof(*Core));
  Core->Signature = HUSB311_TYPEC_SIGNATURE;
  Core->Io = *Io;
  Core->State = MtkHusb311TypecStateIdle;
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
PowerUpWrite(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Register,
  MTK_HUSB311_U8 Mask,
  MTK_HUSB311_U8 Value
  )
{
  return Core->Io.UpdateRegister(Core->Io.Context, Register, Mask, Value);
}

/* Write back the set bits of a write-one-to-clear byte, then check it. */
static MTK_HUSB311_TYPEC_STATUS
PowerUpClear(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Register,
  int MustStayClear
  )
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U8 Value;

  Status = Read8(Core, Register, &Value);
  if ((Status != MtkHusb311TypecSuccess) || (Value == 0U)) {
    return Status;
  }
  Status = PowerUpWrite(Core, Register, 0xFFU, Value);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = Read8(Core, Register, &Value);
  if ((Status == MtkHusb311TypecSuccess) && MustStayClear && (Value != 0U)) {
    return RejectRegister(Core, Register, 1U, Value);
  }
  return Status;
}

static MTK_HUSB311_TYPEC_STATUS
PowerUpEnd(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TYPEC_STATUS Status
  )
{
  Core->PowerUpStatus = Status;
  return Status;
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecPowerUp(
  MTK_HUSB311_TYPEC_CORE *Core
  )
{
  static const MTK_HUSB311_U8 Run[][2] = {
    { MTK_HUSB311_TYPEC_REG_BMC_CTRL, MTK_HUSB311_TYPEC_BMC_RUN },
    { MTK_HUSB311_TYPEC_REG_IDLE_CTRL, MTK_HUSB311_TYPEC_IDLE_RUN },
    { MTK_HUSB311_TYPEC_REG_TTCPC_FILTER, MTK_HUSB311_TYPEC_TTCPC_FILTER_RUN },
    { MTK_HUSB311_TYPEC_REG_VCONN_CLIMITEN, MTK_HUSB311_TYPEC_VCONN_CLIMIT_RUN },
  };
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U8 Power;
  MTK_HUSB311_U32 Index;

  if ((Core == 0) || (Core->Signature != HUSB311_TYPEC_SIGNATURE)) {
    return MtkHusb311TypecInvalid;
  }
  if (Core->State == MtkHusb311TypecStateQuarantined) {
    return MtkHusb311TypecQuarantined;
  }
  if (Core->State != MtkHusb311TypecStateIdle) {
    return MtkHusb311TypecBusy;
  }
  Core->PowerUpEntryPower = 0xFFU;
  Core->PowerUpEntryFault = 0xFFU;
  Core->PowerUpStep = 1U;
  Status = ReadIdentity(Core);
  if (Status != MtkHusb311TypecSuccess) {
    return PowerUpEnd(Core, Status);
  }
  (void)Read8(Core, MTK_HUSB311_TYPEC_REG_POWER_STATUS, &Core->PowerUpEntryPower);
  (void)Read8(Core, MTK_HUSB311_TYPEC_REG_FAULT_STATUS, &Core->PowerUpEntryFault);

  Core->PowerUpStep = 2U;
  for (Index = 0U; Index < (MTK_HUSB311_U32)(sizeof(Run) / sizeof(Run[0])); ++Index) {
    Status = PowerUpWrite(Core, Run[Index][0], 0xFFU, Run[Index][1]);
    if (Status != MtkHusb311TypecSuccess) {
      return PowerUpEnd(Core, Status);
    }
  }
  Core->PowerUpStep = 3U;
  Status = PowerUpWrite(Core, MTK_HUSB311_TYPEC_REG_POWER_CONTROL,
                        MTK_HUSB311_TYPEC_POWER_VCONN_MASK, 0U);
  if (Status == MtkHusb311TypecSuccess) {
    Status = PowerUpWrite(Core, MTK_HUSB311_TYPEC_REG_TCPC_CONTROL,
                          MTK_HUSB311_TYPEC_TCPC_BIST_MASK, 0U);
  }
  if (Status != MtkHusb311TypecSuccess) {
    return PowerUpEnd(Core, Status);
  }
  Core->PowerUpStep = 4U;
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_POWER_STATUS, &Power);
  if ((Status == MtkHusb311TypecSuccess) &&
      ((Power & MTK_HUSB311_TYPEC_POWER_VBUS_DETECT_MASK) == 0U)) {
    Status = PowerUpWrite(Core, MTK_HUSB311_TYPEC_REG_COMMAND, 0xFFU,
                          MTK_HUSB311_TYPEC_CMD_ENABLE_VBUS_DETECT);
  }
  if (Status != MtkHusb311TypecSuccess) {
    return PowerUpEnd(Core, Status);
  }
  Core->PowerUpStep = 5U;
  for (Index = 0U; ; ++Index) {
    Status = Read8(Core, MTK_HUSB311_TYPEC_REG_POWER_STATUS, &Power);
    if (Status != MtkHusb311TypecSuccess) {
      return PowerUpEnd(Core, Status);
    }
    if (((Power & MTK_HUSB311_TYPEC_POWER_UNINIT_MASK) == 0U) &&
        ((Power & MTK_HUSB311_TYPEC_POWER_VBUS_DETECT_MASK) != 0U)) {
      break;
    }
    if (Index >= MTK_HUSB311_TYPEC_POWER_UP_POLLS) {
      return PowerUpEnd(Core, RejectRegister(
        Core, MTK_HUSB311_TYPEC_REG_POWER_STATUS, 1U, Power));
    }
    Status = Core->Io.DelayMs(Core->Io.Context, MTK_HUSB311_TYPEC_POWER_UP_POLL_MS);
    if (Status != MtkHusb311TypecSuccess) {
      return PowerUpEnd(Core, Status);
    }
  }
  Core->PowerUpStep = 6U;
  Status = PowerUpClear(Core, MTK_HUSB311_TYPEC_REG_FAULT_STATUS, 1);
  if (Status != MtkHusb311TypecSuccess) {
    return PowerUpEnd(Core, Status);
  }
  /* CC and power-status events may latch again while a partner is plugged
   * in; the probe accepts those. Anything else must stay clear. */
  Core->PowerUpStep = 7U;
  Status = PowerUpClear(Core, MTK_HUSB311_TYPEC_REG_ALERT, 0);
  if (Status == MtkHusb311TypecSuccess) {
    Status = PowerUpClear(Core, MTK_HUSB311_TYPEC_REG_ALERT_HIGH, 1);
  }
  if (Status != MtkHusb311TypecSuccess) {
    return PowerUpEnd(Core, Status);
  }
  Core->PowerUpStep = 8U;
  Status = PowerUpClear(Core, MTK_HUSB311_TYPEC_REG_VENDOR_ALERT, 0);
  if (Status != MtkHusb311TypecSuccess) {
    return PowerUpEnd(Core, Status);
  }
  Core->PowerUpStep = 9U;
  return PowerUpEnd(Core, MtkHusb311TypecSuccess);
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecBeginSourceProbe(MTK_HUSB311_TYPEC_CORE *Core)
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U8 Role;
  MTK_HUSB311_U8 Rx;
  MTK_HUSB311_U8 Header;
  MTK_HUSB311_U8 TcpcControl;
  MTK_HUSB311_U8 PowerControl;
  MTK_HUSB311_U8 Fault;
  MTK_HUSB311_U16 Alert;
  int Safe;

  if ((Core == 0) || (Core->Signature != HUSB311_TYPEC_SIGNATURE)) {
    return MtkHusb311TypecInvalid;
  }
  if (Core->State == MtkHusb311TypecStateQuarantined) {
    return MtkHusb311TypecQuarantined;
  }
  if (Core->State != MtkHusb311TypecStateIdle) {
    return MtkHusb311TypecBusy;
  }
  ZeroBytes(&Core->Diagnostic, (MTK_HUSB311_U32)sizeof(Core->Diagnostic));
  ZeroBytes(&Core->ProbeAbort, (MTK_HUSB311_U32)sizeof(Core->ProbeAbort));
  Core->ProbePartner = MTK_HUSB311_TYPEC_PARTNER_NONE;
  Core->ProbeCcStatus = 0U;
  Core->State = MtkHusb311TypecStatePreparing;
  Core->LastError = MtkHusb311TypecSuccess;

  Core->Diagnostic.Step = 1U;
  Status = CheckGuards(Core, 1);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  Core->Diagnostic.Step = 2U;
  Status = ReadIdentity(Core);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  Core->Diagnostic.Step = 3U;
  Status = ReadSafe0V(Core, &Safe);
  if ((Status != MtkHusb311TypecSuccess) || !Safe) {
    return AbortAcquire(Core, Status == MtkHusb311TypecSuccess
                               ? MtkHusb311TypecNotReady : Status);
  }
  Core->Diagnostic.Step = 4U;
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_TCPC_CONTROL, &TcpcControl);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_POWER_CONTROL, &PowerControl);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  if ((TcpcControl & MTK_HUSB311_TYPEC_TCPC_BIST_MASK) != 0U) {
    return AbortAcquire(Core, RejectRegister(
      Core, MTK_HUSB311_TYPEC_REG_TCPC_CONTROL, 1U, TcpcControl));
  }
  if ((PowerControl & MTK_HUSB311_TYPEC_POWER_VCONN_MASK) != 0U) {
    return AbortAcquire(Core, RejectRegister(
      Core, MTK_HUSB311_TYPEC_REG_POWER_CONTROL, 1U, PowerControl));
  }
  Core->Diagnostic.Step = 5U;
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_FAULT_STATUS, &Fault);
  if ((Status != MtkHusb311TypecSuccess) || (Fault != 0U)) {
    return AbortAcquire(Core, Status == MtkHusb311TypecSuccess
                               ? MtkHusb311TypecNotReady : Status);
  }
  Core->Diagnostic.Step = 6U;
  Status = ReadAlert(Core, &Alert);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  /* Servicing an event may race with attachment; resample before role writes. */
  Status = CheckGuards(Core, 1);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  Status = ReadSafe0V(Core, &Safe);
  if ((Status != MtkHusb311TypecSuccess) || !Safe) {
    return AbortAcquire(Core, Status == MtkHusb311TypecSuccess
                               ? MtkHusb311TypecNotReady : Status);
  }
  Core->TxResultBaseline = (MTK_HUSB311_U16)(
    Alert & MTK_HUSB311_TYPEC_ALERT_TX_RESULT_MASK);
  Core->Diagnostic.Step = 7U;
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL, &Role);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  if ((Role & MTK_HUSB311_TYPEC_ROLE_RESERVED_MASK) != 0U) {
    return AbortAcquire(Core, MtkHusb311TypecNotReady);
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_RX_DETECT, &Rx);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER, &Header);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  Core->OriginalRoleControl = Role;
  Core->OriginalRxDetect = Rx;
  Core->OriginalMessageHeader = Header;
  Core->ExpectedRoleControl = Role;
  Core->ExpectedRxDetect = Rx;
  Core->ExpectedMessageHeader = Header;
  Core->OriginalTcpcControl = TcpcControl;
  Core->OriginalPowerControl = PowerControl;
  Core->ExpectedTcpcControl = TcpcControl;
  Core->ExpectedPowerControl = PowerControl;
  Core->AttachedCcPin = MTK_HUSB311_TYPEC_CC_PIN_NONE;
  Core->Partner = MTK_HUSB311_TYPEC_PARTNER_NONE;

  Core->Diagnostic.Step = 8U;
  if (Rx != 0U) {
    Status = SetRxDetect(Core, Rx, 0U, 0);
    if (Status != MtkHusb311TypecSuccess) {
      return AbortAcquire(Core, Status);
    }
  }
  Core->Diagnostic.Step = 9U;
  Status = OpenRole(Core, Role);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  Core->Diagnostic.Step = 10U;
  Core->ProbeElapsedMs = 0U;
  Core->ProbeStableMs = 0U;
  Core->ProbeCcPin = MTK_HUSB311_TYPEC_CC_PIN_NONE;
  Core->ProbeWaitingForAttach = 0U;
  return MtkHusb311TypecPending;
}

static MTK_HUSB311_TYPEC_STATUS
AdvertiseSource(MTK_HUSB311_TYPEC_CORE *Core)
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U8 Role;
  MTK_HUSB311_U8 Target;
  Core->Diagnostic.Step = 11U;
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL, &Role);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  if (Role != Core->ExpectedRoleControl) {
    SetConflict(Core, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL, 0xFFU,
                Core->ExpectedRoleControl, Role,
                MTK_HUSB311_TYPEC_TOKEN_FIELD_ROLE, 0xFFU, 0, 0);
    return AbortAcquire(Core, MtkHusb311TypecConflict);
  }
  Target = MTK_HUSB311_TYPEC_ROLE_SOURCE_RP_DFT;
  /*
   * Stock HUSB311 keeps Rp level unchanged when enabling the CC pulls.
   * Select our default current while both CC pins are still open. A write
   * that changes the level and the pulls together can latch only the level.
   */
  if ((Role & MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK) !=
      (Target & MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK)) {
    Status = SetRoleControl(Core, MTK_HUSB311_TYPEC_ROLE_RP_LEVEL_MASK,
                            Role, Target, 0);
    if (Status != MtkHusb311TypecSuccess) {
      return AbortAcquire(Core, Status);
    }
    if (Core->ExpectedRoleControl != MTK_HUSB311_TYPEC_ROLE_OPEN_FIELDS) {
      return AbortAcquire(Core, MtkHusb311TypecConflict);
    }
    Status = CheckOpenFields(Core);
    if (Status != MtkHusb311TypecSuccess) {
      return AbortAcquire(Core, Status);
    }
    Status = CheckQuietState(Core, 1, Core->TxResultBaseline, 1, 0);
    if (Status != MtkHusb311TypecSuccess) {
      return AbortAcquire(Core, Status);
    }
  }
  Status = SetRoleWithRetry(Core, Core->ExpectedRoleControl, Target);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  if (Core->ExpectedRoleControl !=
      MTK_HUSB311_TYPEC_ROLE_SOURCE_RP_DFT) {
    return AbortAcquire(Core, MtkHusb311TypecConflict);
  }
  Core->Diagnostic.Step = 12U;
  Core->ProbeWaitingForAttach = 1U;
  Core->ProbeElapsedMs = 0U;
  return MtkHusb311TypecPending;
}

static MTK_HUSB311_TYPEC_STATUS
FinishSourceProbe(MTK_HUSB311_TYPEC_CORE *Core, MTK_HUSB311_TOKEN *Token)
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U8 Header;
  MTK_HUSB311_U8 Target;
  MTK_HUSB311_U8 After;
  MTK_HUSB311_U8 AppliedMask;

  Core->Diagnostic.Step = 13U;
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER, &Header);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  if ((Header & MTK_HUSB311_TYPEC_HEADER_ROLE_MASK) !=
      (Core->OriginalMessageHeader &
       MTK_HUSB311_TYPEC_HEADER_ROLE_MASK)) {
    SetConflict(Core, MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER,
                MTK_HUSB311_TYPEC_HEADER_ROLE_MASK,
                Core->OriginalMessageHeader, Header,
                MTK_HUSB311_TYPEC_TOKEN_FIELD_HEADER, 0U, 0, 0);
    (void)AbortAcquire(Core, MtkHusb311TypecConflict);
    return MtkHusb311TypecQuarantined;
  }
  Target = (MTK_HUSB311_U8)((Header &
            (MTK_HUSB311_U8)~MTK_HUSB311_TYPEC_HEADER_ROLE_MASK) |
            MTK_HUSB311_TYPEC_HEADER_DFP_SOURCE);
  Status = UpdateExact(Core, MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER,
                       MTK_HUSB311_TYPEC_HEADER_ROLE_MASK,
                       Header, Target,
                       MTK_HUSB311_TYPEC_TOKEN_FIELD_HEADER, 0U,
                       0, &After, &AppliedMask);
  if (AppliedMask != 0U) {
    RecordChangedField(Core, MTK_HUSB311_TYPEC_TOKEN_FIELD_HEADER,
                       0U, After);
  }
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  Core->Diagnostic.Step = 14U;
  Status = CheckQuietState(Core, 1, Core->TxResultBaseline, 1, 0);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  Status = CheckRoleAndRx(Core, HUSB311_ROLE_WRITABLE_MASK,
                          Core->ExpectedRoleControl,
                          Core->ExpectedRxDetect);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  {
    SP_HUSB311_CC_STATUS Cc;
    MTK_HUSB311_U8 Other = (Core->ProbePartner == MTK_HUSB311_TYPEC_PARTNER_VCONN_SINK) ?
      MTK_HUSB311_TYPEC_CC_RA : MTK_HUSB311_TYPEC_CC_OPEN;
    Status = ReadCc(Core, &Cc);
    if ((Status != MtkHusb311TypecSuccess) || Cc.CcStatusBit5 ||
        ((Core->ProbeCcPin == MTK_HUSB311_TYPEC_CC_PIN_1) &&
         ((Cc.DriverCc1Value != MTK_HUSB311_TYPEC_CC_RD) ||
          (Cc.DriverCc2Value != Other))) ||
        ((Core->ProbeCcPin == MTK_HUSB311_TYPEC_CC_PIN_2) &&
         ((Cc.DriverCc2Value != MTK_HUSB311_TYPEC_CC_RD) ||
          (Cc.DriverCc1Value != Other)))) {
      return AbortAcquire(Core, Status == MtkHusb311TypecSuccess
                                 ? MtkHusb311TypecConflict : Status);
    }
  }
  if (Core->ProbePartner == MTK_HUSB311_TYPEC_PARTNER_VCONN_SINK) {
    Status = StartVconn(Core);
    if (Status != MtkHusb311TypecSuccess) {
      return AbortAcquire(Core, Status);
    }
  }

  if (Core->TokenCounter == ~(MTK_HUSB311_TOKEN)0U) {
    return AbortAcquire(Core, MtkHusb311TypecNotReady);
  }
  Core->TokenCounter++;
  if (Core->TokenCounter == 0U) {
    return AbortAcquire(Core, MtkHusb311TypecNotReady);
  }
  Core->ActiveToken = Core->TokenCounter;
  Core->AttachedCcPin = Core->ProbeCcPin;
  Core->Partner = Core->ProbePartner;
  Core->State = MtkHusb311TypecStateOwned;
  Core->LastError = MtkHusb311TypecSuccess;
  *Token = Core->ActiveToken;
  return MtkHusb311TypecSuccess;
}

static MTK_HUSB311_TYPEC_STATUS
PollSourceProbe(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN *Token,
  int FastOpenProbe
  )
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U16 TxResult;

  if ((Core == 0) || (Token == 0) ||
      (Core->Signature != HUSB311_TYPEC_SIGNATURE)) {
    return MtkHusb311TypecInvalid;
  }
  *Token = 0U;
  if (Core->State == MtkHusb311TypecStateCleaning) {
    return FinishProbeCleanup(Core);
  }
  if (Core->State != MtkHusb311TypecStatePreparing) {
    return MtkHusb311TypecNotReady;
  }
  if (Core->ProbeWaitingForAttach != 0U) {
    Status = SampleSourceAttach(Core, FastOpenProbe);
    if (Status == MtkHusb311TypecSuccess) {
      return FinishSourceProbe(Core, Token);
    }
    return Status == MtkHusb311TypecPending ? Status : AbortAcquire(Core, Status);
  }
  Status = CheckQuietState(Core, 1, Core->TxResultBaseline, 0, &TxResult);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  if (TxResult != Core->TxResultBaseline) {
    return AbortAcquire(Core, MtkHusb311TypecNotReady);
  }
  Status = CheckOpenFields(Core);
  if (Status != MtkHusb311TypecSuccess) {
    return AbortAcquire(Core, Status);
  }
  Core->ProbeElapsedMs += MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS;
  if (Core->ProbeElapsedMs < MTK_HUSB311_TYPEC_TX_QUIESCENCE_MS) {
    return MtkHusb311TypecPending;
  }
  Core->LastError = MtkHusb311TypecSuccess;
  return AdvertiseSource(Core);
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecPollSourceProbe(MTK_HUSB311_TYPEC_CORE *Core, MTK_HUSB311_TOKEN *Token)
{
  return PollSourceProbe(Core, Token, 1);
}

static MTK_HUSB311_TYPEC_STATUS
RunCleanup(MTK_HUSB311_TYPEC_CORE *Core, MTK_HUSB311_TYPEC_STATUS Status)
{
  while (Status == MtkHusb311TypecPending) {
    Status = Core->Io.DelayMs(Core->Io.Context, MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS);
    if (Status != MtkHusb311TypecSuccess) {
      return QuarantineCleanup(Core, Status);
    }
    Status = CleanupOwned(Core);
  }
  return Status;
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecCancelSourceProbe(MTK_HUSB311_TYPEC_CORE *Core)
{
  if ((Core == 0) || (Core->Signature != HUSB311_TYPEC_SIGNATURE)) {
    return MtkHusb311TypecInvalid;
  }
  if (Core->State != MtkHusb311TypecStatePreparing) {
    return MtkHusb311TypecNotReady;
  }
  return RunCleanup(Core, CleanupOwned(Core));
}

static MTK_HUSB311_TYPEC_STATUS
AcquireSourceInternal(MTK_HUSB311_TYPEC_CORE *Core, MTK_HUSB311_TOKEN *Token,
                      int FastOpenProbe)
{
  MTK_HUSB311_TYPEC_STATUS Status;

  if ((Core == 0) || (Token == 0) ||
      (Core->Signature != HUSB311_TYPEC_SIGNATURE)) {
    return MtkHusb311TypecInvalid;
  }
  *Token = 0U;
  Status = MtkHusb311TypecBeginSourceProbe(Core);
  while (Status == MtkHusb311TypecPending) {
    Status = Core->Io.DelayMs(Core->Io.Context, MTK_HUSB311_TYPEC_SAMPLE_PERIOD_MS);
    if (Status == MtkHusb311TypecSuccess) {
      Status = PollSourceProbe(Core, Token, FastOpenProbe);
    } else if (Core->State == MtkHusb311TypecStateCleaning) {
      return QuarantineCleanup(Core, Status);
    } else {
      Status = AbortAcquire(Core, Status);
    }
  }
  return Status;
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecAcquireSource(MTK_HUSB311_TYPEC_CORE *Core, MTK_HUSB311_TOKEN *Token)
{
  return AcquireSourceInternal(Core, Token, 0);
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecProbeSource(MTK_HUSB311_TYPEC_CORE *Core, MTK_HUSB311_TOKEN *Token)
{
  return AcquireSourceInternal(Core, Token, 1);
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecValidateSource(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  )
{
  MTK_HUSB311_TYPEC_STATUS Status;
  MTK_HUSB311_U8 Role;
  MTK_HUSB311_U8 Rx;
  MTK_HUSB311_U8 Header;
  MTK_HUSB311_U16 TxResult;
  SP_HUSB311_CC_STATUS Cc;

  if ((Core == 0) || (Core->Signature != HUSB311_TYPEC_SIGNATURE)) {
    return MtkHusb311TypecInvalid;
  }
  if (!MtkHusb311TypecTokenActive(Core, Token)) {
    return MtkHusb311TypecStaleToken;
  }
  Status = CheckGuards(Core, 0);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = ReadIdentity(Core);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = ReadProtocolState(Core, &TxResult);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if (TxResult != (MTK_HUSB311_U16)(Core->TxResultBaseline &
                                   MTK_HUSB311_TYPEC_ALERT_TX_RESULT_MASK)) {
    return MtkHusb311TypecConflict;
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_ROLE_CONTROL, &Role);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_RX_DETECT, &Rx);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  Status = Read8(Core, MTK_HUSB311_TYPEC_REG_MESSAGE_HEADER, &Header);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if (Core->Partner == MTK_HUSB311_TYPEC_PARTNER_VCONN_SINK) {
    if ((Rx != Core->ExpectedRxDetect) || (Rx != 0U) ||
        ((Header & MTK_HUSB311_TYPEC_HEADER_ROLE_MASK) !=
         MTK_HUSB311_TYPEC_HEADER_DFP_SOURCE)) {
      return MtkHusb311TypecConflict;
    }
    return CheckVconnSource(Core, Role, Core->AttachedCcPin);
  }
  if ((Role != MTK_HUSB311_TYPEC_ROLE_SOURCE_RP_DFT) ||
      ((Role & Core->RoleOwnedMask) !=
       (Core->ExpectedRoleControl & Core->RoleOwnedMask)) ||
      (Rx != Core->ExpectedRxDetect) || (Rx != 0U) ||
      ((Header & MTK_HUSB311_TYPEC_HEADER_ROLE_MASK) !=
       MTK_HUSB311_TYPEC_HEADER_DFP_SOURCE)) {
    return MtkHusb311TypecConflict;
  }
  Status = ReadCc(Core, &Cc);
  if (Status != MtkHusb311TypecSuccess) {
    return Status;
  }
  if (Cc.CcStatusBit5 ||
      ((Core->AttachedCcPin == MTK_HUSB311_TYPEC_CC_PIN_1) &&
       ((Cc.DriverCc1Value != MTK_HUSB311_TYPEC_CC_RD) ||
        (Cc.DriverCc2Value != MTK_HUSB311_TYPEC_CC_OPEN))) ||
      ((Core->AttachedCcPin == MTK_HUSB311_TYPEC_CC_PIN_2) &&
       ((Cc.DriverCc2Value != MTK_HUSB311_TYPEC_CC_RD) ||
        (Cc.DriverCc1Value != MTK_HUSB311_TYPEC_CC_OPEN)))) {
    return MtkHusb311TypecConflict;
  }
  return MtkHusb311TypecSuccess;
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecSetOptions(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_U8 Options
  )
{
  if ((Core == 0) || (Core->Signature != HUSB311_TYPEC_SIGNATURE) ||
      ((Options & (MTK_HUSB311_U8)~(MTK_HUSB311_TYPEC_OPTION_VCONN |
                                    MTK_HUSB311_TYPEC_OPTION_CC_EVENTS)) != 0U)) {
    return MtkHusb311TypecInvalid;
  }
  if (Core->State != MtkHusb311TypecStateIdle) {
    return MtkHusb311TypecBusy;
  }
  Core->Options = Options;
  return MtkHusb311TypecSuccess;
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecStopVconn(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  )
{
  if ((Core == 0) || (Core->Signature != HUSB311_TYPEC_SIGNATURE)) {
    return MtkHusb311TypecInvalid;
  }
  if (!MtkHusb311TypecTokenActive(Core, Token)) {
    return MtkHusb311TypecStaleToken;
  }
  if ((Core->OwnedFields & (MTK_HUSB311_TYPEC_TOKEN_FIELD_ORIENT |
                            MTK_HUSB311_TYPEC_TOKEN_FIELD_VCONN |
                            MTK_HUSB311_TYPEC_TOKEN_FIELD_IDLE)) == 0U) {
    return MtkHusb311TypecSuccess;
  }
  Core->Diagnostic.Step = 19U;
  return RestoreVconnFields(Core);
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecStepCleanup(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  )
{
  MTK_HUSB311_TYPEC_STATUS Status;

  if ((Core == 0) || (Core->Signature != HUSB311_TYPEC_SIGNATURE)) {
    return MtkHusb311TypecInvalid;
  }
  if (Core->State == MtkHusb311TypecStateOwned) {
    if (!MtkHusb311TypecTokenActive(Core, Token)) {
      return MtkHusb311TypecStaleToken;
    }
    Status = CheckGuards(Core, 1);
    if (Status != MtkHusb311TypecSuccess) {
      Core->LastError = Status;
      return Status;
    }
  }
  if (Core->State == MtkHusb311TypecStateQuarantined) {
    Status = CheckGuards(Core, 1);
    if (Status != MtkHusb311TypecSuccess) {
      return QuarantineCleanup(Core, Status);
    }
    Status = ResolveConflict(Core);
    if (Status != MtkHusb311TypecSuccess) {
      return MtkHusb311TypecQuarantined;
    }
  }
  return CleanupOwned(Core);
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecReleaseSource(
  MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  )
{
  if ((Core == 0) || (Core->Signature != HUSB311_TYPEC_SIGNATURE)) {
    return MtkHusb311TypecInvalid;
  }
  if (!MtkHusb311TypecTokenActive(Core, Token)) {
    return MtkHusb311TypecStaleToken;
  }
  return RunCleanup(Core, MtkHusb311TypecStepCleanup(Core, Token));
}

MTK_HUSB311_TYPEC_STATUS
MtkHusb311TypecRetryCleanup(MTK_HUSB311_TYPEC_CORE *Core)
{
  if ((Core == 0) || (Core->Signature != HUSB311_TYPEC_SIGNATURE)) {
    return MtkHusb311TypecInvalid;
  }
  if (Core->State != MtkHusb311TypecStateQuarantined) {
    return MtkHusb311TypecNotReady;
  }
  return RunCleanup(Core, MtkHusb311TypecStepCleanup(Core, 0U));
}

int
MtkHusb311TypecTokenActive(
  const MTK_HUSB311_TYPEC_CORE *Core,
  MTK_HUSB311_TOKEN Token
  )
{
  return (Core != 0) && (Core->Signature == HUSB311_TYPEC_SIGNATURE) &&
         (Core->State == MtkHusb311TypecStateOwned) &&
         (Token != 0U) && (Core->ActiveToken == Token);
}
