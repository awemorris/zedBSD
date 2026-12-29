/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for kern_swap_boot_prepare() in src/kern/vm/swap-control.c
 * (BUG-877): a swap source that cannot be used is left out with one log
 * line and the others still count, instead of the whole boot stopping.
 *
 * clang -std=c11 -O1 -g -Wall -Wextra -Werror -ffunction-sections \
 *    -fdata-sections -Iinclude -Isrc -I. -DHAL_ARCH_AMD64 -DHAL_BOARD_PCAT \
 *    -DKERN_USER_ABI_LP64 -DO_EXEC=0x0003 -D_POSIX_C_SOURCE=200809L \
 *    -include time.h -fsanitize=address,undefined \
 *    tests/swap-boot-prepare-host-test.c -Wl,--gc-sections -o <out> && <out>
 */

#include "../src/kern/vm/swap-control.c"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/* What a fixture disk's first page holds. */
enum fixture_kind {
	FIXTURE_GOOD,
	FIXTURE_NO_HEADER,
	FIXTURE_BAD_HEADER,
	FIXTURE_BUSY
};

struct fixture_disk {
	const char *name;
	enum fixture_kind kind;
};

static struct fixture_disk disk_a = { "A", FIXTURE_GOOD };
static struct fixture_disk disk_b = { "B", FIXTURE_GOOD };
static struct fixture_disk disk_c = { "C", FIXTURE_NO_HEADER };
static struct fixture_disk disk_d = { "D", FIXTURE_BAD_HEADER };
static struct fixture_disk disk_e = { "E", FIXTURE_BUSY };
static struct fixture_disk disk_root = { "ROOT", FIXTURE_GOOD };
static struct fixture_disk *fixture_disks[] = {
	&disk_a, &disk_b, &disk_c, &disk_d, &disk_e, &disk_root
};

/* The boot parameters, the log and the counts of the case under test. */
static const char *swap_text[KERN_SWAP_SOURCE_COUNT];
static char log_text[4096];
static int outstanding;
static int retain_calls;
static int lookup_fails;
static int file_fails;
static int retain_fails;
static const struct swap_backend_ops *dummy_ops = (const struct swap_backend_ops *)&dummy_ops;

const char *
kern_boot_parameters_swap(
	const struct kern_boot_parameters *parameters,
	unsigned index)
{
	(void)parameters;
	return swap_text[index];
}

int
kern_boot_source_selector_validate(
	const char *selector)
{
	return selector[0] == '\0' ? EINVAL : 0;
}

int
block_identity_resolve(
	const char *selector,
	struct disk **result)
{
	unsigned i;

	/* Finds the fixture disk the selector names. */
	for (i = 0; i < sizeof(fixture_disks) / sizeof(fixture_disks[0]); i++) {
		if (strcmp(fixture_disks[i]->name, selector) == 0) {
			*result = (struct disk *)fixture_disks[i];
			return 0;
		}
	}
	return ENOENT;
}

void
disk_release(
	struct disk *disk)
{
	(void)disk;
}

int
kern_boot_source_lookup(
	struct kern_boot_source_context *context,
	const char *text,
	unsigned *slot_out,
	struct path *path_out)
{
	(void)context;
	(void)text;
	(void)path_out;
	*slot_out = 1U;
	return lookup_fails ? ENOENT : 0;
}

int
kern_boot_source_retain_slot(
	struct kern_boot_source_context *context,
	unsigned slot)
{
	(void)context;
	(void)slot;
	retain_calls++;
	return retain_fails ? ENOMEM : 0;
}

void
path_init(
	struct path *path)
{
	(void)path;
}

void
path_release(
	struct path *path)
{
	(void)path;
}

void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;
	size_t used;

	used = strlen(log_text);
	va_start(arguments, format);
	vsnprintf(log_text + used, sizeof(log_text) - used, format, arguments);
	va_end(arguments);
}

void
kern_swap_source_init(
	struct kern_swap_source *source)
{
	memset(source, 0, sizeof(*source));
}

void
kern_swap_source_set_init(
	struct kern_swap_source_set *set)
{
	memset(set, 0, sizeof(*set));
}

