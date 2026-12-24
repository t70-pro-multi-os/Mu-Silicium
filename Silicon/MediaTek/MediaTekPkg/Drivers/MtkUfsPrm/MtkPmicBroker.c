/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stddef.h>
#include <Library/MtkPmicBroker.h>
#include <Library/MtkVcn28Core.h>

/* mtk-pmic-wrap.c pwrap_wait_for_state: 50 ms for each state on the MT6789
 * (PWRAP_CAP_ARB), and any other state is only waited out. */
#define PMIC_TIMEOUT_US 50000U
/* A takeover drives the left job for at most this long per call. PRM handlers
 * run at DISPATCH_LEVEL, where MSDN allows 100 us; the next call goes on. */
#define PMIC_SERVICE_US 50U
#define WACS_COMMAND 0x880U
#define WACS_WRITE_DATA 0x884U
#define WACS_READ_DATA 0x894U
#define WACS_VALID_CLEAR 0x8A4U
#define WACS_STATUS 0x8A8U
#define WACS_INIT_DONE (1U<<15)
#define PMIC_KEY_SUMMARY 0x19EU
#define PMIC_KEY_STATUS 0x91CU
#define PMIC_TOP_STATUS 0x28U
#define PMIC_KEY_SUMMARY_GROUP2 (1U << 2)
#define PMIC_GAUGE_CTRL 0x0D0AU
#define PMIC_GAUGE_CURRENT 0x0D8AU
#define PMIC_GAUGE_CONTROL_MASK 0x8009U
#define PMIC_AUXADC_REQUEST 0x1108U
#define PMIC_AUXADC_BUCK_REQUEST 0x110AU
#define PMIC_AUXADC_BAT_VOLTAGE 0x1088U
#define PMIC_AUXADC_BAT_TEMP 0x108EU
#define PMIC_AUXADC_CHIP_TEMP 0x1090U
#define PMIC_AUXADC_BIF_VOLTAGE 0x109EU
#define PMIC_AUXADC_BIF_CONTROL 0x0FA8U
#define PMIC_AUXADC_BIF_DISABLE 0x0002U
#define PMIC_AUXADC_DIE_TEMP_TRIM 0x11CEU
#define PMIC_AUXADC_TEMP_REF_TRIM 0x11D0U
#define PMIC_AUXADC_TEMP_SLOPE_TRIM 0x11D2U
#define PMIC_OTP_ROW 0x038AU
#define PMIC_OTP_READ_TRIGGER 0x039AU
#define PMIC_OTP_READ_ENABLE 0x03A0U
#define PMIC_OTP_READ_DATA 0x03A2U
#define PMIC_OTP_READ_BUSY 0x03A4U
#define PMIC_OTP_FUSE_ROW_FIRST 0x0050U
#define PMIC_OTP_FUSE_ROW_LAST 0x0056U
#define PMIC_AUXADC_REQUEST_MASK 0x0819U

enum {
  PhaseIdle=0, PhaseReadStart, PhaseReadWait, PhaseReadClear, PhaseReadDrain,
  PhaseWriteData, PhaseWriteCommand, PhaseWriteWait, PhaseVerifyStart,
  PhaseVerifyWait, PhaseVerifyClear, PhaseVerifyDrain,
  PhaseKeyAckWriteData, PhaseKeyAckWriteCommand, PhaseKeyAckWriteWait,
  PhaseSdPowerDelay, PhaseInitialConnRead,
  /* Only while a faulted job's leftover response is being cleared. */
  PhaseRecoverClear, PhaseModemRailDelay
};
enum { KeyLeaseNone=0, KeyLeaseAcquiring, KeyLeaseActive };
enum { KeyAckNone=0, KeyAckReading, KeyAckWriting, KeyAckCompleted };
#define PMIC_KEY_IRQ_MASK 0x5U
/* /soc/mddriver on the T70: md-vmodem and md-vsram both 825000 uV.
 * The supplies resolve to MT6366 VMODEM and VSRAM_CORE. The stock
 * mt6358-regulator driver uses a 0.5 V base and 6.25 mV selector steps. */
#define MODEM_VMODEM_SELECTOR 0x15A6U
#define MODEM_VSRAM_SELECTOR  0x1BF8U
#define MODEM_SELECTOR_MASK   0x007FU
#define MODEM_BOOT_SELECTOR   52U
#define MODEM_RAIL_SETTLE_US  2000U
#define PMIC_NORMAL_GENERATION_LIMIT (UINT64_MAX-2U)
typedef char RequestIs64Bytes[(sizeof(MTK_PMIC_BROKER_REQUEST)==64)?1:-1];

enum { SdVmchVoltage, SdVmcVoltage, SdVmchEint, SdVmchEnable, SdVmcEnable, SdRegisterCount };
static const struct {
  uint32_t Address,Mask,Enabled;
} SdRegisters[] = {
  {0x1E48U,0x700U,0x500U},  /* VMCH 3.3 V */
  {0x1E4CU,0xFFFU,0xD00U},  /* VMC 3.3 V */
  {0x1D70U,5U,1U},          /* VMCH_EINT_LOW */
  {0x1CD8U,1U,1U},          /* VMCH enable */
  {0x1CC4U,1U,1U}           /* VMC enable */
};
typedef struct { uint8_t Register,DelayAfter; uint16_t Mask; } SD_POWER_STEP;
static const SD_POWER_STEP SdEnableSteps[] = {
  {SdVmchVoltage,0,0x700U}, {SdVmcVoltage,0,0xFFFU}, {SdVmchEint,0,4U},
  {SdVmchEnable,0,1U}, {SdVmchEint,0,1U}, {SdVmcEnable,0,1U}
};
static const SD_POWER_STEP SdReleaseSteps[] = {
  {SdVmcEnable,0,1U}, {SdVmchEnable,1,1U}, {SdVmchEint,0,5U},
  {SdVmcVoltage,0,0xFFFU}, {SdVmchVoltage,0,0x700U}
};

#define CONN_VS2_VOTER       0x1724U
#define CONN_VS2_VOTER_SET   0x1726U
#define CONN_VS2_VOTER_CLEAR 0x1728U
#define CONN_VS2_VOTE        0x10U

/* See MtkConnRails.c for the original WMT power sequences. Each row owns
 * only the stock target field and can restore the value first observed. */
static const struct {
  uint16_t Address,Mask,Target;
} ConnRegisters[] = {
  {0x1C58U,1U,1U}, {0x1C5AU,3U,3U}, {0x1C60U,3U,2U},
  {0x1E8CU,0xF0FU,0xC00U},                   /* VCN18 1.8 V */
  {0x1D1CU,1U,1U}, {0x1D1EU,3U,3U}, {0x1D24U,3U,2U},
  {0x1E28U,0x30FU,0x100U},                   /* VCN33_BT 3.3 V */
  {0x172AU,0xFFFFU,0x46U}, {0x172EU,0xFFFFU,0x4DU}, {0x170AU,0xFFFFU,0x46U},
  {CONN_VS2_VOTER,CONN_VS2_VOTE,CONN_VS2_VOTE},
  {MTK_VCN28_ENABLE,1U,1U}, {MTK_VCN28_OP_ENABLE,3U,3U},
  {MTK_VCN28_OP_CONFIG,3U,0U}
};
typedef char ConnRegisterCountMatches[
  sizeof(ConnRegisters)/sizeof(*ConnRegisters)==MTK_PMIC_CONN_REG_COUNT?1:-1];

static uint32_t ConnRegisterIndex(uint32_t Address)
{
  uint32_t Index;
  for (Index=0U; Index<MTK_PMIC_CONN_REG_COUNT; ++Index) {
    if (ConnRegisters[Index].Address==Address) break;
  }
  return Index;
}

/* Stock selects VCN33 in 0x300 and keeps the fine adjustment below it
 * (mt6358-regulator.c:789-792); older MtkConn drivers clear the adjustment. */
static int ConnTarget(uint32_t Index,uint32_t Saved,uint32_t Wanted)
{
  return Wanted==ConnRegisters[Index].Target ||
         (ConnRegisters[Index].Address==0x1E28U &&
          Wanted==(ConnRegisters[Index].Target|(Saved&0xFU)));
}

static int ConnReadable(uint32_t Address)
{
  return Address==0x1C66U || Address==0x1D2CU || Address==0x1D2AU /* Wi-Fi vote */ ||
         Address==0x1720U || Address==MTK_VCN28_STATUS ||
         ConnRegisterIndex(Address)<MTK_PMIC_CONN_REG_COUNT;
}

static int ConnVoterAlias(uint32_t Address)
{
  return Address==CONN_VS2_VOTER_SET || Address==CONN_VS2_VOTER_CLEAR;
}

static uint32_t ConnWriteIndex(uint32_t Address)
{
  if (Address==CONN_VS2_VOTER) return MTK_PMIC_CONN_REG_COUNT;
  return ConnRegisterIndex(ConnVoterAlias(Address)?CONN_VS2_VOTER:Address);
}

static int SdPowerOperation(uint32_t Operation)
{
  return Operation==MtkPmicBrokerAcquireSdPower || Operation==MtkPmicBrokerReleaseSdPower;
}

static const SD_POWER_STEP *SdPowerStep(const MTK_PMIC_BROKER *Core)
{
  uint32_t Index=Core->SdStage-SdRegisterCount;
  if (Core->Operation==MtkPmicBrokerAcquireSdPower)
    return Index<sizeof(SdEnableSteps)/sizeof(*SdEnableSteps)?&SdEnableSteps[Index]:NULL;
  return Index<sizeof(SdReleaseSteps)/sizeof(*SdReleaseSteps)?&SdReleaseSteps[Index]:NULL;
}

static int Valid(const MTK_PMIC_BROKER *Core)
{
  return Core!=NULL && Core->Signature==MTK_PMIC_BROKER_SIGNATURE;
}
static uint32_t AllowedMask(uint32_t Address)
{
  if (Address==0x1508U || Address==0x1BC8U) return 1U;
  if (Address==0x1526U || Address==0x1BF4U) return 0x7FU;
  return 0U;
}
static int Readable(uint32_t Address)
{
  /* MT6366 TOPSTATUS is a read-only power-button snapshot. */
  return Address==0x28U || AllowedMask(Address)!=0U || Address==0x1520U ||
         Address==0x1BE4U || Address==0x1BE2U;
}
typedef struct {
  uint16_t Alias,Base,Mask;
  uint8_t Set;
} PMIC_GAUGE_ALIAS;

static const PMIC_GAUGE_ALIAS GaugeAliases[] = {
  {0x012CU,0x012AU,0x0004U,1U}, {0x012EU,0x012AU,0x0004U,0U},
  {0x010EU,0x010CU,0x0010U,1U}, {0x0110U,0x010CU,0x0010U,0U}
};

static const PMIC_GAUGE_ALIAS *GaugeAlias(uint32_t Address)
{
  uint32_t Index;
  for (Index=0U;Index<sizeof(GaugeAliases)/sizeof(*GaugeAliases);++Index)
    if (GaugeAliases[Index].Alias==Address) return &GaugeAliases[Index];
  return NULL;
}

static int OtpFuseRowAllowed(uint32_t Value)
{
  /* mt6366-e-data at 0x40 is six words. Keep 0x4C and 0x4E inaccessible. */
  return (Value&1U)==0U && ((Value>=0x40U && Value<=0x4AU) ||
         (Value>=PMIC_OTP_FUSE_ROW_FIRST && Value<=PMIC_OTP_FUSE_ROW_LAST));
}

static int AdcRequestAllowed(uint32_t Version,uint32_t Address,uint32_t Value)
{
  if (Version==MTK_PMIC_BROKER_VERSION_ACCDET)
    return Address==MTK_PMIC_ACCDET_REQUEST_ADDRESS && Value==MTK_PMIC_ACCDET_REQUEST_BIT;
  if (Version!=MTK_PMIC_BROKER_VERSION_GAUGE) return 0;
  /* mt6358_auxadc_regs_tbl: VCORE, VPROC, VGPU use RQST1 bits 8..10. */
  if (Address==PMIC_AUXADC_BUCK_REQUEST)
    return Value==0x100U || Value==0x200U || Value==0x400U;
  return Address==PMIC_AUXADC_REQUEST && Value!=0U &&
         (Value&~PMIC_AUXADC_REQUEST_MASK)==0U && (Value&(Value-1U))==0U;
}

static int GaugeReadable(uint32_t Address)
{
  return Address==PMIC_GAUGE_CTRL || Address==PMIC_GAUGE_CURRENT ||
         Address==PMIC_AUXADC_REQUEST || Address==PMIC_AUXADC_BAT_VOLTAGE ||
         Address==PMIC_AUXADC_BUCK_REQUEST || Address==0x0D9AU ||
         Address==0x10D4U ||
         Address==0x10D6U || Address==0x10D8U ||
         Address==PMIC_AUXADC_BAT_TEMP || Address==PMIC_AUXADC_CHIP_TEMP ||
         Address==PMIC_AUXADC_BIF_VOLTAGE || Address==PMIC_AUXADC_BIF_CONTROL ||
         Address==0x012AU || Address==0x010CU ||
         Address==PMIC_AUXADC_DIE_TEMP_TRIM || Address==PMIC_AUXADC_TEMP_REF_TRIM ||
         Address==PMIC_AUXADC_TEMP_SLOPE_TRIM || Address==PMIC_OTP_ROW ||
         Address==PMIC_OTP_READ_TRIGGER || Address==PMIC_OTP_READ_ENABLE ||
         Address==PMIC_OTP_READ_DATA || Address==PMIC_OTP_READ_BUSY;
}
static int GaugeControlValueAllowed(uint32_t Value)
{
  return Value==0U || Value==1U || Value==8U || Value==0x8008U;
}
static uint32_t GaugeAliasDesired(const MTK_PMIC_BROKER *Core,
                                  const PMIC_GAUGE_ALIAS *Alias)
{
  return (Core->ReadValue&~Alias->Mask)|(Alias->Set?Alias->Mask:0U);
}

enum { AccdetDisabled, AccdetInitAsserted, AccdetInitCleared, AccdetEnabled };

static unsigned AccdetConfigIndex(uint32_t Address)
{
  const MTK_PMIC_ACCDET_REGISTER *Profile=MtkPmicAccdetProfile();
  unsigned Index;
  for (Index=0;Index<MtkAccdetRegisterCount;++Index)
    if (Profile[Index].Address==Address) break;
  return Index;
}

int MtkPmicBrokerAccdetConfigAddressAllowed(uint32_t Address)
{
  return AccdetConfigIndex(Address)<MtkAccdetRegisterCount;
}

static uint32_t AccdetConfigTarget(const MTK_PMIC_BROKER *Core,unsigned Index)
{
  switch (Core->GaugeWriteData) {
    case MtkAccdetRestore: return Core->AccdetBaseline[Index];
    case MtkAccdetAssertInit: return 2U;
    case MtkAccdetEnable: return 1U;
    case MtkAccdetClearInit:
    case MtkAccdetDisable: return 0U;
    default: return MtkPmicAccdetProfile()[Index].Value;
  }
}

