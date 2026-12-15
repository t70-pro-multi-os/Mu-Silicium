// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// MT6789 audio prerequisites for the Teclast T70 Pro, applied at ReadyToBoot.
//
// Windows/MtkAudio may not write SPM, INFRACFG_AO, TOPCKGEN, APMIXEDSYS or
// GPIO/IOCFG (other drivers own them); it only checks them read-only
// (AudioPlatform.c) before touching the AFE. This driver leaves exactly that
// state, replaying the stock T70 kernel (kernel-reference, mindone/modules)
// with the same register writes in the same order:
//   1  init_clock: APLL2 196608001 then 196608000 Hz (mt6789-afe-clk.c:736-746,
//      clk-pll.c:134-167 mtk_pll_set_rate_regs, 178-213 mtk_pll_calc_values).
//   2  scpsys_power_on(AUDIO) up to the power ack (mtk-scpsys-common.c:561-595):
//      basic clock "audio" = aud_intbus_sel (mt6789.dtsi:713-719), PWR_ON,
//      PWR_ON_2ND, PWR_STATUS/_2ND bit 22 (mtk-scpsys-mt6789.c:178-190).
//   3  CLK_DIS/ISO/RST_B, subsys clocks audio-0 ifrao_audio26m and audio-1
//      ifrao_audio, SRAM pdn bit 8 / ack bit 12 (mtk-scpsys-common.c:598-626,
//      219-258, 1058-1097).
//   4  bus protection clear, INFRA 0x718 BIT(4), no ack (BUS_PROT_IGN,
//      mtk-scpsys-common.c:402-428).
//   5  mt6789_afe_enable_clock topckgen part (mt6789-afe-clk.c:243-317).
//   6  runtime resume INFRA DCM (mt6789-afe-pcm.c:2964-2968).
//   7  MTK_SIP_AUDIO_CONTROL INIT (mt6789-afe-pcm.c:5719-5722).
//   8  MTK_SIP_AUDIO_CONTROL DRAM_REQUEST (mt6789-afe-clk.c:334-357, issued by
//      mtk-afe-fe-dai.c:370-371 for a DRAM memif such as the Windows DL1).
//   9  mt6789_apll2_enable topckgen/APMIXED part (mt6789-afe-clk.c:445-452,
//      179-209; APLL2 prepared by CCF through aud_2_sel, clk-pll.c:257-289).
//  10  pinctrl state aud_gpio_i2s3_on (mt6789-pinctrl.dtsi:282-302) as
//      pinctrl-paris applies it (mt6789-afe-gpio.c:176-177, mt6789-dai-i2s.c:372).
//  11  read-only check of every Windows/MtkAudio AudioPlatform.c rule.
//  12  MTKAIF pins for the codec uplink: pinctrl states aud_clk_mosi_on,
//      aud_clk_miso_on, aud_dat_miso0_on and aud_dat_miso1_on of the stock
//      AFE node (GPIO169/173/175/176 function 1, input-schmitt-enable,
//      bias-disable), applied as pinctrl-paris applies a state, then read
//      back. Stock selects the two data states around each capture
//      (mt6789-afe-gpio.c mt6789_afe_gpio_adda_ul) and leaves the two clock
//      pins to the boot chain; here all four stay in the "on" state.
// AFE block (0x11210000) writes - CLK_AFE, APLL24M, APLL2 tuner, HD engine -
// are left to Windows/MtkAudio AfeBringup.c. APLL1 is not set: the Windows
// driver supports only the 48 kHz family on APLL2.
//
// Every poll uses the stock bound (MTK_POLL_DELAY_US 10, MTK_POLL_TIMEOUT
// 1 s). The first step that does not complete stops the sequence and leaves
// the hardware as stock scpsys_power_on leaves it on the same error (no
// rollback); Windows then refuses audio at its read-only check. The boot
// continues in every case.
//
#include <Uefi.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Guid/EventGroup.h>

// Record in the board handoff page, slot 0x200-0x25F. All fields 32-bit.
#define AUD_REC              0x43F7F200UL
#define AUD_REC_BYTES        0x60U
#define AUD_REC_MAGIC        0x41303754U   // "T70A"
#define AUD_REC_VERSION      1U
#define AUD_REC_SIGNATURE    0x00U
#define AUD_REC_VERSION_OFS  0x04U
#define AUD_REC_RESULT       0x08U         // AUD_RES_*
#define AUD_REC_STEPS        0x0CU         // bit N: step N completed
#define AUD_REC_DETAIL       0x10U         // last polled value, or failed rule
#define AUD_REC_SMC_INIT     0x14U         // x0 of the INIT SMC
#define AUD_REC_SMC_DRAM     0x18U         // x0 of the DRAM_REQUEST SMC
#define AUD_REC_PRE_STATUS   0x1CU         // PWR_STATUS before this driver ran
#define AUD_REC_FINAL        0x20U         // 15 words, AudioPlatform.c read order
#define AUD_REC_PRE_PWR_CON  0x5CU         // AUDIO_PWR_CON before this driver ran
#define AUD_RES_PENDING      0U            // entry ran; ReadyToBoot not yet
#define AUD_RES_READY        1U            // all steps done, every rule met
#define AUD_RES_FAILED       0x80U         // | step that did not complete

