/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_MD_PRM_H
#define MTK_MD_PRM_H

#include <stdint.h>

#define MTK_MD_PRM_HANDLER_GUID \
  {0x69de3cf5,0x97ed,0x40af,{0xb4,0xe8,0x4e,0x33,0x5d,0x64,0xa2,0x71}}
#define MTK_MD_PRM_SIGNATURE UINT32_C(0x5244504d)
#define MTK_MD_PRM_VERSION 1U
#define MTK_MD_PRM_SIP_ID UINT64_C(0xc2000505)

typedef struct {
  uint32_t Signature, Version, Bytes, Completed;
  uint64_t Request, Argument, Value;
  uint64_t Reply[4];
} MTK_MD_PRM_REQUEST;

/* Restrict the runtime bridge to MD1 bring-up and shutdown. */
static inline int MtkMdPrmOperationValid(uint64_t Request, uint64_t Argument, uint64_t Value)
{
  switch (Request) {
  case 5: return (Argument == 0 && Value <= 1) || (Argument <= 2 && Value == 0);
  case 6: return Value == 0 && (Argument == 0 || (Argument >= 2 && Argument <= 4));
  case 7: return Argument <= 1 && Value == 0;
  default: return 0;
  }
}
#endif
