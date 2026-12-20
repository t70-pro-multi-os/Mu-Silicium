// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Port of the WMT owner: common_main/core/wmt_core.c, wmt_ctrl.c, wmt_func.c,
 * wmt_exp.c and the reset of wmt_lib.c. Line numbers name those files. */
#include <Library/MtkWmtCore.h>

#define WMT MTK_WMT_DRV_WMT
#define OFF MTK_WMT_STS_POWER_OFF
#define FUNC_ON MTK_WMT_STS_FUNC_ON

static int Equal(const unsigned char *A,const unsigned char *B,unsigned Length) {
  unsigned I;
  for (I=0;I<Length;I++) if (A[I]!=B[I]) return 0;
  return 1;
}

static void Put32(unsigned char *Bytes,uint32_t Value) {
  Bytes[0]=(unsigned char)Value;
  Bytes[1]=(unsigned char)(Value>>8);
  Bytes[2]=(unsigned char)(Value>>16);
  Bytes[3]=(unsigned char)(Value>>24);
}

static uint32_t Get32(const unsigned char *Bytes) {
  return (uint32_t)Bytes[0]|((uint32_t)Bytes[1]<<8)|((uint32_t)Bytes[2]<<16)|
    ((uint32_t)Bytes[3]<<24);
}

void MtkWmtConfStock(MTK_WMT_CONF *Conf) {
  unsigned I;
  if (!Conf) return;
  Conf->CoClockFlag=1;
  Conf->BtTssiFromWifi=3;
  Conf->BtTssiTarget=3776;
  Conf->WifiAntSwapMode=1;
  Conf->WifiMainAntPolarity=0;
  Conf->WifiAntSwapAntSelGpio=2;
  for (I=0;I<sizeof(Conf->CoexConfig);I++) Conf->CoexConfig[I]=0;
  Conf->FmStrap=2; /* WMT_FM_COMM, core/include/wmt_core.h:115 */
}

int MtkWmtCoreInit(MTK_WMT_CORE *Core,const MTK_WMT_OPS *Ops,void *Context,
  const MTK_WMT_CONF *Conf,unsigned char *WifiCal,uint32_t WifiCalCapacity) {
  unsigned char *Bytes=(unsigned char *)Core;
  unsigned I;
  if (!Core || !Ops || !Conf) return -1;
  if (!Ops->StpOpen || !Ops->StpClose || !Ops->StpConf || !Ops->StpSend ||
      !Ops->StpReceive || !Ops->StpFlushRx || !Ops->StpWaitRx ||
      !Ops->SleepMs || !Ops->UtcNow || !Ops->BlankState || !Ops->HwPowerOn ||
      !Ops->HwPowerOff || !Ops->HwReset || !Ops->Paldo || !Ops->IpVersion ||
      !Ops->EmiSize || !Ops->EmiRead || !Ops->EmiWrite || !Ops->Assert)
    return -1;
  /* wmt_ic_soc.c:2594-2596 asks mtk_consys_is_ant_swap_enable_by_hwid for
   * mode 2; the stock file has mode 1 and that query is not ported. */
  if (Conf->WifiAntSwapMode==2 || (WifiCalCapacity && !WifiCal)) return -1;
  for (I=0;I<sizeof(*Core);I++) Bytes[I]=0;
  Core->Ops=Ops;
  Core->Context=Context;
  Core->Conf=*Conf;
  Core->StpMode=MTK_WMT_STP_MODE_BTIF_MAND;
  Core->WifiCal=WifiCal;
  Core->WifiCalCapacity=WifiCalCapacity;
  return 0;
}

/* wmt_lib_trigger_assert -> wmt_ctrl_trg_assert, wmt_ctrl.c:1196-1205. */
void MtkWmtCoreTriggerAssert(MTK_WMT_CORE *C,unsigned Type,unsigned Reason) {
  if (!C || C->TrgAssert) return;
  C->TrgAssert=1; /* mtk_wcn_stp_set_wmt_trg_assert(1) */
  C->AssertFlow=1; /* mtk_wcn_stp_assert_flow_ctrl(1) */
  C->Ops->Assert(C->Context,Type,Reason);
}

