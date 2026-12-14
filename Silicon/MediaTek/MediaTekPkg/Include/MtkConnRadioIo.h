// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_CONN_RADIO_IO_H
#define MTK_CONN_RADIO_IO_H

/*
 * Radio function channel I/O between the CONN owner and the GNSS and FM
 * function drivers. The contract is described in
 * Platforms/Teclast/t70proPkg/Docs/CONN-RADIO-CLIENT-INTERFACE.md.
 *
 * The supplier is the CONN bus owner (WCN0). It enumerates one
 * child PDO per client and handles these IOCTLs on that PDO:
 *   MTK\MT6789_GNSS  functions MTK_RADIO_FUNCTION_GPS and _GPS_L5
 *   MTK\MT6789_FM    function  MTK_RADIO_FUNCTION_FM
 * Clients are UMDF 2 function drivers and send the requests to their default
 * I/O target opened by file (WdfIoTargetOpenLocalTargetByFile): every
 * request carries that file object, and sessions never cross file objects.
 * The header builds in kernel and user mode; include <ntddk.h> or
 * <windows.h> plus <winioctl.h> first.
 */

/* Function = STP channel = WMT FUNC_CTRL id. The host WMT driver type is
 * the same for FM (1) and GPS (2) but 11 (WMTDRV_TYPE_GPSL5) for L5. */
#define MTK_RADIO_FUNCTION_FM      1U
#define MTK_RADIO_FUNCTION_GPS     2U
#define MTK_RADIO_FUNCTION_GPS_L5  6U

#define MTK_RADIO_IO_VERSION 1U
#define MTK_RADIO_MAX_WRITE 2048U      /* ceiling (stock STP_GPS_BUFFER_SIZE);
                                         clients obey MaxWrite from QUERY_INFO/OPEN
                                         and split larger writes */
#define MTK_RADIO_V1_MAX_WRITE 1996U   /* one STP frame in supplier version 1 */
#define MTK_RADIO_MAX_READ 16384U      /* stock MTKSTP_BUFFER_SIZE (RX queue) */
#define MTK_RADIO_MCU_MAX 128U         /* stock GPS_FWCTL_BUF_MAX */
#define MTK_RADIO_EMI_READ_MAX 0x50000U /* stock GPS_ADC_CAPTURE_BUFF_SIZE */

/* Supplier deadlines; a request never pends longer unless stated. */
#define MTK_RADIO_OPEN_TIMEOUT_MS 6000U
#define MTK_RADIO_CLOSE_TIMEOUT_MS 3000U
#define MTK_RADIO_WRITE_TIMEOUT_MS 1000U
#define MTK_RADIO_MCU_TIMEOUT_MS 1000U

#define MTK_RADIO_CTL(n, m, a) CTL_CODE(FILE_DEVICE_UNKNOWN, 0xA00 + (n), (m), (a))
#define IOCTL_MTK_RADIO_QUERY_INFO  MTK_RADIO_CTL(0, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_MTK_RADIO_OPEN        MTK_RADIO_CTL(1, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOCTL_MTK_RADIO_CLOSE       MTK_RADIO_CTL(2, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOCTL_MTK_RADIO_WRITE       MTK_RADIO_CTL(3, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_MTK_RADIO_READ        MTK_RADIO_CTL(4, METHOD_OUT_DIRECT, FILE_READ_DATA)
#define IOCTL_MTK_RADIO_WAIT_EVENT  MTK_RADIO_CTL(5, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_MTK_RADIO_MCU_COMMAND MTK_RADIO_CTL(6, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOCTL_MTK_RADIO_SET_SUSPEND MTK_RADIO_CTL(7, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_MTK_RADIO_SET_LNA     MTK_RADIO_CTL(8, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_MTK_RADIO_EMI_INIT    MTK_RADIO_CTL(9, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOCTL_MTK_RADIO_EMI_READ    MTK_RADIO_CTL(10, METHOD_OUT_DIRECT, FILE_READ_DATA)
#define IOCTL_MTK_RADIO_TRIGGER_ASSERT MTK_RADIO_CTL(11, METHOD_BUFFERED, FILE_WRITE_DATA)

