/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * OpenSSL records errors in a per-thread state that it allocates on first
 * use and keeps for good. That allocation would outlive the command and point
 * at physical memory after the OS remaps firmware, so the entry points behind
 * ERR_raise() and the error marks used by BN_are_coprime() are no-ops; the
 * engine only looks at return values. This file is linked as an object, not
 * from a library, so these definitions are found first. The builds check
 * the link map: no OpenSSL error, RAND, EC or init object may be pulled in.
 */
#include <stdarg.h>

void ERR_new(void);
void ERR_set_debug(const char *File, int Line, const char *Function);
void ERR_set_error(int Library, int Reason, const char *Format, ...);
void ERR_vset_error(int Library, int Reason, const char *Format, va_list Arguments);
int ERR_set_mark(void);
int ERR_pop_to_mark(void);

void ERR_new(void)
{
}

void ERR_set_debug(const char *File, int Line, const char *Function)
{
  (void)File;
  (void)Line;
  (void)Function;
}

void ERR_set_error(int Library, int Reason, const char *Format, ...)
{
  (void)Library;
  (void)Reason;
  (void)Format;
}

void ERR_vset_error(int Library, int Reason, const char *Format, va_list Arguments)
{
  (void)Library;
  (void)Reason;
  (void)Format;
  (void)Arguments;
}

int ERR_set_mark(void)
{
  return 1;
}

int ERR_pop_to_mark(void)
{
  return 1;
}
