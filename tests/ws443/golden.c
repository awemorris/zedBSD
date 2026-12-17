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

static pthread_mutex_t g_golden_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct golden_reg *g_regs;
static size_t g_reg_count;
static size_t g_reg_capacity;
static size_t g_reg_taken;

struct g_buf {
	char *data;
	size_t length;
	size_t capacity;
};

static struct g_buf g_text;

/* The lines of the block being made, and the blocks made so far. */
static struct g_buf g_block;
static unsigned g_block_lines;

#define G_BLOCKS_MAX		256U
#define G_BLOCK_MIN_LINES	100U

struct g_seen_block {
	char kind[8];
	uint64_t hash;
	size_t length;
	char label[96];
};

static struct g_seen_block g_seen[G_BLOCKS_MAX];
static unsigned g_seen_count;
static char g_scene_name[64];

static size_t g_sdw_taken;
static struct ampmodel_word g_mem_seen[2][AMPMODEL_MEM_MAX];
static unsigned g_mem_seen_count[2];
static unsigned g_amp_taken;
static size_t g_log_taken;
static const char *g_expected_path;

static void
g_add(
	struct g_buf *buf,
	const char *format,
	...)
__attribute__((format(printf, 2, 3)));

static void
g_add(
	struct g_buf *buf,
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
	if (buf->length + (size_t)length + 1U > buf->capacity) {
		buf->capacity = buf->capacity == 0U ? 65536U : buf->capacity * 2U;
		while (buf->length + (size_t)length + 1U > buf->capacity)
			buf->capacity *= 2U;
		grown = realloc(buf->data, buf->capacity);
		if (grown == NULL) {
			fake_fail(__FILE__, __LINE__, "golden: out of memory");
			return;
		}
		buf->data = grown;
	}
	memcpy(buf->data + buf->length, line, (size_t)length);
	buf->length += (size_t)length;
	buf->data[buf->length] = '\0';
}

/* Appends bytes that are already text. */
static void
g_append(
	struct g_buf *buf,
	const char *data,
	size_t length)
{
	char *grown;

	if (buf->length + length + 1U > buf->capacity) {
		buf->capacity = buf->capacity == 0U ? 65536U : buf->capacity * 2U;
		while (buf->length + length + 1U > buf->capacity)
			buf->capacity *= 2U;
		grown = realloc(buf->data, buf->capacity);
		if (grown == NULL) {
			fake_fail(__FILE__, __LINE__, "golden: out of memory");
			return;
		}
		buf->data = grown;
	}
	memcpy(buf->data + buf->length, data, length);
	buf->length += length;
	buf->data[buf->length] = '\0';
}

/* Starts a block of lines of one kind. */
static void
g_block_begin(void)
{
	g_block.length = 0;
	g_block_lines = 0;
	if (g_block.data != NULL)
		g_block.data[0] = '\0';
}

static void
g_block_line_added(void)
{
	g_block_lines++;
}

/*
 * Ends the block.  A block of many lines that is the same as an earlier one
 * of the same kind (the codec's patch is written at every attach) is kept as
 * a reference to it, so the record stays small; the comparison is as exact as
 * the hash of the block.
 */
static void
g_block_end(
	const char *kind,
	const char *section)
{
	uint64_t hash;
	size_t index;
	unsigned item;

	if (g_block_lines == 0U)
		return;
	hash = 14695981039346656037ULL;
	for (index = 0; index < g_block.length; index++) {
		hash ^= (unsigned char)g_block.data[index];
		hash *= 1099511628211ULL;
	}
	if (g_block_lines >= G_BLOCK_MIN_LINES) {
		for (item = 0; item < g_seen_count; item++) {
			if (g_seen[item].hash == hash && g_seen[item].length == g_block.length &&
			    strcmp(g_seen[item].kind, kind) == 0) {
				g_add(&g_text, "%s = %s (%u lines)\n", kind, g_seen[item].label, g_block_lines);
				return;
			}
		}
		if (g_seen_count < G_BLOCKS_MAX) {
			snprintf(g_seen[g_seen_count].kind, sizeof(g_seen[0].kind), "%s", kind);
			g_seen[g_seen_count].hash = hash;
			g_seen[g_seen_count].length = g_block.length;
			snprintf(g_seen[g_seen_count].label, sizeof(g_seen[0].label), "%s/%s", g_scene_name, section);
			g_seen_count++;
		}
	}
	g_append(&g_text, g_block.data, g_block.length);
}

void
golden_start(
	const char *path)
{
	pthread_mutex_lock(&g_golden_mutex);
	free(g_regs);
	g_regs = NULL;
	g_reg_count = 0;
	g_reg_capacity = 0;
	g_reg_taken = 0;
	free(g_text.data);
	memset(&g_text, 0, sizeof(g_text));
	g_seen_count = 0;
	g_scene_name[0] = '\0';
	g_sdw_taken = 0;
	g_amp_taken = 0;
	g_log_taken = 0;
	g_expected_path = path;
	pthread_mutex_unlock(&g_golden_mutex);
}