/* MTK_RADIO_INFO.State */
#define MTK_RADIO_STATE_READY 1U       /* CONN started, functions may open */
#define MTK_RADIO_STATE_RESETTING 2U   /* WMT reset in progress */
#define MTK_RADIO_STATE_FAILED 3U      /* last reset or start failed */

/* MTK_RADIO_INFO.Flags */
#define MTK_RADIO_INFO_CO_CLOCK 0x1U   /* wmt_plat_soc_co_clock_flag_get() != 0 */
#define MTK_RADIO_INFO_RTC_LOW_POWER 0x2U /* stock COMBO_IOC_RTC_FLAG */
#define MTK_RADIO_INFO_EFUSE_VALID 0x4U

typedef struct {
    ULONG Size;            /* sizeof(MTK_RADIO_INFO) */
    ULONG Version;         /* MTK_RADIO_IO_VERSION */
    ULONG State;           /* MTK_RADIO_STATE_* */
    ULONG Functions;       /* bit n set: function n can be opened on this PDO */
    ULONG Flags;           /* MTK_RADIO_INFO_* */
    ULONG ChipId;          /* mtk_wcn_wmt_chipid_query(): 0x6789 */
    ULONG AdieId;          /* 0x6631 or 0x6635 */
    ULONG HwVersionSymbol; /* stock COMBO_IOC_GPS_HWVER: mtk_wcn_wmt_hwver_get() */
    ULONG IcHwVersion;     /* stock COMBO_IOC_GPS_IC_HW_VERSION: WMTCHIN_HWVER */
    ULONG IcFwVersion;     /* stock COMBO_IOC_GPS_IC_FW_VERSION: WMTCHIN_FWVER */
    ULONG CoClockFlag;     /* raw co_clock_flag (WMT_SOC.cfg co_clock_flag) */
    ULONG EfuseD1;         /* stock COMBO_IOC_D1_EFUSE_GET value */
    ULONG GpsLnaPin;       /* stock COMBO_IOC_GET_GPS_LNA_PIN, 0xffffffff if none */
    ULONG MaxWrite;        /* <= MTK_RADIO_MAX_WRITE; 1996 in version 1 */
    ULONG MaxRead;         /* MTK_RADIO_MAX_READ */
    ULONG Reserved;
    ULONGLONG Generation;  /* zero before the first online transport; increases on each attach */
} MTK_RADIO_INFO;

typedef struct {
    ULONG Size;            /* sizeof(MTK_RADIO_OPEN_PARAM) */
    ULONG Version;         /* MTK_RADIO_IO_VERSION */
    ULONG Function;        /* MTK_RADIO_FUNCTION_* */
    ULONG Reserved;
} MTK_RADIO_OPEN_PARAM;

/* Identifies an open channel in every later request. */
typedef struct {
    ULONG Function;
    ULONG Session;         /* nonzero, unique per OPEN on this PDO, from OPEN */
    ULONGLONG Generation;  /* MTK_RADIO_INFO.Generation when the open succeeded */
} MTK_RADIO_HANDLE;

typedef struct {
    MTK_RADIO_HANDLE Handle;
    ULONG MaxWrite;
    ULONG MaxRead;
} MTK_RADIO_SESSION;

/* IOCTL_MTK_RADIO_WRITE input: header followed by Length payload bytes. */
typedef struct {
    MTK_RADIO_HANDLE Handle;
    ULONG Length;          /* 1..MTK_RADIO_SESSION.MaxWrite */
    ULONG Reserved;
    /* UCHAR Data[Length]; */
} MTK_RADIO_WRITE_HEADER;

