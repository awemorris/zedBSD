/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * ISO C wide-character and UTF conversion interfaces.
 */

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <uchar.h>
#include <wchar.h>
#include <wctype.h>

#include "format-internal.h"

extern void *__libc_internal_mbstate(unsigned) __attribute__((weak));

static mbstate_t *
uchar_internal_state(void)
{
	static mbstate_t bootstrap;
	void *state = __libc_internal_mbstate != NULL ?
	    __libc_internal_mbstate(2) : NULL;

	return state != NULL ? state : &bootstrap;
}

static mbstate_t *
uchar32_internal_state(void)
{
	static mbstate_t bootstrap;
	void *state = __libc_internal_mbstate != NULL ?
	    __libc_internal_mbstate(3) : NULL;

	return state != NULL ? state : &bootstrap;
}

wchar_t *wcscat(wchar_t *d, const wchar_t *s) { wcscpy(d + wcslen(d), s); return d; }
wchar_t *wcsncat(wchar_t *d, const wchar_t *s, size_t n)
{ wchar_t *p = d + wcslen(d); while (n-- && *s) *p++ = *s++; *p = 0; return d; }
size_t wcsspn(const wchar_t *s, const wchar_t *accept)
{ size_t n = 0; while (s[n] && wcschr(accept, s[n])) n++; return n; }
size_t wcscspn(const wchar_t *s, const wchar_t *reject)
{ size_t n = 0; while (s[n] && !wcschr(reject, s[n])) n++; return n; }
wchar_t *wcspbrk(const wchar_t *s, const wchar_t *accept)
{ s += wcscspn(s, accept); return *s ? (wchar_t *)s : NULL; }
wchar_t *wcsstr(const wchar_t *h, const wchar_t *n)
{ size_t length = wcslen(n); if (!length) return (wchar_t *)h; for (; *h; h++) if (!wcsncmp(h, n, length)) return (wchar_t *)h; return NULL; }
wchar_t *wcstok(wchar_t *s, const wchar_t *separators, wchar_t **state)
{
	if (!s)
		s = *state;
	if (!s)
		return NULL;
	s += wcsspn(s, separators);
	if (!*s) { *state = NULL; return NULL; } wchar_t *end = s + wcscspn(s, separators);
	if (*end) { *end = 0; *state = end + 1; } else *state = NULL; return s;
}
wchar_t *wmemchr(const wchar_t *s, wchar_t c, size_t n)
{ while (n-- != 0) { if (*s == c) return (wchar_t *)s; s++; } return NULL; }

static char *wide_to_bytes(const wchar_t *s, size_t *wide_length)
{
	const wchar_t *cursor = s; mbstate_t state = {0}; size_t n = wcsrtombs(NULL, &cursor, 0, &state);
	if (n == (size_t)-1)
		return NULL;
	char *out = malloc(n + 1);
	if (!out)
		return NULL;
	cursor = s; memset(&state, 0, sizeof(state)); (void)wcsrtombs(out, &cursor, n + 1, &state);
	if (wide_length)
		*wide_length = wcslen(s);
	return out;
}

/*
 * Converts a wide format to the multibyte format the narrow cores read.
 *
 * The format text is converted as it is.  The conversions %c and %s keep their
 * ISO C and POSIX meaning in the wide-character functions: a multibyte
 * character and a multibyte string, with %lc and %ls (and %C and %S) for the
 * wide ones.  The wide-character core of the printf and the scanf count
 * characters.  The result is allocated, and NULL is returned when the format
 * has a character with no multibyte form.
 */
