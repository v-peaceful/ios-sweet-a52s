/* EDK2 freestanding shim for the host <stdio.h> the portable core used.
 *
 * The portable core formats with bm_snprintf (bm_format.h) now, which is
 * the same code on the PC and here. Should anything in the core call
 * snprintf again, it gets the same formatter instead of EDK2's PrintLib:
 * PrintLib reads "%s" as a Unicode string and has no "%llu" or "%zu", and
 * that difference is what garbled the menu title and the entry paths. */
#ifndef BM_EDK2COMPAT_STDIO_H
#define BM_EDK2COMPAT_STDIO_H

#include "bm_format.h"

#define snprintf bm_snprintf

#endif