/* IOCTL_MTK_RADIO_WAIT_EVENT output. */
#define MTK_RADIO_EVENT_RESET_START 1U
#define MTK_RADIO_EVENT_RESET_END 2U
#define MTK_RADIO_EVENT_RESET_FAIL 3U
#define MTK_RADIO_EVENT_STOPPING 4U   /* CONN leaves D0 or the PDO is removed */
typedef struct {
    ULONG Size;
    ULONG Type;            /* MTK_RADIO_EVENT_* */
    ULONGLONG Generation;  /* generation after the event */
    ULONGLONG Sequence;    /* per-PDO event counter, starts at 1 */
} MTK_RADIO_EVENT;

/* Stock GPS_fwctl: WMT GPS MCU command (mtk_wmt_gps_mcu_ctrl). */
typedef struct {
    MTK_RADIO_HANDLE Handle;
    ULONG TxLength;        /* 1..MTK_RADIO_MCU_MAX */
    ULONG RxMax;           /* 0..MTK_RADIO_MCU_MAX */
    UCHAR Tx[MTK_RADIO_MCU_MAX];
} MTK_RADIO_MCU_REQUEST;
typedef struct {
    ULONG RxLength;
    LONG WmtStatus;        /* mtk_wmt_gps_mcu_ctrl() return value */
    UCHAR Rx[MTK_RADIO_MCU_MAX];
} MTK_RADIO_MCU_REPLY;

/* Stock COMBO_IOC_GPS_HW_SUSPEND/RESUME (mode = L1 or L5 link). */
typedef struct {
    MTK_RADIO_HANDLE Handle;  /* GPS or GPS_L5 */
    ULONG Suspend;            /* 1 suspend, 0 resume */
    ULONG Reserved;
} MTK_RADIO_SUSPEND_PARAM;

/* Stock COMBO_IOC_GPS_CTRL_L5_LNA (gps_lna_pin_ctrl link 1). */
typedef struct {
    MTK_RADIO_HANDLE Handle;  /* GPS_L5 */
    ULONG On;
    ULONG Reserved;
} MTK_RADIO_LNA_PARAM;

/* Stock /dev/gps_emi IOCTL_EMI_MEMORY_INIT and IOCTL_ADC_CAPTURE_ADDR_GET. */
typedef struct {
    ULONG Size;
    ULONG Status;          /* stock mtk_wcn_consys_gps_emi_init() result: 1 ok */
    ULONG AdcCaptureAddress; /* low 32 bits of the GPS EMI physical base */
    ULONG WindowBytes;     /* 0xFFFFF on MT6789 */
} MTK_RADIO_EMI_INFO;
typedef struct {
    MTK_RADIO_HANDLE Handle;  /* GPS */
    ULONG Offset;
    ULONG Length;             /* 1..MTK_RADIO_EMI_READ_MAX */
} MTK_RADIO_EMI_READ_PARAM;

C_ASSERT(sizeof(MTK_RADIO_INFO) == 72);
C_ASSERT(sizeof(MTK_RADIO_OPEN_PARAM) == 16);
C_ASSERT(sizeof(MTK_RADIO_HANDLE) == 16);
C_ASSERT(sizeof(MTK_RADIO_SESSION) == 24);
C_ASSERT(sizeof(MTK_RADIO_WRITE_HEADER) == 24);
C_ASSERT(sizeof(MTK_RADIO_EVENT) == 24);
C_ASSERT(sizeof(MTK_RADIO_MCU_REQUEST) == 152);
C_ASSERT(sizeof(MTK_RADIO_MCU_REPLY) == 136);
C_ASSERT(sizeof(MTK_RADIO_SUSPEND_PARAM) == 24);
C_ASSERT(sizeof(MTK_RADIO_LNA_PARAM) == 24);
C_ASSERT(sizeof(MTK_RADIO_EMI_INFO) == 16);
C_ASSERT(sizeof(MTK_RADIO_EMI_READ_PARAM) == 24);

#endif