static char *
wide_format_to_bytes(const wchar_t *format)
{
	return wide_to_bytes(format, NULL);
}
static char *wide_numeric(const wchar_t *s, wchar_t **end, char **bytes)
{
	*bytes = wide_to_bytes(s, NULL); if (!*bytes) { if (end) *end = (wchar_t *)s; return NULL; } return *bytes;
}
static void numeric_end(const wchar_t *start, wchar_t **end, char *bytes, char *at)
{
	if (end) { size_t byte_count = (size_t)(at - bytes), chars = 0, used = 0; mbstate_t state = {0};
		while (used < byte_count) { wchar_t wc; size_t n = mbrtowc(&wc, bytes + used, byte_count - used, &state); if (n == (size_t)-1 || n == (size_t)-2) break; used += n ? n : 1; chars++; } *end = (wchar_t *)start + chars; }
	free(bytes);
}
long wcstol(const wchar_t *s, wchar_t **e, int b) { char *x, *at; if (!wide_numeric(s,e,&x)) return 0; long v=strtol(x,&at,b); numeric_end(s,e,x,at); return v; }
unsigned long wcstoul(const wchar_t *s, wchar_t **e, int b) { char *x,*at; if(!wide_numeric(s,e,&x))return 0; unsigned long v=strtoul(x,&at,b); numeric_end(s,e,x,at); return v; }
long long wcstoll(const wchar_t *s, wchar_t **e, int b) { char *x,*at; if(!wide_numeric(s,e,&x))return 0; long long v=strtoll(x,&at,b); numeric_end(s,e,x,at); return v; }
unsigned long long wcstoull(const wchar_t *s, wchar_t **e, int b) { char *x,*at; if(!wide_numeric(s,e,&x))return 0; unsigned long long v=strtoull(x,&at,b); numeric_end(s,e,x,at); return v; }
double wcstod(const wchar_t *s, wchar_t **e) { char *x,*at; if(!wide_numeric(s,e,&x))return 0; double v=strtod(x,&at); numeric_end(s,e,x,at); return v; }

/*
 * Converts the initial part of a wide string to a float, rounded once from the
 * text.
 */
float
wcstof(
	const wchar_t *string,
	wchar_t **end)
{
	char *bytes;
	char *text;
	char *at;
	float value;

	/* The conversion reads the multibyte form of the string. */
	text = wide_numeric(string, end, &bytes);
	if (text == NULL)
		return 0.0f;

	/* Converts the text, then gives the end in wide characters. */
	value = strtof(text, &at);
	numeric_end(string, end, text, at);

	/* Succeeded: the float of the text. */
	return value;
}

/*
 * Converts the initial part of a wide string to a long double, rounded once
 * from the text.
 */
long double
wcstold(
	const wchar_t *string,
	wchar_t **end)
{
	char *bytes;
	char *text;
	char *at;
	long double value;

	/* The conversion reads the multibyte form of the string. */
	text = wide_numeric(string, end, &bytes);
	if (text == NULL)
		return 0.0L;

	/* Converts the text, then gives the end in wide characters. */
	value = strtold(text, &at);
	numeric_end(string, end, text, at);

	/* Succeeded: the long double of the text. */
	return value;
}

/* Reads a wide line while the stream lock is held. */
static wchar_t *
fgetws_locked(
	wchar_t *s,
	int n,
	FILE *stream)
{
	wint_t c;
	int i;
	int ended;

	/* Takes characters up to the newline, the end or the room there is. */
	c = 0;
	i = 0;
	while (i + 1 < n) {
		c = fgetwc(stream);
		if (c == WEOF)
			break;
		s[i++] = (wchar_t)c;
		if (c == L'\n')
			break;
	}

	/*
	 * A failed read gives no line.  The end-of-file indicator tells that apart
	 * from the last line of the input; the error indicator may be left from
	 * before.
	 */
	if (c == WEOF) {
		ended = feof(stream);
		if (ended == 0)
			return NULL;
	}

	/* Nothing was read. */
	if (i == 0)
		return NULL;

	/* Succeeded: the line, with its end. */
	s[i] = 0;
	return s;
}

/*
 * Implements the fgetws operation.
 *
 * A read or a conversion that fails gives no line, even after some characters.
 */
wchar_t *
fgetws(
	wchar_t *s,
	int n,
	FILE *stream)
{
	int cancel_state;
	int saved_errno;
	wchar_t *result;

	/* There is no place to put a line. */
	if (s == NULL || n <= 0 || stream == NULL)
		return NULL;

	/* Holds the stream lock across the wide reads and the feof check. */
	(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cancel_state);
	flockfile(stream);

	result = fgetws_locked(s, n, stream);
	saved_errno = errno;

	funlockfile(stream);
	(void)pthread_setcancelstate(cancel_state, NULL);
	errno = saved_errno;

	/* Returns the line buffer or NULL on failure or end of file. */
	return result;
}