/* wmt_ctrl_tx_ex, wmt_ctrl.c:356-403. */
static int CtrlTx(MTK_WMT_CORE *C,const unsigned char *Data,unsigned Size,
  unsigned *Written) {
  *Written=0;
  if (!Size) return -1;
  if (!C->StpOpen || !C->StpEn) {
    *Written=(unsigned)-2;
    return -2;
  }
  /* The receive queue is emptied before every command (wmt_ctrl.c:387). */
  C->Ops->StpFlushRx(C->Context);
  *Written=(unsigned)C->Ops->StpSend(C->Context,Data,Size);
  return 0;
}

/* wmt_core_tx, wmt_core.c:382-408. */
int MtkWmtCoreTx(MTK_WMT_CORE *C,const unsigned char *Data,unsigned Size,
  unsigned *Written) {
  unsigned Retry=0;
  int Ret=CtrlTx(C,Data,Size,Written);
  while (*Written==0 && Retry<MTK_WMT_TX_RETRIES) {
    C->Ops->SleepMs(C->Context,MTK_WMT_TX_RETRY_MS);
    Ret=CtrlTx(C,Data,Size,Written);
    Retry++;
  }
  return Ret;
}

/* wmt_ctrl_rx, wmt_ctrl.c:227-353. */
int MtkWmtCoreRx(MTK_WMT_CORE *C,unsigned char *Buffer,unsigned Length,
  unsigned *Read) {
  int Loop=1,Left,Wait,Extended=0,Pending=0;
  unsigned Got,Timeout;
  if (Read) *Read=0;
  if (!Length) return 0;
  if (!C->StpOpen) return -2;
  if (C->DrvStatus[WMT]==FUNC_ON) Loop=4; /* 258-259 */
  Left=Loop;
  Timeout=MTK_WMT_RX_TIMEOUT_MS/(unsigned)Loop; /* 274 */
  Got=C->Ops->StpReceive(C->Context,Buffer,Length);
  while (!Got && Left>0) {
    if (C->TrgAssert) break; /* 271-273 */
    Wait=C->Ops->StpWaitRx(C->Context,Timeout);
    if (Wait==0) {
      Left--;
      if (Left<=0) {
        if (!Extended) {
          /* 296-310: data still on its way through the receive path earns
           * about four more seconds, once. */
          Pending=C->Ops->StpRxPending ? C->Ops->StpRxPending(C->Context) : 0;
          Got=C->Ops->StpReceive(C->Context,Buffer,Length);
          if (Got) break;
          if (Pending>0) {
            Left=(int)(MTK_WMT_RX_EXTEND_MS/Timeout);
            Extended=1;
            continue;
          }
        }
        if (Pending!=0) /* 333-334 */
          MtkWmtCoreTriggerAssert(C,WMT,MTK_WMT_ASSERT_RX_PENDING);
        return -1;
      }
    } else if (Wait<0) {
      return Wait; /* 337-340 */
    }
    Got=C->Ops->StpReceive(C->Context,Buffer,Length);
  }
  if (Read) *Read=Got;
  return 0;
}

/* wmt_core_trigger_assert, wmt_core.c:757-781. */
static void SendAssertCommand(MTK_WMT_CORE *C) {
  static const unsigned char Command[]={0x01,0x02,0x01,0x00,0x08};
  unsigned Written;
  (void)MtkWmtCoreTx(C,Command,sizeof(Command),&Written);
}

/* wmt_core_reg_rw_raw, wmt_core.c:627-688; WMT_SET_REG_CMD and its events
 * wmt_core.c:186-295. */
