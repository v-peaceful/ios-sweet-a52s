/* EDK2 freestanding shim for the host <string.h>. Same signatures as the
 * BaseLib/BaseMemoryLib functions the macros expand to. */
#ifndef BM_EDK2COMPAT_STRING_H
#define BM_EDK2COMPAT_STRING_H

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <stddef.h>

#define strcmp  AsciiStrCmp
#define strncmp AsciiStrnCmp
#define strlen  AsciiStrLen
#define memcpy  CopyMem
#define memmove MoveMem
#define memset  SetMem
#define memcmp  CompareMem

static inline char *
bm_strchr (const char *s, int c)
{
	while (*s != 0) {
		if (*s == (char)c) {
			return (char *)s;
		}
		s++;
	}
	return (c == 0) ? (char *)s : NULL;
}
#define strchr bm_strchr

#endif
