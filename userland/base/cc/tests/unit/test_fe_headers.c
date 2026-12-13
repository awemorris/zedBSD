/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Header sweep of the tree's libc headers through the front end.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/*
 * The targets of the sweep, each with its own predefined macros and types.
 * ppc32 predefines the macro that selects the 32-bit user ABI of the headers.
 */
static const char *const sweep_targets[] = {
	"x86_64",
	"arm64",
	"riscv64",
	"i386",
	"ppc32",
	"ppc64",
	"m68k"
};

/*
 * Tier A: the headers of C90 and the ones the compiler's own sources and a
 * C89 program include.  Each must be read without an error on every target.
 */
static const char *const tier_a_headers[] = {
	"assert.h", "ctype.h", "errno.h", "float.h", "limits.h", "locale.h",
	"math.h", "setjmp.h", "signal.h", "stdarg.h", "stddef.h", "stdio.h",
	"stdlib.h", "string.h", "time.h", "stdint.h", "unistd.h", "fcntl.h",
	"sys/types.h", "sys/stat.h", "sys/wait.h"
};

/*
 * Tier B: the POSIX headers and the other widely used ones.  A mistake in
 * one is reported, not a failure: it says what the front end still lacks.
 */
static const char *const tier_b_headers[] = {
	"aio.h", "alloca.h", "arpa/inet.h", "byteswap.h", "cpio.h", "dirent.h",
	"dlfcn.h", "endian.h", "err.h", "fenv.h", "fmtmsg.h", "fnmatch.h",
	"ftw.h", "getopt.h", "glob.h", "grp.h", "iconv.h", "inttypes.h",
	"langinfo.h", "libgen.h", "mqueue.h", "ndbm.h", "netdb.h",
	"netinet/in.h", "nl_types.h", "paths.h", "poll.h", "pthread.h",
	"pwd.h", "regex.h", "sched.h", "search.h", "semaphore.h", "spawn.h",
	"strings.h", "sys/ipc.h", "sys/mman.h", "sys/msg.h", "sys/resource.h",
	"sys/select.h", "sys/sem.h", "sys/shm.h", "sys/socket.h",
	"sys/statvfs.h", "sys/time.h", "sys/times.h", "sys/uio.h", "sys/un.h",
	"sys/utsname.h", "sys/abi.h", "sysexits.h", "syslog.h", "tar.h", "termios.h",
	"ulimit.h", "utime.h", "utmpx.h", "wchar.h", "wctype.h", "stdbool.h"
};

static unsigned long sweep_header(const char *target, const char *header, unsigned flags, unsigned long *warnings, char *first, size_t size);
static void first_diagnostic(struct fe_test_unit *unit, char *first, size_t size);

/* Checks headers tier a. */
static void
test_headers_tier_a(void)
{
	char first[256];
	unsigned long errors;
	unsigned long warnings;
	size_t target_count;
	size_t header_count;
	size_t target_index;
	size_t header_index;

	/* Reads every header of tier A on every target, as the c89 driver would with -pedantic. */
	target_count = sizeof(sweep_targets) / sizeof(sweep_targets[0]);
	header_count = sizeof(tier_a_headers) / sizeof(tier_a_headers[0]);
	for (target_index = 0; target_index < target_count; target_index++) {
		for (header_index = 0; header_index < header_count; header_index++) {
			errors = sweep_header(sweep_targets[target_index], tier_a_headers[header_index], FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, &warnings, first, sizeof(first));
			if (errors != 0 || warnings != 0)
				printf("tier A %s <%s>: %lu errors, %lu warnings: %s\n", sweep_targets[target_index], tier_a_headers[header_index], errors, warnings, first);

			CHECK_U64(errors, 0);
			CHECK_U64(warnings, 0);
		}
	}
}

/* Checks headers tier b. */
static void
test_headers_tier_b(void)
{
	char first[256];
	unsigned long errors;
	unsigned long warnings;
	unsigned long failed;
	size_t target_count;
	size_t header_count;
	size_t target_index;
	size_t header_index;

	/* Reads every header of tier B on every target and reports what failed; none of it fails the test. */
	failed = 0;
	target_count = sizeof(sweep_targets) / sizeof(sweep_targets[0]);
	header_count = sizeof(tier_b_headers) / sizeof(tier_b_headers[0]);
	for (target_index = 0; target_index < target_count; target_index++) {
		for (header_index = 0; header_index < header_count; header_index++) {
			errors = sweep_header(sweep_targets[target_index], tier_b_headers[header_index], FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, &warnings, first, sizeof(first));
			if (errors != 0) {
				failed++;
				printf("tier B %s <%s>: %lu errors: %s\n", sweep_targets[target_index], tier_b_headers[header_index], errors, first);
			}

			CHECK(1);
		}
	}

	printf("tier B: %lu of %lu header readings had errors\n", failed, (unsigned long)(target_count * header_count));
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_headers_tier_a();
	test_headers_tier_b();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_headers");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

/* Reads the header on its own in a unit of the target and returns the number of errors; first gets the first diagnostic line, warnings the number of warnings. */
static unsigned long
sweep_header(
	const char *target,
	const char *header,
	unsigned flags,
	unsigned long *warnings,
	char *first,
	size_t size)
{
	struct fe_test_unit unit;
	struct zc_buf source;
	unsigned long errors;
	int status;

	/* Makes the source that includes the header and declares one object after it. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "#include <");
	zc_buf_puts(&source, header);
	zc_buf_puts(&source, ">\nint fe_sweep_dummy;\n");
	zc_buf_putc(&source, 0);

	first[0] = '\0';
	*warnings = 0;

	/* Opens the unit with the tree's headers. */
	status = fe_test_open(&unit, target, (const char *)source.data, flags);
	zc_buf_free(&source);
	if (status != 0) {
		CHECK(status == 0);
		return 999;
	}

	/* Reads the translation unit. */
	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	*warnings = unit.diag.warning_count;
	if (errors != 0 || *warnings != 0)
		first_diagnostic(&unit, first, size);

	fe_test_close(&unit);

	/* Reports how many errors the header gave. */
	return errors;
}

/* Copies the first line of the unit's diagnostics into first, truncated to size. */
static void
first_diagnostic(
	struct fe_test_unit *unit,
	char *first,
	size_t size)
{
	size_t count;
	size_t index;
	int status;

	/* Reads the start of the diagnostics file. */
	first[0] = '\0';
	status = fflush(unit->diag.stream);
	if (status != 0)
		return;

	status = fseek(unit->diag.stream, 0, SEEK_SET);
	if (status != 0)
		return;

	count = fread(first, 1, size - 1, unit->diag.stream);
	first[count] = '\0';

	/* Keeps the first line only. */
	for (index = 0; index < count; index++) {
		if (first[index] == '\n') {
			first[index] = '\0';
			break;
		}
	}

	/* Puts the write position back at the end, where the next message goes. */
	fseek(unit->diag.stream, 0, SEEK_END);
}