int MtkWmtCoreRegRw(MTK_WMT_CORE *C,unsigned IsWrite,uint32_t Offset,
  uint32_t *Value,uint32_t Mask) {
  unsigned char Command[20]={0x01,0x08,0x10,0x00,0x00,0x01,0x00,0x01},Event[16];
  unsigned Res,Length=IsWrite ? 8U : 16U,I;
  Command[4]=IsWrite ? 1 : 2;
  Put32(Command+8,Offset);
  Put32(Command+12,*Value);
  Put32(Command+16,Mask);
  if (MtkWmtCoreTx(C,Command,sizeof(Command),&Res) || Res!=sizeof(Command))
    return -2;
  for (I=0;I<sizeof(Event);I++) Event[I]=0;
  if (MtkWmtCoreRx(C,Event,Length,&Res) || Res!=Length) {
    SendAssertCommand(C);
    return -3;
  }
  if (!IsWrite) {
    if (Get32(Event+8)!=Offset) return -4;
    *Value=Get32(Event+12);
  }
  return 0;
}

/* wmt_core_init_script_retry, wmt_core.c:690-749. */
int MtkWmtCoreInitScript(MTK_WMT_CORE *C,const MTK_WMT_SCRIPT *Script,
  unsigned Count,int Retry) {
  unsigned char Event[256];
  unsigned Res,I=0,J;
  int Err;
  do {
    Err=0;
    for (I=0;I<Count;I++) {
      if (Script[I].EvtSz>sizeof(Event)) return -1;
      if (MtkWmtCoreTx(C,Script[I].Cmd,Script[I].CmdSz,&Res) ||
          Res!=Script[I].CmdSz) { Err=-1; break; }
      for (J=0;J<sizeof(Event);J++) Event[J]=0;
      if (MtkWmtCoreRx(C,Event,Script[I].EvtSz,&Res) || Res!=Script[I].EvtSz) {
        Err=-1;
        break;
      }
      /* 726: the content of an RF calibration event (0x14) is not compared. */
      if (Event[1]!=0x14 && !Equal(Event,Script[I].Evt,Script[I].EvtSz)) {
        Err=-1;
        break;
      }
    }
    Retry--;
  } while (Retry>=0 && Err<0);
  return I==Count ? 0 : -1;
}

/* wmt_core_func_ctrl_cmd, wmt_core.c:446-532. */
int MtkWmtCoreFuncCtrlCmd(MTK_WMT_CORE *C,unsigned Type,unsigned On) {
  unsigned char Command[6]={0x01,0x06,0x02,0x00,0,0},Event[5]={0,0,0,0,0};
  unsigned Res;
  Command[4]=(unsigned char)Type;
  Command[5]=On ? 1 : 0;
  if (MtkWmtCoreTx(C,Command,sizeof(Command),&Res)) return -2;
  if (MtkWmtCoreRx(C,Event,sizeof(Event),&Res)) {
    MtkWmtCoreTriggerAssert(C,WMT,MTK_WMT_ASSERT_FUNC_CTRL_NO_EVENT);
    return -2;
  }
  /* Event type, same opcode, length 1, status 0 (496-521). */
  if (Event[0]!=0x02 || Event[1]!=0x06 || Event[2]!=1 || Event[3]!=0 ||
      Event[4]!=0) return -2;
  return 0;
}

/* wmt_ctrl_stp_conf, wmt_ctrl.c:815-853. */
int MtkWmtCoreStpConf(MTK_WMT_CORE *C,unsigned Id,unsigned Value) {
  if (!C->StpOpen) return -1;
  if (Id>MTK_WMT_STP_CONF_MODE) return -1;
  C->Ops->StpConf(C->Context,Id,Value);
  if (Id==MTK_WMT_STP_CONF_EN) {
    C->StpEn=Value!=0;
    /* mtk_wcn_stp_enable(1) clears the assert trigger, stp_core.c:2428-2431. */
    if (Value) C->TrgAssert=0;
  }
  if (Id==MTK_WMT_STP_CONF_RDY) C->StpRdy=Value!=0;
  if (Id==MTK_WMT_STP_CONF_MODE) C->StpMode=Value;
  return 0;
}

/* wmt_ctrl_stp_open / wmt_ctrl_stp_close, wmt_ctrl.c:546-588 and 503-544. */
static int CtrlStpOpen(MTK_WMT_CORE *C) {
  int Ret=C->Ops->StpOpen(C->Context);
  if (Ret) return Ret;
  C->StpOpen=1;
  return 0;
}

