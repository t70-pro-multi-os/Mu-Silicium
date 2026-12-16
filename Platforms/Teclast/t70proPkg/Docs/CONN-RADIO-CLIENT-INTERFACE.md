# CONN radio function channels for GNSS and FM

This is the contract between the CONN owner (WCN0, MtkConn, with MtkBtif
carrying STP) and two clients:

- MtkGnss: UMDF 2. It hosts the stock MNL engine.
- MtkFm: UMDF 2. It drives the FM receiver.

The structures and IOCTL codes are in
`Silicon/MediaTek/MediaTekPkg/Include/MtkConnRadioIo.h`. The supplier
implements everything in this document; the clients implement nothing in
MtkConn or MtkBtif.

## Provider status

`MtkConn` 0.1.16.1 publishes both PDO IDs and uses the V4 BTIF interface in
`MtkBtif` 1.0.9.0. The provider handles QUERY_INFO, OPEN, CLOSE, WRITE, READ
and WAIT_EVENT. It checks the file object, session and generation before
data I/O. A new CONN epoch invalidates old data requests. An unanswered
WMT operation takes its channels offline until a new MCU session can start.

FM is offered on the detected MT6635 A-die. Stock MT6789 skips the VCN28
operation on MT6635 and the tablet DT has no host FM LNA pin state.
FM on MT6631 needs VCN28 access through the firmware PMIC broker. GNSS
requires VCN28 for MT6631 and its own pin and WMT setup. The provider
reports its current per-PDO availability in `Functions`. When the initial
GPS-LNA interface query did not succeed, the next valid BTIF bind can
query it again before publishing the available functions. The provider
handles MCU_COMMAND, SET_SUSPEND, SET_LNA, EMI_INIT and TRIGGER_ASSERT.
Raw EMI_READ remains pending.

The FM PDO can issue FUNC_CTRL and exchange STP tuner data. Reception
and the separate MtkAudio I2S route require device verification.

## 1. Topology

WCN0 enumerates two child PDOs while CONN is started:

| Hardware ID | Functions | Stock equivalent |
|---|---|---|
| `MTK\MT6789_GNSS` | 2 (GPS L1), 6 (GPS L5) | `/dev/stpgps`, `/dev/stpgps2`, `/dev/gps_emi` (`gps_drv_stp.ko`) |
| `MTK\MT6789_FM` | 1 (FM) | the WMT/STP half of `fmradio_drv_mt6631_6635.ko` |

- The function drivers install on these IDs. `MtkGnss.inf` already matches
  `MTK\MT6789_GNSS`.
- No ACPI device and no device interface GUID are needed. Clients reach the
  supplier through their local I/O target. Each client opens it by file
  (`WdfIoTargetOpenLocalTargetByFile`), so every request carries the
  client's own file object. Sessions are bound to that file object and are
  never shared across handles.
- Each PDO reports a compatible ID `MTK\MT6789_CONN_RADIO`. Bus and
  instance IDs are the supplier's choice.
- Each PDO is surprise-removed when WCN0 stops CONN for good, for example on
  removal or a failed start.

## 2. Numbering

`Function` in every request is the STP channel, which is also the value in
the WMT FUNC_CTRL command. These are stock values (`stp_exp.h`,
`wmt_core.c`):

- FM is 1.
- GPS is 2.
- GPS L5 is 6.

The host WMT driver type is the same number for FM (`WMTDRV_TYPE_FM` = 1)
and GPS (`WMTDRV_TYPE_GPS` = 2). For L5 it is `WMTDRV_TYPE_GPSL5` = 11
(`wmt_exp.h`, stock `wmt_drv.ko`). The supplier maps function 6 to driver
type 11 internally.

## 3. Requests

All requests arrive at PASSIVE_LEVEL from a UMDF host. Every structure
starts with a size or handle field, and the supplier checks:

- input and output lengths exactly;
- `Version == MTK_RADIO_IO_VERSION`;
- that the function belongs to the PDO.

