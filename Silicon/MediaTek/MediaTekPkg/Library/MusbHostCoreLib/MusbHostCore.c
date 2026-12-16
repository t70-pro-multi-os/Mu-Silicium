// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Library/MusbHostCore.h>
#include <Library/MtkMusbPlatformCore.h>

#define REG_FADDR             0x000U
#define REG_POWER             0x001U
#define REG_INTRUSB           0x00AU
#define REG_INTRUSBE          0x00BU
#define REG_FRAME             0x00CU
#define REG_INDEX             0x00EU
#define REG_DEVCTL            0x060U
#define REG_TXFIFOSZ          0x062U
#define REG_RXFIFOSZ          0x063U
#define REG_TXFIFOADD         0x064U
#define REG_RXFIFOADD         0x066U
#define REG_CONFIGDATA        0x01FU  // INDEX = 0
#define REG_TXTOG             0x084U
#define REG_RXTOG             0x080U
#define REG_EP_BASE           0x010U
#define REG_FIFO_BASE         0x020U
#define REG_TXFUNCADDR        0x480U
#define REG_TXHUBADDR         0x482U
#define REG_RXFUNCADDR        0x484U
#define REG_RXHUBADDR         0x486U

#define REG_TXMAXP            0x00U
#define REG_TXCSR             0x02U
#define REG_RXMAXP            0x04U
#define REG_RXCSR             0x06U
#define REG_RXCOUNT           0x08U
#define REG_TXTYPE            0x0AU
#define REG_TXINTERVAL        0x0BU
#define REG_RXTYPE            0x0CU
#define REG_RXINTERVAL        0x0DU
#define REG_TYPE0             REG_TXTYPE
#define REG_NAKLIMIT0         REG_TXINTERVAL
#define REG_COUNT0            REG_RXCOUNT

#define POWER_HSMODE          0x10U
#define POWER_RESET           0x08U
#define POWER_RESUME          0x04U
#define POWER_SUSPENDM        0x02U
#define POWER_SOFTCONN        0x40U
#define SUSPEND_SETTLE_US      3000U
#define RESUME_SIGNAL_US      20000U
#define RESUME_RECOVERY_US    10000U

#define DEVCTL_FSDEV          0x40U
#define DEVCTL_LSDEV          0x20U
#define DEVCTL_HM              0x04U
#define DEVCTL_SESSION         0x01U
#define DEVCTL_BDEVICE         0x80U
#define DEVCTL_VBUS_MASK       0x18U
#define DEVCTL_VBUS_VALID      0x18U
#define DEVCTL_HOST_READY_MASK \
  (DEVCTL_HM | DEVCTL_SESSION | DEVCTL_BDEVICE | DEVCTL_VBUS_MASK)
#define DEVCTL_HOST_READY      (DEVCTL_HM | DEVCTL_SESSION | DEVCTL_VBUS_VALID)

#define INTR_CONNECT          0x10U
#define INTR_DISCONNECT       0x20U

#define CSR0_FLUSHFIFO        0x0100U
#define CSR0_TXPKTRDY         0x0002U
#define CSR0_RXPKTRDY         0x0001U
#define CSR0_H_STATUSPKT      0x0040U
#define CSR0_H_REQPKT         0x0020U
#define CSR0_H_ERROR          0x0010U
#define CSR0_H_SETUPPKT       0x0008U
#define CSR0_H_RXSTALL        0x0004U
#define CSR0_H_NAKTIMEOUT     0x0080U
#define CSR0_H_DIS_PING       0x0800U

#define TXCSR_AUTOSET         0x8000U
#define TXCSR_DMAENAB         0x1000U
#define TXCSR_FRCDATATOG      0x0800U
#define TXCSR_DMAMODE         0x0400U
#define TXCSR_TXPKTRDY        0x0001U
#define TXCSR_FLUSHFIFO       0x0008U
#define TXCSR_FIFONOTEMPTY    0x0002U
#define TXCSR_H_NAKTIMEOUT    0x0080U
#define TXCSR_H_RXSTALL       0x0020U
#define TXCSR_H_ERROR         0x0004U
#define TXCSR_H_WZC_BITS      0x00A6U

#define RXCSR_AUTOCLEAR       0x8000U
#define RXCSR_DMAENAB         0x2000U
#define RXCSR_DISNYET         0x1000U
#define RXCSR_PID_ERR         0x1000U  // host isochronous interpretation
#define RXCSR_INCOMPRX        0x0100U
#define RXCSR_FLUSHFIFO       0x0010U
#define RXCSR_DATAERROR       0x0008U
#define RXCSR_RXPKTRDY        0x0001U
#define RXCSR_H_AUTOREQ       0x4000U
#define RXCSR_H_RXSTALL       0x0040U
#define RXCSR_H_REQPKT        0x0020U
#define RXCSR_H_ERROR         0x0004U
#define RXCSR_H_WZC_BITS      0x004DU

#define CSR0_H_WZC_BITS       0x00A5U
#define MUSB_DEFAULT_TIMEOUT_MS 1000U
#define MUSB_MAX_TIMEOUT_MS     60000U
#define MUSB_POLL_DELAY_US      50U
/* A packet normally completes a few microseconds after its request. Each
 * wait re-reads the status without sleeping for its first MUSB_SPIN_POLLS
 * polls and only then sleeps MUSB_POLL_DELAY_US between polls. A fixed
 * 50 us sleep made every 512-byte bulk packet cost at least 50 us (about
 * 7 MB/s), so Windows Setup's 663 MB boot.wim took minutes to load. */
#define MUSB_SPIN_POLLS         64U
#define MUSB_MAX_POLL_COUNT     1200000U
#define MUSB_EP0_FLUSH_ATTEMPTS 5U
#define MUSB_TX_FLUSH_ATTEMPTS  100U

typedef struct {
  uint64_t StartedUs;
  uint64_t TimeoutUs;
  uint32_t PollBudget;
} MUSB_DEADLINE;

static int
RangeOk(const MUSB_HOST *Host, uint32_t Offset, uint32_t Width)
{
  return (Host != NULL) &&
         ((uint64_t)Offset + Width <= Host->Io.ControllerLength);
}

static MUSB_STATUS
CheckCancelled(MUSB_HOST *Host)
{
  if ((Host != NULL) && (Host->Io.Cancelled != NULL) &&
      Host->Io.Cancelled(Host->Io.Context)) {
    return MusbCancelled;
  }
  return MusbOk;
}

static MUSB_STATUS
Read8(MUSB_HOST *Host, uint32_t Offset, uint8_t *Value)
{
  if ((Value == NULL) || !RangeOk(Host, Offset, 1U) ||
      (Host->Io.Read8 == NULL) ||
      !Host->Io.Read8(Host->Io.Context, Offset, Value)) {
    return MusbIoError;
  }
  return MusbOk;
}

static MUSB_STATUS
Read16(MUSB_HOST *Host, uint32_t Offset, uint16_t *Value)
{
  if ((Value == NULL) || !RangeOk(Host, Offset, 2U) ||
      (Host->Io.Read16 == NULL) ||
      !Host->Io.Read16(Host->Io.Context, Offset, Value)) {
    return MusbIoError;
  }
  return MusbOk;
}

static MUSB_STATUS
Read32(MUSB_HOST *Host, uint32_t Offset, uint32_t *Value)
{
  if ((Value == NULL) || !RangeOk(Host, Offset, 4U) ||
      (Host->Io.Read32 == NULL) ||
      !Host->Io.Read32(Host->Io.Context, Offset, Value)) {
    return MusbIoError;
  }
  return MusbOk;
}

static MUSB_STATUS
Write8(MUSB_HOST *Host, uint32_t Offset, uint8_t Value)
{
  if (!RangeOk(Host, Offset, 1U) || (Host->Io.Write8 == NULL) ||
      !Host->Io.Write8(Host->Io.Context, Offset, Value)) {
    return MusbIoError;
  }
  return MusbOk;
}

static MUSB_STATUS
Write16(MUSB_HOST *Host, uint32_t Offset, uint16_t Value)
{
  if (!RangeOk(Host, Offset, 2U) || (Host->Io.Write16 == NULL) ||
      !Host->Io.Write16(Host->Io.Context, Offset, Value)) {
    return MusbIoError;
  }
  return MusbOk;
}

static MUSB_STATUS
Write32(MUSB_HOST *Host, uint32_t Offset, uint32_t Value)
{
  if (!RangeOk(Host, Offset, 4U) || (Host->Io.Write32 == NULL) ||
      !Host->Io.Write32(Host->Io.Context, Offset, Value)) {
    return MusbIoError;
  }
  return MusbOk;
}

static uint32_t
EpReg(uint8_t Endpoint, uint8_t Register)
{
  (void)Endpoint;
  return REG_EP_BASE + Register;
}

static uint32_t
FifoReg(uint8_t Endpoint)
{
  return REG_FIFO_BASE + ((uint32_t)Endpoint * 4U);
}

static MUSB_STATUS
SelectEndpoint(MUSB_HOST *Host, uint8_t Endpoint)
{
  return Write8(Host, REG_INDEX, Endpoint);
}

static MUSB_STATUS
TakeLock(MUSB_HOST *Host)
{
  if ((Host == NULL) || !Host->Initialized) {
    return MusbNotReady;
  }
  if ((Host->Io.TryLock != NULL) &&
      !Host->Io.TryLock(Host->Io.Context)) {
    return MusbBusy;
  }
  return MusbOk;
}

static void
DropLock(MUSB_HOST *Host)
{
  if ((Host != NULL) && (Host->Io.Unlock != NULL)) {
    Host->Io.Unlock(Host->Io.Context);
  }
}

static MUSB_STATUS
MakeDeadline(MUSB_HOST *Host, uint32_t TimeoutMilliseconds, MUSB_DEADLINE *Deadline)
{
  uint64_t TimeoutUs;

  if ((Host == NULL) || (Deadline == NULL) || (Host->Io.NowUs == NULL) ||
      (Host->Io.DelayUs == NULL)) {
    return MusbInvalid;
  }

  if (TimeoutMilliseconds == 0U) {
    TimeoutMilliseconds = MUSB_DEFAULT_TIMEOUT_MS;
  }
  if (TimeoutMilliseconds > MUSB_MAX_TIMEOUT_MS) {
    TimeoutMilliseconds = MUSB_MAX_TIMEOUT_MS;
  }

  TimeoutUs = (uint64_t)TimeoutMilliseconds * 1000U;
  Deadline->StartedUs = Host->Io.NowUs(Host->Io.Context);
  Deadline->TimeoutUs = TimeoutUs;
  Deadline->PollBudget = (uint32_t)(TimeoutUs / MUSB_POLL_DELAY_US) + 2U + MUSB_SPIN_POLLS;
  if (Deadline->PollBudget > MUSB_MAX_POLL_COUNT) {
    Deadline->PollBudget = MUSB_MAX_POLL_COUNT;
  }
  return MusbOk;
}

static int
Expired(MUSB_HOST *Host, const MUSB_DEADLINE *Deadline, uint32_t *Polls)
{
  uint64_t Now;

  (*Polls)++;
  if (*Polls >= Deadline->PollBudget) {
    return 1;
  }
  Now = Host->Io.NowUs(Host->Io.Context);
  return (Now - Deadline->StartedUs) >= Deadline->TimeoutUs;
}

static void
Pause(MUSB_HOST *Host, uint32_t Microseconds)
{
  Host->Io.DelayUs(Host->Io.Context, Microseconds);
}

static void
PollPause(MUSB_HOST *Host, uint32_t Polls)
{
  if (Polls > MUSB_SPIN_POLLS) {
    Pause(Host, MUSB_POLL_DELAY_US);
  }
}

static MUSB_STATUS
ReadBusState(MUSB_HOST *Host, uint8_t *DevCtl)
{
  MUSB_STATUS Status;

  Status = Read8(Host, REG_DEVCTL, DevCtl);
  if (Status != MusbOk) {
    return Status;
  }
  if ((*DevCtl & (DEVCTL_HM | DEVCTL_SESSION)) !=
      (DEVCTL_HM | DEVCTL_SESSION)) {
    return MusbNotReady;
  }
  return MusbOk;
}

static void
InvalidateIsoPipes(MUSB_HOST *Host)
{
  for (unsigned Index = 0U; Index < sizeof(Host->Iso) / sizeof(Host->Iso[0]); ++Index) {
    if (Host->Iso[Index].Owner != NULL) Host->Iso[Index].Disconnected = 1U;
  }
}

static void
SetDisconnected(MUSB_HOST *Host)
{
  if ((Host->PortStatus & MUSB_PORT_CONNECTION) != 0U) {
    InvalidateIsoPipes(Host);
    Host->PortStatus &= (uint16_t)~(MUSB_PORT_CONNECTION |
                                    MUSB_PORT_ENABLE |
                                    MUSB_PORT_RESET |
                                    MUSB_PORT_LOW_SPEED |
                                    MUSB_PORT_HIGH_SPEED |
                                    MUSB_PORT_SUSPEND);
    Host->PortChangeStatus |= MUSB_PORT_CHANGE_CONNECTION;
    Host->PortChangeStatus |= MUSB_PORT_CHANGE_ENABLE;
  }
}

/* Once a configured port loses VBUS, the hub must see and acknowledge
 * its detach before a powered attachment can reuse the change bit. */
static void
SetPortUnpowered(MUSB_HOST *Host)
{
  if ((Host->PortStatus & MUSB_PORT_CONNECTION) != 0U ||
      (Host->PortChangeStatus & MUSB_PORT_CHANGE_CONNECTION) != 0U) {
    Host->PortPowerLost = 1U;
  }
  SetDisconnected(Host);
  Host->PortStatus = 0U;
}

static MUSB_STATUS
PollPortEvents(MUSB_HOST *Host, uint8_t *DevCtlOut)
{
  MUSB_STATUS Status;
  uint8_t Interrupts;
  uint8_t DevCtl;
  uint8_t Relevant;
  uint8_t Speed;
  int Powered;
  int DetachPending;

  Status = Read8(Host, REG_INTRUSB, &Interrupts);
  if (Status != MusbOk) {
    return Status;
  }
  Relevant = (uint8_t)(Interrupts & Host->Config.InterruptMask &
                       (INTR_CONNECT | INTR_DISCONNECT | MUSB_HOST_RESUME_MASK));
  if (Relevant != 0U) {
    /*
     * The stock ISR acknowledges the USB interrupt register by writing back
     * the asserted bits (W1C). Acknowledge only the events this owner supports.
     */
    Status = Write8(Host, REG_INTRUSB, Relevant);
    if (Status != MusbOk) {
      return Status;
    }
  }

  Status = Read8(Host, REG_DEVCTL, &DevCtl);
  if (Status != MusbOk) {
    return Status;
  }

  /* The board supplies VBUS. The host core only reports its live state. */
  Powered = (DevCtl & DEVCTL_HOST_READY_MASK) == DEVCTL_HOST_READY;
  if (Powered) {
    Host->PortStatus |= MUSB_PORT_POWER;
  }
  Speed = (uint8_t)(DevCtl & (DEVCTL_FSDEV | DEVCTL_LSDEV));
  DetachPending = Host->PortPowerLost &&
                  ((Host->PortStatus & MUSB_PORT_CONNECTION) == 0U) &&
                  ((Host->PortChangeStatus & MUSB_PORT_CHANGE_CONNECTION) != 0U);
  if (!Powered) {
    SetPortUnpowered(Host);
  } else if (((Relevant & INTR_DISCONNECT) != 0U) ||
             ((Speed != DEVCTL_FSDEV) && (Speed != DEVCTL_LSDEV))) {
    SetDisconnected(Host);
  } else if (!DetachPending &&
             (((Relevant & INTR_CONNECT) != 0U) ||
              ((Host->PortStatus & MUSB_PORT_CONNECTION) == 0U))) {
    if ((Host->PortStatus & MUSB_PORT_ENABLE) != 0U) {
      Host->PortChangeStatus |= MUSB_PORT_CHANGE_ENABLE;
    }
    InvalidateIsoPipes(Host);
    Host->PortStatus |= MUSB_PORT_CONNECTION;
    Host->PortStatus &= (uint16_t)~(MUSB_PORT_ENABLE |
                                    MUSB_PORT_LOW_SPEED |
                                    MUSB_PORT_HIGH_SPEED |
                                    MUSB_PORT_SUSPEND);
    Host->PortChangeStatus |= MUSB_PORT_CHANGE_CONNECTION;
    if (Speed == DEVCTL_LSDEV) {
      Host->PortStatus |= MUSB_PORT_LOW_SPEED;
    }
  }

  if (DevCtlOut != NULL) {
    *DevCtlOut = DevCtl;
  }
  return MusbOk;
}