int fputws(const wchar_t *s, FILE *stream)
{ while (*s) if (fputwc(*s++, stream) == WEOF) return -1; return 0; }
int ungetwc(wint_t c, FILE *stream)
{ char bytes[4]; mbstate_t state = {0}; size_t n = wcrtomb(bytes, (wchar_t)c, &state); return n == 1 && ungetc((unsigned char)bytes[0], stream) != EOF ? (int)c : (int)WEOF; }

int vswprintf(wchar_t *output, size_t size, const wchar_t *format, va_list ap)
{
	char *narrow_format = wide_format_to_bytes(format); if (!narrow_format) return -1;
	va_list copy; va_copy(copy, ap); int bytes = __libc_vsnprintf_wide(NULL, 0, narrow_format, copy); va_end(copy);
	if (bytes < 0) { free(narrow_format); return -1; } char *text = malloc((size_t)bytes + 1); if (!text) { free(narrow_format); return -1; }
	(void)__libc_vsnprintf_wide(text, (size_t)bytes + 1, narrow_format, ap); const char *cursor = text; mbstate_t state = {0}; size_t chars = mbsrtowcs(output, &cursor, size, &state);
	free(text); free(narrow_format); if (chars == (size_t)-1 || chars >= size) { if (size) output[0] = 0; return -1; } return (int)chars;
}
int swprintf(wchar_t *o, size_t n, const wchar_t *f, ...) { va_list ap; va_start(ap,f); int r=vswprintf(o,n,f,ap); va_end(ap); return r; }

/*
 * Writes a formatted narrow format to a stream the way vfprintf does, with
 * the wide-character functions' counting: the width and the precision of the
 * strings, and %n, count characters.
 *
 * The result is the number of characters written (or EOF), as XSH fwprintf
 * returns it, not the number of bytes.  The bytes of the stream are the
 * multibyte form of the characters.
 */
static int
wide_format_print(FILE *stream, const char *format, va_list arguments)
{
	char local[256];
	char *buffer;
	va_list copy;
	size_t characters;
	size_t written;
	int length;

	/* The length of the output and its characters, measured on a copy of the arguments. */
	characters = 0;
	va_copy(copy, arguments);
	length = __libc_vsnprintf_wide_characters(NULL, 0, format, copy, &characters);
	va_end(copy);
	if (length < 0)
		return EOF;

	/* A count that does not fit an int cannot be returned. */
	if (characters > (size_t)INT_MAX) {
		errno = EOVERFLOW;
		return EOF;
	}

	/* A local buffer for a short output, the heap for a long one. */
	buffer = local;
	if ((size_t)length >= sizeof(local)) {
		buffer = malloc((size_t)length + 1U);
		if (buffer == NULL)
			return EOF;
	}

	/* The output, written to the buffer and then to the stream. */
	(void)__libc_vsnprintf_wide(buffer, (size_t)length + 1U, format, arguments);
	written = fwrite(buffer, 1, (size_t)length, stream);
	if (buffer != local)
		free(buffer);

	/* A short write is a failure. */
	if (written != (size_t)length)
		return EOF;

	/* Succeeded: the number of characters written. */
	return (int)characters;
}

int vfwprintf(FILE *stream, const wchar_t *format, va_list ap)
{ char *f=wide_format_to_bytes(format); if(!f)return -1; int r=wide_format_print(stream,f,ap); free(f); return r; }
int fwprintf(FILE *s,const wchar_t *f,...) { va_list ap;va_start(ap,f);int r=vfwprintf(s,f,ap);va_end(ap);return r; }
int vwprintf(const wchar_t *f,va_list ap) { return vfwprintf(stdout,f,ap); }
int wprintf(const wchar_t *f,...) { va_list ap;va_start(ap,f);int r=vwprintf(f,ap);va_end(ap);return r; }
int vswscanf(const wchar_t *input,const wchar_t *format,va_list ap)
{ char *i=wide_to_bytes(input,NULL),*f=wide_format_to_bytes(format); if(!i||!f){free(i);free(f);return EOF;} int r=__libc_vsscanf_wide(i,f,ap);free(i);free(f);return r; }
int swscanf(const wchar_t *i,const wchar_t *f,...) {va_list ap;va_start(ap,f);int r=vswscanf(i,f,ap);va_end(ap);return r;}
int vfwscanf(FILE *s,const wchar_t *f,va_list ap) {char *x=wide_format_to_bytes(f);if(!x)return EOF;int r=__libc_vfscanf_wide(s,x,ap);free(x);return r;}
int fwscanf(FILE *s,const wchar_t *f,...) {va_list ap;va_start(ap,f);int r=vfwscanf(s,f,ap);va_end(ap);return r;}
int vwscanf(const wchar_t *f,va_list ap) {return vfwscanf(stdin,f,ap);}
int wscanf(const wchar_t *f,...) {va_list ap;va_start(ap,f);int r=vwscanf(f,ap);va_end(ap);return r;}