A request that fails these checks completes with `STATUS_INVALID_PARAMETER`
and has no side effects.

| IOCTL | Input | Output | Pends | Stock |
|---|---|---|---|---|
| `QUERY_INFO` | none | `MTK_RADIO_INFO` | no | `COMBO_IOC_GPS_HWVER`, `_IC_HW_VERSION`, `_IC_FW_VERSION`, `_RTC_FLAG`, `_CO_CLOCK_FLAG`, `_D1_EFUSE_GET`, `_GET_GPS_LNA_PIN`, `_WMT_STATUS`; FM `mtk_wcn_wmt_chipid_query`, `mtk_wcn_wmt_ic_info_get` |
| `OPEN` | `MTK_RADIO_OPEN_PARAM` | `MTK_RADIO_SESSION` | up to `OPEN_TIMEOUT_MS` | `GPS_open`, FM power-up |
| `CLOSE` | `MTK_RADIO_HANDLE` | none | up to `CLOSE_TIMEOUT_MS` | `GPS_close`, FM power-down |
| `WRITE` | `MTK_RADIO_WRITE_HEADER` + data | `ULONG` bytes accepted | up to `WRITE_TIMEOUT_MS` | `GPS_write` (`mtk_wcn_stp_send_data`) |
| `READ` | `MTK_RADIO_HANDLE` | data (direct) | until data, cancel or reset | `GPS_read` (`mtk_wcn_stp_receive_data`) |
| `WAIT_EVENT` | `ULONG` size | `MTK_RADIO_EVENT` | until an event or cancel | `gps_cdev_rst_cb`, FM WMT message callback |
| `MCU_COMMAND` | `MTK_RADIO_MCU_REQUEST` | `MTK_RADIO_MCU_REPLY` | up to `MCU_TIMEOUT_MS` | `COMBO_IOC_GPS_FWCTL` (`mtk_wmt_gps_mcu_ctrl`) |
| `SET_SUSPEND` | `MTK_RADIO_SUSPEND_PARAM` | none | short | `COMBO_IOC_GPS_HW_SUSPEND` / `_RESUME` (`mtk_wmt_gps_l1/l5_suspend_ctrl`) |
| `SET_LNA` | `MTK_RADIO_LNA_PARAM` | none | no | `COMBO_IOC_GPS_CTRL_L5_LNA` |
| `EMI_INIT` | none | `MTK_RADIO_EMI_INFO` | short | `/dev/gps_emi` `IOCTL_EMI_MEMORY_INIT`, `IOCTL_ADC_CAPTURE_ADDR_GET` |
| `EMI_READ` | `MTK_RADIO_EMI_READ_PARAM` | data (direct) | no | `/dev/gps_emi` read (ADC capture) |
| `TRIGGER_ASSERT` | `MTK_RADIO_HANDLE` | none | no | `COMBO_IOC_TRIGGER_WMT_ASSERT` |

### 3.1 OPEN and CLOSE

OPEN does exactly what stock function-on does for that function, then binds
the STP channel to the calling file object.

OPEN returns `MTK_RADIO_HANDLE.Session`, a nonzero value unique for every
OPEN on the PDO. Every later request carries Function, Session and
Generation:

- A Session that is not the current open of that Function by this file
  object fails with `STATUS_INVALID_HANDLE` and has no effect.
- A matching Session with an old Generation fails with
  `STATUS_CONNECTION_RESET`. The only exception is CLOSE.

- **GPS (2):**
  - When `co_clock_flag` is set and `wmt_gps_lna_enable` is 0
    (`WMT_SOC.cfg`: 1 and 0), take the shared VCN28 reference
    (`mtk_wcn_consys_hw_vcn28_ctrl`, stock `GPS_PALDO`).
  - Unless L5 already did it, run GPS pre-on:
    - `WMT_CTRL_GPS_SYNC_SET` (GPS_SYNC pin to mux);
    - GSYNC `ic_pin_ctrl`;
    - `WMT_CTRL_GPS_LNA_SET` (host LNA pin high).
  - Set the L1 LNA pin to its DSP-controlled state: the DT pinctrl state of
    GPIO25 (`gps_lna_pin_ctrl` link 0, true).
  - Send WMT FUNC_CTRL (`01 06 02 00 02 01`).