static MUSB_STATUS
RequirePort(MUSB_HOST *Host, uint16_t Required)
{
  MUSB_STATUS Status;

  Status = PollPortEvents(Host, NULL);
  if (Status != MusbOk) {
    return Status;
  }
  if ((Host->PortStatus & MUSB_PORT_POWER) == 0U) {
    return MusbNotReady;
  }
  return ((Host->PortStatus & Required) == Required) ? MusbOk : MusbDisconnected;
}

static MUSB_STATUS
CheckConnected(MUSB_HOST *Host)
{
  MUSB_STATUS Status;

  Status = RequirePort(Host, MUSB_PORT_ENABLE);
  if ((Status == MusbOk) && ((Host->PortStatus & MUSB_PORT_SUSPEND) != 0U)) {
    return MusbNotReady;
  }
  return Status;
}

static MUSB_STATUS
WriteFifo(MUSB_HOST *Host, uint8_t Endpoint, const uint8_t *Data, uint32_t Length)
{
  MUSB_STATUS Status;
  uint32_t Offset;
  uint32_t Position;
  uint32_t Word;

  if ((Length != 0U) && (Data == NULL)) {
    return MusbInvalid;
  }
  Offset = FifoReg(Endpoint);
  if (!RangeOk(Host, Offset, 4U)) {
    return MusbIoError;
  }

  Position = 0U;
  while (Position + 4U <= Length) {
    Status = CheckCancelled(Host);
    if (Status != MusbOk) return Status;
    Word = (uint32_t)Data[Position] |
           ((uint32_t)Data[Position + 1U] << 8) |
           ((uint32_t)Data[Position + 2U] << 16) |
           ((uint32_t)Data[Position + 3U] << 24);
    Status = Write32(Host, Offset, Word);
    if (Status != MusbOk) {
      return Status;
    }
    Position += 4U;
  }
  if (Position + 2U <= Length) {
    uint16_t Half;
    Status = CheckCancelled(Host);
    if (Status != MusbOk) return Status;
    Half = (uint16_t)Data[Position] |
                    (uint16_t)((uint16_t)Data[Position + 1U] << 8);
    Status = Write16(Host, Offset, Half);
    if (Status != MusbOk) {
      return Status;
    }
    Position += 2U;
  }
  if (Position < Length) {
    Status = CheckCancelled(Host);
    if (Status != MusbOk) return Status;
    Status = Write8(Host, Offset, Data[Position]);
    if (Status != MusbOk) {
      return Status;
    }
  }
  return MusbOk;
}

static MUSB_STATUS
ReadFifo(MUSB_HOST *Host, uint8_t Endpoint, uint8_t *Data, uint32_t Length)
{
  MUSB_STATUS Status;
  uint32_t Offset;
  uint32_t Position;
  uint32_t Word;
  uint16_t Half;

  if ((Length != 0U) && (Data == NULL)) {
    return MusbInvalid;
  }
  Offset = FifoReg(Endpoint);
  if (!RangeOk(Host, Offset, 4U)) {
    return MusbIoError;
  }

  Position = 0U;
  while (Position + 4U <= Length) {
    Status = CheckCancelled(Host);
    if (Status != MusbOk) return Status;
    Status = Read32(Host, Offset, &Word);
    if (Status != MusbOk) {
      return Status;
    }
    Data[Position] = (uint8_t)Word;
    Data[Position + 1U] = (uint8_t)(Word >> 8);
    Data[Position + 2U] = (uint8_t)(Word >> 16);
    Data[Position + 3U] = (uint8_t)(Word >> 24);
    Position += 4U;
  }
  if (Position + 2U <= Length) {
    Status = CheckCancelled(Host);
    if (Status != MusbOk) return Status;
    Status = Read16(Host, Offset, &Half);
    if (Status != MusbOk) {
      return Status;
    }
    Data[Position] = (uint8_t)Half;
    Data[Position + 1U] = (uint8_t)(Half >> 8);
    Position += 2U;
  }
  if (Position < Length) {
    uint8_t Byte;
    Status = CheckCancelled(Host);
    if (Status != MusbOk) return Status;
    Status = Read8(Host, Offset, &Byte);
    if (Status != MusbOk) {
      return Status;
    }
    Data[Position] = Byte;
  }
  return MusbOk;
}

static MUSB_STATUS
FlushEp0(MUSB_HOST *Host)
{
  MUSB_STATUS Status;
  uint16_t Csr;
  uint32_t Attempt;

  Status = SelectEndpoint(Host, 0U);
  if (Status != MusbOk) {
    return Status;
  }
  for (Attempt = 0U; Attempt < MUSB_EP0_FLUSH_ATTEMPTS; ++Attempt) {
    Status = Read16(Host, EpReg(0U, REG_TXCSR), &Csr);
    if (Status != MusbOk) {
      return Status;
    }
    if ((Csr & (CSR0_TXPKTRDY | CSR0_RXPKTRDY)) == 0U) {
      break;
    }
    Status = Write16(Host, EpReg(0U, REG_TXCSR), CSR0_FLUSHFIFO);
    if (Status != MusbOk) {
      return Status;
    }
    Pause(Host, 10U);
  }
  Status = Read16(Host, EpReg(0U, REG_TXCSR), &Csr);
  if (Status != MusbOk) {
    return Status;
  }
  if ((Csr & (CSR0_TXPKTRDY | CSR0_RXPKTRDY)) != 0U) {
    return MusbTimeout;
  }
  return Write16(Host, EpReg(0U, REG_TXCSR), 0U);
}

static MUSB_STATUS
FlushTx(MUSB_HOST *Host)
{
  MUSB_STATUS Status;
  uint16_t Csr;
  uint32_t Attempt;

  for (Attempt = 0U; Attempt < MUSB_TX_FLUSH_ATTEMPTS; ++Attempt) {
    Status = Read16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXCSR), &Csr);
    if (Status != MusbOk) {
      return Status;
    }
    if ((Csr & (TXCSR_FIFONOTEMPTY | TXCSR_TXPKTRDY)) == 0U) {
      return MusbOk;
    }
    Csr &= (uint16_t)~TXCSR_TXPKTRDY;
    Csr |= TXCSR_FLUSHFIFO;
    Status = Write16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXCSR), Csr);
    if (Status != MusbOk) {
      return Status;
    }
    Pause(Host, 10U);
  }
  return MusbTimeout;
}

static MUSB_STATUS
FlushRx(MUSB_HOST *Host)
{
  MUSB_STATUS Status;
  uint32_t Offset;
  uint16_t Flush;

  Offset = EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCSR);
  Flush = RXCSR_FLUSHFIFO | RXCSR_RXPKTRDY;
  Status = Write16(Host, Offset, Flush);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Write16(Host, Offset, Flush);
  if (Status != MusbOk) {
    return Status;
  }
  {
    uint16_t Csr;
    Status = Read16(Host, Offset, &Csr);
    if (Status != MusbOk) {
      return Status;
    }
    if ((Csr & (RXCSR_RXPKTRDY | RXCSR_H_REQPKT)) != 0U) {
      return MusbTimeout;
    }
  }
  return MusbOk;
}

static MUSB_STATUS
ValidateRoute(MUSB_HOST *Host, uint8_t DeviceSpeed,
              const MUSB_HOST_ROUTE *Route)
{
  MUSB_STATUS Status;
  uint8_t Power;

  if ((DeviceSpeed > MUSB_SPEED_HIGH) ||
      ((Route != NULL) &&
       ((Route->HubAddress > 127U) || (Route->HubPort > 127U) ||
        (Route->MultiTt > 1U) || (Route->Reserved != 0U) ||
        ((Route->HubAddress == 0U) != (Route->HubPort == 0U)) ||
        ((Route->HubAddress == 0U) && (Route->MultiTt != 0U))))) {
    return MusbInvalid;
  }
  if ((Route == NULL) || (Route->HubAddress == 0U)) {
    return MusbOk;
  }
  if (DeviceSpeed == MUSB_SPEED_HIGH) {
    return MusbInvalid;
  }
  // A TT is meaningful only while the root link is high speed.  Check
  // before touching an endpoint or its FIFO, under the controller lock.
  Status = Read8(Host, REG_POWER, &Power);
  if (Status != MusbOk) {
    return Status;
  }
  return ((Power & POWER_HSMODE) != 0U) ? MusbOk : MusbNotReady;
}

static MUSB_STATUS
SetTargetAddress(MUSB_HOST *Host, uint8_t Endpoint, uint8_t DeviceAddress,
                 uint8_t DeviceSpeed, uint8_t TypeRegister, int Receive,
                 const MUSB_HOST_ROUTE *Route)
{
  MUSB_STATUS Status;
  uint8_t Power;
  uint16_t FunctionAddress;
  uint32_t FunctionOffset;
  uint32_t HubOffset;

  Status = Read8(Host, REG_POWER, &Power);
  if (Status != MusbOk) {
    return Status;
  }

  FunctionAddress = DeviceAddress;
  // The MTK full-speed extension is TX-only; RXFUNCADDR stays 7-bit.
  if (!Receive && ((Power & POWER_HSMODE) != 0U) &&
      ((TypeRegister & 0xC0U) == 0x80U) &&
      (DeviceSpeed == MUSB_SPEED_FULL)) {
    FunctionAddress |= 0x0100U;
  }

  if (Receive) {
    FunctionOffset = REG_RXFUNCADDR + (8U * Endpoint);
    HubOffset = REG_RXHUBADDR + (8U * Endpoint);
  } else {
    FunctionOffset = REG_TXFUNCADDR + (8U * Endpoint);
    HubOffset = REG_TXHUBADDR + (8U * Endpoint);
  }

  Status = Write16(Host, FunctionOffset, FunctionAddress);
  if (Status != MusbOk) {
    return Status;
  }
  if ((Route == NULL) || (Route->HubAddress == 0U)) {
    return Write16(Host, HubOffset, 0U);
  }
  // The original MTK module uses two 16-bit RMW operations at +0x482
  // (TX) or +0x486 (RX), not byte writes to HUBADDR/HUBPORT.
  {
    uint16_t Hub;
    Status = Read16(Host, HubOffset, &Hub);
    if (Status != MusbOk) {
      return Status;
    }
    Hub = (uint16_t)((Hub & 0xFF00U) | Route->HubAddress |
                     (Route->MultiTt ? 0x80U : 0U));
    Status = Write16(Host, HubOffset, Hub);
    if (Status != MusbOk) {
      return Status;
    }
    Status = Read16(Host, HubOffset, &Hub);
    if (Status != MusbOk) {
      return Status;
    }
    Hub = (uint16_t)((Hub & 0x00FFU) | ((uint16_t)Route->HubPort << 8));
    return Write16(Host, HubOffset, Hub);
  }
}

static MUSB_STATUS
SetToggle(MUSB_HOST *Host, uint8_t Endpoint, uint8_t Toggle, int Receive)
{
  uint32_t Offset;
  uint32_t Mask;
  uint32_t Value;
  MUSB_STATUS Status;

  Offset = Receive ? REG_RXTOG : REG_TXTOG;
  Mask = 1U << Endpoint;
  Value = (1U << (Endpoint + 16U)) | (Toggle ? Mask : 0U);
  Status = Write32(Host, Offset, Value);
  if (Status != MusbOk) {
    return Status;
  }
  return Write32(Host, Offset, Toggle ? Mask : 0U);
}

static MUSB_STATUS
ReadRxToggle(MUSB_HOST *Host, uint8_t Endpoint, uint8_t *Toggle)
{
  MUSB_STATUS Status;
  uint32_t Value;

  if ((Endpoint >= MUSB_HOST_MAX_ENDPOINTS) || (Toggle == NULL)) {
    return MusbInvalid;
  }
  Status = Read32(Host, REG_RXTOG, &Value);
  if (Status != MusbOk) {
    return Status;
  }
  *Toggle = (uint8_t)((Value & (1U << Endpoint)) != 0U);
  return MusbOk;
}

static MUSB_STATUS
PreserveRxToggleIfReady(MUSB_HOST *Host, uint8_t *Toggle)
{
  MUSB_STATUS Status;
  uint16_t Csr;

  Status = Read16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCSR), &Csr);
  if (Status != MusbOk) {
    return Status;
  }
  if ((Csr & RXCSR_RXPKTRDY) == 0U) {
    return MusbOk;
  }
  return ReadRxToggle(Host, MUSB_HOST_PIO_ENDPOINT, Toggle);
}

static MUSB_STATUS
ReturnRxWaitError(MUSB_HOST *Host, uint8_t *Toggle, MUSB_STATUS Status)
{
  MUSB_STATUS CaptureStatus;

  CaptureStatus = PreserveRxToggleIfReady(Host, Toggle);
  return (CaptureStatus == MusbOk) ? Status : CaptureStatus;
}

static MUSB_STATUS
ClearEp0AfterError(MUSB_HOST *Host)
{
  MUSB_STATUS Status;
  uint16_t Csr;

  Status = Read16(Host, EpReg(0U, REG_TXCSR), &Csr);
  if (Status != MusbOk) {
    return Status;
  }
  if ((Csr & CSR0_H_REQPKT) != 0U) {
    Csr &= (uint16_t)~CSR0_H_REQPKT;
    Status = Write16(Host, EpReg(0U, REG_TXCSR), Csr);
    if (Status != MusbOk) {
      return Status;
    }
    Csr &= (uint16_t)~CSR0_H_NAKTIMEOUT;
    Status = Write16(Host, EpReg(0U, REG_TXCSR), Csr);
    if (Status != MusbOk) {
      return Status;
    }
  } else {
    Status = FlushEp0(Host);
    if (Status != MusbOk) {
      return Status;
    }
  }
  Status = Write8(Host, EpReg(0U, REG_NAKLIMIT0), 0U);
  if (Status != MusbOk) {
    return Status;
  }
  return Write16(Host, EpReg(0U, REG_TXCSR), 0U);
}

static MUSB_STATUS
ClearDataEndpointAfterError(MUSB_HOST *Host, int Receive)
{
  MUSB_STATUS Status;
  uint16_t Csr;
  uint32_t Offset;

  if (Receive) {
    Status = FlushRx(Host);
    if (Status != MusbOk) {
      return Status;
    }
    Status = Read16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCSR), &Csr);
    if (Status != MusbOk) {
      return Status;
    }
    Csr &= (uint16_t)~(RXCSR_H_REQPKT | RXCSR_H_AUTOREQ |
                       RXCSR_AUTOCLEAR | RXCSR_DMAENAB |
                       RXCSR_H_RXSTALL | RXCSR_H_ERROR |
                       RXCSR_DATAERROR | RXCSR_RXPKTRDY);
    Status = Write16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCSR), Csr);
    if (Status != MusbOk) {
      return Status;
    }
    return Write8(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXINTERVAL), 0U);
  }

  Status = FlushTx(Host);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Read16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXCSR), &Csr);
  if (Status != MusbOk) {
    return Status;
  }
  Csr &= (uint16_t)~(TXCSR_AUTOSET | TXCSR_DMAENAB |
                     TXCSR_H_ERROR | TXCSR_H_RXSTALL |
                     TXCSR_H_NAKTIMEOUT | TXCSR_TXPKTRDY);
  Status = Write16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXCSR), Csr);
  if (Status != MusbOk) {
    return Status;
  }
  Csr &= (uint16_t)~TXCSR_DMAMODE;
  Status = Write16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXCSR), Csr);
  if (Status != MusbOk) {
    return Status;
  }
  Offset = EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXINTERVAL);
  return Write8(Host, Offset, 0U);
}

