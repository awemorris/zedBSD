/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot of the firmware.
 *
 * One hart wins the lottery in start.S and becomes the boot hart: it clears
 * .bss, reads the device tree, copies it to SBI_DTB_ADDRESS with the
 * firmware's memory reserved, readies itself and the other harts, and enters
 * the supervisor.  The others wait for the flag it raises, or, where the
 * tree gives them a release address, are called there, and then wait to be
 * started.
 */

#include "sbi.h"

/* How long the boot hart waits for the other harts to arrive. */
#define MAIN_ARRIVAL_US			100000U

/*
 * The bounds the linker script gives: .bss, which the boot hart clears, and
 * the harts' stacks, which it leaves alone.
 */
extern char __bss_start[];
extern char __bss_end[];
extern char __stacks_start[];

/* The machine, filled by the boot hart before any other hart reads it. */
struct sbi_machine sbi_machine;

static void zero_bss(void);
static int prepare_hart(uint64_t hart);
static int protect_firmware(void);
static void open_cache_operations(void);
static int mailbox_usable(uint64_t address);
static void collect_harts(uint64_t boot);
__attribute__((noreturn)) static void halt_for_good(void);

/*
 * The boot hart's C entry: dtb is the device tree the loader gave, or 0 when
 * the loader placed it at SBI_DTB_ADDRESS.
 */
void
sbi_boot(
	uint64_t hart,
	uint64_t dtb)
{
	const void *source;
	struct sbi_hart *record;
	uint32_t index;
	int read;
	int status;
	int closed;

	/* Clears .bss, which everything after this writes to. */
	zero_bss();

	/* Finds the tree the loader gave, or the one it placed at the agreed address. */
	source = (const void *)(uintptr_t)dtb;
	if (dtb == 0)
		source = (const void *)(uintptr_t)SBI_DTB_ADDRESS;

	/* Reads what the tree says of the machine; a failure is said once the UART is up. */
	read = sbi_dtb_scan(source, &sbi_machine);

	/* Starts the clock, which times the UART's waits, where the tree gave one. */
	if (sbi_machine.clint_base != 0 && sbi_machine.timebase != 0)
		sbi_timer_init(sbi_machine.clint_base, sbi_machine.timebase);

	/* Starts the console, if the tree named one. */
	sbi_uart_init(sbi_machine.uart_base, sbi_machine.uart_shift, sbi_machine.uart_width);

	/* Refuses a tree that does not describe the machine. */
	if (read != SBI_DTB_OK)
		sbi_panic("the device tree does not describe the machine");

	/* Copies the tree where the kernel finds it, with the firmware's memory reserved. */
	status = sbi_dtb_move((void *)(uintptr_t)SBI_DTB_ADDRESS, SBI_DTB_CAPACITY, source);
	if (status != SBI_DTB_OK)
		sbi_panic("the device tree is larger than its place");

	/* Reserves the firmware's memory in the copy, so that the kernel allocates none of it. */
	status = sbi_dtb_reserve((void *)(uintptr_t)SBI_DTB_ADDRESS, SBI_DTB_CAPACITY, SBI_FIRMWARE_BASE, SBI_RESERVED_SIZE);
	if (status != SBI_DTB_OK)
		sbi_panic("the device tree has no room for the reservation");

	/* Every hart but this one is awaited if the tree names it, and left out if not. */
	for (index = 0; index < SBI_HART_MAX; index++) {
		/* Starts each record as a hart that is not to be used. */
		record = sbi_hart_record(index);
		record->id = index;
		record->state = SBI_HART_CLOSED;

		/* Expects a hart the tree names. */
		if ((sbi_machine.hart_present & (1U << index)) != 0 && index != hart)
			record->state = SBI_HART_ABSENT;
	}

	/* This hart is ready before any other is. */
	closed = prepare_hart(hart);
	record = sbi_hart_record(hart);
	record->state = SBI_HSM_STOPPED;
	record->flags = SBI_HART_ARRIVED;

	/* Says which hart boots. */
	sbi_uart_puts("SBI: zedBSD firmware, boot hart ");
	sbi_uart_puthex(hart);
	sbi_uart_puts("\n");

	/* Says so where the supervisor can write to the firmware. */
	if (!closed)
		sbi_uart_puts("SBI: no usable PMP, the firmware's memory is open to the supervisor\n");

	/* Lets the waiting harts in, then gathers them. */
	__atomic_store_n(&sbi_boot_ready, 1U, __ATOMIC_RELEASE);
	collect_harts(hart);

	/* The kernel starts on this hart. */
	sbi_hart_enter(SBI_KERNEL_ADDRESS, SBI_DTB_ADDRESS);
}