static int AccdetConfigJobAllowed(const MTK_PMIC_BROKER *Core,unsigned Index,
                                  uint32_t Action,uint64_t Now)
{
  if (Index>=MtkAccdetRegisterCount) return 0;
  if (Action==MtkAccdetRestore)
    return Core->AccdetPhase==AccdetDisabled &&
           (Index!=MtkAccdetControlIndex || !(Core->AccdetCaptured&~1U));
  if (Action==MtkAccdetDisable) return Index==MtkAccdetControlIndex;
  int Settled=Now>=Core->AccdetInitUs && Now-Core->AccdetInitUs>=1000U;
  if (Action==MtkAccdetApply) {
    if (Index==MtkAccdetControlIndex) return Core->AccdetCaptured==0U;
    if (!(Core->AccdetCaptured&1U)) return 0;
    if (Index<MtkAccdetBeforeInitCount) return Core->AccdetPhase==AccdetDisabled;
    return Core->AccdetPhase==AccdetInitCleared && Settled;
  }
  if (Index!=MtkAccdetControlIndex) return 0;
  if (Action==MtkAccdetAssertInit)
    return Core->AccdetPhase==AccdetDisabled &&
           Core->AccdetCaptured==((1U<<MtkAccdetBeforeInitCount)-1U);
  if (Action==MtkAccdetClearInit)
    return Core->AccdetPhase==AccdetInitAsserted && Settled && Now-Core->AccdetInitUs>=2000U;
  if (Action==MtkAccdetEnable)
    return Core->AccdetPhase==AccdetInitCleared && Settled &&
           Core->AccdetCaptured==((1U<<MtkAccdetRegisterCount)-1U);
  return 0;
}

static int AccdetConfigWriteAllowed(const MTK_PMIC_BROKER *Core)
{
  unsigned Index=AccdetConfigIndex(Core->Address);
  if (!Core->GaugeLeaseToken || Index>=MtkAccdetRegisterCount ||
      !(Core->AccdetCaptured&(1U<<Index)) ||
      Core->Mask!=MtkPmicAccdetProfile()[Index].Mask) return 0;
  return Core->RequestedValue==((Core->ReadValue&~Core->Mask)|AccdetConfigTarget(Core,Index));
}

static int GaugeWriteAllowed(const MTK_PMIC_BROKER *Core)
{
  const PMIC_GAUGE_ALIAS *Alias;
  if (Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_ACCDET_CONFIG)
    return AccdetConfigWriteAllowed(Core);
  if (Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_ACCDET_TRIM)
    return Core->GaugeLeaseToken && Core->Mask==0xFFFFU && Core->Address==PMIC_OTP_ROW &&
           Core->RequestedValue==MTK_PMIC_ACCDET_TRIM_ROW;
  if (Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_ACCDET)
    return Core->GaugeLeaseToken && Core->Mask==0xFFFFU &&
           AdcRequestAllowed(Core->ProtocolVersion,Core->Address,Core->RequestedValue);
  if (Core->ProtocolVersion!=MTK_PMIC_BROKER_VERSION_GAUGE || !Core->GaugeLeaseToken)
    return 0;
  Alias=GaugeAlias(Core->Address);
  if (Alias!=NULL)
    return Core->Mask==Alias->Mask && Core->GaugeWriteData==Alias->Mask &&
           Core->RequestedValue==GaugeAliasDesired(Core,Alias);
  if (Core->Address==PMIC_GAUGE_CTRL)
    return Core->Mask==PMIC_GAUGE_CONTROL_MASK &&
           GaugeControlValueAllowed(Core->RequestedValue);
  if (Core->Address==PMIC_AUXADC_BIF_CONTROL)
    return Core->Mask==PMIC_AUXADC_BIF_DISABLE &&
           Core->RequestedValue<=0xFFFFU &&
           ((Core->RequestedValue^Core->ReadValue)&~PMIC_AUXADC_BIF_DISABLE)==0U;
  if (Core->Address==PMIC_OTP_ROW)
    return Core->Mask==0xFFFFU && OtpFuseRowAllowed(Core->RequestedValue);
  if (Core->Address==PMIC_OTP_READ_TRIGGER || Core->Address==PMIC_OTP_READ_ENABLE)
    return Core->Mask==0xFFFFU && Core->RequestedValue<=1U;
  return Core->Mask==0xFFFFU && AdcRequestAllowed(Core->ProtocolVersion,Core->Address,Core->RequestedValue);
}
/* MT6366 codec uplink fields used by the stock mt6358 driver for an analog
 * microphone (snd_soc_mt6366/mt6358.c: codec_init_reg, capture_gpio_set/
 * reset, the AIF1TX supplies, mt_adc_supply_event, mt6358_amic_enable/
 * disable and mtkaif_tx_enable/disable for MTKAIF protocol 1). */
enum { AudioAny=0, AudioSetOnly, AudioClearOnly, AudioListed, AudioReadOnly };
static const struct {
  uint16_t Address,Mask;
  uint8_t Kind;
} AudioRegisters[] = {
  {0x0030U,0x0FF0U,AudioSetOnly},   /* SMT_CON1 audio pad schmitt */
  {0x0088U,0xF000U,AudioClearOnly}, /* GPIO_DIR0 MISO pads input */
  {0x00DEU,0xFFFFU,AudioListed},    /* GPIO_MODE3 MISO pads: 0 or 0x0249 */
  {0x07ACU,0x2000U,AudioAny},       /* DCXO_CW14 RG_XO_AUDIO_EN_M */
  {0x1AC4U,0x0001U,AudioSetOnly},   /* LDO_VAUD28_CON0 enable, always-on */
  {0x220CU,0x0006U,AudioAny},       /* AUD_TOP_CKPDN_CON0 AUD_CK, AUDIF_CK */
  {0x2288U,0x0001U,AudioAny},       /* AFE_UL_DL_CON0 AFE_ON */
  {0x228CU,0xFFFFU,AudioClearOnly}, /* AFE_UL_SRC_CON0_H */
  {0x228EU,0xFFFFU,AudioAny},       /* AFE_UL_SRC_CON0_L */
  {0x2292U,0x00ADU,AudioAny},       /* AUDIO_TOP_CON0 uplink PDN bits */
  {0x22B4U,0xFFFFU,AudioClearOnly}, /* AFE_ADDA_MTKAIF_CFG0 protocol 1 */
  {0x22CCU,0xFF00U,AudioListed},    /* AFE_AUD_PAD_TOP TX: 0x31 or 0x30 */
  {0x2388U,0xFFFDU,AudioAny},       /* AUDENC_ANA_CON0 L PGA/ADC */
  {0x238AU,0xFFFDU,AudioAny},       /* AUDENC_ANA_CON1 R PGA/ADC */
  {0x238EU,0xFFFFU,AudioClearOnly}, /* AUDENC_ANA_CON3 ADC clock 13 MHz */
  {0x2394U,0x0003U,AudioAny},       /* AUDENC_ANA_CON6 CLKSQ */
  {0x239AU,0xFFFFU,AudioListed},    /* AUDENC_ANA_CON9 MICBIAS0 off/1.9 V */
  {0x239CU,0x0001U,AudioClearOnly}, /* AUDENC_ANA_CON10 MICBIAS1 off */
  {0x23A0U,0x0000U,AudioReadOnly},  /* AUDENC_ANA_CON12 ADC RC status */
  {0x2422U,0x0030U,AudioAny},       /* AUDDEC_ANA_CON13 AUDGLB, ADC CLKGEN */
  {0x2424U,0x2500U,AudioAny}        /* AUDDEC_ANA_CON14 LCLDO_ENC */
};
#define AUDIO_REGISTER_COUNT (sizeof(AudioRegisters)/sizeof(*AudioRegisters))

static uint32_t AudioRegisterIndex(uint32_t Address)
{
  uint32_t Index;
  for (Index=0U; Index<AUDIO_REGISTER_COUNT; ++Index) {
    if (AudioRegisters[Index].Address==Address) break;
  }
  return Index;
}
int MtkPmicBrokerAccdetStateAddressAllowed(uint32_t Address)
{
  return Address==MTK_PMIC_ACCDET_ENABLE_ADDRESS ||
         Address==MTK_PMIC_ACCDET_IRQ_ADDRESS || Address==MTK_PMIC_ACCDET_AB_ADDRESS;
}
int MtkPmicBrokerAudioAddressAllowed(uint32_t Address)
{
  return AudioRegisterIndex(Address)<AUDIO_REGISTER_COUNT;
}
/* MT6366 HPL/HPR playback supplies and signal path from mt6358.c
 * mt_aif_in_event, the DL supplies and mtk_hp_enable/disable. Protect
 * the headphone short-circuit controls and factory/customer trim. */
static const struct {
  uint16_t Address,Mask;
} HeadphoneRegisters[] = {
  {0x0030U,0x0FF0U}, /* Audio pad Schmitt */
  {0x0088U,0x0F00U}, /* MOSI boot-strap inputs */
  {0x00D8U,0x0FFFU}, /* MOSI MTKAIF function */
  {0x07ACU,0x2000U}, /* Audio DCXO buffer */
  {0x1AC4U,0x0001U}, /* VAUD28 always on */
  {0x220CU,0x0066U}, /* AUD, AUDIF, ZCD13M, AUDNCP clock gates */
  {0x223AU,0x0001U}, /* NCP divider change */
  {0x223CU,0x0001U}, /* NCP 600 kHz clock */
  {0x223EU,0x01FFU}, /* NCP divider */
  {0x2240U,0x0001U}, /* NCP power down */
  {0x2242U,0x0003U}, /* NCP soft start */
  {0x2288U,0x0001U}, /* AFE_ON */
  {0x228AU,0x0001U}, /* DL SRC enable */
  {0x2290U,0x0001U}, /* Normal DAC input, sine generator off */
  {0x2292U,0x00C4U}, /* AFE_CTL, DAC_CTL, PWR_CLK_DIS */
  {0x2296U,0xFFFFU}, /* SDM scrambler and L channel polarity */
  {0x229AU,0x000FU}, /* SDM FIFO */
  {0x22B4U,0x81E3U}, /* MTKAIF RX protocol 1, no inversion or test path */
  {0x2394U,0x0003U}, /* CLKSQ, separate from ACCDET discharge */
  {0x2408U,0x0FFFU}, /* DAC and HP output controls, preserve protection */
  {0x240AU,0x3FFFU}, /* Main and auxiliary HP stages, feedback */
  {0x240CU,0xC033U}, /* ESD reference and HP stability */
  {0x2410U,0x0047U}, /* HP output pulldown ramp and CMFB reset */
  {0x241AU,0xFE01U}, /* HP CMFB, aux gain and DAC low-noise mode */
  {0x241EU,0xFF87U}, /* HP bias and ZCD mux */
  {0x2420U,0x01FFU}, /* HP bias setting and IBIST power down */
  {0x2422U,0x0011U}, /* AUDGLB and decoder reset/clock */
  {0x2424U,0x1055U}, /* Headphone LDO supplies */
  {0x2426U,0x0001U}, /* Headphone negative regulator */
  {0x2488U,0x07FFU}, /* ZCD setup */
  {0x248CU,0x0F9FU}  /* Headphone gain, L/R */
};

static uint32_t HeadphoneMask(uint32_t Address)
{
  for (unsigned Index=0;Index<sizeof(HeadphoneRegisters)/sizeof(*HeadphoneRegisters);++Index)
    if (HeadphoneRegisters[Index].Address==Address) return HeadphoneRegisters[Index].Mask;
  return 0;
}

int MtkPmicBrokerHeadphoneAddressAllowed(uint32_t Address)
{
  return HeadphoneMask(Address)!=0U;
}

static int HeadphoneWriteAllowed(uint32_t Address,uint32_t Mask,uint32_t Data)
{
  if (!Mask || (Mask&~HeadphoneMask(Address)) || (Data&~Mask)) return 0;
  switch (Address) {
    case 0x0030U: return Mask==0x0FF0U && Data==0x0FF0U;
    case 0x0088U: return Data==0U;
    case 0x00D8U: return (Mask==0x0FFFU && Data==0x0249U) || (Mask==0x01F8U && Data==0U);
    case 0x1AC4U: return Data==1U;
    case 0x223EU: return Mask==0x01FFU && Data==0x002CU;
    case 0x2242U: return Mask==0x0003U && Data==2U;
    case 0x2290U: case 0x22B4U: return Data==0U;
    case 0x2296U:
      return (Mask==0xFFFFU && (Data==0xCBA0U || Data==0xCBA1U)) ||
             (Mask==0x0400U && Data==0U);
    case 0x229AU: return Mask==0xFU && (Data==0U || Data==3U || Data==6U || Data==11U);
    case 0x2408U: return !(Data&0x0500U); /* Only open or route each DAC. */
    case 0x2410U: return (Data&7U)<=6U;
    case 0x248CU:
      /* The driver currently uses the stock low gain and mute values. */
      return Mask==0x0F9FU && (Data==0x0912U || Data==0x0F9FU);
    default: return 1;
  }
}

static int AudioReadAllowed(uint32_t Version,uint32_t Address)
{
  if (Version==MTK_PMIC_BROKER_VERSION_HEADPHONE)
    return MtkPmicBrokerHeadphoneAddressAllowed(Address);
  if (Version==MTK_PMIC_BROKER_VERSION_AUDIO_DUPLEX)
    return MtkPmicBrokerAudioAddressAllowed(Address) ||
           MtkPmicBrokerHeadphoneAddressAllowed(Address);
  return Version==MTK_PMIC_BROKER_VERSION_AUDIO && MtkPmicBrokerAudioAddressAllowed(Address);
}

/* Mask and data are the two halves of the v6 write value. */
static int AudioWriteAllowed(uint32_t Version,uint32_t Address,uint32_t Mask,uint32_t Data)
{
  if (Version==MTK_PMIC_BROKER_VERSION_HEADPHONE) return HeadphoneWriteAllowed(Address,Mask,Data);
  if (Version==MTK_PMIC_BROKER_VERSION_AUDIO_DUPLEX) {
    if (Address==0x239CU && Mask==1U && Data==1U) return 1;
    return AudioWriteAllowed(MTK_PMIC_BROKER_VERSION_AUDIO,Address,Mask,Data) ||
           HeadphoneWriteAllowed(Address,Mask,Data);
  }
  if (Version!=MTK_PMIC_BROKER_VERSION_AUDIO) return 0;
  uint32_t Index=AudioRegisterIndex(Address);
  if (Index>=AUDIO_REGISTER_COUNT || Mask==0U || Mask>0xFFFFU ||
      (Mask&~(uint32_t)AudioRegisters[Index].Mask)!=0U || (Data&~Mask)!=0U)
    return 0;
  switch (AudioRegisters[Index].Kind) {
    case AudioAny: return 1;
    case AudioSetOnly: return Data==Mask;
    case AudioClearOnly: return Data==0U;
    case AudioListed:
      if (Address==0x00DEU) return Mask==0xFFFFU && (Data==0U || Data==0x0249U);
      if (Address==0x22CCU) return Mask==0xFF00U && (Data==0x3100U || Data==0x3000U);
      return (Data&~0x0021U)==0U;
    default: return 0;
  }
}
static int AudioWriteAllowedCore(const MTK_PMIC_BROKER *Core)
{
  return Core->ProtocolVersion==Core->AudioLeaseVersion && Core->AudioLeaseToken &&
         AudioWriteAllowed(Core->ProtocolVersion,Core->Address,Core->Mask,Core->AudioWriteData) &&
         Core->RequestedValue==((Core->ReadValue&~Core->Mask)|Core->AudioWriteData);
}
static int AudioOperation(uint32_t Operation)
{
  return Operation>=MtkPmicBrokerAcquireAudioLease && Operation<=MtkPmicBrokerBeginAudioWrite;
}