#define AUD_STEP_APLL2_RATE  1U
#define AUD_STEP_POWER_ACK   2U
#define AUD_STEP_SRAM_ACK    3U
#define AUD_STEP_BUS_PROTECT 4U
#define AUD_STEP_AFE_CLOCKS  5U
#define AUD_STEP_INFRA_DCM   6U
#define AUD_STEP_SMC_INIT    7U
#define AUD_STEP_SMC_DRAM    8U
#define AUD_STEP_APLL2_MUX   9U
#define AUD_STEP_PINCTRL     10U
#define AUD_STEP_VERIFY      11U
#define AUD_STEP_MTKAIF_PINS 12U
#define AUD_STEP_MTKAIF_MOSI 13U

// Stock device tree register blocks (mt6789.dtsi, mt6789-pinctrl.dtsi:11-13).
#define AUD_TOPCKGEN         0x10000000UL
#define AUD_INFRA            0x10001000UL
#define AUD_GPIO             0x10005000UL
#define AUD_SPM              0x10006000UL
#define AUD_APMIXED          0x1000C000UL
#define AUD_IOCFG_BM         0x11D10000UL   // pinctrl base index 2

// SPM (mtk-scpsys-mt6789.c:178-190, 243-244; mtk-scpsys-common.c:65-69).
#define AUD_PWR_STATUS       (AUD_SPM + 0x16CU)
#define AUD_PWR_STATUS_2ND   (AUD_SPM + 0x170U)
#define AUD_PWR_CON          (AUD_SPM + 0x358U)
#define AUD_PWR_STA          BIT22
#define AUD_PWR_RST_B        BIT0
#define AUD_PWR_ISO          BIT1
#define AUD_PWR_ON           BIT2
#define AUD_PWR_ON_2ND       BIT3
#define AUD_PWR_CLK_DIS      BIT4
#define AUD_SRAM_PDN         BIT8
#define AUD_SRAM_PDN_ACK     BIT12

// INFRACFG_AO. Gates use set/clr/sta (clk_mt6789_bus.c:29-39, 180-192;
// clk-gate.c:197-224); bus protection set/clr/en/sta 0x714/0x718/0x710/0x724
// (mtk-scpsys-mt6789.c:187-188, scpsys.h MT6789_TOP_AXI_PROT_EN_2_AUDIO).
#define AUD_IFRAO_AUDIO_CLR    (AUD_INFRA + 0x08CU)   // sta 0x094 bit 25
#define AUD_IFRAO_AUDIO        BIT25
#define AUD_IFRAO_AUDIO26M_CLR (AUD_INFRA + 0x0A8U)   // sta 0x0AC bit 4
#define AUD_IFRAO_AUDIO26M     BIT4
#define AUD_PROT_EN_2_CLR      (AUD_INFRA + 0x718U)
#define AUD_PROT_AUDIO         BIT4
#define AUD_PERI_BUS_DCM_CTRL  (AUD_INFRA + 0x074U)   // mt6789-afe-clk.h:39
#define AUD_AUDIO_DCM          BIT29

// TOPCKGEN muxes (clk-mt6789.c:33-80, 108-133, 1276-1286, 1354-1358,
// 1375-1379, 1407-1411): MUX_GATE_CLR_SET_UPD, set at +4, clr at +8.
#define AUD_CLK_CFG_UPDATE1  (AUD_TOPCKGEN + 0x008U)
#define AUD_CFG_SET          0x4U
#define AUD_CFG_CLR          0x8U

typedef struct {
  UINT16 Cfg;     // mux_ofs
  UINT8  Shift;   // mux_shift
  UINT8  Width;   // mux_width
  UINT8  Gate;    // gate_shift (pdn)
  UINT8  Upd;     // upd_shift in CLK_CFG_UPDATE1
} AUD_MUX;