/*
 * The C entry of every other hart.
 */
void
sbi_secondary(
	uint64_t hart)
{
	struct sbi_hart *record;
	uint32_t expected;
	int arrived;

	/* Readies this hart and tells the boot hart, which alone reports the PMP, that it has arrived. */
	(void)prepare_hart(hart);
	record = sbi_hart_record(hart);
	__atomic_fetch_or(&record->flags, SBI_HART_ARRIVED, __ATOMIC_ACQ_REL);

	/* Becomes stopped unless the boot hart has given up on it or never expected it. */
	expected = SBI_HART_ABSENT;
	arrived = __atomic_compare_exchange_n(&record->state, &expected, SBI_HSM_STOPPED, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	if (arrived)
		sbi_hart_wait_forever();

	/* A hart the boot hart gave up on only waits for a reset. */
	sbi_hart_wait_closed();
}

/*
 * Says why on the UART and stops the calling hart for good.
 */
void
sbi_panic(
	const char *text)
{
	/* Marks the hart, then says why and stops it. */
	sbi_panic_begin();
	sbi_panic_end(text);
}

/*
 * Marks the calling hart as failed, before anything that could fail again.
 *
 * A hart already marked failed while it was saying why: it stops at once,
 * without a word, so that a fault that repeats cannot repeat for ever.  If it
 * was printing, the console is given up, so that the harts that go on do not
 * trap on it; that one word is all this second way writes outside its stack
 * and its hart's record.
 */
void
sbi_panic_begin(
	void)
{
	struct sbi_hart *record;
	uint64_t hart;
	uint32_t flags;

	/* Marks the hart, so that no other hart waits for it to serve a request. */
	hart = sbi_hart_current();
	record = sbi_hart_record(hart);
	flags = __atomic_fetch_or(&record->flags, SBI_HART_FAILED, __ATOMIC_ACQ_REL);

	/* The second failure says nothing more. */
	if ((flags & SBI_HART_FAILED) != 0) {
		/* A trap while printing is the console's. */
		if ((flags & SBI_HART_SAYING) != 0)
			sbi_uart_drop();

		halt_for_good();
	}

	/* A fence this hart was running must not keep the others out for good. */
	sbi_hart_release_fence();

	/* What follows until sbi_panic_end() has printed is the saying why. */
	__atomic_fetch_or(&record->flags, SBI_HART_SAYING, __ATOMIC_ACQ_REL);
}

/*
 * Says why a hart marked failed stops, and stops it.
 *
 * A hart that had arrived still serves a reset request: the machine's reboot
 * may need it, as hart 0 alone takes the boot ROM through it.
 */
void
sbi_panic_end(
	const char *text)
{
	struct sbi_hart *record;
	uint64_t hart;
	uint32_t flags;

	/* Says which hart stops, and why. */
	hart = sbi_hart_current();
	sbi_uart_puts("SBI panic on hart ");
	sbi_uart_puthex(hart);
	sbi_uart_puts(": ");
	sbi_uart_puts(text);
	sbi_uart_puts("\n");

	/* It is said: a trap from here on is not the console's doing. */
	record = sbi_hart_record(hart);
	__atomic_fetch_and(&record->flags, ~SBI_HART_SAYING, __ATOMIC_ACQ_REL);

	/* Only a hart that arrived is ever sent a reset. */
	flags = __atomic_load_n(&record->flags, __ATOMIC_ACQUIRE);
	if ((flags & SBI_HART_ARRIVED) != 0) {
		/* The software interrupt alone wakes it, for the reset request. */
		SBI_CSR_WRITE(SBI_CSR_MIE, SBI_MIP_MSIP);
		sbi_hart_wait_closed();
	}

	/* No hart can ask anything of it. */
	halt_for_good();
}

/* Clears .bss, which no loader is trusted to have done. */
static void
zero_bss(
	void)
{
	uint64_t *word;

	/* Zeroes .bss a word at a time, both ends aligned to 8 bytes by the linker script. */
	for (word = (uint64_t *)(uintptr_t)__bss_start; word < (uint64_t *)(uintptr_t)__bss_end; word++)
		*word = 0;
}

/*
 * Readies the calling hart's machine state: its trap vector, what the
 * supervisor may access, the delegations and its own interrupt devices.
 * Returns 1 when the firmware's memory is closed to the supervisor, else 0.
 *
 * Procedure referenced: Privileged Architecture 1.12, sections 3.1.8 (trap
 * delegation), 3.1.11 (mcounteren) and 3.7.2 (the SFENCE.VMA after the PMP
 * registers are written).
 */
static int
prepare_hart(
	uint64_t hart)
{
	struct sbi_hart *record;
	uint64_t number;
	int present;
	int closed;

	/* A trap from here on is the firmware's own: mscratch zero and the firmware's vector. */
	record = sbi_hart_record(hart);
	SBI_CSR_WRITE(SBI_CSR_MSCRATCH, 0);
	SBI_CSR_WRITE(SBI_CSR_MTVEC, (uintptr_t)sbi_trap_entry);

	/* The firmware's memory closed and the rest open to the supervisor and user, where there is PMP. */
	closed = 0;
	present = sbi_csr_try_write_pmpaddr0(SBI_PMPADDR_FIRMWARE);
	if (present) {
		closed = protect_firmware();

		/* Forgets the translations checked against the entries as they were. */
		__asm__ volatile("sfence.vma" : : : "memory");
	}

	/* The cache-block operations run below machine mode, where the hart has the register. */
	open_cache_operations();

	/* The counters are readable below machine mode, where there is the register. */
	sbi_csr_try_write_mcounteren(SBI_COUNTEREN_ALL);

	/* A hart without scounteren gets a shadow of it. */
	present = sbi_csr_try_read_scounteren(&number);
	record->has_scounteren = 0;
	if (present)
		record->has_scounteren = 1;

	/* The shadow starts with every counter closed to user code. */
	record->scounteren = 0;

	/* Keeps the vendor's identity, zero where the register is missing. */
	present = sbi_csr_try_read_mvendorid(&number);
	record->mvendorid = 0;
	if (present)
		record->mvendorid = number;

	/* Keeps the architecture's identity likewise. */
	present = sbi_csr_try_read_marchid(&number);
	record->marchid = 0;
	if (present)
		record->marchid = number;

	/* Keeps the implementation's identity likewise. */
	present = sbi_csr_try_read_mimpid(&number);
	record->mimpid = 0;
	if (present)
		record->mimpid = number;

	/* The supervisor takes the faults and interrupts it can handle, with none pending. */
	SBI_CSR_WRITE(SBI_CSR_MEDELEG, SBI_MEDELEG_VALUE);
	SBI_CSR_WRITE(SBI_CSR_MIDELEG, SBI_MIDELEG_VALUE);
	sbi_pending_change(0, SBI_MIP_SSIP | SBI_MIP_STIP);

	/* Quiet interrupt devices, and only then the software interrupt let in. */
	sbi_hart_init(hart, (uintptr_t)__stacks_start + (hart + 1U) * SBI_HART_STACK_SIZE);
	SBI_CSR_WRITE(SBI_CSR_MIE, SBI_MIP_MSIP);

	/* Succeeded: whether the firmware's memory is closed. */
	return closed;
}

/*
 * Sets the pair of PMP entries that close the firmware's memory, pmpaddr0
 * already naming it.  A hart without a second entry that holds gets the one
 * entry that opens all memory, as the supervisor could reach none otherwise.
 * Returns 1 when the firmware's memory is closed, else 0.
 *
 * Procedure referenced: Privileged Architecture 1.12, section 3.7 (physical
 * memory protection; an entry the hart lacks reads as zero).
 */
static int
protect_firmware(
	void)
{
	uint64_t address;
	uint64_t config;
	uint64_t open;
	int second;

	/* The Moonphaser SoC opens the range of its physical addresses alone. */
	open = SBI_PMPADDR_EVERYTHING;
	if (sbi_machine.sysregs_base != 0)
		open = SBI_PMPADDR_MP1;

	/* Writes both entries and keeps them if they read back as written. */
	second = sbi_csr_try_write_pmpaddr1(open);
	if (second) {
		sbi_csr_try_write_pmpcfg0(SBI_PMPCFG_CLOSED_THEN_ALL);
		SBI_CSR_READ(SBI_CSR_PMPADDR0, address);
		SBI_CSR_READ(SBI_CSR_PMPCFG0, config);
		if (address == SBI_PMPADDR_FIRMWARE && (config & SBI_PMPCFG_PAIR_MASK) == SBI_PMPCFG_CLOSED_THEN_ALL)
			return 1;
	}

	/* With one entry the firmware stays open: that entry gives all memory. */
	sbi_csr_try_write_pmpaddr0(SBI_PMPADDR_EVERYTHING);
	sbi_csr_try_write_pmpcfg0(SBI_PMPCFG_ALL);

	/* The firmware's memory is open. */
	return 0;
}

/*
 * Lets the supervisor run cbo.inval, cbo.clean and cbo.flush, and lets it
 * grant them to user code.
 *
 * cbo.inval is set to flush: a line written and not yet in memory, the
 * firmware's or another program's, then cannot be thrown away from below.  A
 * driver writes its buffer back before it hands it over, so a flush serves it.
 */
static void
open_cache_operations(
	void)
{
	uint64_t number;
	int present;

	/* A hart without the register has nothing to open. */
	present = sbi_csr_try_read_menvcfg(&number);
	if (!present)
		return;

	/* Changes the two fields alone. */
	number &= ~(uint64_t)SBI_ENVCFG_CBIE_MASK;
	number |= SBI_ENVCFG_CBIE_FLUSH | SBI_ENVCFG_CBCFE;
	sbi_csr_try_write_menvcfg(number);
}

/*
 * Tells whether the firmware may write the two words of a mailbox at address:
 * on an 8-byte boundary and outside the firmware's own memory.
 */
static int
mailbox_usable(
	uint64_t address)
{
	uint64_t reserved_end;

	/* A misaligned store would trap in machine mode. */
	if ((address & 7U) != 0)
		return 0;

	/* A store into the firmware would spoil it. */
	reserved_end = (uint64_t)SBI_FIRMWARE_BASE + SBI_RESERVED_SIZE;
	if (address < reserved_end && address + 2U * sizeof(uint64_t) > SBI_FIRMWARE_BASE)
		return 0;

	/* Succeeded: the mailbox can be written. */
	return 1;
}

/*
 * Calls the harts the tree releases through a mailbox, waits a while for
 * every expected hart, and closes the door on the late ones.
 *
 * Procedure referenced: Lumiere GPU repository,
 * fw/bootrom-moonphaser/boot.S (a waiting hart polls the mailbox's entry
 * word and jumps there with the word after it in a1).
 */
static void
collect_harts(
	uint64_t boot)
{
	volatile uint64_t *mailbox;
	struct sbi_wait wait;
	uint32_t hart;
	uint32_t waiting;
	uint32_t state;
	uint32_t expected;
	uint32_t called;
	int usable;
	int over;

	/* Calls each mailbox hart: its argument, then the entry, then an interrupt to wake it. */
	called = 0;
	for (hart = 0; hart < SBI_HART_MAX; hart++) {
		/* The boot hart is here, and a hart the tree does not name is left alone. */
		if (hart == boot || (sbi_machine.hart_present & (1U << hart)) == 0)
			continue;

		/* A hart with no mailbox comes by itself. */
		if (sbi_machine.release_address[hart] == 0)
			continue;

		/* A hart whose mailbox cannot be written is not called, and so is left out. */
		usable = mailbox_usable(sbi_machine.release_address[hart]);
		if (!usable) {
			sbi_uart_puts("SBI: hart ");
			sbi_uart_puthex(hart);
			sbi_uart_puts(" not called: its cpu-release-addr is not usable\n");
			continue;
		}

		/* The entry is written after the argument, as the entry is what the hart waits for. */
		mailbox = (volatile uint64_t *)(uintptr_t)sbi_machine.release_address[hart];
		mailbox[1] = 0;
		__asm__ volatile("fence rw, w" : : : "memory");
		mailbox[0] = (uintptr_t)sbi_release_entry;
		__asm__ volatile("fence rw, o" : : : "memory");

		/* Wakes it, with no request to carry out. */
		sbi_hart_send(1U << hart, 0U);
		called |= 1U << hart;
	}

	/*
	 * Waits until none is absent, or the time is up or the counter stands
	 * still; a hart still absent is then closed out and the boot goes on.
	 */
	sbi_timer_wait_begin(&wait, MAIN_ARRIVAL_US);
	for (;;) {
		/* Looks for a hart still to come. */
		waiting = 0;
		for (hart = 0; hart < SBI_HART_MAX; hart++) {
			state = __atomic_load_n(&sbi_hart_record(hart)->state, __ATOMIC_SEQ_CST);
			if (state == SBI_HART_ABSENT)
				waiting = 1;
		}

		/* Every expected hart is here. */
		if (!waiting)
			break;

		/* Gives up on the rest. */
		over = sbi_timer_wait_over(&wait);
		if (over)
			break;
	}

	/* A hart that has not come is closed out; one arriving now loses the race. */
	for (hart = 0; hart < SBI_HART_MAX; hart++) {
		expected = SBI_HART_ABSENT;
		__atomic_compare_exchange_n(&sbi_hart_record(hart)->state, &expected, SBI_HART_CLOSED, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	}

	/*
	 * The mailboxes are emptied: a hart back in the boot ROM after a reset
	 * must not jump into memory that is being reloaded.
	 */
	for (hart = 0; hart < SBI_HART_MAX; hart++) {
		/* Only a mailbox that was written. */
		if ((called & (1U << hart)) == 0)
			continue;

		/* Empties the entry first, then the argument. */
		mailbox = (volatile uint64_t *)(uintptr_t)sbi_machine.release_address[hart];
		mailbox[0] = 0;
		mailbox[1] = 0;
	}

	/* The mailboxes are empty in memory before anything can reboot the machine. */
	__asm__ volatile("fence rw, rw" : : : "memory");
}

/*
 * Stops the calling hart with no interrupt left to wake it, and says so in
 * its record, so that no hart waits for it to take a reset.
 */
static void
halt_for_good(
	void)
{
	struct sbi_hart *record;
	uint64_t hart;

	/* Marks the hart's own record. */
	hart = sbi_hart_current();
	record = sbi_hart_record(hart);
	__atomic_fetch_or(&record->flags, SBI_HART_HALTED, __ATOMIC_ACQ_REL);

	/* No interrupt wakes it again. */
	SBI_CSR_WRITE(SBI_CSR_MIE, 0);

	/* Sleeps for good. */
	for (;;)
		__asm__ volatile("wfi" : : : "memory");
}