static int NextGeneration(const MTK_PMIC_BROKER *Core,uint32_t Operation,uint64_t *Generation)
{
  uint64_t SdReserve=(Core->SdPowerToken!=0U || Operation==MtkPmicBrokerAcquireSdPower)?1U:0U;
  uint64_t Limit=PMIC_NORMAL_GENERATION_LIMIT-SdReserve;
  if (Operation==MtkPmicBrokerReleaseKeyLease) Limit=UINT64_MAX-SdReserve;
  else if (Operation==MtkPmicBrokerAckKeySnapshot) Limit=UINT64_MAX-1U-SdReserve;
  else if (Operation==MtkPmicBrokerReleaseSdPower)
    Limit=UINT64_MAX-(Core->KeyLeaseToken!=0U)-(Core->KeySnapshotValid!=0U);
  if (Core->Generation>=Limit) return 0;
  *Generation=Core->Generation+1U;
  return 1;
}
static MTK_PMIC_BROKER_RESULT Finish(
  const MTK_PMIC_BROKER *Core, MTK_PMIC_BROKER_REQUEST *Request,
  MTK_PMIC_BROKER_RESULT Result)
{
  if (Request!=NULL) {
    Request->State=Valid(Core)?Core->State:MtkPmicBrokerStateFault;
    Request->Generation=Valid(Core)?Core->Generation:0;
    Request->Result=(uint32_t)Result;
    Request->Address=Valid(Core)&&Core->Operation!=MtkPmicBrokerBeginModemBootRails?Core->Address:0;
    Request->Value=Valid(Core)?Core->Value:0;
  }
  return Result;
}
/* Wire Idle means this request did not run; it does not describe the
 * active journal. Echo the input tuple, never another job's metadata. */
static MTK_PMIC_BROKER_RESULT UnexecutedBusy(MTK_PMIC_BROKER_REQUEST *Request)
{
  Request->State=MtkPmicBrokerStateIdle;
  Request->Result=MtkPmicBrokerResultBusy;
  return MtkPmicBrokerResultBusy;
}

static MTK_PMIC_BROKER_RESULT Fault(MTK_PMIC_BROKER *Core,MTK_PMIC_BROKER_RESULT Result)
{
  /* Never discard a possibly accepted command, data write or response clear. */
  if (Core->State!=MtkPmicBrokerStateFault) Core->FaultCause=(uint32_t)Result;
  Core->State=MtkPmicBrokerStateFault;
  Core->FinalResult=(uint32_t)Result;
  return Result;
}
/* The channel has not reached the phase's state yet. */
static MTK_PMIC_BROKER_RESULT Pending(MTK_PMIC_BROKER *Core,int Expired)
{
  return Expired?Fault(Core,MtkPmicBrokerResultTimeout):MtkPmicBrokerResultInProgress;
}
static MTK_PMIC_BROKER_RESULT Done(MTK_PMIC_BROKER *Core,MTK_PMIC_BROKER_RESULT Result)
{
  /* Reached only after the hardware channel is observed idle. The cached
   * result can await Ack while UFS uses WACS2; it cannot issue a new command. */
  Core->State=MtkPmicBrokerStateDone;
  Core->Phase=PhaseIdle;
  Core->FinalResult=(uint32_t)Result;
  if (Result==MtkPmicBrokerResultSuccess &&
      Core->Operation==MtkPmicBrokerAcquireKeyLease) {
    Core->KeyLeaseState=KeyLeaseActive;
    Core->KeyLeaseToken=Core->Generation;
    Core->KeyLeaseResidualMask=0U;
    Core->LastReleasedLeaseToken=0;
    Core->LastReleasedJobGeneration=0;
  } else if (Result==MtkPmicBrokerResultSuccess &&
             Core->Operation==MtkPmicBrokerReleaseKeyLease) {
    Core->LastReleasedLeaseToken=Core->KeyLeaseToken;
    Core->LastReleasedJobGeneration=Core->Generation;
    Core->KeyLeaseState=KeyLeaseNone;
    Core->KeyLeaseToken=0;
    Core->KeyLeaseBaselineBits=0;
    Core->KeyLeaseOwnedMask=0;
  } else if (Result==MtkPmicBrokerResultSuccess &&
             Core->Operation==MtkPmicBrokerBeginKeySnapshot &&
             Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_KEY_IRQ) {
    Core->KeySnapshotValid=1U;
    Core->KeySnapshotStatus=Core->SnapshotGroupStatus&0xFFFFU;
    Core->KeySnapshotTopStatus=Core->Value&0xFFFFU;
    Core->KeySnapshotToken=Core->Generation;
    Core->KeySnapshotLeaseToken=Core->KeyLeaseToken;
    Core->KeySnapshotAckState=KeyAckNone;
    Core->KeySnapshotAckMask=0U;
    Core->KeyAckWriteMayHaveEffect=0U;
    Core->LastAckedSnapshotToken=0U;
    Core->LastKeyAckJobGeneration=0U;
    Core->LastKeyAckValue=0U;
  } else if (Core->Operation==MtkPmicBrokerAckKeySnapshot &&
             Result==MtkPmicBrokerResultSuccess) {
    Core->KeySnapshotAckState=KeyAckCompleted;
    Core->LastAckedSnapshotToken=Core->KeySnapshotToken;
    Core->LastKeyAckJobGeneration=Core->Generation;
    Core->LastKeyAckValue=Core->Value;
  }
  return Result;
}
static MTK_PMIC_BROKER_RESULT Read(
  MTK_PMIC_BROKER *Core,const MTK_PMIC_BROKER_IO *Io,uint32_t Offset,uint32_t *Value)
{
  MTK_PMIC_BROKER_IO_STATUS Result=Io->Read32(Io->Context,Offset,Value);
  if (Result==MtkPmicBrokerIoBusy) return MtkPmicBrokerResultBusy;
  if (Result!=MtkPmicBrokerIoOk) return Fault(Core,MtkPmicBrokerResultIoError);
  return MtkPmicBrokerResultSuccess;
}
static MTK_PMIC_BROKER_RESULT Write(
  MTK_PMIC_BROKER *Core,const MTK_PMIC_BROKER_IO *Io,uint32_t Offset,uint32_t Value)
{
  MTK_PMIC_BROKER_IO_STATUS Status;
  /* Even Busy on a side-effecting write is uncertain. Never replay it. */
  Core->WriteCallbackActive=1U;
  Status=Io->Write32(Io->Context,Offset,Value);
  Core->WriteCallbackActive=0U;
  if (Status!=MtkPmicBrokerIoOk)
    return Fault(Core,MtkPmicBrokerResultIoError);
  return MtkPmicBrokerResultInProgress;
}
static uint32_t ReadCommandAddress(const MTK_PMIC_BROKER *Core)
{
  if (Core->Operation==MtkPmicBrokerAckKeySnapshot) return PMIC_KEY_STATUS;
  if (Core->Operation==MtkPmicBrokerBeginConnWrite && ConnVoterAlias(Core->Address))
    return CONN_VS2_VOTER;
  if (Core->Operation==MtkPmicBrokerBeginGaugeWrite) {
    const PMIC_GAUGE_ALIAS *Alias=GaugeAlias(Core->Address);
    if (Alias!=NULL) return Alias->Base;
  }
  if (Core->Operation!=MtkPmicBrokerBeginKeySnapshot) return Core->Address;
  switch (Core->SnapshotStage) {
    case 0U: return PMIC_KEY_SUMMARY;
    case 1U: return PMIC_KEY_STATUS;
    case 2U: return PMIC_TOP_STATUS;
    default: return UINT32_MAX;
  }
}

static uint32_t ConnDesired(const MTK_PMIC_BROKER *Core)
{
  return Core->Address==CONN_VS2_VOTER_CLEAR?0U:Core->RequestedValue&Core->Mask;
}

static MTK_PMIC_BROKER_RESULT ReadGaugeAliasWrite(
  MTK_PMIC_BROKER *Core,int Verify)
{
  const PMIC_GAUGE_ALIAS *Alias=GaugeAlias(Core->Address);
  if (Alias==NULL || Core->Mask!=Alias->Mask || Core->GaugeWriteData!=Alias->Mask)
    return Done(Core,MtkPmicBrokerResultInvalid);
  if (!Verify) {
    Core->RequestedValue=GaugeAliasDesired(Core,Alias);
    Core->Value=Core->GaugeWriteData;
    if (Core->ReadValue==Core->RequestedValue)
      return Done(Core,MtkPmicBrokerResultSuccess);
    Core->Phase=PhaseWriteData;
    return MtkPmicBrokerResultInProgress;
  }
  Core->Value=Core->GaugeWriteData;
  return Done(Core,Core->ReadValue==Core->RequestedValue?
      MtkPmicBrokerResultSuccess:MtkPmicBrokerResultIoError);
}

static MTK_PMIC_BROKER_RESULT ReadConnWrite(
  MTK_PMIC_BROKER *Core,int Verify)
{
  uint32_t Index=ConnWriteIndex(Core->Address);
  if (Index>=MTK_PMIC_CONN_REG_COUNT) return Fault(Core,MtkPmicBrokerResultIoError);
  uint32_t Bit=1U<<Index, Live=Core->ReadValue&Core->Mask, Wanted=ConnDesired(Core);
  uint32_t Saved=(Core->ConnCaptured&Bit)?Core->ConnBaseline[Index]:Live;
  // The board marks VCN28 always-on. Restore its inherited mode fields, and
  // allow only enable=1 even if firmware inherited the supply disabled.
  if (Core->Address==MTK_VCN28_ENABLE) Saved=1U;

  if (!Verify) {
    if ((!ConnVoterAlias(Core->Address) &&
         ((Core->ReadValue^Core->RequestedValue)&~Core->Mask)!=0U) ||
        (Wanted!=Saved && !ConnTarget(Index,Saved,Wanted)))
      return Done(Core,MtkPmicBrokerResultInvalid);
    Core->ConnBaseline[Index]=(uint16_t)Saved;
    Core->ConnCaptured|=Bit;
    if (Live!=Wanted) {
      /* Preserve the original field even when the write response is lost. */
      Core->ConnDirty|=Bit;
      Core->Phase=PhaseWriteData;
      return MtkPmicBrokerResultInProgress;
    }
  }
  if (Live==Saved) Core->ConnDirty&=~Bit;
  else Core->ConnDirty|=Bit;
  return Done(Core,Live==Wanted?MtkPmicBrokerResultSuccess:MtkPmicBrokerResultIoError);
}

static MTK_PMIC_BROKER_RESULT ReadAccdetConfig(MTK_PMIC_BROKER *Core,
                                                  const MTK_PMIC_BROKER_IO *Io,int Verify)
{
  unsigned Index=AccdetConfigIndex(Core->Address);
  uint32_t Action=Core->GaugeWriteData;
  if (Index>=MtkAccdetRegisterCount) return Fault(Core,MtkPmicBrokerResultIoError);
  uint32_t Bit=1U<<Index;
  uint32_t Live=Core->ReadValue&Core->Mask;
  if (!Verify) {
    if (!(Core->AccdetCaptured&Bit)) {
      if (Action==MtkAccdetRestore || Action==MtkAccdetDisable)
        return Done(Core,MtkPmicBrokerResultSuccess);
      /* The stock detached state may have EINT0 enabled. Never take a live
       * software detector, EINT1 or another owner's initialization pulse. */
      if (Index==MtkAccdetControlIndex && (Core->ReadValue&0x003BU))
        return Done(Core,MtkPmicBrokerResultInvalid);
      Core->AccdetBaseline[Index]=(uint16_t)Live;
      Core->AccdetCaptured|=Bit;
    }
    Core->RequestedValue=(Core->ReadValue&~Core->Mask)|AccdetConfigTarget(Core,Index);
    if (Core->RequestedValue!=Core->ReadValue) {
      Core->Phase=PhaseWriteData;
      return MtkPmicBrokerResultInProgress;
    }
  }
  if (Live!=(Core->RequestedValue&Core->Mask)) return Done(Core,MtkPmicBrokerResultIoError);
  if (Action==MtkAccdetRestore) Core->AccdetCaptured&=~Bit;
  if (Index==MtkAccdetControlIndex) {
    Core->AccdetInitUs=Io->NowUs(Io->Context);
    Core->AccdetPhase=Action==MtkAccdetEnable?AccdetEnabled:
                      Action==MtkAccdetAssertInit?AccdetInitAsserted:
                      Action==MtkAccdetClearInit?AccdetInitCleared:AccdetDisabled;
  }
  return Done(Core,MtkPmicBrokerResultSuccess);
}

static MTK_PMIC_BROKER_RESULT NextSdPowerStage(
  MTK_PMIC_BROKER *Core,const MTK_PMIC_BROKER_IO *Io)
{
  ++Core->SdStage;
  if (Core->SdStage<SdRegisterCount) {
    Core->Address=SdRegisters[Core->SdStage].Address;
  } else {
    const SD_POWER_STEP *Step=SdPowerStep(Core);
    if (Step==NULL) {
      if (Core->Operation==MtkPmicBrokerAcquireSdPower) {
        Core->SdPowerToken=Core->Generation;
        Core->Value=1U;
      } else {
        Core->SdReleasedToken=Core->SdPowerToken;
        Core->SdReleaseGeneration=Core->Generation;
        Core->SdPowerToken=0U;
        Core->SdBaselineHeld=0U;
        Core->SdTokenOrphaned=0U;
      }
      Core->Address=0U;
      return Done(Core,MtkPmicBrokerResultSuccess);
    }
    Core->Address=SdRegisters[Step->Register].Address;
  }
  Core->StartedUs=Io->NowUs(Io->Context);
  Core->Phase=PhaseReadStart;
  return MtkPmicBrokerResultInProgress;
}

/* A powered card in 1.8 V signalling keeps VMC there: only CMD11 or a power-up
 * moves it (mmc core.c mmc_set_uhs_voltage, mmc_power_up). */
static uint32_t SdOnValue(const MTK_PMIC_BROKER *Core,uint32_t Register)
{
  const uint32_t *Found=Core->SdBaseline;
  if (Register==SdVmcVoltage && Found[SdVmchEnable] && Found[SdVmcEnable] &&
      (Found[SdVmcVoltage]&0xF00U)==0x400U) return Found[SdVmcVoltage];
  return SdRegisters[Register].Enabled;
}

