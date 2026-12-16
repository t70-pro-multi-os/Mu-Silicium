// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Library/MtkThermalCore.h>

/* effective.dtb /thermal-ntc1 temperature-lookup-table, temperature column
 * -40000 + index*1000 mC. AP zone references ntc1 phandle 0x1e.
 * Stock thermal-generic-adc.ko gadc_thermal_get_temp .text+0x260..0x2d0:
 * descending processed values, endpoint clamp, integer linear interpolation.
 * Pure conversion only: neither sensor freshness nor ADC availability proven.
 */
static const int ApProcessedAdc[166] = {
  1760, 1757, 1754, 1751, 1747, 1744, 1740, 1736, 1731, 1727, 1722, 1716,
  1711, 1705, 1699, 1693, 1686, 1679, 1672, 1664, 1656, 1648, 1639, 1630,
  1620, 1610, 1599, 1588, 1577, 1565, 1553, 1540, 1527, 1514, 1500, 1485,
  1470, 1455, 1439, 1423, 1406, 1389, 1372, 1354, 1335, 1317, 1298, 1279,
  1259, 1239, 1219, 1198, 1178, 1157, 1136, 1115, 1093, 1072, 1050, 1029,
  1007, 986, 964, 943, 921, 900, 879, 858, 837, 816, 796, 775,
  755, 736, 716, 697, 678, 659, 641, 623, 605, 588, 571, 555,
  538, 523, 507, 492, 477, 463, 449, 435, 422, 409, 396, 384,
  372, 360, 349, 338, 327, 317, 307, 297, 288, 279, 270, 261,
  253, 245, 237, 230, 222, 215, 209, 202, 196, 189, 183, 178,
  172, 167, 161, 156, 151, 147, 142, 138, 133, 129, 125, 121,
  118, 114, 111, 107, 104, 101, 98, 95, 92, 89, 87, 84,
  81, 79, 77, 74, 72, 70, 68, 66, 64, 62, 61, 59,
  57, 56, 54, 52, 51, 50, 48, 47, 46, 44
};

int MtkThermalApNtcConvert(int ProcessedAdc, MTK_THERMAL_SAMPLE *Sample)
{
  unsigned int Index;
  int Temperature, Clamp = 0;
  if (Sample == 0) return 0;
  if (ProcessedAdc >= ApProcessedAdc[0]) {
    Temperature = -40000;
    Clamp = ProcessedAdc > ApProcessedAdc[0] ? 1 : 0;
  } else if (ProcessedAdc <= ApProcessedAdc[165]) {
    Temperature = 125000;
    Clamp = ProcessedAdc < ApProcessedAdc[165] ? -1 : 0;
  } else {
    for (Index = 1; ProcessedAdc < ApProcessedAdc[Index]; ++Index) {}
    /* Input is bracketed before arithmetic; product <= 22000. Signed
     * division truncates toward zero, matching the shipped interpolation. */
    Temperature = -40000 + ((int)Index - 1) * 1000 +
      (ProcessedAdc - ApProcessedAdc[Index - 1]) * 1000 /
      (ApProcessedAdc[Index] - ApProcessedAdc[Index - 1]);
  }
  Sample->MilliCelsius = Temperature;
  Sample->Clamped = Clamp;
  return 1;
}

/* Stock soc_temp_lvts.ko mt6789_efuse_to_cal_data and check_cal_data_v1.
 * The upper half of word 7 has no sensor. Words 8..11 hold 24-bit RC
 * values and contribute to the decision to use the default calibration.
 */
int MtkThermalLvtsCalibration(const unsigned int Words[MTK_LVTS_EFUSE_WORDS],
                             MTK_LVTS_CALIBRATION *Calibration)
{
  unsigned int Index, Used;
  if (!Words || !Calibration || Words[0] == 0xffffffffU) return 0;
  Used = (Words[0] >> 24) | (Words[7] & 0xffffU);
  for (Index = 1; Index < MTK_LVTS_EFUSE_WORDS; ++Index) {
    if (Words[Index] == 0xffffffffU) return 0;
    if (Index < 7) Used |= Words[Index];
    if (Index >= 8) Used |= Words[Index] & 0xffffffU;
  }
  Calibration->Golden = Used ? Words[0] >> 24 : 60;
  for (Index = 0; Index < MTK_LVTS_SENSOR_COUNT; ++Index) {
    Calibration->CountR[Index] = Used ?
      (Words[1 + Index / 2] >> (16 * (Index % 2))) & 0xffffU : 0x88b8U;
  }
  for (Index = 0; Index < MTK_LVTS_CONTROLLER_COUNT; ++Index)
    Calibration->CountRc[Index] = Used ? Words[8 + Index] & 0xffffffU : 2750U;
  return 1;
}