static int CtrlStpClose(MTK_WMT_CORE *C) {
  int Ret=C->Ops->StpClose(C->Context);
  if (Ret) return Ret;
  C->StpOpen=0;
  return 0;
}

/* wmt_ctrl_hw_pwr_on / _off / _rst, wmt_ctrl.c:416-448 and 491-495. */
static int CtrlHwPowerOn(MTK_WMT_CORE *C) {
  if (C->Pwr) return 0;
  C->Pwr=1;
  return C->Ops->HwPowerOn(C->Context);
}

static int CtrlHwPowerOff(MTK_WMT_CORE *C) {
  if (!C->Pwr) return 0;
  C->Pwr=0;
  return C->Ops->HwPowerOff(C->Context);
}

/* opfunc_utc_time_sync, wmt_core.c:3315-3367. Compiled in because
 * CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH=y (mgk_64_k612_defconfig:107). */
static int UtcTimeSync(MTK_WMT_CORE *C) {
  /* WMT_UTC_SYNC_CMD {01 F0 09 00 02 sec[4] usec[4]}; WMT_UTC_SYNC_EVT is
   * the six bytes {02 F0 02 00 02 00} (wmt_core.c:186-295). */
  unsigned char Command[13]={0x01,0xf0,0x09,0x00,0x02},Event[16];
  uint32_t Seconds=0,Microseconds=0;
  unsigned Res,I;
  int Ret;
  C->Ops->UtcNow(C->Context,&Seconds,&Microseconds);
  Put32(Command+5,Seconds);
  Put32(Command+9,Microseconds);
  if (MtkWmtCoreTx(C,Command,sizeof(Command),&Res)) return -1;
  for (I=0;I<sizeof(Event);I++) Event[I]=0;
  Ret=MtkWmtCoreRx(C,Event,6,&Res);
  if (Ret || Res!=6) return Ret;
  /* 3350-3359: a different event is only logged. */
  return 0;
}

/* wmt_blank_status_ctrl, wmt_core.c:3695-3730. */
int MtkWmtCoreBlankStatus(MTK_WMT_CORE *C,unsigned ScreenOn) {
  unsigned char Command[6]={0x01,0xf0,0x02,0x00,0x03,0},Event[16];
  unsigned Res,I;
  int Ret;
  if (!C) return -1;
  Command[5]=ScreenOn ? 1 : 0;
  Ret=MtkWmtCoreTx(C,Command,sizeof(Command),&Res);
  if (Ret || Res!=sizeof(Command)) return Ret;
  for (I=0;I<sizeof(Event);I++) Event[I]=0;
  Ret=MtkWmtCoreRx(C,Event,6,&Res);
  if (!Ret && Res==6) C->BlankStatus=Command[5];
  return Ret;
}

/* wmt_core_hw_check, wmt_core.c:1043-1168. */
static int HwCheck(MTK_WMT_CORE *C) {
  uint32_t ChipId=0;
  /* GEN_HCR 0x80000008 with GEN_HCR_MASK, core/include/wmt_ic.h:87-88. */
  if (MtkWmtCoreRegRw(C,0,0x80000008U,&ChipId,0x0000ffffU))
    return -MTK_WMT_ERR_HW_CHECK_FAIL;
  /* 1060-1062: with an IP version the SoC id replaces the value read. */
  if (C->Ops->IpVersion(C->Context)) ChipId=MTK_WMT_SOC_CHIPID;
  if (ChipId!=MTK_WMT_SOC_CHIPID) return -MTK_WMT_ERR_CHIPID_NOT_SUPPORT;
  C->ChipId=ChipId;
  if (MtkWmtSocVerCheck(C)) return -MTK_WMT_ERR_VER_CHECK_FAIL;
  C->IcOps=1;
  return 0;
}

