// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Library/MtkThermalCore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
static unsigned Checks;
#define CHECK(x) do { ++Checks; if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); abort(); } } while(0)
static unsigned Be32(const unsigned char *P) {
  return (unsigned)P[0]<<24 | (unsigned)P[1]<<16 | (unsigned)P[2]<<8 | P[3];
}
static int Signed32(const unsigned char *P) {
  unsigned V=Be32(P);
  return V<=INT_MAX ? (int)V : -1-(int)(~V);
}
typedef struct {
  unsigned int Register[0x400 / sizeof(unsigned int)];
  unsigned int ResetCalls;
  unsigned int DelayUs;
  unsigned int FailSampleBank;
  unsigned int FailSampleValue;
  unsigned int FailReleaseBank;
  int FailResetOnce;
} LVTS_INIT_TEST;

enum {
  TEST_LVTS_STRIDE = 0x100,
  TEST_LVTS_MONITOR0 = 0x00,
  TEST_LVTS_PROTECTION = 0xc0,
  TEST_LVTS_REBOOT_TRIP = 0xcc,
  TEST_LVTS_MEASURE = 0x90,
  TEST_LVTS_DEVICE_ID = 0x4c,
  TEST_LVTS_DEVICE_READ_DATA = 0xb0,
  TEST_LVTS_COMMAND = 0x50,
  TEST_LVTS_SAMPLE_VALID = 0x10000,
  TEST_LVTS_PROTECTION_OFFSET = 0x3fff,
  TEST_LVTS_DEVICE_ACCESS = 0x01000000,
  TEST_LVTS_DEVICE_READ = 0xc1020000,
};

static const unsigned int TestLvtsDominator[4] = {1, 2, 0, 0};

static unsigned int TestLvtsRead(void *Context, unsigned int Offset) {
  LVTS_INIT_TEST *Test = Context;
  CHECK(Offset % sizeof(unsigned int) == 0);
  CHECK(Offset < sizeof(Test->Register));
  return Test->Register[Offset / sizeof(unsigned int)];
}

static void LvtsInitWrite(void *Context, unsigned int Offset, unsigned int Value) {
  LVTS_INIT_TEST *Test = Context;
  unsigned int Bank, Register;
  CHECK(Offset % sizeof(unsigned int) == 0);
  CHECK(Offset < sizeof(Test->Register));
  Bank = Offset / TEST_LVTS_STRIDE;
  Register = Offset % TEST_LVTS_STRIDE;

  if (Register == TEST_LVTS_PROTECTION &&
      Bank == Test->FailReleaseBank &&
      Value != 0 && (Value & TEST_LVTS_PROTECTION_OFFSET) == 0) {
    Test->FailReleaseBank = UINT_MAX;
    return;
  }

  Test->Register[Offset / sizeof(unsigned int)] = Value;
  if (Register == TEST_LVTS_COMMAND) {
    Test->Register[Offset / sizeof(unsigned int)] &= ~TEST_LVTS_DEVICE_ACCESS;
    if ((Value & 0xff00U) == 0xfc00U)
      Test->Register[(Bank * TEST_LVTS_STRIDE + TEST_LVTS_DEVICE_ID) / sizeof(unsigned int)] =
          0x81U + Bank;
    if (Value == TEST_LVTS_DEVICE_READ)
      Test->Register[(Bank * TEST_LVTS_STRIDE + TEST_LVTS_DEVICE_READ_DATA) / sizeof(unsigned int)] =
          2800U;
  }
  if (Register == TEST_LVTS_MONITOR0 && (Value & 0x0fU)) {
    unsigned int SampleOffset = Bank * TEST_LVTS_STRIDE + TEST_LVTS_MEASURE +
                                4U * TestLvtsDominator[Bank];
    CHECK((Test->Register[(Bank * TEST_LVTS_STRIDE + TEST_LVTS_PROTECTION) /
                           sizeof(unsigned int)] &
           TEST_LVTS_PROTECTION_OFFSET) == TEST_LVTS_PROTECTION_OFFSET);
    Test->Register[SampleOffset / sizeof(unsigned int)] =
        Bank == Test->FailSampleBank ? Test->FailSampleValue :
        TEST_LVTS_SAMPLE_VALID + 16384U - Bank;
  }
}

