/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks how the riscv64 machine-mode firmware sets the PMP: the values, the
 * order of the writes, the one SFENCE.VMA after them, and what the boot hart
 * says when the hart cannot close the firmware's memory.
 *
 * bootloader/sbi/main.c is compiled into the test with its instructions
 * replaced: an asm statement is recorded as its text, and a control register
 * is a field of the model below.
 */

#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bootloader/sbi/csr.h"

/* The register accesses of the firmware go to the model. */
#undef SBI_CSR_READ
#undef SBI_CSR_WRITE
#define SBI_CSR_READ(number, variable)	((variable) = model_read(number))
#define SBI_CSR_WRITE(number, value)	((void)(value))

/* The most steps one run records. */
#define STEP_MAX	16

/* What a hart's PMP does. */
struct model {
	int entries;			/* 0, 1 or 2 usable entries */
	int second_traps;		/* 1: pmpaddr1 is not there at all */
	uint64_t address_bits;		/* the bits the address registers hold */
	uint64_t address[2];
	uint64_t config;
};

/* One recorded step: a register's name and the value written, or an instruction. */
struct step {
	char name[16];
	uint64_t value;
};

/* The hart under test. */
static struct model model;

/* The steps of the run so far, and how many. */
static struct step steps[STEP_MAX];
static int step_count;

/* What the firmware printed. */
static char printed[1024];

/* The number of checks that failed. */
static int failures;

/* Where sbi_boot() is left when it enters the kernel. */
static jmp_buf kernel_entry;

/* The records of the harts. */
static uint64_t records[8][32];

static void record_step(const char *name, uint64_t value);
static void record_asm(const char *text);
static uint64_t model_read(unsigned number);
static void check(const char *name, int passed);
static void check_steps(const char *name, const struct step *wanted, int count);
static void start(int entries, uint64_t address_bits, uint64_t sysregs);

/* An asm statement of the firmware becomes a call with its text. */
#define __asm__
#define volatile(...)	record_asm(#__VA_ARGS__)
#include "bootloader/sbi/main.c"
#undef volatile
#undef __asm__

/* The bounds of .bss and the stacks: an empty .bss. */
__asm__(".data\n.balign 8\n.globl __bss_start, __bss_end, __stacks_start\n__bss_start:\n__bss_end:\n__stacks_start:\n.quad 0\n.text\n");

uint32_t sbi_boot_ready;

/* The machine the scan reports. */
static struct sbi_machine scanned;

/* Records one step. */
static void
record_step(
	const char *name,
	uint64_t value)
{
	if (step_count == STEP_MAX)
		abort();
	snprintf(steps[step_count].name, sizeof(steps[0].name), "%s", name);
	steps[step_count].value = value;
	step_count++;
}

/* Records an SFENCE.VMA of everything; other instructions do not matter here. */
static void
record_asm(
	const char *text)
{
	if (strncmp(text, "\"sfence.vma", 11) == 0)
		record_step(strncmp(text, "\"sfence.vma\"", 12) == 0 ? "sfence" : "sfence-part", 0);
}

/* Reads a PMP register of the model. */
static uint64_t
model_read(
	unsigned number)
{
	if (number == SBI_CSR_PMPADDR0)
		return model.address[0];
	if (number == SBI_CSR_PMPCFG0)
		return model.config;
	return 0;
}

int
sbi_csr_try_write_pmpaddr0(
	uint64_t number)
{
	if (model.entries == 0)
		return 0;
	record_step("addr0", number);
	model.address[0] = number & model.address_bits;
	return 1;
}

int
sbi_csr_try_write_pmpaddr1(
	uint64_t number)
{
	if (model.second_traps)
		return 0;
	record_step("addr1", number);
	if (model.entries > 1)
		model.address[1] = number & model.address_bits;
	return 1;
}

int
sbi_csr_try_write_pmpcfg0(
	uint64_t number)
{
	record_step("cfg0", number);
	model.config = number & (model.entries > 1 ? 0xffffU : 0xffU);
	return 1;
}

int sbi_csr_try_write_mcounteren(uint64_t number) { (void)number; return 1; }
int sbi_csr_try_write_menvcfg(uint64_t number) { (void)number; return 1; }
int sbi_csr_try_read_menvcfg(uint64_t *number) { *number = 0; return 1; }
int sbi_csr_try_read_scounteren(uint64_t *number) { *number = 0; return 1; }
int sbi_csr_try_read_mvendorid(uint64_t *number) { *number = 0; return 1; }
int sbi_csr_try_read_marchid(uint64_t *number) { *number = 0; return 1; }
int sbi_csr_try_read_mimpid(uint64_t *number) { *number = 0; return 1; }

struct sbi_hart *
sbi_hart_record(
	uint64_t hart)
{
	_Static_assert(sizeof(struct sbi_hart) <= sizeof(records[0]), "a record is larger than its place");
	return (struct sbi_hart *)(void *)records[hart];
}

int
sbi_dtb_scan(
	const void *source,
	struct sbi_machine *machine)
{
	(void)source;
	*machine = scanned;
	return SBI_DTB_OK;
}

void
sbi_uart_puts(
	const char *text)
{
	strncat(printed, text, sizeof(printed) - strlen(printed) - 1);
}