/* wmt_core_stp_init, wmt_core.c:783-945, for WMT_HIF_BTIF. */
static int StpInit(MTK_WMT_CORE *C) {
  int Ret;
  if (CtrlStpOpen(C)) return -MTK_WMT_ERR_OPEN_STP_FAIL;
  if (MtkWmtCoreStpConf(C,MTK_WMT_STP_CONF_EN,0) ||
      MtkWmtCoreStpConf(C,MTK_WMT_STP_CONF_RDY,0) ||
      MtkWmtCoreStpConf(C,MTK_WMT_STP_CONF_MODE,MTK_WMT_STP_MODE_BTIF_MAND) ||
      MtkWmtCoreStpConf(C,MTK_WMT_STP_CONF_EN,1))
    return -MTK_WMT_ERR_STP_CONFIG_FAIL;
  Ret=HwCheck(C);
  if (Ret) return Ret;
  /* 913-915 -> mtk_wcn_soc_co_clock_ctrl (wmt_ic_soc.c:1943-1957): only the
   * flag is stored, nothing is sent. WMT_CO_CLOCK_DIS 0, WMT_CO_CLOCK_EN 1. */
  C->CoClockEn=(C->Conf.CoClockFlag&0x0fU)!=0;
  Ret=MtkWmtSocSwInit(C);
  if (Ret) return Ret;
  (void)UtcTimeSync(C); /* 933: result not used */
  if (MtkWmtCoreStpConf(C,MTK_WMT_STP_CONF_RDY,1))
    return -MTK_WMT_ERR_STP_CONFIG_FAIL;
  return 0;
}

/* wmt_core_stp_deinit, wmt_core.c:947-1007. */
static int StpDeinit(MTK_WMT_CORE *C) {
  int Ret;
  if (C->IcOps) {
    (void)MtkWmtSocSwDeinit(C);
    C->IcOps=0;
  }
  Ret=MtkWmtCoreStpConf(C,MTK_WMT_STP_CONF_RDY,0);
  Ret+=MtkWmtCoreStpConf(C,MTK_WMT_STP_CONF_EN,0);
  Ret+=CtrlStpClose(C);
  return Ret;
}

/* opfunc_pwr_off, wmt_core.c:1242-1288. */
static int PowerOff(MTK_WMT_CORE *C) {
  if (C->DrvStatus[WMT]==OFF) return -MTK_WMT_ERR_ALREADY_OFF;
  if (!C->PowerOffFlag) return -MTK_WMT_ERR_READYTO_OFF;
  if (C->DrvStatus[WMT]==FUNC_ON) (void)StpDeinit(C);
  C->DrvStatus[WMT]=OFF;
  return CtrlHwPowerOff(C);
}

/* opfunc_pwr_on, wmt_core.c:1191-1240. */
static int PowerOn(MTK_WMT_CORE *C) {
  int Ret,ErrHandle;
  if (C->DrvStatus[WMT]!=OFF) return -MTK_WMT_ERR_ALREADY_ON;
  Ret=CtrlHwPowerOn(C);
  if (Ret) {
    ErrHandle=PowerOff(C);
    return ErrHandle ? ErrHandle : Ret;
  }
  C->DrvStatus[WMT]=MTK_WMT_STS_POWER_ON;
  Ret=StpInit(C);
  if (Ret) {
    /* 1220-1224: the state stays POWER_ON and the assert leads to the
     * whole-chip reset. */
    MtkWmtCoreTriggerAssert(C,WMT,MTK_WMT_ASSERT_STP_INIT_FAIL);
    return Ret;
  }
  C->DrvStatus[WMT]=FUNC_ON;
  (void)MtkWmtCoreBlankStatus(C,C->Ops->BlankState(C->Context)); /* 1230 */
  return 0;
}

/* opfunc_try_pwr_off, wmt_core.c:3560-3597. The wlan lock of the worker
 * thread is always free here because the caller serializes operations. */