/* stock MT6789 lvts_raw_to_temp_v1. The signed shift rounds down, even
 * for a negative product that is not an exact multiple of 2^14.
 */
/* Stock pmic_temp.ko mt6366_get_cali_data, pmic_temp_probe and
 * pmic_get_temp. Preserve the two separate signed divisions because the
 * offset and measured voltage are truncated independently. */
int MtkThermalPmicConvert(const unsigned short Trim[6], unsigned int Site,
                          unsigned int Millivolts, int *MilliCelsius)
{
  static const unsigned int RefWord[MTK_PMIC_THERMAL_SITES] = {1, 4, 5, 3};
  int Golden = 50, Reference = 1600, Slope = 0;
  int Denominator, ReferenceMv;

  if (!Trim || !MilliCelsius || Site >= MTK_PMIC_THERMAL_SITES || Millivolts > 1800)
    return 0;
  if (Trim[0] & 0x100U) {
    Golden = Trim[0] & 0x3fU;
    if (Golden < 38 || Golden > 60)
      Golden = 53;
    Reference = Site == 3 ? Trim[3] >> 5 : Trim[RefWord[Site]] & 0x1fff;
    if (Trim[3] & 0x10U) {
      Slope = Trim[2] & 0x3fU;
      if (Trim[2] & 0x100U)
        Slope = -Slope;
    }
  }
  Denominator = (Site ? 1863 : 1681) + 10 * Slope;
  ReferenceMv = Reference * 1800 / 4096;
  *MilliCelsius = Golden * 500 + (int)(ReferenceMv * 1000000LL / Denominator) -
                  (int)(Millivolts * 1000000LL / Denominator);
  return 1;
}

int MtkThermalLvtsConvert(unsigned int Code, unsigned int Golden, int *MilliCelsius)
{
  if (!MilliCelsius || !Code || Code > 0xffff || Golden > 255)
    return 0;
  *MilliCelsius = (int)Golden * 500 + 250460 -
    (int)((250460ULL * Code + 16383) / 16384);
  return 1;
}

int MtkThermalToAcpi(int MilliCelsius, unsigned int *DeciKelvin)
{
  if (DeciKelvin == 0 || MilliCelsius < -40000 || MilliCelsius > 125000)
    return 0;
  *DeciKelvin = (unsigned int)(MilliCelsius + 273150 + 50) / 100;
  return 1;
}

/* MT6789 AP domain: vendor mt6789_tc_settings and soc_temp_lvts.h. */
enum {
  LvtsBankCount = 4,
  LvtsBankStride = 0x100,
  LvtsMonitor0 = 0x00,
  LvtsMonitor1 = 0x04,
  LvtsMonitor2 = 0x08,
  LvtsInterruptEnable = 0x0c,
  LvtsInterruptStatus = 0x10,
  LvtsFilter = 0x38,
  LvtsSensingState = 0x3c,
  LvtsSensorSelect = 0x40,
  LvtsScale = 0x48,
  LvtsDeviceId = 0x4c,
  LvtsCommand = 0x50,
  LvtsEdata = 0x54,
  LvtsMeasure = 0x90,
  LvtsDeviceReadData = 0xb0,
  LvtsProtection = 0xc0,
  LvtsStage1Trip = 0xc4,
  LvtsStage2Trip = 0xc8,
  LvtsRebootTrip = 0xcc,
  LvtsClock = 0xe4,
  LvtsSpare0 = 0xf0
};

