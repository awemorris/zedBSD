/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Interrupt table collection, formatting, filtering, sorting, and rendering
 * for lsirq.
 *
 * Separated from main.c so that host tests can exercise sectioning,
 * sorting, threshold filtering, host-message formatting, affinity ranges,
 * control-character escaping, JSON output, and generation retries using a
 * fake interrupt table reader.
 */

#ifndef USERLAND_BASE_LSIRQ_GROUP_H
#define USERLAND_BASE_LSIRQ_GROUP_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include <uapi/system.h>

#include "userland/base/common/lstable.h"

/* Most rows lsirq reads in one pass from the kernel interrupt table. */
#define LSIRQ_ROW_LIMIT			65536U

/* Most times lsirq restarts from index 0 when the generation changes. */
#define LSIRQ_GENERATION_RETRIES	3U

/* Size of a buffer that holds a formatted IRQ, name, or device string. */
#define LSIRQ_TEXT_MAX			256U

/* Size of a buffer that holds a formatted CPU affinity range list. */
#define LSIRQ_AFFINITY_TEXT_MAX		2048U

/* Sort selector representing the default per-section numerical order. */
#define LSIRQ_DEFAULT_SORT		(-1)

/* The columns lsirq knows, in the order they appear in the column table. */
enum lsirq_column {
	LSIRQ_COLUMN_IRQ = 0,
	LSIRQ_COLUMN_TOTAL,
	LSIRQ_COLUMN_NAME,
	LSIRQ_COLUMN_KIND,
	LSIRQ_COLUMN_CTRL,
	LSIRQ_COLUMN_DEVICE,
	LSIRQ_COLUMN_VECTOR,
	LSIRQ_COLUMN_AFFINITY,
	LSIRQ_COLUMN_TRIGGER,
	LSIRQ_COLUMN_POLARITY,
	LSIRQ_COLUMN_WAKE,
	LSIRQ_COLUMN_SHARED,
	LSIRQ_COLUMN_COUNT
};

/*
 * Callback that reads one row of the interrupt table at the given index.
 *
 * Returns 0 on success, ENOENT after the last row, ENOTTY when the kernel
 * does not report interrupts, or another positive errno value on failure.
 */
typedef int (*lsirq_read_fn)(void *context, uint32_t index, struct system_interrupt_info *info);

/*
 * One interrupt row collected from the kernel or a test fixture, paired
 * with its original walk index for deterministic tie-breaking.
 */
struct lsirq_entry {
	struct system_interrupt_info info;
	size_t order_index;
};

/*
 * The dynamic list of collected or filtered interrupt rows, owned by the
 * caller and released with lsirq_data_free.
 */
struct lsirq_table_data {
	struct lsirq_entry *entries;
	size_t count;
	size_t capacity;
	unsigned int retries;
	int generation_unstable;
};

const struct lstable_column *lsirq_columns(void);
int lsirq_find_column(const char *name);
const char *lsirq_section_title(const char *machine, uint32_t kind);
int lsirq_format_irq(const struct system_interrupt_info *info, char *text, size_t size);
int lsirq_format_control(const char *source, size_t source_limit, char *text, size_t size);
int lsirq_format_affinity(const uint64_t *affinity, size_t words, char *text, size_t size);
const char *lsirq_format_trigger(uint32_t trigger);
const char *lsirq_format_polarity(uint32_t polarity);
void lsirq_data_init(struct lsirq_table_data *data);
void lsirq_data_free(struct lsirq_table_data *data);
int lsirq_collect(lsirq_read_fn reader, void *context, struct lsirq_table_data *data);
int lsirq_prepare(const struct lsirq_table_data *source, uint64_t threshold, int sort_column, struct lsirq_table_data *prepared);
int lsirq_configure_table(struct lstable *table, unsigned int format, unsigned int flags, const char *const *select_lists, size_t select_count, int select_all, char *unknown, size_t unknown_size);
int lsirq_render(const struct lsirq_table_data *data, const char *machine, unsigned int format, unsigned int flags, const char *const *select_lists, size_t select_count, int select_all, int flat, FILE *out);

#endif
