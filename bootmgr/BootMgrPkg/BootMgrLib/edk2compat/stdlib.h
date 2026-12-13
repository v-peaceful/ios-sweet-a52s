/* EDK2 freestanding shim for the host <stdlib.h>. */
#ifndef BM_EDK2COMPAT_STDLIB_H
#define BM_EDK2COMPAT_STDLIB_H

#include <Library/BaseLib.h>

static inline int
bm_atoi (const char *s)
{
	return (int)AsciiStrDecimalToUintn ((CONST CHAR8 *)s);
}
#define atoi bm_atoi

#endif
