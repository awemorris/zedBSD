/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of lsirq's collection, formatting, sectioning, sorting, threshold
 * filtering, JSON output, affinity ranges, generation retries, unnamed rows,
 * and control-character escaping.
 *
 * Usage: lsirq-host-test SCRATCH_DIRECTORY
 */

#include <sys/ioctl.h>

#include "tests/ls-commands/check.h"
#include "userland/base/lsirq/group.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Fake interrupt table fixture for lsirq_collect.
 *
 * When bump_on_pass is non-zero and pass_count < bump_on_pass, row 1 reports
 * a changed generation to force lsirq_collect to restart from index 0.
 */
struct fake_reader_state {
	const struct system_interrupt_info *rows;
	size_t count;
	unsigned int pass_count;
	unsigned int bump_on_pass;
	int forced_error;
};

static struct system_interrupt_info make_row(uint32_t kind, int32_t irq, int32_t parent_irq, uint32_t vector, uint32_t flags, uint64_t count, const char *ctrl, const char *device, const char *name, uint32_t generation);
static int fake_reader(void *context, uint32_t index, struct system_interrupt_info *info);
static int render_to_string(const struct lsirq_table_data *data, const char *machine, unsigned int format, unsigned int flags, const char *const *select_lists, size_t select_count, int select_all, int flat, const char *tmp_path, char *out_buf, size_t out_size);
static void test_sections_and_titles(const char *scratch);
static void test_host_and_unnamed_and_controls(const char *scratch);
static void test_sort_and_threshold(const char *scratch);
static void test_json_pairs_raw(const char *scratch);
static void test_affinity_ranges(void);
static void test_generation_retries_and_errors(void);

/*
 * Runs all lsirq host checks.
 */
int
main(
	int argc,
	char **argv)
{
	/* Requires a scratch directory path in build/tmp. */
	if (argc < 2) {
		fprintf(stderr, "usage: lsirq-host-test DIRECTORY\n");
		return EXIT_FAILURE;
	}

	/* Executes each test group. */
	test_sections_and_titles(argv[1]);
	test_host_and_unnamed_and_controls(argv[1]);
	test_sort_and_threshold(argv[1]);
	test_json_pairs_raw(argv[1]);
	test_affinity_ranges();
	test_generation_retries_and_errors();

	/* Reports check summary. */
	return check_finish("lsirq");
}

/* Builds one zero-initialized system_interrupt_info test record. */
static struct system_interrupt_info
make_row(
	uint32_t kind,
	int32_t irq,
	int32_t parent_irq,
	uint32_t vector,
	uint32_t flags,
	uint64_t count,
	const char *ctrl,
	const char *device,
	const char *name,
	uint32_t generation)
{
	struct system_interrupt_info row;

	memset(&row, 0, sizeof(row));
	row.version = KERN_SYSTEM_INTERRUPT_VERSION;
	row.struct_size = (uint32_t)sizeof(row);
	row.kind = kind;
	row.irq = irq;
	row.parent_irq = parent_irq;
	row.vector = vector;
	row.flags = flags;
	row.count = count;
	row.generation = generation;
	if (ctrl != NULL)
		snprintf(row.controller, sizeof(row.controller), "%s", ctrl);
	if (device != NULL)
		snprintf(row.device, sizeof(row.device), "%s", device);
	if (name != NULL)
		snprintf(row.name, sizeof(row.name), "%s", name);

	return row;
}

/* Simulates KERN_SYSTEM_GET_INTERRUPT walks with optional generation bumps. */
static int
fake_reader(
	void *context,
	uint32_t index,
	struct system_interrupt_info *info)
{
	struct fake_reader_state *state;

	state = (struct fake_reader_state *)context;
	if (state->forced_error != 0)
		return state->forced_error;

	if (index == 0U)
		state->pass_count++;

	if ((size_t)index >= state->count)
		return ENOENT;

	*info = state->rows[index];
	info->index = index;
	if (index > 0U && state->pass_count <= state->bump_on_pass)
		info->generation += state->pass_count;

