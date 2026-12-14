/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_UFS_LINK_POWER_MODE_H_
#define MTK_UFS_LINK_POWER_MODE_H_
#include <stdint.h>

/* The link power mode change after link startup, shared by the UEFI cold
 * host (UfsCoreLib/MtkUfsPlatform.c) and the runtime PRM restore
 * (UfsPowerLib/MtkUfsPowerCore.c). Link startup leaves PWM-G1, one lane,
 * SLOWAUTO; this moves the link to FAST HS.
 * Linux 6.12: ufshcd_get_max_pwr_mode (drivers/ufs/core/ufshcd.c:4655-4716),
 * the MediaTek PRE_CHANGE ufs_mtk_pre_pwr_change (MT6789 kernel_device_modules-6.12
 * drivers/ufs/ufs-mediatek.c:1803-1910), ufshcd_change_power_mode
 * (ufshcd.c:4719-4800) and ufshcd_uic_pwr_ctrl (ufshcd.c:4371-4440).
 * Stock LK (t70pro-lk stock/text): f_03c674 and f_03c1f8, called from
 * 03db5c.S:857. */

/* include/ufs/unipro.h:115-163 */
#define MTK_UFS_PA_ACTIVETXDATALANES     0x1560U
#define MTK_UFS_PA_CONNECTEDTXDATALANES  0x1561U
#define MTK_UFS_PA_TXGEAR                0x1568U
#define MTK_UFS_PA_TXTERMINATION         0x1569U
#define MTK_UFS_PA_HSSERIES              0x156AU
#define MTK_UFS_PA_PWRMODE               0x1571U
#define MTK_UFS_PA_ACTIVERXDATALANES     0x1580U
#define MTK_UFS_PA_CONNECTEDRXDATALANES  0x1581U
#define MTK_UFS_PA_RXGEAR                0x1583U
#define MTK_UFS_PA_RXTERMINATION         0x1584U
#define MTK_UFS_PA_MAXRXHSGEAR           0x1587U
#define MTK_UFS_PA_TXHSADAPTTYPE         0x15D4U
/* unipro.h:168, :197, :210 */
#define MTK_UFS_PA_NO_ADAPT              3U
#define MTK_UFS_PA_FAST_MODE             1U
#define MTK_UFS_PA_HS_MODE_B             2U

/* include/ufs/ufshci.h: IS.UE and IS.UPMS (:178, :180), HCS.UPMCRS and
 * PWR_LOCAL (:218, :226), UECPA..UECDME (:36-40), UECDL error and PA_INIT
 * (:245, :251). */
#define MTK_UFS_REG_IS                   0x20U
#define MTK_UFS_REG_UECPA                0x38U
#define MTK_UFS_IS_UIC_ERROR             0x00000004U
#define MTK_UFS_IS_POWER_MODE            0x00000010U
#define MTK_UFS_UPMCRS_SHIFT             8U
#define MTK_UFS_UPMCRS_PWR_LOCAL         1U
#define MTK_UFS_UECDL_ERROR              0x80000000U
#define MTK_UFS_UECDL_PA_INIT            0x00002000U

/* uic_cmd_timeout default (ufshcd.c:58); the stock LK waits 499,900 us
 * (03c1f8.S:210-213). */
#define MTK_UFS_POWER_MODE_TIMEOUT_US    500000U
/* Host limits: two lanes (ufshcd_init_host_params, drivers/ufs/host/
 * ufshcd-pltfrm.c:433-449). The gear stops at G3 as in the stock LK
 * (03c674.S:18-27): from G4 Linux needs PA_INITIAL_ADAPT
 * (ufs-mediatek.c:1893-1898), which this sequence does not program. */
#define MTK_UFS_HOST_LANES               2U
#define MTK_UFS_HOST_HS_GEAR             3U

/* Last step a power mode change reached. */
typedef enum {
  MtkUfsPowerModeNotRun = 0,
  /* PA_Connected{Rx,Tx}DataLanes, local and peer PA_MaxRxHSGear. */
  MtkUfsPowerModeCapabilities,
  /* Gear, lanes, termination, series and the UniPro timeouts. */
  MtkUfsPowerModeAttributes,
  /* DME_SET PA_PWRMODE. */
  MtkUfsPowerModeRequest,
  /* IS.UPMS, then HCS.UPMCRS and the UIC error codes. */
  MtkUfsPowerModeCompletion,
  MtkUfsPowerModeDone
} MTK_UFS_POWER_MODE_STEP;

typedef struct {
  uint16_t Attribute;
  uint32_t Value;
} MTK_UFS_DME_WRITE;

/* The ordered DME_SET list of the change:
 *  0     PA_TxHsAdaptType = PA_NO_ADAPT, the MediaTek PRE_CHANGE write
 *        (ufshcd_dme_configure_adapt, ufshcd.c:4163-4176; LK 03c674.S:136-150).
 *        Linux goes on when it fails (ufshcd_config_pwr_mode, ufshcd.c:4820-4823).
 *  1-7   ufshcd_change_power_mode order (ufshcd.c:4743-4766): RX gear, lanes,
 *        termination, TX gear, lanes, termination, series; termination is on
 *        for FAST. LK 03c1f8.S:141-192 with its table r_0b0b14.
 *  8-16  PA_PWRModeUserData0..5 and DME_Local{FC0,TC0,AFC0} defaults
 *        (ufshcd.c:4769-4787, unipro.h:184-193; LK 03c674.S:47-92,
 *        03c1f8.S:20-52).
 *  17    PA_PWRMODE, FAST in both directions (ufshcd.c:4790-4791;
 *        LK 03c1f8.S:194-228). */