STATIC CONST AUD_MUX mAudioSel  = { 0x080, 24, 2, 31, 0  };  // parent 0 tck_26m_mx9
STATIC CONST AUD_MUX mIntbusSel = { 0x090, 0,  2, 7,  1  };  // parent 0 tck_26m_mx9
STATIC CONST AUD_MUX mEngen2Sel = { 0x0D0, 8,  2, 15, 18 };  // parent 3 apll2_d8
STATIC CONST AUD_MUX mAud2Sel   = { 0x0E0, 8,  1, 15, 22 };  // parent 1 apll2_ck
STATIC CONST AUD_MUX mAudioHSel = { 0x100, 0,  2, 7,  29 };  // parent 3 apll2_ck

// APMIXEDSYS APLL2 (clk-mt6789.c:146-148, 198-202, 1527-1529, 1639-1644;
// clk-pll.c:17-29): pwr CON4, pd CON1[26:24], pcw CON2 32 bits (8 integer),
// pcw change CON0+4 bit 31, tuner APLL2_TUNER_CON0, tuner enable AP_PLL_CON3
// bit 5, fmin 1500 MHz, fin 26 MHz.
#define AUD_AP_PLL_CON3      (AUD_APMIXED + 0x00CU)
#define AUD_APLL2_TUNER_CON0 (AUD_APMIXED + 0x044U)
#define AUD_APLL2_CON0       (AUD_APMIXED + 0x32CU)
#define AUD_APLL2_CON1       (AUD_APMIXED + 0x330U)
#define AUD_APLL2_CON2       (AUD_APMIXED + 0x334U)
#define AUD_APLL2_CON4       (AUD_APMIXED + 0x33CU)
#define AUD_APLL2_TUNER_EN   BIT5
#define AUD_PLL_EN           BIT0
#define AUD_PLL_PWR_ON       BIT0
#define AUD_PLL_ISO_EN       BIT1
#define AUD_PLL_PCW_CHG      BIT31
#define AUD_PLL_FIN          26000000U
#define AUD_PLL_FMIN         1500000000ULL
#define AUD_APLL2_HZ         196608000U

// Pinctrl (pinctrl-mt6789.c:38, 59, 327-329, 518-520, 681-683, 1147,
// 1207-1208; pinctrl-mtk-common-v2.c:33-35, 96-123): FLAG_RACE_FREE_ACCESS,
// so mode goes through MWR (+0xC, nibble bit 3 = modify enable) and other
// fields through SET (+4) / CLR (+8).
#define AUD_GPIO_DIR1_CLR    (AUD_GPIO + 0x018U)      // DIR 0x010, pins 32-63
#define AUD_GPIO_MODE6       (AUD_GPIO + 0x360U)      // pins 48-55, 4 bits each
#define AUD_GPIO_MODE6_MWR   (AUD_GPIO + 0x36CU)
#define AUD_BM_PD_CLR        (AUD_IOCFG_BM + 0x038U)  // PD 0x030
#define AUD_BM_PU_CLR        (AUD_IOCFG_BM + 0x048U)  // PU 0x040
#define AUD_BM_SMT_SET       (AUD_IOCFG_BM + 0x064U)  // SMT 0x060 bit 0, pins 50-53
#define AUD_I2S3_FUNC        2U                       // FUNC_I2S3_DO/BCK/LRCK

typedef struct {
  UINT8 Pin;
  UINT8 PullBit;  // PU and PD bit in IOCFG_BM
} AUD_PIN;

STATIC CONST AUD_PIN mI2s3Pins[] = { { 50, 1 }, { 51, 0 }, { 52, 2 } };

// MTKAIF pins (pinctrl-mt6789.c: mode 0x300 + (pin / 8) * 0x10, DIR 0x050
// for pins 160-187; IES/SMT/PU/PD rows 255-262, 446-453, 609-616, 772-779
// on base index 4, iocfg_lm 0x11E20000). The four uplink pins share SMT
// bit 23. Stock aud_dat_mosi_on selects GPIO171/172 with shared SMT bit 24.
#define AUD_IOCFG_LM         0x11E20000UL
#define AUD_GPIO_DIR5        (AUD_GPIO + 0x050U)
#define AUD_GPIO_DIR5_CLR    (AUD_GPIO + 0x058U)
#define AUD_LM_PD            (AUD_IOCFG_LM + 0x0F0U)
#define AUD_LM_PU            (AUD_IOCFG_LM + 0x130U)
#define AUD_LM_SMT           (AUD_IOCFG_LM + 0x1E0U)
#define AUD_LM_SMT_MTKAIF    BIT23
#define AUD_LM_SMT_MOSI      BIT24
#define AUD_MTKAIF_FUNC      1U