	return 0;
}

/* Renders table output into a temporary file under scratch and reads it back. */
static int
render_to_string(
	const struct lsirq_table_data *data,
	const char *machine,
	unsigned int format,
	unsigned int flags,
	const char *const *select_lists,
	size_t select_count,
	int select_all,
	int flat,
	const char *tmp_path,
	char *out_buf,
	size_t out_size)
{
	FILE *stream;
	size_t nread;
	int error;

	stream = fopen(tmp_path, "w+");
	if (stream == NULL)
		return errno;

	error = lsirq_render(data,
			     machine,
			     format,
			     flags,
			     select_lists,
			     select_count,
			     select_all,
			     flat,
			     stream);
	if (error != 0) {
		fclose(stream);
		return error;
	}

	rewind(stream);
	nread = fread(out_buf, 1U, out_size - 1U, stream);
	out_buf[nread] = '\0';
	fclose(stream);

	return 0;
}

/* Checks section titles per architecture, section grouping, and default order. */
static void
test_sections_and_titles(
	const char *scratch)
{
	struct system_interrupt_info rows[7];
	struct fake_reader_state state;
	struct lsirq_table_data collected;
	struct lsirq_table_data prepared;
	char path[512];
	char out[4096];
	int error;

	/* Verifies architecture mapping for the LINE section title. */
	CHECK_STRING(lsirq_section_title("x86_64", KERN_SYSTEM_INTERRUPT_LINE), "IO-APIC");
	CHECK_STRING(lsirq_section_title("aarch64", KERN_SYSTEM_INTERRUPT_LINE), "GIC");
	CHECK_STRING(lsirq_section_title("riscv64", KERN_SYSTEM_INTERRUPT_LINE), "PLIC");
	CHECK_STRING(lsirq_section_title("sparcv9", KERN_SYSTEM_INTERRUPT_LINE), "LINE");
	CHECK_STRING(lsirq_section_title(NULL, KERN_SYSTEM_INTERRUPT_LINE), "LINE");
	CHECK_STRING(lsirq_section_title("x86_64", KERN_SYSTEM_INTERRUPT_MSI), "MSI");
	CHECK_STRING(lsirq_section_title("x86_64", KERN_SYSTEM_INTERRUPT_MSIX), "MSI-X");
	CHECK_STRING(lsirq_section_title("x86_64", KERN_SYSTEM_INTERRUPT_MESSAGE), "MESSAGE");
	CHECK_STRING(lsirq_section_title("x86_64", KERN_SYSTEM_INTERRUPT_LOCAL), "LOCAL");

	/* Deliberately supplies rows out of order; MESSAGE is absent so omitted. */
	rows[0] = make_row(KERN_SYSTEM_INTERRUPT_LOCAL, -1, -1, 1U, 0U, 321ULL, "", "", "notify", 7U);
	rows[1] = make_row(KERN_SYSTEM_INTERRUPT_LINE, 9, -1, 0U, 0U, 56ULL, "", "", "acpi", 7U);
	rows[2] = make_row(KERN_SYSTEM_INTERRUPT_MSIX, 65, -1, 0U, 0U, 12345ULL, "", "PCI 0000:01:00.0", "nvme", 7U);
	rows[3] = make_row(KERN_SYSTEM_INTERRUPT_LINE, 1, -1, 0U, 0U, 1234ULL, "", "", "i8042", 7U);
	rows[4] = make_row(KERN_SYSTEM_INTERRUPT_LOCAL, -1, -1, 0U, 0U, 99999ULL, "", "", "tick", 7U);
	rows[5] = make_row(KERN_SYSTEM_INTERRUPT_MSI, -1, 56, 3U, KERN_SYSTEM_INTERRUPT_HOST, 42ULL, "plda", "PCI 0000:02:00.0", "xhci", 7U);
	rows[6] = make_row(KERN_SYSTEM_INTERRUPT_MSI, 64, -1, 0U, 0U, 9876ULL, "", "PCI 0000:00:17.0", "ahci", 7U);

	memset(&state, 0, sizeof(state));
	state.rows = rows;
	state.count = 7U;
	error = lsirq_collect(fake_reader, &state, &collected);
	CHECK_UNSIGNED(error, 0);

	error = lsirq_prepare(&collected, 0ULL, LSIRQ_DEFAULT_SORT, &prepared);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(prepared.count, 7U);

	/* Verifies section order: LINE(1,9), MSI(64, 56.3), MSI-X(65), LOCAL(TICK, IPI). */
	CHECK_UNSIGNED(prepared.entries[0].info.irq, 1);
	CHECK_UNSIGNED(prepared.entries[1].info.irq, 9);
	CHECK_UNSIGNED(prepared.entries[2].info.irq, 64);
	CHECK_UNSIGNED(prepared.entries[3].info.parent_irq, 56);
	CHECK_UNSIGNED(prepared.entries[4].info.irq, 65);
	CHECK_UNSIGNED(prepared.entries[5].info.vector, 0U);
	CHECK_UNSIGNED(prepared.entries[6].info.vector, 1U);

	snprintf(path, sizeof(path), "%s/sections.txt", scratch);
	error = render_to_string(&prepared,
				 "x86_64",
				 LSTABLE_FORMAT_ALIGNED,
				 0U,
				 NULL,
				 0U,
				 0,
				 0,
				 path,
				 out,
				 sizeof(out));
	CHECK_UNSIGNED(error, 0);
	CHECK(strstr(out, "IO-APIC\n") != NULL);
	CHECK(strstr(out, "MSI\n") != NULL);
	CHECK(strstr(out, "MSI-X\n") != NULL);
	CHECK(strstr(out, "LOCAL\n") != NULL);
	CHECK(strstr(out, "MESSAGE\n") == NULL);
	CHECK(strstr(out, "56.3") != NULL);
	CHECK(strstr(out, "TICK") != NULL);
	CHECK(strstr(out, "IPI") != NULL);

	/* Verifies arm64 uses GIC and riscv64 uses PLIC. */
	error = render_to_string(&prepared, "aarch64", LSTABLE_FORMAT_ALIGNED, 0U, NULL, 0U, 0, 0, path, out, sizeof(out));
	CHECK_UNSIGNED(error, 0);
	CHECK(strstr(out, "GIC\n") != NULL);

	error = render_to_string(&prepared, "riscv64", LSTABLE_FORMAT_ALIGNED, 0U, NULL, 0U, 0, 0, path, out, sizeof(out));
	CHECK_UNSIGNED(error, 0);
	CHECK(strstr(out, "PLIC\n") != NULL);

	lsirq_data_free(&prepared);
	lsirq_data_free(&collected);
}

