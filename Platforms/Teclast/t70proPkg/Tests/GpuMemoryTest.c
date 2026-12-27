// SPDX-License-Identifier: BSD-2-Clause-Patent
// Production Device Manager and boot reader with synthetic HII, variables and SD.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define T70_GPU_MEMORY_MENU 1
#include "../Library/T70DeviceSettingsLib/T70DeviceSettings.c"

static unsigned Checks;
#define CHECK(x) do { ++Checks; if (!(x)) {fprintf (stderr, "%s:%d: %s\n",__FILE__,__LINE__,#x); abort ();} } while (0)

EFI_GUID gEfiSimpleFileSystemProtocolGuid = { 1, 0, 0, {0} };
EFI_GUID gEfiPartitionInfoProtocolGuid = { 2, 0, 0, {0} };
EFI_GUID gEfiPartTypeSystemPartGuid = { 3, 0, 0, {0} };
EFI_GUID gEfiDevicePathProtocolGuid = { 4, 0, 0, {0} };
static EFI_BOOT_SERVICES Services;
EFI_BOOT_SERVICES *gBS = &Services;
static EFI_RUNTIME_SERVICES Runtime;
EFI_RUNTIME_SERVICES *gRT = &Runtime;
static EFI_SIMPLE_FILE_SYSTEM_PROTOCOL Fs;
static EFI_PARTITION_INFO_PROTOCOL Info;
static EFI_FILE_PROTOCOL Root, Loader, Config;
static struct {
  VENDOR_DEVICE_PATH Host;
  SD_DEVICE_PATH Sd;
  HARDDRIVE_DEVICE_PATH Hd;
  EFI_DEVICE_PATH_PROTOCOL End;
} Path;
static UINT32 Record[0x60/4];
static UINT8 Data[32];
static UINTN Bytes, Volumes, OpenFiles;
static unsigned Written, Flushed, Cached;
static BOOLEAN Windows, Short, ReadOnly, BadFlush, BadRead, BadVerify;
static UINT8 SavedRadio = 1, Op;
static UINTN Tokens, RadioWrites, Errors, Options, GpuRows, RadioRows, Unavailable;
static UINT32 Selected;
static BOOLEAN VariableMissing = TRUE, BlockVariable;
static EFI_STATUS EFIAPI ReadVariable(CHAR16 *Name, EFI_GUID *Guid, UINT32 *Attrs,
                                      UINTN *Size, VOID *Data) {
  CHECK(!memcmp(Name, L"T70ModemRadioOn", sizeof(L"T70ModemRadioOn")));
  CHECK(Guid == &mRadioGuid && *Size == 1 && !Attrs);
  if (VariableMissing) return EFI_NOT_FOUND;
  *(UINT8 *)Data = SavedRadio;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI WriteVariable(CHAR16 *Name, EFI_GUID *Guid, UINT32 Attr,
                                       UINTN Size, VOID *Data) {
  CHECK(!memcmp(Name, L"T70ModemRadioOn", sizeof(L"T70ModemRadioOn")));
  CHECK(Guid == &mRadioGuid && Size == 1 && Attr == RADIO_ATTRIBUTES);
  if (BlockVariable) return EFI_WRITE_PROTECTED;
  SavedRadio = *(UINT8 *)Data;
  RadioWrites++;
  VariableMissing = FALSE;
  return EFI_SUCCESS;
}
EFI_STRING_ID EFIAPI HiiSetString(EFI_HII_HANDLE Hii, EFI_STRING_ID Id, CONST EFI_STRING Text, CONST CHAR8 *Lang) {
  CHECK(Hii == &Fs && Id == 0 && Text && *Text && !Lang);
  return ++Tokens;
}
VOID *EFIAPI HiiAllocateOpCodeHandle(VOID) {
  Options = 0;
  Selected = MAX_UINT32;
  return &Op;
}
VOID EFIAPI HiiFreeOpCodeHandle(VOID *Handle) { CHECK(Handle == &Op); }
UINT8 *EFIAPI HiiCreateOneOfOptionOpCode(VOID *Handle, UINT16 Id, UINT8 Flags, UINT8 Type, UINT64 Value) {
  CHECK(Handle == &Op && Id && Type == EFI_IFR_TYPE_NUM_SIZE_32);
  if (Flags == EFI_IFR_OPTION_DEFAULT) {
    CHECK(Selected == MAX_UINT32);
    Selected = Value;
  }
  Options++;
  return &Op;
}
UINT8 *EFIAPI HiiCreateOneOfOpCode(VOID *Handle, EFI_QUESTION_ID Id, EFI_VARSTORE_ID Store, UINT16 Offset,
    EFI_STRING_ID Prompt, EFI_STRING_ID Help, UINT8 Flags, UINT8 Width, VOID *List, VOID *Defaults) {
  CHECK(Handle == &Root && !Store && !Offset && Prompt && Help && List == &Op && !Defaults);
  CHECK(Flags == EFI_IFR_FLAG_CALLBACK && Width == EFI_IFR_NUMERIC_SIZE_4);
  if (Id == T70_LTE_RADIO_ID) {
    CHECK(Options == 2 && Selected == mRadio.Current);
    RadioRows++;
  } else {
    CHECK(Id == T70_GPU_MEMORY_ID && Options == 5 && Selected == mGpu.Current);
    GpuRows++;
  }
  return &Op;
}
UINT8 *EFIAPI HiiCreateTextOpCode(VOID *Handle, EFI_STRING_ID Prompt, EFI_STRING_ID Help, EFI_STRING_ID Text) {
  CHECK(Handle == &Root && Prompt && Help && Text);
  Unavailable++;
  return &Op;
}
VOID EFIAPI CreatePopUp(UINTN Attr, EFI_INPUT_KEY *Key, ...) {
  CHECK(Key != NULL && Attr);
  Errors++;
}

BOOLEAN EFIAPI CompareGuid (CONST GUID *A, CONST GUID *B) { return memcmp (A, B, sizeof (*A)) == 0; }
UINT16 EFIAPI ReadUnaligned16 (CONST VOID *P) { UINT16 N; memcpy (&N, P, 2); return N; }
VOID EFIAPI FreePool (VOID *P) { free (P); }
UINT32 EFIAPI MmioRead32 (UINTN A) {
  CHECK (A == T70_GPHR || A == T70_GPHR+4);
  return Record[(A-T70_GPHR)/4];
}
UINT32 EFIAPI MmioWrite32 (UINTN A, UINT32 V) {
  CHECK (A >= T70_GPHR+0x50 && A < T70_GPHR+0x60 && A%4 == 0);
  if (A == T70_GPHR+0x50 && V) CHECK (Record[21] == 1 && Record[22] == ~Record[23]);
  return Record[(A-T70_GPHR)/4] = V;
}
VOID *EFIAPI WriteBackDataCacheRange (VOID *P, UINTN N) {
  CHECK ((UINTN)P == T70_GPHR+0x50 && N == 16);
  Cached++;
  return P;
}
static EFI_STATUS EFIAPI Locate (EFI_LOCATE_SEARCH_TYPE Search, EFI_GUID *Guid, VOID *Key,
                                  UINTN *Num, EFI_HANDLE **Handles) {
  CHECK (Search == ByProtocol && Guid == &gEfiSimpleFileSystemProtocolGuid && !Key);
  if (!Volumes) return EFI_NOT_FOUND;
  *Handles = calloc (Volumes, sizeof (**Handles));
  *Num = Volumes;
  for (UINTN I = 0; I < *Num; I++) (*Handles)[I] = &Fs;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Protocol (EFI_HANDLE Handle, EFI_GUID *Guid, VOID **Interface) {
  CHECK (Handle == &Fs);
  if (Guid == &gEfiPartitionInfoProtocolGuid) *Interface = &Info;
  else if (Guid == &gEfiDevicePathProtocolGuid) *Interface = &Path;
  else if (Guid == &gEfiSimpleFileSystemProtocolGuid) *Interface = &Fs;
  else return EFI_UNSUPPORTED;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Volume (EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Self, EFI_FILE_PROTOCOL **Out) {
  CHECK (Self == &Fs && Path.Sd.Header.SubType == MSG_SD_DP && Info.System);
  *Out = &Root;
  OpenFiles++;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Close (EFI_FILE_PROTOCOL *Self) {
  CHECK ((Self == &Root || Self == &Loader || Self == &Config) && OpenFiles);
  OpenFiles--;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Open (EFI_FILE_PROTOCOL *Self, EFI_FILE_PROTOCOL **Out, CHAR16 *Name,
                                UINT64 Mode, UINT64 Attributes) {
  CHECK (Self == &Root && !Attributes);
  if (memcmp (Name, T70_GPU_CONFIG_FILE, sizeof (T70_GPU_CONFIG_FILE)) == 0) {
    CHECK (Windows);
    if (Mode == EFI_FILE_MODE_READ) {
      if (!Bytes) return EFI_NOT_FOUND;
    } else {
      CHECK (Mode == (EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE));
      if (ReadOnly) return EFI_WRITE_PROTECTED;
    }
    *Out = &Config;
  } else {
    CHECK (memcmp (Name, T70_WINDOWS_LOADER, sizeof (T70_WINDOWS_LOADER)) == 0 && Mode == EFI_FILE_MODE_READ);
    if (!Windows) return EFI_NOT_FOUND;
    *Out = &Loader;
  }
  OpenFiles++;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Read (EFI_FILE_PROTOCOL *Self, UINTN *Size, VOID *Buffer) {
  CHECK (Self == &Config);
  if (BadRead) return EFI_DEVICE_ERROR;
  if (*Size > Bytes) *Size = Bytes;
  memcpy (Buffer, Data, *Size);
  if (BadVerify && Written) ((UINT8 *)Buffer)[9] ^= 1;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Write (EFI_FILE_PROTOCOL *Self, UINTN *Size, VOID *Buffer) {
  CHECK (Self == &Config && *Size == 16 && T70GpuPolicyValid (Buffer));
  if (Short) (*Size)--;
  memcpy (Data, Buffer, *Size);
  Bytes = *Size;
  Written++;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Flush (EFI_FILE_PROTOCOL *Self) {
  CHECK (Self == &Config);
  Flushed++;
  return BadFlush ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}
static void Reset (void) {
  CHECK (!OpenFiles);
  Windows = TRUE;
  Short = ReadOnly = BadFlush = BadRead = BadVerify = FALSE;
  Volumes = 1;
  Bytes = Written = Cached = Flushed = Errors = 0;
  Info.Type = PARTITION_TYPE_GPT;
  Info.System = 1;
  Info.Info.Gpt.PartitionTypeGUID = gEfiPartTypeSystemPartGuid;
  Path.Host.Header = (EFI_DEVICE_PATH_PROTOCOL){HARDWARE_DEVICE_PATH,HW_VENDOR_DP,{sizeof (Path.Host),0}};
  Path.Sd.Header = (EFI_DEVICE_PATH_PROTOCOL){MESSAGING_DEVICE_PATH,MSG_SD_DP,{sizeof (Path.Sd),0}};
  Path.Hd.Header = (EFI_DEVICE_PATH_PROTOCOL){MEDIA_DEVICE_PATH,MEDIA_HARDDRIVE_DP,{sizeof (Path.Hd),0}};
  Path.Hd.MBRType = MBR_TYPE_EFI_PARTITION_TABLE_HEADER;
  Path.Hd.SignatureType = SIGNATURE_TYPE_GUID;
  Path.End = (EFI_DEVICE_PATH_PROTOCOL){END_DEVICE_PATH_TYPE,END_ENTIRE_DEVICE_PATH_SUBTYPE,{4,0}};
  memset (Record, 0, sizeof (Record));
  Record[0] = 0x47303754;
  Record[1] = 0x101;
  Record[2] = 1;
  Record[17] = 0xC00A4CB8;
}
static EFI_STATUS Set(UINT16 Id, UINT32 Choice) {
  EFI_IFR_TYPE_VALUE Value = {.u32 = Choice};
  EFI_STATUS Status = T70DeviceSettingCallback(EFI_BROWSER_ACTION_CHANGING, Id,
                                    EFI_IFR_TYPE_NUM_SIZE_32, &Value);
  if (!EFI_ERROR(Status)) CHECK(Value.u32 == Choice);
  return Status;
}
static UINT32 Get(UINT16 Id) {
  EFI_IFR_TYPE_VALUE Value;
  CHECK(T70DeviceSettingCallback(EFI_BROWSER_ACTION_RETRIEVE, Id,
                          EFI_IFR_TYPE_NUM_SIZE_32, &Value) == EFI_SUCCESS);
  return Value.u32;
}
static void CheckMenu(UINT32 Limit, EFI_STATUS Expected) {
  UINTN Before = Errors;
  T70AppendDeviceSettings(&Fs, &Root);
  UINT32 Old = Get(T70_GPU_MEMORY_ID);
  CHECK(Set(T70_GPU_MEMORY_ID, Limit) == Expected);
  CHECK(Get(T70_GPU_MEMORY_ID) == (EFI_ERROR(Expected) ? Old : Limit));
  CHECK(Errors == Before + (EFI_ERROR(Expected) ? 1 : 0));
  CHECK(!T70DeviceSettingCallback(EFI_BROWSER_ACTION_FORM_CLOSE, T70_GPU_MEMORY_ID, 0, NULL));
  CHECK(!OpenFiles);
}
static void TestDeviceSettings(void) {
  T70AppendDeviceSettings(&Fs, &Root);
  CHECK(RadioRows == 1 && GpuRows == 1 && !Unavailable && OpenFiles == 1);
  UINTN LastToken = Tokens;
  CHECK(Get(T70_LTE_RADIO_ID) == 1 && !RadioWrites && !Written);
  CHECK(!Set(T70_LTE_RADIO_ID, 1) && !RadioWrites);
  CHECK(Set(T70_LTE_RADIO_ID, 2) == EFI_INVALID_PARAMETER && !RadioWrites);
  CHECK(!Set(T70_LTE_RADIO_ID, 0) && SavedRadio == 0 && RadioWrites == 1);
  T70AppendDeviceSettings(&Fs, &Root);
  CHECK(Tokens == LastToken && Get(T70_LTE_RADIO_ID) == 0 && !Written);
  BlockVariable = TRUE;
  CHECK(Set(T70_LTE_RADIO_ID, 1) == EFI_WRITE_PROTECTED && Get(T70_LTE_RADIO_ID) == 0);
  BlockVariable = FALSE;
  CHECK(!Set(T70_LTE_RADIO_ID, 1) && RadioWrites == 2);
  CHECK(T70DeviceSettingCallback(EFI_BROWSER_ACTION_CHANGING, T70_GPU_MEMORY_ID,
        EFI_IFR_TYPE_NUM_SIZE_8, NULL) == EFI_INVALID_PARAMETER);
  CHECK(!T70DeviceSettingsUnload(NULL,NULL) && !OpenFiles);
  Volumes = 0;
  T70AppendDeviceSettings(&Fs, &Root);
  CHECK(Unavailable == 1 && RadioRows == 3 && GpuRows == 2);
  CHECK(Set(T70_GPU_MEMORY_ID, 1024) == EFI_UNSUPPORTED && !Written);
  CHECK(!T70DeviceSettingsUnload(NULL,NULL));
  Reset();
}
int main (void) {
  UINT32 Limit;
  EFI_FILE_PROTOCOL *Esp;
  Services.LocateHandleBuffer = Locate;
  Services.HandleProtocol = Protocol;
  Runtime.GetVariable = ReadVariable;
  Runtime.SetVariable = WriteVariable;
  Fs.OpenVolume = Volume;
  Root.Open = Open;
  Root.Close = Loader.Close = Config.Close = Close;
  Config.Read = Read;
  Config.Write = Write;
  Config.Flush = Flush;
  Reset ();
  TestDeviceSettings ();
  CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_SUCCESS && !Limit && !Written && !Record[20]);
  CheckMenu (0, EFI_SUCCESS);
  CHECK (!Written && !Bytes);
  CheckMenu (2048, EFI_SUCCESS);
  CHECK (Written == 1 && Flushed == 1 && Record[20] == 0x4D473754 && Record[22] == 2048);
  Record[20] = Record[22] = 0;
  CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_SUCCESS && Limit == 2048 && Written == 1);
  CHECK (Record[22] == 2048 && Record[17] == 0xC00A4CB8);
  CheckMenu (1536, EFI_SUCCESS);
  CHECK (Record[22] == 1536);
  CheckMenu (1024, EFI_SUCCESS);
  CHECK (Record[22] == 1024);
  CheckMenu (1, EFI_SUCCESS);
  CHECK (Record[22] == 1);
  CheckMenu (0, EFI_SUCCESS);
  CHECK (!Record[20] && !Record[21] && !Record[22] && !Record[23]);
  CheckMenu (1, EFI_SUCCESS);
  CHECK (Record[22] == 1 && Written == 6);
  CHECK (T70GpuLoadPolicy (&Limit, &Esp) == EFI_SUCCESS && Esp == &Root);
  CHECK (SavePolicy (Esp, 1024, 2048) == EFI_MEDIA_CHANGED);
  CHECK (SavePolicy (Esp, 1, 3072) == EFI_UNSUPPORTED);
  CHECK (SavePolicy (Esp, 1, 0xFFFFFFFF) == EFI_UNSUPPORTED);
  Esp->Close (Esp);
  for (UINTN I = 0; I < 16; I++) {
    Data[I] ^= 1;
    CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_COMPROMISED_DATA && !Limit && !Record[20]);
    Data[I] ^= 1;
  }
  Bytes = 17;
  CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_COMPROMISED_DATA);
  Bytes = 15;
  CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_COMPROMISED_DATA);
  BadRead = TRUE;
  CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_DEVICE_ERROR && !Record[20] && Written == 6);
  Reset (); Volumes = 0;
  CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_NOT_FOUND);
  Reset (); Volumes = 2;
  CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_NO_MAPPING && !Written);
  Reset (); Windows = FALSE;
  CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_NOT_FOUND);
  Reset (); Info.System = 0;
  CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_NOT_FOUND);
  Reset (); Path.Sd.Header.SubType = MSG_USB_DP;
  CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_NOT_FOUND);
  Reset (); Path.Sd.Header.SubType = MSG_UFS_DP;
  CHECK (T70GpuLoadPolicy (&Limit, NULL) == EFI_NOT_FOUND);
  Reset (); ReadOnly = TRUE;
  CheckMenu (1, EFI_WRITE_PROTECTED);
  CHECK (!Written && !Record[20]);
  Reset (); Short = TRUE;
  CheckMenu (1, EFI_DEVICE_ERROR);
  CHECK (!Flushed && !Record[20]);
  Reset (); BadFlush = TRUE;
  CheckMenu (1, EFI_DEVICE_ERROR);
  CHECK (Flushed && !Record[20]);
  Reset (); BadVerify = TRUE;
  CheckMenu (1, EFI_COMPROMISED_DATA);
  CHECK (!Record[20]);
  Reset (); Record[0] = 0;
  T70GpuPublish (2048);
  CHECK (!Cached && !Record[20]);
  Reset ();
  printf ("GPU memory menu: %u checks passed\n", Checks);
  return 0;
}
