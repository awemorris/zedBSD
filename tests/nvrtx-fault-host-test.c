/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the judgement of the MMU's fault record in
 * src/drivers/gpu/nvrtx/fault.c: which record is none, the console's early
 * write, or a fault to show, and which record waits to be read.
 *
 * Build and run (nvrtx-fault-host-test.sh does both):
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -Isrc \
 *     tests/nvrtx-fault-host-test.c -o build/nvrtx-fault-host-test && \
 *     ./build/nvrtx-fault-host-test
 *
 * The last line is "PASS" or "FAIL".  The observed record is the one the
 * desktop's boot printed: info 0x00110800 (client 08, a write), the
 * instance word 0x80 (the BAR1 engine), the address 0x14cd000 in a console of
 * 0x21c0000 bytes.
 */

#include "../src/drivers/gpu/nvrtx/fault.c"

#include <stdio.h>

/* How many checks failed. */
static int failures;

/* Checks one value. */
static void
check(
	const char *name,
	unsigned got,
	unsigned want)
{
	if (got != want) {
		printf("FAIL %s: got %u, want %u\n", name, got, want);
		failures++;
	}
}

#define CONSOLE_SIZE	0x21c0000ULL

/* The record the desktop's boot printed. */
static struct nvrtx_fault_record
observed(void)
{
	struct nvrtx_fault_record record;

	record.status = 0U;
	record.info = 0x00110800U;
	record.address = 0x14cd000ULL;
	record.instance = 0x80U;
	return record;
}

int
main(void)
{
	struct nvrtx_fault_record zero = { 0U, 0U, 0ULL, 0U };
	struct nvrtx_fault_record now;
	struct nvrtx_fault_record before;

	/* No record. */
	check("zero is none", nvrtx_fault_kind(NULL, &zero, CONSOLE_SIZE), NVRTX_FAULT_NONE);

	/* The record is the one that was there before. */
	now = observed();
	before = observed();
	check("same as before", nvrtx_fault_kind(&before, &now, CONSOLE_SIZE), NVRTX_FAULT_NONE);

	/* The observed record, with nothing before. */
	check("observed", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_CONSOLE);
	check("observed, zero before", nvrtx_fault_kind(&zero, &now, CONSOLE_SIZE), NVRTX_FAULT_CONSOLE);

	/* Each field that differs from the one before makes it a new record. */
	before = observed();
	before.status = 0x80000002U;
	check("before differs in status", nvrtx_fault_kind(&before, &now, CONSOLE_SIZE), NVRTX_FAULT_CONSOLE);
	before = observed();
	before.info = 0x00110801U;
	check("before differs in info", nvrtx_fault_kind(&before, &now, CONSOLE_SIZE), NVRTX_FAULT_CONSOLE);
	before = observed();
	before.address = 0x14ce000ULL;
	check("before differs in address", nvrtx_fault_kind(&before, &now, CONSOLE_SIZE), NVRTX_FAULT_CONSOLE);
	before = observed();
	before.instance = 0x81U;
	check("before differs in instance", nvrtx_fault_kind(&before, &now, CONSOLE_SIZE), NVRTX_FAULT_CONSOLE);

	/* An old record outside the console is still old. */
	now = observed();
	now.address = CONSOLE_SIZE + 0x1000ULL;
	before = now;
	check("old other", nvrtx_fault_kind(&before, &now, CONSOLE_SIZE), NVRTX_FAULT_NONE);

	/* The client: the CPU's read 07 is the console's too, anything else is not. */
	now = observed();
	now.info = 0x00110700U;
	check("client 07", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_CONSOLE);
	now.info = 0x00110600U;
	check("client 06", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_OTHER);
	now.info = 0x00110900U;
	check("client 09", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_OTHER);

	/* The engine. */
	now = observed();
	now.instance = 4U;
	check("engine 4", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_OTHER);
	now.instance = 0x180U;
	check("engine 0x180", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_OTHER);
	now.instance = 0xfffffe80U;
	check("engine 0x80 with the high bits set", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_CONSOLE);

	/* The address against the console's size. */
	now = observed();
	now.address = CONSOLE_SIZE;
	check("address at the console's end", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_OTHER);
	now.address = CONSOLE_SIZE - 0x1000ULL;
	check("address in the console's last page", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_CONSOLE);
	now.address = 0ULL;
	check("address 0", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_CONSOLE);
	now.address = 0x100000000ULL;
	check("address above 4 GiB", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_OTHER);

	/* No console kept. */
	now = observed();
	check("no console", nvrtx_fault_kind(NULL, &now, 0ULL), NVRTX_FAULT_OTHER);

	/* A status that says a record waits, with nothing in the information word. */
	now = zero;
	now.status = 0x80000002U;
	check("status only", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_OTHER);
	now.status = 0x00000002U;
	check("status low bits only", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_OTHER);

	/* An information word with no status. */
	now = zero;
	now.info = 0x80000000U;
	check("info only", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_OTHER);

	/* The status bits the pending mask does not cover are no record. */
	now = zero;
	now.status = 0x7fffff00U;
	check("status outside the mask", nvrtx_fault_kind(NULL, &now, CONSOLE_SIZE), NVRTX_FAULT_NONE);

	/* Whether a record waits. */
	check("waiting zero", (unsigned)nvrtx_fault_waiting(&zero), 0U);
	now = zero;
	now.info = NVRTX_FAULT_INFO_VALID;
	check("waiting info valid", (unsigned)nvrtx_fault_waiting(&now), 1U);
	now = zero;
	now.status = 0x80000000U;
	check("waiting status bit 31", (unsigned)nvrtx_fault_waiting(&now), 1U);
	now = zero;
	now.status = 0x000000ffU;
	check("waiting status low bits", (unsigned)nvrtx_fault_waiting(&now), 1U);
	now = zero;
	now.status = 0x00000002U;
	check("waiting status bit 1", (unsigned)nvrtx_fault_waiting(&now), 1U);
	now = observed();
	check("waiting observed", (unsigned)nvrtx_fault_waiting(&now), 0U);

	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
