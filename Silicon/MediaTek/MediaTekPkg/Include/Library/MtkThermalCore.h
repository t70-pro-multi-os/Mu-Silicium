// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MTK_THERMAL_CORE_H
#define MTK_THERMAL_CORE_H

/* T70 Pro stock thermal conversions.
 * Input is the stock IIO processed channel value, NOT an ADC register code.
 * Physical voltage scaling must be verified when a runtime provider is added.
 */
typedef struct {
  int MilliCelsius;
  int Clamped; /* -1: below table ADC range, +1: above, 0: in range. */
} MTK_THERMAL_SAMPLE;

/* Returns 0 for a null output; otherwise 1. Extreme inputs clamp as stock
 * does, but expose that fact so callers need not treat them as valid sensors.
 */
int MtkThermalApNtcConvert(int ProcessedAdc, MTK_THERMAL_SAMPLE *Sample);
/* MT6366 PMU, VCORE, VPROC and VGPU in DT sensor order. The caller must
 * supply a complete mt6366-e-data cell and the matching processed IIO mV.
 * Validate the result with MtkThermalToAcpi before reporting to Windows. */
#define MTK_PMIC_THERMAL_SITES 4U
int MtkThermalPmicConvert(const unsigned short Trim[6], unsigned int Site,
                          unsigned int Millivolts, int *MilliCelsius);

#define MTK_LVTS_EFUSE_DATA1_WORDS 11U
#define MTK_LVTS_EFUSE_WORDS (MTK_LVTS_EFUSE_DATA1_WORDS + 1U)

#define MTK_LVTS_SENSOR_COUNT 13U
#define MTK_LVTS_CONTROLLER_COUNT 4U

typedef struct {
  unsigned int Golden;
  unsigned int CountR[MTK_LVTS_SENSOR_COUNT];
  unsigned int CountRc[MTK_LVTS_CONTROLLER_COUNT];
} MTK_LVTS_CALIBRATION;

typedef struct {
  void *Context;
  unsigned int (*Read32)(void *, unsigned int);
  void (*Write32)(void *, unsigned int, unsigned int);
  void (*DelayUs)(void *, unsigned int);
  int (*Reset)(void *);
  /* Set only after this caller successfully resets a cold domain. This lets
   * the same device retry its own incomplete reset without resetting
   * controller state inherited from firmware or another owner. */
  unsigned int *OwnedResetPending;
} MTK_LVTS_INIT_IO;

/* Decode the complete stock nvmem trim. Only wholly blank trim fields use
 * stock defaults. Partial fields remain visible for cold-start validation.
 * A failed read leaves the output unchanged. */
int MtkThermalLvtsCalibration(const unsigned int Words[MTK_LVTS_EFUSE_WORDS],
                             MTK_LVTS_CALIBRATION *Calibration);
/* Accept only an EDATA word that stock manual RCK could produce for Index. */
int MtkThermalLvtsCalibrationMatches(const MTK_LVTS_CALIBRATION *Calibration,
                                    unsigned int Index, unsigned int Register);
/* Caller opens the clock and serializes domain access. Offsets are relative
 * to the LVTS window. An inherited or unknown domain is left untouched and
 * returns 1 for sample-level validation. Cold startup needs full trims, Reset,
 * and OwnedResetPending. Only the same caller may retry a partially completed
 * reset. Cold startup returns 1 after every bank produces a valid sample and
 * its RGU protection offset is released. */
int MtkThermalLvtsInitialize(const MTK_LVTS_INIT_IO *Io,
                            const MTK_LVTS_CALIBRATION *Calibration);
/* MT6789 LVTS measurement code and factory golden temperature in half-degree
 * units. Returns 0 for invalid inputs and leaves the result unchanged. */
int MtkThermalLvtsConvert(unsigned int Code, unsigned int Golden, int *MilliCelsius);
/* Rounded nearest tenth kelvin. Only table temperature range accepted;
 * invalid input/output returns 0 and leaves output unchanged. */
int MtkThermalToAcpi(int MilliCelsius, unsigned int *DeciKelvin);
#endif