STATIC CONST AUD_PIN mMtkaifPins[] = { { 169, 2 }, { 173, 1 }, { 175, 3 }, { 176, 4 } };
STATIC CONST AUD_PIN mMtkaifMosiPins[] = { { 171, 5 }, { 172, 6 } };

STATIC UINTN
AudPinMode (UINT8 Pin)
{
  return AUD_GPIO + 0x300U + (Pin / 8U) * 0x10U;
}

// MTK_SIP_SMC_CMD(0x517): fast call, SMC64, SiP (mtk_sip_svc_ext.h:113-114);
// ops from mtk-base-afe.h:60-62.
#define AUD_SIP_AUDIO_CONTROL       0xC2000517UL
#define AUD_SMC_OP_INIT             0U
#define AUD_SMC_OP_DRAM_REQUEST     1U

// mtk-scpsys-common.c:32-33.
#define AUD_POLL_US          10U
#define AUD_POLL_TRIES       100000U   // 1 s / 10 us

// Read-only check: the AudioPlatform.c rules, in its read order.
#define AUD_FINAL_WORDS      15U

STATIC CONST UINTN mFinalRegs[AUD_FINAL_WORDS] = {
  AUD_PWR_STATUS, AUD_PWR_STATUS_2ND, AUD_PWR_CON,
  AUD_INFRA + 0x710U, AUD_INFRA + 0x094U, AUD_INFRA + 0x0ACU,
  AUD_TOPCKGEN + 0x080U, AUD_TOPCKGEN + 0x090U,
  AUD_APLL2_CON0, AUD_APLL2_CON4, AUD_APLL2_CON1, AUD_APLL2_CON2,
  AUD_TOPCKGEN + 0x0E0U, AUD_TOPCKGEN + 0x0D0U, AUD_GPIO_MODE6
};

typedef struct {
  UINT8  Word;      // index into mFinalRegs
  UINT32 Mask;
  UINT32 Expected;
} AUD_CHECK;

STATIC CONST AUD_CHECK mChecks[] = {
  { 0,  BIT22,                BIT22 },
  { 1,  BIT22,                BIT22 },
  { 2,  0x111FU,              0x000DU },     // RST_B, PWR_ON, PWR_ON_2ND; no ISO/CLK_DIS/SRAM
  { 3,  BIT4,                 0 },
  { 4,  BIT25,                0 },
  { 5,  BIT4,                 0 },
  { 6,  BIT31 | (3U << 24),   0 },           // audio_sel ungated, parent 26M
  { 7,  BIT7 | BIT1,          0 },           // aud_intbus_sel ungated, parent 0 or 1
  { 8,  BIT0,                 BIT0 },
  { 9,  BIT1 | BIT0,          BIT0 },        // APLL2 PWR_ON, no ISO_EN
  { 12, BIT15 | BIT8,         BIT8 },        // aud_2_sel ungated, apll2_ck
  { 13, BIT15 | (3U << 8),    3U << 8 },     // aud_engen2_sel ungated, apll2_d8
  { 14, 0x77700U,             0x22200U },    // GPIO50/51/52 function 2
};

STATIC EFI_EVENT mReadyToBoot;
STATIC BOOLEAN   mDone;
STATIC UINT32    mSteps;

STATIC VOID
AudRec (UINTN Offset, UINT32 Value)
{
  MmioWrite32 (AUD_REC + Offset, Value);
}

STATIC VOID
AudRecFlush (VOID)
{
  // ACPI and post-mortem tools read the record through their own mappings.
  WriteBackDataCacheRange ((VOID *)AUD_REC, AUD_REC_BYTES);
}

STATIC VOID
AudStepDone (UINT32 Step)
{
  mSteps |= 1U << Step;
  AudRec (AUD_REC_STEPS, mSteps);
  AudRecFlush ();
}

// clk-mux.c:52-80 mtk_clk_mux_enable_setclr.
STATIC VOID
AudMuxEnable (CONST AUD_MUX *Mux)
{
  MmioWrite32 (AUD_TOPCKGEN + Mux->Cfg + AUD_CFG_CLR, 1U << Mux->Gate);
  MmioWrite32 (AUD_CLK_CFG_UPDATE1, 1U << Mux->Upd);
}

STATIC UINT32
AudMuxParent (CONST AUD_MUX *Mux)
{
  return (MmioRead32 (AUD_TOPCKGEN + Mux->Cfg) >> Mux->Shift) & ((1U << Mux->Width) - 1U);
}