static MUSB_STATUS
WaitEp0Tx(MUSB_HOST *Host, const MUSB_DEADLINE *Deadline, uint16_t RetryCommand)
{
  MUSB_STATUS Status;
  uint16_t Csr;
  uint32_t Polls;

  Polls = 0U;
  for (;;) {
    Status = CheckCancelled(Host);
    if (Status != MusbOk) {
      // A cancellation can race with completion. Confirm an idle EP0 CSR once
      // so the caller can account for a packet that completed before abort.
      if ((Read16(Host, EpReg(0U, REG_TXCSR), &Csr) == MusbOk) &&
          ((Csr & (CSR0_TXPKTRDY | CSR0_RXPKTRDY | CSR0_H_NAKTIMEOUT |
                   CSR0_H_ERROR | CSR0_H_RXSTALL)) == 0U)) {
        return MusbOk;
      }
      return MusbCancelled;
    }
    uint8_t DevCtl;
    Status = PollPortEvents(Host, &DevCtl);
    if (Status != MusbOk) {
      return Status;
    }
    if (((DevCtl & (DEVCTL_HM | DEVCTL_SESSION)) !=
         (DEVCTL_HM | DEVCTL_SESSION)) ||
        ((Host->PortStatus & MUSB_PORT_ENABLE) == 0U)) {
      return MusbDisconnected;
    }
    Status = Read16(Host, EpReg(0U, REG_TXCSR), &Csr);
    if (Status != MusbOk) {
      return Status;
    }
    if ((Csr & CSR0_H_RXSTALL) != 0U) {
      return MusbStall;
    }
    if ((Csr & CSR0_H_ERROR) != 0U) {
      return MusbProtocolError;
    }
    if ((Csr & CSR0_H_NAKTIMEOUT) != 0U) {
      Status = CheckCancelled(Host);
      if (Status != MusbOk) return Status;
      Status = Write16(Host, EpReg(0U, REG_TXCSR), 0U);
      if (Status != MusbOk) {
        return Status;
      }
      Status = Write16(Host, EpReg(0U, REG_TXCSR), RetryCommand);
      if (Status != MusbOk) {
        return Status;
      }
    } else if ((Csr & CSR0_TXPKTRDY) == 0U) {
      return MusbOk;
    }
    if (Expired(Host, Deadline, &Polls)) {
      return MusbTimeout;
    }
    PollPause(Host, Polls);
  }
}

static MUSB_STATUS
WaitEp0Rx(MUSB_HOST *Host, const MUSB_DEADLINE *Deadline, uint16_t RetryCommand,
          uint16_t *Count, int StatusStage)
{
  MUSB_STATUS Status;
  uint16_t Csr;
  uint32_t Polls;

  Polls = 0U;
  for (;;) {
    Status = CheckCancelled(Host);
    if (Status != MusbOk) return Status;
    uint8_t DevCtl;
    Status = PollPortEvents(Host, &DevCtl);
    if (Status != MusbOk) {
      return Status;
    }
    if (((DevCtl & (DEVCTL_HM | DEVCTL_SESSION)) !=
         (DEVCTL_HM | DEVCTL_SESSION)) ||
        ((Host->PortStatus & MUSB_PORT_ENABLE) == 0U)) {
      return MusbDisconnected;
    }
    Status = Read16(Host, EpReg(0U, REG_TXCSR), &Csr);
    if (Status != MusbOk) {
      return Status;
    }
    if ((Csr & CSR0_H_RXSTALL) != 0U) {
      return MusbStall;
    }
    if ((Csr & CSR0_H_ERROR) != 0U) {
      return MusbProtocolError;
    }
    if ((Csr & CSR0_H_NAKTIMEOUT) != 0U) {
      Status = CheckCancelled(Host);
      if (Status != MusbOk) return Status;
      Status = Write16(Host, EpReg(0U, REG_TXCSR), 0U);
      if (Status != MusbOk) {
        return Status;
      }
      Status = Write16(Host, EpReg(0U, REG_TXCSR), RetryCommand);
      if (Status != MusbOk) {
        return Status;
      }
    } else if (((Csr & CSR0_RXPKTRDY) != 0U) ||
               (StatusStage && ((Csr & CSR0_H_REQPKT) == 0U))) {
      if ((Csr & CSR0_RXPKTRDY) != 0U) {
        uint8_t ByteCount;
        Status = Read8(Host, EpReg(0U, REG_COUNT0), &ByteCount);
        if (Status != MusbOk) {
          return Status;
        }
        *Count = ByteCount;
      } else {
        *Count = 0U;
      }
      return MusbOk;
    }
    if (Expired(Host, Deadline, &Polls)) {
      return MusbTimeout;
    }
    PollPause(Host, Polls);
  }
}

static MUSB_STATUS
WaitTx(MUSB_HOST *Host, const MUSB_DEADLINE *Deadline)
{
  MUSB_STATUS Status;
  uint16_t Csr;
  uint32_t Polls;
  uint32_t Offset;

  Offset = EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXCSR);
  Polls = 0U;
  for (;;) {
    Status = CheckCancelled(Host);
    if (Status != MusbOk) {
      // Count an in-flight packet only if the hardware already reports idle.
      if ((Read16(Host, Offset, &Csr) == MusbOk) &&
          ((Csr & (TXCSR_FIFONOTEMPTY | TXCSR_TXPKTRDY |
                   TXCSR_H_NAKTIMEOUT | TXCSR_H_RXSTALL |
                   TXCSR_H_ERROR)) == 0U)) {
        return MusbOk;
      }
      return MusbCancelled;
    }
    uint8_t DevCtl;
    Status = PollPortEvents(Host, &DevCtl);
    if (Status != MusbOk) {
      return Status;
    }
    if (((DevCtl & (DEVCTL_HM | DEVCTL_SESSION)) !=
         (DEVCTL_HM | DEVCTL_SESSION)) ||
        ((Host->PortStatus & MUSB_PORT_ENABLE) == 0U)) {
      return MusbDisconnected;
    }
    Status = Read16(Host, Offset, &Csr);
    if (Status != MusbOk) {
      return Status;
    }
    if ((Csr & TXCSR_H_RXSTALL) != 0U) {
      return MusbStall;
    }
    if ((Csr & TXCSR_H_ERROR) != 0U) {
      return MusbProtocolError;
    }
    if ((Csr & TXCSR_H_NAKTIMEOUT) != 0U) {
      Status = CheckCancelled(Host);
      if (Status != MusbOk) {
        return Status;
      }
      Status = Write16(Host, Offset,
                       (uint16_t)((TXCSR_H_WZC_BITS & ~TXCSR_H_NAKTIMEOUT) |
                                  TXCSR_TXPKTRDY));
      if (Status != MusbOk) {
        return Status;
      }
    } else if ((Csr & (TXCSR_FIFONOTEMPTY | TXCSR_TXPKTRDY)) == 0U) {
      return MusbOk;
    }
    if (Expired(Host, Deadline, &Polls)) {
      return MusbTimeout;
    }
    PollPause(Host, Polls);
  }
}

static MUSB_STATUS
RequestRxPacket(MUSB_HOST *Host)
{
  MUSB_STATUS Status;
  uint16_t Csr;
  uint32_t Offset;

  Offset = EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCSR);
  Status = Read16(Host, Offset, &Csr);
  if (Status != MusbOk) {
    return Status;
  }
  Csr |= RXCSR_H_WZC_BITS;
  Csr &= (uint16_t)~(RXCSR_RXPKTRDY | RXCSR_H_REQPKT |
                     RXCSR_DATAERROR);
  Csr |= RXCSR_H_REQPKT;
  return Write16(Host, Offset, Csr);
}

/* Ends an interrupt IN poll at its deadline without dropping a report. The
 * endpoint keeps issuing IN tokens while REQPKT is set, and a split
 * transaction may still be completing through the hub's TT, so flushing at
 * once can discard a packet the device already counts as delivered (a lost
 * key release repeats the key). Stop further tokens with REQPKT alone (the
 * write-zero-to-clear bits are written as one, so RXPKTRDY is kept), give
 * a transaction already on the bus SettleUs to finish, and return a packet
 * that arrives like any other. */
static MUSB_STATUS
StopRxPoll(MUSB_HOST *Host, uint32_t SettleUs, uint16_t *PacketLength,
           uint8_t *DataToggle)
{
  MUSB_STATUS Status;
  uint16_t Csr;
  uint32_t Offset;
  uint32_t Waited;

  Offset = EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCSR);
  Status = Read16(Host, Offset, &Csr);
  if (Status != MusbOk) {
    return ReturnRxWaitError(Host, DataToggle, Status);
  }
  if ((Csr & RXCSR_RXPKTRDY) == 0U) {
    Csr |= RXCSR_H_WZC_BITS;
    Csr &= (uint16_t)~RXCSR_H_REQPKT;
    Status = Write16(Host, Offset, Csr);
    if (Status != MusbOk) {
      return ReturnRxWaitError(Host, DataToggle, Status);
    }
    for (Waited = 0U;; Waited += MUSB_POLL_DELAY_US) {
      Status = Read16(Host, Offset, &Csr);
      if (Status != MusbOk) {
        return ReturnRxWaitError(Host, DataToggle, Status);
      }
      if (((Csr & (RXCSR_RXPKTRDY | RXCSR_H_RXSTALL | RXCSR_H_ERROR |
                   RXCSR_INCOMPRX)) != 0U) || (Waited >= SettleUs)) {
        break;
      }
      Pause(Host, MUSB_POLL_DELAY_US);
    }
  }
  if ((Csr & RXCSR_H_RXSTALL) != 0U) {
    return ReturnRxWaitError(Host, DataToggle, MusbStall);
  }
  if ((Csr & (RXCSR_H_ERROR | RXCSR_INCOMPRX)) != 0U) {
    return ReturnRxWaitError(Host, DataToggle, MusbProtocolError);
  }
  if ((Csr & RXCSR_RXPKTRDY) == 0U) {
    return ReturnRxWaitError(Host, DataToggle, MusbTimeout);
  }
  Status = ReadRxToggle(Host, MUSB_HOST_PIO_ENDPOINT, DataToggle);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Read16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCOUNT),
                  PacketLength);
  return (Status == MusbOk) ? Status :
         ReturnRxWaitError(Host, DataToggle, Status);
}

/* StopSettleUs is nonzero only for an interrupt IN poll (see StopRxPoll). */
static MUSB_STATUS
WaitRxPacket(MUSB_HOST *Host, const MUSB_DEADLINE *Deadline,
             uint16_t *PacketLength, uint8_t *DataToggle, int SinglePoll,
             uint32_t StopSettleUs)
{
  MUSB_STATUS Status;
  uint16_t Csr;
  uint32_t Offset;
  uint32_t Polls;

  Offset = EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCSR);
  Polls = 0U;
  for (;;) {
    Status = CheckCancelled(Host);
    if (Status != MusbOk) {
      return ReturnRxWaitError(Host, DataToggle, Status);
    }
    uint8_t DevCtl;
    Status = PollPortEvents(Host, &DevCtl);
    if (Status != MusbOk) {
      return ReturnRxWaitError(Host, DataToggle, Status);
    }
    if (((DevCtl & (DEVCTL_HM | DEVCTL_SESSION)) !=
         (DEVCTL_HM | DEVCTL_SESSION)) ||
        ((Host->PortStatus & MUSB_PORT_ENABLE) == 0U)) {
      return ReturnRxWaitError(Host, DataToggle, MusbDisconnected);
    }
    Status = Read16(Host, Offset, &Csr);
    if (Status != MusbOk) {
      return ReturnRxWaitError(Host, DataToggle, Status);
    }
    if ((Csr & RXCSR_H_RXSTALL) != 0U) {
      return ReturnRxWaitError(Host, DataToggle, MusbStall);
    }
    if ((Csr & RXCSR_H_ERROR) != 0U) {
      return ReturnRxWaitError(Host, DataToggle, MusbProtocolError);
    }
    if ((Csr & RXCSR_INCOMPRX) != 0U) {
      return ReturnRxWaitError(Host, DataToggle, MusbProtocolError);
    }
    if ((Csr & RXCSR_DATAERROR) != 0U) {
      if (SinglePoll) {
        // An idle endpoint can wait for the next software-scheduled poll.
        return ReturnRxWaitError(Host, DataToggle, MusbTimeout);
      }
      Status = CheckCancelled(Host);
      if (Status != MusbOk) {
        return ReturnRxWaitError(Host, DataToggle, Status);
      }
      if ((Csr & RXCSR_RXPKTRDY) != 0U) {
        Status = ReadRxToggle(Host, MUSB_HOST_PIO_ENDPOINT, DataToggle);
        if (Status != MusbOk) {
          return Status;
        }
      }
      Csr |= RXCSR_H_WZC_BITS;
      Csr &= (uint16_t)~(RXCSR_DATAERROR | RXCSR_RXPKTRDY |
                         RXCSR_H_REQPKT);
      Status = Write16(Host, Offset, Csr);
      if (Status != MusbOk) {
        return ReturnRxWaitError(Host, DataToggle, Status);
      }
      Status = RequestRxPacket(Host);
      if (Status != MusbOk) {
        return ReturnRxWaitError(Host, DataToggle, Status);
      }
    } else if ((Csr & RXCSR_RXPKTRDY) != 0U) {
      Status = ReadRxToggle(Host, MUSB_HOST_PIO_ENDPOINT, DataToggle);
      if (Status != MusbOk) {
        return Status;
      }
      Status = Read16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCOUNT),
                      PacketLength);
      return (Status == MusbOk) ? Status :
             ReturnRxWaitError(Host, DataToggle, Status);
    }
    if (Expired(Host, Deadline, &Polls)) {
      if (StopSettleUs != 0U) {
        return StopRxPoll(Host, StopSettleUs, PacketLength, DataToggle);
      }
      return ReturnRxWaitError(Host, DataToggle, MusbTimeout);
    }
    PollPause(Host, Polls);
  }
}

static MUSB_STATUS
FinishRxPacket(MUSB_HOST *Host, int RequestAnother)
{
  MUSB_STATUS Status;
  uint16_t Csr;
  uint32_t Offset;

  Offset = EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCSR);
  Status = Read16(Host, Offset, &Csr);
  if (Status != MusbOk) {
    return Status;
  }
  Csr |= RXCSR_H_WZC_BITS;
  Csr &= (uint16_t)~(RXCSR_RXPKTRDY | RXCSR_H_REQPKT |
                     RXCSR_DATAERROR);
  if (RequestAnother) {
    Csr |= RXCSR_H_REQPKT;
  }
  return Write16(Host, Offset, Csr);
}

static MUSB_STATUS
PrepareTxEndpoint(MUSB_HOST *Host, uint8_t DeviceAddress, uint8_t Endpoint,
                  uint8_t Speed, uint8_t TransferType, uint16_t MaximumPacket,
                  uint8_t Interval, uint8_t Toggle,
                  const MUSB_HOST_ROUTE *Route)
{
  MUSB_STATUS Status;
  uint8_t TypeRegister;
  uint16_t Csr;

  Status = SelectEndpoint(Host, MUSB_HOST_PIO_ENDPOINT);
  if (Status != MusbOk) {
    return Status;
  }
  Status = FlushTx(Host);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Read16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXCSR), &Csr);
  if (Status != MusbOk) {
    return Status;
  }
  Csr &= (uint16_t)~(TXCSR_H_NAKTIMEOUT | TXCSR_AUTOSET |
                     TXCSR_DMAENAB | TXCSR_FRCDATATOG |
                     TXCSR_H_RXSTALL | TXCSR_H_ERROR |
                     TXCSR_TXPKTRDY);
  Status = Write16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXCSR), Csr);
  if (Status != MusbOk) {
    return Status;
  }
  Csr &= (uint16_t)~TXCSR_DMAMODE;
  Status = Write16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXCSR), Csr);
  if (Status != MusbOk) {
    return Status;
  }

  TypeRegister = (uint8_t)((TransferType << 4) |
                           (Endpoint & 0x0FU) |
                           ((Speed == MUSB_SPEED_HIGH) ? 0x40U :
                            (Speed == MUSB_SPEED_FULL) ? 0x80U : 0xC0U));
  Status = Write8(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXTYPE),
                  TypeRegister);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Write16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXMAXP),
                   MaximumPacket);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Write8(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXINTERVAL),
                  Interval);
  if (Status != MusbOk) {
    return Status;
  }
  Status = SetTargetAddress(Host, MUSB_HOST_PIO_ENDPOINT, DeviceAddress,
                            Speed, TypeRegister, 0, Route);
  if (Status != MusbOk) {
    return Status;
  }
  return SetToggle(Host, MUSB_HOST_PIO_ENDPOINT, Toggle, 0);
}

