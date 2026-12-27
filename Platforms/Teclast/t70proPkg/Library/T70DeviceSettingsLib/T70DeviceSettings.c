// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Library/T70DeviceSettingsLib.h>
#include <Library/HiiLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#ifdef T70_GPU_MEMORY_MENU
#include "../DeviceBootManagerLib/GpuMemoryPolicy.h"

STATIC EFI_STATUS
SavePolicy (IN EFI_FILE_PROTOCOL *Esp, IN UINT32 Old, IN UINT32 Limit)
{
  EFI_FILE_PROTOCOL *File;
  T70_GPU_POLICY Policy = { T70_GPU_CONFIG, 1, Limit, ~Limit };
  UINT32 Verify;
  UINTN Length = sizeof (Policy);
  EFI_STATUS Status, Close;

  if (!T70GpuPolicyValid (&Policy) || !T70GpuRecordAvailable ()) return EFI_UNSUPPORTED;
  Status = T70GpuRead (Esp, &Verify);
  if (EFI_ERROR (Status)) return Status;
  if (Verify != Old) return EFI_MEDIA_CHANGED;
  if (Old == Limit) return EFI_SUCCESS;

  Status = Esp->Open (Esp, &File, T70_GPU_CONFIG_FILE,
                      EFI_FILE_MODE_CREATE | EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
  if (EFI_ERROR (Status)) return Status;
  Status = File->Write (File, &Length, &Policy);
  if (!EFI_ERROR (Status) && Length != sizeof (Policy)) Status = EFI_DEVICE_ERROR;
  if (!EFI_ERROR (Status)) Status = File->Flush (File);
  Close = File->Close (File);
  if (EFI_ERROR (Status)) return Status;
  if (Close != EFI_SUCCESS) return EFI_DEVICE_ERROR;
  Status = T70GpuRead (Esp, &Verify);
  if (EFI_ERROR (Status)) return Status;
  if (Verify != Limit) return EFI_DEVICE_ERROR;
  T70GpuPublish (Limit);
  return EFI_SUCCESS;
}

#endif

#if !defined (T70_DISABLE_MODEM) || defined (T70_GPU_MEMORY_MENU)
typedef struct {
  UINT32         Value;
  CHAR16         *Text;
  EFI_STRING_ID  Token;
} DEVICE_CHOICE;

typedef struct {
  EFI_QUESTION_ID  Id;
  CHAR16           *Prompt;
  CHAR16           *Help;
  EFI_STRING_ID    PromptId;
  EFI_STRING_ID    HelpId;
  EFI_STRING_ID    UnavailableId;
  UINT32           Current;
  BOOLEAN          Available;
} DEVICE_SETTING;

// The browser rebuilds Device Manager on each visit. Keep the string IDs
// with the UiApp instance and never add new strings just to refresh a value.
STATIC EFI_STRING_ID
Token (EFI_HII_HANDLE Hii, EFI_STRING_ID *Id, CHAR16 *Text)
{
  if (*Id == 0) *Id = HiiSetString (Hii, 0, Text, NULL);
  return *Id;
}

STATIC VOID
AddSetting (EFI_HII_HANDLE Hii, VOID *OpCodes, DEVICE_SETTING *Setting,
            DEVICE_CHOICE *Choices, UINTN Count, EFI_STATUS Status)
{
  VOID *Options;
  Setting->Available = FALSE;
  if (!Token (Hii, &Setting->PromptId, Setting->Prompt) ||
      !Token (Hii, &Setting->HelpId, Setting->Help)) return;

  if (EFI_ERROR (Status)) {
    if (Token (Hii, &Setting->UnavailableId, L"Unavailable"))
      HiiCreateTextOpCode (OpCodes, Setting->PromptId, Setting->HelpId, Setting->UnavailableId);
    return;
  }

  Options = HiiAllocateOpCodeHandle ();
  if (Options == NULL) return;
  for (UINTN I = 0; I < Count; I++) {
    if (!Token (Hii, &Choices[I].Token, Choices[I].Text) ||
        !HiiCreateOneOfOptionOpCode (Options, Choices[I].Token,
             Choices[I].Value == Setting->Current ? EFI_IFR_OPTION_DEFAULT : 0,
             EFI_IFR_TYPE_NUM_SIZE_32, Choices[I].Value)) goto Done;
  }

  Setting->Available = HiiCreateOneOfOpCode (OpCodes, Setting->Id, 0, 0,
                         Setting->PromptId, Setting->HelpId, EFI_IFR_FLAG_CALLBACK,
                         EFI_IFR_NUMERIC_SIZE_4, Options, NULL) != NULL;
Done:
  HiiFreeOpCodeHandle (Options);
}
#endif

#ifndef T70_DISABLE_MODEM
STATIC EFI_GUID mRadioGuid = {0xe70b6f9a,0x6f2c,0x4d1e,{0x9b,0x63,0x58,0x30,0x70,0x72,0x6f,0x31}};
#define RADIO_VARIABLE L"T70ModemRadioOn"
#define RADIO_ATTRIBUTES (EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS)
STATIC DEVICE_SETTING mRadio = {
  T70_LTE_RADIO_ID, L"LTE Radio",
  L"Set the LTE radio preference for this boot."
};
STATIC DEVICE_CHOICE mRadioChoices[] = {{1, L"Enabled"}, {0, L"Disabled"}};

STATIC EFI_STATUS
ReadRadio (VOID)
{
  UINT8 On;
  UINTN Size = sizeof (On);
  EFI_STATUS Status = gRT->GetVariable (RADIO_VARIABLE, &mRadioGuid, NULL, &Size, &On);
  mRadio.Current = 1;
  if (Status == EFI_NOT_FOUND) return EFI_SUCCESS;
  if (EFI_ERROR (Status)) return Status;
  if (Size == sizeof (On) && On == 0) mRadio.Current = 0;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
SaveRadio (UINT32 Value)
{
  UINT8 On = (UINT8)Value;
  if (Value > 1) return EFI_INVALID_PARAMETER;
  return gRT->SetVariable (RADIO_VARIABLE, &mRadioGuid, RADIO_ATTRIBUTES, sizeof (On), &On);
}
#endif

#ifdef T70_GPU_MEMORY_MENU
STATIC EFI_FILE_PROTOCOL *mEsp;
STATIC DEVICE_SETTING mGpu = {
  T70_GPU_MEMORY_ID, L"GPU Memory",
  L"Set the Windows GPU memory limit. RAM is shared on demand. "
  L"Changes are saved to the Windows SD card."
};
STATIC DEVICE_CHOICE mGpuChoices[] = {
  {0, L"Driver Default"}, {1, L"Automatic"}, {1024, L"1024 MiB"},
  {1536, L"1536 MiB"}, {2048, L"2048 MiB"}
};

// Keep the original volume until the user leaves the form. Never follow a
// replacement card when committing an edit.
STATIC VOID
CloseGpuVolume (VOID)
{
  if (mEsp != NULL) {
    mEsp->Close (mEsp);
    mEsp = NULL;
  }
  mGpu.Available = FALSE;
}
#endif

VOID
T70AppendDeviceSettings (EFI_HII_HANDLE Hii, VOID *OpCodes)
{
#ifndef T70_DISABLE_MODEM
  AddSetting (Hii, OpCodes, &mRadio, mRadioChoices, ARRAY_SIZE (mRadioChoices), ReadRadio ());
#endif
#ifdef T70_GPU_MEMORY_MENU
  EFI_STATUS Status;
  CloseGpuVolume ();
  Status = T70GpuRecordAvailable () ? T70GpuLoadPolicy (&mGpu.Current, &mEsp) : EFI_UNSUPPORTED;
  AddSetting (Hii, OpCodes, &mGpu, mGpuChoices, ARRAY_SIZE (mGpuChoices), Status);
  if (!mGpu.Available) CloseGpuVolume ();
#endif
}

EFI_STATUS
T70DeviceSettingCallback (EFI_BROWSER_ACTION Action, EFI_QUESTION_ID QuestionId,
                          UINT8 Type, EFI_IFR_TYPE_VALUE *Value)
{
#if !defined (T70_DISABLE_MODEM) || defined (T70_GPU_MEMORY_MENU)
  DEVICE_SETTING *Setting = NULL;
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  EFI_INPUT_KEY Key;

#ifndef T70_DISABLE_MODEM
  if (QuestionId == mRadio.Id) Setting = &mRadio;
#endif
#ifdef T70_GPU_MEMORY_MENU
  if (QuestionId == mGpu.Id) {
    if (Action == EFI_BROWSER_ACTION_FORM_CLOSE) {
      CloseGpuVolume ();
      return EFI_SUCCESS;
    }
    Setting = &mGpu;
  }
#endif
  if (Setting == NULL || !Setting->Available) return EFI_UNSUPPORTED;
  if (Action != EFI_BROWSER_ACTION_RETRIEVE && Action != EFI_BROWSER_ACTION_CHANGING)
    return EFI_UNSUPPORTED;
  if (Value == NULL || Type != EFI_IFR_TYPE_NUM_SIZE_32) return EFI_INVALID_PARAMETER;
  if (Action == EFI_BROWSER_ACTION_RETRIEVE) {
    Value->u32 = Setting->Current;
    return EFI_SUCCESS;
  }

  // Like the language selector these questions have no browser varstore.
  // CHANGING is the confirmed choice, and can still reject a failed save.
  if (Value->u32 == Setting->Current) return EFI_SUCCESS;
#ifndef T70_DISABLE_MODEM
  if (Setting == &mRadio) Status = SaveRadio (Value->u32);
#endif
#ifdef T70_GPU_MEMORY_MENU
  if (Setting == &mGpu && mEsp != NULL)
    Status = SavePolicy (mEsp, Setting->Current, Value->u32);
#endif
  if (EFI_ERROR (Status)) {
    Value->u32 = Setting->Current;
    CreatePopUp (EFI_LIGHTGRAY | EFI_BACKGROUND_BLUE, &Key, Setting->Prompt,
                 L"Could not save this setting.", L"Press any key to return.", NULL);
    // The browser treats UNSUPPORTED as accepting the proposed value.
    return Status == EFI_UNSUPPORTED ? EFI_DEVICE_ERROR : Status;
  }
  Setting->Current = Value->u32;
  return EFI_SUCCESS;
#else
  return EFI_UNSUPPORTED;
#endif
}

EFI_STATUS EFIAPI
T70DeviceSettingsUnload (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
#ifdef T70_GPU_MEMORY_MENU
  CloseGpuVolume ();
#endif
  return EFI_SUCCESS;
}