static void LvtsInitDelay(void *Context, unsigned int Microseconds) {
  LVTS_INIT_TEST *Test = Context;
  Test->DelayUs += Microseconds;
}

static int LvtsInitReset(void *Context) {
  LVTS_INIT_TEST *Test = Context;
  Test->ResetCalls++;
  if (Test->FailResetOnce) {
    Test->FailResetOnce = 0;
    return 0;
  }
  memset(Test->Register, 0, sizeof(Test->Register));
  return 1;
}

static void InitLvtsTest(LVTS_INIT_TEST *Test, MTK_LVTS_CALIBRATION *Calibration,
                         unsigned int *OwnedResetPending) {
  memset(Test, 0, sizeof(*Test));
  memset(Calibration, 0, sizeof(*Calibration));
  Calibration->Golden = 60;
  for (unsigned int Sensor = 0; Sensor < MTK_LVTS_SENSOR_COUNT; ++Sensor)
    Calibration->CountR[Sensor] = 35000;
  for (unsigned int Bank = 0; Bank < MTK_LVTS_CONTROLLER_COUNT; ++Bank)
    Calibration->CountRc[Bank] = 2750;
  Test->FailSampleBank = UINT_MAX;
  Test->FailReleaseBank = UINT_MAX;
  *OwnedResetPending = 0;
}

static unsigned int TestLvtsOffset(const LVTS_INIT_TEST *Test, unsigned int Bank,
                                   unsigned int Register) {
  return Test->Register[(Bank * TEST_LVTS_STRIDE + Register) / sizeof(unsigned int)];
}

static void CheckLvtsProtected(const LVTS_INIT_TEST *Test, unsigned int PendingBank) {
  for (unsigned int Bank = 0; Bank < MTK_LVTS_CONTROLLER_COUNT; ++Bank) {
    unsigned int Offset = TestLvtsOffset(Test, Bank, TEST_LVTS_PROTECTION);
    unsigned int RawOffset = Offset & TEST_LVTS_PROTECTION_OFFSET;
    CHECK(TestLvtsOffset(Test, Bank, TEST_LVTS_REBOOT_TRIP) == 10921U);
    CHECK(RawOffset == (Bank >= PendingBank ? TEST_LVTS_PROTECTION_OFFSET : 0U));
  }
}

static int LvtsInitialize(LVTS_INIT_TEST *Test, MTK_LVTS_CALIBRATION *Calibration,
                          unsigned int *OwnedResetPending) {
  MTK_LVTS_INIT_IO Io = {0};
  Io.Context = Test;
  Io.Read32 = TestLvtsRead;
  Io.Write32 = LvtsInitWrite;
  Io.DelayUs = LvtsInitDelay;
  Io.Reset = LvtsInitReset;
  Io.OwnedResetPending = OwnedResetPending;
  return MtkThermalLvtsInitialize(&Io, Calibration);
}

static void CheckLvtsRetry(unsigned int InvalidSample, unsigned int FailReleaseBank) {
  LVTS_INIT_TEST Test;
  MTK_LVTS_CALIBRATION Calibration;
  unsigned int OwnedResetPending;

  InitLvtsTest(&Test, &Calibration, &OwnedResetPending);
  Test.FailSampleBank = 1;
  Test.FailSampleValue = InvalidSample;
  Test.FailReleaseBank = FailReleaseBank;
  CHECK(!LvtsInitialize(&Test, &Calibration, &OwnedResetPending));
  CHECK(Test.ResetCalls == 1 && OwnedResetPending == 1);
  /* Bank 0 has a real sample and its hardware trip is armed. Bank 1 did not
   * produce one, so its stock offset keeps invalid data from the reboot trip. */
  CheckLvtsProtected(&Test, 1U);
  CHECK((TestLvtsOffset(&Test, 0, TEST_LVTS_MONITOR0) & 0x0fU) == 0x0fU);
  CHECK((TestLvtsOffset(&Test, 1, TEST_LVTS_MONITOR0) & 0x0fU) == 0x0fU);
  CHECK((TestLvtsOffset(&Test, 2, TEST_LVTS_MONITOR0) & 0x0fU) == 0U);
  CHECK((TestLvtsOffset(&Test, 3, TEST_LVTS_MONITOR0) & 0x0fU) == 0U);

  /* Only the original owner may reset its recorded partial startup. */
  Test.FailSampleBank = UINT_MAX;
  Test.FailReleaseBank = UINT_MAX;
  CHECK(LvtsInitialize(&Test, &Calibration, &OwnedResetPending));
  CHECK(Test.ResetCalls == 2 && OwnedResetPending == 0);
  CheckLvtsProtected(&Test, MTK_LVTS_CONTROLLER_COUNT);
  for (unsigned int Bank = 0; Bank < MTK_LVTS_CONTROLLER_COUNT; ++Bank)
    CHECK((TestLvtsOffset(&Test, Bank, TEST_LVTS_MONITOR0) & 0x0fU) ==
          (Bank < 3U ? 0x0fU : 1U));
}

