/*
 * bm_format.c — see bm_format.h.
 *
 * Written for a machine without a C library: no locale, no floating point,
 * only what the portable core asks for. Kept small on purpose, so that what
 * it does can be read here rather than looked up.
 */
#include "bm_format.h"

#include <stdint.h>
#include <string.h>

struct bm_out {
	char   *buf;
	size_t  size;		/* 0: write nothing, only count */
	size_t  len;		/* what the complete text would be */
};

struct bm_spec {
	int  left;		/* '-' */
	int  zero;		/* '0' */
	int  plus;		/* '+' */
	int  space;		/* ' ' */
	int  width;		/* minimum, never below 0 */
	int  precision;		/* digits of a number, characters of a string */
	int  has_precision;
};

static void bm_emit(struct bm_out *o, char c)
{
	if (o->size != 0 && o->len < o->size - 1) {
		o->buf[o->len] = c;
	}
	o->len++;
}

static void bm_pad(struct bm_out *o, int n, char c)
{
	while (n-- > 0) {
		bm_emit(o, c);
	}
}

static int bm_digits(int n)
{
	return n < 0 ? -n : n;
}

/* A whole number: `value` is the magnitude, `sign` is '-', '+', ' ' or 0. */
static void bm_number(struct bm_out *o, uint64_t value, char sign,
		      unsigned base, int upper, const struct bm_spec *s)
{
	const char *hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
	char        digits[32];
	int         n = 0, length, padding, zeros, i;
	int         is_zero = value == 0;

	do {
		digits[n++] = hex[value % base];
		value /= base;
	} while (value != 0 && n < (int)sizeof(digits));
	/* "%.0d" of zero is nothing at all, as in C. */
	if (is_zero && s->has_precision && s->precision == 0) {
		n = 0;
	}

	zeros = 0;
	if (s->has_precision && s->precision > n) {
		zeros = s->precision - n;
	}
	length = n + zeros;
	if (sign != 0) {
		length++;
	}
	padding = s->width > length ? s->width - length : 0;

	if (s->left) {
		if (sign != 0) {
			bm_emit(o, sign);
		}
		bm_pad(o, zeros, '0');
		for (i = n - 1; i >= 0; i--) {
			bm_emit(o, digits[i]);
		}
		bm_pad(o, padding, ' ');
	} else if (s->zero && !s->has_precision) {
		/* 0x%08x: the padding goes in front of the digits, behind
		 * the sign. */
		if (sign != 0) {
			bm_emit(o, sign);
		}
		bm_pad(o, padding + zeros, '0');
		for (i = n - 1; i >= 0; i--) {
			bm_emit(o, digits[i]);
		}
	} else {
		bm_pad(o, padding, ' ');
		if (sign != 0) {
			bm_emit(o, sign);
		}
		bm_pad(o, zeros, '0');
		for (i = n - 1; i >= 0; i--) {
			bm_emit(o, digits[i]);
		}
	}
}

static void bm_string(struct bm_out *o, const char *s, const struct bm_spec *sp)
{
	size_t length, i;

	if (s == NULL) {
		s = "(null)";
	}
	length = strlen(s);
	if (sp->has_precision && (size_t)sp->precision < length) {
		length = (size_t)sp->precision;
	}
	if (!sp->left && sp->width > 0) {
		bm_pad(o, sp->width - (int)length, ' ');
	}
	for (i = 0; i < length; i++) {
		bm_emit(o, s[i]);
	}
	if (sp->left && sp->width > 0) {
		bm_pad(o, sp->width - (int)length, ' ');
	}
}