int MtkWmtCoreTryPowerOff(MTK_WMT_CORE *C) {
  if (!C) return -1;
  if (C->WifiOnOffReady) return 0;
  if (C->DrvStatus[MTK_WMT_DRV_BT]!=OFF || C->DrvStatus[MTK_WMT_DRV_GPS]!=OFF ||
      C->DrvStatus[MTK_WMT_DRV_GPSL5]!=OFF || C->DrvStatus[MTK_WMT_DRV_FM]!=OFF ||
      C->DrvStatus[MTK_WMT_DRV_WIFI]!=OFF || C->DrvStatus[MTK_WMT_DRV_LPBK]!=OFF ||
      C->DrvStatus[MTK_WMT_DRV_ANT]!=OFF || C->DrvStatus[MTK_WMT_DRV_COREDUMP]!=OFF)
    return 0;
  C->BtWifiGpsState=0; /* mtk_wcn_wmt_system_state_reset, wmt_exp.c:567-573 */
  C->Ops->SleepMs(C->Context,1); /* 3590 */
  return PowerOff(C);
}

/* wmt_func_bt_on / wmt_func_bt_off, wmt_func.c:300-355. */
static int BtOn(MTK_WMT_CORE *C) {
  if (C->Ops->Paldo(C->Context,MTK_WMT_PALDO_BT,MTK_WMT_PALDO_ON)) return -1;
  if (MtkWmtCoreFuncCtrlCmd(C,MTK_WMT_DRV_BT,1)) {
    (void)C->Ops->Paldo(C->Context,MTK_WMT_PALDO_BT,MTK_WMT_PALDO_OFF);
    return -2;
  }
  C->BtWifiGpsState|=1U<<0; /* WMT_BT_ON */
  return 0;
}

static int BtOff(MTK_WMT_CORE *C) {
  int Command=MtkWmtCoreFuncCtrlCmd(C,MTK_WMT_DRV_BT,0);
  int Rail=C->Ops->Paldo(C->Context,MTK_WMT_PALDO_BT,MTK_WMT_PALDO_OFF);
  if (Command || Rail) return -1;
  C->BtWifiGpsState&=~(1U<<0);
  return 0;
}

/* wmt_func_wifi_on / wmt_func_wifi_off, wmt_func.c:788-837: on this SoC no
 * WMT command is sent, the Wi-Fi driver's probe and remove run instead. */
static int WifiOn(MTK_WMT_CORE *C) {
  if (!C->Wlan.Probe) {
    C->WifiProbed=1;
    return -2;
  }
  if (C->Wlan.Probe(C->Wlan.Context)) return -1;
  C->BtWifiGpsState|=1U<<2; /* WMT_WIFI_ON */
  return 0;
}

static int WifiOff(MTK_WMT_CORE *C) {
  if (!C->Wlan.Remove) return -2;
  if (C->Wlan.Remove(C->Wlan.Context)) return -1;
  C->BtWifiGpsState&=~(1U<<2);
  return 0;
}

/* opfunc_wlan_probe, wmt_core.c:3411-3498. */
static int WlanProbe(MTK_WMT_CORE *C) {
  int Ret;
  C->WifiOnOffReady=0;
  if (C->DrvStatus[MTK_WMT_DRV_WIFI]==FUNC_ON) return 0;
  Ret=WifiOn(C);
  C->DrvStatus[MTK_WMT_DRV_WIFI]=Ret ? OFF : FUNC_ON;
  if (Ret) (void)MtkWmtCoreTryPowerOff(C); /* wmt_lib_try_pwr_off, 3492 */
  return Ret;
}

/* opfunc_wlan_remove, wmt_core.c:3500-3558. */
static int WlanRemove(MTK_WMT_CORE *C) {
  int Ret;
  C->WifiOnOffReady=0;
  if (C->DrvStatus[MTK_WMT_DRV_WIFI]!=FUNC_ON) return 0;
  Ret=WifiOff(C);
  C->DrvStatus[MTK_WMT_DRV_WIFI]=OFF; /* 3539: whatever remove returned */
  (void)MtkWmtCoreTryPowerOff(C); /* 3553 */
  return Ret;
}

