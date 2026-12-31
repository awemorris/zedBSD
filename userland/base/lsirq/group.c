/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Interrupt table collection, formatting, filtering, sorting, and rendering
 * for lsirq.
 */

#include "userland/base/lsirq/group.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Initial capacity when growing the collected row array. */
#define LSIRQ_INITIAL_CAPACITY	32U

/*
 * The columns lsirq offers, shared by every table created in this process.
 */
static const struct lstable_column lsirq_column_defs[LSIRQ_COLUMN_COUNT] = {
	{ "IRQ", "interrupt line, host handle, or local interrupt name", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "TOTAL", "total interrupt deliveries", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "NAME", "interrupt handler name", LSTABLE_COLUMN_DEFAULT },
	{ "KIND", "interrupt kind", 0 },
	{ "CTRL", "interrupt controller or host driver", 0 },
	{ "DEVICE", "device path or address", 0 },
	{ "VECTOR", "MSI, MSI-X, or host message vector", LSTABLE_COLUMN_RIGHT },
	{ "AFFINITY", "effective CPU affinity range list", 0 },
	{ "TRIGGER", "trigger mode (edge, level)", 0 },
	{ "POLARITY", "signal polarity (high, low)", 0 },
	{ "WAKE", "marked as a wake-up interrupt", LSTABLE_COLUMN_RIGHT },
	{ "SHARED", "shared by multiple handlers", LSTABLE_COLUMN_RIGHT }
};