int bm_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
	struct bm_out out;

	out.buf = buf;
	out.size = size;
	out.len = 0;

	for (; *fmt != 0; fmt++) {
		struct bm_spec sp;
		int           big, wide;
		uint64_t      value;
		char          sign;

		if (*fmt != '%') {
			bm_emit(&out, *fmt);
			continue;
		}
		fmt++;
		if (*fmt == 0) {
			break;
		}
		if (*fmt == '%') {
			bm_emit(&out, '%');
			continue;
		}

		memset(&sp, 0, sizeof(sp));
		for (;; fmt++) {
			if (*fmt == '-') {
				sp.left = 1;
			} else if (*fmt == '0') {
				sp.zero = 1;
			} else if (*fmt == '+') {
				sp.plus = 1;
			} else if (*fmt == ' ') {
				sp.space = 1;
			} else {
				break;
			}
		}
		if (*fmt == '*') {
			sp.width = va_arg(ap, int);
			fmt++;
		} else {
			while (*fmt >= '0' && *fmt <= '9') {
				sp.width = sp.width * 10 + (*fmt - '0');
				fmt++;
			}
		}
		if (sp.width < 0) {
			/* A negative width means left-aligned, as in C. */
			sp.width = bm_digits(sp.width);
			sp.left = 1;
		}
		if (*fmt == '.') {
			fmt++;
			sp.has_precision = 1;
			if (*fmt == '*') {
				sp.precision = va_arg(ap, int);
				fmt++;
			} else {
				while (*fmt >= '0' && *fmt <= '9') {
					sp.precision = sp.precision * 10 + (*fmt - '0');
					fmt++;
				}
			}
			if (sp.precision < 0) {
				sp.has_precision = 0;
				sp.precision = 0;
			}
		}

		/* The size: h and hh are the size of an int once promoted. */
		big = 0;
		wide = 0;
		for (;; fmt++) {
			if (*fmt == 'l') {
				big++;
			} else if (*fmt == 'z' || *fmt == 't' || *fmt == 'j') {
				big = 2;
			} else if (*fmt == 'h') {
				/* promoted: nothing to do */
			} else {
				break;
			}
		}
		if (big > 0) {
			wide = 1;
		}

		switch (*fmt) {
		case 'd':
		case 'i':
			if (wide) {
				int64_t v = big == 1 ? va_arg(ap, long)
						     : va_arg(ap, long long);

				value = v < 0 ? (uint64_t)(-(v + 1)) + 1 : (uint64_t)v;
				sign = v < 0 ? '-' : sp.plus ? '+' : sp.space ? ' ' : 0;
			} else {
				int v = va_arg(ap, int);

				value = v < 0 ? (uint64_t)(-(v + 1)) + 1 : (uint64_t)v;
				sign = v < 0 ? '-' : sp.plus ? '+' : sp.space ? ' ' : 0;
			}
			/* A precision makes every digit significant: %.5d is
			 * 00042. */
			bm_number(&out, value, sign, 10, 0, &sp);
			break;
		case 'u':
		case 'x':
		case 'X':
			if (wide) {
				value = big == 1 ? va_arg(ap, unsigned long)
						 : va_arg(ap, unsigned long long);
			} else {
				value = va_arg(ap, unsigned int);
			}
			bm_number(&out, value, 0, *fmt == 'u' ? 10 : 16, *fmt == 'X', &sp);
			break;
		case 'c':
			value = (unsigned char)va_arg(ap, int);
			if (!sp.left) {
				bm_pad(&out, sp.width - 1, ' ');
			}
			bm_emit(&out, (char)value);
			if (sp.left) {
				bm_pad(&out, sp.width - 1, ' ');
			}
			break;
		case 's':
			bm_string(&out, va_arg(ap, const char *), &sp);
			break;
		case 'p':
			/* The C library prints a pointer as 0x followed by
			 * its hexadecimal value. */
			bm_emit(&out, '0');
			bm_emit(&out, 'x');
			bm_number(&out, (uint64_t)(uintptr_t)va_arg(ap, void *), 0, 16, 0,
				  &sp);
			break;
		case 0:
			/* A format that ends early: print what there is. */
			bm_emit(&out, '%');
			fmt--;
			break;
		default:
			bm_emit(&out, '%');
			bm_emit(&out, *fmt);
			break;
		}
	}

	if (out.size != 0) {
		out.buf[out.len < out.size ? out.len : out.size - 1] = 0;
	}
	return (int)out.len;
}

int bm_snprintf(char *buf, size_t size, const char *fmt, ...)
{
	va_list ap;
	int     n;

	va_start(ap, fmt);
	n = bm_vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	return n;
}