/* A release leaves the rails as found, or off for a power cycle
 * (mtk-mmc.c MMC_POWER_OFF, mt6358-regulator.c mt6358_vmch_eint_disable). */
static uint32_t SdOffValue(const MTK_PMIC_BROKER *Core,uint32_t Register)
{
  return Core->SdCut && Register>SdVmcVoltage?0U:Core->SdBaseline[Register];
}

static MTK_PMIC_BROKER_RESULT ReadSdPower(
  MTK_PMIC_BROKER *Core,const MTK_PMIC_BROKER_IO *Io)
{
  int Acquire=Core->Operation==MtkPmicBrokerAcquireSdPower;
  uint32_t Index=Core->SdStage;
  if (Index<SdRegisterCount) {
    uint32_t Bits=Core->ReadValue&SdRegisters[Index].Mask;
    if (Acquire) {
      /* After an acquire that stopped part way, the rails may already be
       * ours: keep the state found before the first one. */
      if (!Core->SdBaselineHeld) Core->SdBaseline[Index]=Bits;
      if (Index==SdVmcEnable) {
        uint32_t *Saved=Core->SdBaseline;
        /* Linux regulator_set_voltage takes any inherited voltage; only an
         * enable that disagrees with VMCH_EINT_LOW is not ours to take. */
        if ((Saved[SdVmchEint]&1U)!=Saved[SdVmchEnable] ||
            (Saved[SdVmchEnable] && Saved[SdVmchEint]!=1U))
          return Done(Core,MtkPmicBrokerResultWrongState);
      }
    } else if (Bits!=SdOnValue(Core,Index)) {
      Core->SdPowerFault=1U;
      return Done(Core,MtkPmicBrokerResultIoError);
    }
    return NextSdPowerStage(Core,Io);
  }
  const SD_POWER_STEP *Step=SdPowerStep(Core);
  if (Step==NULL) return Fault(Core,MtkPmicBrokerResultIoError);
  Core->Mask=Step->Mask;
  if (Acquire) Core->SdBaselineHeld=1U;
  uint32_t Wanted=Acquire?SdOnValue(Core,Step->Register):SdOffValue(Core,Step->Register);
  Core->RequestedValue=(Core->ReadValue&~Core->Mask)|(Wanted&Core->Mask);
  /* Any other voltage of a rail left on is moved while on, as the MT6358
   * regulator's set_voltage_sel does for mmc_regulator_set_ocr. */
  if (Core->RequestedValue!=Core->ReadValue) {
    Core->Phase=PhaseWriteData;
    return MtkPmicBrokerResultInProgress;
  }
  return NextSdPowerStage(Core,Io);
}

/* Stock md1_pmic_setting_on goes on to the next supply after one it could not
 * set (eccci md_sys1_platform.c), so VSRAM is written either way. */
static MTK_PMIC_BROKER_RESULT ModemRailComplete(MTK_PMIC_BROKER *Core,uint64_t Now)
{
  if ((Core->ReadValue&MODEM_SELECTOR_MASK)!=MODEM_BOOT_SELECTOR) Core->ModemRailFailed=1U;
  if (Core->Address==MODEM_VSRAM_SELECTOR)
    return Done(Core,Core->ModemRailFailed?MtkPmicBrokerResultIoError:MtkPmicBrokerResultSuccess);
  Core->StartedUs=Now;
  Core->Phase=PhaseModemRailDelay;
  return MtkPmicBrokerResultInProgress;
}

static MTK_PMIC_BROKER_RESULT Step(
  MTK_PMIC_BROKER *Core,const MTK_PMIC_BROKER_IO *Io,uint64_t *Sampled)
{
  uint32_t Raw,Fsm;
  uint64_t Now=Io->NowUs(Io->Context);
  if (Sampled!=NULL) *Sampled=Now;
  int Expired;
  const int Conn=Core->Operation==MtkPmicBrokerBeginConnRead ||
                 Core->Operation==MtkPmicBrokerBeginConnWrite;
  MTK_PMIC_BROKER_RESULT Result;
  if (Core->Phase==PhaseModemRailDelay) {
    if (Now<Core->StartedUs) return Done(Core,MtkPmicBrokerResultIoError);
    if (Now-Core->StartedUs<MODEM_RAIL_SETTLE_US) return MtkPmicBrokerResultInProgress;
    Core->Address=MODEM_VSRAM_SELECTOR;
    Core->StartedUs=Now;
    Core->Phase=PhaseReadStart;
    return MtkPmicBrokerResultInProgress;
  }
  if (Core->Phase==PhaseSdPowerDelay) {
    if (Now<Core->StartedUs) {
      Core->SdPowerFault=1U;
      return Done(Core,MtkPmicBrokerResultIoError);
    }
    return Now-Core->StartedUs>=1500U?NextSdPowerStage(Core,Io):MtkPmicBrokerResultInProgress;
  }
  /* Each Step is one PRM call, and the caller can be descheduled between
   * calls. Read the channel first: a transfer that finished while the caller
   * was away is complete, not late. Elapsed time only judges a channel that
   * is still not where this phase needs it. */
  Expired=Now<Core->StartedUs || Now-Core->StartedUs>PMIC_TIMEOUT_US;

  if (Core->Phase==PhaseInitialConnRead || Core->Phase==PhaseReadStart ||
      Core->Phase==PhaseVerifyStart) {
    const int Initial=Core->Phase==PhaseInitialConnRead;
    uint32_t ReadAddress=ReadCommandAddress(Core);
    if (ReadAddress==UINT32_MAX)
      return Fault(Core,MtkPmicBrokerResultIoError);
    /* No command of this phase is out yet. Stock pwrap checks INIT_DONE2
     * (offset 0) and INIT_DONE1 (WACS2 status bit 15) once at probe and then
     * only waits for an idle FSM before each command. A channel that reads
     * not ready here is waited for like a busy FSM, within the phase budget,
     * for every operation; nothing was issued, so it is never a fault by
     * itself. The register each operation samples is unchanged. */
    if (Initial) {
      if (Io->Read32(Io->Context,WACS_STATUS,&Raw)!=MtkPmicBrokerIoOk ||
          Raw==UINT32_MAX || !(Raw&WACS_INIT_DONE))
        return Expired?Fault(Core,MtkPmicBrokerResultTimeout):MtkPmicBrokerResultBusy;
    } else {
      if (!Conn) {
        Result=Read(Core,Io,0U,&Raw);
        if (Result!=MtkPmicBrokerResultSuccess) return Result;
        if (Raw==UINT32_MAX || !(Raw&1U))
          return Expired?Fault(Core,MtkPmicBrokerResultTimeout):MtkPmicBrokerResultBusy;
      }
      Result=Read(Core,Io,WACS_STATUS,&Raw);
      if (Result!=MtkPmicBrokerResultSuccess) return Result;
      if (Raw==UINT32_MAX || !(Raw&WACS_INIT_DONE))
        return Expired?Fault(Core,MtkPmicBrokerResultTimeout):MtkPmicBrokerResultBusy;
    }
    /* An unread response belongs to an unknown client. Never clear it. */
    if (((Raw>>1)&7U)!=0U)
      return Expired?Fault(Core,MtkPmicBrokerResultTimeout):MtkPmicBrokerResultBusy;
    Core->Phase=Core->Phase==PhaseVerifyStart?PhaseVerifyWait:PhaseReadWait;
    return Write(Core,Io,WACS_COMMAND,ReadAddress);
  }
  if (Core->Phase==PhaseWriteData) {
    uint32_t WriteValue=(Core->Operation==MtkPmicBrokerBeginGaugeWrite &&
                         GaugeAlias(Core->Address)!=NULL)?
                        Core->GaugeWriteData:Core->RequestedValue;
    Core->Phase=PhaseWriteCommand;
    return Write(Core,Io,WACS_WRITE_DATA,WriteValue);
  }
  if (Core->Phase==PhaseWriteCommand) {
    Core->Phase=PhaseWriteWait;
    return Write(Core,Io,WACS_COMMAND,0x20000000U|Core->Address);
  }
  if (Core->Phase==PhaseKeyAckWriteData) {
    Core->Phase=PhaseKeyAckWriteCommand;
    return Write(Core,Io,WACS_WRITE_DATA,Core->KeySnapshotAckMask);
  }
  if (Core->Phase==PhaseKeyAckWriteCommand) {
    /* A failed command write may have acknowledged the latched event. Keep
     * the journal faulted and never issue this W1C a second time. */
    Core->KeyAckWriteMayHaveEffect=1U;
    Core->Phase=PhaseKeyAckWriteWait;
    return Write(Core,Io,WACS_COMMAND,0x20000000U|PMIC_KEY_STATUS);
  }
  if (Core->Phase==PhaseReadClear || Core->Phase==PhaseVerifyClear) {
    Core->Phase=Core->Phase==PhaseReadClear?PhaseReadDrain:PhaseVerifyDrain;
    return Write(Core,Io,WACS_VALID_CLEAR,1U);
  }
  Result=Read(Core,Io,WACS_STATUS,&Raw);
  if (Result!=MtkPmicBrokerResultSuccess) return Result;
  if (Raw==UINT32_MAX || !(Raw&WACS_INIT_DONE))
    return Fault(Core,MtkPmicBrokerResultIoError);
  Fsm=(Raw>>1)&7U;
  if (Core->Phase==PhaseReadWait || Core->Phase==PhaseVerifyWait) {
    if (Fsm!=6U) return Pending(Core,Expired);
    Result=Read(Core,Io,WACS_READ_DATA,&Core->ReadValue);
    if (Result!=MtkPmicBrokerResultSuccess) return Result;
    Core->ReadValue&=0xFFFFU;
    Core->Phase=Core->Phase==PhaseReadWait?PhaseReadClear:PhaseVerifyClear;
    return MtkPmicBrokerResultInProgress;
  }
  if (Core->Phase==PhaseReadDrain) {
    if (Fsm!=0U) return Pending(Core,Expired);
    if (Core->Operation==MtkPmicBrokerBeginModemBootRails) {
      Core->RequestedValue=(Core->ReadValue&~MODEM_SELECTOR_MASK)|MODEM_BOOT_SELECTOR;
      if (Core->RequestedValue==Core->ReadValue) return ModemRailComplete(Core,Now);
      Core->Phase=PhaseWriteData;
      return MtkPmicBrokerResultInProgress;
    }
    if (SdPowerOperation(Core->Operation)) return ReadSdPower(Core,Io);
    if (Core->Operation==MtkPmicBrokerBeginConnWrite) return ReadConnWrite(Core,0);
    if (Core->Operation==MtkPmicBrokerBeginGaugeWrite &&
        Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_ACCDET_CONFIG)
      return ReadAccdetConfig(Core,Io,0);
    if (Core->Operation==MtkPmicBrokerBeginGaugeWrite && GaugeAlias(Core->Address)!=NULL)
      return ReadGaugeAliasWrite(Core,0);
    if (Core->Operation==MtkPmicBrokerBeginKeySnapshot) {
      if (Core->SnapshotStage==0U) {
        if ((Core->ReadValue&PMIC_KEY_SUMMARY_GROUP2)!=0U) {
          Core->SnapshotStage=1U;
        } else {
          Core->SnapshotGroupStatus=0U;
          Core->SnapshotStage=2U;
        }
        Core->Phase=PhaseReadStart;
        return MtkPmicBrokerResultInProgress;
      }
      if (Core->SnapshotStage==1U) {
        Core->SnapshotGroupStatus=Core->ReadValue&0xFFFFU;
        Core->SnapshotStage=2U;
        Core->Phase=PhaseReadStart;
        return MtkPmicBrokerResultInProgress;
      }
      if (Core->SnapshotStage==2U) {
        Core->Value=((Core->SnapshotGroupStatus&0xFFFFU)<<16)|
                    (Core->ReadValue&0xFFFFU);
        return Done(Core,MtkPmicBrokerResultSuccess);
      }
      return Fault(Core,MtkPmicBrokerResultIoError);
    }
    if (Core->Operation==MtkPmicBrokerAckKeySnapshot) {
      /* mt6358-irq.c mt6358_irq_sp_handler writes back the whole status it
       * read: a PSC source without a handler must not hold the group. A key
       * edge latched after the snapshot is left for the next one. */
      Core->KeySnapshotAckMask=(Core->KeySnapshotStatus&PMIC_KEY_IRQ_MASK)|
                               (Core->ReadValue&~PMIC_KEY_IRQ_MASK);
      Core->KeySnapshotAckState=KeyAckWriting;
      Core->KeyAckWriteMayHaveEffect=0U;
      if (Core->KeySnapshotAckMask==0U)
        return Done(Core,MtkPmicBrokerResultSuccess);
      Core->Phase=PhaseKeyAckWriteData;
      return MtkPmicBrokerResultInProgress;
    }
    if (Core->Operation==MtkPmicBrokerBeginAudioWrite) {
      /* regmap_update_bits: keep the unmasked bits as read, skip no-ops. */
      Core->RequestedValue=(Core->ReadValue&~Core->Mask)|Core->AudioWriteData;
      Core->Value=Core->ReadValue;
      if (Core->RequestedValue==Core->ReadValue)
        return Done(Core,MtkPmicBrokerResultSuccess);
      Core->Phase=PhaseWriteData;
      return MtkPmicBrokerResultInProgress;
    }
    if (Core->Operation==MtkPmicBrokerBeginRead || Core->Operation==MtkPmicBrokerBeginConnRead ||
        Core->Operation==MtkPmicBrokerBeginGaugeRead || Core->Operation==MtkPmicBrokerBeginAudioRead) {
      Core->Value=Core->ReadValue;
      return Done(Core,MtkPmicBrokerResultSuccess);
    }
    if (Core->Operation==MtkPmicBrokerAcquireKeyLease) {
      /* Bits a failed earlier acquire may have set are ours to restore. */
      uint32_t Residual=Core->KeyLeaseResidualMask&PMIC_KEY_IRQ_MASK;
      Core->KeyLeaseBaselineBits=Core->ReadValue&PMIC_KEY_IRQ_MASK&~Residual;
      Core->KeyLeaseOwnedMask=((~Core->ReadValue)&PMIC_KEY_IRQ_MASK)|Residual;
      Core->RequestedValue=Core->ReadValue|PMIC_KEY_IRQ_MASK;
      Core->Mask=PMIC_KEY_IRQ_MASK;
      if (Core->RequestedValue==Core->ReadValue)
        return Done(Core,MtkPmicBrokerResultSuccess);
      Core->Phase=PhaseWriteData;
      return MtkPmicBrokerResultInProgress;
    }
    if (Core->Operation==MtkPmicBrokerReleaseKeyLease) {
      Core->RequestedValue=Core->ReadValue&~Core->KeyLeaseOwnedMask;
      Core->Mask=Core->KeyLeaseOwnedMask;
      if (Core->RequestedValue==Core->ReadValue)
        return Done(Core,MtkPmicBrokerResultSuccess);
      Core->Phase=PhaseWriteData;
      return MtkPmicBrokerResultInProgress;
    }
    if (Core->Operation==MtkPmicBrokerBeginGaugeWrite &&
        AdcRequestAllowed(Core->ProtocolVersion,Core->Address,Core->RequestedValue)) {
      /* AUXADC_RQST0/1 is a self-clearing W1T trigger; always issue the write. */
      Core->Phase=PhaseWriteData;
      return MtkPmicBrokerResultInProgress;
    }
    if (((Core->RequestedValue^Core->ReadValue)&~Core->Mask)!=0U)
      return Done(Core,MtkPmicBrokerResultInvalid);
    if (Core->RequestedValue==Core->ReadValue)
      return Done(Core,MtkPmicBrokerResultSuccess);
    Core->Phase=PhaseWriteData;
    return MtkPmicBrokerResultInProgress;
  }
  if (Core->Phase==PhaseWriteWait) {
    if (Fsm!=0U) return Pending(Core,Expired);
    if (Core->Operation==MtkPmicBrokerBeginGaugeWrite &&
        AdcRequestAllowed(Core->ProtocolVersion,Core->Address,Core->RequestedValue)) {
      /* AUXADC_RQST0/1 bits self-clear in hardware once conversion starts. */
      return Done(Core,MtkPmicBrokerResultSuccess);
    }
    Core->Phase=PhaseVerifyStart;
    return MtkPmicBrokerResultInProgress;
  }
  if (Core->Phase==PhaseKeyAckWriteWait) {
    if (Fsm!=0U) return Pending(Core,Expired);
    /* W1C has no safe readback: a same-bit event can coalesce with the
     * captured edge while the bit is set. The captured mask is sent once. */
    return Done(Core,MtkPmicBrokerResultSuccess);
  }
  if (Core->Phase==PhaseVerifyDrain) {
    if (Fsm!=0U) return Pending(Core,Expired);
    if (Core->Operation==MtkPmicBrokerBeginModemBootRails) return ModemRailComplete(Core,Now);
    if (Core->Operation==MtkPmicBrokerBeginConnWrite) return ReadConnWrite(Core,1);
    if (Core->Operation==MtkPmicBrokerBeginGaugeWrite && GaugeAlias(Core->Address)!=NULL)
      return ReadGaugeAliasWrite(Core,1);
    if (Core->Operation==MtkPmicBrokerBeginAudioWrite) {
      /* Unmasked bits may hold live status; only the written field is ours. */
      Core->Value=Core->ReadValue;
      return Done(Core,((Core->ReadValue^Core->RequestedValue)&Core->Mask)==0U?
        MtkPmicBrokerResultSuccess:MtkPmicBrokerResultIoError);
    }
    if (Core->Operation==MtkPmicBrokerBeginGaugeWrite) {
      if (Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_ACCDET_CONFIG)
        return ReadAccdetConfig(Core,Io,1);
      return Done(Core,((Core->ReadValue^Core->RequestedValue)&~0x8000U)==0U?
        MtkPmicBrokerResultSuccess:MtkPmicBrokerResultIoError);
    }
    if (SdPowerOperation(Core->Operation)) {
      const SD_POWER_STEP *PowerStep=SdPowerStep(Core);
      if (PowerStep==NULL || ((Core->ReadValue^Core->RequestedValue)&Core->Mask)!=0U) {
        /* The channel is idle. Preserve UFS access and quarantine this lease. */
        Core->SdPowerFault=1U;
        return Done(Core,MtkPmicBrokerResultIoError);
      }
      if (PowerStep->DelayAfter) {
        Core->StartedUs=Now;
        Core->Phase=PhaseSdPowerDelay;
        return MtkPmicBrokerResultInProgress;
      }
      return NextSdPowerStage(Core,Io);
    }
    if (Core->Operation==MtkPmicBrokerAcquireKeyLease) {
      if ((Core->ReadValue&PMIC_KEY_IRQ_MASK)!=PMIC_KEY_IRQ_MASK)
        return Fault(Core,MtkPmicBrokerResultIoError);
      return Done(Core,MtkPmicBrokerResultSuccess);
    }
    if (Core->Operation==MtkPmicBrokerReleaseKeyLease) {
      if ((Core->ReadValue&Core->KeyLeaseOwnedMask)!=0U)
        return Fault(Core,MtkPmicBrokerResultIoError);
      return Done(Core,MtkPmicBrokerResultSuccess);
    }
    return Done(Core,Core->ReadValue==Core->RequestedValue?
      MtkPmicBrokerResultSuccess:MtkPmicBrokerResultIoError);
  }
  return Fault(Core,MtkPmicBrokerResultIoError);
}
void MtkPmicBrokerInitialize(MTK_PMIC_BROKER *Core)
{
  if (Core==NULL) return;
  *Core=(MTK_PMIC_BROKER){0};
  Core->Signature=MTK_PMIC_BROKER_SIGNATURE;
}
int MtkPmicBrokerBlocksUfs(const MTK_PMIC_BROKER *Core)
{
  /* Leases own register fields, not the WACS channel: only an unfinished job
   * holds the channel. The gauge fields are not UFS rails. */
  return !Valid(Core) || Core->Phase!=PhaseIdle ||
         (Core->State!=MtkPmicBrokerStateIdle && Core->State!=MtkPmicBrokerStateDone);
}

