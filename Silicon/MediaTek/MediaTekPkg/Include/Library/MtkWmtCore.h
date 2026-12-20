// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_WMT_CORE_H
#define MTK_WMT_CORE_H
/* The WMT owner of the MT6789 CONN chip, ported from the wmt_drv module this
 * tablet runs (vendor/mediatek/kernel_modules/connectivity/common/common_main:
 * core/wmt_core.c, core/wmt_ctrl.c, core/wmt_func.c, core/wmt_lib.c,
 * core/wmt_ic_soc.c). One owner powers the chip, runs the STP and WMT start,
 * keeps one state per function and powers the chip off when every function
 * is off. Bluetooth and Wi-Fi are clients that ask for function on and off.
 *
 * Pure logic over a callback table. Linux runs these operations one at a time
 * on its wmtd thread; the caller here serializes them the same way. Return
 * values are the Linux ones so a log line maps to the source. */
#include <stdint.h>

/* ENUM_WMTDRV_TYPE_T, common_main/include/wmt_exp.h:107-121. */
#define MTK_WMT_DRV_BT 0U
#define MTK_WMT_DRV_FM 1U
#define MTK_WMT_DRV_GPS 2U
#define MTK_WMT_DRV_WIFI 3U
#define MTK_WMT_DRV_WMT 4U
#define MTK_WMT_DRV_ANT 5U
#define MTK_WMT_DRV_STP 6U
#define MTK_WMT_DRV_SDIO1 7U
#define MTK_WMT_DRV_SDIO2 8U
#define MTK_WMT_DRV_LPBK 9U
#define MTK_WMT_DRV_COREDUMP 10U
#define MTK_WMT_DRV_GPSL5 11U
#define MTK_WMT_DRV_MAX 12U

/* ENUM_DRV_STS, core/include/wmt_core.h:313-316. */
#define MTK_WMT_STS_POWER_OFF 0U
#define MTK_WMT_STS_POWER_ON 1U
#define MTK_WMT_STS_FUNC_ON 2U

/* WMT_ERRCODE_TYPE, common_main/include/wmt_plat.h:233-273; returned negated. */
#define MTK_WMT_ERR_ALREADY_ON 1
#define MTK_WMT_ERR_ALREADY_OFF 2
#define MTK_WMT_ERR_READYTO_OFF 3
#define MTK_WMT_ERR_EMI_NOT_READY 4
#define MTK_WMT_ERR_OPEN_STP_FAIL 11
#define MTK_WMT_ERR_STP_CONFIG_FAIL 13
#define MTK_WMT_ERR_HW_CHECK_FAIL 14
#define MTK_WMT_ERR_VER_CHECK_FAIL 15
#define MTK_WMT_ERR_CHIPID_NOT_SUPPORT 16
#define MTK_WMT_ERR_NULL_FUNC_POINTER 17
#define MTK_WMT_ERR_ADIE_NOT_EXIST 20
#define MTK_WMT_ERR_INIT_FM_MODE_FAIL 27
#define MTK_WMT_ERR_CALIBRATION_FAIL 36

/* WMT_STP_CONF_*, core/include/wmt_core.h:419-421. */
#define MTK_WMT_STP_CONF_EN 0U
#define MTK_WMT_STP_CONF_RDY 1U
#define MTK_WMT_STP_CONF_MODE 2U
/* MTKSTP_BTIF_FULL_MODE / MTKSTP_BTIF_MAND_MODE, core/include/stp_core.h:102-103. */
#define MTK_WMT_STP_MODE_BTIF_FULL 4U
#define MTK_WMT_STP_MODE_BTIF_MAND 8U

/* WMT_SOC_PALDO_TYPE and state, common_main/include/wmt_plat.h:184-199. */
#define MTK_WMT_PALDO_BT 0U
#define MTK_WMT_PALDO_WIFI 1U
#define MTK_WMT_PALDO_FM 2U
#define MTK_WMT_PALDO_GPS 3U
#define MTK_WMT_PALDO_EFUSE 6U
#define MTK_WMT_PALDO_OFF 0U
#define MTK_WMT_PALDO_ON 1U

