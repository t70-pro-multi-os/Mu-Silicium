// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "MediaTekTest.h"
#include "../Drivers/T70SecureRngDxe/T70SecureRngDxe.c"

EFI_GUID gEfiRngProtocolGuid = EFI_RNG_PROTOCOL_GUID;
EFI_GUID gEfiRngAlgorithmRaw = EFI_RNG_ALGORITHM_RAW;

typedef enum {
  SecureData,
  UnknownCall,
  EchoedRequest,
  DeniedRequest,
  EmptySample
} TestResponse;

static TestResponse Response;
static unsigned Calls, FailAt;
static EFI_RNG_PROTOCOL *Installed;

BOOLEAN EFIAPI CompareGuid(CONST EFI_GUID *Left, CONST EFI_GUID *Right) {
  return memcmp(Left, Right, sizeof (*Left)) == 0;
}

GUID *EFIAPI CopyGuid(GUID *Destination, CONST GUID *Source) {
  return CopyMem(Destination, Source, sizeof (*Destination));
}

static VOID DataForCall(UINT32 Words[4], unsigned Call) {
  for (unsigned Index=0; Index<4; ++Index) {
    Words[Index]=0xD2C1B000U | (Call<<4) | Index;
  }
}

VOID ArmCallSmc(ARM_SMC_ARGS *Args) {
  ARM_SMC_ARGS Expected = {.Arg0=0x8200026AU, .Arg1=0x74726E67U};
  UINT32 Words[4];

  CHECK(memcmp(Args, &Expected, sizeof(*Args))==0);
  ++Calls;
  if (Response==EchoedRequest) return;
  if (Response==UnknownCall) {
    Args->Arg0=MAX_UINT32;  // SMC32 zero-extended result.
    return;
  }
  if (Response==DeniedRequest) {
    Args->Arg0=(UINTN)-3;  // Sign-extended error, unchanged argument registers.
    return;
  }
  if (Response==EmptySample || Calls==FailAt) {
    ZeroMem(Args, sizeof(*Args));
    return;
  }
  DataForCall(Words, Calls);
  Args->Arg0=Words[0];
  Args->Arg1=Words[1];
  Args->Arg2=Words[2];
  Args->Arg3=Words[3];
}

static EFI_STATUS EFIAPI InstallRng(EFI_HANDLE *Handle, EFI_GUID *Guid,
                                    EFI_INTERFACE_TYPE Type, VOID *Interface) {
  CHECK(*Handle==(EFI_HANDLE)&Services && CompareGuid(Guid,&gEfiRngProtocolGuid));
  CHECK(Type==EFI_NATIVE_INTERFACE && !Installed);
  Installed=Interface;
  ++Installs;
  return EFI_SUCCESS;
}

int main(void) {
  EFI_HANDLE Image=(EFI_HANDLE)&Services;
  EFI_RNG_ALGORITHM List, Other={0};
  UINT32 Words[4], Expected[4];
  UINT8 Buffer[36], Bytes[48];
  UINTN Size;
  Services.InstallProtocolInterface=InstallRng;

  Response=UnknownCall;
  SetMem32(Words,sizeof(Words),0xABCD0001U);
  CopyMem(Expected,Words,sizeof(Words));
  CHECK(MtkSecureRandom128(Words)==EFI_UNSUPPORTED && !memcmp(Words,Expected,sizeof(Words)));
  CHECK(T70SecureRngDxeEntry(Image,NULL)==EFI_UNSUPPORTED && Installs==0);
  Response=EchoedRequest;
  CHECK(T70SecureRngDxeEntry(Image,NULL)==EFI_UNSUPPORTED && Installs==0);
  Response=DeniedRequest;
  CHECK(T70SecureRngDxeEntry(Image,NULL)==EFI_DEVICE_ERROR && Installs==0);
  Response=EmptySample;
  CHECK(T70SecureRngDxeEntry(Image,NULL)==EFI_NOT_READY && Installs==0);

  Response=SecureData;
  CHECK(MtkSecureRandom128(Words)==EFI_SUCCESS);
  DataForCall(Expected,Calls);
  CHECK(!memcmp(Words,Expected,sizeof(Words)));
  CHECK(T70SecureRngDxeEntry(Image,NULL)==EFI_SUCCESS && Installs==1 && Installed);
  Size=0;
  CHECK(Installed->GetInfo(Installed,&Size,NULL)==EFI_BUFFER_TOO_SMALL && Size==sizeof(List));
  CHECK(Installed->GetInfo(Installed,&Size,NULL)==EFI_INVALID_PARAMETER);
  CHECK(Installed->GetInfo(Installed,&Size,&List)==EFI_SUCCESS && Size==sizeof(List));
  CHECK(CompareGuid(&List,&gEfiRngAlgorithmRaw));

  Calls=0;
  CHECK(Installed->GetRNG(Installed,&Other,32,Buffer)==EFI_UNSUPPORTED && Calls==0);
  CHECK(Installed->GetRNG(Installed,NULL,32,NULL)==EFI_INVALID_PARAMETER && Calls==0);
  CHECK(Installed->GetRNG(Installed,NULL,0,Buffer)==EFI_INVALID_PARAMETER && Calls==0);
  memset(Buffer,0xA5,sizeof(Buffer));
  for (unsigned Call=1; Call<=3; ++Call) {
    DataForCall(Expected,Call);
    CopyMem(Bytes+(Call-1)*sizeof(Expected),Expected,sizeof(Expected));
  }
  CHECK(Installed->GetRNG(Installed,&List,33,Buffer+1)==EFI_SUCCESS && Calls==3);
  CHECK(Buffer[0]==0xA5 && Buffer[34]==0xA5 && !memcmp(Buffer+1,Bytes,33));

  Calls=0;
  FailAt=2;
  memset(Buffer,0xA5,sizeof(Buffer));
  CHECK(Installed->GetRNG(Installed,NULL,32,Buffer)==EFI_NOT_READY && Calls==2);
  for (unsigned Index=0; Index<16; ++Index) CHECK(Buffer[Index]==0);
  for (unsigned Index=16; Index<sizeof(Buffer); ++Index) CHECK(Buffer[Index]==0xA5);

  printf("T70 secure RNG: %u checks passed (stock SMC32 ABI, raw UEFI protocol, rejection and output bounds)\n",Checks);
  return 0;
}