/* Checks host parent.handle, unknown parent -.handle, unnamed "-", and \ooo escaping. */
static void
test_host_and_unnamed_and_controls(
	const char *scratch)
{
	struct system_interrupt_info rows[4];
	struct fake_reader_state state;
	struct lsirq_table_data collected;
	struct lsirq_table_data prepared;
	const char *lists[1];
	char path[512];
	char out[4096];
	char irq_buf[LSIRQ_TEXT_MAX];
	char esc_buf[LSIRQ_TEXT_MAX];
	int error;

	rows[0] = make_row(KERN_SYSTEM_INTERRUPT_LINE, 4, -1, 0U, 0U, 10ULL, "", "dev\t1", "", 1U);
	rows[1] = make_row(KERN_SYSTEM_INTERRUPT_MSI, -1, 56, 3U, KERN_SYSTEM_INTERRUPT_HOST, 20ULL, "plda", "", "foo\nbar\x07\x7f", 1U);
	rows[2] = make_row(KERN_SYSTEM_INTERRUPT_MSI, -1, -1, 7U, KERN_SYSTEM_INTERRUPT_HOST, 30ULL, "brcmstb", "", "", 1U);
	rows[3] = make_row(KERN_SYSTEM_INTERRUPT_MESSAGE, -1, 12, 2U, KERN_SYSTEM_INTERRUPT_HOST, 40ULL, "vmd", "PCI 0000:00:0e.0", "nvme", 1U);

	CHECK_UNSIGNED(lsirq_format_irq(&rows[1], irq_buf, sizeof(irq_buf)), 0);
	CHECK_STRING(irq_buf, "56.3");
	CHECK_UNSIGNED(lsirq_format_irq(&rows[2], irq_buf, sizeof(irq_buf)), 0);
	CHECK_STRING(irq_buf, "-.7");

	CHECK_UNSIGNED(lsirq_format_control("a\nb\x1b\x7f", 16U, esc_buf, sizeof(esc_buf)), 0);
	CHECK_STRING(esc_buf, "a\\012b\\033\\177");

	memset(&state, 0, sizeof(state));
	state.rows = rows;
	state.count = 4U;
	error = lsirq_collect(fake_reader, &state, &collected);
	CHECK_UNSIGNED(error, 0);

	error = lsirq_prepare(&collected, 0ULL, LSIRQ_DEFAULT_SORT, &prepared);
	CHECK_UNSIGNED(error, 0);

	lists[0] = "+CTRL,DEVICE";
	snprintf(path, sizeof(path), "%s/controls.txt", scratch);
	error = render_to_string(&prepared,
				 "riscv64",
				 LSTABLE_FORMAT_ALIGNED,
				 0U,
				 lists,
				 1U,
				 0,
				 0,
				 path,
				 out,
				 sizeof(out));
	CHECK_UNSIGNED(error, 0);
	CHECK(strstr(out, "4    10 -") != NULL);
	CHECK(strstr(out, "dev\\0111") != NULL);
	CHECK(strstr(out, "56.3    20 foo\\012bar\\007\\177") != NULL);
	CHECK(strstr(out, "-.7    30 -") != NULL);
	CHECK(strstr(out, "12.2    40 nvme") != NULL);

	lsirq_data_free(&prepared);
	lsirq_data_free(&collected);
}