/* ENUM_WMTRSTMSG_TYPE_T, wmt_exp.h:265-271; WMTMSG_TYPE_RESET, wmt_exp.h:154-161. */
#define MTK_WMT_RSTMSG_RESET_START 0U
#define MTK_WMT_RSTMSG_RESET_END 1U
#define MTK_WMT_RSTMSG_RESET_END_FAIL 2U
/* ENUM_WMTRSTSRC_TYPE_T, core/include/wmt_lib.h:150-156. */
#define MTK_WMT_RSTSRC_BT 0U
#define MTK_WMT_RSTSRC_FM 1U
#define MTK_WMT_RSTSRC_GPS 2U
#define MTK_WMT_RSTSRC_WIFI 3U
#define MTK_WMT_RSTSRC_STP 4U
/* ENUM_WMTRSTRET_TYPE_T, core/include/wmt_lib.h:57-61. */
#define MTK_WMT_RSTRET_SUCCESS 0
#define MTK_WMT_RSTRET_FAIL 1
#define MTK_WMT_RSTRET_ONGOING 2

/* WMT_LIB_RX_TIMEOUT and WMT_LIB_RX_EXTEND_TIMEOUT, core/include/wmt_lib.h:72,74. */
#define MTK_WMT_RX_TIMEOUT_MS 2000U
#define MTK_WMT_RX_EXTEND_MS 4000U
/* wmt_core_tx, wmt_core.c:393-405: 3 retries 360 ms apart when STP took nothing. */
#define MTK_WMT_TX_RETRIES 3U
#define MTK_WMT_TX_RETRY_MS 360U
/* RETRYTIMES of wmt_lib_cmb_rst, wmt_lib.c:2351. */
#define MTK_WMT_RESET_RETRIES 10
/* CALIBRATION_BACKUP_RESTORE_BUFFER_SIZE, wmt_ic_soc.c:34-98 block. */
#define MTK_WMT_CAL_BUFFER 640U
/* The SoC id consys_soc_chipid_get returns, platform/mt6789.c:1275-1278. */
#define MTK_WMT_SOC_CHIPID 0x6789U
/* Assert reasons wmt_drv passes to wmt_lib_trigger_assert. */
#define MTK_WMT_ASSERT_FUNC_CTRL_NO_EVENT 32U /* wmt_core.c:491 */
#define MTK_WMT_ASSERT_RX_PENDING 44U /* wmt_ctrl.c:333-334 */
#define MTK_WMT_ASSERT_STP_INIT_FAIL 47U /* wmt_core.c:1222 */

/* The values of the stock WMT_SOC.cfg that the MT6789 path reads
 * (vendor firmware WMT_SOC.cfg, sha256 1ac1fc88...84b5; parser wmt_conf.c:
 * 460-577, every other field is zero after the memset at wmt_conf.c:604). */
typedef struct {
  unsigned CoClockFlag; /* co_clock_flag=1 */
  unsigned BtTssiFromWifi; /* bt_tssi_from_wifi=3 */
  unsigned BtTssiTarget; /* bt_tssi_target=3776 */
  unsigned WifiAntSwapMode; /* wifi_ant_swap_mode=1 */
  unsigned WifiMainAntPolarity; /* wifi_main_ant_polarity=0 */
  unsigned WifiAntSwapAntSelGpio; /* wifi_ant_swap_ant_sel_gpio=2 */
  /* coex_config_bt_ctrl, _mode, _rw; coex_config_addjust_opp_time_ratio,
   * _bt_slot, _wifi_slot; coex_config_addjust_ble_scan_time_ratio, _bt_slot,
   * _wifi_slot (wmt_ic_soc.c:1519-1548). Absent from the stock file: zero. */
  unsigned char CoexConfig[9];
  /* au4StrapConf[0] from WMT_IOCTL_SET_STP_MODE (wmt_lib.c:641-684). The
   * stock launcher passes 0x23: BTIF full, WMT_FM_COMM (2). */
  unsigned FmStrap;
} MTK_WMT_CONF;

