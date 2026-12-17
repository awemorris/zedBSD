/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recorder of the golden test: see golden.h.
 *
 * The log lines that carry a time the host measured ("setup done in 12 ms")
 * are kept with the number replaced by N, so the record does not depend on
 * how fast the host ran.
 */

#include <ctype.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ampmodel.h"
#include "fake-kern.h"
#include "golden.h"
#include "sdwmodel.h"

struct golden_reg {
	unsigned width;
	uint32_t offset;
	uint32_t value;
};

static pthread_mutex_t golden_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct golden_reg *g_regs;
static size_t g_reg_count;
static size_t g_reg_capacity;
static size_t g_reg_taken;

static char *g_text;
static size_t g_text_length;
static size_t g_text_capacity;

static size_t g_sdw_taken;
static unsigned g_amp_taken;
static size_t g_log_taken;
static const char *g_expected_path;

static void
g_text_add(
	const char *format,
	...)
__attribute__((format(printf, 1, 2)));

static void
g_text_add(
	const char *format,
	...)
{
	va_list ap;
	char line[1024];
	int length;
	char *grown;

	va_start(ap, format);
	length = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	if (length < 0)
		return;
	if ((size_t)length >= sizeof(line))
		length = (int)sizeof(line) - 1;
	if (g_text_length + (size_t)length + 1U > g_text_capacity) {
		g_text_capacity = g_text_capacity == 0U ? 65536U : g_text_capacity * 2U;
		while (g_text_length + (size_t)length + 1U > g_text_capacity)
			g_text_capacity *= 2U;
		grown = realloc(g_text, g_text_capacity);
		if (grown == NULL) {
			fake_fail(__FILE__, __LINE__, "golden: out of memory");
			return;
		}
		g_text = grown;
	}
	memcpy(g_text + g_text_length, line, (size_t)length);
	g_text_length += (size_t)length;
	g_text[g_text_length] = '\0';
}

void
golden_start(
	const char *path)
{
	pthread_mutex_lock(&golden_mutex);
	free(g_regs);
	g_regs = NULL;
	g_reg_count = 0;
	g_reg_capacity = 0;
	g_reg_taken = 0;
	free(g_text);
	g_text = NULL;
	g_text_length = 0;
	g_text_capacity = 0;
	g_sdw_taken = 0;
	g_amp_taken = 0;
	g_log_taken = 0;
	g_expected_path = path;
	pthread_mutex_unlock(&golden_mutex);
}

void
golden_reg_write(
	unsigned width,
	uint32_t offset,
	uint32_t value)
{
	struct golden_reg *grown;

	pthread_mutex_lock(&golden_mutex);
	if (g_reg_count == g_reg_capacity) {
		g_reg_capacity = g_reg_capacity == 0U ? 1024U : g_reg_capacity * 2U;
		grown = realloc(g_regs, g_reg_capacity * sizeof(*g_regs));
		if (grown == NULL) {
			fake_fail(__FILE__, __LINE__, "golden: out of memory");
			pthread_mutex_unlock(&golden_mutex);
			return;
		}
		g_regs = grown;
	}
	g_regs[g_reg_count].width = width;
	g_regs[g_reg_count].offset = offset;
	g_regs[g_reg_count].value = value;
	g_reg_count++;
	pthread_mutex_unlock(&golden_mutex);
}

/* Adds one log line with the measured times hidden. */
static void
g_log_line(
	const char *begin,
	size_t length)
{
	char line[512];
	size_t from;
	size_t to;

	to = 0;
	for (from = 0; from < length && to + 2U < sizeof(line); from++) {
		line[to++] = begin[from];

		/* "... in <digits> ms": the digits are a time. */
		if (begin[from] == ' ' && from >= 2U && begin[from - 1U] == 'n' && begin[from - 2U] == 'i' &&
		    from + 1U < length && isdigit((unsigned char)begin[from + 1U]) != 0) {
			size_t digits;

			digits = from + 1U;
			while (digits < length && isdigit((unsigned char)begin[digits]) != 0)
				digits++;
			if (digits + 3U <= length && begin[digits] == ' ' && begin[digits + 1U] == 'm' &&
			    begin[digits + 2U] == 's') {
				line[to++] = 'N';
				from = digits - 1U;
			}
		}
	}
	line[to] = '\0';
	g_text_add("log %s\n", line);
}