/* Checks -t threshold filtering and -s TOTAL flat descending order. */
static void
test_sort_and_threshold(
	const char *scratch)
{
	struct system_interrupt_info rows[4];
	struct fake_reader_state state;
	struct lsirq_table_data collected;
	struct lsirq_table_data prepared;
	char path[512];
	char out[4096];
	int error;

	rows[0] = make_row(KERN_SYSTEM_INTERRUPT_LINE, 1, -1, 0U, 0U, 50ULL, "", "", "i8042", 1U);
	rows[1] = make_row(KERN_SYSTEM_INTERRUPT_MSI, 64, -1, 0U, 0U, 500ULL, "", "", "ahci", 1U);
	rows[2] = make_row(KERN_SYSTEM_INTERRUPT_LOCAL, -1, -1, 0U, 0U, 5000ULL, "", "", "tick", 1U);
	rows[3] = make_row(KERN_SYSTEM_INTERRUPT_LINE, 9, -1, 0U, 0U, 99ULL, "", "", "acpi", 1U);

	memset(&state, 0, sizeof(state));
	state.rows = rows;
	state.count = 4U;
	error = lsirq_collect(fake_reader, &state, &collected);
	CHECK_UNSIGNED(error, 0);

	/* Threshold 100 drops i8042 (50) and acpi (99), leaving ahci (500) and tick (5000). */
	error = lsirq_prepare(&collected, 100ULL, LSIRQ_COLUMN_TOTAL, &prepared);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(prepared.count, 2U);
	CHECK_UNSIGNED(prepared.entries[0].info.count, 5000ULL);
	CHECK_UNSIGNED(prepared.entries[1].info.count, 500ULL);

	snprintf(path, sizeof(path), "%s/sort.txt", scratch);
	error = render_to_string(&prepared,
				 "x86_64",
				 LSTABLE_FORMAT_ALIGNED,
				 0U,
				 NULL,
				 0U,
				 0,
				 1,
				 path,
				 out,
				 sizeof(out));
	CHECK_UNSIGNED(error, 0);
	CHECK(strstr(out, "IO-APIC") == NULL);
	CHECK(strstr(out, "MSI\n") == NULL);
	CHECK(strstr(out, "LOCAL\n") == NULL);
	CHECK(strstr(out, "tick") < strstr(out, "ahci"));

	lsirq_data_free(&prepared);
	lsirq_data_free(&collected);
}

