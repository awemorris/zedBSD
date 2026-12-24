/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how the C library's dlsym() and dlvsym() use the loader's table
 * of functions, when the table is older than the library.
 *
 *   dlfcn-table current|old|partial
 *
 * tests/libc-dlfcn-table-host-test.sh links it with src/libc/dlfcn.c, built as
 * libc.so is, whose names are given a zed_ prefix.  This program provides the
 * table __rtld_exports, which in the running system the loader does.  The table
 * starts at the end of a page so that its members up to dlsym_from fill the
 * first page, and dlsym_from lies on the next one:
 *
 *   current   the table of this tree: struct_size covers dlsym_from
 *   old       a table that ends before dlsym_from; the next page cannot be
 *             read, so a use of dlsym_from ends the process
 *   partial   a struct_size that ends inside dlsym_from; the same page rule
 *
 * For each of dlsym(), dlvsym() with a version, with NULL and with "", the
 * program writes which function of the table was called, followed by "!bad"
 * when the arguments, the caller or the answer were not what was handed in.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "include/libc/rtld-abi.h"

/* The bytes of the table before dlsym_from: what a loader without it has. */
#define TABLE_HEAD	152
#define PAGE_BYTES	4096

#define TEXT_(value)	#value
#define TEXT(value)	TEXT_(value)

/*
 * Two pages of memory, and the table's symbol TABLE_HEAD bytes before the end
 * of the first one.
 */
__asm__(
    "\t.pushsection .bss.table,\"aw\",@nobits\n"
    "\t.balign " TEXT(PAGE_BYTES) "\n"
    "table_pages:\n"
    "\t.zero 2 * " TEXT(PAGE_BYTES) "\n"
    "\t.globl __rtld_exports\n"
    "\t.type __rtld_exports,@object\n"
    "\t.set __rtld_exports, table_pages + " TEXT(PAGE_BYTES) " - " TEXT(TABLE_HEAD) "\n"
    "\t.size __rtld_exports, " TEXT(TABLE_HEAD) " + 8\n"
    "\t.popsection\n");

/*
 * A call of dlsym() and one of dlvsym() whose return address is known: the
 * label after the call.
 */
__asm__(
    "\t.text\n"
    "call_dlsym:\n"
    "\tsubq $8, %rsp\n"
    "\tcall zed_dlsym\n"
    "after_dlsym:\n"
    "\taddq $8, %rsp\n"
    "\tret\n"
    "call_dlvsym:\n"
    "\tsubq $8, %rsp\n"
    "\tcall zed_dlvsym\n"
    "after_dlvsym:\n"
    "\taddq $8, %rsp\n"
    "\tret\n");

extern char table_pages[];
extern char after_dlsym[];
extern char after_dlvsym[];

void *call_dlsym(void *handle, const char *name);
void *call_dlvsym(void *handle, const char *name, const char *version);

/* What the last call of a function of the table was handed. */
static const char *called;
static void *seen_handle;
static const char *seen_name;
static const char *seen_version;
static const void *seen_caller;

/* The answers of the table's functions, told apart by their addresses. */
static int answer_dlsym;
static int answer_dlvsym;
static int answer_dlsym_from;

static void *old_dlsym(void *handle, const char *name);
static void *old_dlvsym(void *handle, const char *name, const char *version);
static void *new_dlsym_from(void *handle, const char *name, const char *version, const void *caller);
static void report(const char *request, void *handle, const char *name, const char *version, const void *caller, void *answer);

/*
 * Sets up the table as the case asks, makes the four requests and writes one
 * line.
 */