void
kern_swap_source_destroy(
	struct kern_swap_source *source)
{
	if (source->data != NULL)
		outstanding--;
	memset(source, 0, sizeof(*source));
}

int
kern_swap_source_prepare_file(
	const struct path *path,
	unsigned parameter_index,
	struct kern_swap_source *source)
{
	(void)path;
	if (file_fails)
		return file_fails == 1 ? EINVAL : file_fails;
	source->ops = dummy_ops;
	source->data = source;
	source->identity_inode = (struct inode *)source;
	source->slot_count = 100U;
	source->parameter_index = parameter_index;
	outstanding++;
	return 0;
}

int
kern_swap_source_prepare_raw(
	struct disk *disk,
	unsigned parameter_index,
	struct kern_swap_source *source,
	enum kern_swap_raw_reject *reason)
{
	struct fixture_disk *fixture;

	fixture = (struct fixture_disk *)disk;
	if (fixture->kind == FIXTURE_BUSY) {
		*reason = KERN_SWAP_RAW_OTHER;
		return EBUSY;
	}
	if (fixture->kind == FIXTURE_NO_HEADER) {
		*reason = KERN_SWAP_RAW_NO_HEADER;
		return EINVAL;
	}
	if (fixture->kind == FIXTURE_BAD_HEADER) {
		*reason = KERN_SWAP_RAW_BAD_HEADER;
		return EINVAL;
	}
	source->ops = dummy_ops;
	source->data = source;
	source->identity_disk = disk;
	source->slot_count = 100U;
	source->parameter_index = parameter_index;
	*reason = KERN_SWAP_RAW_OK;
	outstanding++;
	return 0;
}

int
kern_swap_source_set_diagnostic(
	struct kern_swap_source *source,
	const char *diagnostic)
{
	snprintf(source->diagnostic, sizeof(source->diagnostic), "%s",
	    diagnostic);
	return 0;
}

int
kern_swap_source_validate_native_root(
	const struct kern_swap_source *source,
	struct disk *root_disk)
{
	return source->identity_disk == root_disk ? EEXIST : 0;
}

int
kern_swap_source_set_add(
	struct kern_swap_source_set *set,
	struct kern_swap_source *source)
{
	unsigned i;

	/* The same disk twice is refused, as the real set does. */
	for (i = 0; i < KERN_SWAP_SOURCE_COUNT; i++) {
		if (set->range[i].source.ops != NULL &&
		    set->range[i].source.identity_disk == source->identity_disk &&
		    source->identity_disk != NULL)
			return EEXIST;
	}
	set->range[source->parameter_index].source = *source;
	set->count++;
	memset(source, 0, sizeof(*source));
	outstanding--;
	return 0;
}

/* Prepares with the fixture's four parameters and clears the counts. */
static int
run(
	const char *p0,
	const char *p1,
	const char *p2,
	const char *p3,
	struct disk *root,
	struct kern_swap_source_set *set,
	unsigned *mask)
{
	struct kern_boot_parameters *parameters;
	struct kern_boot_source_context *boot_sources;
	int error;

	swap_text[0] = p0;
	swap_text[1] = p1;
	swap_text[2] = p2;
	swap_text[3] = p3;
	log_text[0] = '\0';
	outstanding = 0;
	retain_calls = 0;
	*mask = 0xffU;
	parameters = (struct kern_boot_parameters *)&failures;
	boot_sources = (struct kern_boot_source_context *)&failures;
	error = kern_swap_boot_prepare(parameters, boot_sources, set, root,
	    mask);
	CHECK(outstanding == 0);
	return error;
}

static int
log_lines(void)
{
	int lines;
	const char *cursor;

	lines = 0;
	for (cursor = log_text; *cursor != '\0'; cursor++) {
		if (*cursor == '\n')
			lines++;
	}
	return lines;
}