static void CheckLvtsInitialization(void) {
  LVTS_INIT_TEST Test;
  MTK_LVTS_CALIBRATION Calibration;
  unsigned int OwnedResetPending;

  InitLvtsTest(&Test, &Calibration, &OwnedResetPending);
  Test.FailResetOnce = 1;
  CHECK(!LvtsInitialize(&Test, &Calibration, &OwnedResetPending));
  CHECK(Test.ResetCalls == 1 && OwnedResetPending == 1);
  CHECK(LvtsInitialize(&Test, &Calibration, &OwnedResetPending));
  CHECK(Test.ResetCalls == 2 && OwnedResetPending == 0);
  CheckLvtsProtected(&Test, MTK_LVTS_CONTROLLER_COUNT);

  /* A live state without a reset record belongs to firmware and must stay
   * untouched. */
  InitLvtsTest(&Test, &Calibration, &OwnedResetPending);
  Test.Register[TEST_LVTS_MONITOR0 / sizeof(unsigned int)] = 0x020fU;
  CHECK(LvtsInitialize(&Test, &Calibration, &OwnedResetPending));
  CHECK(Test.ResetCalls == 0 && OwnedResetPending == 0);
  CHECK(Test.Register[TEST_LVTS_MONITOR0 / sizeof(unsigned int)] == 0x020fU);

  CheckLvtsRetry(0U, UINT_MAX);                     /* Missing sample. */
  CheckLvtsRetry(TEST_LVTS_SAMPLE_VALID, UINT_MAX); /* Valid flag, zero raw code. */
  CheckLvtsRetry(TEST_LVTS_SAMPLE_VALID + 1U, 1U);  /* Offset release readback fails. */
}