int
main(
	int argc,
	char **argv)
{
	struct __rtld_exports *table;
	static int object;
	static const char name[] = "foo";
	static const char version[] = "V1";
	static const char empty[] = "";
	void *answer;
	size_t size;
	int status;

	if (argc != 2) {
		fputs("usage: dlfcn-table current|old|partial\n", stderr);
		return 2;
	}
	if (sysconf(_SC_PAGESIZE) != PAGE_BYTES ||
	    offsetof(struct __rtld_exports, dlsym_from) != TABLE_HEAD) {
		fputs("the table's layout is not the one the test builds\n", stderr);
		return 2;
	}

	/* The size the table says it has. */
	if (strcmp(argv[1], "current") == 0) {
		size = sizeof(struct __rtld_exports);
	} else if (strcmp(argv[1], "old") == 0) {
		size = TABLE_HEAD;
	} else if (strcmp(argv[1], "partial") == 0) {
		size = TABLE_HEAD + 4;
	} else {
		fputs("unknown case\n", stderr);
		return 2;
	}

	/* Fills the members a loader of that size has. */
	table = (struct __rtld_exports *)(void *)(table_pages + PAGE_BYTES - TABLE_HEAD);
	table->abi_version = KERN_RTLD_ABI_VERSION;
	table->struct_size = size;
	table->dlsym = old_dlsym;
	table->dlvsym = old_dlvsym;
	if (size == sizeof(struct __rtld_exports)) {
		table->dlsym_from = new_dlsym_from;
	} else {
		status = mprotect(table_pages + PAGE_BYTES, PAGE_BYTES, PROT_NONE);
		if (status != 0) {
			perror("mprotect");
			return 2;
		}
	}

	/* dlsym() with a handle, and dlvsym() with RTLD_DEFAULT and three versions. */
	called = "nothing";
	answer = call_dlsym(&object, name);
	report("dlsym", &object, name, NULL, after_dlsym, answer);

	called = "nothing";
	answer = call_dlvsym((void *)-2, name, version);
	report("dlvsym", (void *)-2, name, version, after_dlvsym, answer);

	called = "nothing";
	answer = call_dlvsym((void *)-2, name, NULL);
	report("dlvsym-null", (void *)-2, name, NULL, after_dlvsym, answer);

	called = "nothing";
	answer = call_dlvsym((void *)-2, name, empty);
	report("dlvsym-empty", (void *)-2, name, empty, after_dlvsym, answer);
	putchar('\n');

	/* Succeeded: every request was answered. */
	return 0;
}

/* dlsym() of the table: what an older loader has. */
static void *
old_dlsym(
	void *handle,
	const char *name)
{
	called = "dlsym";
	seen_handle = handle;
	seen_name = name;
	seen_version = NULL;
	seen_caller = NULL;

	/* An answer of its own. */
	return &answer_dlsym;
}

/* dlvsym() of the table: what an older loader has. */
static void *
old_dlvsym(
	void *handle,
	const char *name,
	const char *version)
{
	called = "dlvsym";
	seen_handle = handle;
	seen_name = name;
	seen_version = version;
	seen_caller = NULL;

	/* An answer of its own. */
	return &answer_dlvsym;
}

/* dlsym_from() of the table. */
static void *
new_dlsym_from(
	void *handle,
	const char *name,
	const char *version,
	const void *caller)
{
	called = "from";
	seen_handle = handle;
	seen_name = name;
	seen_version = version;
	seen_caller = caller;

	/* An answer of its own. */
	return &answer_dlsym_from;
}

/* Writes which function answered a request, and whether it got what was asked. */
static void
report(
	const char *request,
	void *handle,
	const char *name,
	const char *version,
	const void *caller,
	void *answer)
{
	void *expected;
	int bad;

	/* The answer of the function that was called. */
	if (strcmp(called, "from") == 0)
		expected = &answer_dlsym_from;
	else if (strcmp(called, "dlsym") == 0)
		expected = &answer_dlsym;
	else
		expected = &answer_dlvsym;

	/* The handle, name and version come through as they are; the caller only to dlsym_from. */
	bad = 0;
	if (answer != expected || seen_handle != handle || seen_name != name ||
	    seen_version != version)
		bad = 1;
	if (strcmp(called, "from") == 0 && seen_caller != caller)
		bad = 1;

	printf("%s:%s%s ", request, called, bad ? "!bad" : "");
}