static int lsirq_append_entry(struct lsirq_table_data *data, const struct system_interrupt_info *info, size_t order_index);
static int lsirq_is_host(const struct system_interrupt_info *info);
static unsigned int lsirq_kind_rank(uint32_t kind);
static int lsirq_compare_u32(uint32_t left, uint32_t right);
static int lsirq_compare_i32(int32_t left, int32_t right);
static int lsirq_compare_u64(uint64_t left, uint64_t right);
static int lsirq_compare_default(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_irq(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_total(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_name(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_kind(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_ctrl(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_device(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_vector(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_affinity(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_trigger(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_polarity(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_wake(const void *left_ptr, const void *right_ptr);
static int lsirq_compare_shared(const void *left_ptr, const void *right_ptr);
static int lsirq_fill_row(struct lstable_row *row, const struct system_interrupt_info *info, const char *machine);
static int lsirq_print_slice(const struct lsirq_table_data *data, size_t start, size_t end, const char *machine, unsigned int format, unsigned int flags, const char *const *select_lists, size_t select_count, int select_all, FILE *out);

/*
 * Returns the constant array of column definitions for lsirq.
 */
const struct lstable_column *
lsirq_columns(void)
{
	/* Returns the shared column definitions. */
	return lsirq_column_defs;
}

/*
 * Resolves a column name without regard to case, returning -1 if unknown.
 */
int
lsirq_find_column(
	const char *name)
{
	size_t index;

	/* Rejects a missing or empty column name. */
	if (name == NULL || name[0] == '\0')
		return -1;

	/* Searches the column table case-insensitively. */
	for (index = 0U; index < LSIRQ_COLUMN_COUNT; index++) {
		if (strcasecmp(name, lsirq_column_defs[index].name) == 0)
			return (int)index;
	}

	/* Reports that no column matched. */
	return -1;
}

/*
 * Maps an interrupt kind and uname machine string to a section title.
 */
const char *
lsirq_section_title(
	const char *machine,
	uint32_t kind)
{
	/* Chooses the architecture controller name for numbered LINE rows. */
	if (kind == KERN_SYSTEM_INTERRUPT_LINE) {
		if (machine != NULL) {
			if (strcmp(machine, "x86_64") == 0)
				return "IO-APIC";
			if (strcmp(machine, "aarch64") == 0 || strcmp(machine, "arm64") == 0)
				return "GIC";
			if (strcmp(machine, "riscv64") == 0)
				return "PLIC";
		}
		return "LINE";
	}

	/* Maps the remaining interrupt kinds to fixed section titles. */
	switch (kind) {
	case KERN_SYSTEM_INTERRUPT_MSI:
		return "MSI";
	case KERN_SYSTEM_INTERRUPT_MSIX:
		return "MSI-X";
	case KERN_SYSTEM_INTERRUPT_MESSAGE:
		return "MESSAGE";
	case KERN_SYSTEM_INTERRUPT_LOCAL:
		return "LOCAL";
	default:
		break;
	}

	/* Reports an unrecognized kind safely. */
	return "UNKNOWN";
}

/*
 * Formats the IRQ cell for numbered lines, host messages, and local IRQs.
 */
int
lsirq_format_irq(
	const struct system_interrupt_info *info,
	char *text,
	size_t size)
{
	int written;

	/* Validates output buffer parameters. */
	if (info == NULL || text == NULL || size == 0U)
		return EINVAL;

	/* Formats per-CPU local interrupt rows by their local kind. */
	if (info->kind == KERN_SYSTEM_INTERRUPT_LOCAL) {
		if (info->vector == 0U)
			written = snprintf(text, size, "TICK");
		else if (info->vector == 1U)
			written = snprintf(text, size, "IPI");
		else
			written = snprintf(text, size, "LOCAL.%u", info->vector);
	} else if (lsirq_is_host(info) != 0) {
		/* Host-owned messages show parent.handle, or -.handle without a parent. */
		if (info->parent_irq >= 0) {
			written = snprintf(text,
					   size,
					   "%d.%u",
					   (int)info->parent_irq,
					   info->vector);
		} else {
			written = snprintf(text, size, "-.%u", info->vector);
		}
	} else {
		/* Regular numbered lines, MSIs, and MSI-Xs show their kernel IRQ. */
		written = snprintf(text, size, "%d", (int)info->irq);
	}

	/* Reports buffer truncation as ENOBUFS. */
	if (written < 0 || (size_t)written >= size) {
		text[0] = '\0';
		return ENOBUFS;
	}

	/* Succeeded: the formatted IRQ string is in text. */
	return 0;
}

/*
 * Copies a fixed-width text field, escaping control characters as \ooo.
 */
int
lsirq_format_control(
	const char *source,
	size_t source_limit,
	char *text,
	size_t size)
{
	size_t src_pos;
	size_t dst_pos;
	unsigned int byte;

	/* Validates output buffer parameters. */
	if (text == NULL || size == 0U)
		return EINVAL;

	/* Treats a NULL source pointer as empty text. */
	if (source == NULL) {
		text[0] = '\0';
		return 0;
	}

	/* Copies each byte up to NUL or source_limit, escaping control bytes. */
	dst_pos = 0U;
	for (src_pos = 0U; src_pos < source_limit && source[src_pos] != '\0'; src_pos++) {
		byte = (unsigned char)source[src_pos];
		if (byte < 0x20U || byte == 0x7fU) {
			if (dst_pos + 4U >= size) {
				text[0] = '\0';
				return ENOBUFS;
			}
			snprintf(text + dst_pos, size - dst_pos, "\\%03o", byte);
			dst_pos += 4U;
		} else {
			if (dst_pos + 1U >= size) {
				text[0] = '\0';
				return ENOBUFS;
			}
			text[dst_pos] = (char)byte;
			dst_pos++;
		}
	}

	/* Terminates the escaped output string. */
	text[dst_pos] = '\0';

	/* Succeeded: the escaped string fits in text. */
	return 0;
}

/*
 * Formats an affinity bitmask into a compact CPU range list such as 0-3,8.
 */
int
lsirq_format_affinity(
	const uint64_t *affinity,
	size_t words,
	char *text,
	size_t size)
{
	size_t total_bits;
	size_t bit;
	size_t range_start;
	size_t range_end;
	size_t pos;
	int in_range;
	int has_any;
	int written;
	int is_set;

	/* Validates output buffer parameters. */
	if (affinity == NULL || text == NULL || size == 0U)
		return EINVAL;

	/* Walks the bitmap to group consecutive set CPUs into closed intervals. */
	total_bits = words * 64U;
	pos = 0U;
	in_range = 0;
	has_any = 0;
	range_start = 0U;
	range_end = 0U;
	for (bit = 0U; bit <= total_bits; bit++) {
		is_set = 0;
		if (bit < total_bits) {
			if ((affinity[bit / 64U] & ((uint64_t)1U << (bit % 64U))) != 0U)
				is_set = 1;
		}

		if (is_set != 0) {
			if (in_range == 0) {
				range_start = bit;
				range_end = bit;
				in_range = 1;
			} else {
				range_end = bit;
			}
		} else if (in_range != 0) {
			if (has_any != 0) {
				if (pos + 1U >= size) {
					text[0] = '\0';
					return ENOBUFS;
				}
				text[pos] = ',';
				pos++;
			}
			if (range_start == range_end) {
				written = snprintf(text + pos,
						   size - pos,
						   "%zu",
						   range_start);
			} else {
				written = snprintf(text + pos,
						   size - pos,
						   "%zu-%zu",
						   range_start,
						   range_end);
			}
			if (written < 0 || (size_t)written >= size - pos) {
				text[0] = '\0';
				return ENOBUFS;
			}
			pos += (size_t)written;
			has_any = 1;
			in_range = 0;
		}
	}

	/* Reports "-" when no CPU bit is set (unknown affinity). */
	if (has_any == 0) {
		if (size < 2U) {
			text[0] = '\0';
			return ENOBUFS;
		}
		text[0] = '-';
		text[1] = '\0';

		/* Succeeded: unknown affinity is formatted as "-". */
		return 0;
	}

	/* Terminates the non-empty range string. */
	text[pos] = '\0';

	/* Succeeded: the affinity range list is formatted. */
	return 0;
}

/*
 * Maps a kernel trigger constant to its display name.
 */
const char *
lsirq_format_trigger(
	uint32_t trigger)
{
	/* Translates known trigger modes; unknown modes display as "-". */
	switch (trigger) {
	case KERN_SYSTEM_INTERRUPT_TRIGGER_EDGE:
		return "edge";
	case KERN_SYSTEM_INTERRUPT_TRIGGER_LEVEL:
		return "level";
	default:
		break;
	}

	/* Unknown or unset trigger mode. */
	return "-";
}

/*
 * Maps a kernel polarity constant to its display name.
 */
const char *
lsirq_format_polarity(
	uint32_t polarity)
{
	/* Translates known polarities; unknown polarities display as "-". */
	switch (polarity) {
	case KERN_SYSTEM_INTERRUPT_POLARITY_HIGH:
		return "high";
	case KERN_SYSTEM_INTERRUPT_POLARITY_LOW:
		return "low";
	default:
		break;
	}

	/* Unknown or unset polarity. */
	return "-";
}

/*
 * Initializes an empty interrupt table container.
 */
void
lsirq_data_init(
	struct lsirq_table_data *data)
{
	/* Clears every field so lsirq_data_free is always safe. */
	data->entries = NULL;
	data->count = 0U;
	data->capacity = 0U;
	data->retries = 0U;
	data->generation_unstable = 0;
}

/*
 * Releases all memory held by an interrupt table container.
 */
void
lsirq_data_free(
	struct lsirq_table_data *data)
{
	/* Accepts NULL so cleanup paths remain uniform. */
	if (data == NULL)
		return;

	/* Frees the row array and resets the container. */
	free(data->entries);
	lsirq_data_init(data);
}

/*
 * Collects all interrupt rows from reader, restarting up to three times if
 * the generation counter changes mid-walk.
 */
int
lsirq_collect(
	lsirq_read_fn reader,
	void *context,
	struct lsirq_table_data *data)
{
	struct system_interrupt_info info;
	uint32_t index;
	uint32_t expected_generation;
	unsigned int retries;
	int restarted;
	int error;

	/* Validates caller inputs. */
	if (reader == NULL || data == NULL)
		return EINVAL;

	/* Initializes the output container before the first pass. */
	lsirq_data_init(data);
	retries = 0U;
	data->generation_unstable = 0;

	/* Reads passes from index 0 until stable, or until retries run out. */
	for (;;) {
		data->count = 0U;
		expected_generation = 0U;
		restarted = 0;

		/* Walks index 0..LSIRQ_ROW_LIMIT-1 until ENOENT. */
		for (index = 0U; index < LSIRQ_ROW_LIMIT; index++) {
			memset(&info, 0, sizeof(info));
			info.version = KERN_SYSTEM_INTERRUPT_VERSION;
			info.struct_size = (uint32_t)sizeof(info);
			info.index = index;

			error = reader(context, index, &info);
			if (error == ENOENT)
				break;
			if (error != 0) {
				lsirq_data_free(data);
				return error;
			}

			/* Stamps the pass generation on row 0 and checks subsequent rows. */
			if (index == 0U) {
				expected_generation = info.generation;
			} else if (info.generation != expected_generation) {
				if (retries < LSIRQ_GENERATION_RETRIES) {
					retries++;
					restarted = 1;
					break;
				}
				data->generation_unstable = 1;
			}

			/* Appends the read entry to the pass list. */
			error = lsirq_append_entry(data, &info, (size_t)index);
			if (error != 0) {
				lsirq_data_free(data);
				return error;
			}
		}

		/* Finishes once a pass ends without restarting. */
		if (restarted == 0)
			break;
	}

	/* Records how many restarts were needed. */
	data->retries = retries;

	/* Succeeded: data holds the collected interrupt rows. */
	return 0;
}

/*
 * Filters source rows by threshold and sorts them into prepared according
 * to sort_column (or LSIRQ_DEFAULT_SORT for per-section numerical order).
 */
int
lsirq_prepare(
	const struct lsirq_table_data *source,
	uint64_t threshold,
	int sort_column,
	struct lsirq_table_data *prepared)
{
	size_t index;
	int error;

	/* Validates caller inputs. */
	if (source == NULL || prepared == NULL)
		return EINVAL;

	/* Copies entries that meet the threshold into the prepared list. */
	lsirq_data_init(prepared);
	prepared->retries = source->retries;
	prepared->generation_unstable = source->generation_unstable;
	for (index = 0U; index < source->count; index++) {
		if (source->entries[index].info.count < threshold)
			continue;
		error = lsirq_append_entry(prepared,
					   &source->entries[index].info,
					   source->entries[index].order_index);
		if (error != 0) {
			lsirq_data_free(prepared);
			return error;
		}
	}

	/* Nothing left to sort when fewer than two entries remain. */
	if (prepared->count < 2U)
		return 0;

	/* Sorts according to the requested column or the default section order. */
	switch (sort_column) {
	case LSIRQ_DEFAULT_SORT:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_default);
		break;
	case LSIRQ_COLUMN_IRQ:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_irq);
		break;
	case LSIRQ_COLUMN_TOTAL:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_total);
		break;
	case LSIRQ_COLUMN_NAME:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_name);
		break;
	case LSIRQ_COLUMN_KIND:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_kind);
		break;
	case LSIRQ_COLUMN_CTRL:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_ctrl);
		break;
	case LSIRQ_COLUMN_DEVICE:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_device);
		break;
	case LSIRQ_COLUMN_VECTOR:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_vector);
		break;
	case LSIRQ_COLUMN_AFFINITY:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_affinity);
		break;
	case LSIRQ_COLUMN_TRIGGER:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_trigger);
		break;
	case LSIRQ_COLUMN_POLARITY:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_polarity);
		break;
	case LSIRQ_COLUMN_WAKE:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_wake);
		break;
	case LSIRQ_COLUMN_SHARED:
		qsort(prepared->entries,
		      prepared->count,
		      sizeof(*prepared->entries),
		      lsirq_compare_shared);
		break;
	default:
		lsirq_data_free(prepared);
		return EINVAL;
	}

	/* Succeeded: prepared holds the filtered and sorted entries. */
	return 0;
}