/* The stock values above. */
void MtkWmtConfStock(MTK_WMT_CONF *Conf);

typedef struct {
  /* WMT_CTRL_STP_OPEN / CLOSE, wmt_ctrl.c:546-588 and 503-544: open BTIF,
   * register the receive path and the WMT event. 0 on success. */
  int (*StpOpen)(void *Context);
  int (*StpClose)(void *Context);
  /* mtk_wcn_stp_enable / ready / set_mode behind wmt_ctrl_stp_conf_ex,
   * wmt_ctrl.c:789-812. */
  void (*StpConf)(void *Context, unsigned Id, unsigned Value);
  /* mtk_wcn_stp_send_data(.., WMT_TASK_INDX), wmt_ctrl.c:391: bytes taken. */
  int (*StpSend)(void *Context, const unsigned char *Data, unsigned Length);
  /* mtk_wcn_stp_receive_data(.., WMT_TASK_INDX), wmt_ctrl.c:263. */
  unsigned (*StpReceive)(void *Context, unsigned char *Buffer, unsigned Length);
  /* mtk_wcn_stp_flush_rx_queue(WMT_TASK_INDX), wmt_ctrl.c:387. */
  void (*StpFlushRx)(void *Context);
  /* wmt_dev_rx_timeout, wmt_ctrl.c:275: > 0 signalled, 0 timed out, < 0
   * interrupted. */
  int (*StpWaitRx)(void *Context, unsigned TimeoutMs);
  /* mtk_stp_check_rx_has_pending_data, wmt_ctrl.c:296. May be 0. */
  int (*StpRxPending)(void *Context);
  /* osal_sleep_ms. */
  void (*SleepMs)(void *Context, unsigned Milliseconds);
  /* connsys_dedicated_log_get_utc_time, wmt_core.c:3325. */
  void (*UtcNow)(void *Context, uint32_t *Seconds, uint32_t *Microseconds);
  /* wmt_dev_get_blank_state, wmt_core.c:1230: 1 while the screen is on. */
  unsigned (*BlankState)(void *Context);
  /* wmt_plat_pwr_ctrl(FUNC_ON / FUNC_OFF / FUNC_RST), wmt_plat_alps.c:553-593:
   * mtk_wcn_consys_hw_pwr_on / _pwr_off / _rst with the co-clock flag. */
  int (*HwPowerOn)(void *Context);
  int (*HwPowerOff)(void *Context);
  int (*HwReset)(void *Context);
  /* wmt_plat_soc_paldo_ctrl, wmt_plat_alps.c:1617-1641. */
  int (*Paldo)(void *Context, unsigned Id, unsigned On);
  /* wmt_lib_get_icinfo(WMTCHIN_IPVER), wmt_core.c:1061: the IP version the
   * chip-id poll of the power-on sequence stored. */
  unsigned (*IpVersion)(void *Context);
  /* mtk_wcn_consys_soc_get_emi_phy_add: emi_size, or 0 when there is no EMI
   * information. EmiRead / EmiWrite stand for ioremap plus memcpy_fromio /
   * memcpy_toio at emi_ap_phy_addr + Offset; nonzero when the mapping fails. */
  uint32_t (*EmiSize)(void *Context);
  int (*EmiRead)(void *Context, uint32_t Offset, unsigned char *Buffer, uint32_t Bytes);
  int (*EmiWrite)(void *Context, uint32_t Offset, const unsigned char *Buffer, uint32_t Bytes);
  /* The platform half of wmt_ctrl_trg_assert (wmt_ctrl.c:1180-1210):
   * mtk_wcn_stp_wmt_trg_assert. Linux asserts the firmware, collects a dump
   * and resets the whole chip; the dump is not ported, so the owner runs
   * MtkWmtCoreReset(.., MTK_WMT_RSTSRC_STP) once the operation that raised
   * this has returned, which is what stp_btm_notify_wmt_rst_wq ends in
   * (stp_core.c:3477-3482, wmt_lib_btm_cb wmt_lib.c:2129-2147). Do not call
   * back into the core from here. */
  void (*Assert)(void *Context, unsigned Type, unsigned Reason);
} MTK_WMT_OPS;