void sbi_uart_puthex(uint64_t number) { (void)number; }
void sbi_uart_init(uint64_t base, uint32_t shift, uint32_t width) { (void)base; (void)shift; (void)width; }
void sbi_uart_drop(void) { }
int sbi_dtb_move(void *to, size_t capacity, const void *from) { (void)to; (void)capacity; (void)from; return SBI_DTB_OK; }
int sbi_dtb_reserve(void *tree, size_t capacity, uint64_t base, uint64_t size) { (void)tree; (void)capacity; (void)base; (void)size; return SBI_DTB_OK; }
void sbi_hart_init(uint64_t hart, uint64_t stack_top) { (void)hart; (void)stack_top; }
void sbi_hart_send(uint32_t set, uint32_t request) { (void)set; (void)request; }
void sbi_hart_release_fence(void) { }
uint64_t sbi_hart_current(void) { return 0; }
void sbi_hart_wait_forever(void) { abort(); }
void sbi_hart_wait_closed(void) { abort(); }
void sbi_hart_enter(uint64_t pc, uint64_t a1) { (void)pc; (void)a1; longjmp(kernel_entry, 1); }
void sbi_pending_change(uint64_t set, uint64_t clear) { (void)set; (void)clear; }
void sbi_timer_init(uint64_t clint_base, uint32_t timebase) { (void)clint_base; (void)timebase; }
void sbi_timer_wait_begin(struct sbi_wait *wait, uint64_t us) { (void)wait; (void)us; }
int sbi_timer_wait_over(struct sbi_wait *wait) { (void)wait; return 1; }
void sbi_trap_entry(void) { }
void sbi_release_entry(void) { }

/* Reports one check. */
static void
check(
	const char *name,
	int passed)
{
	printf("%s %s\n", name, passed ? "PASS" : "FAIL");
	if (!passed)
		failures++;
}

/* Checks that the run made exactly the wanted steps. */
static void
check_steps(
	const char *name,
	const struct step *wanted,
	int count)
{
	int index;
	int same;

	same = step_count == count;
	for (index = 0; same && index < count; index++)
		same = strcmp(steps[index].name, wanted[index].name) == 0 && steps[index].value == wanted[index].value;

	/* Shows what was done instead. */
	for (index = 0; !same && index < step_count; index++)
		printf("  did %s 0x%llx\n", steps[index].name, (unsigned long long)steps[index].value);
	check(name, same);
}

/* Boots the firmware on hart 0 of a machine; sysregs is zero except on the Moonphaser SoC. */
static void
start(
	int entries,
	uint64_t address_bits,
	uint64_t sysregs)
{
	memset(&model, 0, sizeof(model));
	model.entries = entries;
	model.address_bits = address_bits;
	step_count = 0;
	printed[0] = '\0';
	memset(&scanned, 0, sizeof(scanned));
	scanned.hart_present = 1;
	scanned.sysregs_base = sysregs;
	if (setjmp(kernel_entry) == 0)
		sbi_boot(0, 0x1000);
}

int
main(
	void)
{
	/* The first entry is 0x80000000 to 0x80100000; the second opens 64 GiB or everything. */
	static const struct step mp1[] = {
		{ "addr0", 0x2001ffff }, { "addr1", 0x1ffffffff }, { "cfg0", 0x1f18 }, { "sfence", 0 }
	};
	static const struct step other[] = {
		{ "addr0", 0x2001ffff }, { "addr1", 0xffffffffffffffff }, { "cfg0", 0x1f18 }, { "sfence", 0 }
	};
	static const struct step mp1_opened[] = {
		{ "addr0", 0x2001ffff }, { "addr1", 0x1ffffffff }, { "cfg0", 0x1f18 },
		{ "addr0", 0xffffffffffffffff }, { "cfg0", 0x1f }, { "sfence", 0 }
	};
	static const struct step second_missing[] = {
		{ "addr0", 0x2001ffff }, { "addr0", 0xffffffffffffffff }, { "cfg0", 0x1f }, { "sfence", 0 }
	};
	const char *said = "SBI: no usable PMP, the firmware's memory is open to the supervisor\n";

	/* Two entries of 40-bit physical addresses, 4 KiB apart. */
	start(2, 0x3fffffffff, 0x10040000);
	check_steps("mp1-two-entries", mp1, 4);
	check("mp1-two-entries-held", model.address[1] == 0x1ffffffff && model.config == 0x1f18);
	check("mp1-two-entries-quiet", strstr(printed, said) == NULL);

	/* Any other machine opens every address. */
	start(2, 0x3fffffffffffff, 0);
	check_steps("other-two-entries", other, 4);
	check("other-two-entries-quiet", strstr(printed, said) == NULL);

	/* The second entry reads as zero. */
	start(1, 0x3fffffffff, 0x10040000);
	check_steps("mp1-one-entry", mp1_opened, 6);
	check("mp1-one-entry-open", model.address[0] == 0x3fffffffff && model.config == 0x1f);
	check("mp1-one-entry-said", strstr(printed, said) != NULL);

	/* The first entry does not hold the firmware's range. */
	start(2, 0x3ffff00000, 0x10040000);
	check_steps("mp1-not-held", mp1_opened, 6);
	check("mp1-not-held-open", model.config == 0x1f);
	check("mp1-not-held-said", strstr(printed, said) != NULL);

	/* No PMP: nothing is written and nothing fenced. */
	start(0, 0, 0x10040000);
	check_steps("mp1-no-pmp", NULL, 0);
	check("mp1-no-pmp-said", strstr(printed, said) != NULL);

	/* pmpaddr1 traps, seen by a hart other than the boot hart. */
	memset(&model, 0, sizeof(model));
	model.entries = 1;
	model.second_traps = 1;
	model.address_bits = 0x3fffffffff;
	step_count = 0;
	check("second-traps-reports-open", prepare_hart(1) == 0);
	check_steps("second-traps", second_missing, 4);

	/* Tells the caller. */
	printf("%d failures\n", failures);
	return failures != 0;
}