- **GPS L5 (6):** the same steps, using link 1 for the LNA (GPIO26) and
  FUNC_CTRL id 6.
- **FM (1):**
  - Run FM pre-on (`WMT_CTRL_FM_LNA_SET`). The stock DT defines no FM LNA pin,
    so this is expected to do nothing; the supplier confirms.
  - Take the shared VCN28 reference when `co_clock_flag` is set.
  - Send FUNC_CTRL id 1.

VCN28 is reference-counted across FM, GPS and GPS L5, as in stock
`gGpsFmState`. CLOSE reverses OPEN in stock order: FUNC_CTRL off, pre-off,
LNA off, then the VCN28 reference.

OPEN fails with:

- `STATUS_SHARING_VIOLATION` if another file object holds the function;
- `STATUS_DEVICE_NOT_READY` while State is not READY;
- `STATUS_IO_TIMEOUT` if WMT did not answer within `OPEN_TIMEOUT_MS`.

On any OPEN failure the supplier has already undone the partial steps.
CLOSE matches on Function and Session and ignores Generation, so a session
opened before a reset still closes. A CLOSE that carries an earlier Session
never closes a newer open. It fails with `STATUS_INVALID_HANDLE` and has
no effect.

File-object cleanup closes every function that file object still holds.
While a function is open, WCN0 keeps CONN in D0. This replaces the stock
GPS wakelock ioctls.

### 3.2 WRITE

- WRITE sends one STP payload of 1..`MaxWrite` bytes on the function's
  channel. `MaxWrite` comes from QUERY_INFO and OPEN, is never above
  `MTK_RADIO_MAX_WRITE`, and is 1996 (one STP frame) in supplier version 1.
  Clients split larger buffers into consecutive WRITEs.
- When STP has no window, stock returns `-ENOSPC`. Here the supplier waits up
  to `WRITE_TIMEOUT_MS` for window and then fails with `STATUS_DEVICE_BUSY`.
  The client retries with bounded backoff.
- Writes on one channel complete in submission order. FM, GPS and Bluetooth
  share the full-mode STP ACK window. The transport alternates eligible
  Bluetooth and radio traffic and rotates through the radio channels.

### 3.3 READ

- READ completes with the bytes the STP RX queue holds for the channel, at
  most the output length and at most `MTK_RADIO_MAX_READ`.
- With nothing queued, the request pends in a per-channel queue. The STP
  event callback for that channel completes it. The callback may run at
  DISPATCH_LEVEL; completing from there is allowed.
- One READ may be pending per channel. A second one fails with
  `STATUS_DEVICE_BUSY`.
- READ is cancellable (`STATUS_CANCELLED`) and must be cancel-safe.
- READ presents a byte stream. An exhausted per-channel receive buffer
  fails that channel with `STATUS_DATA_OVERRUN` until CLOSE and OPEN.
  Other channels keep using the shared ACK window.

### 3.4 Transport start and reset

Before the first successful BTIF attach, QUERY_INFO returns generation 0,
state RESETTING and an empty function mask. The first attach sets generation
1 and queues RESET_END, including on a PDO whose function mask is empty.
A new file object starts at the current event sequence. A client that opens
after the first attach reads the current state, generation and function mask
with QUERY_INFO, then uses WAIT_EVENT for changes. Check State and Functions
before opening a channel.

When WMT starts a reset (stock `WMTRSTMSG_RESET_START`), the supplier:

1. sets State to RESETTING;
2. completes every pending READ with `STATUS_CONNECTION_RESET`;
3. completes pending WAIT_EVENT with `RESET_START`;
4. from then on fails WRITE, READ, MCU_COMMAND, SET_SUSPEND and SET_LNA with
   `STATUS_CONNECTION_RESET`.

On `RESET_END` the supplier:

1. increments Generation;
2. sets State to READY;
3. reports `RESET_END` with the new Generation.

Open functions are not reopened automatically. The client CLOSEs the old
handle and OPENs again, which is what stock mnld does when it restarts the
DSP boot.

On `RESET_END_FAIL` the supplier reports `RESET_FAIL` and State becomes
FAILED. OPEN then fails until a later reset succeeds.

Before CONN leaves D0 or a PDO is removed, the supplier:

1. reports `STOPPING`;
2. completes pending requests with `STATUS_CONNECTION_RESET`;
3. turns open functions off itself.

Events are queued per PDO, with no loss up to 16 events; after that only the
newest of each type is kept. Sequence numbers let the client detect gaps.

### 3.5 MCU, suspend, LNA, EMI

- **MCU_COMMAND** passes `Tx` to `mtk_wmt_gps_mcu_ctrl` and returns `Rx`
  together with WMT's status. It is only valid while GPS or GPS L5 is open.
- **SET_SUSPEND** maps to `mtk_wmt_gps_l1_suspend_ctrl` (handle function 2)
  or `mtk_wmt_gps_l5_suspend_ctrl` (handle function 6), with stock event
  re-registration.
- **SET_LNA** is only for function 6.
- **EMI_INIT:**
  - Sets EMI MPU region 29 over `consys EMI + 0x400000`, size `0xFFFFF`, with
    domain 0 (AP) and domain 2 (CONN) unprotected. This is stock
    `gps_emi_mpu_set_region_protection`.
  - Returns stock status 1 and the low 32 bits of the physical base. That is
    the value stock `IOCTL_ADC_CAPTURE_ADDR_GET` returns, which the engine
    passes to the DSP.
  - Repeated calls are idempotent.
- **EMI_READ** copies from the mapped window. It exists for the stock ADC
  capture diagnostic only.
- The stock NVRAM file and memory ioctls do nothing and are not carried.

## 4. Supplier rules

- PDO queues are parallel. OPEN, CLOSE, MCU_COMMAND and SET_SUSPEND for one
  PDO are serialized internally, because WMT itself is serialized.
- No request pends past its stated deadline, except READ and WAIT_EVENT.
  Both of those are cancellable and are completed by reset or STOPPING.
- The STP event callback is the only place that takes data off the RX path.
  It does not call back into the client synchronously.
- The supplier owns VCN28, the GPS_SYNC and LNA pins and the EMI MPU. Clients
  never touch GPIO, PMIC or EMI.

## 5. Client rules

- Each client opens its local I/O target by file and sends every request
  on that target. A client never reuses a Session after its CLOSE.
- **Rollout order.** The supplier rolls out in three steps:
  1. common transport and sessions;
  2. FM and GPS L1;
  3. GPS L5 and diagnostics.
  Clients read `MTK_RADIO_INFO.Functions` and work with what it offers. In
  particular, GNSS runs L1 only when bit 6 is clear or OPEN of function 6
  fails, and FM never depends on GPS.
- Clients use only these IOCTLs and never assume a payload format from the
  supplier. GNSS frames come from the stock DSP and MNL; FM frames come from
  the FM firmware protocol.
- Every client wait is bounded except the pending READ and WAIT_EVENT. On
  `STATUS_CONNECTION_RESET` the client stops its engine, CLOSEs and waits for
  `RESET_END` before it reopens.
- A client keeps at most one READ and one WAIT_EVENT pending per channel.

## 6. Not part of this interface

- **FM audio:** from the CONN I2S into the AFE. MtkAudio owns it.
- **GNSS data path:** the GNSS position data and the Windows GNSS DDI live
  in MtkGnss.
- **FM tuner protocol:** the FM tuning protocol lives in MtkFm.
