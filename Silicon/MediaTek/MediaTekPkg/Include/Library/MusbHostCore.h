// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MUSB_HOST_CORE_H
#define MUSB_HOST_CORE_H

#include <stdint.h>
#include <stddef.h>

#define MUSB_HOST_CORE_REVISION 1U
#define MUSB_HOST_MAX_ENDPOINTS 16U
#define MUSB_HOST_PORT_COUNT 1U
#define MUSB_HOST_PIO_ENDPOINT 1U
#define MUSB_HOST_EP0_FIFO_BYTES 64U
#define MUSB_HOST_DATA_FIFO_BYTES 512U
#define MUSB_HOST_FIFO_PROFILE 1U
#define MUSB_HOST_CONNECT_DISCONNECT_MASK 0x30U
#define MUSB_HOST_RESUME_MASK 0x02U
#define MUSB_HOST_CONTROLLER_MIN_BYTES 0x500U
#define MUSB_HOST_PHY_MIN_BYTES 0x700U
#define MUSB_HOST_GSIV 160U
#define MUSB_HOST_PIPE_FIRST_ENDPOINT   2U
#define MUSB_HOST_PIPE_LAST_ENDPOINT    8U
#define MUSB_HOST_PIPE_SMALL_ENDPOINT   8U
#define MUSB_HOST_PIPE_SMALL_FIFO_BYTES 64U

#define MUSB_READY_MMIO_MAPPED       (1U << 0)
#define MUSB_READY_CLOCK_ENABLED     (1U << 1)
#define MUSB_READY_PHY_READY         (1U << 2)
#define MUSB_READY_HOST_ROLE_ACTIVE  (1U << 3)
#define MUSB_READY_VBUS_SOURCE       (1U << 4)
#define MUSB_READY_FIFO_PROFILE      (1U << 5)
#define MUSB_READY_PORT_EVENTS       (1U << 6)
#define MUSB_READY_REQUIRED          0x7FU
#define MUSB_READY_ID_LOW_HUB        (1U << 7)
#define MUSB_READY_HOST_FIRST_REQUIRED (MUSB_READY_REQUIRED & ~MUSB_READY_VBUS_SOURCE)
#define MUSB_READY_ID_LOW_REQUIRED   \
  ((MUSB_READY_REQUIRED & ~MUSB_READY_VBUS_SOURCE) | MUSB_READY_ID_LOW_HUB)

#define MUSB_HOST_STATE_HALTED       0U
#define MUSB_HOST_STATE_OPERATIONAL  1U

#define MUSB_PORT_CONNECTION         0x0001U
#define MUSB_PORT_ENABLE             0x0002U
#define MUSB_PORT_SUSPEND            0x0004U
#define MUSB_PORT_OVERCURRENT        0x0008U
#define MUSB_PORT_RESET              0x0010U
#define MUSB_PORT_POWER              0x0100U
#define MUSB_PORT_LOW_SPEED          0x0200U
#define MUSB_PORT_HIGH_SPEED         0x0400U

#define MUSB_PORT_CHANGE_CONNECTION  0x0001U
#define MUSB_PORT_CHANGE_ENABLE      0x0002U
#define MUSB_PORT_CHANGE_SUSPEND     0x0004U
#define MUSB_PORT_CHANGE_OVERCURRENT 0x0008U
#define MUSB_PORT_CHANGE_RESET       0x0010U

#define MUSB_PORT_FEATURE_ENABLE             1U
#define MUSB_PORT_FEATURE_SUSPEND            2U
#define MUSB_PORT_FEATURE_RESET              4U
#define MUSB_PORT_FEATURE_POWER              8U
#define MUSB_PORT_FEATURE_CHANGE_CONNECTION 16U
#define MUSB_PORT_FEATURE_CHANGE_ENABLE     17U
#define MUSB_PORT_FEATURE_CHANGE_SUSPEND    18U
#define MUSB_PORT_FEATURE_CHANGE_OVERCURRENT 19U
#define MUSB_PORT_FEATURE_CHANGE_RESET      20U

#define MUSB_SPEED_FULL 0U
#define MUSB_SPEED_LOW  1U
#define MUSB_SPEED_HIGH 2U

#define MUSB_TRANSFER_BULK      2U
#define MUSB_TRANSFER_INTERRUPT 3U
// Host-side mode for one software-scheduled interrupt IN poll.
#define MUSB_TRANSFER_INTERRUPT_POLL 4U
// Host-side bulk IN that stops, with no packet lost, once the endpoint's
// hardware NAK limit expires: Interval is the RXINTERVAL NAK-limit exponent
// (2..16, 2^(Interval-1) (micro)frames). Returns MusbTimeout with the packets
// received so far and the data toggle to continue with. A software deadline
// that expires first still flushes the endpoint like a plain bulk transfer.
#define MUSB_TRANSFER_BULK_NAK_YIELD 5U

