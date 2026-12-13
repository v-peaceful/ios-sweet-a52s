/*
 * bm_format.h — the one formatter the portable core uses.
 *
 * The portable core (the configuration, the menu, the hand-offs) is written
 * in plain C and formatted its messages with snprintf. On the PC that is
 * the C library's; in the firmware it was EDK2's PrintLib, which reads the
 * same format string differently: there "%s" means a *Unicode* string,
 * "%d" an int-sized-as-pointer number, and "%llu" and "%zx" are not C's.
 * So the menu title came out with every second character, and the name of
 * the directory an entry is read from turned into garbage -- while every
 * test on the PC passed, because the PC used the C library's rules.
 *
 * The core now formats with this instead, everywhere: the same code runs on
 * the PC and in the firmware, and the host test compares it with the C
 * library's snprintf.
 *
 * Supported: %% %c %s %d %i %u %x %X %p, the flags '-' '0' '+' ' ', a width
 * (digits or *), a precision (.digits or .*), and the sizes h, l, ll, z, t.
 * Anything else is printed as it stands.
 */
#ifndef BM_FORMAT_H
#define BM_FORMAT_H

#include <stdarg.h>
#include <stddef.h>

/* Like C99 snprintf: writes at most `size` - 1 characters and a terminator
 * (nothing at all when `size` is 0) and returns the length the complete
 * text would have had. */
int bm_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);

/* On the PC the compiler then checks every call's arguments against its
 * format string, as it does for the C library's. */
#if defined(__GNUC__)
#define BM_FORMAT_CHECK __attribute__((format(printf, 3, 4)))
#else
#define BM_FORMAT_CHECK
#endif
int bm_snprintf(char *buf, size_t size, const char *fmt, ...) BM_FORMAT_CHECK;

#endif /* BM_FORMAT_H */