void
golden_scene(
	const char *name)
{
	pthread_mutex_lock(&g_golden_mutex);
	g_reg_count = 0;
	g_reg_taken = 0;
	g_sdw_taken = 0;
	g_amp_taken = 0;
	g_log_taken = 0;
	g_mem_seen_count[0] = 0;
	g_mem_seen_count[1] = 0;
	snprintf(g_scene_name, sizeof(g_scene_name), "%s", name);
	g_add(&g_text, "# %s\n", name);
	pthread_mutex_unlock(&g_golden_mutex);
}

void
golden_reg_write(
	unsigned width,
	uint32_t offset,
	uint32_t value)
{
	struct golden_reg *grown;

	pthread_mutex_lock(&g_golden_mutex);
	if (g_reg_count == g_reg_capacity) {
		g_reg_capacity = g_reg_capacity == 0U ? 1024U : g_reg_capacity * 2U;
		grown = realloc(g_regs, g_reg_capacity * sizeof(*g_regs));
		if (grown == NULL) {
			fake_fail(__FILE__, __LINE__, "golden: out of memory");
			pthread_mutex_unlock(&g_golden_mutex);
			return;
		}
		g_regs = grown;
	}
	g_regs[g_reg_count].width = width;
	g_regs[g_reg_count].offset = offset;
	g_regs[g_reg_count].value = value;
	g_reg_count++;
	pthread_mutex_unlock(&g_golden_mutex);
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

		/* "... in <digits> ms" or "us": the digits are a time. */
		if (begin[from] == ' ' && from >= 2U && begin[from - 1U] == 'n' && begin[from - 2U] == 'i' &&
		    from + 1U < length && isdigit((unsigned char)begin[from + 1U]) != 0) {
			size_t digits;

			digits = from + 1U;
			while (digits < length && isdigit((unsigned char)begin[digits]) != 0)
				digits++;
			if (digits + 3U <= length && begin[digits] == ' ' &&
			    (begin[digits + 1U] == 'm' || begin[digits + 1U] == 'u') && begin[digits + 2U] == 's') {
				line[to++] = 'N';
				from = digits - 1U;
			}
		}
	}
	line[to] = '\0';
	g_add(&g_text, "log %s\n", line);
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

	pthread_mutex_lock(&g_golden_mutex);
	g_add(&g_text, "@ %s\n", name);

	/* The controller's own registers: writes only, in the order they were made. */
	g_block_begin();
	for (index = g_reg_taken; index < g_reg_count; index++) {
		g_add(&g_block, "reg w%u %05x %08x\n", g_regs[index].width, (unsigned)g_regs[index].offset,
		      (unsigned)g_regs[index].value);
		g_block_line_added();
	}
	g_reg_taken = g_reg_count;
	g_block_end("reg", name);

	/* The manager's registers: the writes, not the reads and not the times. */
	count = sdwmodel_trace_count(sdw);
	g_block_begin();
	for (index = g_sdw_taken; index < count; index++) {
		access = sdwmodel_trace_at(sdw, index);
		if (access == NULL || access->write == 0U)
			continue;
		g_add(&g_block, "sdw %u %05x %08x\n", (unsigned)access->space, (unsigned)access->offset,
		      (unsigned)access->value);
		g_block_line_added();
	}
	g_sdw_taken = count;
	g_block_end("sdw", name);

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
		g_add(&g_text, "amp %u %08x %08x\n", spi->accesses[item].amp, (unsigned)spi->accesses[item].address,
			 (unsigned)spi->accesses[item].value);
	}
	g_amp_taken = amp_count;

	/* The amplifiers' memories: the words that were written or changed since the last section. */
	for (item = 0; item < 2U; item++) {
		for (index = 0; index < spi->amp[item].mem_count && index < AMPMODEL_MEM_MAX; index++) {
			if (index < g_mem_seen_count[item] &&
			    g_mem_seen[item][index].address == spi->amp[item].mem[index].address &&
			    g_mem_seen[item][index].value == spi->amp[item].mem[index].value)
				continue;
			g_add(&g_text, "mem %u %08x %08x\n", item, (unsigned)spi->amp[item].mem[index].address,
				   (unsigned)spi->amp[item].mem[index].value);
			g_mem_seen[item][index] = spi->amp[item].mem[index];
		}
		if (spi->amp[item].mem_count < AMPMODEL_MEM_MAX)
			g_mem_seen_count[item] = spi->amp[item].mem_count;
		else
			g_mem_seen_count[item] = AMPMODEL_MEM_MAX;
	}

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
	pthread_mutex_unlock(&g_golden_mutex);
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

	if (g_text.data == NULL || g_expected_path == NULL) {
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
		fwrite(g_text.data, 1, g_text.length, file);
		if (fclose(file) != 0 || rename(scratch, g_expected_path) != 0) {
			fake_fail(__FILE__, __LINE__, "golden: cannot write %s", g_expected_path);
			free(scratch);
			return 1;
		}
		free(scratch);
		fprintf(stderr, "golden: recorded %lu bytes in %s\n", (unsigned long)g_text.length, g_expected_path);
		return 0;
	}

	expected = g_file_read(g_expected_path, &expected_length);
	if (expected == NULL) {
		fake_fail(__FILE__, __LINE__, "golden: cannot read %s (record it with GOLDEN_RECORD=1)", g_expected_path);
		return 1;
	}

	/* Finds the first line that differs. */
	a = expected;
	b = g_text.data;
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
	g_show_lines("actual  ", g_text.data, first, number + 6U);
	free(expected);
	return 1;
}
