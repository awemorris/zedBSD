/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for src/hal/i386/nmi.c, the i386 non-maskable-interrupt path.
 *
 * The source is included into this file, so the path runs as it is built;
 * the board's NMI status, the CPU number, the interrupt state and the
 * printing are replaced here, and the shared policy in
 * src/hal/x86/nmi-policy.c is the real one.  It checks that:
 *   - a system error or I/O channel check latch stops the machine and says
 *     where the NMI hit, in ring 0 and in ring 3 alike;
 *   - the latch is acknowledged before the decision;
 *   - a stopping NMI gives up the atomic guard and then bounds the console
 *     waits, both before its first print, and a noted one does neither;
 *   - any other NMI is noted and the interrupted code resumes, with no
 *     print and no change of the interrupt state in the NMI path;
 *   - the report prints the note once, with the count and the ring, and
 *     prints only the first reports and then one in a while;
 *   - a CPU without a slot is not noted and does not write outside the
 *     array, and the report puts the interrupt state back.
 *
 * Build and run from the top of the tree:
 *   cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -Isrc -Iinclude \
 *      -fsanitize=address,undefined -fno-sanitize-recover=all \
 *      tests/i386-nmi-host-test.c -o build/tmp/i386-nmi-host-test
 *   build/tmp/i386-nmi-host-test
 *
 * The last line is "i386-nmi-host-test: PASS".
 */

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/hal/x86/nmi-policy.c"
#include "../src/hal/i386/nmi.c"

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			__builtin_abort();				\
		}							\
	} while (0)

/* What the board says and what the path did to it. */
static uint8_t board_reason;
static unsigned reason_reads;
static unsigned clears;
static uint8_t cleared_reason;

/* The CPU the next call is made on, and the interrupt state of it. */
static hal_cpu_id_t test_cpu;
static int irq_enabled = 1;
static unsigned irq_calls;
static unsigned cpu_calls;

/* What was printed, and how the stop ended. */
static char printed[8192];
static size_t printed_length;
static unsigned fatal_calls;
static jmp_buf fatal_jump;

/* The order of the calls that must come before the first print of a stop. */
static unsigned sequence;
static unsigned abandon_calls;
static unsigned abandon_at;
static unsigned cons_fatal_calls;
static unsigned cons_fatal_at;
static unsigned first_print_at;

uint8_t
i386_bsp_nmi_reason(void)
{
	reason_reads++;
	return board_reason;
}

void
i386_bsp_nmi_reason_clear(uint8_t reason)
{
	clears++;
	cleared_reason = reason;
}

void
i386_bsp_cons_fatal(void)
{
	cons_fatal_calls++;
	cons_fatal_at = ++sequence;
}

void
i386_atomic_guard_abandon(void)
{
	abandon_calls++;
	abandon_at = ++sequence;
}

hal_cpu_id_t
hal_cpu_current(void)
{
	cpu_calls++;
	return test_cpu;
}

bool
hal_irq_disable(void)
{
	bool was;

	irq_calls++;
	was = irq_enabled != 0;
	irq_enabled = 0;
	return was;
}

void
hal_irq_enable(void)
{
	irq_calls++;
	irq_enabled = 1;
}

int
hal_printf(const char *format, ...)
{
	va_list ap;
	int length;

	if (first_print_at == 0)
		first_print_at = ++sequence;
	va_start(ap, format);
	length = vsnprintf(printed + printed_length, sizeof(printed) - printed_length, format, ap);
	va_end(ap);
	CHECK(length >= 0 && printed_length + (size_t)length < sizeof(printed));
	printed_length += (size_t)length;
	return length;
}

void
hal_fatal(const char *file, int line, const char *message)
{
	(void)file;
	(void)line;
	fatal_calls++;
	hal_printf("FATAL: %s\n", message);
	longjmp(fatal_jump, 1);
}