// clk-mux.c:280-317 mtk_clk_mux_set_parent_setclr_lock (CCF also returns
// early for the current parent, which is this same register comparison).
STATIC VOID
AudMuxSetParent (CONST AUD_MUX *Mux, UINT32 Index)
{
  UINT32 Mask = (1U << Mux->Width) - 1U;
  UINT32 Orig = MmioRead32 (AUD_TOPCKGEN + Mux->Cfg);
  UINT32 Val  = (Orig & ~(Mask << Mux->Shift)) | (Index << Mux->Shift);

  if (Val == Orig) {
    return;
  }
  MmioWrite32 (AUD_TOPCKGEN + Mux->Cfg + AUD_CFG_CLR, Mask << Mux->Shift);
  MmioWrite32 (AUD_TOPCKGEN + Mux->Cfg + AUD_CFG_SET, Index << Mux->Shift);
  MmioWrite32 (AUD_CLK_CFG_UPDATE1, 1U << Mux->Upd);
}

// clk-pll.c:178-213 mtk_pll_calc_values: smallest postdiv with VCO >= fmin.
STATIC UINT32
AudApll2Pcw (UINT32 Hz, UINT32 *PostdivCode)
{
  UINT32 Val;

  for (Val = 0; Val < 5U; Val++) {
    if (((UINT64)Hz << Val) >= AUD_PLL_FMIN) {
      break;
    }
  }
  if (Val == 5U) {
    Val = 4U;   // the stock loop leaves postdiv at 1 << 4
  }
  *PostdivCode = Val;
  return (UINT32)((((UINT64)Hz << Val) << 24) / AUD_PLL_FIN);
}

// clk-pll.c:134-167 mtk_pll_set_rate_regs for APLL2 (pd CON1, pcw CON2).
STATIC VOID
AudApll2SetRate (UINT32 Hz)
{
  UINT32 Postdiv;
  UINT32 Pcw = AudApll2Pcw (Hz, &Postdiv);
  UINT32 Val;

  MmioWrite32 (AUD_AP_PLL_CON3, MmioRead32 (AUD_AP_PLL_CON3) & ~AUD_APLL2_TUNER_EN);
  Val = (MmioRead32 (AUD_APLL2_CON1) & ~(7U << 24)) | (Postdiv << 24);
  MmioWrite32 (AUD_APLL2_CON1, Val);
  (VOID)MmioRead32 (AUD_APLL2_CON2);   // stock reads it, then replaces all 32 bits
  MmioWrite32 (AUD_APLL2_CON2, Pcw);
  MmioWrite32 (AUD_APLL2_CON1, MmioRead32 (AUD_APLL2_CON1) | AUD_PLL_PCW_CHG);
  MmioWrite32 (AUD_APLL2_TUNER_CON0, Pcw + 1U);
  MmioWrite32 (AUD_AP_PLL_CON3, MmioRead32 (AUD_AP_PLL_CON3) | AUD_APLL2_TUNER_EN);
  MicroSecondDelay (20);
}

// clk-pll.c:257-289 mtk_pll_prepare for APLL2 (en_mask 0, no HAVE_RST_BAR).
STATIC VOID
AudApll2Prepare (VOID)
{
  MmioWrite32 (AUD_APLL2_CON4, MmioRead32 (AUD_APLL2_CON4) | AUD_PLL_PWR_ON);
  MicroSecondDelay (1);
  MmioWrite32 (AUD_APLL2_CON4, MmioRead32 (AUD_APLL2_CON4) & ~AUD_PLL_ISO_EN);
  MicroSecondDelay (1);
  MmioWrite32 (AUD_APLL2_CON0, MmioRead32 (AUD_APLL2_CON0) | AUD_PLL_EN);
  MmioWrite32 (AUD_AP_PLL_CON3, MmioRead32 (AUD_AP_PLL_CON3) | AUD_APLL2_TUNER_EN);
  MicroSecondDelay (20);
}

// scpsys_domain_is_on > 0: both status bits set (mtk-scpsys-common.c:117-137).
STATIC BOOLEAN
AudDomainOn (UINT32 *Last)
{
  UINT32 Status  = MmioRead32 (AUD_PWR_STATUS);
  UINT32 Status2 = MmioRead32 (AUD_PWR_STATUS_2ND);

  *Last = Status;
  return (Status & AUD_PWR_STA) != 0 && (Status2 & AUD_PWR_STA) != 0;
}

STATIC BOOLEAN
AudWaitDomainOn (UINT32 *Last)
{
  for (UINT32 Try = 0; Try < AUD_POLL_TRIES; ++Try) {
    if (AudDomainOn (Last)) {
      return TRUE;
    }
    MicroSecondDelay (AUD_POLL_US);
  }
  return AudDomainOn (Last);
}