int
main(void)
{
	static struct kern_swap_source_set set;
	unsigned mask;
	int error;

	/* Every source good: the same result as before. */
	error = run("A", "B", NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0);
	CHECK(set.count == 2U);
	CHECK(mask == 0U);
	CHECK(log_lines() == 0);

	/* A cleared partition (no header) is left out, the next one is kept. */
	error = run("C", "B", NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0);
	CHECK(set.count == 1U);
	CHECK(set.range[0].source.ops == NULL);
	CHECK(set.range[1].source.ops != NULL);
	CHECK(mask == 1U);
	CHECK(log_lines() == 1);
	CHECK(strstr(log_text, "swap0=C not used: no zedBSD swap header") != NULL);

	/* A damaged header has its own wording. */
	error = run("A", "D", NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0);
	CHECK(set.count == 1U);
	CHECK(mask == 2U);
	CHECK(strstr(log_text, "swap1=D not used: malformed swap header") != NULL);

	/* A selector that names nothing. */
	error = run("MISSING", NULL, NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0);
	CHECK(set.count == 0U);
	CHECK(mask == 1U);
	CHECK(strstr(log_text, "not used: not found") != NULL);

	/* A partition that is mounted writable. */
	error = run("E", "A", NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0);
	CHECK(set.count == 1U);
	CHECK(strstr(log_text, "swap0=E not used: mounted writable") != NULL);

	/* The same disk twice: the second is left out. */
	error = run("A", "A", NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0);
	CHECK(set.count == 1U);
	CHECK(set.range[0].source.ops != NULL);
	CHECK(mask == 2U);
	CHECK(strstr(log_text, "swap1=A not used: named twice") != NULL);

	/* A source that overlaps the root is left out; the root is NULL-safe. */
	error = run("A", "ROOT", NULL, NULL, (struct disk *)&disk_root, &set,
	    &mask);
	CHECK(error == 0);
	CHECK(set.count == 1U);
	CHECK(mask == 2U);
	CHECK(strstr(log_text, "swap1=ROOT not used: overlaps the root partition") != NULL);
	error = run("A", "ROOT", NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0);
	CHECK(set.count == 2U);
	CHECK(mask == 0U);

	/* Every source failing still returns 0, and the set is empty. */
	error = run("C", "D", "MISSING", "E", NULL, &set, &mask);
	CHECK(error == 0);
	CHECK(set.count == 0U);
	CHECK(mask == 0xfU);
	CHECK(log_lines() == 4);
	CHECK(strstr(log_text, "the boot continues without it") != NULL);

	/* Nothing named: nothing logged. */
	error = run(NULL, NULL, NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0 && set.count == 0U && mask == 0U && log_lines() == 0);

	/* A swap file on a boot slot: kept and retained once; a failure is left out. */
	lookup_fails = 0;
	file_fails = 0;
	error = run("boot1:/swap.img", NULL, NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0 && set.count == 1U && mask == 0U);
	CHECK(retain_calls == 1);
	file_fails = 1;
	error = run("boot1:/swap.img", "A", NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0 && set.count == 1U && mask == 1U);
	CHECK(retain_calls == 0);
	CHECK(strstr(log_text, "swap0=boot1:/swap.img not used") != NULL);

	/* A swap file whose blocks are busy is not called mounted writable. */
	file_fails = EBUSY;
	error = run("boot1:/swap.img", NULL, NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0 && set.count == 0U && mask == 1U);
	CHECK(strstr(log_text, "swap0=boot1:/swap.img not used: its blocks are in use") != NULL);
	file_fails = 0;
	lookup_fails = 1;
	error = run("boot1:/swap.img", NULL, NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0 && set.count == 0U && mask == 1U);
	CHECK(strstr(log_text, "not found") != NULL);
	lookup_fails = 0;

	/* A source that cannot be retained is not added, so it is not left in the set. */
	retain_fails = 1;
	error = run("boot1:/swap.img", "A", NULL, NULL, NULL, &set, &mask);
	CHECK(error == 0 && set.count == 1U && mask == 1U);
	CHECK(set.range[0].source.ops == NULL);
	retain_fails = 0;

	/* A missing operand is still an error. */
	CHECK(kern_swap_boot_prepare(NULL, NULL, NULL, NULL, NULL) == EINVAL);

	if (failures != 0) {
		fprintf(stderr, "FAIL: %d checks\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