#define LVTS_POINTS_MASK 0x0fU
#define LVTS_SINGLE_SENSE 0x0200U
#define LVTS_SENSING_BUSY 0x0481U
#define LVTS_DEVICE_ACCESS 0x01000000U
#define LVTS_DEVICE_SENSING 0x02000000U
#define LVTS_DEVICE_WRITE 0xc1030000U
#define LVTS_DEVICE_READ 0xc1020000U
#define LVTS_RESET_DEVICE 0xc103ffffU
#define LVTS_READ_DEVICE_ID 0xc502fc00U
#define LVTS_SENSOR_INDEX 0x13121110U
#define LVTS_SCALE_RULES 0x0300U
#define LVTS_RCK_MASK 0xffffffU
#define LVTS_MEASURE_VALID 0x10000U
#define LVTS_PROTECTION_OFFSET 0x3fffU
#define LVTS_REBOOT_MILLIC 113500
#define LVTS_LK_MAGIC 0x0555U
#define LVTS_UNREADABLE 0xffffffffU

static const unsigned int LvtsPoints[LvtsBankCount] = {4, 4, 4, 1};
static const unsigned int LvtsDominator[LvtsBankCount] = {1, 2, 0, 0};

static unsigned long long LvtsCalibratedCount(unsigned int R, unsigned int Rc)
{
  return ((unsigned long long)R * Rc) >> 14;
}

static int LvtsTrimValid(const MTK_LVTS_CALIBRATION *Calibration)
{
  unsigned int Index;

  if (!Calibration || !Calibration->Golden || Calibration->Golden > 255U)
    return 0;
  for (Index = 0; Index < MTK_LVTS_SENSOR_COUNT; ++Index)
    if (!Calibration->CountR[Index] || Calibration->CountR[Index] > 0xffffU)
      return 0;
  for (Index = 0; Index < LvtsBankCount; ++Index)
    if (!Calibration->CountRc[Index] || Calibration->CountRc[Index] > LVTS_RCK_MASK)
      return 0;
  return 1;
}

int MtkThermalLvtsCalibrationMatches(const MTK_LVTS_CALIBRATION *Calibration,
                                     unsigned int Index, unsigned int Register)
{
  unsigned int R, Factory;
  unsigned long long MinRc, MaxRc, Candidate;

  if (!Calibration || Index >= MTK_LVTS_SENSOR_COUNT ||
      !Calibration->Golden || Calibration->Golden > 255U ||
      !Register || Register > LVTS_RCK_MASK)
    return 0;

  R = Calibration->CountR[Index];
  Factory = Calibration->CountRc[Index / 4U];
  if (!R || R > 0xffffU || !Factory || Factory > LVTS_RCK_MASK)
    return 0;

  /* The vendor accepts floor(max*1000/min) <= 1061. Thus max*1000
   * must be strictly less than min*1062. Factory is in the interval
   * and is also the value used when the measured count was zero. */
  MinRc = (1000ULL * Factory) / 1062U + 1U;
  MaxRc = (1062ULL * Factory - 1U) / 1000U;
  if (MaxRc > LVTS_RCK_MASK)
    MaxRc = LVTS_RCK_MASK;

  /* Find the smallest permitted Rc that could produce Register. Test
   * the product as well as the ratio: incrementing Rc can skip EDATA
   * values when R is larger than 2^14. */
  Candidate = (16384ULL * Register + R - 1U) / R;
  if (Candidate < MinRc)
    Candidate = MinRc;
  return Candidate <= MaxRc && LvtsCalibratedCount(R, (unsigned int)Candidate) == Register;
}

static unsigned int LvtsProtectionSensor(unsigned int Bank)
{
  return ((LvtsDominator[Bank] << 2) + 2U) << 16;
}

static unsigned int LvtsRebootCode(const MTK_LVTS_CALIBRATION *Calibration)
{
  /* Inverse of MT6789 lvts_raw_to_temp_v1; stock truncates the quotient. */
  return (unsigned int)(((Calibration->Golden * 500ULL + 250460U -
                          LVTS_REBOOT_MILLIC) * 16384U) / 250460U);
}

static unsigned int LvtsMonitorValue(unsigned int Bank)
{
  return LVTS_SINGLE_SENSE | ((1U << LvtsPoints[Bank]) - 1U);
}