static MUSB_STATUS
PrepareRxEndpointOn(MUSB_HOST *Host, uint8_t HwEndpoint, uint8_t DeviceAddress,
                    uint8_t Endpoint, uint8_t Speed, uint8_t TransferType,
                    uint16_t MaximumPacket, uint8_t Interval, uint8_t Toggle,
                    const MUSB_HOST_ROUTE *Route)
{
  MUSB_STATUS Status;
  uint8_t TypeRegister;
  uint16_t Csr;

  Status = SelectEndpoint(Host, HwEndpoint);
  if (Status != MusbOk) {
    return Status;
  }
  Status = FlushRx(Host);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Read16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCSR), &Csr);
  if (Status != MusbOk) {
    return Status;
  }
  Csr &= (uint16_t)~(RXCSR_H_REQPKT | RXCSR_H_AUTOREQ |
                     RXCSR_AUTOCLEAR | RXCSR_DMAENAB |
                     RXCSR_H_RXSTALL | RXCSR_H_ERROR |
                     RXCSR_DATAERROR | RXCSR_RXPKTRDY);
  if (TransferType == MUSB_TRANSFER_INTERRUPT) {
    Csr |= RXCSR_DISNYET;
  } else {
    Csr &= (uint16_t)~RXCSR_DISNYET;
  }
  Status = Write16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXCSR), Csr);
  if (Status != MusbOk) {
    return Status;
  }

  TypeRegister = (uint8_t)((TransferType << 4) |
                           (Endpoint & 0x0FU) |
                           ((Speed == MUSB_SPEED_HIGH) ? 0x40U :
                            (Speed == MUSB_SPEED_FULL) ? 0x80U : 0xC0U));
  Status = Write8(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXTYPE),
                  TypeRegister);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Write16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXMAXP),
                   MaximumPacket);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Write8(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_RXINTERVAL),
                  Interval);
  if (Status != MusbOk) {
    return Status;
  }
  Status = SetTargetAddress(Host, HwEndpoint, DeviceAddress,
                            Speed, TypeRegister, 1, Route);
  if (Status != MusbOk) {
    return Status;
  }
  return SetToggle(Host, HwEndpoint, Toggle, 1);
}

static MUSB_STATUS
PrepareRxEndpoint(MUSB_HOST *Host, uint8_t DeviceAddress, uint8_t Endpoint,
                  uint8_t Speed, uint8_t TransferType, uint16_t MaximumPacket,
                  uint8_t Interval, uint8_t Toggle,
                  const MUSB_HOST_ROUTE *Route)
{
  return PrepareRxEndpointOn(Host, MUSB_HOST_PIO_ENDPOINT, DeviceAddress,
                             Endpoint, Speed, TransferType, MaximumPacket,
                             Interval, Toggle, Route);
}

static MUSB_STATUS
ControlTransferLocked(MUSB_HOST *Host, uint8_t DeviceAddress,
                      uint8_t DeviceSpeed, uint8_t MaximumPacketLength,
                      const uint8_t SetupPacket[8], uint8_t *Data,
                      uint32_t DataCapacity, uint32_t TimeoutMilliseconds,
                      const MUSB_HOST_ROUTE *Route, uint32_t *BytesTransferred)
{
  MUSB_STATUS Status;
  MUSB_DEADLINE Deadline;
  uint16_t RequestLength;
  uint16_t Count;
  uint16_t TypeValue;
  uint32_t Actual;
  uint32_t Remaining;
  uint32_t Packet;
  uint8_t DirectionIn;
  uint8_t StatusDirectionIn;
  uint8_t DevCtl;

  *BytesTransferred = 0U;
  Status = CheckCancelled(Host);
  if (Status != MusbOk) return Status;
  Actual = 0U;
  RequestLength = (uint16_t)SetupPacket[6] |
                  (uint16_t)((uint16_t)SetupPacket[7] << 8);
  DirectionIn = (uint8_t)((SetupPacket[0] & 0x80U) != 0U);
  StatusDirectionIn = (uint8_t)((RequestLength == 0U) || !DirectionIn);
  if ((RequestLength > DataCapacity) ||
      ((RequestLength != 0U) && (Data == NULL))) {
    return MusbInvalid;
  }
  if ((MaximumPacketLength == 0U) ||
      (MaximumPacketLength > MUSB_HOST_EP0_FIFO_BYTES) ||
      ((DeviceSpeed == MUSB_SPEED_LOW) && (MaximumPacketLength != 8U)) ||
      ((DeviceSpeed == MUSB_SPEED_HIGH) && (MaximumPacketLength != 64U)) ||
      ((DeviceSpeed == MUSB_SPEED_FULL) &&
       (MaximumPacketLength != 8U) && (MaximumPacketLength != 16U) &&
       (MaximumPacketLength != 32U) && (MaximumPacketLength != 64U))) {
    return MusbInvalid;
  }
  if ((DeviceSpeed != MUSB_SPEED_LOW) &&
      (DeviceSpeed != MUSB_SPEED_FULL) &&
      (DeviceSpeed != MUSB_SPEED_HIGH)) {
    return MusbInvalid;
  }

  Status = MakeDeadline(Host, TimeoutMilliseconds, &Deadline);
  if (Status != MusbOk) {
    return Status;
  }
  Status = CheckConnected(Host);
  if (Status != MusbOk) {
    return Status;
  }
  Status = SelectEndpoint(Host, 0U);
  if (Status != MusbOk) {
    return Status;
  }
  Status = FlushEp0(Host);
  if (Status != MusbOk) {
    return Status;
  }

  TypeValue = (DeviceSpeed == MUSB_SPEED_HIGH) ? 0x40U :
              (DeviceSpeed == MUSB_SPEED_FULL) ? 0x80U : 0xC0U;
  Status = Write8(Host, EpReg(0U, REG_TYPE0), (uint8_t)TypeValue);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Write8(Host, EpReg(0U, REG_NAKLIMIT0), 0U);
  if (Status != MusbOk) {
    return Status;
  }
  Status = SetTargetAddress(Host, 0U, DeviceAddress, DeviceSpeed,
                            (uint8_t)TypeValue, 0, Route);
  if (Status != MusbOk) {
    return Status;
  }

  Status = WriteFifo(Host, 0U, SetupPacket, 8U);
  if (Status != MusbOk) {
    goto Error;
  }
  Status = CheckCancelled(Host);
  if (Status != MusbOk) goto Error;
  Status = Write16(Host, EpReg(0U, REG_TXCSR),
                   (uint16_t)(CSR0_H_DIS_PING | CSR0_H_SETUPPKT |
                              CSR0_TXPKTRDY));
  if (Status != MusbOk) {
    goto Error;
  }
  Status = WaitEp0Tx(Host, &Deadline,
                     (uint16_t)(CSR0_H_DIS_PING | CSR0_H_SETUPPKT |
                                CSR0_TXPKTRDY));
  if (Status != MusbOk) {
    goto Error;
  }

  Actual = 0U;
  if (RequestLength != 0U) {
    if (DirectionIn) {
      while (Actual < RequestLength) {
        Status = CheckCancelled(Host);
        if (Status != MusbOk) goto Error;
        Status = Write16(Host, EpReg(0U, REG_TXCSR), CSR0_H_REQPKT);
        if (Status != MusbOk) {
          goto Error;
        }
        Status = WaitEp0Rx(Host, &Deadline, CSR0_H_REQPKT, &Count, 0);
        if (Status != MusbOk) {
          goto Error;
        }
        Remaining = RequestLength - Actual;
        Packet = Count;
        if ((Packet > Remaining) ||
            (Packet > MaximumPacketLength) ||
            (Packet > MUSB_HOST_EP0_FIFO_BYTES)) {
          Status = FlushEp0(Host);
          if (Status != MusbOk) {
            goto Error;
          }
          Status = (Packet > Remaining) ? MusbBufferOverflow :
                                          MusbProtocolError;
          goto Error;
        }
        Status = ReadFifo(Host, 0U, Data + Actual, Packet);
        if (Status != MusbOk) {
          goto Error;
        }
        Actual += Packet;
        if (Count < MaximumPacketLength) {
          break;
        }
      }
    } else {
      Remaining = RequestLength;
      while (Remaining != 0U) {
        Status = CheckCancelled(Host);
        if (Status != MusbOk) goto Error;
        Packet = Remaining > MaximumPacketLength ?
                 MaximumPacketLength : Remaining;
        Status = WriteFifo(Host, 0U, Data + Actual, Packet);
        if (Status != MusbOk) {
          goto Error;
        }
        Status = CheckCancelled(Host);
        if (Status != MusbOk) goto Error;
        Status = Write16(Host, EpReg(0U, REG_TXCSR), CSR0_TXPKTRDY);
        if (Status != MusbOk) {
          goto Error;
        }
        Status = WaitEp0Tx(Host, &Deadline, CSR0_TXPKTRDY);
        if (Status != MusbOk) {
          goto Error;
        }
        Actual += Packet;
        Remaining -= Packet;
      }
    }
  }

  if (StatusDirectionIn) {
    Status = CheckCancelled(Host);
    if (Status != MusbOk) goto Error;
    Status = Write16(Host, EpReg(0U, REG_TXCSR),
                     (uint16_t)(CSR0_H_STATUSPKT | CSR0_H_REQPKT));
    if (Status != MusbOk) {
      goto Error;
    }
    Count = 0U;
    Status = WaitEp0Rx(Host, &Deadline,
                       (uint16_t)(CSR0_H_STATUSPKT | CSR0_H_REQPKT),
                       &Count, 1);
    if (Status != MusbOk) {
      goto Error;
    }
    if (Count != 0U) {
      Status = FlushEp0(Host);
      if (Status != MusbOk) {
        goto Error;
      }
      Status = MusbProtocolError;
      goto Error;
    }
  } else {
    Status = CheckCancelled(Host);
    if (Status != MusbOk) goto Error;
    Status = Write16(Host, EpReg(0U, REG_TXCSR),
                     (uint16_t)(CSR0_H_STATUSPKT | CSR0_TXPKTRDY));
    if (Status != MusbOk) {
      goto Error;
    }
    Status = WaitEp0Tx(Host, &Deadline,
                       (uint16_t)(CSR0_H_STATUSPKT | CSR0_TXPKTRDY));
    if (Status != MusbOk) {
      goto Error;
    }
  }
  // TXPKTRDY may clear while the completed STATUSPKT selector remains set.
  Status = Write16(Host, EpReg(0U, REG_TXCSR), 0U);
  if (Status != MusbOk) {
    goto Error;
  }

  Status = CheckCancelled(Host);
  if (Status != MusbOk) {
    goto Error;
  }
  Status = ReadBusState(Host, &DevCtl);
  if (Status != MusbOk) {
    goto Error;
  }
  *BytesTransferred = Actual;
  return MusbOk;

Error:
  *BytesTransferred = Actual;
  (void)ClearEp0AfterError(Host);
  return Status;
}

static MUSB_STATUS
DataTransferLocked(MUSB_HOST *Host, uint8_t TransferType,
                   uint8_t DeviceAddress, uint8_t EndpointAddress,
                   uint8_t DeviceSpeed, uint16_t MaximumPacketLength,
                   uint8_t Interval, uint8_t *Data, uint32_t DataLength,
                   uint8_t *DataToggle, uint32_t TimeoutMilliseconds,
                   const MUSB_HOST_ROUTE *Route, uint32_t *BytesTransferred)
{
  MUSB_STATUS Status;
  MUSB_DEADLINE Deadline;
  uint32_t Actual;
  uint32_t Remaining;
  uint32_t Packet;
  uint16_t PacketLength;
  uint8_t Endpoint;
  uint8_t Receive;
  uint8_t Toggle;
  int SinglePoll;
  int NakYield;

  *BytesTransferred = 0U;
  Status = CheckCancelled(Host);
  if (Status != MusbOk) return Status;
  Endpoint = (uint8_t)(EndpointAddress & 0x0FU);
  Receive = (uint8_t)((EndpointAddress & 0x80U) != 0U);
  SinglePoll = (TransferType == MUSB_TRANSFER_INTERRUPT_POLL);
  if (SinglePoll) {
    if (!Receive) {
      return MusbInvalid;
    }
    TransferType = MUSB_TRANSFER_INTERRUPT;
  }
  NakYield = (TransferType == MUSB_TRANSFER_BULK_NAK_YIELD);
  if (NakYield) {
    if (!Receive || (Interval < 2U) || (Interval > 16U)) {
      return MusbInvalid;
    }
    TransferType = MUSB_TRANSFER_BULK;
  }
  if (((TransferType != MUSB_TRANSFER_BULK) &&
       (TransferType != MUSB_TRANSFER_INTERRUPT)) ||
      (DeviceAddress > 127U) || (Endpoint == 0U) ||
      ((EndpointAddress & 0x70U) != 0U) ||
      ((DataLength != 0U) && (Data == NULL)) ||
      (DataToggle == NULL) || (*DataToggle > 1U) ||
      (MaximumPacketLength == 0U) ||
      (MaximumPacketLength > MUSB_HOST_DATA_FIFO_BYTES) ||
      ((DeviceSpeed != MUSB_SPEED_LOW) &&
       (DeviceSpeed != MUSB_SPEED_FULL) &&
       (DeviceSpeed != MUSB_SPEED_HIGH))) {
    return MusbInvalid;
  }
  if ((TransferType == MUSB_TRANSFER_BULK) &&
      (DeviceSpeed == MUSB_SPEED_LOW)) {
    return MusbUnsupported;
  }
  if ((TransferType == MUSB_TRANSFER_INTERRUPT) &&
      ((DataLength == 0U) || (Interval == 0U))) {
    return MusbInvalid;
  }
  if ((DeviceSpeed == MUSB_SPEED_LOW) &&
      (MaximumPacketLength > 8U)) {
    return MusbInvalid;
  }
  if ((DeviceSpeed == MUSB_SPEED_FULL) &&
      (MaximumPacketLength > 64U)) {
    return MusbInvalid;
  }

  Status = MakeDeadline(Host, TimeoutMilliseconds, &Deadline);
  if (Status != MusbOk) {
    return Status;
  }
  Status = CheckConnected(Host);
  if (Status != MusbOk) {
    return Status;
  }
  Toggle = *DataToggle;
  Actual = 0U;

  if (!Receive) {
    Status = PrepareTxEndpoint(Host, DeviceAddress, Endpoint, DeviceSpeed,
                               TransferType, MaximumPacketLength, Interval,
                               Toggle, Route);
    if (Status != MusbOk) {
      goto Error;
    }
    do {
      Status = CheckCancelled(Host);
      if (Status != MusbOk) goto Error;
      Remaining = DataLength - Actual;
      Packet = Remaining > MaximumPacketLength ?
               MaximumPacketLength : Remaining;
      Status = WriteFifo(Host, MUSB_HOST_PIO_ENDPOINT,
                         (Packet == 0U) ? NULL : Data + Actual, Packet);
      if (Status != MusbOk) {
        goto Error;
      }
      Status = CheckCancelled(Host);
      if (Status != MusbOk) goto Error;
      Status = Read16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXCSR),
                      &PacketLength);
      if (Status != MusbOk) {
        goto Error;
      }
      Status = Write16(Host, EpReg(MUSB_HOST_PIO_ENDPOINT, REG_TXCSR),
                       (uint16_t)(PacketLength | TXCSR_H_WZC_BITS |
                                  TXCSR_TXPKTRDY));
      if (Status != MusbOk) {
        goto Error;
      }
      Status = WaitTx(Host, &Deadline);
      if (Status != MusbOk) {
        goto Error;
      }
      Actual += Packet;
      Toggle ^= 1U;
      *DataToggle = Toggle;
      Status = CheckCancelled(Host);
      if (Status != MusbOk) {
        goto Error;
      }
    } while (Actual < DataLength);
  } else {
    Status = PrepareRxEndpoint(Host, DeviceAddress, Endpoint, DeviceSpeed,
                               TransferType, MaximumPacketLength, Interval,
                               Toggle, Route);
    if (Status != MusbOk) {
      goto Error;
    }
    if (TransferType == MUSB_TRANSFER_BULK) {
      // A zero-length bulk IN still receives and acknowledges one packet.
      do {
        Status = CheckCancelled(Host);
        if (Status != MusbOk) goto Error;
        Status = RequestRxPacket(Host);
        if (Status != MusbOk) {
          goto Error;
        }
        // The NAK limit ends the IN transaction in hardware, so a yield
        // there leaves no packet in flight to be flushed.
        Status = WaitRxPacket(Host, &Deadline, &PacketLength, DataToggle, NakYield, 0U);
        Toggle = *DataToggle;
        if (Status != MusbOk) {
          goto Error;
        }
        Remaining = DataLength - Actual;
        Packet = PacketLength;
        if ((Packet > Remaining) || (Packet > MaximumPacketLength)) {
          Status = FlushRx(Host);
          if (Status != MusbOk) {
            goto Error;
          }
          Status = (Packet > Remaining) ? MusbBufferOverflow :
                                          MusbProtocolError;
          goto Error;
        }
        Status = ReadFifo(Host, MUSB_HOST_PIO_ENDPOINT,
                          (Packet == 0U) ? NULL : Data + Actual, Packet);
        if (Status != MusbOk) {
          goto Error;
        }
        Actual += Packet;
        Status = CheckCancelled(Host);
        if (Status != MusbOk) {
          goto Error;
        }
        if (Packet < MaximumPacketLength) {
          Status = FinishRxPacket(Host, 0);
          if (Status != MusbOk) {
            goto Error;
          }
          break;
        }
        // The next loop iteration requests the packet; do not request it twice.
        Status = FinishRxPacket(Host, 0);
        if (Status != MusbOk) {
          goto Error;
        }
      } while (Actual < DataLength);
    } else if (TransferType == MUSB_TRANSFER_INTERRUPT) {
      do {
        Status = CheckCancelled(Host);
        if (Status != MusbOk) goto Error;
        Status = RequestRxPacket(Host);
        if (Status != MusbOk) {
          goto Error;
        }
        // A high-speed transaction ends within its microframe; a full- or
        // low-speed one, direct or split through a TT, within its frame.
        Status = WaitRxPacket(Host, &Deadline, &PacketLength, DataToggle,
                              SinglePoll, SinglePoll ?
                              ((DeviceSpeed == MUSB_SPEED_HIGH) ? 250U : 1250U) :
                              0U);
        Toggle = *DataToggle;
        if (Status != MusbOk) {
          goto Error;
        }
        Remaining = DataLength - Actual;
        Packet = PacketLength;
        if ((Packet > Remaining) || (Packet > MaximumPacketLength)) {
          Status = MusbBufferOverflow;
          goto Error;
        }
        Status = ReadFifo(Host, MUSB_HOST_PIO_ENDPOINT,
                          (Packet == 0U) ? NULL : Data + Actual, Packet);
        if (Status != MusbOk) {
          goto Error;
        }
        Actual += Packet;
        Status = CheckCancelled(Host);
        if (Status != MusbOk) {
          goto Error;
        }
        Status = FinishRxPacket(Host, 0);
        if (Status != MusbOk) {
          goto Error;
        }
        // A short packet ends an interrupt URB; SinglePoll retains its
        // one-packet contract even when that packet fills the request.
        if ((Packet < MaximumPacketLength) || SinglePoll) {
          break;
        }
      } while (Actual < DataLength);
    }
  }

  *BytesTransferred = Actual;
  return MusbOk;