/*
 * Configures column selection and output formatting on an lstable instance.
 *
 * In JSON mode, KIND is appended when not already shown unless the caller
 * explicitly replaced the default columns without a leading '+'.
 */
int
lsirq_configure_table(
	struct lstable *table,
	unsigned int format,
	unsigned int flags,
	const char *const *select_lists,
	size_t select_count,
	int select_all,
	char *unknown,
	size_t unknown_size)
{
	size_t index;
	int replaced_columns;
	int error;

	/* Validates the table pointer. */
	if (table == NULL)
		return EINVAL;

	/* Applies -O or the sequence of -o column lists. */
	replaced_columns = 0;
	if (select_all != 0) {
		error = lstable_select_all(table);
		if (error != 0)
			return error;
	} else {
		for (index = 0U; index < select_count; index++) {
			if (select_lists[index][0] != '+')
				replaced_columns = 1;
			error = lstable_select(table,
					       select_lists[index],
					       unknown,
					       unknown_size);
			if (error != 0)
				return error;
		}
	}

	/* Ensures flat JSON arrays include KIND unless explicitly replaced. */
	if (format == LSTABLE_FORMAT_JSON &&
	    select_all == 0 &&
	    replaced_columns == 0 &&
	    lstable_column_shown(table, LSIRQ_COLUMN_KIND) == 0) {
		error = lstable_select(table, "+KIND", NULL, 0U);
		if (error != 0)
			return error;
	}

	/* Applies the output format and flags. */
	error = lstable_set_format(table, format, flags);
	if (error != 0)
		return error;

	/* Succeeded: the table is ready for rows. */
	return 0;
}