/* opfunc_func_on, wmt_core.c:1290-1378. */
int MtkWmtCoreFuncOn(MTK_WMT_CORE *C,unsigned Type) {
  int Ret;
  if (!C || Type>=MTK_WMT_DRV_MAX) return -1;
  if (C->DrvStatus[Type]>FUNC_ON) return -2;
  if (C->DrvStatus[Type]==FUNC_ON) return 0;
  C->PowerOffFlag=1; /* 1320 */
  if (C->DrvStatus[WMT]!=FUNC_ON && PowerOn(C)) return -3;
  if (Type<WMT || Type==MTK_WMT_DRV_ANT || Type==MTK_WMT_DRV_GPSL5) {
    if (Type==MTK_WMT_DRV_WIFI) {
      /* 1337-1348: the operation continues as WMT_OPID_WLAN_PROBE. */
      C->WifiOnOffReady=1;
      return WlanProbe(C);
    }
    if (Type==MTK_WMT_DRV_BT) {
      Ret=BtOn(C);
      C->DrvStatus[Type]=Ret ? OFF : FUNC_ON; /* 1350-1354 */
    } else {
      Ret=-5; /* 1357: no function ops; FM, GPS, GPS L5 and ANT are not ported */
    }
  } else {
    if (Type==MTK_WMT_DRV_LPBK || Type==MTK_WMT_DRV_COREDUMP)
      C->DrvStatus[Type]=FUNC_ON;
    Ret=0;
  }
  if (Ret) {
    (void)MtkWmtCoreTryPowerOff(C); /* 1367-1371 */
    return Ret;
  }
  (void)UtcTimeSync(C); /* 1374 */
  return 0;
}

/* opfunc_func_off, wmt_core.c:1380-1450. */
int MtkWmtCoreFuncOff(MTK_WMT_CORE *C,unsigned Type) {
  int Ret;
  if (!C || Type>=MTK_WMT_DRV_MAX) return -1;
  if (C->DrvStatus[Type]>FUNC_ON) return -2;
  if (C->DrvStatus[Type]!=FUNC_ON) return 0;
  if (Type<WMT || Type==MTK_WMT_DRV_ANT || Type==MTK_WMT_DRV_GPSL5) {
    if (Type==MTK_WMT_DRV_WIFI) {
      C->WifiOnOffReady=1; /* 1409-1420: continues as WMT_OPID_WLAN_REMOVE */
      return WlanRemove(C);
    }
    Ret=Type==MTK_WMT_DRV_BT ? BtOff(C) : -3;
  } else {
    Ret=0;
  }
  if (Type!=WMT) C->DrvStatus[Type]=OFF; /* 1434-1435: also after a failure */
  (void)MtkWmtCoreTryPowerOff(C); /* 1447 */
  return Ret;
}

int MtkWmtCoreResetCbRegister(MTK_WMT_CORE *C,unsigned Type,
  MTK_WMT_RESET_CB Callback,void *Context) {
  if (!C || Type>MTK_WMT_DRV_ANT) return -1;
  C->ResetCb[Type]=Callback;
  C->ResetContext[Type]=Context;
  return 0;
}

int MtkWmtCoreWlanRegister(MTK_WMT_CORE *C,const MTK_WMT_WLAN_CB *Callbacks) {
  if (!C) return -1;
  if (!Callbacks) { /* mtk_wcn_wmt_wlan_unreg */
    C->Wlan.Context=0;
    C->Wlan.Probe=0;
    C->Wlan.Remove=0;
    C->Wlan.EmiMpu=0;
    return 0;
  }
  C->Wlan=*Callbacks;
  /* wmt_exp.c:592-602: a function-on that came before the registration. */
  if (C->WifiProbed) {
    if (!C->Wlan.Probe || C->Wlan.Probe(C->Wlan.Context)) return -2;
    C->WifiProbed=0;
  }
  return 0;
}

/* wmt_cdev_rstmsg_snd, wmt_lib.c:2149-2177. */
static void ResetMessage(MTK_WMT_CORE *C,unsigned Message) {
  unsigned Type;
  for (Type=0;Type<=MTK_WMT_DRV_ANT;Type++)
    if (C->ResetCb[Type]) C->ResetCb[Type](C->ResetContext[Type],Type,Message);
}