Error:
  *BytesTransferred = Actual;
  (void)ClearDataEndpointAfterError(Host, Receive);
  return Status;
}

MUSB_STATUS
MusbHostInitialize(
  MUSB_HOST *Host,
  const MUSB_HOST_IO *Io,
  const MUSB_HOST_CONFIG *Config
  )
{
  MUSB_STATUS Status;
  uint8_t DevCtl;

  if ((Host == NULL) || (Io == NULL) || (Config == NULL) ||
      (Io->Read8 == NULL) || (Io->Read16 == NULL) ||
      (Io->Read32 == NULL) || (Io->Write8 == NULL) ||
      (Io->Write16 == NULL) || (Io->Write32 == NULL) ||
      (Io->NowUs == NULL) || (Io->DelayUs == NULL) ||
      (Io->TryLock == NULL) || (Io->Unlock == NULL)) {
    return MusbInvalid;
  }
  if ((Config->Revision != MUSB_HOST_CORE_REVISION) ||
      ((Config->Flags != MUSB_READY_REQUIRED) &&
       (Config->Flags != MUSB_READY_ID_LOW_REQUIRED) &&
       (Config->Flags != MUSB_READY_HOST_FIRST_REQUIRED)) ||
      (Config->ControllerLength < MUSB_HOST_CONTROLLER_MIN_BYTES) ||
      (Config->PhyLength < MUSB_HOST_PHY_MIN_BYTES) ||
      (Config->InterruptVector != MUSB_HOST_GSIV) ||
      (Config->EndpointCount != MUSB_HOST_MAX_ENDPOINTS) ||
      (Config->PortCount != MUSB_HOST_PORT_COUNT) ||
      (Config->FifoProfile != MUSB_HOST_FIFO_PROFILE) ||
      ((Config->InterruptMask & MUSB_HOST_CONNECT_DISCONNECT_MASK) !=
       MUSB_HOST_CONNECT_DISCONNECT_MASK) ||
      (Io->ControllerLength < Config->ControllerLength)) {
    return MusbNotReady;
  }

  Host->Io = *Io;
  Host->Config = *Config;
  Host->PortStatus = MUSB_PORT_POWER;
  Host->PortChangeStatus = 0U;
  Host->PortPowerLost = 0U;
  Host->State = MUSB_HOST_STATE_HALTED;
  Host->Initialized = 0U;
  for (unsigned Index = 0U; Index < sizeof(Host->Iso) / sizeof(Host->Iso[0]); ++Index) {
    Host->Iso[Index] = (MUSB_HOST_ISO_SLOT){0};
  }

  Status = Read8(Host, REG_DEVCTL, &DevCtl);
  if (Status != MusbOk) {
    return Status;
  }
  /* Require host/session, VBUS-valid and A-device. LSDEV/FSDEV bits are
   * intentionally outside this mask and remain part of the live speed state. */
  if ((DevCtl & DEVCTL_HOST_READY_MASK) != DEVCTL_HOST_READY) {
    return MusbNotReady;
  }
  Host->Initialized = 1U;
  return MusbOk;
}