/*
 * Renders the prepared interrupt rows to out, either as one flat table or as
 * per-kind sections in aligned mode.
 */
int
lsirq_render(
	const struct lsirq_table_data *data,
	const char *machine,
	unsigned int format,
	unsigned int flags,
	const char *const *select_lists,
	size_t select_count,
	int select_all,
	int flat,
	FILE *out)
{
	size_t start;
	size_t end;
	uint32_t kind;
	const char *title;
	int written;
	int error;

	/* Validates caller inputs. */
	if (data == NULL || out == NULL)
		return EINVAL;

	/* Uses one flat table for JSON, PAIRS, RAW, or explicit -s sorting. */
	if (flat != 0 || format != LSTABLE_FORMAT_ALIGNED) {
		error = lsirq_print_slice(data,
					  0U,
					  data->count,
					  machine,
					  format,
					  flags,
					  select_lists,
					  select_count,
					  select_all,
					  out);
		if (error != 0)
			return error;

		/* Succeeded: the flat table is written. */
		return 0;
	}

	/* Prints one titled section per contiguous run of the same kind. */
	start = 0U;
	while (start < data->count) {
		kind = data->entries[start].info.kind;
		end = start + 1U;
		while (end < data->count && data->entries[end].info.kind == kind)
			end++;

		title = lsirq_section_title(machine, kind);
		written = fprintf(out, "%s\n", title);
		if (written < 0)
			return EIO;

		error = lsirq_print_slice(data,
					  start,
					  end,
					  machine,
					  format,
					  flags,
					  select_lists,
					  select_count,
					  select_all,
					  out);
		if (error != 0)
			return error;

		start = end;
	}

	/* Flushes any buffered section headings. */
	error = fflush(out);
	if (error != 0)
		return EIO;

	/* Succeeded: all sections are written. */
	return 0;
}