static int LvtsCold(const MTK_LVTS_INIT_IO *Io)
{
  static const unsigned int CheckZero[] = {
    LvtsInterruptEnable, LvtsProtection, LvtsStage1Trip, LvtsStage2Trip, LvtsRebootTrip
  };
  unsigned int Bank, Offset, Index, Value;

  /* Make a read-only pass over every bank before resetting the domain.
   * A disabled monitor may have single-sense set. A clock by itself does
   * not mean a bank is sensing; active slots, protection or a valid sample do. */
  for (Bank = 0; Bank < LvtsBankCount; ++Bank) {
    Offset = Bank * LvtsBankStride;
    if (Io->Read32(Io->Context, Offset + LvtsMonitor0) & LVTS_POINTS_MASK)
      return 0;
    for (Index = 0; Index < sizeof(CheckZero) / sizeof(CheckZero[0]); ++Index)
      if (Io->Read32(Io->Context, Offset + CheckZero[Index]) != 0)
        return 0;
    if (Io->Read32(Io->Context, Offset + LvtsClock) > 1U ||
        (Io->Read32(Io->Context, Offset + LvtsSensingState) & LVTS_SENSING_BUSY) ||
        (Io->Read32(Io->Context, Offset + LvtsCommand) & (LVTS_DEVICE_ACCESS | LVTS_DEVICE_SENSING)))
      return 0;
    Value = Io->Read32(Io->Context, Offset + LvtsSpare0);
    if (Value == LVTS_UNREADABLE || (Value & 0xfffU) == LVTS_LK_MAGIC)
      return 0;
    for (Index = 0; Index < 4U; ++Index)
      if (Io->Read32(Io->Context, Offset + LvtsMeasure + 4U * Index) & LVTS_MEASURE_VALID)
        return 0;
  }

  return 1;
}

static int LvtsWriteCheck(const MTK_LVTS_INIT_IO *Io, unsigned int Offset,
                          unsigned int Value)
{
  Io->Write32(Io->Context, Offset, Value);
  return Io->Read32(Io->Context, Offset) == Value;
}

static int LvtsPollClear(const MTK_LVTS_INIT_IO *Io, unsigned int Offset, unsigned int Mask)
{
  unsigned int Elapsed, Value;

  for (Elapsed = 0; Elapsed <= 200U; Elapsed += 2U) {
    Value = Io->Read32(Io->Context, Offset);
    if (Value == LVTS_UNREADABLE)
      return 0;
    if (!(Value & Mask))
      return 1;
    if (Elapsed != 200U)
      Io->DelayUs(Io->Context, 2U);
  }

  return 0;
}

static int LvtsDeviceWrite(const MTK_LVTS_INIT_IO *Io, unsigned int Bank,
                           unsigned int Command)
{
  unsigned int Offset = Bank * LvtsBankStride + LvtsCommand;

  Io->Write32(Io->Context, Offset, Command);
  Io->DelayUs(Io->Context, 5U);
  return LvtsPollClear(Io, Offset, LVTS_DEVICE_ACCESS);
}

static int LvtsStartDevices(const MTK_LVTS_INIT_IO *Io)
{
  /* device_enable_and_init_v5: stop, 20 us window, LP delay, chopping. */
  static const unsigned int Init[] = {
    0x0300U, 0x0420U, 0x0500U, 0x07a6U, 0x0cfcU, 0x0a8cU, 0x098dU, 0x08f1U
  };
  unsigned int Bank, Offset, Index;

  for (Bank = 0; Bank < LvtsBankCount; ++Bank) {
    Offset = Bank * LvtsBankStride;
    if (!LvtsWriteCheck(Io, Offset + LvtsClock, 1U) ||
        !LvtsDeviceWrite(Io, Bank, LVTS_RESET_DEVICE) ||
        !LvtsDeviceWrite(Io, Bank, LVTS_READ_DEVICE_ID) ||
        (Io->Read32(Io->Context, Offset + LvtsDeviceId) & 0xffU) != 0x81U + Bank)
      return 0;
  }

  for (Bank = 0; Bank < LvtsBankCount; ++Bank)
    for (Index = 0; Index < sizeof(Init) / sizeof(Init[0]); ++Index)
      if (!LvtsDeviceWrite(Io, Bank, LVTS_DEVICE_WRITE | Init[Index]))
        return 0;

  return 1;
}