size_t wcsftime(wchar_t *output,size_t size,const wchar_t *format,const struct tm *timeptr)
{ char *f=wide_to_bytes(format,NULL); if(!f)return 0; size_t cap=size?size*4:1;char *text=malloc(cap);if(!text){free(f);return 0;}size_t n=strftime(text,cap,f,timeptr);free(f);if(!n){free(text);return 0;}const char *p=text;mbstate_t state={0};size_t r=mbsrtowcs(output,&p,size,&state);free(text);return r==(size_t)-1||r>=size?0:r; }

size_t
mbrtoc32(char32_t *out, const char *s, size_t n, mbstate_t *state)
{
	wchar_t wc = 0;
	size_t r;

	/* Uses the conversion state of this function when none is given. */
	if (!state)
		state = uchar32_internal_state();

	/* A null pointer resets the state and stores nothing. */
	if (!s)
		return mbrtowc(NULL, NULL, n, state);
	r = mbrtowc(&wc, s, n, state);
	if (out && r != (size_t)-1 && r != (size_t)-2)
		*out = (char32_t)wc;
	return r;
}
size_t
c32rtomb(char *s, char32_t c, mbstate_t *state)
{
	/* Uses the conversion state of this function when none is given. */
	if (!state)
		state = uchar32_internal_state();
	if (c > 0x10ffffU || (c >= 0xd800U && c <= 0xdfffU)) {
		errno = EILSEQ;
		return (size_t)-1;
	}
	return wcrtomb(s, (wchar_t)c, state);
}
size_t mbrtoc16(char16_t *out,const char *s,size_t n,mbstate_t *state)
{
	if (!state)
		state = uchar_internal_state();
	if(state->needed==0xff){if(out)*out=(char16_t)state->value;state->needed=0;return(size_t)-3;}
	wchar_t wc;size_t r=mbrtowc(&wc,s,n,state);if(r==(size_t)-1||r==(size_t)-2)return r;
	if((uint32_t)wc<=0xffffU){if(out)*out=(char16_t)wc;return r;}
	uint32_t value=(uint32_t)wc-0x10000U;if(out)*out=(char16_t)(0xd800U+(value>>10));state->value=0xdc00U+(value&0x3ffU);state->needed=0xff;return r;
}
size_t c16rtomb(char *s,char16_t c,mbstate_t *state)
{
	if (!state)
		state = uchar_internal_state();
	if(!s){memset(state,0,sizeof(*state));return 1;}
	if(c>=0xd800U&&c<=0xdbffU){
		if (state->needed == 0xfe) {
			memset(state, 0, sizeof(*state));
			errno = EILSEQ;
			return (size_t)-1;
		}
		state->value=c;state->needed=0xfe;return 0;
	}
	if(state->needed==0xfe && !(c>=0xdc00U&&c<=0xdfffU))
		{ memset(state,0,sizeof(*state));errno=EILSEQ;return(size_t)-1; }
	uint32_t value=c;if(c>=0xdc00U&&c<=0xdfffU&&state->needed==0xfe){value=0x10000U+((state->value-0xd800U)<<10)+(c-0xdc00U);state->needed=0;}
	else if(c>=0xd800U&&c<=0xdfffU){errno=EILSEQ;return(size_t)-1;}
	return c32rtomb(s,value,state);
}

size_t
wcslcpy(wchar_t *destination, const wchar_t *source, size_t size)
{
	size_t length = wcslen(source);
	size_t copied;

	if (size != 0U) {
		copied = length < size - 1U ? length : size - 1U;
		wmemcpy(destination, source, copied);
		destination[copied] = L'\0';
	}
	return length;
}