static void
reset(void)
{
	memset(nmi_slots, 0, sizeof(nmi_slots));
	memset(nmi_reports, 0, sizeof(nmi_reports));
	nmi_noted = 0;
	cpu_calls = 0;
	board_reason = 0;
	reason_reads = 0;
	clears = 0;
	cleared_reason = 0;
	test_cpu = 0;
	irq_enabled = 1;
	irq_calls = 0;
	printed[0] = '\0';
	printed_length = 0;
	fatal_calls = 0;
	sequence = 0;
	abandon_calls = 0;
	abandon_at = 0;
	cons_fatal_calls = 0;
	cons_fatal_at = 0;
	first_print_at = 0;
}

/* Takes one NMI the way the dispatcher hands it over; returns 1 when it stopped the machine. */
static int
take_nmi(uint32_t eip, uint16_t cs)
{
	struct interrupt_frame frame;

	memset(&frame, 0, sizeof(frame));
	frame.int_num = 2;
	frame.eip = eip;
	frame.cs = cs;
	if (setjmp(fatal_jump) != 0)
		return 1;
	i386_nmi_handle(&frame);
	return 0;
}

static int
printed_has(const char *text)
{
	return strstr(printed, text) != NULL;
}

/* T1: a system error latch stops the machine, in ring 0 and in ring 3. */
static void
test_serr_fatal(void)
{
	int stopped;

	reset();
	board_reason = X86_NMI_REASON_SERR;
	test_cpu = 1;
	stopped = take_nmi(0x00123456U, 0x0008U);
	CHECK(stopped == 1 && fatal_calls == 1);
	CHECK(printed_has("hal: NMI cpu=1 reason=80 eip=00123456 cs=0008"));
	CHECK(printed_has("FATAL: i386 NMI: chipset error"));
	CHECK(clears == 1 && cleared_reason == X86_NMI_REASON_SERR);

	/* The guard is given up, then the console waits are bounded, before the report prints. */
	CHECK(abandon_calls == 1 && cons_fatal_calls == 1);
	CHECK(abandon_at < cons_fatal_at && cons_fatal_at < first_print_at);

	/* The ring it hit does not change the decision. */
	reset();
	board_reason = X86_NMI_REASON_SERR;
	stopped = take_nmi(0x08048000U, 0x001bU);
	CHECK(stopped == 1 && printed_has("eip=08048000 cs=001B"));
}

/* T2: an I/O channel check latch stops the machine too; the keep bits go to the board unchanged. */
static void
test_iochk_fatal(void)
{
	reset();
	board_reason = (uint8_t)(X86_NMI_REASON_IOCHK | 0x03U);
	CHECK(take_nmi(0x1000U, 0x0008U) == 1);
	CHECK(fatal_calls == 1 && cleared_reason == board_reason);
	CHECK(printed_has("reason=43"));
	CHECK(abandon_calls == 1 && cons_fatal_calls == 1);
	CHECK(abandon_at < cons_fatal_at && cons_fatal_at < first_print_at);
}

/* T3: any other NMI is noted, nothing is printed, and the interrupt state is left alone. */
static void
test_other_noted(void)
{
	reset();
	board_reason = 0;
	CHECK(take_nmi(0x2000U, 0x0008U) == 0);
	CHECK(fatal_calls == 0 && printed_length == 0);
	CHECK(abandon_calls == 0 && cons_fatal_calls == 0);
	CHECK(irq_calls == 0 && irq_enabled == 1);
	CHECK(reason_reads == 1 && clears == 1);
	CHECK(nmi_slots[0].count == 1 && nmi_slots[0].state == X86_NMI_SLOT_FULL);

	/* Another NMI before the report is counted and keeps the first record. */
	CHECK(take_nmi(0x3000U, 0x001bU) == 0);
	CHECK(nmi_slots[0].count == 2 && nmi_slots[0].record.rip == 0x2000U);
}

/* T4: the report prints the note once, then nothing. */
static void
test_report(void)
{
	reset();
	CHECK(take_nmi(0x08048abcU, 0x001bU) == 0);
	CHECK(take_nmi(0x08048abdU, 0x001bU) == 0);

	i386_nmi_report();
	CHECK(printed_has("i386: NMI cpu=0 count=2 reason=00 eip=08048ABC cs=001B ring=3\n"));
	CHECK(irq_enabled == 1);

	printed_length = 0;
	printed[0] = '\0';
	i386_nmi_report();
	CHECK(printed_length == 0);
	CHECK(irq_enabled == 1);

	/* The interrupt state is given back as it was found, also when it was off. */
	irq_enabled = 0;
	i386_nmi_report();
	CHECK(irq_enabled == 0);
}