STATIC BOOLEAN
AudWaitSramAck (UINT32 *Last)
{
  for (UINT32 Try = 0; Try < AUD_POLL_TRIES; ++Try) {
    *Last = MmioRead32 (AUD_PWR_CON);
    if ((*Last & AUD_SRAM_PDN_ACK) == 0) {
      return TRUE;
    }
    MicroSecondDelay (AUD_POLL_US);
  }
  *Last = MmioRead32 (AUD_PWR_CON);
  return (*Last & AUD_SRAM_PDN_ACK) == 0;
}

// arm_smccc_smc(MTK_SIP_AUDIO_CONTROL, op, 0, 0, 0, 0, 0, 0); stock ignores x0.
STATIC UINT32
AudSmc (UINTN Op)
{
  ARM_SMC_ARGS Args;

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = AUD_SIP_AUDIO_CONTROL;
  Args.Arg1 = Op;
  ArmCallSmc (&Args);
  return (UINT32)Args.Arg0;
}

// APLL2 rate rule of AudioPlatform.c: stock __mtk_pll_recalc_rate
// (clk-pll.c:81-106), within 100 ppm of 196.608 MHz.
STATIC BOOLEAN
AudApll2RateOk (UINT32 Con1, UINT32 Con2)
{
  UINT64 Vco   = (UINT64)AUD_PLL_FIN * Con2;
  UINT32 Code  = (Con1 >> 24) & 7U;
  BOOLEAN Carry = (Vco & 0xFFFFFFULL) != 0;
  UINT64 Rate;
  UINT64 Slack = AUD_APLL2_HZ / 10000U;

  Vco >>= 24;
  if (Carry) {
    Vco++;
  }
  Rate = (Vco + (1ULL << Code) - 1U) >> Code;
  return Rate + Slack >= AUD_APLL2_HZ && Rate <= AUD_APLL2_HZ + Slack;
}

// Records the final state and returns 0 or the 1-based failed rule (the
// APLL2 rate is rule 11, after the two APLL2 power rules).
STATIC UINT32
AudVerify (VOID)
{
  UINT32 Words[AUD_FINAL_WORDS];
  UINT32 Rule = 0;

  for (UINT32 Index = 0; Index < AUD_FINAL_WORDS; ++Index) {
    Words[Index] = MmioRead32 (mFinalRegs[Index]);
    AudRec (AUD_REC_FINAL + 4U * Index, Words[Index]);
  }
  for (UINT32 Index = 0; Index < ARRAY_SIZE (mChecks); ++Index) {
    ++Rule;
    if ((Words[mChecks[Index].Word] & mChecks[Index].Mask) != mChecks[Index].Expected) {
      return Rule;
    }
    if (mChecks[Index].Word == 9) {
      ++Rule;
      if (!AudApll2RateOk (Words[10], Words[11])) {
        return Rule;
      }
    }
  }
  return 0;
}

// Step 12: each "on" state as pinctrl_commit_state applies it (mux, then
// bias-disable PU=0/PD=0, then input-schmitt-enable DIR=0/SMT=1). Returns 0
// or the 1-based readback rule that failed.
STATIC UINT32
AudConfigureMtkaifPins (CONST AUD_PIN *Pins, UINTN Count, UINT32 Schmitt)
{
  UINT32 Bits = 0;

  for (UINTN Index = 0; Index < Count; ++Index) {
    UINT8 Pin = Pins[Index].Pin;
    MmioWrite32 (AudPinMode (Pin) + 0xCU, (0x8U | AUD_MTKAIF_FUNC) << ((Pin % 8U) * 4U));
    MmioWrite32 (AUD_LM_PU + AUD_CFG_CLR, 1U << Pins[Index].PullBit);
    MmioWrite32 (AUD_LM_PD + AUD_CFG_CLR, 1U << Pins[Index].PullBit);
    MmioWrite32 (AUD_GPIO_DIR5_CLR, 1U << (Pin - 160U));
    MmioWrite32 (AUD_LM_SMT + AUD_CFG_SET, Schmitt);
    Bits |= 1U << Pins[Index].PullBit;
  }
  for (UINTN Index = 0; Index < Count; ++Index) {
    UINT8 Pin = Pins[Index].Pin;
    if (((MmioRead32 (AudPinMode (Pin)) >> ((Pin % 8U) * 4U)) & 7U) != AUD_MTKAIF_FUNC) {
      return 1U + (UINT32)Index;
    }
    if ((MmioRead32 (AUD_GPIO_DIR5) & (1U << (Pin - 160U))) != 0) {
      return 5U;
    }
  }
  if ((MmioRead32 (AUD_LM_PU) & Bits) != 0) {
    return 6U;
  }
  if ((MmioRead32 (AUD_LM_PD) & Bits) != 0) {
    return 7U;
  }
  if ((MmioRead32 (AUD_LM_SMT) & Schmitt) == 0) {
    return 8U;
  }
  return 0;
}