int main(int argc, char **argv) {
  FILE *F; unsigned char *B; long Size; unsigned P, Strings, Limit;
  const unsigned char *Tables[2]={0}; unsigned Ntc=0;
  const unsigned Count=166;
  MTK_THERMAL_SAMPLE S; unsigned D=0; int Prev=INT_MAX;
  CHECK(argc==2); F=fopen(argv[1],"rb"); CHECK(F!=0);
  CHECK(fseek(F,0,SEEK_END)==0); Size=ftell(F); CHECK(Size>=40);
  rewind(F); B=malloc((size_t)Size); CHECK(B!=0);
  CHECK(fread(B,1,(size_t)Size,F)==(size_t)Size); fclose(F);
  CHECK(Be32(B)==0xd00dfeed); P=Be32(B+8); Strings=Be32(B+12);
  Limit=P+Be32(B+36); CHECK(Limit<=(unsigned long)Size);
  CHECK(Strings+Be32(B+32)<=(unsigned long)Size);
  while(P+4<=Limit) {
    unsigned Token=Be32(B+P); P+=4;
    if(Token==1) {
      unsigned End=P; while(End<Limit && B[End]) ++End;
      CHECK(End<Limit);
      Ntc=!strcmp((char*)B+P,"thermal-ntc1") ? 1 : !strcmp((char*)B+P,"thermal-ntc2") ? 2 : 0;
      P=(End+4)&~3U;
    } else if(Token==2) { Ntc=0;
    } else if(Token==3) {
      unsigned Len, Name; CHECK(P+8<=Limit);
      Len=Be32(B+P); Name=Be32(B+P+4); P+=8;
      CHECK(Len<=Limit-P); CHECK(Name<Be32(B+32));
      CHECK(memchr(B+Strings+Name,0,Be32(B+32)-Name)!=0);
      if(Ntc && !strcmp((char*)B+Strings+Name,"temperature-lookup-table")) {
        CHECK(Len==Count*8 && Tables[Ntc-1]==0);
        Tables[Ntc-1]=B+P;
      }
      P=(P+Len+3)&~3U;
    } else if(Token==9) break;
    else CHECK(Token==4);
  }
  CHECK(Tables[0]!=0 && Tables[1]!=0);
  CHECK(memcmp(Tables[0],Tables[1],Count*8)==0);
  const unsigned char *Table=Tables[0];
  for(unsigned I=0; I<Count; ++I) {
    CHECK(Signed32(Table+8*I)==-40000+(int)I*1000);
    CHECK(MtkThermalApNtcConvert(Signed32(Table+8*I+4),&S));
    CHECK(S.MilliCelsius==Signed32(Table+8*I)); CHECK(S.Clamped==0);
  }
  /* Independent quotient/remainder expansion from stock ARM64 0x2bc..2d0,
   * rather than copying production's multiply-before-divide expression. */
  for(int Adc=-100; Adc<=2000; ++Adc) {
    unsigned I=0; int Expected;
    while(I<Count && Signed32(Table+8*I+4)>Adc) ++I;
    if(I==0) Expected=Signed32(Table);
    else if(I==Count) Expected=Signed32(Table+8*(Count-1));
    else {
      int T0=Signed32(Table+8*(I-1)), T1=Signed32(Table+8*I);
      int A0=Signed32(Table+8*(I-1)+4), A1=Signed32(Table+8*I+4);
      int Q=(T1-T0)/(A1-A0), R=(T1-T0)%(A1-A0);
      Expected=T0+Q*(Adc-A0)+R*(Adc-A0)/(A1-A0);
    }
    CHECK(MtkThermalApNtcConvert(Adc,&S)); CHECK(S.MilliCelsius==Expected);
    CHECK(S.MilliCelsius<=Prev); Prev=S.MilliCelsius;
    CHECK(S.Clamped==(Adc<44 ? -1 : Adc>1760 ? 1 : 0));
  }
  CHECK(MtkThermalApNtcConvert(INT_MIN,&S)); CHECK(S.MilliCelsius==125000 && S.Clamped==-1);
  CHECK(MtkThermalApNtcConvert(INT_MAX,&S)); CHECK(S.MilliCelsius==-40000 && S.Clamped==1);
  CHECK(!MtkThermalApNtcConvert(100,0));
  for(int T=-40000; T<=125000; ++T) {
    CHECK(MtkThermalToAcpi(T,&D));
    CHECK((long)D*100-(T+273150)>=-49 && (long)D*100-(T+273150)<=50);
  }
  CHECK(MtkThermalToAcpi(-40000,&D) && D==2332);
  CHECK(MtkThermalToAcpi(0,&D) && D==2732);
  CHECK(MtkThermalToAcpi(25000,&D) && D==2982);
  D=123; CHECK(!MtkThermalToAcpi(INT_MIN,&D) && D==123);
  CHECK(!MtkThermalToAcpi(INT_MAX,&D) && D==123);
  CHECK(!MtkThermalToAcpi(0,0));
  unsigned short Trim[6] = {0};
  int Pmic = 123;
  CHECK(!MtkThermalPmicConvert(NULL, 0, 703, &Pmic) && Pmic == 123);
  CHECK(!MtkThermalPmicConvert(Trim, 4, 703, &Pmic) && Pmic == 123);
  CHECK(!MtkThermalPmicConvert(Trim, 0, UINT_MAX, &Pmic) && Pmic == 123);
  CHECK(!MtkThermalPmicConvert(Trim, 0, 703, NULL));
  for (unsigned Site = 0; Site < 4; ++Site) {
    CHECK(MtkThermalPmicConvert(Trim, Site, 703, &Pmic) && Pmic == 25000);
    int Previous = INT_MAX;
    for (unsigned Mv = 0; Mv <= 1800; ++Mv) {
      CHECK(MtkThermalPmicConvert(Trim, Site, Mv, &Pmic));
      CHECK(Pmic < Previous);
      Previous = Pmic;
    }
    CHECK(!MtkThermalToAcpi(Pmic, &D));
  }
  unsigned short Cal[6] = {0x100 | 58, 1600, 0x100 | 12, (1700 << 5) | 16, 1500, 1400};
  const unsigned RefMv[4] = {703, 659, 615, 747};
  for (unsigned Site = 0; Site < 4; ++Site) {
    CHECK(MtkThermalPmicConvert(Cal, Site, RefMv[Site], &Pmic) && Pmic == 29000);
    CHECK(MtkThermalPmicConvert(Cal, Site, RefMv[Site] + 1, &Pmic));
    CHECK(Pmic == (Site ? 29000 + (int)RefMv[Site] * 1000000 / 1743 -
                              (int)(RefMv[Site] + 1) * 1000000 / 1743 :
                              29000 + 703000000 / 1561 - 704000000 / 1561));
  }
  unsigned Words[MTK_LVTS_EFUSE_WORDS] = {0};
  MTK_LVTS_CALIBRATION Calibration;
  Words[0] = 0x12abcd;
  Words[7] = 0xabcd0000;
  Words[11] = 0xab000000;
  CHECK(MtkThermalLvtsCalibration(Words, &Calibration));
  CHECK(Calibration.Golden == 60);
  for (unsigned Index = 0; Index < MTK_LVTS_SENSOR_COUNT; ++Index)
    CHECK(Calibration.CountR[Index] == 0x88b8);
  Words[11] |= 0x100;
  CHECK(MtkThermalLvtsCalibration(Words, &Calibration) && Calibration.Golden == 0);
  CHECK(Calibration.CountR[0] == 0);
  Words[11] = 0;
  for (unsigned Index = 0; Index < MTK_LVTS_SENSOR_COUNT; ++Index)
    Words[1 + Index / 2] |= (0x100 + Index) << (16 * (Index % 2));
  CHECK(MtkThermalLvtsCalibration(Words, &Calibration) && Calibration.Golden == 0);
  Words[0] |= 64U << 24;
  CHECK(MtkThermalLvtsCalibration(Words, &Calibration) && Calibration.Golden == 64);
  for (unsigned Index = 0; Index < MTK_LVTS_SENSOR_COUNT; ++Index)
    CHECK(Calibration.CountR[Index] == 0x100 + Index);
  for (unsigned Index = 0; Index < MTK_LVTS_EFUSE_WORDS; ++Index) {
    unsigned Saved = Words[Index];
    Words[Index] = UINT_MAX;
    CHECK(!MtkThermalLvtsCalibration(Words, &Calibration));
    CHECK(Calibration.Golden == 64 && Calibration.CountR[12] == 0x10c);
    Words[Index] = Saved;
  }
  CHECK(!MtkThermalLvtsCalibration(NULL, &Calibration));
  CHECK(!MtkThermalLvtsCalibration(Words, NULL));
  CHECK(Calibration.CountRc[0] == 0);
  Words[8] = 2750;
  Words[11] = 0xab000ac2;
  CHECK(MtkThermalLvtsCalibration(Words, &Calibration));
  CHECK(Calibration.CountRc[0] == 2750 && Calibration.CountRc[3] == 2754);
  Calibration.CountR[0] = 35000;
  CHECK(MtkThermalLvtsCalibrationMatches(&Calibration, 0, 5874)); // Factory RCK.
  CHECK(MtkThermalLvtsCalibrationMatches(&Calibration, 0, 5981)); // Accepted measured RCK.
  CHECK(!MtkThermalLvtsCalibrationMatches(&Calibration, 0, 5980)); // Between representable values.
  CHECK(!MtkThermalLvtsCalibrationMatches(&Calibration, 0, 6408)); // Outside accepted ratio.
  CHECK(!MtkThermalLvtsCalibrationMatches(&Calibration, 4, 5874)); // Missing RC for this bank.
  CheckLvtsInitialization();
  free(B); printf("MtkThermalCoreTest: %u checks PASS\n",Checks); return 0;
}