/* opfunc_hw_rst, wmt_core.c:2054-2220, for BTIF. */
static int HwReset(MTK_WMT_CORE *C) {
  int Full=C->StpMode==MTK_WMT_STP_MODE_BTIF_FULL;
  C->DrvStatus[MTK_WMT_DRV_STP]=OFF;
  C->DrvStatus[MTK_WMT_DRV_ANT]=OFF;
  C->DrvStatus[MTK_WMT_DRV_COREDUMP]=OFF;
  C->PowerOffFlag=1;
  if (C->DrvStatus[WMT]==OFF) {
    if (CtrlHwPowerOn(C)) return -1;
    C->DrvStatus[WMT]=MTK_WMT_STS_POWER_ON;
  }
  if (C->DrvStatus[MTK_WMT_DRV_BT]==FUNC_ON) {
    if (Full) (void)C->Ops->Paldo(C->Context,MTK_WMT_PALDO_BT,MTK_WMT_PALDO_OFF);
    C->DrvStatus[MTK_WMT_DRV_BT]=OFF;
  }
  if (C->DrvStatus[MTK_WMT_DRV_GPS]==FUNC_ON ||
      C->DrvStatus[MTK_WMT_DRV_GPSL5]==FUNC_ON ||
      C->DrvStatus[MTK_WMT_DRV_FM]==FUNC_ON) {
    if (Full) (void)C->Ops->Paldo(C->Context,MTK_WMT_PALDO_GPS,MTK_WMT_PALDO_OFF);
    C->DrvStatus[MTK_WMT_DRV_FM]=OFF;
    C->DrvStatus[MTK_WMT_DRV_GPS]=OFF;
    C->DrvStatus[MTK_WMT_DRV_GPSL5]=OFF;
  }
  if (C->DrvStatus[MTK_WMT_DRV_WIFI]==FUNC_ON) {
    if (Full) (void)WifiOff(C); /* 2129-2141: a failure is only logged */
    C->DrvStatus[MTK_WMT_DRV_WIFI]=OFF;
  }
  C->BtWifiGpsState=0; /* 2163 */
  C->DrvStatus[WMT]=OFF; /* 2200 */
  (void)C->Ops->HwReset(C->Context); /* wmt_ctrl_hw_rst returns 0, 491-495 */
  if (CtrlStpClose(C)) return -1; /* 2212-2216 */
  return 0;
}

/* opfunc_sw_rst, wmt_core.c:2222-2236. */
static int SwReset(MTK_WMT_CORE *C) {
  int Ret=StpInit(C);
  C->DrvStatus[WMT]=Ret ? OFF : FUNC_ON;
  return Ret;
}

/* wmt_lib_cmb_rst, wmt_lib.c:2349-2461. */
int MtkWmtCoreReset(MTK_WMT_CORE *C,unsigned Source) {
  int Retries=MTK_WMT_RESET_RETRIES,Failed=1;
  (void)Source; /* Linux only logs the source name (2370-2371) */
  if (!C) return MTK_WMT_RSTRET_FAIL;
  if (C->RstOn) return MTK_WMT_RSTRET_ONGOING; /* 2382-2385 */
  C->RstOn=1;
  /* 2394/2396: mtk_wcn_stp_enable(0) directly, not through wmt_ctrl. */
  C->Ops->StpConf(C->Context,MTK_WMT_STP_CONF_EN,0);
  ResetMessage(C,MTK_WMT_RSTMSG_RESET_START); /* 2401 */
  while (Retries>0) {
    /* wmt_lib_hw_rst, wmt_lib.c:2260-2300: the STP state bits are cleared
     * before WMT_OPID_HW_RST runs. */
    C->StpOpen=C->StpEn=C->StpRdy=0;
    if (HwReset(C)) { Retries--; continue; }
    if (SwReset(C)) { Retries--; continue; } /* wmt_lib_sw_rst, 2302-2346 */
    Failed=0;
    break;
  }
  C->RstOn=0; /* 2433 */
  ResetMessage(C,Failed ? MTK_WMT_RSTMSG_RESET_END_FAIL : MTK_WMT_RSTMSG_RESET_END);
  C->AssertFlow=0; /* 2451 */
  C->TrgAssert=0; /* 2453 */
  return Failed ? MTK_WMT_RSTRET_FAIL : MTK_WMT_RSTRET_SUCCESS;
}