#define MTK_UFS_POWER_MODE_WRITES        18U
#define MTK_UFS_POWER_MODE_ADAPT_WRITE   0U
#define MTK_UFS_POWER_MODE_REQUEST_WRITE 17U

static inline void MtkUfsPowerModeWrite(MTK_UFS_DME_WRITE *Write, uint16_t Attribute, uint32_t Value)
{
  Write->Attribute = Attribute;
  Write->Value = Value;
}

/* ufshcd_negotiate_pwr_params (drivers/ufs/host/ufshcd-pltfrm.c:346-430) with
 * the MediaTek host parameters (ufs-mediatek.c:1811-1824): the smaller of the
 * host's and the device's PA_MaxRxHSGear (at most G3), min(connected, 2)
 * lanes, series B. The tablet DT has no mediatek,ufs-pmc-via-fastauto
 * (ufs-mediatek.c:796-797), so there is no HS-G1 FASTAUTO step; the stock LK
 * also skips it below UniPro 1.8 (03c674.S:105-131).
 * Returns 0 without a lane or an HS gear: the caller keeps the startup mode. */
static inline int MtkUfsPowerModePlan(uint32_t RxLanes, uint32_t TxLanes, uint32_t HostGear,
                                      uint32_t DeviceGear, MTK_UFS_DME_WRITE Writes[MTK_UFS_POWER_MODE_WRITES])
{
  uint32_t Gear, Rx, Tx;
  if (RxLanes == 0U || TxLanes == 0U || HostGear == 0U || DeviceGear == 0U) return 0;
  Gear = HostGear < DeviceGear ? HostGear : DeviceGear;
  if (Gear > MTK_UFS_HOST_HS_GEAR) Gear = MTK_UFS_HOST_HS_GEAR;
  Rx = RxLanes < MTK_UFS_HOST_LANES ? RxLanes : MTK_UFS_HOST_LANES;
  Tx = TxLanes < MTK_UFS_HOST_LANES ? TxLanes : MTK_UFS_HOST_LANES;
  MtkUfsPowerModeWrite(&Writes[0], MTK_UFS_PA_TXHSADAPTTYPE, MTK_UFS_PA_NO_ADAPT);
  MtkUfsPowerModeWrite(&Writes[1], MTK_UFS_PA_RXGEAR, Gear);
  MtkUfsPowerModeWrite(&Writes[2], MTK_UFS_PA_ACTIVERXDATALANES, Rx);
  MtkUfsPowerModeWrite(&Writes[3], MTK_UFS_PA_RXTERMINATION, 1U);
  MtkUfsPowerModeWrite(&Writes[4], MTK_UFS_PA_TXGEAR, Gear);
  MtkUfsPowerModeWrite(&Writes[5], MTK_UFS_PA_ACTIVETXDATALANES, Tx);
  MtkUfsPowerModeWrite(&Writes[6], MTK_UFS_PA_TXTERMINATION, 1U);
  MtkUfsPowerModeWrite(&Writes[7], MTK_UFS_PA_HSSERIES, MTK_UFS_PA_HS_MODE_B);
  MtkUfsPowerModeWrite(&Writes[8], 0x15B0U, 8191U);   /* DL_FC0ProtectionTimeOutVal */
  MtkUfsPowerModeWrite(&Writes[9], 0x15B1U, 65535U);  /* DL_TC0ReplayTimeOutVal */
  MtkUfsPowerModeWrite(&Writes[10], 0x15B2U, 32767U); /* DL_AFC0ReqTimeOutVal */
  MtkUfsPowerModeWrite(&Writes[11], 0x15B3U, 8191U);  /* DL_FC1ProtectionTimeOutVal */
  MtkUfsPowerModeWrite(&Writes[12], 0x15B4U, 65535U); /* DL_TC1ReplayTimeOutVal */
  MtkUfsPowerModeWrite(&Writes[13], 0x15B5U, 32767U); /* DL_AFC1ReqTimeOutVal */
  MtkUfsPowerModeWrite(&Writes[14], 0xD041U, 8191U);  /* DME_LocalFC0ProtectionTimeOutVal */
  MtkUfsPowerModeWrite(&Writes[15], 0xD042U, 65535U); /* DME_LocalTC0ReplayTimeOutVal */
  MtkUfsPowerModeWrite(&Writes[16], 0xD043U, 32767U); /* DME_LocalAFC0ReqTimeOutVal */
  MtkUfsPowerModeWrite(&Writes[17], MTK_UFS_PA_PWRMODE, (MTK_UFS_PA_FAST_MODE << 4) | MTK_UFS_PA_FAST_MODE);
  return 1;
}

/* ufshcd_update_uic_error (ufshcd.c:6978-7060) and the error handler's reset
 * rule: behind IS.UE only a data link PA_INIT error needs a host reset. PHY
 * lane errors and LINERESET are logged, NL/TL/DME errors are retried. */
static inline int MtkUfsUicErrorNeedsReset(uint32_t Uecdl)
{
  return (Uecdl & MTK_UFS_UECDL_ERROR) != 0U && (Uecdl & MTK_UFS_UECDL_PA_INIT) != 0U;
}
#endif