// Returns 0 or the step that did not complete.
STATIC UINT32
AudPowerUp (VOID)
{
  UINT32 Con;
  UINT32 Last;
  UINT32 Val;
  UINT32 Rule;

  // Step 1: mt6789_init_clock sets APLL2 twice so the rate is always written.
  AudApll2SetRate (AUD_APLL2_HZ + 1U);
  AudApll2SetRate (AUD_APLL2_HZ);
  AudStepDone (AUD_STEP_APLL2_RATE);

  // Step 2: scpsys basic clock, then subsys power on and the power ack.
  AudMuxEnable (&mIntbusSel);
  Con  = MmioRead32 (AUD_PWR_CON);
  Con |= AUD_PWR_ON;
  MmioWrite32 (AUD_PWR_CON, Con);
  Con |= AUD_PWR_ON_2ND;
  MmioWrite32 (AUD_PWR_CON, Con);
  if (!AudWaitDomainOn (&Last)) {
    AudRec (AUD_REC_DETAIL, Last);
    return AUD_STEP_POWER_ACK;
  }
  AudStepDone (AUD_STEP_POWER_ACK);

  // Step 3: release clock/isolation/reset, subsys clocks, SRAM.
  MicroSecondDelay (100);
  Con &= ~AUD_PWR_CLK_DIS;
  MmioWrite32 (AUD_PWR_CON, Con);
  Con &= ~AUD_PWR_ISO;
  MmioWrite32 (AUD_PWR_CON, Con);
  Con |= AUD_PWR_RST_B;
  MmioWrite32 (AUD_PWR_CON, Con);
  MmioWrite32 (AUD_IFRAO_AUDIO26M_CLR, AUD_IFRAO_AUDIO26M);   // audio-0
  MmioWrite32 (AUD_IFRAO_AUDIO_CLR, AUD_IFRAO_AUDIO);         // audio-1
  MmioWrite32 (AUD_PWR_CON, MmioRead32 (AUD_PWR_CON) & ~AUD_SRAM_PDN);
  if (!AudWaitSramAck (&Last)) {
    AudRec (AUD_REC_DETAIL, Last);
    return AUD_STEP_SRAM_ACK;
  }
  AudStepDone (AUD_STEP_SRAM_ACK);

  // Step 4: scpsys_bus_protect_disable; BUS_PROT_IGN skips the ack.
  MmioWrite32 (AUD_PROT_EN_2_CLR, AUD_PROT_AUDIO);
  AudStepDone (AUD_STEP_BUS_PROTECT);

  // Step 5: mt6789_afe_enable_clock. ifrao_audio, ifrao_audio26m and
  // aud_intbus_sel are already enabled by scpsys (CCF writes nothing again).
  AudMuxEnable (&mAudioSel);
  AudMuxSetParent (&mAudioSel, 0);
  AudMuxSetParent (&mIntbusSel, 0);
  AudMuxSetParent (&mAudioHSel, 3);
  AudStepDone (AUD_STEP_AFE_CLOCKS);

  // Step 6: regmap_update_bits(infracfg, PERI_BUS_DCM_CTRL, BIT(29), BIT(29)).
  Val = MmioRead32 (AUD_PERI_BUS_DCM_CTRL);
  if ((Val & AUD_AUDIO_DCM) == 0) {
    MmioWrite32 (AUD_PERI_BUS_DCM_CTRL, Val | AUD_AUDIO_DCM);
  }
  AudStepDone (AUD_STEP_INFRA_DCM);

  // Steps 7 and 8: ATF audio SMCs.
  AudRec (AUD_REC_SMC_INIT, AudSmc (AUD_SMC_OP_INIT));
  AudStepDone (AUD_STEP_SMC_INIT);
  AudRec (AUD_REC_SMC_DRAM, AudSmc (AUD_SMC_OP_DRAM_REQUEST));
  AudStepDone (AUD_STEP_SMC_DRAM);

  // Step 9: apll2_mux_setting(true). CCF prepares APLL2 when aud_2_sel is
  // enabled on it, or when it is switched to it while enabled.
  if (AudMuxParent (&mAud2Sel) == 1U) {
    AudApll2Prepare ();
    AudMuxEnable (&mAud2Sel);
  } else {
    AudMuxEnable (&mAud2Sel);
    AudApll2Prepare ();
    AudMuxSetParent (&mAud2Sel, 1);
  }
  AudMuxEnable (&mEngen2Sel);
  AudMuxSetParent (&mEngen2Sel, 3);
  AudStepDone (AUD_STEP_APLL2_MUX);

  // Step 10: pinctrl_commit_state applies every mux first, then the configs
  // (drivers/pinctrl/core.c:1286-1320); bias-disable precedes
  // input-schmitt-enable (pinconf-generic.c:165, 180). Pull type PUPD:
  // PU=0, PD=0 (pinctrl-paris.c:219-224, pinctrl-mtk-common-v2.c:665-697,
  // 900-933); schmitt: DIR=0 then SMT=1 (pinctrl-paris.c:272-281).
  for (UINTN Index = 0; Index < ARRAY_SIZE (mI2s3Pins); ++Index) {
    MmioWrite32 (AUD_GPIO_MODE6_MWR, (0x8U | AUD_I2S3_FUNC) << ((mI2s3Pins[Index].Pin - 48U) * 4U));
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (mI2s3Pins); ++Index) {
    MmioWrite32 (AUD_BM_PU_CLR, 1U << mI2s3Pins[Index].PullBit);
    MmioWrite32 (AUD_BM_PD_CLR, 1U << mI2s3Pins[Index].PullBit);
    MmioWrite32 (AUD_GPIO_DIR1_CLR, 1U << (mI2s3Pins[Index].Pin - 32U));
    MmioWrite32 (AUD_BM_SMT_SET, BIT0);
  }
  AudStepDone (AUD_STEP_PINCTRL);

  // Step 11: the exact prerequisites Windows/MtkAudio checks.
  Rule = AudVerify ();
  if (Rule != 0) {
    AudRec (AUD_REC_DETAIL, Rule);
    return AUD_STEP_VERIFY;
  }
  AudStepDone (AUD_STEP_VERIFY);

  // Step 12: the codec uplink pins, after every playback prerequisite.
  Rule = AudConfigureMtkaifPins (mMtkaifPins, ARRAY_SIZE (mMtkaifPins), AUD_LM_SMT_MTKAIF);
  if (Rule != 0) {
    AudRec (AUD_REC_DETAIL, Rule);
    return AUD_STEP_MTKAIF_PINS;
  }
  AudStepDone (AUD_STEP_MTKAIF_PINS);

  // Step 13: the DT's aud_dat_mosi_on state carries headphone playback.
  Rule = AudConfigureMtkaifPins (mMtkaifMosiPins, ARRAY_SIZE (mMtkaifMosiPins), AUD_LM_SMT_MOSI);
  if (Rule != 0) {
    AudRec (AUD_REC_DETAIL, Rule);
    return AUD_STEP_MTKAIF_MOSI;
  }
  AudStepDone (AUD_STEP_MTKAIF_MOSI);
  return 0;
}