void
golden_mark(
	const char *name,
	const struct sdwmodel *sdw,
	const struct ampspi *spi)
{
	const struct sdwmodel_access *access;
	const char *log;
	const char *line;
	const char *end;
	size_t count;
	size_t index;
	unsigned amp_count;
	unsigned item;

	pthread_mutex_lock(&golden_mutex);
	g_text_add("@ %s\n", name);

	/* The controller's own registers: writes only, in the order they were made. */
	for (index = g_reg_taken; index < g_reg_count; index++)
		g_text_add("reg w%u %05x %08x\n", g_regs[index].width, (unsigned)g_regs[index].offset,
			 (unsigned)g_regs[index].value);
	g_reg_taken = g_reg_count;

	/* The manager's registers: the writes, not the reads and not the times. */
	count = sdwmodel_trace_count(sdw);
	for (index = g_sdw_taken; index < count; index++) {
		access = sdwmodel_trace_at(sdw, index);
		if (access == NULL || access->write == 0U)
			continue;
		g_text_add("sdw %u %05x %08x\n", (unsigned)access->space, (unsigned)access->offset,
			 (unsigned)access->value);
	}
	g_sdw_taken = count;

	/* The amplifiers: the writes the chips received. */
	amp_count = spi->access_count;
	if (amp_count > AMPSPI_ACCESSES_MAX) {
		fake_fail(__FILE__, __LINE__, "golden: %u amplifier accesses do not fit the model's record",
			  amp_count);
		amp_count = AMPSPI_ACCESSES_MAX;
	}
	for (item = g_amp_taken; item < amp_count; item++) {
		if (spi->accesses[item].write == 0U)
			continue;
		g_text_add("amp %u %08x %08x\n", spi->accesses[item].amp, (unsigned)spi->accesses[item].address,
			 (unsigned)spi->accesses[item].value);
	}
	g_amp_taken = amp_count;

	/* The log: whole lines. */
	log = fake_log_text();
	line = log + g_log_taken;
	while (*line != '\0') {
		end = strchr(line, '\n');
		if (end == NULL)
			break;
		g_log_line(line, (size_t)(end - line));
		line = end + 1;
	}
	g_log_taken = (size_t)(line - log);
	pthread_mutex_unlock(&golden_mutex);
}

/* Reads a whole file into memory; NULL when it cannot be read. */
static char *
g_file_read(
	const char *path,
	size_t *length)
{
	FILE *file;
	char *data;
	long size;

	file = fopen(path, "rb");
	if (file == NULL)
		return NULL;
	if (fseek(file, 0, SEEK_END) != 0 || (size = ftell(file)) < 0 || fseek(file, 0, SEEK_SET) != 0) {
		fclose(file);
		return NULL;
	}
	data = malloc((size_t)size + 1U);
	if (data == NULL || fread(data, 1, (size_t)size, file) != (size_t)size) {
		free(data);
		fclose(file);
		return NULL;
	}
	data[size] = '\0';
	*length = (size_t)size;
	fclose(file);
	return data;
}

/* Prints the lines from first up to (not including) last of a text, with a prefix. */
static void
g_show_lines(
	const char *prefix,
	const char *data,
	unsigned first,
	unsigned last)
{
	const char *at;
	const char *end;
	unsigned number;

	at = data;
	for (number = 1; *at != '\0' && number < first; number++) {
		end = strchr(at, '\n');
		if (end == NULL)
			return;
		at = end + 1;
	}
	for (; *at != '\0' && number < last; number++) {
		end = strchr(at, '\n');
		if (end == NULL)
			end = at + strlen(at);
		fprintf(stderr, "  %s %5u: %.*s\n", prefix, number, (int)(end - at), at);
		at = *end == '\0' ? end : end + 1;
	}
}

int
golden_finish(void)
{
	const char *record;
	char *expected;
	char *scratch;
	size_t expected_length;
	const char *a;
	const char *b;
	const char *a_end;
	const char *b_end;
	unsigned number;
	unsigned first;
	FILE *file;

	if (g_text == NULL || g_expected_path == NULL) {
		fake_fail(__FILE__, __LINE__, "golden: nothing recorded");
		return 1;
	}

	/* Recording writes the expected file; a rename keeps parallel builds from mixing their output. */
	record = getenv("GOLDEN_RECORD");
	if (record != NULL && strcmp(record, "1") == 0) {
		scratch = malloc(strlen(g_expected_path) + 32U);
		if (scratch == NULL)
			return 1;
		snprintf(scratch, strlen(g_expected_path) + 32U, "%s.%ld", g_expected_path, (long)getpid());
		file = fopen(scratch, "wb");
		if (file == NULL) {
			fake_fail(__FILE__, __LINE__, "golden: cannot write %s", scratch);
			free(scratch);
			return 1;
		}
		fwrite(g_text, 1, g_text_length, file);
		if (fclose(file) != 0 || rename(scratch, g_expected_path) != 0) {
			fake_fail(__FILE__, __LINE__, "golden: cannot write %s", g_expected_path);
			free(scratch);
			return 1;
		}
		free(scratch);
		fprintf(stderr, "golden: recorded %lu bytes in %s\n", (unsigned long)g_text_length, g_expected_path);
		return 0;
	}

	expected = g_file_read(g_expected_path, &expected_length);
	if (expected == NULL) {
		fake_fail(__FILE__, __LINE__, "golden: cannot read %s (record it with GOLDEN_RECORD=1)", g_expected_path);
		return 1;
	}

	/* Finds the first line that differs. */
	a = expected;
	b = g_text;
	number = 1;
	for (;;) {
		a_end = strchr(a, '\n');
		b_end = strchr(b, '\n');
		if (a_end == NULL)
			a_end = a + strlen(a);
		if (b_end == NULL)
			b_end = b + strlen(b);
		if ((a_end - a) != (b_end - b) || memcmp(a, b, (size_t)(a_end - a)) != 0)
			break;
		if (*a_end == '\0')
			break;
		a = a_end + 1;
		b = b_end + 1;
		number++;
	}
	if ((a_end - a) == (b_end - b) && memcmp(a, b, (size_t)(a_end - a)) == 0) {
		free(expected);
		return 0;
	}
	first = number > 5U ? number - 5U : 1U;
	fake_fail(__FILE__, __LINE__, "golden: the record differs from %s at line %u", g_expected_path, number);
	g_show_lines("expected", expected, first, number + 6U);
	g_show_lines("actual  ", g_text, first, number + 6U);
	free(expected);
	return 1;
}