static int LvtsMeasureRck(const MTK_LVTS_INIT_IO *Io,
                          const MTK_LVTS_CALIBRATION *Calibration,
                          unsigned int Edata[MTK_LVTS_SENSOR_COUNT])
{
  unsigned int Bank, Slot, Offset, Rc, Factory, Small, Large, Index;
  unsigned long long Product;

  /* FEATURE_DEVICE_AUTO_RCK is zero on MT6789. Follow the v5 manual
   * measurement, including stock's substitution of the factory count. */
  for (Bank = 0; Bank < LvtsBankCount; ++Bank) {
    Offset = Bank * LvtsBankStride;
    Factory = Calibration->CountRc[Bank];
    if (!LvtsDeviceWrite(Io, Bank, LVTS_DEVICE_WRITE | 0x0e00U))
      return 0;
    for (Slot = 0; Slot < LvtsPoints[Bank]; ++Slot) {
      if (!LvtsDeviceWrite(Io, Bank, LVTS_DEVICE_WRITE | 0x0d00U | Slot) ||
          !LvtsDeviceWrite(Io, Bank, LVTS_DEVICE_WRITE | 0x06f8U) ||
          !LvtsDeviceWrite(Io, Bank, LVTS_DEVICE_WRITE | 0x0500U) ||
          !LvtsDeviceWrite(Io, Bank, LVTS_DEVICE_WRITE | 0x0420U) ||
          !LvtsDeviceWrite(Io, Bank, LVTS_DEVICE_WRITE | 0x0302U))
        return 0;

      Io->DelayUs(Io->Context, 50U);
      if (!LvtsPollClear(Io, Offset + LvtsCommand, LVTS_DEVICE_SENSING))
        return 0;
      Io->Write32(Io->Context, Offset + LvtsCommand, LVTS_DEVICE_READ);
      if (!LvtsPollClear(Io, Offset + LvtsCommand, LVTS_DEVICE_ACCESS))
        return 0;

      Rc = Io->Read32(Io->Context, Offset + LvtsDeviceReadData);
      if (Rc == LVTS_UNREADABLE)
        return 0;
      Io->DelayUs(Io->Context, 5U);
      Rc &= LVTS_RCK_MASK;
      Small = Rc < Factory ? Rc : Factory;
      Large = Rc > Factory ? Rc : Factory;
      if (!Small || 1000ULL * Large >= 1062ULL * Small)
        Rc = Factory;

      Index = Bank * 4U + Slot;
      Product = LvtsCalibratedCount(Calibration->CountR[Index], Rc);
      if (!Product || Product > LVTS_RCK_MASK)
        return 0;
      Edata[Index] = (unsigned int)Product;
    }
    if (!LvtsDeviceWrite(Io, Bank, LVTS_DEVICE_WRITE | 0x0d10U))
      return 0;
  }

  return 1;
}

static int LvtsConfigure(const MTK_LVTS_INIT_IO *Io,
                         const unsigned int Edata[MTK_LVTS_SENSOR_COUNT])
{
  unsigned int Bank, Offset, Slot, Status;

  for (Bank = 0; Bank < LvtsBankCount; ++Bank) {
    Offset = Bank * LvtsBankStride;
    for (Slot = 0; Slot < LvtsPoints[Bank]; ++Slot)
      if (!LvtsWriteCheck(Io, Offset + LvtsEdata + 4U * Slot, Edata[Bank * 4U + Slot]))
        return 0;

    /* init_controller_v4; stock speed 118/118/118/118 us, filter 1. */
    if (!LvtsWriteCheck(Io, Offset + LvtsMonitor0, LVTS_SINGLE_SENSE) ||
        !LvtsPollClear(Io, Offset + LvtsSensingState, LVTS_SENSING_BUSY) ||
        !LvtsDeviceWrite(Io, Bank, LVTS_DEVICE_WRITE | 0x06b8U) ||
        !LvtsWriteCheck(Io, Offset + LvtsSensorSelect, LVTS_SENSOR_INDEX) ||
        !LvtsWriteCheck(Io, Offset + LvtsScale, LVTS_SCALE_RULES) ||
        !LvtsWriteCheck(Io, Offset + LvtsMonitor1, 0x0010000cU) ||
        !LvtsWriteCheck(Io, Offset + LvtsMonitor2, 0x00010001U) ||
        !LvtsWriteCheck(Io, Offset + LvtsFilter, 0) ||
        !LvtsWriteCheck(Io, Offset + LvtsInterruptEnable, 0))
      return 0;

    Status = Io->Read32(Io->Context, Offset + LvtsInterruptStatus);
    if (Status == LVTS_UNREADABLE)
      return 0;
    if (Status)
      Io->Write32(Io->Context, Offset + LvtsInterruptStatus, Status);
    if (Io->Read32(Io->Context, Offset + LvtsInterruptStatus) != 0)
      return 0;
  }

  return 1;
}