/* MTK_WCN_WMT_WLAN_CB_INFO as gen4m registers it (cmm_asic_connac.c:1802-1814).
 * EmiMpu may be 0; on MT6789 kalSetEmiMpuProtection is empty
 * (os/linux/plat/mt6789/plat_priv.c:104-106). */
typedef struct {
  void *Context;
  int (*Probe)(void *Context);
  int (*Remove)(void *Context);
  void (*EmiMpu)(void *Context, unsigned Protect);
} MTK_WMT_WLAN_CB;

/* PF_WMT_CB with WMTMSG_TYPE_RESET: Message is MTK_WMT_RSTMSG_*. */
typedef void (*MTK_WMT_RESET_CB)(void *Context, unsigned Type, unsigned Message);

typedef struct {
  const MTK_WMT_OPS *Ops;
  void *Context;
  MTK_WMT_CONF Conf;
  unsigned char DrvStatus[MTK_WMT_DRV_MAX]; /* gMtkWmtCtx.eDrvStatus */
  /* WMT_STAT_STP_OPEN, _STP_EN, _STP_RDY, _PWR, _RST_ON of gDevWmt.state. */
  unsigned StpOpen, StpEn, StpRdy, Pwr, RstOn;
  unsigned StpMode; /* the mode last configured */
  unsigned PowerOffFlag; /* g_pwr_off_flag, wmt_exp.c:621-629 */
  unsigned WifiOnOffReady; /* g_wifi_on_off_ready */
  unsigned WifiProbed; /* gWifiProbed, wmt_func.c:806 */
  unsigned BtWifiGpsState; /* gBtWifiGpsState bits, wmt_exp.h:274-279 */
  unsigned CoClockEn; /* gCoClockEn, wmt_ic_soc.c:1943-1957 */
  unsigned BlankStatus; /* wmt_lib_set_blank_status */
  unsigned TrgAssert; /* mtk_wcn_stp_get_wmt_trg_assert */
  unsigned AssertFlow; /* mtk_wcn_stp_assert_flow_get */
  unsigned IcOps; /* gMtkWmtCtx.p_ic_ops is set */
  unsigned ChipId, HwVersion, FwVersion; /* icId, WMT_CTRL_HWIDVER_SET */
  const char *ChipVersion; /* gp_soc_info->cChipVersion; 0 = gp_soc_info NULL */
  unsigned PsEnabled; /* wmt_lib_ps_enable was reached, see MtkWmtSoc.c */
  MTK_WMT_WLAN_CB Wlan; /* mtk_wcn_wmt_wlan_reg */
  MTK_WMT_RESET_CB ResetCb[MTK_WMT_DRV_ANT+1U]; /* rFdrvCb.fDrvRst */
  void *ResetContext[MTK_WMT_DRV_ANT+1U];
  /* gBTCalResult, gWiFiCalResult, wmt_ic_soc.c:3839-3976. */
  unsigned BtCalValid, BtCalSize;
  unsigned char BtCal[MTK_WMT_CAL_BUFFER];
  unsigned char *WifiCal;
  uint32_t WifiCalCapacity, WifiCalSize, WifiCalOffset;
  unsigned WifiCalValid;
} MTK_WMT_CORE;

/* Software state only. WifiCal is the storage Linux allocates for the Wi-Fi
 * calibration copy; a result larger than WifiCalCapacity takes the "allocate
 * failed" branch of the backup (wmt_ic_soc.c:3911-3916). Returns 0, or -1 for
 * a missing callback or a configuration this port does not carry
 * (wifi_ant_swap_mode 2 needs mtk_consys_is_ant_swap_enable_by_hwid). */
int MtkWmtCoreInit(MTK_WMT_CORE *Core, const MTK_WMT_OPS *Ops, void *Context,
  const MTK_WMT_CONF *Conf, unsigned char *WifiCal, uint32_t WifiCalCapacity);