/* Metadata Ack of a Done job: retire it and free the journal. */
static void AckDone(MTK_PMIC_BROKER *Core)
{
  Core->LastAckGeneration=Core->Generation;
  if (Core->Operation==MtkPmicBrokerAckKeySnapshot) {
    if (Core->FinalResult==MtkPmicBrokerResultSuccess &&
        Core->KeySnapshotAckState==KeyAckCompleted) {
      Core->KeySnapshotValid=0U;
      Core->KeySnapshotStatus=0U;
      Core->KeySnapshotTopStatus=0U;
      Core->KeySnapshotToken=0U;
      Core->KeySnapshotLeaseToken=0U;
      Core->KeySnapshotAckMask=0U;
      Core->KeySnapshotAckState=KeyAckNone;
    }
  }
  Core->State=MtkPmicBrokerStateIdle;
  Core->FinalResult=MtkPmicBrokerResultSuccess;
  Core->TakenOver=0U;
}

/* A faulted job ends here once WACS2 is idle. Its failure stands; keep the
 * lease state consistent and never let the next job replay its writes. */
static void CloseFault(MTK_PMIC_BROKER *Core)
{
  if (Core->Operation==MtkPmicBrokerAcquireKeyLease &&
      Core->KeyLeaseState==KeyLeaseAcquiring) {
    /* The enable write may have landed: the next lease restores those bits. */
    Core->KeyLeaseResidualMask|=Core->KeyLeaseOwnedMask&PMIC_KEY_IRQ_MASK;
    Core->KeyLeaseState=KeyLeaseNone;
    Core->KeyLeaseOwnedMask=0U;
    Core->KeyLeaseBaselineBits=0U;
  } else if (Core->Operation==MtkPmicBrokerAckKeySnapshot && Core->KeySnapshotValid) {
    if (Core->KeyAckWriteMayHaveEffect) {
      /* The captured W1C may have been sent; it is never sent twice. Count
       * it as sent, so the owner's retry gets the cached acknowledgement. */
      Core->KeySnapshotAckState=KeyAckCompleted;
      Core->LastAckedSnapshotToken=Core->KeySnapshotToken;
      Core->LastKeyAckJobGeneration=Core->Generation;
      Core->LastKeyAckValue=Core->Value;
      Core->FinalResult=MtkPmicBrokerResultSuccess;
    } else {
      Core->KeySnapshotAckState=KeyAckNone;
    }
  }
  Core->Phase=PhaseIdle;
  Core->FaultCause=0U;
  Core->ResumeCount=0U;
  AckDone(Core);
}

/* Put WACS2 back to idle after a fault without replaying anything. A valid
 * response left on the channel belongs to no firmware owner here: the RTC
 * path retires its own before the broker runs, and a UFS one is OtherOwned.
 * Clear it as stock pwrap_leave_fsm_vldclr does. Returns 1 once the faulted
 * job is closed, 0 while the channel is not idle yet. */
static int Recover(MTK_PMIC_BROKER *Core,const MTK_PMIC_BROKER_IO *Io)
{
  uint32_t Raw,Phase=Core->Phase;
  MTK_PMIC_BROKER_IO_STATUS Status;
  if (Core->WriteCallbackActive!=0U ||
      Io->Read32(Io->Context,WACS_STATUS,&Raw)!=MtkPmicBrokerIoOk || Raw==UINT32_MAX)
    return 0;
  if (((Raw>>1)&7U)==6U) {
    Core->Phase=PhaseRecoverClear;
    Core->WriteCallbackActive=1U;
    Status=Io->Write32(Io->Context,WACS_VALID_CLEAR,1U);
    Core->WriteCallbackActive=0U;
    Core->Phase=Phase;
    if (Status!=MtkPmicBrokerIoOk ||
        Io->Read32(Io->Context,WACS_STATUS,&Raw)!=MtkPmicBrokerIoOk || Raw==UINT32_MAX)
      return 0;
  }
  if (((Raw>>1)&7U)!=0U) return 0;
  CloseFault(Core);
  return 1;
}

static void KeepOrphan(MTK_PMIC_BROKER *Core,uint32_t Result)
{
  MTK_PMIC_BROKER_ORPHAN *Orphan=&Core->Orphan[Core->OrphanNext%MTK_PMIC_BROKER_ORPHANS];
  Core->OrphanNext=(Core->OrphanNext+1U)%MTK_PMIC_BROKER_ORPHANS;
  Orphan->Generation=Core->Generation;
  Orphan->Version=Core->ProtocolVersion;
  Orphan->Operation=Core->Operation;
  Orphan->Result=Result;
  Orphan->Address=Core->Operation==MtkPmicBrokerBeginModemBootRails?0U:Core->Address;
  Orphan->Value=Core->Value;
  Orphan->Reserved=0U;
}

static const MTK_PMIC_BROKER_ORPHAN *FindOrphan(const MTK_PMIC_BROKER *Core,uint64_t Generation)
{
  uint32_t Index;
  for (Index=0U;Generation!=0U && Index<MTK_PMIC_BROKER_ORPHANS;++Index)
    if (Core->Orphan[Index].Generation==Generation) return &Core->Orphan[Index];
  return NULL;
}

static int ImmediateLease(uint32_t Operation)
{
  return Operation==MtkPmicBrokerAcquireGaugeLease ||
         Operation==MtkPmicBrokerAcquireConnRails ||
         Operation==MtkPmicBrokerAcquireAudioLease;
}

static int OwnerGone(const MTK_PMIC_BROKER *Core,uint64_t Now)
{
  return Now>=Core->OwnerUs && Now-Core->OwnerUs>MTK_PMIC_BROKER_STALE_US;
}

/* Take over a job whose owner stopped calling. Under the caller's WACS lock,
 * never with a UFS response outstanding. A pending job runs on from its
 * recorded phase with a fresh phase budget, as a Resume would give it, so
 * an issued command is completed, never replayed. */
static void ServiceStale(MTK_PMIC_BROKER *Core,const MTK_PMIC_BROKER_IO *Io,int OtherOwned)
{
  uint64_t Start=Io->NowUs(Io->Context),Now=Start;
  if (OtherOwned || Core->State==MtkPmicBrokerStateIdle || Core->WriteCallbackActive!=0U)
    return;
  if (Now<Core->OwnerUs) Core->OwnerUs=Now;
  if (!OwnerGone(Core,Now)) return;
  if (Core->State==MtkPmicBrokerStatePending && !Core->TakenOver) {
    Core->TakenOver=1U;
    Core->StartedUs=Now;
  }
  while (Core->State==MtkPmicBrokerStatePending && Now-Start<PMIC_SERVICE_US) {
    (void)Step(Core,Io,&Now);
    /* A settle delay outlasts the slice: the next call looks at it again. */
    if (Core->Phase==PhaseSdPowerDelay || Core->Phase==PhaseModemRailDelay) break;
  }
  if (Core->State==MtkPmicBrokerStateFault) {
    uint32_t Cause=Core->FaultCause?Core->FaultCause:Core->FinalResult;
    const int KeyAckSent=Core->Operation==MtkPmicBrokerAckKeySnapshot &&
                         Core->KeySnapshotValid && Core->KeyAckWriteMayHaveEffect;
    if (Cause==MtkPmicBrokerResultSuccess || Cause==MtkPmicBrokerResultInProgress)
      Cause=MtkPmicBrokerResultIoError;
    if (!Recover(Core,Io)) return;
    KeepOrphan(Core,KeyAckSent?MtkPmicBrokerResultSuccess:Cause);
    return;
  }
  if (Core->State!=MtkPmicBrokerStateDone) return;
  if (ImmediateLease(Core->Operation)) {
    /* A grant nobody acknowledged touched no register: withdraw it. A late
     * Ack then fails and the owner asks again. */
    if (Core->Operation==MtkPmicBrokerAcquireGaugeLease) Core->GaugeLeaseToken=0U;
    else if (Core->Operation==MtkPmicBrokerAcquireConnRails) Core->ConnLeaseToken=0U;
    else Core->AudioLeaseToken=0U;
    Core->State=MtkPmicBrokerStateIdle;
    Core->FinalResult=MtkPmicBrokerResultSuccess;
    Core->TakenOver=0U;
    return;
  }
  /* The owner may never have learned the generation (a lost Begin reply):
   * its next acquire is given the held SD rails. */
  if (Core->Operation==MtkPmicBrokerAcquireSdPower && Core->SdPowerToken==Core->Generation)
    Core->SdTokenOrphaned=1U;
  KeepOrphan(Core,Core->FinalResult);
  AckDone(Core);
}

int MtkPmicBrokerService(MTK_PMIC_BROKER *Core,const MTK_PMIC_BROKER_IO *Io,int OtherOwned)
{
  if (!Valid(Core) || Io==NULL || Io->Read32==NULL || Io->Write32==NULL || Io->NowUs==NULL)
    return 1;
  if (Core->State<=MtkPmicBrokerStateFault &&
      !((Core->State==MtkPmicBrokerStateIdle || Core->State==MtkPmicBrokerStateDone) &&
        Core->Phase!=PhaseIdle))
    ServiceStale(Core,Io,OtherOwned);
  return MtkPmicBrokerBlocksUfs(Core);
}