static int LvtsProtect(const MTK_LVTS_INIT_IO *Io, unsigned int Trip)
{
  unsigned int Bank, Offset, Protection;

  /* Configure the RGU comparator after all banks have passed their
   * configuration checks. The separate AP interrupt stays masked. */
  for (Bank = 0; Bank < LvtsBankCount; ++Bank) {
    Offset = Bank * LvtsBankStride;
    Protection = LvtsProtectionSensor(Bank);
    if (!LvtsWriteCheck(Io, Offset + LvtsProtection, Protection | LVTS_PROTECTION_OFFSET) ||
        !LvtsWriteCheck(Io, Offset + LvtsRebootTrip, Trip))
      return 0;
  }

  return 1;
}

static int LvtsStartMonitor(const MTK_LVTS_INIT_IO *Io, unsigned int Bank)
{
  unsigned int Offset = Bank * LvtsBankStride;
  unsigned int SampleOffset = Offset + LvtsMeasure + 4U * LvtsDominator[Bank];
  unsigned int Attempt, Sample;
  int SampleValid = 0;

  if (!LvtsWriteCheck(Io, Offset + LvtsMonitor0, LvtsMonitorValue(Bank)))
    return 0;

  /* Do not expose the reboot comparator to an uninitialized raw value.
   * Keep this bank's stock offset until its selected sensor is valid. */
  for (Attempt = 0; Attempt < 20U; ++Attempt) {
    Sample = Io->Read32(Io->Context, SampleOffset);
    if (Sample == LVTS_UNREADABLE)
      return 0;
    if ((Sample & LVTS_MEASURE_VALID) && (Sample & 0xffffU)) {
      SampleValid = 1;
      break;
    }
    Io->DelayUs(Io->Context, 50U);
  }
  if (!SampleValid)
    return 0;

  /* If the readback fails, try restoring the conservative offset.
   * The owning device retries the complete reset on its next D0 entry. */
  if (LvtsWriteCheck(Io, Offset + LvtsProtection, LvtsProtectionSensor(Bank)))
    return 1;
  (void)LvtsWriteCheck(Io, Offset + LvtsProtection,
                       LvtsProtectionSensor(Bank) | LVTS_PROTECTION_OFFSET);
  return 0;
}

int MtkThermalLvtsInitialize(const MTK_LVTS_INIT_IO *Io,
                            const MTK_LVTS_CALIBRATION *Calibration)
{
  unsigned int Edata[MTK_LVTS_SENSOR_COUNT], Bank, Trip;
  int RetryOwnReset;

  if (!Io || !Io->Read32)
    return 0;

  RetryOwnReset = Io->OwnedResetPending && *Io->OwnedResetPending != 0;
  if (!LvtsCold(Io) && !RetryOwnReset)
    return 1; /* Preserve inherited state; the caller validates each sample. */
  if (!Io->Write32 || !Io->DelayUs || !Io->Reset ||
      !Io->OwnedResetPending || !LvtsTrimValid(Calibration))
    return 0;

  Trip = LvtsRebootCode(Calibration);
  if (!Trip || Trip > 0xffffU)
    return 0;

  /* Stock lvts_init resets the controller domain before issuing the
   * device-local resets. The same device owns a retry after a failed start. */
  /* From this point, only this device may retry the reset, including a
   * reset callback that fails after the platform has partially acted. */
  *Io->OwnedResetPending = 1;
  if (!Io->Reset(Io->Context))
    return 0;
  if (!LvtsCold(Io) || !LvtsStartDevices(Io) ||
      !LvtsMeasureRck(Io, Calibration, Edata) ||
      !LvtsConfigure(Io, Edata) || !LvtsProtect(Io, Trip))
    return 0;

  for (Bank = 0; Bank < LvtsBankCount; ++Bank)
    if (!LvtsStartMonitor(Io, Bank))
      return 0;

  *Io->OwnedResetPending = 0;
  return 1;
}