STATIC VOID EFIAPI
AudOnReadyToBoot (IN EFI_EVENT Event, IN VOID *Context)
{
  UINT32 Failed;
  UINT32 Result;

  (VOID)Event;
  (VOID)Context;
  if (mDone) {
    return;
  }
  mDone = TRUE;

  AudRec (AUD_REC_PRE_STATUS, MmioRead32 (AUD_PWR_STATUS));
  AudRec (AUD_REC_PRE_PWR_CON, MmioRead32 (AUD_PWR_CON));
  AudRecFlush ();
  Failed = AudPowerUp ();
  Result = Failed == 0 ? AUD_RES_READY : (AUD_RES_FAILED | Failed);
  AudRec (AUD_REC_RESULT, Result);
  AudRecFlush ();
  DEBUG ((DEBUG_INFO, "T70 audio: result 0x%x steps 0x%x\n", Result, mSteps));
}

EFI_STATUS EFIAPI
AudioPowerDxeEntryPoint (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  (VOID)ImageHandle;
  (VOID)SystemTable;
  // No previous boot's record may survive into this one.
  for (UINTN Offset = 0; Offset < AUD_REC_BYTES; Offset += 4U) {
    AudRec (Offset, 0);
  }
  AudRec (AUD_REC_SIGNATURE, AUD_REC_MAGIC);
  AudRec (AUD_REC_VERSION_OFS, AUD_REC_VERSION);
  AudRec (AUD_REC_RESULT, AUD_RES_PENDING);
  AudRecFlush ();
  return gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, AudOnReadyToBoot, NULL,
                             &gEfiEventReadyToBootGuid, &mReadyToBoot);
}