static int WireOperationSupported(uint32_t Version,uint32_t Operation)
{
  if (Operation==MtkPmicBrokerResume)
    return Version>=MTK_PMIC_BROKER_VERSION &&
           Version<=MTK_PMIC_BROKER_VERSION_MODEM_BOOT_RAILS;
  switch (Version) {
    case MTK_PMIC_BROKER_VERSION: return Operation<=MtkPmicBrokerBeginKeySnapshot;
    case MTK_PMIC_BROKER_VERSION_KEY_IRQ: return Operation<=MtkPmicBrokerAckKeySnapshot;
    case MTK_PMIC_BROKER_VERSION_SD_POWER:
      return SdPowerOperation(Operation) || Operation==MtkPmicBrokerQuery ||
             Operation==MtkPmicBrokerStep || Operation==MtkPmicBrokerAck;
    case MTK_PMIC_BROKER_VERSION_CONN_RAILS:
      return (Operation>=MtkPmicBrokerAcquireConnRails && Operation<=MtkPmicBrokerBeginConnWrite) ||
             Operation==MtkPmicBrokerQuery || Operation==MtkPmicBrokerStep || Operation==MtkPmicBrokerAck;
    case MTK_PMIC_BROKER_VERSION_GAUGE:
      return (Operation>=MtkPmicBrokerAcquireConnRails && Operation<=MtkPmicBrokerBeginGaugeWrite) ||
             Operation==MtkPmicBrokerQuery || Operation==MtkPmicBrokerStep || Operation==MtkPmicBrokerAck;
    case MTK_PMIC_BROKER_VERSION_ACCDET_CONFIG:
      return Operation==MtkPmicBrokerBeginGaugeWrite || Operation==MtkPmicBrokerQuery ||
             Operation==MtkPmicBrokerStep || Operation==MtkPmicBrokerAck;
    case MTK_PMIC_BROKER_VERSION_ACCDET_STATE:
      return Operation==MtkPmicBrokerBeginGaugeRead || Operation==MtkPmicBrokerQuery ||
             Operation==MtkPmicBrokerStep || Operation==MtkPmicBrokerAck;
    case MTK_PMIC_BROKER_VERSION_ACCDET_TRIM:
      return Operation==MtkPmicBrokerBeginGaugeWrite || Operation==MtkPmicBrokerQuery ||
             Operation==MtkPmicBrokerStep || Operation==MtkPmicBrokerAck;
    case MTK_PMIC_BROKER_VERSION_ACCDET:
      return Operation==MtkPmicBrokerBeginGaugeRead || Operation==MtkPmicBrokerBeginGaugeWrite ||
             Operation==MtkPmicBrokerQuery || Operation==MtkPmicBrokerStep || Operation==MtkPmicBrokerAck;
    case MTK_PMIC_BROKER_VERSION_MODEM_BOOT_RAILS:
      return Operation==MtkPmicBrokerBeginModemBootRails || Operation==MtkPmicBrokerQuery ||
             Operation==MtkPmicBrokerStep || Operation==MtkPmicBrokerAck;
    case MTK_PMIC_BROKER_VERSION_HEADPHONE:
    case MTK_PMIC_BROKER_VERSION_AUDIO:
    case MTK_PMIC_BROKER_VERSION_AUDIO_DUPLEX:
      return AudioOperation(Operation) || Operation==MtkPmicBrokerQuery ||
             Operation==MtkPmicBrokerStep || Operation==MtkPmicBrokerAck;
    default: return 0;
  }
}

