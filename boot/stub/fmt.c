// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The stub's formatter (fmt.h): the conversions its log lines use, with C's vsnprintf's truncation and return. */
#include "fmt.h"

struct out {
	char *buf;
	size_t size;
	size_t len;		/* what the whole output would take */
};

static void put(struct out *o, char c)
{
	if (o->len + 1 < o->size)
		o->buf[o->len] = c;
	o->len++;
}

static void pad(struct out *o, char c, int n)
{
	while (n-- > 0)
		put(o, c);
}

int fmt_v(char *buf, size_t size, const char *f, va_list ap)
{
	struct out o = { buf, size, 0 };

	while (*f) {
		if (*f != '%') {
			put(&o, *f++);
			continue;
		}
		const char *spec = f++;
		int left = 0, zero = 0, width = 0, lng = 0, neg = 0, numeric = 1, n = 0;
		unsigned long u = 0;
		unsigned int base = 10;
		char num[3 * sizeof(unsigned long)];	/* the widest value in decimal */
		const char *s = num;

		for (;; f++) {
			if (*f == '-')
				left = 1;
			else if (*f == '0')
				zero = 1;
			else
				break;
		}
		while (*f >= '0' && *f <= '9')
			width = width * 10 + (*f++ - '0');
		if (*f == 'l') {
			lng = 1;
			f++;
		}
		switch (*f) {
		case 'd': {
			long v = lng ? va_arg(ap, long) : va_arg(ap, int);

			neg = v < 0;
			u = neg ? 0ul - (unsigned long)v : (unsigned long)v;
			break;
		}
		case 'u':
			u = lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
			break;
		case 'x':
			u = lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
			base = 16;
			break;
		case 'c':
			num[0] = (char)va_arg(ap, int);
			n = 1;
			numeric = 0;
			break;
		case 's':
			s = va_arg(ap, const char *);
			if (!s)
				s = "(null)";
			while (s[n])
				n++;
			numeric = 0;
			break;
		case '%':
			put(&o, '%');
			f++;
			continue;
		default:
			/* not one of ours: copied out as written, the conversion's letter by the next pass */
			while (spec < f)
				put(&o, *spec++);
			continue;
		}
		f++;
		if (numeric) {
			char *p = num + sizeof(num);

			do {
				unsigned int d = (unsigned int)(u % base);

				*--p = (char)(d < 10 ? '0' + d : 'a' + d - 10);
				u /= base;
			} while (u);
			s = p;
			n = (int)(num + sizeof(num) - p);
		}

		int fill = width - n - neg;

		if (!left && !(zero && numeric))
			pad(&o, ' ', fill);
		if (neg)
			put(&o, '-');
		if (!left && zero && numeric)
			pad(&o, '0', fill);
		for (int i = 0; i < n; i++)
			put(&o, s[i]);
		if (left)
			pad(&o, ' ', fill);
	}
	if (size)
		buf[o.len < size ? o.len : size - 1] = '\0';
	return (int)o.len;
}

int fmt(char *buf, size_t size, const char *format, ...)
{
	va_list ap;
	int n;

	va_start(ap, format);
	n = fmt_v(buf, size, format, ap);
	va_end(ap);
	return n;
}