typedef enum {
  MusbOk = 0,
  MusbInvalid,
  MusbUnsupported,
  MusbNotReady,
  MusbBusy,
  MusbTimeout,
  MusbStall,
  MusbProtocolError,
  MusbBufferOverflow,
  MusbDisconnected,
  MusbIoError,
  MusbCancelled
} MUSB_STATUS;

typedef int (*MUSB_READ8)(void *Context, uint32_t Offset, uint8_t *Value);
typedef int (*MUSB_READ16)(void *Context, uint32_t Offset, uint16_t *Value);
typedef int (*MUSB_READ32)(void *Context, uint32_t Offset, uint32_t *Value);
typedef int (*MUSB_WRITE8)(void *Context, uint32_t Offset, uint8_t Value);
typedef int (*MUSB_WRITE16)(void *Context, uint32_t Offset, uint16_t Value);
typedef int (*MUSB_WRITE32)(void *Context, uint32_t Offset, uint32_t Value);
typedef uint64_t (*MUSB_NOW_US)(void *Context);
typedef void (*MUSB_DELAY_US)(void *Context, uint32_t Microseconds);
typedef int (*MUSB_TRY_LOCK)(void *Context);
typedef void (*MUSB_UNLOCK)(void *Context);
typedef int (*MUSB_CANCELLED)(void *Context);

typedef struct {
  void *Context;
  uint64_t ControllerLength;
  MUSB_READ8 Read8;
  MUSB_READ16 Read16;
  MUSB_READ32 Read32;
  MUSB_WRITE8 Write8;
  MUSB_WRITE16 Write16;
  MUSB_WRITE32 Write32;
  MUSB_NOW_US NowUs;
  MUSB_DELAY_US DelayUs;
  MUSB_TRY_LOCK TryLock;
  MUSB_UNLOCK Unlock;
  /*
   * Optional nonblocking, level-triggered transfer-cancel query. Keep returning
   * nonzero until the current transfer is retired. NULL preserves old behavior.
   */
  MUSB_CANCELLED Cancelled;
} MUSB_HOST_IO;

typedef struct {
  uint32_t Revision;
  uint32_t Flags;
  uint64_t ControllerLength;
  uint64_t PhyLength;
  uint32_t InterruptVector;
  uint8_t EndpointCount;
  uint8_t PortCount;
  uint8_t FifoProfile;
  uint8_t InterruptMask;
} MUSB_HOST_CONFIG;

// NULL or {0,0,0,0} selects a directly attached device.  Otherwise the
// nearest high-speed hub translates this full/low-speed transaction.
// MultiTt is explicit because UEFI's translator record has no such field.
typedef struct {
  uint8_t HubAddress;
  uint8_t HubPort;
  uint8_t MultiTt;
  uint8_t Reserved;
} MUSB_HOST_ROUTE;

typedef struct {
  uint8_t HardwareEndpoint;
  uint8_t DeviceAddress;
  uint8_t DeviceSpeed;
  uint8_t EndpointAddress;
  uint16_t MaximumPacket; // bytes per USB transaction
  uint8_t Interval;
  MUSB_HOST_ROUTE Route;
  uint8_t Transactions; // zero or one for legacy packet mode, otherwise 2 or 3
  uint16_t FifoBytes; // zero for inherited profile, otherwise leased single bank
} MUSB_HOST_ISO_PIPE;

/* Private controller state. The caller reserves the hardware endpoint against
 * ordinary IN pipes and keeps the same ISO descriptor until Stop succeeds. */
typedef struct {
  const MUSB_HOST_ISO_PIPE *Owner;
  MUSB_HOST_ISO_PIPE Pipe;
  uint64_t RetireStarted;
  uint16_t TxLength;
  uint8_t State;
  uint8_t Closing;
  uint8_t Disconnected;
} MUSB_HOST_ISO_SLOT;

typedef struct {
  MUSB_HOST_IO Io;
  MUSB_HOST_CONFIG Config;
  uint16_t PortStatus;
  uint16_t PortChangeStatus;
  uint8_t State;
  uint8_t Initialized;
  uint8_t PortPowerLost;
  uint8_t PortDetection;
  MUSB_HOST_ISO_SLOT Iso[MUSB_HOST_PIPE_LAST_ENDPOINT - MUSB_HOST_PIPE_FIRST_ENDPOINT + 1U];
} MUSB_HOST;