MTK_PMIC_BROKER_RESULT MtkPmicBrokerHandle(
  MTK_PMIC_BROKER *Core,const MTK_PMIC_BROKER_IO *Io,int OtherOwned,
  MTK_PMIC_BROKER_REQUEST *Request)
{
  uint32_t Operation,Version;
  uint64_t InputGeneration,NewGeneration;
  MTK_PMIC_BROKER_RESULT Result;
  if (!Valid(Core) || Io==NULL || Io->Read32==NULL || Io->Write32==NULL ||
      Io->NowUs==NULL || Request==NULL)
    return Finish(Core,Request,MtkPmicBrokerResultInvalid);
  Operation=Request->Operation;
  Version=Request->Version;
  InputGeneration=Request->Generation;
  if (Request->Size!=sizeof(*Request) || !WireOperationSupported(Version,Operation) ||
      Request->Flags || Request->State || Request->Result ||
      Request->Reserved0 || Request->Reserved[0] || Request->Reserved[1] || Request->Reserved[2])
    return Finish(Core,Request,MtkPmicBrokerResultInvalid);
  if (Operation==MtkPmicBrokerQuery && Version!=MTK_PMIC_BROKER_VERSION) {
    /* This is a wire-capability probe only. It never samples hardware or
     * changes the current journal. */
    if (InputGeneration || Request->Address || Request->Value)
      return Finish(Core,Request,MtkPmicBrokerResultInvalid);
    Request->State=MtkPmicBrokerStateIdle;
    Request->Generation=0U;
    Request->Result=MtkPmicBrokerResultSuccess;
    Request->Address=0U;
    Request->Value=0U;
    if (Version==MTK_PMIC_BROKER_VERSION_KEY_IRQ)
      Request->Flags=MTK_PMIC_BROKER_CAP_KEY_IRQ_LEASE | MTK_PMIC_BROKER_CAP_CAPTURED_KEY_ACK;
    else if (Version==MTK_PMIC_BROKER_VERSION_SD_POWER)
      Request->Flags=MTK_PMIC_BROKER_CAP_SD_POWER_LEASE | MTK_PMIC_BROKER_CAP_SD_POWER_CUT;
    else if (Version==MTK_PMIC_BROKER_VERSION_CONN_RAILS)
      Request->Flags=MTK_PMIC_BROKER_CAP_CONN_RAIL_LEASE;
    else if (Version==MTK_PMIC_BROKER_VERSION_ACCDET_CONFIG)
      Request->Flags=MTK_PMIC_BROKER_CAP_ACCDET_CONFIG;
    else if (Version==MTK_PMIC_BROKER_VERSION_ACCDET_STATE)
      Request->Flags=MTK_PMIC_BROKER_CAP_ACCDET_STATE;
    else if (Version==MTK_PMIC_BROKER_VERSION_ACCDET_TRIM)
      Request->Flags=MTK_PMIC_BROKER_CAP_ACCDET_TRIM;
    else if (Version==MTK_PMIC_BROKER_VERSION_ACCDET)
      Request->Flags=MTK_PMIC_BROKER_CAP_ACCDET_ADC;
    else if (Version==MTK_PMIC_BROKER_VERSION_HEADPHONE)
      Request->Flags=MTK_PMIC_BROKER_CAP_HEADPHONE;
    else if (Version==MTK_PMIC_BROKER_VERSION_AUDIO)
      Request->Flags=MTK_PMIC_BROKER_CAP_AUDIO_LEASE;
    else if (Version==MTK_PMIC_BROKER_VERSION_AUDIO_DUPLEX)
      Request->Flags=MTK_PMIC_BROKER_CAP_AUDIO_DUPLEX;
    else if (Version==MTK_PMIC_BROKER_VERSION_MODEM_BOOT_RAILS)
      Request->Flags=MTK_PMIC_BROKER_CAP_MODEM_BOOT_RAILS;
    else
      Request->Flags=MTK_PMIC_BROKER_CAP_CONN_RAIL_LEASE|MTK_PMIC_BROKER_CAP_GAUGE_LEASE;
    return (MTK_PMIC_BROKER_RESULT)Request->Result;
  }
  if (Core->State>MtkPmicBrokerStateFault ||
      ((Core->State==MtkPmicBrokerStateIdle || Core->State==MtkPmicBrokerStateDone) &&
       Core->Phase!=PhaseIdle))
    return Finish(Core,Request,Fault(Core,MtkPmicBrokerResultIoError));
  /* Any call that needs the journal, other than the owner's own Step, Ack
   * and Resume, first takes over a job its owner left (ServiceStale). */
  if (Operation!=MtkPmicBrokerQuery && Operation!=MtkPmicBrokerStep &&
      Operation!=MtkPmicBrokerAck && Operation!=MtkPmicBrokerResume)
    ServiceStale(Core,Io,OtherOwned);
  if (Operation==MtkPmicBrokerResume) {
    /* Re-arm the deadline of the caller's own job after a timeout. The
     * journal is kept: nothing is cleared, forgotten or replayed, and the
     * next Step continues from the recorded phase. Any other fault stays
     * final, and the grants per job are bounded. */
    if (!InputGeneration || Request->Address || Request->Value)
      return Finish(Core,Request,MtkPmicBrokerResultInvalid);
    if (InputGeneration!=Core->Generation)
      return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
    if (Version!=Core->ProtocolVersion ||
        (Core->State!=MtkPmicBrokerStatePending &&
         (Core->State!=MtkPmicBrokerStateFault ||
          Core->FaultCause!=(uint32_t)MtkPmicBrokerResultTimeout)) ||
        Core->Phase==PhaseIdle || Core->Phase==PhaseSdPowerDelay ||
        SdPowerOperation(Core->Operation) || Core->WriteCallbackActive!=0U)
      return Finish(Core,Request,MtkPmicBrokerResultWrongState);
    if (OtherOwned)
      return Finish(Core,Request,MtkPmicBrokerResultBusy);
    if (Core->ResumeCount>=MTK_PMIC_BROKER_MAX_RESUMES)
      return Finish(Core,Request,MtkPmicBrokerResultExhausted);
    ++Core->ResumeCount;
    Core->FaultCause=0U;
    Core->StartedUs=Io->NowUs(Io->Context);
    Core->OwnerUs=Core->StartedUs;
    Core->FinalResult=(uint32_t)MtkPmicBrokerResultInProgress;
    Core->State=MtkPmicBrokerStatePending;
    return Finish(Core,Request,MtkPmicBrokerResultInProgress);
  }
  if (Operation==MtkPmicBrokerQuery) {
    if (InputGeneration || Request->Address || Request->Value)
      return Finish(Core,Request,MtkPmicBrokerResultInvalid);
    return Finish(Core,Request,(MTK_PMIC_BROKER_RESULT)Core->FinalResult);
  }
  if (Operation==MtkPmicBrokerReleaseGaugeLease) {
    if (Version!=MTK_PMIC_BROKER_VERSION_GAUGE || !InputGeneration ||
        Request->Address || Request->Value)
      return Finish(Core,Request,MtkPmicBrokerResultInvalid);
    if (Core->State!=MtkPmicBrokerStateIdle)
      return Finish(Core,Request,MtkPmicBrokerResultBusy);
    if (OtherOwned) {
      Request->State=MtkPmicBrokerStateIdle;
      Request->Generation=InputGeneration;
      Request->Result=MtkPmicBrokerResultBusy;
      Request->Address=0U;
      Request->Value=0U;
      return MtkPmicBrokerResultBusy;
    }
    if (!Core->GaugeLeaseToken && InputGeneration==Core->GaugeReleasedToken &&
        Core->GaugeReleasedToken!=0U) {
      Request->State=MtkPmicBrokerStateIdle;
      Request->Generation=Core->Generation;
      Request->Result=MtkPmicBrokerResultSuccess;
      Request->Address=0U;
      Request->Value=0U;
      return MtkPmicBrokerResultSuccess;
    }
    if (!Core->GaugeLeaseToken)
      return Finish(Core,Request,MtkPmicBrokerResultWrongState);
    if (InputGeneration!=Core->GaugeLeaseToken)
      return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
    Core->GaugeReleasedToken=Core->GaugeLeaseToken;
    Core->GaugeLeaseToken=0U;
    Request->State=MtkPmicBrokerStateIdle;
    Request->Generation=Core->Generation;
    Request->Result=MtkPmicBrokerResultSuccess;
    Request->Address=0U;
    Request->Value=0U;
    return MtkPmicBrokerResultSuccess;
  }
  if (Operation==MtkPmicBrokerReleaseAudioLease) {
    if (!InputGeneration || Request->Address || Request->Value)
      return Finish(Core,Request,MtkPmicBrokerResultInvalid);
    if (Core->State!=MtkPmicBrokerStateIdle)
      return Finish(Core,Request,MtkPmicBrokerResultBusy);
    if (OtherOwned) {
      Request->State=MtkPmicBrokerStateIdle;
      Request->Generation=InputGeneration;
      Request->Result=MtkPmicBrokerResultBusy;
      Request->Address=0U;
      Request->Value=0U;
      return MtkPmicBrokerResultBusy;
    }
    if (Version!=Core->AudioLeaseVersion)
      return Finish(Core,Request,MtkPmicBrokerResultWrongState);
    if (!Core->AudioLeaseToken && InputGeneration==Core->AudioReleasedToken &&
        Core->AudioReleasedToken!=0U) {
      Request->State=MtkPmicBrokerStateIdle;
      Request->Generation=Core->Generation;
      Request->Result=MtkPmicBrokerResultSuccess;
      Request->Address=0U;
      Request->Value=0U;
      return MtkPmicBrokerResultSuccess;
    }
    if (!Core->AudioLeaseToken)
      return Finish(Core,Request,MtkPmicBrokerResultWrongState);
    if (InputGeneration!=Core->AudioLeaseToken)
      return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
    Core->AudioReleasedToken=Core->AudioLeaseToken;
    Core->AudioLeaseToken=0U;
    Request->State=MtkPmicBrokerStateIdle;
    Request->Generation=Core->Generation;
    Request->Result=MtkPmicBrokerResultSuccess;
    Request->Address=0U;
    Request->Value=0U;
    return MtkPmicBrokerResultSuccess;
  }
  if (Operation==MtkPmicBrokerReleaseConnRails) {
    if (!InputGeneration || Request->Address || Request->Value)
      return Finish(Core,Request,MtkPmicBrokerResultInvalid);
    if (Core->State!=MtkPmicBrokerStateIdle || OtherOwned)
      return UnexecutedBusy(Request);
    if (!Core->ConnLeaseToken && InputGeneration==Core->ConnReleasedToken)
      return MtkPmicBrokerResultSuccess;
    if (InputGeneration!=Core->ConnLeaseToken)
      return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
    if (Core->ConnDirty) return Finish(Core,Request,MtkPmicBrokerResultWrongState);
    Core->ConnReleasedToken=Core->ConnLeaseToken;
    Core->ConnLeaseToken=0U;
    Core->ConnCaptured=0U;
    return MtkPmicBrokerResultSuccess;
  }
  if (Operation==MtkPmicBrokerBeginRead || Operation==MtkPmicBrokerBeginWrite ||
      Operation==MtkPmicBrokerBeginKeySnapshot ||
      Operation==MtkPmicBrokerAcquireKeyLease ||
      Operation==MtkPmicBrokerReleaseKeyLease ||
      Operation==MtkPmicBrokerAckKeySnapshot ||
      Operation==MtkPmicBrokerAcquireConnRails ||
      Operation==MtkPmicBrokerBeginConnRead || Operation==MtkPmicBrokerBeginConnWrite ||
      Operation==MtkPmicBrokerAcquireGaugeLease ||
      Operation==MtkPmicBrokerBeginGaugeRead || Operation==MtkPmicBrokerBeginGaugeWrite ||
      Operation==MtkPmicBrokerAcquireAudioLease ||
      Operation==MtkPmicBrokerBeginAudioRead || Operation==MtkPmicBrokerBeginAudioWrite ||
      Operation==MtkPmicBrokerBeginModemBootRails || SdPowerOperation(Operation)) {
    uint32_t Address=0U,Value=0U,Mask=0U;
    int StartsHardware=1;
    const int ConnIo=Operation==MtkPmicBrokerBeginConnRead || Operation==MtkPmicBrokerBeginConnWrite;
    const int EchoBusy=ConnIo || Operation==MtkPmicBrokerAcquireConnRails ||
                       Operation==MtkPmicBrokerBeginModemBootRails;
    if (Request->Address || Request->Value) {
      if (Operation!=MtkPmicBrokerBeginRead && Operation!=MtkPmicBrokerBeginWrite &&
          Operation!=MtkPmicBrokerBeginConnRead && Operation!=MtkPmicBrokerBeginConnWrite &&
          Operation!=MtkPmicBrokerBeginGaugeRead && Operation!=MtkPmicBrokerBeginGaugeWrite &&
          Operation!=MtkPmicBrokerBeginAudioRead && Operation!=MtkPmicBrokerBeginAudioWrite &&
          (Operation!=MtkPmicBrokerReleaseSdPower || Request->Address || Request->Value!=1U))
        return Finish(Core,Request,MtkPmicBrokerResultInvalid);
    }
    if (Core->State!=MtkPmicBrokerStateIdle)
      return EchoBusy?UnexecutedBusy(Request):Finish(Core,Request,MtkPmicBrokerResultBusy);
    if (SdPowerOperation(Operation)) {
      if (Core->SdPowerFault) return Finish(Core,Request,MtkPmicBrokerResultWrongState);
      if (Operation==MtkPmicBrokerAcquireSdPower) {
        if (InputGeneration) return Finish(Core,Request,MtkPmicBrokerResultInvalid);
        if (Core->SdPowerToken && Core->SdTokenOrphaned) {
          /* The rails stay on; the caller takes the token as its lease. */
          Core->SdTokenOrphaned=0U;
          Request->State=MtkPmicBrokerStateIdle;
          Request->Generation=Core->SdPowerToken;
          Request->Address=0U;
          Request->Value=1U;
          Request->Result=MtkPmicBrokerResultSuccess;
          return MtkPmicBrokerResultSuccess;
        }
        if (Core->SdPowerToken) return Finish(Core,Request,MtkPmicBrokerResultBusy);
      } else {
        /* That release may have left the rails on: a cut is not done by it. */
        if (InputGeneration && InputGeneration==Core->SdReleasedToken && !Core->SdPowerToken &&
            !Request->Value) {
          Request->State=MtkPmicBrokerStateIdle;
          Request->Generation=Core->SdReleaseGeneration;
          Request->Result=MtkPmicBrokerResultSuccess;
          return MtkPmicBrokerResultSuccess;
        }
        if (!Core->SdPowerToken) return Finish(Core,Request,MtkPmicBrokerResultWrongState);
        if (InputGeneration!=Core->SdPowerToken)
          return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
      }
      Address=SdRegisters[0].Address;
    } else if (Operation==MtkPmicBrokerAcquireConnRails) {
      if (InputGeneration) return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      if (Core->ConnLeaseToken) return UnexecutedBusy(Request);
      StartsHardware=0;
    } else if (Operation==MtkPmicBrokerBeginConnRead || Operation==MtkPmicBrokerBeginConnWrite) {
      if (!Core->ConnLeaseToken) return Finish(Core,Request,MtkPmicBrokerResultWrongState);
      if (InputGeneration!=Core->ConnLeaseToken)
        return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
      Address=Request->Address;
      if (Operation==MtkPmicBrokerBeginConnRead) {
        if (Request->Value || !ConnReadable(Address))
          return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      } else {
        uint32_t Index=ConnWriteIndex(Address);
        Value=Request->Value;
        if (Index>=MTK_PMIC_CONN_REG_COUNT || Value>0xFFFFU ||
            (ConnVoterAlias(Address) && Value!=CONN_VS2_VOTE))
          return Finish(Core,Request,MtkPmicBrokerResultInvalid);
        Mask=ConnRegisters[Index].Mask;
      }
    } else if (Operation==MtkPmicBrokerAcquireGaugeLease) {
      if (Version!=MTK_PMIC_BROKER_VERSION_GAUGE || InputGeneration ||
          Request->Address || Request->Value)
        return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      /* The gauge, AUXADC, OTP-read and their clock-alias fields belong to
       * no other lease, and each job still runs alone on WACS. */
      if (Core->GaugeLeaseToken)
        return Finish(Core,Request,MtkPmicBrokerResultBusy);
      StartsHardware=0;
    } else if (Operation==MtkPmicBrokerBeginGaugeRead ||
               Operation==MtkPmicBrokerBeginGaugeWrite) {
      if ((Version!=MTK_PMIC_BROKER_VERSION_GAUGE && Version!=MTK_PMIC_BROKER_VERSION_ACCDET &&
           Version!=MTK_PMIC_BROKER_VERSION_ACCDET_CONFIG &&
           Version!=MTK_PMIC_BROKER_VERSION_ACCDET_STATE &&
           Version!=MTK_PMIC_BROKER_VERSION_ACCDET_TRIM) ||
          !Core->GaugeLeaseToken)
        return Finish(Core,Request,MtkPmicBrokerResultWrongState);
      if (InputGeneration!=Core->GaugeLeaseToken)
        return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
      Address=Request->Address;
      Value=Request->Value;
      if (Version==MTK_PMIC_BROKER_VERSION_ACCDET_CONFIG) {
        unsigned Index=AccdetConfigIndex(Address);
        if (Operation!=MtkPmicBrokerBeginGaugeWrite ||
            !AccdetConfigJobAllowed(Core,Index,Value,Io->NowUs(Io->Context)))
          return Finish(Core,Request,MtkPmicBrokerResultInvalid);
        Mask=MtkPmicAccdetProfile()[Index].Mask;
        Core->GaugeWriteData=Value;
      } else if (Version==MTK_PMIC_BROKER_VERSION_ACCDET_STATE) {
        if (Operation!=MtkPmicBrokerBeginGaugeRead || Value ||
            !MtkPmicBrokerAccdetStateAddressAllowed(Address))
          return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      } else if (Version==MTK_PMIC_BROKER_VERSION_ACCDET_TRIM) {
        if (Operation!=MtkPmicBrokerBeginGaugeWrite || Address!=PMIC_OTP_ROW ||
            Value!=MTK_PMIC_ACCDET_TRIM_ROW)
          return Finish(Core,Request,MtkPmicBrokerResultInvalid);
        Mask=0xFFFFU;
        Core->GaugeWriteData=Value;
      } else if (Version==MTK_PMIC_BROKER_VERSION_ACCDET) {
        if (Operation==MtkPmicBrokerBeginGaugeRead) {
          if (Value || Address!=MTK_PMIC_ACCDET_ADC_ADDRESS)
            return Finish(Core,Request,MtkPmicBrokerResultInvalid);
        } else {
          if (!AdcRequestAllowed(Version,Address,Value))
            return Finish(Core,Request,MtkPmicBrokerResultInvalid);
          Mask=0xFFFFU;
          Core->GaugeWriteData=Value;
        }
      } else if (Operation==MtkPmicBrokerBeginGaugeRead) {
        if (Value || !GaugeReadable(Address))
          return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      } else {
        if (Address==PMIC_GAUGE_CTRL && GaugeControlValueAllowed(Value))
          Mask=PMIC_GAUGE_CONTROL_MASK;
        else if (AdcRequestAllowed(Version,Address,Value))
          Mask=0xFFFFU;
        else if (Address==PMIC_AUXADC_BIF_CONTROL && Value<=0xFFFFU)
          Mask=PMIC_AUXADC_BIF_DISABLE;
        else if (Address==PMIC_OTP_ROW && OtpFuseRowAllowed(Value))
          Mask=0xFFFFU;
        else if ((Address==PMIC_OTP_READ_TRIGGER || Address==PMIC_OTP_READ_ENABLE) && Value<=1U)
          Mask=0xFFFFU;
        else {
          const PMIC_GAUGE_ALIAS *Alias=GaugeAlias(Address);
          if (Alias==NULL || Value!=Alias->Mask)
            return Finish(Core,Request,MtkPmicBrokerResultInvalid);
          Mask=Alias->Mask;
        }
        /* Keep the alias's write-one payload separate from the preserved
         * base-register image used for readback. */
        Core->GaugeWriteData=Value;
        if (Mask==0U)
          return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      }
    } else if (Operation==MtkPmicBrokerAcquireAudioLease) {
      if (InputGeneration || Request->Address || Request->Value)
        return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      /* Capture and render share codec supplies and must serialize them. */
      if (Core->AudioLeaseToken) return Finish(Core,Request,MtkPmicBrokerResultBusy);
      StartsHardware=0;
    } else if (Operation==MtkPmicBrokerBeginAudioRead ||
               Operation==MtkPmicBrokerBeginAudioWrite) {
      if (!Core->AudioLeaseToken || Version!=Core->AudioLeaseVersion)
        return Finish(Core,Request,MtkPmicBrokerResultWrongState);
      if (InputGeneration!=Core->AudioLeaseToken)
        return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
      Address=Request->Address;
      if (Operation==MtkPmicBrokerBeginAudioRead) {
        if (Request->Value || !AudioReadAllowed(Version,Address))
          return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      } else {
        Mask=Request->Value>>16;
        if (!AudioWriteAllowed(Version,Address,Mask,Request->Value&0xFFFFU))
          return Finish(Core,Request,MtkPmicBrokerResultInvalid);
        Value=Request->Value;
      }
    } else if (Operation==MtkPmicBrokerBeginModemBootRails) {
      if (InputGeneration) return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      Address=MODEM_VMODEM_SELECTOR;
      Mask=MODEM_SELECTOR_MASK;
    } else if (Operation==MtkPmicBrokerBeginRead || Operation==MtkPmicBrokerBeginWrite) {
      if (InputGeneration || !Readable(Request->Address) || Request->Value>0xFFFFU ||
          (Operation==MtkPmicBrokerBeginRead && Request->Value) ||
          (Operation==MtkPmicBrokerBeginWrite && !AllowedMask(Request->Address)))
        return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      Address=Request->Address;
      Value=Operation==MtkPmicBrokerBeginWrite?Request->Value:0U;
      Mask=AllowedMask(Address);
    } else if (Operation==MtkPmicBrokerBeginKeySnapshot) {
      if (Request->Address || Request->Value)
        return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      if (Version==MTK_PMIC_BROKER_VERSION) {
        if (InputGeneration) return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      } else {
        if (Core->KeyLeaseState!=KeyLeaseActive || Core->KeyLeaseToken==0U)
          return Finish(Core,Request,MtkPmicBrokerResultWrongState);
        if (InputGeneration!=Core->KeyLeaseToken)
          return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
        if (Core->KeySnapshotValid)
          return Finish(Core,Request,MtkPmicBrokerResultBusy);
      }
      Address=PMIC_KEY_STATUS;
    } else if (Operation==MtkPmicBrokerAcquireKeyLease) {
      if (Version!=MTK_PMIC_BROKER_VERSION_KEY_IRQ || InputGeneration ||
          Request->Address || Request->Value)
        return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      if (Core->KeyLeaseState!=KeyLeaseNone)
        return Finish(Core,Request,MtkPmicBrokerResultBusy);
      Address=0x910U;
      Value=PMIC_KEY_IRQ_MASK;
      Mask=PMIC_KEY_IRQ_MASK;
    } else if (Operation==MtkPmicBrokerReleaseKeyLease) {
      if (Version!=MTK_PMIC_BROKER_VERSION_KEY_IRQ || !InputGeneration ||
          Request->Address || Request->Value)
        return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      if (Core->KeyLeaseState==KeyLeaseNone &&
          InputGeneration==Core->LastReleasedLeaseToken &&
          Core->LastReleasedLeaseToken!=0U) {
        /* A lost successful response can be retried without touching PMIC. */
        Request->State=MtkPmicBrokerStateIdle;
        Request->Generation=Core->LastReleasedJobGeneration;
        Request->Result=MtkPmicBrokerResultSuccess;
        Request->Address=0x910U;
        Request->Value=PMIC_KEY_IRQ_MASK;
        return MtkPmicBrokerResultSuccess;
      }
      if (Core->KeyLeaseState!=KeyLeaseActive)
        return Finish(Core,Request,MtkPmicBrokerResultWrongState);
      if (InputGeneration!=Core->KeyLeaseToken)
        return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
      if (Core->KeySnapshotValid)
        return Finish(Core,Request,MtkPmicBrokerResultWrongState);
      Address=0x910U;
      Value=PMIC_KEY_IRQ_MASK;
      Mask=Core->KeyLeaseOwnedMask;
      if (Mask==0U) StartsHardware=0;
    } else {
      if (Version!=MTK_PMIC_BROKER_VERSION_KEY_IRQ || !InputGeneration ||
          Request->Address || Request->Value)
        return Finish(Core,Request,MtkPmicBrokerResultInvalid);
      if (!Core->KeySnapshotValid) {
        if (InputGeneration==Core->LastAckedSnapshotToken && InputGeneration!=0U) {
          Request->State=MtkPmicBrokerStateIdle;
          Request->Generation=Core->LastKeyAckJobGeneration;
          Request->Result=MtkPmicBrokerResultSuccess;
          Request->Address=PMIC_KEY_STATUS;
          Request->Value=Core->LastKeyAckValue;
          return MtkPmicBrokerResultSuccess;
        }
        return Finish(Core,Request,MtkPmicBrokerResultWrongState);
      }
      if (InputGeneration!=Core->KeySnapshotToken)
        return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
      if (Core->KeyLeaseState!=KeyLeaseActive ||
          Core->KeySnapshotLeaseToken!=Core->KeyLeaseToken)
        return Finish(Core,Request,MtkPmicBrokerResultWrongState);
      if (Core->KeySnapshotAckState==KeyAckCompleted)
        return Finish(Core,Request,MtkPmicBrokerResultSuccess);
      Address=PMIC_KEY_STATUS;
      Value=Core->Value;
    }
    if (OtherOwned) {
      if (EchoBusy) return UnexecutedBusy(Request);
      if (Operation==MtkPmicBrokerAcquireGaugeLease ||
          Operation==MtkPmicBrokerBeginGaugeRead ||
          Operation==MtkPmicBrokerBeginGaugeWrite || AudioOperation(Operation)) {
        Request->State=MtkPmicBrokerStateIdle;
        Request->Generation=InputGeneration;
        Request->Result=MtkPmicBrokerResultBusy;
        return MtkPmicBrokerResultBusy;
      }
      return Finish(Core,Request,MtkPmicBrokerResultBusy);
    }
    if (!NextGeneration(Core,Operation,&NewGeneration))
      return Finish(Core,Request,MtkPmicBrokerResultExhausted);
    /* Refuse hardware jobs before allocating a generation or modifying its payload.
     * No command has been issued; keep the same lease and allow retry. */
    if (StartsHardware) {
      uint32_t ChannelStatus;
      if (Io->Read32(Io->Context,WACS_STATUS,&ChannelStatus)!=MtkPmicBrokerIoOk ||
          ChannelStatus==UINT32_MAX || !(ChannelStatus&WACS_INIT_DONE))
        return UnexecutedBusy(Request);
    }
    Core->Generation=NewGeneration;
    if (Operation==MtkPmicBrokerBeginAudioWrite) Core->AudioWriteData=Value&0xFFFFU;
    Core->ProtocolVersion=Version;
    Core->Operation=Operation;
    Core->Address=Address;
    Core->RequestedValue=Value;
    Core->Value=Value;
    Core->Mask=Mask;
    Core->ReadValue=0U;
    Core->FaultCause=0U;
    Core->ResumeCount=0U;
    Core->SdStage=0U;
    Core->SdCut=Operation==MtkPmicBrokerReleaseSdPower?Request->Value:0U;
    Core->ModemRailFailed=0U;
    Core->SnapshotStage=0U;
    Core->SnapshotGroupStatus=0U;
    Core->StartedUs=Io->NowUs(Io->Context);
    Core->OwnerUs=Core->StartedUs;
    Core->TakenOver=0U;
    Core->FinalResult=MtkPmicBrokerResultInProgress;
    if (Operation==MtkPmicBrokerAcquireConnRails) {
      Core->ConnLeaseToken=NewGeneration;
      Core->ConnReleasedToken=0U;
    } else if (Operation==MtkPmicBrokerAcquireGaugeLease) {
      Core->GaugeLeaseToken=NewGeneration;
      Core->GaugeReleasedToken=0U;
    } else if (Operation==MtkPmicBrokerAcquireAudioLease) {
      Core->AudioLeaseVersion=Version;
      Core->AudioLeaseToken=NewGeneration;
      Core->AudioReleasedToken=0U;
    } else if (Operation==MtkPmicBrokerAcquireKeyLease) {
      Core->KeyLeaseState=KeyLeaseAcquiring;
      Core->KeyLeaseBaselineBits=0U;
      Core->KeyLeaseOwnedMask=0U;
      Core->KeyLeaseToken=0U;
      Core->LastReleasedLeaseToken=0U;
      Core->LastReleasedJobGeneration=0U;
      Core->LastAckedSnapshotToken=0U;
      Core->LastKeyAckJobGeneration=0U;
      Core->LastKeyAckValue=0U;
    } else if (Operation==MtkPmicBrokerBeginKeySnapshot &&
               Version==MTK_PMIC_BROKER_VERSION_KEY_IRQ) {
      Core->LastAckedSnapshotToken=0U;
      Core->LastKeyAckJobGeneration=0U;
      Core->LastKeyAckValue=0U;
    } else if (Operation==MtkPmicBrokerAckKeySnapshot) {
      Core->KeySnapshotAckMask=0U;
      Core->KeySnapshotAckState=KeyAckReading;
    }
    if (Operation==MtkPmicBrokerAckKeySnapshot)
      Core->Value=Core->KeySnapshotStatus<<16 | Core->KeySnapshotTopStatus;
    if (StartsHardware) {
      Core->Phase=ConnIo?PhaseInitialConnRead:PhaseReadStart;
      Core->State=MtkPmicBrokerStatePending;
      return Finish(Core,Request,MtkPmicBrokerResultInProgress);
    }
    Core->Phase=PhaseIdle;
    Core->State=MtkPmicBrokerStateDone;
    Result=Done(Core,MtkPmicBrokerResultSuccess);
    return Finish(Core,Request,Result);
  }
  if (Request->Address || Request->Value)
    return Finish(Core,Request,MtkPmicBrokerResultInvalid);
  if (!InputGeneration)
    return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
  if (Operation==MtkPmicBrokerStep || Operation==MtkPmicBrokerAck) {
    /* A job finished by takeover answers its owner's late Step and Ack as
     * if the owner had stepped and acknowledged it itself. */
    const MTK_PMIC_BROKER_ORPHAN *Orphan=FindOrphan(Core,InputGeneration);
    if (Orphan!=NULL &&
        (InputGeneration!=Core->Generation || Core->State==MtkPmicBrokerStateIdle)) {
      if (Version!=Orphan->Version)
        return Finish(Core,Request,MtkPmicBrokerResultWrongState);
      if (Operation==MtkPmicBrokerAck && Orphan->Operation==MtkPmicBrokerAcquireSdPower &&
          Core->SdPowerToken==InputGeneration)
        Core->SdTokenOrphaned=0U;
      Request->State=Operation==MtkPmicBrokerStep?MtkPmicBrokerStateDone:MtkPmicBrokerStateIdle;
      Request->Generation=InputGeneration;
      Request->Result=Operation==MtkPmicBrokerStep?Orphan->Result:MtkPmicBrokerResultSuccess;
      Request->Address=Orphan->Address;
      Request->Value=Orphan->Value;
      return (MTK_PMIC_BROKER_RESULT)Request->Result;
    }
  }
  if (Version!=Core->ProtocolVersion)
    return Finish(Core,Request,MtkPmicBrokerResultWrongState);
  if (Operation==MtkPmicBrokerAck) {
    if (Core->State==MtkPmicBrokerStateIdle && InputGeneration==Core->LastAckGeneration)
      return Finish(Core,Request,MtkPmicBrokerResultSuccess);
    if (InputGeneration!=Core->Generation)
      return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
    if (Core->State==MtkPmicBrokerStateFault) {
      /* The owner gives up its failed job. Close it once WACS2 is idle;
       * until then the Ack did not run. */
      if (OtherOwned || !Recover(Core,Io)) return UnexecutedBusy(Request);
      return Finish(Core,Request,MtkPmicBrokerResultSuccess);
    }
    if (Core->State!=MtkPmicBrokerStateDone)
      return Finish(Core,Request,MtkPmicBrokerResultWrongState);
    AckDone(Core);
    return Finish(Core,Request,MtkPmicBrokerResultSuccess);
  }
  if (Operation!=MtkPmicBrokerStep)
    return Finish(Core,Request,MtkPmicBrokerResultInvalid);
  if (InputGeneration!=Core->Generation)
    return Finish(Core,Request,MtkPmicBrokerResultStaleGeneration);
  if (Core->State==MtkPmicBrokerStateDone || Core->State==MtkPmicBrokerStateFault)
    return Finish(Core,Request,(MTK_PMIC_BROKER_RESULT)Core->FinalResult);
  if (Core->State!=MtkPmicBrokerStatePending)
    return Finish(Core,Request,MtkPmicBrokerResultWrongState);
  /* Step has already validated the live job's version/token. A clean
   * Busy stalls this step only; the journal stays owned. Side-effecting
   * writes return Fault on ambiguity and never take this retry path. */
  const int EchoBusy=Core->Operation==MtkPmicBrokerBeginConnRead ||
                     Core->Operation==MtkPmicBrokerBeginConnWrite ||
                     Core->Operation==MtkPmicBrokerBeginModemBootRails;
  if (OtherOwned) {
    /* The owner is still calling; UFS holds WACS2 for now. */
    Core->OwnerUs=Io->NowUs(Io->Context);
    return EchoBusy?UnexecutedBusy(Request):Finish(Core,Request,MtkPmicBrokerResultBusy);
  }
  Result=Step(Core,Io,&Core->OwnerUs);
  return EchoBusy && Result==MtkPmicBrokerResultBusy?
    UnexecutedBusy(Request):Finish(Core,Request,Result);
}