/* Checks -J (root interrupts, flat with kind), -P, -r, and -n. */
static void
test_json_pairs_raw(
	const char *scratch)
{
	struct system_interrupt_info rows[2];
	struct fake_reader_state state;
	struct lsirq_table_data collected;
	struct lsirq_table_data prepared;
	char path[512];
	char out[4096];
	int error;

	rows[0] = make_row(KERN_SYSTEM_INTERRUPT_LINE, 1, -1, 0U, KERN_SYSTEM_INTERRUPT_SHARED | KERN_SYSTEM_INTERRUPT_WAKE, 123ULL, "", "", "kbd", 2U);
	rows[0].affinity[0] = 0x10fULL;
	rows[0].trigger = KERN_SYSTEM_INTERRUPT_TRIGGER_EDGE;
	rows[0].polarity = KERN_SYSTEM_INTERRUPT_POLARITY_HIGH;
	rows[1] = make_row(KERN_SYSTEM_INTERRUPT_MSIX, 65, -1, 2U, 0U, 456ULL, "", "PCI 0000:01:00.0", "nvme", 2U);

	memset(&state, 0, sizeof(state));
	state.rows = rows;
	state.count = 2U;
	error = lsirq_collect(fake_reader, &state, &collected);
	CHECK_UNSIGNED(error, 0);

	error = lsirq_prepare(&collected, 0ULL, LSIRQ_DEFAULT_SORT, &prepared);
	CHECK_UNSIGNED(error, 0);

	/* JSON output: root "interrupts", flat array with "kind". */
	snprintf(path, sizeof(path), "%s/out.json", scratch);
	error = render_to_string(&prepared,
				 "x86_64",
				 LSTABLE_FORMAT_JSON,
				 0U,
				 NULL,
				 0U,
				 0,
				 1,
				 path,
				 out,
				 sizeof(out));
	CHECK_UNSIGNED(error, 0);
	CHECK(strstr(out, "\"interrupts\": [") != NULL);
	CHECK(strstr(out, "\"kind\": \"IO-APIC\"") != NULL);
	CHECK(strstr(out, "\"kind\": \"MSI-X\"") != NULL);
	CHECK(strstr(out, "\"total\": 123") != NULL);

	/* PAIRS output with all columns (-O). */
	snprintf(path, sizeof(path), "%s/out.pairs", scratch);
	error = render_to_string(&prepared,
				 "x86_64",
				 LSTABLE_FORMAT_PAIRS,
				 0U,
				 NULL,
				 0U,
				 1,
				 1,
				 path,
				 out,
				 sizeof(out));
	CHECK_UNSIGNED(error, 0);
	CHECK(strstr(out, "IRQ=\"1\"") != NULL);
	CHECK(strstr(out, "AFFINITY=\"0-3,8\"") != NULL);
	CHECK(strstr(out, "TRIGGER=\"edge\"") != NULL);
	CHECK(strstr(out, "POLARITY=\"high\"") != NULL);
	CHECK(strstr(out, "WAKE=\"1\"") != NULL);
	CHECK(strstr(out, "SHARED=\"1\"") != NULL);

	/* RAW output with no headings (-n). */
	snprintf(path, sizeof(path), "%s/out.raw", scratch);
	error = render_to_string(&prepared,
				 "x86_64",
				 LSTABLE_FORMAT_RAW,
				 LSTABLE_NO_HEADINGS,
				 NULL,
				 0U,
				 0,
				 1,
				 path,
				 out,
				 sizeof(out));
	CHECK_UNSIGNED(error, 0);
	CHECK_STRING(out, "1 123 kbd\n65 456 nvme\n");

	lsirq_data_free(&prepared);
	lsirq_data_free(&collected);
}