MUSB_STATUS
MusbHostAdoptPortState(MUSB_HOST *Host, uint16_t PortStatus, uint16_t ChangeStatus)
{
  MUSB_STATUS Status;
  uint8_t DevCtl;
  const uint16_t Allowed = MUSB_PORT_CONNECTION | MUSB_PORT_ENABLE |
    MUSB_PORT_POWER | MUSB_PORT_LOW_SPEED | MUSB_PORT_HIGH_SPEED;

  if ((PortStatus & (uint16_t)~Allowed) != 0U ||
      (PortStatus & MUSB_PORT_POWER) == 0U ||
      ChangeStatus > 0x1fU ||
      ((PortStatus & (MUSB_PORT_LOW_SPEED | MUSB_PORT_HIGH_SPEED)) ==
       (MUSB_PORT_LOW_SPEED | MUSB_PORT_HIGH_SPEED)) ||
      (((PortStatus & MUSB_PORT_CONNECTION) == 0U) &&
       PortStatus != MUSB_PORT_POWER)) return MusbInvalid;
  Status = TakeLock(Host);
  if (Status != MusbOk) return Status;
  if (Host->State != MUSB_HOST_STATE_HALTED) { DropLock(Host);return MusbBusy; }
  Status = ReadBusState(Host,&DevCtl);
  if (Status == MusbOk) {
    Host->PortStatus=PortStatus;
    Host->PortPowerLost=0U;
    /* A new operating system first sees this connection now. The snapshot
     * comes from the previous owner's polled port, never a guessed presence. */
    Host->PortChangeStatus=ChangeStatus;
    if ((PortStatus & MUSB_PORT_CONNECTION) != 0U)
      Host->PortChangeStatus |= MUSB_PORT_CHANGE_CONNECTION;
    /* Apply disconnect/connect events since the snapshot was published. */
    Status=PollPortEvents(Host,NULL);
  }
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostSetState(
  MUSB_HOST *Host,
  uint8_t State
  )
{
  MUSB_STATUS Status;
  uint8_t DevCtl;

  if ((State != MUSB_HOST_STATE_HALTED) &&
      (State != MUSB_HOST_STATE_OPERATIONAL)) {
    return MusbInvalid;
  }
  Status = TakeLock(Host);
  if (Status != MusbOk) {
    return Status;
  }

  if (State == MUSB_HOST_STATE_OPERATIONAL) {
    Status = ReadBusState(Host, &DevCtl);
    if (Status == MusbOk) {
      Host->State = State;
    }
  } else {
    Host->State = State;
    Status = MusbOk;
  }
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostMarkVbusLost(MUSB_HOST *Host)
{
  MUSB_STATUS Status = TakeLock(Host);
  if (Status != MusbOk) {
    return Status;
  }
  if (Host->State == MUSB_HOST_STATE_HALTED) {
    SetPortUnpowered(Host);
  } else {
    Status = MusbBusy;
  }
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostGetPortStatus(
  MUSB_HOST *Host,
  uint8_t PortNumber,
  uint16_t *PortStatus,
  uint16_t *PortChangeStatus
  )
{
  MUSB_STATUS Status;

  if ((PortNumber != 0U) || (PortStatus == NULL) ||
      (PortChangeStatus == NULL)) {
    return MusbInvalid;
  }
  Status = TakeLock(Host);
  if (Status != MusbOk) {
    return Status;
  }

  Status = PollPortEvents(Host, NULL);
  if (Status == MusbOk) {
    *PortStatus = Host->PortStatus;
    *PortChangeStatus = Host->PortChangeStatus;
  }
  DropLock(Host);
  return Status;
}

static MUSB_STATUS
SuspendPort(MUSB_HOST *Host)
{
  MUSB_STATUS Status;
  uint8_t Power;

  Status = RequirePort(Host, MUSB_PORT_ENABLE);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Read8(Host, REG_POWER, &Power);
  if (Status != MusbOk) {
    return Status;
  }
  if ((Power & (POWER_RESET | POWER_RESUME | POWER_SOFTCONN)) != 0U) {
    return MusbBusy;
  }
  if ((Host->PortStatus & MUSB_PORT_SUSPEND) != 0U &&
      (Power & POWER_SUSPENDM) != 0U) {
    return MusbOk;
  }

  /* Block transfers until a timed resume completes, including after a
   * failed write whose effect on the bus is unknown. */
  Host->PortStatus |= MUSB_PORT_SUSPEND;
  Status = Write8(Host, REG_POWER, (uint8_t)(Power | POWER_SUSPENDM));
  if (Status != MusbOk) {
    return Status;
  }
  Pause(Host, SUSPEND_SETTLE_US);
  Status = RequirePort(Host, MUSB_PORT_ENABLE);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Read8(Host, REG_POWER, &Power);
  if (Status != MusbOk) {
    return Status;
  }
  return (Power & (POWER_RESET | POWER_RESUME | POWER_SUSPENDM | POWER_SOFTCONN)) ==
           POWER_SUSPENDM ? MusbOk : MusbIoError;
}

static MUSB_STATUS
ResumePort(MUSB_HOST *Host, int HardwareOnly)
{
  MUSB_STATUS Status;
  MUSB_STATUS SignalStatus;
  uint8_t Power;
  const uint16_t Suspended = MUSB_PORT_ENABLE | MUSB_PORT_SUSPEND;

  Status = RequirePort(Host, MUSB_PORT_ENABLE);
  if ((Status != MusbOk) || ((Host->PortStatus & MUSB_PORT_SUSPEND) == 0U)) {
    return Status;
  }
  Status = Read8(Host, REG_POWER, &Power);
  if (Status != MusbOk) {
    return Status;
  }
  if ((Power & (POWER_RESET | POWER_SOFTCONN)) != 0U) {
    return MusbBusy;
  }
  /* MUSB sets POWER.RESUME itself on device wake in host mode. A pending
   * status bit alone can outlive the attachment or an earlier suspend. */
  if (HardwareOnly && (Power & POWER_RESUME) == 0U) {
    return MusbOk;
  }
  SignalStatus = MusbOk;
  if ((Power & (POWER_RESUME | POWER_SUSPENDM)) != POWER_RESUME) {
    SignalStatus = Write8(Host, REG_POWER,
                          (uint8_t)((Power & ~POWER_SUSPENDM) | POWER_RESUME));
    if (SignalStatus == MusbOk) {
      SignalStatus = Read8(Host, REG_POWER, &Power);
      if ((SignalStatus == MusbOk) &&
          ((Power & (POWER_RESUME | POWER_SUSPENDM)) != POWER_RESUME)) {
        SignalStatus = MusbIoError;
      }
    }
  }

  /* USB 2.0 host resume drives the bus for at least 20 ms. A failed MMIO
   * response alone cannot tell whether the first write reached the device. */
  Pause(Host, RESUME_SIGNAL_US);
  Status = RequirePort(Host, 0U);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Read8(Host, REG_POWER, &Power);
  if (Status != MusbOk) {
    return Status;
  }
  if ((Power & (POWER_RESET | POWER_SOFTCONN)) != 0U) {
    return MusbBusy;
  }
  if ((Power & POWER_RESUME) != 0U) {
    Status = Write8(Host, REG_POWER, (uint8_t)(Power & ~POWER_RESUME));
    if (Status != MusbOk) {
      return Status;
    }
    Status = Read8(Host, REG_POWER, &Power);
    if (Status != MusbOk) {
      return Status;
    }
  }
  if ((Power & (POWER_RESUME | POWER_SUSPENDM)) != 0U) {
    return MusbIoError;
  }
  if (SignalStatus != MusbOk) {
    return SignalStatus;
  }
  Pause(Host, RESUME_RECOVERY_US);
  Status = RequirePort(Host, Suspended);
  if (Status != MusbOk) {
    return Status;
  }
  Host->PortStatus &= (uint16_t)~MUSB_PORT_SUSPEND;
  Host->PortChangeStatus |= MUSB_PORT_CHANGE_SUSPEND;
  return MusbOk;
}

MUSB_STATUS
MusbHostServiceRemoteWake(MUSB_HOST *Host)
{
  MUSB_STATUS Status = TakeLock(Host);

  if (Status != MusbOk) {
    return Status;
  }
  if ((Host->Config.InterruptMask & MUSB_HOST_RESUME_MASK) == 0U) {
    Status = MusbUnsupported;
  } else if (Host->State != MUSB_HOST_STATE_OPERATIONAL) {
    Status = MusbNotReady;
  } else if ((Host->PortStatus & MUSB_PORT_SUSPEND) != 0U) {
    Status = ResumePort(Host, 1);
  }
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostSetPortFeature(
  MUSB_HOST *Host,
  uint8_t PortNumber,
  uint8_t Feature
  )
{
  MUSB_STATUS Status;
  uint8_t DevCtl;
  uint8_t Power;
  uint8_t PowerAfter;

  if (PortNumber != 0U) {
    return MusbInvalid;
  }
  Status = TakeLock(Host);
  if (Status != MusbOk) {
    return Status;
  }

  if (Feature == MUSB_PORT_FEATURE_POWER) {
    /* The platform drives VBUS. Acknowledge power only if it is present. */
    Status = PollPortEvents(Host, NULL);
    if ((Status == MusbOk) && ((Host->PortStatus & MUSB_PORT_POWER) == 0U)) {
      Status = MusbNotReady;
    }
    goto Done;
  }
  if ((Feature != MUSB_PORT_FEATURE_RESET) &&
      (Feature != MUSB_PORT_FEATURE_SUSPEND)) {
    Status = MusbUnsupported;
    goto Done;
  }
  if (Host->State != MUSB_HOST_STATE_OPERATIONAL) {
    Status = MusbNotReady;
    goto Done;
  }
  if (Feature == MUSB_PORT_FEATURE_SUSPEND) {
    Status = SuspendPort(Host);
    goto Done;
  }
  Status = RequirePort(Host, MUSB_PORT_CONNECTION);
  if (Status != MusbOk) {
    goto Done;
  }
  if ((Host->PortStatus & (MUSB_PORT_ENABLE | MUSB_PORT_SUSPEND)) ==
      (MUSB_PORT_ENABLE | MUSB_PORT_SUSPEND)) {
    Status = ResumePort(Host, 0);
    if (Status != MusbOk) {
      goto Done;
    }
  }
  Status = Read8(Host, REG_POWER, &Power);
  if (Status != MusbOk) {
    goto Done;
  }
  if ((Host->PortStatus & MUSB_PORT_ENABLE) != 0U) {
    Host->PortChangeStatus |= MUSB_PORT_CHANGE_ENABLE;
  }
  Host->PortStatus &= (uint16_t)~(MUSB_PORT_ENABLE |
                                  MUSB_PORT_LOW_SPEED |
                                  MUSB_PORT_HIGH_SPEED |
                                  MUSB_PORT_SUSPEND);
  InvalidateIsoPipes(Host);
  /* A replacement attachment can inherit stale suspend/resume bits. */
  Power &= (uint8_t)~(POWER_RESUME | POWER_SUSPENDM);
  Status = Write8(Host, REG_POWER, (uint8_t)(Power | POWER_RESET));
  if (Status != MusbOk) {
    goto Done;
  }
  Pause(Host, 50000U);

  Status = Read8(Host, REG_POWER, &PowerAfter);
  if (Status != MusbOk) {
    (void)Write8(Host, REG_POWER, (uint8_t)(Power & ~POWER_RESET));
    goto Done;
  }
  /* MMIO completion alone does not prove that the bus reset occurred. */
  if ((PowerAfter & POWER_RESET) == 0U) {
    Status = MusbIoError;
    goto Done;
  }
  Status = Write8(Host, REG_POWER,
                  (uint8_t)(PowerAfter & (uint8_t)~POWER_RESET));
  if (Status != MusbOk) {
    goto Done;
  }
  Status = Read8(Host, REG_POWER, &PowerAfter);
  if (Status != MusbOk) {
    goto Done;
  }

  if ((PowerAfter & POWER_RESET) != 0U) {
    Status = MusbIoError;
    goto Done;
  }

  Status = PollPortEvents(Host, &DevCtl);
  if (Status != MusbOk) {
    goto Done;
  }
  if ((DevCtl & 0x9DU) != 0x1DU) {
    Status = MusbNotReady;
    goto Done;
  }
  if ((Host->PortStatus & MUSB_PORT_CONNECTION) == 0U) {
    Status = MusbDisconnected;
    goto Done;
  }

  Host->PortStatus &= (uint16_t)~(MUSB_PORT_RESET |
                                  MUSB_PORT_ENABLE |
                                  MUSB_PORT_LOW_SPEED |
                                  MUSB_PORT_HIGH_SPEED);
  if ((PowerAfter & POWER_HSMODE) != 0U) {
    Host->PortStatus |= MUSB_PORT_HIGH_SPEED;
  } else if ((DevCtl & DEVCTL_LSDEV) != 0U) {
    Host->PortStatus |= MUSB_PORT_LOW_SPEED;
  }
  Host->PortPowerLost = 0U;
  Host->PortStatus |= MUSB_PORT_ENABLE;
  Host->PortChangeStatus |= MUSB_PORT_CHANGE_RESET |
                            MUSB_PORT_CHANGE_ENABLE;
  Status = MusbOk;

Done:
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostClearPortFeature(
  MUSB_HOST *Host,
  uint8_t PortNumber,
  uint8_t Feature
  )
{
  MUSB_STATUS Status;
  uint8_t Power;

  if (PortNumber != 0U) {
    return MusbInvalid;
  }
  Status = TakeLock(Host);
  if (Status != MusbOk) {
    return Status;
  }

  switch (Feature) {
    case MUSB_PORT_FEATURE_ENABLE:
      if ((Host->PortStatus & MUSB_PORT_ENABLE) != 0U) {
        Host->PortStatus &= (uint16_t)~MUSB_PORT_ENABLE;
        Host->PortChangeStatus |= MUSB_PORT_CHANGE_ENABLE;
      }
      Status = MusbOk;
      break;
    case MUSB_PORT_FEATURE_POWER:
      /* Clearing POWER would turn off externally managed VBUS. */
      Status = MusbUnsupported;
      break;
    case MUSB_PORT_FEATURE_SUSPEND:
      Status = (Host->State == MUSB_HOST_STATE_OPERATIONAL) ?
                 ResumePort(Host, 0) : MusbNotReady;
      break;
    case MUSB_PORT_FEATURE_RESET:
      /* SetPortFeature completes reset synchronously; UsbBus still clears it. */
      Status = Read8(Host, REG_POWER, &Power);
      if ((Status == MusbOk) && ((Power & POWER_RESET) != 0U)) {
        Status = MusbIoError;
      }
      break;
    case MUSB_PORT_FEATURE_CHANGE_CONNECTION:
      Host->PortChangeStatus &= (uint16_t)~MUSB_PORT_CHANGE_CONNECTION;
      Status = MusbOk;
      break;
    case MUSB_PORT_FEATURE_CHANGE_ENABLE:
      Host->PortChangeStatus &= (uint16_t)~MUSB_PORT_CHANGE_ENABLE;
      Status = MusbOk;
      break;
    case MUSB_PORT_FEATURE_CHANGE_SUSPEND:
      Host->PortChangeStatus &= (uint16_t)~MUSB_PORT_CHANGE_SUSPEND;
      Status = MusbOk;
      break;
    case MUSB_PORT_FEATURE_CHANGE_OVERCURRENT:
      Host->PortChangeStatus &= (uint16_t)~MUSB_PORT_CHANGE_OVERCURRENT;
      Status = MusbOk;
      break;
    case MUSB_PORT_FEATURE_CHANGE_RESET:
      Host->PortChangeStatus &= (uint16_t)~MUSB_PORT_CHANGE_RESET;
      Status = MusbOk;
      break;
    default:
      Status = MusbInvalid;
      break;
  }

  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostControlTransferRouted(
  MUSB_HOST *Host,
  uint8_t DeviceAddress,
  uint8_t DeviceSpeed,
  uint8_t MaximumPacketLength,
  const uint8_t SetupPacket[8],
  void *Data,
  uint32_t DataCapacity,
  uint32_t TimeoutMilliseconds,
  const MUSB_HOST_ROUTE *Route,
  uint32_t *BytesTransferred
  )
{
  MUSB_STATUS Status;
  uint8_t DevCtl;

  if ((BytesTransferred == NULL) || (SetupPacket == NULL) ||
      (DeviceAddress > 127U)) {
    return MusbInvalid;
  }
  *BytesTransferred = 0U;
  if ((Host == NULL) || !Host->Initialized) {
    return MusbNotReady;
  }

  Status = CheckCancelled(Host);
  if (Status != MusbOk) return Status;
  Status = TakeLock(Host);
  if (Status != MusbOk) {
    return Status;
  }
  Status = CheckCancelled(Host);
  if (Status != MusbOk) {
    DropLock(Host);
    return Status;
  }
  if (Host->State != MUSB_HOST_STATE_OPERATIONAL) {
    DropLock(Host);
    return MusbNotReady;
  }
  Status = ValidateRoute(Host, DeviceSpeed, Route);
  if (Status == MusbOk) {
    Status = CheckCancelled(Host);
  }
  if (Status == MusbOk) {
    Status = ReadBusState(Host, &DevCtl);
  }
  if (Status == MusbOk) {
    Status = ControlTransferLocked(Host, DeviceAddress, DeviceSpeed,
                                   MaximumPacketLength, SetupPacket,
                                   (uint8_t *)Data, DataCapacity,
                                   TimeoutMilliseconds, Route, BytesTransferred);
  }
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostDataTransferRouted(
  MUSB_HOST *Host,
  uint8_t TransferType,
  uint8_t DeviceAddress,
  uint8_t EndpointAddress,
  uint8_t DeviceSpeed,
  uint16_t MaximumPacketLength,
  uint8_t Interval,
  void *Data,
  uint32_t DataLength,
  uint8_t *DataToggle,
  uint32_t TimeoutMilliseconds,
  const MUSB_HOST_ROUTE *Route,
  uint32_t *BytesTransferred
  )
{
  MUSB_STATUS Status;
  uint8_t DevCtl;

  if (BytesTransferred == NULL) {
    return MusbInvalid;
  }
  *BytesTransferred = 0U;
  if ((Host == NULL) || !Host->Initialized) {
    return MusbNotReady;
  }

  Status = CheckCancelled(Host);
  if (Status != MusbOk) return Status;
  Status = TakeLock(Host);
  if (Status != MusbOk) {
    return Status;
  }
  Status = CheckCancelled(Host);
  if (Status != MusbOk) {
    DropLock(Host);
    return Status;
  }
  if (Host->State != MUSB_HOST_STATE_OPERATIONAL) {
    DropLock(Host);
    return MusbNotReady;
  }
  Status = ValidateRoute(Host, DeviceSpeed, Route);
  if (Status == MusbOk) {
    Status = CheckCancelled(Host);
  }
  if (Status == MusbOk) {
    Status = ReadBusState(Host, &DevCtl);
  }
  if (Status == MusbOk) {
    Status = DataTransferLocked(Host, TransferType, DeviceAddress,
                                EndpointAddress, DeviceSpeed,
                                MaximumPacketLength, Interval,
                                (uint8_t *)Data, DataLength, DataToggle,
                                TimeoutMilliseconds, Route, BytesTransferred);
  }
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostControlTransfer(
  MUSB_HOST *Host, uint8_t DeviceAddress, uint8_t DeviceSpeed,
  uint8_t MaximumPacketLength, const uint8_t SetupPacket[8], void *Data,
  uint32_t DataCapacity, uint32_t TimeoutMilliseconds,
  uint32_t *BytesTransferred)
{
  return MusbHostControlTransferRouted(
           Host, DeviceAddress, DeviceSpeed, MaximumPacketLength, SetupPacket,
           Data, DataCapacity, TimeoutMilliseconds, NULL, BytesTransferred);
}

MUSB_STATUS
MusbHostDataTransfer(
  MUSB_HOST *Host, uint8_t TransferType, uint8_t DeviceAddress,
  uint8_t EndpointAddress, uint8_t DeviceSpeed, uint16_t MaximumPacketLength,
  uint8_t Interval, void *Data, uint32_t DataLength, uint8_t *DataToggle,
  uint32_t TimeoutMilliseconds, uint32_t *BytesTransferred)
{
  return MusbHostDataTransferRouted(
           Host, TransferType, DeviceAddress, EndpointAddress, DeviceSpeed,
           MaximumPacketLength, Interval, Data, DataLength, DataToggle,
           TimeoutMilliseconds, NULL, BytesTransferred);
}

/*
 * IN pipes on hardware endpoints 2..8 (see MusbHostCore.h). Every function
 * selects the pipe's endpoint under the controller lock; the EP0 and EP1
 * paths select their own endpoint before they touch an indexed register.
 */
#define RXCSR_PIPE_FAULTS (RXCSR_H_RXSTALL | RXCSR_H_ERROR | RXCSR_INCOMPRX | \
                           RXCSR_DATAERROR)

static uint16_t
PipeFifoBytes(uint8_t HwEndpoint)
{
  return (HwEndpoint == MUSB_HOST_PIPE_SMALL_ENDPOINT) ?
         (uint16_t)MUSB_HOST_PIPE_SMALL_FIFO_BYTES :
         (uint16_t)MUSB_HOST_DATA_FIFO_BYTES;
}

static MUSB_STATUS
ValidateInPipe(const MUSB_HOST_IN_PIPE *Pipe)
{
  uint8_t Speed;
  uint16_t Packet;

  if ((Pipe == NULL) ||
      (Pipe->HwEndpoint < MUSB_HOST_PIPE_FIRST_ENDPOINT) ||
      (Pipe->HwEndpoint > MUSB_HOST_PIPE_LAST_ENDPOINT)) {
    return MusbInvalid;
  }
  Speed = Pipe->DeviceSpeed;
  Packet = Pipe->MaximumPacketLength;
  if (((Pipe->TransferType != MUSB_TRANSFER_INTERRUPT) &&
       (Pipe->TransferType != MUSB_TRANSFER_BULK)) ||
      (Pipe->DeviceAddress > 127U) ||
      ((Pipe->EndpointAddress & 0xF0U) != 0x80U) ||
      ((Pipe->EndpointAddress & 0x0FU) == 0U) ||
      ((Speed != MUSB_SPEED_LOW) && (Speed != MUSB_SPEED_FULL) &&
       (Speed != MUSB_SPEED_HIGH)) ||
      (Packet == 0U) || (Packet > PipeFifoBytes(Pipe->HwEndpoint)) ||
      ((Speed == MUSB_SPEED_LOW) &&
       ((Packet > 8U) || (Pipe->TransferType == MUSB_TRANSFER_BULK))) ||
      ((Speed == MUSB_SPEED_FULL) && (Packet > 64U)) ||
      ((Pipe->TransferType == MUSB_TRANSFER_INTERRUPT) &&
       ((Pipe->Interval == 0U) ||
        ((Speed == MUSB_SPEED_HIGH) && (Pipe->Interval > 16U))))) {
    return MusbInvalid;
  }
  return MusbOk;
}

/* Take the controller lock with the pipe's hardware endpoint selected. */
static MUSB_STATUS
TakePipe(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe, int Operational)
{
  MUSB_STATUS Status;

  Status = ValidateInPipe(Pipe);
  if (Status != MusbOk) {
    return Status;
  }
  Status = TakeLock(Host);
  if (Status != MusbOk) {
    return Status;
  }
  if (Operational && (Host->State != MUSB_HOST_STATE_OPERATIONAL)) {
    Status = MusbNotReady;
  } else {
    Status = SelectEndpoint(Host, Pipe->HwEndpoint);
  }
  if (Status != MusbOk) {
    DropLock(Host);
  }
  return Status;
}

/* No further IN token from the selected endpoint; RXPKTRDY is kept. */
static MUSB_STATUS
WithdrawRxRequest(MUSB_HOST *Host, uint8_t HwEndpoint, uint16_t *Csr)
{
  MUSB_STATUS Status;
  uint16_t Value;
  uint32_t Offset;

  Offset = EpReg(HwEndpoint, REG_RXCSR);
  Value = 0U;
  Status = Read16(Host, Offset, &Value);
  if ((Status == MusbOk) &&
      ((Value & (RXCSR_H_REQPKT | RXCSR_H_AUTOREQ)) != 0U)) {
    Value |= RXCSR_H_WZC_BITS;
    Value &= (uint16_t)~(RXCSR_H_REQPKT | RXCSR_H_AUTOREQ);
    Status = Write16(Host, Offset, Value);
    if (Status == MusbOk) {
      Status = Read16(Host, Offset, &Value);
    }
  }
  if ((Status == MusbOk) && (Csr != NULL)) {
    *Csr = Value;
  }
  return Status;
}

/* Empty FIFO, no request and no error bits; type, interval, address and
 * toggle stay programmed, so the pipe can be armed again. */
static MUSB_STATUS
RecoverRxPipe(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe)
{
  MUSB_STATUS Status;

  Status = WithdrawRxRequest(Host, Pipe->HwEndpoint, NULL);
  if (Status == MusbOk) {
    Status = FlushRx(Host);
  }
  if (Status == MusbOk) {
    Status = Write16(Host, EpReg(Pipe->HwEndpoint, REG_RXCSR),
                     (Pipe->TransferType == MUSB_TRANSFER_INTERRUPT) ?
                     RXCSR_DISNYET : 0U);
  }
  return Status;
}

MUSB_STATUS
MusbHostInPipeOpen(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe, uint8_t DataToggle)
{
  MUSB_STATUS Status;
  uint8_t DevCtl;

  if (DataToggle > 1U) {
    return MusbInvalid;
  }
  Status = TakePipe(Host, Pipe, 1);
  if (Status != MusbOk) {
    return Status;
  }
  Status = ValidateRoute(Host, Pipe->DeviceSpeed, &Pipe->Route);
  if (Status == MusbOk) {
    Status = ReadBusState(Host, &DevCtl);
  }
  if (Status == MusbOk) {
    Status = CheckConnected(Host);
  }
  if (Status == MusbOk) {
    // A request left by an earlier owner would keep FlushRx from emptying it.
    Status = SelectEndpoint(Host, Pipe->HwEndpoint);
  }
  if (Status == MusbOk) {
    Status = WithdrawRxRequest(Host, Pipe->HwEndpoint, NULL);
  }
  if (Status == MusbOk) {
    // Linux encodes RXINTERVAL as frames at full/low speed and as 2^(n-1)
    // microframes at high speed, the descriptor's own bInterval in both
    // cases. Zero turns the NAK limit off for bulk.
    Status = PrepareRxEndpointOn(
               Host, Pipe->HwEndpoint, Pipe->DeviceAddress,
               (uint8_t)(Pipe->EndpointAddress & 0x0FU), Pipe->DeviceSpeed,
               Pipe->TransferType, Pipe->MaximumPacketLength,
               (Pipe->TransferType == MUSB_TRANSFER_INTERRUPT) ? Pipe->Interval : 0U,
               DataToggle, &Pipe->Route);
  }
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostInPipeState(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe, uint8_t *State)
{
  MUSB_STATUS Status;
  uint16_t Csr;

  if (State == NULL) {
    return MusbInvalid;
  }
  *State = MUSB_PIPE_IDLE;
  Status = TakePipe(Host, Pipe, 0);
  if (Status != MusbOk) {
    return Status;
  }
  Status = Read16(Host, EpReg(Pipe->HwEndpoint, REG_RXCSR), &Csr);
  if (Status == MusbOk) {
    if ((Csr & RXCSR_PIPE_FAULTS) != 0U) {
      *State = MUSB_PIPE_FAULT;
    } else if ((Csr & RXCSR_RXPKTRDY) != 0U) {
      *State = MUSB_PIPE_READY;
    } else if ((Csr & RXCSR_H_REQPKT) != 0U) {
      *State = MUSB_PIPE_ARMED;
    }
  }
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostInPipeArm(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe)
{
  MUSB_STATUS Status;
  uint16_t Csr;

  Status = TakePipe(Host, Pipe, 1);
  if (Status != MusbOk) {
    return Status;
  }
  Status = CheckConnected(Host);
  if (Status == MusbOk) {
    Status = Read16(Host, EpReg(Pipe->HwEndpoint, REG_RXCSR), &Csr);
  }
  if ((Status == MusbOk) &&
      ((Csr & (RXCSR_RXPKTRDY | RXCSR_H_REQPKT | RXCSR_PIPE_FAULTS)) == 0U)) {
    Status = RequestRxPacket(Host);
  }
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostInPipeReceive(
  MUSB_HOST *Host,
  const MUSB_HOST_IN_PIPE *Pipe,
  void *Data,
  uint32_t Capacity,
  uint32_t MaximumPackets,
  uint32_t *BytesReceived,
  uint8_t *DataToggle,
  uint8_t *Ended
  )
{
  MUSB_STATUS Status;
  uint32_t Actual;
  uint32_t Packets;
  uint32_t Polls;
  uint32_t Offset;
  uint16_t Csr;
  uint16_t Length;
  int More;

  if ((BytesReceived == NULL) || (DataToggle == NULL) || (Ended == NULL) ||
      ((Capacity != 0U) && (Data == NULL)) || (MaximumPackets == 0U)) {
    return MusbInvalid;
  }
  *BytesReceived = 0U;
  *Ended = 0U;
  Status = TakePipe(Host, Pipe, 1);
  if (Status != MusbOk) {
    return Status;
  }
  Status = CheckConnected(Host);
  Offset = EpReg(Pipe->HwEndpoint, REG_RXCSR);
  Csr = 0U;
  Actual = 0U;
  Packets = 0U;
  Polls = 0U;
  while (Status == MusbOk) {
    Status = Read16(Host, Offset, &Csr);
    if (Status != MusbOk) {
      break;
    }
    if ((Csr & RXCSR_H_RXSTALL) != 0U) {
      Status = MusbStall;
      break;
    }
    if ((Csr & (RXCSR_H_ERROR | RXCSR_INCOMPRX)) != 0U) {
      Status = MusbProtocolError;
      break;
    }
    if ((Csr & RXCSR_DATAERROR) != 0U) {
      // A NAK limit is never programmed for a pipe; treat it as idle.
      Status = MusbTimeout;
      break;
    }
    if ((Csr & RXCSR_RXPKTRDY) == 0U) {
      if (Packets == 0U) {
        Status = MusbTimeout;
      } else if (((Csr & RXCSR_H_REQPKT) != 0U) &&
                 (++Polls < MUSB_HOST_PIPE_SPIN_POLLS)) {
        continue;
      }
      // The device paused; the controller keeps polling for this request.
      break;
    }
    Polls = 0U;
    Status = ReadRxToggle(Host, Pipe->HwEndpoint, DataToggle);
    if (Status != MusbOk) {
      break;
    }
    Status = Read16(Host, EpReg(Pipe->HwEndpoint, REG_RXCOUNT), &Length);
    if (Status != MusbOk) {
      break;
    }
    if (Length > Pipe->MaximumPacketLength) {
      Status = MusbProtocolError;
      break;
    }
    if (Length > (Capacity - Actual)) {
      Status = MusbBufferOverflow;
      break;
    }
    Status = ReadFifo(Host, Pipe->HwEndpoint,
                      (Length == 0U) ? NULL : (uint8_t *)Data + Actual, Length);
    if (Status != MusbOk) {
      break;
    }
    Actual += Length;
    ++Packets;
    if (Length < Pipe->MaximumPacketLength) {
      *Ended = 1U;
    }
    // A bulk pipe asks for the next packet at once; an interrupt pipe and
    // a full buffer leave the next request to the caller.
    More = !*Ended && (Actual < Capacity) && (Packets < MaximumPackets) &&
           (Pipe->TransferType == MUSB_TRANSFER_BULK);
    Status = FinishRxPacket(Host, More);
    if (!More) {
      break;
    }
  }
  if ((Status != MusbOk) && (Status != MusbTimeout)) {
    (void)SelectEndpoint(Host, Pipe->HwEndpoint);
    (void)RecoverRxPipe(Host, Pipe);
  } else if ((Status == MusbTimeout) && (Packets == 0U) &&
             ((Csr & RXCSR_DATAERROR) != 0U)) {
    (void)RecoverRxPipe(Host, Pipe);
  }
  *BytesReceived = Actual;
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostInPipeStop(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe, uint32_t SettleUs,
                   uint8_t *DataToggle, uint8_t *Landed)
{
  MUSB_STATUS Status;
  uint16_t Csr;
  uint32_t Waited;
  uint32_t Offset;
  int Requested;

  if ((DataToggle == NULL) || (Landed == NULL)) {
    return MusbInvalid;
  }
  *Landed = 0U;
  Status = TakePipe(Host, Pipe, 0);
  if (Status != MusbOk) {
    return Status;
  }
  Offset = EpReg(Pipe->HwEndpoint, REG_RXCSR);
  Csr = 0U;
  Status = Read16(Host, Offset, &Csr);
  Requested = (Status == MusbOk) && ((Csr & RXCSR_H_REQPKT) != 0U) &&
              ((Csr & RXCSR_RXPKTRDY) == 0U);
  if (Status == MusbOk) {
    Status = WithdrawRxRequest(Host, Pipe->HwEndpoint, &Csr);
  }
  for (Waited = 0U; Requested && (Status == MusbOk);
       Waited += MUSB_POLL_DELAY_US) {
    Status = Read16(Host, Offset, &Csr);
    if ((Status != MusbOk) ||
        ((Csr & (RXCSR_RXPKTRDY | RXCSR_PIPE_FAULTS)) != 0U) ||
        (Waited >= SettleUs)) {
      break;
    }
    Pause(Host, MUSB_POLL_DELAY_US);
  }
  if (Status == MusbOk) {
    *Landed = (uint8_t)(((Csr & RXCSR_RXPKTRDY) != 0U) &&
                        ((Csr & RXCSR_PIPE_FAULTS) == 0U));
    Status = ReadRxToggle(Host, Pipe->HwEndpoint, DataToggle);
  }
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostInPipeClose(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe, uint8_t *DataToggle)
{
  MUSB_STATUS Status;

  Status = TakePipe(Host, Pipe, 0);
  if (Status != MusbOk) {
    return Status;
  }
  Status = MusbOk;
  if (DataToggle != NULL) {
    Status = ReadRxToggle(Host, Pipe->HwEndpoint, DataToggle);
  }
  if (Status == MusbOk) {
    Status = WithdrawRxRequest(Host, Pipe->HwEndpoint, NULL);
  }
  if (Status == MusbOk) {
    Status = ClearDataEndpointAfterError(Host, 1);
  }
  DropLock(Host);
  return Status;
}

#define ISO_TRANSFER_TYPE 1U
#define ISO_FRAME_MASK 0x07FFU
#define ISO_INDEX_MASK 0x0FU
#define ISO_FIFO_MAX_CODE 9U  // 8 << 9 = 4096 bytes per bank
/* Withdraw the request, then leave two frame periods for a late packet or
 * the outstanding full-speed split to finish before reusing its FIFO. */
#define ISO_RETIRE_US 2000U
#define ISO_TX_FAULTS (TXCSR_H_ERROR | TXCSR_H_RXSTALL | TXCSR_H_NAKTIMEOUT)
#define ISO_RX_BUSY (RXCSR_RXPKTRDY | RXCSR_H_REQPKT | RXCSR_H_AUTOREQ)
#define ISO_TX_BUSY (TXCSR_TXPKTRDY | TXCSR_FIFONOTEMPTY)

enum {
  IsoIdle, IsoActive, IsoDirty, IsoSettling
};

static int
IsoIn(const MUSB_HOST_ISO_PIPE *Pipe)
{
  return (Pipe->EndpointAddress & 0x80U) != 0U;
}

static uint8_t
IsoTransactions(const MUSB_HOST_ISO_PIPE *Pipe)
{
  return Pipe->Transactions ? Pipe->Transactions : 1U;
}

static uint16_t
IsoAggregateBytes(const MUSB_HOST_ISO_PIPE *Pipe)
{
  return (uint16_t)(Pipe->MaximumPacket * IsoTransactions(Pipe));
}

static int
IsoCheckedFifo(const MUSB_HOST_ISO_PIPE *Pipe)
{
  return Pipe->FifoBytes != 0U || IsoTransactions(Pipe) > 1U;
}

static uint16_t
IsoRxFaults(const MUSB_HOST_ISO_PIPE *Pipe)
{
  return RXCSR_PIPE_FAULTS | (IsoTransactions(Pipe) > 1U ? RXCSR_PID_ERR : 0U);
}

static MUSB_STATUS
SelectIsoIndex(MUSB_HOST *Host, uint8_t Endpoint)
{
  uint8_t Index;
  MUSB_STATUS Status = SelectEndpoint(Host, Endpoint);
  if (Status == MusbOk) Status = Read8(Host, REG_INDEX, &Index);
  if (Status == MusbOk && (Index & ISO_INDEX_MASK) != Endpoint)
    Status = MusbIoError;
  return Status;
}

/* CONFIGDATA occupies the FIFOSIZE offset only when endpoint zero is indexed. */
static MUSB_STATUS
ReadIsoCaps(MUSB_HOST *Host, uint8_t *Flags)
{
  uint8_t Index, Data;
  MUSB_STATUS Restore, Status = Read8(Host, REG_INDEX, &Index);
  if (Status != MusbOk) return Status;
  Status = SelectIsoIndex(Host, 0U);
  if (Status == MusbOk) Status = Read8(Host, REG_CONFIGDATA, &Data);
  Restore = SelectIsoIndex(Host, (uint8_t)(Index & ISO_INDEX_MASK));
  if (Restore != MusbOk) return Restore;
  if (Status == MusbOk)
    *Flags = Data & (MUSB_HOST_ISO_CAP_DYNAMIC_FIFO | MUSB_HOST_ISO_CAP_HB_IN |
                     MUSB_HOST_ISO_CAP_HB_OUT);
  return Status;
}

MUSB_STATUS
MusbHostIsoCapabilities(MUSB_HOST *Host, uint8_t *Flags)
{
  MUSB_STATUS Status;
  if (Flags == NULL) return MusbInvalid;
  Status = TakeLock(Host);
  if (Status == MusbOk) {
    Status = ReadIsoCaps(Host, Flags);
    DropLock(Host);
  }
  return Status;
}

/* The lease owns the range. Check the indexed bank and its bounds. */
static MUSB_STATUS
CheckIsoFifo(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe, uint16_t FifoBytes)
{
  const int Receive = IsoIn(Pipe);
  const uint8_t DirectionCap = Receive ? MUSB_HOST_ISO_CAP_HB_IN : MUSB_HOST_ISO_CAP_HB_OUT;
  uint8_t Flags, Size, Power;
  uint16_t Address;
  MUSB_STATUS Status = ReadIsoCaps(Host, &Flags);
  if (Status != MusbOk) return Status;
  if (!(Flags & MUSB_HOST_ISO_CAP_DYNAMIC_FIFO) ||
      (IsoTransactions(Pipe) > 1U && !(Flags & DirectionCap))) return MusbUnsupported;
  if (Pipe->DeviceSpeed == MUSB_SPEED_HIGH) {
    Status = Read8(Host, REG_POWER, &Power);
    if (Status != MusbOk) return Status;
    if (!(Power & POWER_HSMODE)) return MusbNotReady;
  }

  Status = SelectIsoIndex(Host, Pipe->HardwareEndpoint);
  if (Status == MusbOk) Status = Read8(Host, Receive ? REG_RXFIFOSZ : REG_TXFIFOSZ, &Size);
  if (Status == MusbOk) Status = Read16(Host, Receive ? REG_RXFIFOADD : REG_TXFIFOADD, &Address);
  if (Status != MusbOk) return Status;
  // Comparing the complete size byte also rejects DPB and reserved bits.
  if (Size > ISO_FIFO_MAX_CODE || (8U << Size) != FifoBytes ||
      (uint32_t)Address * 8U < MUSB_HOST_EP0_FIFO_BYTES ||
      (uint32_t)Address * 8U + FifoBytes > MTK_MUSB_PLATFORM_FIFO_RAM_BYTES)
    return MusbIoError;
  return MusbOk;
}

static uint32_t
IsoCsr(const MUSB_HOST_ISO_PIPE *Pipe)
{
  return EpReg(Pipe->HardwareEndpoint, IsoIn(Pipe) ? REG_RXCSR : REG_TXCSR);
}

static MUSB_STATUS
TakeIsoSlot(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe, MUSB_HOST_ISO_SLOT **Slot)
{
  MUSB_STATUS Status;
  if ((Pipe == NULL) || (Pipe->HardwareEndpoint < MUSB_HOST_PIPE_FIRST_ENDPOINT) ||
      (Pipe->HardwareEndpoint > MUSB_HOST_PIPE_LAST_ENDPOINT)) {
    return MusbInvalid;
  }
  Status = TakeLock(Host);
  if (Status == MusbOk) {
    *Slot = &Host->Iso[Pipe->HardwareEndpoint - MUSB_HOST_PIPE_FIRST_ENDPOINT];
  }
  return Status;
}

/* The caller selects the indexed endpoint and owns its FIFO. */
static MUSB_STATUS
ScrubIso(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe)
{
  const uint32_t Offset = IsoCsr(Pipe);
  const int Receive = IsoIn(Pipe);
  const uint16_t Flush = Receive ? RXCSR_FLUSHFIFO | RXCSR_RXPKTRDY : TXCSR_FLUSHFIFO;
  uint16_t Csr;
  MUSB_STATUS Status = Read16(Host, Offset, &Csr);
  if (Status != MusbOk) return Status;
  if ((Csr & (Receive ? RXCSR_DMAENAB : TXCSR_DMAENAB)) != 0U) return MusbBusy;

  if (Receive) {
    Status = WithdrawRxRequest(Host, Pipe->HardwareEndpoint, NULL);
    if (Status != MusbOk) return Status;
  }
  Status = Write16(Host, Offset, Flush);
  if (Status == MusbOk) Status = Write16(Host, Offset, Flush);
  if (Status == MusbOk) Status = Read16(Host, Offset, &Csr);
  if (Status != MusbOk) return Status;

  return (Csr & (Receive ? ISO_RX_BUSY | IsoRxFaults(Pipe) :
                           ISO_TX_BUSY | ISO_TX_FAULTS)) ? MusbBusy : MusbOk;
}

static MUSB_STATUS
BeginIsoRetire(MUSB_HOST *Host, MUSB_HOST_ISO_SLOT *Slot)
{
  MUSB_STATUS Status;
  Slot->State = IsoDirty;
  Status = ScrubIso(Host, &Slot->Pipe);
  if (Status == MusbOk) {
    Slot->RetireStarted = Host->Io.NowUs(Host->Io.Context);
    Slot->State = IsoSettling;
  }
  return Status;
}

static MUSB_STATUS
FinishIsoRetire(MUSB_HOST *Host, MUSB_HOST_ISO_SLOT *Slot, int Wait)
{
  MUSB_STATUS Status;
  uint64_t Now, Elapsed;
  if (Slot->State == IsoDirty || Slot->State == IsoActive) {
    Status = BeginIsoRetire(Host, Slot);
    if (Status != MusbOk) return Status;
  }
  if (Slot->State != IsoSettling) return MusbOk;
  Now = Host->Io.NowUs(Host->Io.Context);
  Elapsed = Now >= Slot->RetireStarted ? Now - Slot->RetireStarted : 0U;
  if (Elapsed < ISO_RETIRE_US) {
    if (!Wait) return MusbBusy;
    Pause(Host, (uint32_t)(ISO_RETIRE_US - Elapsed));
    Now = Host->Io.NowUs(Host->Io.Context);
    if (Now < Slot->RetireStarted || Now - Slot->RetireStarted < ISO_RETIRE_US)
      return MusbBusy;
  }

  Status = ScrubIso(Host, &Slot->Pipe);
  if (Status == MusbOk) Slot->State = IsoIdle;
  return Status;
}

static MUSB_STATUS
TakeLiveIso(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe, MUSB_HOST_ISO_SLOT **Slot)
{
  MUSB_STATUS Status = TakeIsoSlot(Host, Pipe, Slot);
  if (Status != MusbOk) return Status;
  if (((*Slot)->Owner != Pipe) || (*Slot)->Closing) {
    Status = MusbInvalid;
  } else if (Host->State != MUSB_HOST_STATE_OPERATIONAL) {
    Status = MusbNotReady;
  } else {
    Status = CheckConnected(Host);
    if ((*Slot)->Disconnected) Status = MusbDisconnected;
    if (Status == MusbOk) {
      Status = IsoCheckedFifo(&(*Slot)->Pipe) ? SelectIsoIndex(Host, Pipe->HardwareEndpoint) :
                                               SelectEndpoint(Host, Pipe->HardwareEndpoint);
    }
  }
  if (Status != MusbOk) DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostIsoOpen(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe)
{
  MUSB_HOST_ISO_SLOT *Slot;
  MUSB_STATUS Status = TakeIsoSlot(Host, Pipe, &Slot);
  uint16_t Csr, MaxP, FifoBytes;
  uint8_t Type, Ep, Transactions;
  uint32_t MaxpOffset;
  int Receive, CheckedFifo;

  if (Status != MusbOk) return Status;
  Ep = Pipe->HardwareEndpoint;
  Receive = IsoIn(Pipe);
  Transactions = IsoTransactions(Pipe);
  CheckedFifo = IsoCheckedFifo(Pipe);
  FifoBytes = Pipe->FifoBytes ? Pipe->FifoBytes :
              (Receive ? PipeFifoBytes(Ep) : MUSB_HOST_DATA_FIFO_BYTES);
  if ((Pipe->DeviceAddress == 0U) || (Pipe->DeviceAddress > 127U) ||
      ((Pipe->EndpointAddress & 0x70U) != 0U) ||
      ((Pipe->EndpointAddress & 0x0FU) == 0U) ||
      ((Pipe->DeviceSpeed != MUSB_SPEED_FULL) && (Pipe->DeviceSpeed != MUSB_SPEED_HIGH)) ||
      ((Pipe->Interval == 0U) || (Pipe->Interval > 16U)) ||
      (Transactions > 3U) ||
      (Transactions > 1U && (Pipe->DeviceSpeed != MUSB_SPEED_HIGH || Pipe->Interval != 1U)) ||
      (Pipe->MaximumPacket == 0U) ||
      (Pipe->MaximumPacket > (Pipe->DeviceSpeed == MUSB_SPEED_HIGH ? 1024U : 1023U)) ||
      (Transactions == 2U && Pipe->MaximumPacket < 513U) ||
      (Transactions == 3U && Pipe->MaximumPacket < 683U) ||
      (FifoBytes < 8U) || (FifoBytes > (8U << ISO_FIFO_MAX_CODE)) ||
      (FifoBytes & (FifoBytes - 1U)) || (IsoAggregateBytes(Pipe) > FifoBytes)) {
    Status = MusbInvalid;
    goto Done;
  }
  if (Slot->Owner != NULL) {
    Status = MusbBusy;
    goto Done;
  }
  if (Host->State != MUSB_HOST_STATE_OPERATIONAL) {
    Status = MusbNotReady;
    goto Done;
  }

  Status = CheckCancelled(Host);
  if (Status == MusbOk) Status = CheckConnected(Host);
  if (Status == MusbOk) Status = ValidateRoute(Host, Pipe->DeviceSpeed, &Pipe->Route);
  if (Status == MusbOk) Status = CheckedFifo ? CheckIsoFifo(Host, Pipe, FifoBytes) :
                                            SelectEndpoint(Host, Ep);
  if (Status == MusbOk) Status = Read16(Host, IsoCsr(Pipe), &Csr);
  if (Status == MusbOk &&
      (Csr & (Receive ? RXCSR_H_REQPKT | RXCSR_H_AUTOREQ : TXCSR_TXPKTRDY))) {
    Status = MusbBusy;
  }
  if (Status == MusbOk) Status = ScrubIso(Host, Pipe);
  if (Status != MusbOk) goto Done;

  // If programming an expanded pipe partially fails, Stop still owns its
  // cleanup. The FIFO lease can only be released after that cleanup.
  if (CheckedFifo) {
    *Slot = (MUSB_HOST_ISO_SLOT){ .Owner = Pipe, .Pipe = *Pipe, .Closing = 1U };
  }
  Type = (uint8_t)((Pipe->DeviceSpeed == MUSB_SPEED_HIGH ? 0x40U : 0x80U) |
                   (ISO_TRANSFER_TYPE << 4) | (Pipe->EndpointAddress & 0x0FU));
  // Mentor programmer's guide section 25: MAXP holds payload per transaction
  // and the number of additional transactions in bits 12:11.
  MaxP = (uint16_t)(Pipe->MaximumPacket | ((Transactions - 1U) << 11U));
  MaxpOffset = EpReg(Ep, Receive ? REG_RXMAXP : REG_TXMAXP);
  Status = SetTargetAddress(Host, Ep, Pipe->DeviceAddress, Pipe->DeviceSpeed,
                            Type, Receive, &Pipe->Route);
  if (Status == MusbOk) Status = Write8(Host, EpReg(Ep, Receive ? REG_RXTYPE : REG_TXTYPE), Type);
  if (Status == MusbOk) Status = Write16(Host, MaxpOffset, MaxP);
  if (Status == MusbOk && CheckedFifo) {
    uint16_t Readback;
    Status = Read16(Host, MaxpOffset, &Readback);
    if (Status == MusbOk && Readback != MaxP) Status = MusbIoError;
  }
  if (Status == MusbOk) Status = Write8(Host, EpReg(Ep, Receive ? REG_RXINTERVAL : REG_TXINTERVAL),
                                       Pipe->Interval);
  // Initialize the endpoint PID state once, as the stock host does.
  if (Status == MusbOk) Status = SetToggle(Host, Ep, 0U, Receive);
  if (Status == MusbOk) {
    *Slot = (MUSB_HOST_ISO_SLOT){ .Owner = Pipe, .Pipe = *Pipe };
  }

Done:
  DropLock(Host);
  return Status;
}

static MUSB_STATUS
CheckIsoArmWindow(MUSB_HOST *Host, uint16_t RawFrame, uint64_t DeadlineUs)
{
  uint16_t Frame;
  MUSB_STATUS Status = Read16(Host, REG_FRAME, &Frame);
  if (Status != MusbOk) return Status;
  return ((Frame & ISO_FRAME_MASK) != RawFrame ||
          Host->Io.NowUs(Host->Io.Context) >= DeadlineUs) ? MusbTimeout : MusbOk;
}

static MUSB_STATUS
IsoArmPacket(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe, const void *Tx,
             uint16_t Length, int Timed, uint16_t RawFrame, uint64_t DeadlineUs)
{
  MUSB_HOST_ISO_SLOT *Slot;
  MUSB_STATUS Status = TakeLiveIso(Host, Pipe, &Slot);
  uint16_t Csr;
  int Receive;

  if (Status != MusbOk) return Status;
  Pipe = &Slot->Pipe;
  Receive = IsoIn(Pipe);
  if ((Receive && (Tx != NULL || Length != 0U)) ||
      (!Receive && ((Length != 0U && Tx == NULL) || Length > IsoAggregateBytes(Pipe)))) {
    Status = MusbInvalid;
    goto Done;
  }
  if (Slot->State == IsoActive) {
    Status = MusbBusy;
    goto Done;
  }
  Status = CheckCancelled(Host);
  if (Status == MusbOk) Status = FinishIsoRetire(Host, Slot, 0);
  if (Status != MusbOk) goto Done;

  Status = Read16(Host, IsoCsr(Pipe), &Csr);
  if (Status != MusbOk) goto Done;
  if (Csr & (Receive ? RXCSR_H_REQPKT | RXCSR_H_AUTOREQ : TXCSR_TXPKTRDY)) {
    Status = BeginIsoRetire(Host, Slot);
    if (Status == MusbOk) Status = MusbBusy;
    goto Done;
  }
  if (Csr & (Receive ? ISO_RX_BUSY | IsoRxFaults(Pipe) | RXCSR_DMAENAB :
                       ISO_TX_BUSY | ISO_TX_FAULTS | TXCSR_DMAENAB)) {
    Status = ScrubIso(Host, Pipe);
    if (Status != MusbOk) goto Done;
  }

  if (Timed && Length != 0U) {
    Status = CheckIsoArmWindow(Host, RawFrame, DeadlineUs);
    if (Status != MusbOk) goto Done;
  }

  /* Record ownership before writing FIFO or CSR, since an I/O failure can
   * occur after a partial write. TXPKTRDY sends even an empty OUT packet. */
  Slot->TxLength = Length;
  if (!Timed || Length != 0U) Slot->State = IsoDirty;
  if (!Receive) Status = WriteFifo(Host, Pipe->HardwareEndpoint, Tx, Length);
  if (Status == MusbOk) Status = CheckCancelled(Host);
  if (Timed && Status == MusbOk) Status = CheckIsoArmWindow(Host, RawFrame, DeadlineUs);
  if (Status == MusbOk) {
    Slot->State = IsoDirty;
    // Hardware sequences the PIDs and splits or combines the aggregate.
    // One trigger per opportunity, with AUTOSET, AUTOCLEAR and AUTOREQ off.
    Status = Write16(Host, IsoCsr(Pipe), Receive ? RXCSR_H_REQPKT : TXCSR_TXPKTRDY);
  }
  if (Status == MusbOk) {
    Slot->State = IsoActive;
  } else if (Timed && Slot->State == IsoDirty) {
    // Staged bytes or an uncertain CSR write must retire on the passive path.
    Slot->Closing = 1U;
  }

Done:
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostIsoArm(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe, const void *Tx, uint16_t Length)
{
  return IsoArmPacket(Host, Pipe, Tx, Length, 0, 0U, 0U);
}

MUSB_STATUS
MusbHostIsoArmTimed(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe,
                    const void *Tx, uint16_t Length,
                    uint16_t RawFrame, uint64_t DeadlineUs)
{
  if (RawFrame > ISO_FRAME_MASK) return MusbInvalid;
  return IsoArmPacket(Host, Pipe, Tx, Length, 1, RawFrame, DeadlineUs);
}

MUSB_STATUS
MusbHostIsoResult(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe, void *Rx,
                  uint16_t Capacity, uint16_t *Actual)
{
  MUSB_HOST_ISO_SLOT *Slot;
  MUSB_STATUS Status;
  uint16_t Csr, Length;
  int Receive, Settled = 0;

  if ((Actual == NULL) || (Rx == NULL && Capacity != 0U)) return MusbInvalid;
  *Actual = 0U;
  Status = TakeLiveIso(Host, Pipe, &Slot);
  if (Status != MusbOk) return Status;
  Pipe = &Slot->Pipe;
  Receive = IsoIn(Pipe);
  if (!Receive && (Rx != NULL || Capacity != 0U)) {
    Status = MusbInvalid;
    goto Done;
  }
  if (Slot->State != IsoActive) {
    Status = MusbNotReady;
    goto Done;
  }

  Status = CheckCancelled(Host);
  if (Status == MusbOk) Status = Read16(Host, IsoCsr(Pipe), &Csr);
  if (Status != MusbOk) goto Retire;
  Settled = (Csr & (Receive ? RXCSR_H_REQPKT | RXCSR_H_AUTOREQ : TXCSR_TXPKTRDY)) == 0U;
  if (Csr & (Receive ? IsoRxFaults(Pipe) : ISO_TX_FAULTS)) {
    // DATAERROR is an ISO receive error. Neither direction retries a packet.
    Status = (!Receive && (Csr & TXCSR_H_NAKTIMEOUT)) ? MusbTimeout : MusbProtocolError;
    goto Retire;
  }

  if (Receive) {
    if (!(Csr & RXCSR_RXPKTRDY)) {
      Status = MusbBusy;
      goto Done;
    }
    Status = Read16(Host, EpReg(Pipe->HardwareEndpoint, REG_RXCOUNT), &Length);
    if (Status != MusbOk) goto Retire;
    if (Length > IsoAggregateBytes(Pipe) || Length > Capacity) {
      Status = MusbBufferOverflow;
      goto Retire;
    }
    Status = ReadFifo(Host, Pipe->HardwareEndpoint, Rx, Length);
    if (Status == MusbOk) Status = CheckCancelled(Host);
    // WZC RXPKTRDY: acknowledge this packet without requesting another.
    if (Status == MusbOk) Status = Write16(Host, IsoCsr(Pipe), 0U);
    if (Status != MusbOk) goto Retire;
  } else {
    if (Csr & ISO_TX_BUSY) {
      Status = MusbBusy;
      goto Done;
    }
    Length = Slot->TxLength;
  }
  Slot->State = IsoIdle;
  *Actual = Length;
  goto Done;

Retire:
  if (Settled && ScrubIso(Host, Pipe) == MusbOk) {
    Slot->State = IsoIdle;
  } else {
    (void)BeginIsoRetire(Host, Slot);
  }
Done:
  DropLock(Host);
  return Status;
}

MUSB_STATUS
MusbHostIsoStop(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe)
{
  MUSB_HOST_ISO_SLOT *Slot;
  MUSB_STATUS Status = TakeIsoSlot(Host, Pipe, &Slot);
  uint32_t Function, Hub;
  uint16_t Value;
  uint8_t Ep;
  int Receive;

  if (Status != MusbOk) return Status;
  if (Slot->Owner == NULL) goto Done;
  if (Slot->Owner != Pipe) {
    Status = MusbInvalid;
    goto Done;
  }
  Slot->Closing = 1U;
  Pipe = &Slot->Pipe;
  Ep = Pipe->HardwareEndpoint;
  Receive = IsoIn(Pipe);
  Function = (Receive ? REG_RXFUNCADDR : REG_TXFUNCADDR) + 8U * Ep;
  Hub = (Receive ? REG_RXHUBADDR : REG_TXHUBADDR) + 8U * Ep;

  Status = IsoCheckedFifo(Pipe) ? SelectIsoIndex(Host, Ep) : SelectEndpoint(Host, Ep);
  if (Status == MusbOk && Slot->State == IsoIdle) {
    Status = Read16(Host, IsoCsr(Pipe), &Value);
    if (Status == MusbOk &&
        (Value & (Receive ? RXCSR_H_REQPKT | RXCSR_H_AUTOREQ : TXCSR_TXPKTRDY))) {
      Slot->State = IsoDirty;
    }
  }
  if (Status == MusbOk) {
    Status = (Slot->State == IsoIdle) ? ScrubIso(Host, Pipe) : FinishIsoRetire(Host, Slot, 1);
  }
  if (Status == MusbOk) Status = Write8(Host, EpReg(Ep, Receive ? REG_RXINTERVAL : REG_TXINTERVAL), 0U);
  if (Status == MusbOk) Status = Write8(Host, EpReg(Ep, Receive ? REG_RXTYPE : REG_TXTYPE), 0U);
  if (Status == MusbOk && IsoCheckedFifo(Pipe)) {
    uint32_t MaxpOffset = EpReg(Ep, Receive ? REG_RXMAXP : REG_TXMAXP);
    Status = Write16(Host, MaxpOffset, 0U);
    if (Status == MusbOk) Status = Read16(Host, MaxpOffset, &Value);
    if (Status == MusbOk && Value != 0U) Status = MusbIoError;
  }
  if (Status == MusbOk) Status = Write16(Host, Function, 0U);
  if (Status == MusbOk) Status = Write16(Host, Hub, 0U);
  if (Status == MusbOk) {
    Status = Read16(Host, Function, &Value);
    if (Status == MusbOk && Value != 0U) Status = MusbIoError;
  }
  if (Status == MusbOk) {
    Status = Read16(Host, Hub, &Value);
    if (Status == MusbOk && Value != 0U) Status = MusbIoError;
  }
  if (Status == MusbOk) *Slot = (MUSB_HOST_ISO_SLOT){0};

Done:
  DropLock(Host);
  return Status;
}