/* T5: the first reports are printed, then one in a while. */
static void
test_report_rate(void)
{
	unsigned index;
	unsigned lines;
	const char *at;

	reset();
	for (index = 0; index < X86_NMI_REPORT_EVERY + 1U; index++) {
		CHECK(take_nmi(0x4000U + index, 0x0008U) == 0);
		i386_nmi_report();
	}

	lines = 0;
	for (at = printed; (at = strstr(at, "i386: NMI")) != NULL; at++)
		lines++;
	CHECK(lines == X86_NMI_REPORT_FIRST + 1U);
}

/* T6: a CPU without a slot is not noted, and its report prints nothing. */
static void
test_cpu_out_of_range(void)
{
	reset();
	test_cpu = I386_NMI_CPU_MAX;
	CHECK(take_nmi(0x5000U, 0x0008U) == 0);
	i386_nmi_report();
	CHECK(printed_length == 0);

	/* The last slot works. */
	test_cpu = I386_NMI_CPU_MAX - 1U;
	CHECK(take_nmi(0x6000U, 0x0008U) == 0);
	i386_nmi_report();
	CHECK(printed_has("cpu=7 count=1"));
}

/* T7: each CPU has a slot of its own. */
static void
test_two_cpus(void)
{
	reset();
	test_cpu = 0;
	CHECK(take_nmi(0x7000U, 0x0008U) == 0);
	test_cpu = 1;
	CHECK(take_nmi(0x7100U, 0x0008U) == 0);
	CHECK(take_nmi(0x7200U, 0x0008U) == 0);
	i386_nmi_report();
	CHECK(printed_has("cpu=1 count=2 reason=00 eip=00007100"));
	CHECK(!printed_has("cpu=0"));
	test_cpu = 0;
	i386_nmi_report();
	CHECK(printed_has("cpu=0 count=1 reason=00 eip=00007000"));
}

/* T8: a report with nothing noted on any CPU asks nothing of the CPU or the interrupt state. */
static void
test_report_idle(void)
{
	reset();
	i386_nmi_report();
	CHECK(irq_calls == 0 && cpu_calls == 0 && printed_length == 0);

	/* Once everything noted is reported, the later reports are idle again. */
	CHECK(take_nmi(0x8000U, 0x0008U) == 0);
	cpu_calls = 0;
	i386_nmi_report();
	CHECK(printed_has("eip=00008000"));
	CHECK(nmi_noted == 0);
	irq_calls = 0;
	cpu_calls = 0;
	i386_nmi_report();
	CHECK(irq_calls == 0 && cpu_calls == 0);

	/* A note on another CPU keeps the mark until that CPU reports it. */
	test_cpu = 0;
	CHECK(take_nmi(0x8100U, 0x0008U) == 0);
	test_cpu = 3;
	CHECK(take_nmi(0x8200U, 0x0008U) == 0);
	test_cpu = 0;
	i386_nmi_report();
	CHECK(nmi_noted == 1);
	test_cpu = 3;
	i386_nmi_report();
	CHECK(printed_has("cpu=3 count=1 reason=00 eip=00008200"));
	CHECK(nmi_noted == 0);

	/* A note made after a report is reported by the next one. */
	test_cpu = 3;
	CHECK(take_nmi(0x8300U, 0x0008U) == 0);
	CHECK(nmi_noted == 1);
	i386_nmi_report();
	CHECK(printed_has("eip=00008300"));
}

int
main(void)
{
	test_serr_fatal();
	test_iochk_fatal();
	test_other_noted();
	test_report();
	test_report_rate();
	test_cpu_out_of_range();
	test_two_cpus();
	test_report_idle();
	printf("i386-nmi-host-test: PASS\n");
	return 0;
}