MUSB_STATUS
MusbHostInitialize(
  MUSB_HOST *Host,
  const MUSB_HOST_IO *Io,
  const MUSB_HOST_CONFIG *Config
  );

/* Import a quiescent previous-owner root port snapshot, before Operational. */
MUSB_STATUS
MusbHostAdoptPortState(MUSB_HOST *Host, uint16_t PortStatus, uint16_t ChangeStatus);

MUSB_STATUS
MusbHostSetState(
  MUSB_HOST *Host,
  uint8_t State
  );

/* Invalidate a halted controller's port after the platform observes VBUS
 * loss during resume. This only changes software state; no register I/O. */
MUSB_STATUS
MusbHostMarkVbusLost(MUSB_HOST *Host);

MUSB_STATUS
MusbHostGetPortStatus(
  MUSB_HOST *Host,
  uint8_t PortNumber,
  uint16_t *PortStatus,
  uint16_t *PortChangeStatus
  );

/* Complete live hardware resume for a suspended host port. Call from a
 * context in which the controller's DelayUs callback may wait 20+10 ms. */
MUSB_STATUS
MusbHostServiceRemoteWake(MUSB_HOST *Host);

MUSB_STATUS
MusbHostSetPortFeature(
  MUSB_HOST *Host,
  uint8_t PortNumber,
  uint8_t Feature
  );

MUSB_STATUS
MusbHostClearPortFeature(
  MUSB_HOST *Host,
  uint8_t PortNumber,
  uint8_t Feature
  );

MUSB_STATUS
MusbHostControlTransfer(
  MUSB_HOST *Host,
  uint8_t DeviceAddress,
  uint8_t DeviceSpeed,
  uint8_t MaximumPacketLength,
  const uint8_t SetupPacket[8],
  void *Data,
  uint32_t DataCapacity,
  uint32_t TimeoutMilliseconds,
  uint32_t *BytesTransferred
  );

MUSB_STATUS
MusbHostDataTransfer(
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
  uint32_t *BytesTransferred
  );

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
  );

/*
 * The same control transfer in short steps, for a caller that serves other
 * endpoints meanwhile. EP0 carries one transfer at a time. The controller
 * repeats a token while the device answers NAK, so nothing waits for it.
 */
typedef struct {
  uint8_t Setup[8];
  uint8_t DeviceAddress;
  uint8_t DeviceSpeed;
  uint8_t MaximumPacketLength;
  MUSB_HOST_ROUTE Route;
  uint8_t *Data;             // valid until the transfer has ended
  uint32_t DataCapacity;
  uint32_t Actual;           // data stage bytes moved
  uint32_t Packets;          // tokens the device has answered
  uint16_t Token;            // private: CSR0 command under way
} MUSB_HOST_CONTROL;

/* MusbOk: the SETUP packet is out. MusbBusy: the controller lock was taken
 * and nothing has changed. */
MUSB_STATUS
MusbHostControlStart(MUSB_HOST *Host, MUSB_HOST_CONTROL *Control);

/* MusbBusy: not finished, call again. Any other result ends the transfer. */
MUSB_STATUS
MusbHostControlContinue(MUSB_HOST *Host, MUSB_HOST_CONTROL *Control);

/* Give up the transfer under way and clear EP0. Allowed while halted. */
MUSB_STATUS
MusbHostControlAbort(MUSB_HOST *Host);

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
  );

/*
 * IN pipes: one device IN endpoint (interrupt or bulk) owns one hardware
 * endpoint of 2..8 and its RX FIFO, as Linux musb_schedule gives each
 * non-control qh its own hw_ep. Once armed (REQPKT), the controller itself
 * issues the IN tokens, split transactions included: an interrupt endpoint
 * at its descriptor interval (RXINTERVAL), a bulk endpoint with no NAK limit.
 * A received packet waits in the FIFO, and no further token is sent, until
 * MusbHostInPipeReceive reads it. Nothing here waits for a NAKing device.
 * EP1 stays the shared PIO endpoint of MusbHostDataTransfer. EP8 has a
 * 64-byte RX FIFO (MUSB_HOST_FIFO_PROFILE), EP2..EP7 512 bytes.
 */
/* Polls of RXCSR a bulk Receive spends on the packet after a full one. */
#define MUSB_HOST_PIPE_SPIN_POLLS       256U