static int ConnWriteAllowed(const MTK_PMIC_BROKER *Core)
{
  uint32_t Index=ConnWriteIndex(Core->Address);
  return Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_CONN_RAILS && Core->ConnLeaseToken &&
         Index<MTK_PMIC_CONN_REG_COUNT && Core->Mask==ConnRegisters[Index].Mask &&
         (Core->ConnCaptured&Core->ConnDirty&(1U<<Index))!=0U &&
         (ConnDesired(Core)==Core->ConnBaseline[Index] ||
          ConnTarget(Index,Core->ConnBaseline[Index],ConnDesired(Core))) &&
         (ConnVoterAlias(Core->Address)?Core->RequestedValue==CONN_VS2_VOTE:
          ((Core->RequestedValue^Core->ReadValue)&~Core->Mask)==0U);
}

static int ModemRailAddressAllowed(const MTK_PMIC_BROKER *Core)
{
  return Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_MODEM_BOOT_RAILS &&
         (Core->Address==MODEM_VMODEM_SELECTOR || Core->Address==MODEM_VSRAM_SELECTOR) &&
         Core->Mask==MODEM_SELECTOR_MASK;
}

static int ModemRailWriteAllowed(const MTK_PMIC_BROKER *Core)
{
  return ModemRailAddressAllowed(Core) &&
         (Core->RequestedValue&MODEM_SELECTOR_MASK)==MODEM_BOOT_SELECTOR &&
         ((Core->RequestedValue^Core->ReadValue)&~MODEM_SELECTOR_MASK)==0U;
}

static int KeyAckAllowed(const MTK_PMIC_BROKER *Core)
{
  return Core->KeySnapshotAckMask!=0U &&
         (Core->KeySnapshotAckMask&PMIC_KEY_IRQ_MASK&~Core->KeySnapshotStatus)==0U;
}

int MtkPmicBrokerWacsWriteAllowed(
  const MTK_PMIC_BROKER *Core,uint32_t Offset,uint32_t Value)
{
  uint32_t Address;
  if (!Valid(Core) || Core->WriteCallbackActive!=1U) return 0;
  if (Offset==WACS_VALID_CLEAR)
    return Value==1U &&
      (Core->Phase==PhaseReadDrain || Core->Phase==PhaseVerifyDrain ||
       Core->Phase==PhaseRecoverClear);
  if (Offset==WACS_WRITE_DATA) {
    if (Core->Phase==PhaseWriteCommand &&
        Value==((Core->Operation==MtkPmicBrokerBeginGaugeWrite &&
                 GaugeAlias(Core->Address)!=NULL)?Core->GaugeWriteData:Core->RequestedValue))
      return Core->Operation==MtkPmicBrokerBeginWrite ||
             (Core->Operation==MtkPmicBrokerBeginModemBootRails && ModemRailWriteAllowed(Core)) ||
             (Core->Operation==MtkPmicBrokerBeginGaugeWrite && GaugeWriteAllowed(Core)) ||
             (Core->Operation==MtkPmicBrokerBeginConnWrite && ConnWriteAllowed(Core)) ||
             (Core->Operation==MtkPmicBrokerBeginAudioWrite && AudioWriteAllowedCore(Core)) ||
             Core->Operation==MtkPmicBrokerAcquireKeyLease ||
             Core->Operation==MtkPmicBrokerReleaseKeyLease ||
             (SdPowerOperation(Core->Operation) &&
              Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_SD_POWER);
    return Core->Phase==PhaseKeyAckWriteCommand &&
           Core->Operation==MtkPmicBrokerAckKeySnapshot &&
           Value==Core->KeySnapshotAckMask && KeyAckAllowed(Core);
  }
  if (Offset!=WACS_COMMAND || (Value&~0x2000FFFFU)!=0U)
    return 0;
  Address=Value&0xFFFFU;
  if ((Value&0x20000000U)==0U) {
    if ((Core->Operation==MtkPmicBrokerBeginConnRead ||
         Core->Operation==MtkPmicBrokerBeginConnWrite) &&
        (Core->ProtocolVersion!=MTK_PMIC_BROKER_VERSION_CONN_RAILS ||
         !Core->ConnLeaseToken || !ConnReadable(Address))) return 0;
    if (Core->Operation==MtkPmicBrokerBeginGaugeRead ||
        Core->Operation==MtkPmicBrokerBeginGaugeWrite) {
      if (!Core->GaugeLeaseToken) return 0;
      if (Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_ACCDET_CONFIG) {
        if (Core->Operation!=MtkPmicBrokerBeginGaugeWrite ||
            !MtkPmicBrokerAccdetConfigAddressAllowed(Address)) return 0;
      } else if (Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_ACCDET_STATE) {
        if (Core->Operation!=MtkPmicBrokerBeginGaugeRead ||
            !MtkPmicBrokerAccdetStateAddressAllowed(Address)) return 0;
      } else if (Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_ACCDET_TRIM) {
        if (Core->Operation!=MtkPmicBrokerBeginGaugeWrite || Address!=PMIC_OTP_ROW ||
            Core->RequestedValue!=MTK_PMIC_ACCDET_TRIM_ROW) return 0;
      } else if (Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_ACCDET) {
        /* A trigger job reads the request word before issuing W1T. */
        if (Address!=(Core->Operation==MtkPmicBrokerBeginGaugeRead ?
                     MTK_PMIC_ACCDET_ADC_ADDRESS : MTK_PMIC_ACCDET_REQUEST_ADDRESS)) return 0;
      } else if (Core->ProtocolVersion!=MTK_PMIC_BROKER_VERSION_GAUGE ||
                 !GaugeReadable(Address)) return 0;
    }
    if ((Core->Operation==MtkPmicBrokerBeginAudioRead ||
         Core->Operation==MtkPmicBrokerBeginAudioWrite) &&
        (Core->ProtocolVersion!=Core->AudioLeaseVersion ||
         !Core->AudioLeaseToken || !AudioReadAllowed(Core->ProtocolVersion,Address))) return 0;
    if (Core->Operation==MtkPmicBrokerBeginModemBootRails &&
        !ModemRailAddressAllowed(Core)) return 0;
    return (Core->Phase==PhaseReadWait || Core->Phase==PhaseVerifyWait) &&
           Address==ReadCommandAddress(Core);
  }
  if (Core->Phase==PhaseWriteWait && Address==Core->Address &&
      Value==(0x20000000U|Core->Address)) {
    if (Core->Operation==MtkPmicBrokerBeginWrite)
      return AllowedMask(Address)!=0U;
    if (Core->Operation==MtkPmicBrokerBeginModemBootRails)
      return ModemRailWriteAllowed(Core);
    if (Core->Operation==MtkPmicBrokerBeginConnWrite)
      return ConnWriteAllowed(Core);
    if (Core->Operation==MtkPmicBrokerBeginGaugeWrite)
      return GaugeWriteAllowed(Core);
    if (Core->Operation==MtkPmicBrokerBeginAudioWrite)
      return AudioWriteAllowedCore(Core);
    if (Core->Operation==MtkPmicBrokerAcquireKeyLease ||
        Core->Operation==MtkPmicBrokerReleaseKeyLease)
      return Address==0x910U && Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_KEY_IRQ;
    if (SdPowerOperation(Core->Operation) && Core->ProtocolVersion==MTK_PMIC_BROKER_VERSION_SD_POWER) {
      const SD_POWER_STEP *PowerStep=SdPowerStep(Core);
      return PowerStep!=NULL && Address==SdRegisters[PowerStep->Register].Address &&
             Core->Mask==PowerStep->Mask && ((Core->RequestedValue^Core->ReadValue)&~Core->Mask)==0U;
    }
  }
  return Core->Phase==PhaseKeyAckWriteWait &&
         Core->Operation==MtkPmicBrokerAckKeySnapshot &&
         Address==PMIC_KEY_STATUS && Value==(0x20000000U|PMIC_KEY_STATUS) &&
         KeyAckAllowed(Core);
}