/* WMT_OPID_FUNC_ON: opfunc_func_on (wmt_core.c:1290-1378) and, for Wi-Fi, the
 * WMT_OPID_WLAN_PROBE it queues (opfunc_wlan_probe, 3411-3498). Bluetooth and
 * Wi-Fi are ported; FM, GPS, GPS L5 and ANT return -5 (no function ops). */
int MtkWmtCoreFuncOn(MTK_WMT_CORE *Core, unsigned Type);
/* WMT_OPID_FUNC_OFF: opfunc_func_off (1380-1450) and opfunc_wlan_remove
 * (3500-3558). */
int MtkWmtCoreFuncOff(MTK_WMT_CORE *Core, unsigned Type);
/* WMT_OPID_TRY_PWR_OFF: opfunc_try_pwr_off, wmt_core.c:3560-3597. */
int MtkWmtCoreTryPowerOff(MTK_WMT_CORE *Core);
/* wmt_lib_cmb_rst, wmt_lib.c:2349-2461: the whole-chip reset as one operation
 * with RESET_START and RESET_END / RESET_END_FAIL sent to every registered
 * client. Returns MTK_WMT_RSTRET_*. */
int MtkWmtCoreReset(MTK_WMT_CORE *Core, unsigned Source);
/* wmt_lib_msgcb_reg / _unreg, wmt_lib.c:2464-2495. Callback 0 unregisters. */
int MtkWmtCoreResetCbRegister(MTK_WMT_CORE *Core, unsigned Type,
  MTK_WMT_RESET_CB Callback, void *Context);
/* mtk_wcn_wmt_wlan_reg / _unreg, wmt_exp.c:575-618. Callbacks 0 unregisters. */
int MtkWmtCoreWlanRegister(MTK_WMT_CORE *Core, const MTK_WMT_WLAN_CB *Callbacks);
/* wmt_blank_status_ctrl, wmt_core.c:3695-3730. */
int MtkWmtCoreBlankStatus(MTK_WMT_CORE *Core, unsigned ScreenOn);
/* wmt_lib_trigger_assert, wmt_lib.c:2764-2796 with wmt_ctrl.c:1180-1210. */
void MtkWmtCoreTriggerAssert(MTK_WMT_CORE *Core, unsigned Type, unsigned Reason);

/* Shared with MtkWmtSoc.c. */
typedef struct {
  const unsigned char *Cmd;
  unsigned CmdSz;
  const unsigned char *Evt;
  unsigned EvtSz;
} MTK_WMT_SCRIPT; /* struct init_script */
int MtkWmtCoreTx(MTK_WMT_CORE *Core, const unsigned char *Data, unsigned Size,
  unsigned *Written);
int MtkWmtCoreRx(MTK_WMT_CORE *Core, unsigned char *Buffer, unsigned Length,
  unsigned *Read);
int MtkWmtCoreRegRw(MTK_WMT_CORE *Core, unsigned IsWrite, uint32_t Offset,
  uint32_t *Value, uint32_t Mask);
int MtkWmtCoreInitScript(MTK_WMT_CORE *Core, const MTK_WMT_SCRIPT *Script,
  unsigned Count, int Retry);
int MtkWmtCoreFuncCtrlCmd(MTK_WMT_CORE *Core, unsigned Type, unsigned On);
int MtkWmtCoreStpConf(MTK_WMT_CORE *Core, unsigned Id, unsigned Value);

/* wmt_ic_ops_soc for MT6789, MtkWmtSoc.c. */
int MtkWmtSocVerCheck(MTK_WMT_CORE *Core);
int MtkWmtSocSwInit(MTK_WMT_CORE *Core);
int MtkWmtSocSwDeinit(MTK_WMT_CORE *Core);
/* mtk_wcn_soc_restore_wifi_cal_result, wmt_ic_soc.c:3687-3726; called by the
 * hardware reset between power-off and power-on (mtk_wcn_consys_hw.c:1049). */
void MtkWmtSocRestoreWifiCal(MTK_WMT_CORE *Core);

#endif
