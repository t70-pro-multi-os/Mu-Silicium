/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <Uefi.h>
#include <PrmModule.h>
#include <Protocol/PrmConfig.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MtkMdPrm.h>

STATIC PRM_CONTEXT_BUFFER mContext;
STATIC PRM_CONFIG_PROTOCOL mConfig;
STATIC EFI_HANDLE mHandle;

PRM_HANDLER_EXPORT (MtkMdPrmHandler)
{
  PRM_CONTEXT_BUFFER *Context = ContextBuffer;
  STATIC CONST EFI_GUID Guid = MTK_MD_PRM_HANDLER_GUID;
  MTK_MD_PRM_REQUEST Request;
  UINTN Address = (UINTN)ParameterBuffer;
  UINTN ContextAddress = (UINTN)Context;
  if (Address == 0 || ContextAddress == 0 ||
      Address > MAX_UINTN - sizeof (Request) || ContextAddress > MAX_UINTN - sizeof (*Context) ||
      (Address < ContextAddress + sizeof (*Context) && ContextAddress < Address + sizeof (Request)) ||
      Context->Signature != PRM_CONTEXT_BUFFER_SIGNATURE ||
      Context->Version != PRM_CONTEXT_BUFFER_INTERFACE_VERSION ||
      !CompareGuid (&Context->HandlerGuid, &Guid)) {
    return EFI_INVALID_PARAMETER;
  }
  CopyMem (&Request, ParameterBuffer, sizeof (Request));
  if (Request.Signature != MTK_MD_PRM_SIGNATURE || Request.Version != MTK_MD_PRM_VERSION ||
      Request.Bytes != sizeof (Request) || Request.Completed != 0 ||
      !MtkMdPrmOperationValid (Request.Request, Request.Argument, Request.Value)) {
    return EFI_INVALID_PARAMETER;
  }

  ARM_SMC_ARGS Arguments = {0};
  Arguments.Arg0 = MTK_MD_PRM_SIP_ID;
  Arguments.Arg1 = Request.Request;
  Arguments.Arg2 = Request.Argument;
  Arguments.Arg3 = Request.Value;
  ArmCallSmc (&Arguments);
  Request.Reply[0] = Arguments.Arg0;
  Request.Reply[1] = Arguments.Arg1;
  Request.Reply[2] = Arguments.Arg2;
  Request.Reply[3] = Arguments.Arg3;
  Request.Completed = 1;
  CopyMem (ParameterBuffer, &Request, sizeof (Request));
  return EFI_SUCCESS;
}

PRM_MODULE_EXPORT (
  PRM_HANDLER_EXPORT_ENTRY (MTK_MD_PRM_HANDLER_GUID, MtkMdPrmHandler)
  );

EFI_STATUS
EFIAPI
MtkMdPrmInitialize (
  IN EFI_HANDLE ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  STATIC CONST EFI_GUID HandlerGuid = MTK_MD_PRM_HANDLER_GUID;
  STATIC CONST EFI_GUID ModuleGuid = EFI_CALLER_ID_GUID;
  (VOID)ImageHandle;
  (VOID)SystemTable;
  mContext.Signature = PRM_CONTEXT_BUFFER_SIGNATURE;
  mContext.Version = PRM_CONTEXT_BUFFER_INTERFACE_VERSION;
  CopyGuid (&mContext.HandlerGuid, &HandlerGuid);
  CopyGuid (&mConfig.ModuleContextBuffers.ModuleGuid, &ModuleGuid);
  mConfig.ModuleContextBuffers.BufferCount = 1;
  mConfig.ModuleContextBuffers.Buffer = &mContext;
  return gBS->InstallProtocolInterface (
    &mHandle, &gPrmConfigProtocolGuid, EFI_NATIVE_INTERFACE, &mConfig
    );
}