#define MUSB_PIPE_IDLE  0U  // no IN token pending, FIFO empty
#define MUSB_PIPE_ARMED 1U  // the controller polls the endpoint
#define MUSB_PIPE_READY 2U  // a packet waits in the FIFO
#define MUSB_PIPE_FAULT 3U  // STALL or transaction error; Receive reports it

typedef struct {
  uint8_t HwEndpoint;        // 2..8
  uint8_t TransferType;      // MUSB_TRANSFER_INTERRUPT or MUSB_TRANSFER_BULK
  uint8_t DeviceAddress;
  uint8_t EndpointAddress;   // 0x81..0x8f
  uint8_t DeviceSpeed;
  uint8_t Interval;          // interrupt: descriptor bInterval; bulk: unused
  uint16_t MaximumPacketLength;
  MUSB_HOST_ROUTE Route;
} MUSB_HOST_IN_PIPE;

/* Program the hardware endpoint for Pipe with DataToggle. Leaves it idle. */
MUSB_STATUS
MusbHostInPipeOpen(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe, uint8_t DataToggle);

/* One RXCSR read; no waiting, allowed while halted. */
MUSB_STATUS
MusbHostInPipeState(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe, uint8_t *State);

/* Request the next packet unless one is pending, armed or faulted. */
MUSB_STATUS
MusbHostInPipeArm(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe);

/*
 * Read the packet waiting in the FIFO into Data. A bulk pipe then asks for
 * the next one while MaximumPackets and Capacity allow and reads the packets
 * that follow within MUSB_HOST_PIPE_SPIN_POLLS; when the device pauses it
 * returns with the pipe left armed. Ended is set by a short packet.
 * MusbTimeout: nothing was waiting. A fault clears the endpoint, keeps it
 * programmed and returns MusbStall or MusbProtocolError (MusbBufferOverflow
 * for a packet larger than the space left).
 */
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
  );

/*
 * Stop the IN tokens (REQPKT) and give a transaction already on the bus,
 * or a split still completing through a hub TT, SettleUs to land. A packet
 * that lands stays in the FIFO (Landed) for the next Receive. Allowed while
 * halted; reports the hardware data toggle.
 */
MUSB_STATUS
MusbHostInPipeStop(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe, uint32_t SettleUs,
                   uint8_t *DataToggle, uint8_t *Landed);

/* Flush and clear the endpoint after MusbHostInPipeStop; reports the toggle. */
MUSB_STATUS
MusbHostInPipeClose(MUSB_HOST *Host, const MUSB_HOST_IN_PIPE *Pipe, uint8_t *DataToggle);

#define MUSB_HOST_ISO_CAP_DYNAMIC_FIFO 0x04U
#define MUSB_HOST_ISO_CAP_HB_OUT       0x08U
#define MUSB_HOST_ISO_CAP_HB_IN        0x10U

/* The controller must be mapped and clocked. Returns the CONFIGDATA flags
 * above and restores INDEX. Admission also requires a suitable FIFO bank. */
MUSB_STATUS
MusbHostIsoCapabilities(MUSB_HOST *Host, uint8_t *Flags);

/* One PIO service opportunity per Arm. Arm/Result move the aggregate of all
 * transactions in that opportunity. A supplied FIFO lease must stay valid
 * until Stop succeeds. Interval is full/high-speed ISO
 * bInterval (1..16). OUT accepts a zero-length packet. IN arms with NULL/0.
 * The caller schedules packets and supplies its own service deadline.
 * Result returns MusbBusy while the packet is active and publishes Actual on
 * success. Packet errors are terminal. Recovery can briefly make Arm busy.
 * Stop may delay while an in-flight transaction retires. Reuse the slot only
 * after it returns MusbOk, with the FIFO and target route cleared. */
MUSB_STATUS
MusbHostIsoOpen(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe);

MUSB_STATUS
MusbHostIsoArm(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe,
               const void *Tx, uint16_t Length);

/* Check the 11-bit FRAME value and exclusive NowUs deadline immediately
 * before issuing the token, after staging OUT data. A missed window returns
 * MusbTimeout. A failure after staging or attempting the CSR write leaves
 * the endpoint reserved for passive Stop. No waits. */
MUSB_STATUS
MusbHostIsoArmTimed(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe,
                    const void *Tx, uint16_t Length,
                    uint16_t RawFrame, uint64_t DeadlineUs);

MUSB_STATUS
MusbHostIsoResult(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe,
                  void *Rx, uint16_t Capacity, uint16_t *Actual);

MUSB_STATUS
MusbHostIsoStop(MUSB_HOST *Host, const MUSB_HOST_ISO_PIPE *Pipe);

#endif