size_t
wcslcat(wchar_t *destination, const wchar_t *source, size_t size)
{
	size_t destination_length = 0;
	size_t source_length = wcslen(source);
	size_t available;
	size_t copied;

	while (destination_length < size && destination[destination_length] != L'\0')
		destination_length++;
	if (destination_length == size)
		return size + source_length;
	available = size - destination_length;
	copied = source_length < available - 1U ? source_length : available - 1U;
	wmemcpy(destination + destination_length, source, copied);
	destination[destination_length + copied] = L'\0';
	return destination_length + source_length;
}

/* Copies a wide string and reports where its terminating null was written. */
wchar_t *
wcpcpy(
	wchar_t *destination,
	const wchar_t *source)
{
	size_t length;

	/* Copies the characters and the null. */
	length = wcslen(source);
	memcpy(destination, source, (length + 1U) * sizeof(wchar_t));

	/* Succeeded: the place of the null. */
	return destination + length;
}

/*
 * Copies at most size wide characters of a string, filling the rest with
 * nulls, and reports the end of the copied characters (destination + size
 * when the source was not shorter).
 */
wchar_t *
wcpncpy(
	wchar_t *destination,
	const wchar_t *source,
	size_t size)
{
	size_t length;
	size_t index;

	/* Copies the characters that fit. */
	length = wcsnlen(source, size);
	memcpy(destination, source, length * sizeof(wchar_t));

	/* Fills what is left with nulls. */
	for (index = length; index < size; index++)
		destination[index] = L'\0';

	/* Succeeded: the end of the copied characters. */
	return destination + length;
}

/* Reports the length of a wide string, looking at no more than maximum characters. */
size_t
wcsnlen(
	const wchar_t *string,
	size_t maximum)
{
	size_t length;

	/* Counts up to the null or the bound. */
	length = 0U;
	while (length < maximum && string[length] != L'\0')
		length++;

	/* Succeeded: the length. */
	return length;
}

/* Makes a copy of a wide string in memory malloc gives; NULL and ENOMEM when there is none. */
wchar_t *
wcsdup(
	const wchar_t *string)
{
	wchar_t *copy;
	size_t length;

	/* Allocates room for the characters and the null. */
	length = wcslen(string);
	copy = malloc((length + 1U) * sizeof(wchar_t));
	if (copy == NULL)
		return NULL;

	/* Copies the characters and the null. */
	memcpy(copy, string, (length + 1U) * sizeof(wchar_t));

	/* Succeeded: the copy, which the caller frees. */
	return copy;
}

/*
 * Compares at most size wide characters of two strings, each character
 * taken in lower case.  Reports less than, equal to or greater than zero.
 */
int
wcsncasecmp(
	const wchar_t *left,
	const wchar_t *right,
	size_t size)
{
	wint_t left_character;
	wint_t right_character;
	size_t index;

	/* Compares the characters in lower case until they differ or end. */
	for (index = 0U; index < size; index++) {
		left_character = towlower((wint_t)left[index]);
		right_character = towlower((wint_t)right[index]);

		/* The first difference decides. */
		if (left_character != right_character) {
			if (left_character < right_character)
				return -1;
			return 1;
		}

		/* Both strings ended together. */
		if (left_character == L'\0')
			return 0;
	}

	/* Succeeded: the first size characters are the same. */
	return 0;
}

/* Compares two wide strings, each character taken in lower case. */
int
wcscasecmp(
	const wchar_t *left,
	const wchar_t *right)
{
	int order;

	/* No bound: the comparison goes to the end of the shorter string. */
	order = wcsncasecmp(left, right, (size_t)-1);

	/* Succeeded: the order. */
	return order;
}

/* Compares two wide strings ignoring case, in a locale; case is the same in every locale. */
int
wcscasecmp_l(
	const wchar_t *left,
	const wchar_t *right,
	locale_t locale)
{
	int order;

	/* The locale changes nothing here. */
	(void)locale;

	/* The comparison of the current locale. */
	order = wcsncasecmp(left, right, (size_t)-1);

	/* Succeeded: the order. */
	return order;
}

/* Compares at most size wide characters ignoring case, in a locale. */
int
wcsncasecmp_l(
	const wchar_t *left,
	const wchar_t *right,
	size_t size,
	locale_t locale)
{
	int order;

	/* The locale changes nothing here. */
	(void)locale;

	/* The comparison of the current locale. */
	order = wcsncasecmp(left, right, size);

	/* Succeeded: the order. */
	return order;
}