/* Checks CPU affinity bitmap formatting into range notation. */
static void
test_affinity_ranges(void)
{
	uint64_t mask[KERN_SYSTEM_INTERRUPT_AFFINITY_WORDS];
	char text[LSIRQ_AFFINITY_TEXT_MAX];
	int error;

	/* All zeros -> "-". */
	memset(mask, 0, sizeof(mask));
	error = lsirq_format_affinity(mask, KERN_SYSTEM_INTERRUPT_AFFINITY_WORDS, text, sizeof(text));
	CHECK_UNSIGNED(error, 0);
	CHECK_STRING(text, "-");

	/* Bits 0..3 and 8 -> "0-3,8". */
	memset(mask, 0, sizeof(mask));
	mask[0] = 0x10fULL;
	error = lsirq_format_affinity(mask, KERN_SYSTEM_INTERRUPT_AFFINITY_WORDS, text, sizeof(text));
	CHECK_UNSIGNED(error, 0);
	CHECK_STRING(text, "0-3,8");

	/* Across 64-bit word boundary (bits 63 and 64) plus CPU 511. */
	memset(mask, 0, sizeof(mask));
	mask[0] = (uint64_t)1U << 63;
	mask[1] = 1ULL;
	mask[7] = (uint64_t)1U << 63;
	error = lsirq_format_affinity(mask, KERN_SYSTEM_INTERRUPT_AFFINITY_WORDS, text, sizeof(text));
	CHECK_UNSIGNED(error, 0);
	CHECK_STRING(text, "63-64,511");
}

/* Checks generation retry limit (3 restarts) and ENOTTY error handling. */
static void
test_generation_retries_and_errors(void)
{
	struct system_interrupt_info rows[2];
	struct fake_reader_state state;
	struct lsirq_table_data collected;
	int error;

	rows[0] = make_row(KERN_SYSTEM_INTERRUPT_LINE, 1, -1, 0U, 0U, 10ULL, "", "", "one", 10U);
	rows[1] = make_row(KERN_SYSTEM_INTERRUPT_LINE, 2, -1, 0U, 0U, 20ULL, "", "", "two", 10U);

	/* Two generation bumps -> succeeds after 2 retries. */
	memset(&state, 0, sizeof(state));
	state.rows = rows;
	state.count = 2U;
	state.bump_on_pass = 2U;
	error = lsirq_collect(fake_reader, &state, &collected);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(collected.retries, 2U);
	CHECK_UNSIGNED(collected.generation_unstable, 0U);
	CHECK_UNSIGNED(collected.count, 2U);
	lsirq_data_free(&collected);

	/* Three generation bumps -> succeeds on 4th pass with retries == 3. */
	memset(&state, 0, sizeof(state));
	state.rows = rows;
	state.count = 2U;
	state.bump_on_pass = 3U;
	error = lsirq_collect(fake_reader, &state, &collected);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(collected.retries, 3U);
	CHECK_UNSIGNED(collected.generation_unstable, 0U);
	CHECK_UNSIGNED(collected.count, 2U);
	lsirq_data_free(&collected);

	/* Four generation bumps -> stops retrying after 3 and returns what was read. */
	memset(&state, 0, sizeof(state));
	state.rows = rows;
	state.count = 2U;
	state.bump_on_pass = 4U;
	error = lsirq_collect(fake_reader, &state, &collected);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(collected.retries, 3U);
	CHECK_UNSIGNED(collected.generation_unstable, 1U);
	CHECK_UNSIGNED(collected.count, 2U);
	lsirq_data_free(&collected);

	/* ENOTTY propagates cleanly for unsupported kernels. */
	memset(&state, 0, sizeof(state));
	state.forced_error = ENOTTY;
	error = lsirq_collect(fake_reader, &state, &collected);
	CHECK_UNSIGNED(error, ENOTTY);
}
