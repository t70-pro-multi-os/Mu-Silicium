/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <mach/kmod.h>

static kern_return_t
T70ExternalStorage_start(kmod_info_t *info __unused, void *data __unused)
{
  return KERN_SUCCESS;
}

static kern_return_t
T70ExternalStorage_stop(kmod_info_t *info __unused, void *data __unused)
{
  return KERN_SUCCESS;
}

KMOD_EXPLICIT_DECL(org.t70pro.driver.ExternalStorage, "1.0",
                   T70ExternalStorage_start, T70ExternalStorage_stop)