/* Appends one interrupt row to a dynamic table container. */
static int
lsirq_append_entry(
	struct lsirq_table_data *data,
	const struct system_interrupt_info *info,
	size_t order_index)
{
	struct lsirq_entry *grown;
	size_t new_capacity;

	/* Grows the array when full. */
	if (data->count == data->capacity) {
		if (data->capacity == 0U)
			new_capacity = LSIRQ_INITIAL_CAPACITY;
		else
			new_capacity = data->capacity * 2U;

		if (new_capacity > SIZE_MAX / sizeof(*grown))
			return ENOMEM;

		grown = realloc(data->entries, new_capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		data->entries = grown;
		data->capacity = new_capacity;
	}

	/* Stores the entry copy and its original order index. */
	data->entries[data->count].info = *info;
	data->entries[data->count].order_index = order_index;
	data->count++;

	/* Succeeded: entry appended. */
	return 0;
}

/* Tells whether an entry is a host-owned message interrupt. */
static int
lsirq_is_host(
	const struct system_interrupt_info *info)
{
	/* LOCAL rows use irq == -1 for per-CPU counters, not host messages. */
	if (info->kind == KERN_SYSTEM_INTERRUPT_LOCAL)
		return 0;

	/* Checks the HOST flag or a negative kernel IRQ number. */
	if ((info->flags & KERN_SYSTEM_INTERRUPT_HOST) != 0U || info->irq < 0)
		return 1;

	/* Not a host-owned message interrupt. */
	return 0;
}

/* Maps interrupt kind to the canonical section display order. */
static unsigned int
lsirq_kind_rank(
	uint32_t kind)
{
	/* Orders LINE, MSI, MSI-X, MESSAGE, LOCAL, then unknown kinds. */
	switch (kind) {
	case KERN_SYSTEM_INTERRUPT_LINE:
		return 1U;
	case KERN_SYSTEM_INTERRUPT_MSI:
		return 2U;
	case KERN_SYSTEM_INTERRUPT_MSIX:
		return 3U;
	case KERN_SYSTEM_INTERRUPT_MESSAGE:
		return 4U;
	case KERN_SYSTEM_INTERRUPT_LOCAL:
		return 5U;
	default:
		break;
	}

	/* Unknown kinds sort last. */
	return 6U;
}

/* Orders two unsigned 32-bit values ascending. */
static int
lsirq_compare_u32(
	uint32_t left,
	uint32_t right)
{
	if (left < right)
		return -1;
	if (left > right)
		return 1;

	return 0;
}

/* Orders two signed 32-bit values ascending. */
static int
lsirq_compare_i32(
	int32_t left,
	int32_t right)
{
	if (left < right)
		return -1;
	if (left > right)
		return 1;

	return 0;
}

/* Orders two unsigned 64-bit values ascending. */
static int
lsirq_compare_u64(
	uint64_t left,
	uint64_t right)
{
	if (left < right)
		return -1;
	if (left > right)
		return 1;

	return 0;
}

/* Orders entries by section kind, then numerical IRQ/parent/vector order. */
static int
lsirq_compare_default(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	unsigned int left_rank;
	unsigned int right_rank;
	int left_host;
	int right_host;
	int left_unknown_parent;
	int right_unknown_parent;
	int cmp;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	/* Groups by canonical kind rank first, then exact kind code. */
	left_rank = lsirq_kind_rank(left->info.kind);
	right_rank = lsirq_kind_rank(right->info.kind);
	if (left_rank != right_rank)
		return left_rank < right_rank ? -1 : 1;

	cmp = lsirq_compare_u32(left->info.kind, right->info.kind);
	if (cmp != 0)
		return cmp;

	/* LOCAL rows order by vector (TICK before IPI). */
	if (left->info.kind == KERN_SYSTEM_INTERRUPT_LOCAL) {
		cmp = lsirq_compare_u32(left->info.vector, right->info.vector);
		if (cmp != 0)
			return cmp;
	} else {
		/* Numbered IRQs come before host-owned messages in the same section. */
		left_host = lsirq_is_host(&left->info);
		right_host = lsirq_is_host(&right->info);
		if (left_host != right_host)
			return left_host < right_host ? -1 : 1;

		if (left_host == 0) {
			cmp = lsirq_compare_i32(left->info.irq, right->info.irq);
			if (cmp != 0)
				return cmp;
		} else {
			/* Host messages with known parent precede unknown parent "-". */
			left_unknown_parent = left->info.parent_irq < 0 ? 1 : 0;
			right_unknown_parent = right->info.parent_irq < 0 ? 1 : 0;
			if (left_unknown_parent != right_unknown_parent)
				return left_unknown_parent < right_unknown_parent ? -1 : 1;

			cmp = lsirq_compare_i32(left->info.parent_irq, right->info.parent_irq);
			if (cmp != 0)
				return cmp;
		}

		cmp = lsirq_compare_u32(left->info.vector, right->info.vector);
		if (cmp != 0)
			return cmp;
	}

	/* Tie-breaks deterministically by original walk order. */
	if (left->order_index < right->order_index)
		return -1;
	if (left->order_index > right->order_index)
		return 1;

	return 0;
}

/* Orders entries by IRQ key across all kinds. */
static int
lsirq_compare_irq(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	int left_group;
	int right_group;
	int cmp;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	/* Classifies numbered IRQs (0), parented host (1), unparented host (2), LOCAL (3). */
	if (left->info.kind == KERN_SYSTEM_INTERRUPT_LOCAL)
		left_group = 3;
	else if (lsirq_is_host(&left->info) == 0)
		left_group = 0;
	else if (left->info.parent_irq >= 0)
		left_group = 1;
	else
		left_group = 2;

	if (right->info.kind == KERN_SYSTEM_INTERRUPT_LOCAL)
		right_group = 3;
	else if (lsirq_is_host(&right->info) == 0)
		right_group = 0;
	else if (right->info.parent_irq >= 0)
		right_group = 1;
	else
		right_group = 2;

	if (left_group != right_group)
		return left_group < right_group ? -1 : 1;

	if (left_group == 0) {
		cmp = lsirq_compare_i32(left->info.irq, right->info.irq);
		if (cmp != 0)
			return cmp;
	} else if (left_group == 1) {
		cmp = lsirq_compare_i32(left->info.parent_irq, right->info.parent_irq);
		if (cmp != 0)
			return cmp;
	}

	cmp = lsirq_compare_u32(left->info.vector, right->info.vector);
	if (cmp != 0)
		return cmp;

	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Orders entries descending by total deliveries. */
static int
lsirq_compare_total(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	int cmp;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	/* Larger counts sort first. */
	cmp = lsirq_compare_u64(right->info.count, left->info.count);
	if (cmp != 0)
		return cmp;

	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Orders entries ascending by formatted NAME. */
static int
lsirq_compare_name(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	char left_text[LSIRQ_TEXT_MAX];
	char right_text[LSIRQ_TEXT_MAX];
	int cmp;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	if (left->info.name[0] == '\0')
		snprintf(left_text, sizeof(left_text), "-");
	else
		(void)lsirq_format_control(left->info.name, sizeof(left->info.name), left_text, sizeof(left_text));

	if (right->info.name[0] == '\0')
		snprintf(right_text, sizeof(right_text), "-");
	else
		(void)lsirq_format_control(right->info.name, sizeof(right->info.name), right_text, sizeof(right_text));

	cmp = strcmp(left_text, right_text);
	if (cmp != 0)
		return cmp;

	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Orders entries ascending by kind rank. */
static int
lsirq_compare_kind(
	const void *left_ptr,
	const void *right_ptr)
{
	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Orders entries ascending by formatted CTRL. */
static int
lsirq_compare_ctrl(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	char left_text[LSIRQ_TEXT_MAX];
	char right_text[LSIRQ_TEXT_MAX];
	int cmp;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	if (left->info.controller[0] == '\0')
		snprintf(left_text, sizeof(left_text), "-");
	else
		(void)lsirq_format_control(left->info.controller, sizeof(left->info.controller), left_text, sizeof(left_text));

	if (right->info.controller[0] == '\0')
		snprintf(right_text, sizeof(right_text), "-");
	else
		(void)lsirq_format_control(right->info.controller, sizeof(right->info.controller), right_text, sizeof(right_text));

	cmp = strcmp(left_text, right_text);
	if (cmp != 0)
		return cmp;

	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Orders entries ascending by formatted DEVICE. */
static int
lsirq_compare_device(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	char left_text[LSIRQ_TEXT_MAX];
	char right_text[LSIRQ_TEXT_MAX];
	int cmp;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	if (left->info.device[0] == '\0')
		snprintf(left_text, sizeof(left_text), "-");
	else
		(void)lsirq_format_control(left->info.device, sizeof(left->info.device), left_text, sizeof(left_text));

	if (right->info.device[0] == '\0')
		snprintf(right_text, sizeof(right_text), "-");
	else
		(void)lsirq_format_control(right->info.device, sizeof(right->info.device), right_text, sizeof(right_text));

	cmp = strcmp(left_text, right_text);
	if (cmp != 0)
		return cmp;

	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Orders entries ascending by vector. */
static int
lsirq_compare_vector(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	int cmp;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	cmp = lsirq_compare_u32(left->info.vector, right->info.vector);
	if (cmp != 0)
		return cmp;

	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Orders entries ascending by formatted AFFINITY. */
static int
lsirq_compare_affinity(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	char left_text[LSIRQ_AFFINITY_TEXT_MAX];
	char right_text[LSIRQ_AFFINITY_TEXT_MAX];
	int cmp;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	(void)lsirq_format_affinity(left->info.affinity, KERN_SYSTEM_INTERRUPT_AFFINITY_WORDS, left_text, sizeof(left_text));
	(void)lsirq_format_affinity(right->info.affinity, KERN_SYSTEM_INTERRUPT_AFFINITY_WORDS, right_text, sizeof(right_text));

	cmp = strcmp(left_text, right_text);
	if (cmp != 0)
		return cmp;

	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Orders entries ascending by trigger mode text. */
static int
lsirq_compare_trigger(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	int cmp;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	cmp = strcmp(lsirq_format_trigger(left->info.trigger),
		     lsirq_format_trigger(right->info.trigger));
	if (cmp != 0)
		return cmp;

	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Orders entries ascending by polarity text. */
static int
lsirq_compare_polarity(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	int cmp;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	cmp = strcmp(lsirq_format_polarity(left->info.polarity),
		     lsirq_format_polarity(right->info.polarity));
	if (cmp != 0)
		return cmp;

	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Orders wake-capable entries before non-wake entries. */
static int
lsirq_compare_wake(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	int left_wake;
	int right_wake;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	left_wake = (left->info.flags & KERN_SYSTEM_INTERRUPT_WAKE) != 0U ? 1 : 0;
	right_wake = (right->info.flags & KERN_SYSTEM_INTERRUPT_WAKE) != 0U ? 1 : 0;
	if (left_wake != right_wake)
		return right_wake - left_wake;

	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Orders shared entries before unshared entries. */
static int
lsirq_compare_shared(
	const void *left_ptr,
	const void *right_ptr)
{
	const struct lsirq_entry *left;
	const struct lsirq_entry *right;
	int left_shared;
	int right_shared;

	left = (const struct lsirq_entry *)left_ptr;
	right = (const struct lsirq_entry *)right_ptr;

	left_shared = (left->info.flags & KERN_SYSTEM_INTERRUPT_SHARED) != 0U ? 1 : 0;
	right_shared = (right->info.flags & KERN_SYSTEM_INTERRUPT_SHARED) != 0U ? 1 : 0;
	if (left_shared != right_shared)
		return right_shared - left_shared;

	return lsirq_compare_default(left_ptr, right_ptr);
}

/* Populates every cell of one lstable row from an interrupt entry. */
static int
lsirq_fill_row(
	struct lstable_row *row,
	const struct system_interrupt_info *info,
	const char *machine)
{
	char irq_text[LSIRQ_TEXT_MAX];
	char name_text[LSIRQ_TEXT_MAX];
	char ctrl_text[LSIRQ_TEXT_MAX];
	char device_text[LSIRQ_TEXT_MAX];
	char affinity_text[LSIRQ_AFFINITY_TEXT_MAX];
	int error;

	/* Formats and sets the IRQ identifier cell. */
	error = lsirq_format_irq(info, irq_text, sizeof(irq_text));
	if (error != 0)
		return error;

	error = lstable_set_text(row, LSIRQ_COLUMN_IRQ, irq_text);
	if (error != 0)
		return error;

	/* Sets the total delivery count. */
	error = lstable_set_number(row, LSIRQ_COLUMN_TOTAL, info->count);
	if (error != 0)
		return error;

	/* Formats NAME, using "-" when unnamed and escaping control bytes. */
	if (info->name[0] == '\0') {
		snprintf(name_text, sizeof(name_text), "-");
	} else {
		error = lsirq_format_control(info->name,
					     sizeof(info->name),
					     name_text,
					     sizeof(name_text));
		if (error != 0)
			return error;
	}

	error = lstable_set_text(row, LSIRQ_COLUMN_NAME, name_text);
	if (error != 0)
		return error;

	/* Sets the kind string matching the section heading. */
	error = lstable_set_text(row, LSIRQ_COLUMN_KIND, lsirq_section_title(machine, info->kind));
	if (error != 0)
		return error;

	/* Sets CTRL, using "-" when no host controller driver is named. */
	if (info->controller[0] == '\0') {
		snprintf(ctrl_text, sizeof(ctrl_text), "-");
	} else {
		error = lsirq_format_control(info->controller,
					     sizeof(info->controller),
					     ctrl_text,
					     sizeof(ctrl_text));
		if (error != 0)
			return error;
	}

	error = lstable_set_text(row, LSIRQ_COLUMN_CTRL, ctrl_text);
	if (error != 0)
		return error;

	/* Formats DEVICE, using "-" when absent and escaping control bytes. */
	if (info->device[0] == '\0') {
		snprintf(device_text, sizeof(device_text), "-");
	} else {
		error = lsirq_format_control(info->device,
					     sizeof(info->device),
					     device_text,
					     sizeof(device_text));
		if (error != 0)
			return error;
	}

	error = lstable_set_text(row, LSIRQ_COLUMN_DEVICE, device_text);
	if (error != 0)
		return error;

	/* Sets the vector / handle number. */
	error = lstable_set_number(row, LSIRQ_COLUMN_VECTOR, info->vector);
	if (error != 0)
		return error;

	/* Formats the CPU affinity bitmap as compact ranges. */
	error = lsirq_format_affinity(info->affinity,
				      KERN_SYSTEM_INTERRUPT_AFFINITY_WORDS,
				      affinity_text,
				      sizeof(affinity_text));
	if (error != 0)
		return error;

	error = lstable_set_text(row, LSIRQ_COLUMN_AFFINITY, affinity_text);
	if (error != 0)
		return error;

	/* Sets TRIGGER and POLARITY text. */
	error = lstable_set_text(row, LSIRQ_COLUMN_TRIGGER, lsirq_format_trigger(info->trigger));
	if (error != 0)
		return error;

	error = lstable_set_text(row, LSIRQ_COLUMN_POLARITY, lsirq_format_polarity(info->polarity));
	if (error != 0)
		return error;

	/* Sets WAKE and SHARED truth flags. */
	error = lstable_set_bool(row,
				 LSIRQ_COLUMN_WAKE,
				 (info->flags & KERN_SYSTEM_INTERRUPT_WAKE) != 0U);
	if (error != 0)
		return error;

	error = lstable_set_bool(row,
				 LSIRQ_COLUMN_SHARED,
				 (info->flags & KERN_SYSTEM_INTERRUPT_SHARED) != 0U);
	if (error != 0)
		return error;

	/* Succeeded: every cell of the row is populated. */
	return 0;
}

/* Builds and prints one lstable covering rows [start, end). */
static int
lsirq_print_slice(
	const struct lsirq_table_data *data,
	size_t start,
	size_t end,
	const char *machine,
	unsigned int format,
	unsigned int flags,
	const char *const *select_lists,
	size_t select_count,
	int select_all,
	FILE *out)
{
	struct lstable *table;
	struct lstable_row *row;
	size_t index;
	int error;

	/* Creates an lstable with the JSON root name "interrupts". */
	table = lstable_create(lsirq_column_defs, LSIRQ_COLUMN_COUNT, "interrupts");
	if (table == NULL)
		return ENOMEM;

	/* Applies column selection and format flags. */
	error = lsirq_configure_table(table,
				      format,
				      flags,
				      select_lists,
				      select_count,
				      select_all,
				      NULL,
				      0U);
	if (error != 0) {
		lstable_destroy(table);
		return error;
	}

	/* Adds and fills each row in [start, end). */
	for (index = start; index < end; index++) {
		row = lstable_add_row(table, NULL);
		if (row == NULL) {
			error = errno != 0 ? errno : ENOMEM;
			lstable_destroy(table);
			return error;
		}

		error = lsirq_fill_row(row, &data->entries[index].info, machine);
		if (error != 0) {
			lstable_destroy(table);
			return error;
		}
	}

	/* Prints the table and frees it. */
	error = lstable_print(table, out);
	lstable_destroy(table);
	if (error != 0)
		return error;

	/* Succeeded: the slice is printed. */
	return 0;
}
