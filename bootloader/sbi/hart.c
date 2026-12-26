/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The harts: their records, their states and the requests they make of one
 * another.
 *
 * A hart asks another by setting bits in that hart's record and raising its
 * machine software interrupt.  The receiver clears the interrupt first and
 * then takes the bits, so a request made in between raises it again.  Every
 * hart that waits in the firmware, for the fence lock, for a fence to
 * finish, or because it runs no supervisor, keeps serving its own requests,
 * so two harts that ask each other never wait for good.
 *
 * Procedure referenced: RISC-V Supervisor Binary Interface Specification
 * 2.0, chapters 7, 8 and 9 (what an IPI, a remote fence and the hart state
 * calls promise).
 */

#include "sbi.h"

/* The CLINT's software interrupt word of a hart is at four bytes times its number. */
#define HART_MSIP_STRIDE		4U

/* The bytes of a page and the most pages a fence names before it flushes everything. */
#define HART_PAGE_SHIFT			12
#define HART_FENCE_MAX_PAGES		64U

/* How long a target is given to take its request once a holder has failed. */
#define HART_FENCE_TAKE_US		100000U

/*
 * The one remote fence in progress.  Only the holder of hart_fence_lock
 * writes it, before it raises the targets; the targets read it until they
 * clear their bit of hart_fence_pending.  Once a holder has failed, the record
 * is neither written nor read again (hart_fence_abandoned).
 */
struct hart_fence {
	unsigned kind;		/* a SBI_FENCE_ value */
	int whole;		/* 1: the whole address space */
	uint64_t address;	/* the first page */
	uint64_t pages;		/* the pages from there */
	uint64_t asid;		/* the address space, for the ASID form */
};

/* The records, one per hart, alive as long as the firmware. */
static struct sbi_hart hart_records[SBI_HART_MAX];

/*
 * The lock that lets one hart at a time run a remote fence (0: free, else the
 * holder's number plus 1), the fence it runs, and a bit per hart that has not
 * yet run it.
 */
static uint32_t hart_fence_lock;
static struct hart_fence hart_fence_request;
static uint32_t hart_fence_pending;

/*
 * Set once a hart gave up the fence lock on its way to stop: its targets may
 * still be running its fence, so the record cannot be written under them, and
 * from then every fence flushes everything.  It lives in .bss, which a restart
 * clears.
 */
static uint32_t hart_fence_abandoned;

static void describe_fence(unsigned kind, uint64_t start, uint64_t size, uint64_t asid);
static void apply_fence(void);
static void wait_for_takes(uint32_t targets);
static uint32_t failed_harts(void);
static void raise_software(uint64_t hart);
static void clear_software(uint64_t hart);
static uint32_t take_requests(struct sbi_hart *record);

/*
 * Gives the record of a hart below SBI_HART_MAX.
 */
struct sbi_hart *
sbi_hart_record(
	uint64_t hart)
{
	/* Succeeded: the hart's own slot. */
	return &hart_records[hart];
}

/*
 * Reads the number of the calling hart.
 */
uint64_t
sbi_hart_current(
	void)
{
	uint64_t hart;

	/* Each hart's number is in mhartid. */
	SBI_CSR_READ(SBI_CSR_MHARTID, hart);

	/* Succeeded: the hart's number. */
	return hart;
}

/*
 * Fills the calling hart's record and leaves its software and timer
 * interrupts quiet.
 */
void
sbi_hart_init(
	uint64_t hart,
	uint64_t stack_top)
{
	struct sbi_hart *record;

	/* Records what trap.S reads, and the number. */
	record = &hart_records[hart];
	record->stack_top = stack_top;
	record->id = (uint32_t)hart;

	/* Nothing from before a restart may interrupt the hart. */
	clear_software(hart);
	sbi_timer_quiet(hart);
}

/*
 * Sets the supervisor's starting state on the calling hart and enters it at
 * pc with the hart's number in a0 and a1 as given.
 *
 * The hart is declared started before it flushes, so that a fence sent to
 * it after the flush cannot be skipped as sent to a stopped hart.
 *
 * Procedure referenced: SBI Specification 2.0, section 9.1 (the register
 * state a started hart enters with).
 */
void
sbi_hart_enter(
	uint64_t pc,
	uint64_t a1)
{
	struct sbi_hart *record;
	uint64_t hart;

	/* Finds the calling hart's record. */
	hart = sbi_hart_current();
	record = &hart_records[hart];

	/*
	 * Machine mode returns to the supervisor, and nothing of the earlier
	 * run is kept.  The SIE and SPIE bits are not written through mstatus:
	 * sstatus is their way in.
	 */
	SBI_CSR_CLEAR(SBI_CSR_MSTATUS,
		      SBI_STATUS_MIE | SBI_STATUS_MPIE | SBI_STATUS_MPP_MASK | SBI_STATUS_FS |
		      SBI_STATUS_MPRV | SBI_STATUS_SUM | SBI_STATUS_MXR | SBI_STATUS_TVM |
		      SBI_STATUS_TW | SBI_STATUS_TSR);
	SBI_CSR_SET(SBI_CSR_MSTATUS, SBI_STATUS_MPP_SUPERVISOR);
	SBI_CSR_CLEAR(SBI_CSR_SSTATUS, SBI_STATUS_SIE | SBI_STATUS_SPIE | SBI_STATUS_SPP);

	/* No translation, and only the machine software interrupt let in. */
	SBI_CSR_WRITE(SBI_CSR_SATP, 0);
	__asm__ volatile("sfence.vma" : : : "memory");
	SBI_CSR_WRITE(SBI_CSR_MIE, SBI_MIP_MSIP);
	sbi_pending_change(0, SBI_MIP_SSIP | SBI_MIP_STIP);
	sbi_timer_quiet(hart);
	record->scounteren = 0;

	/* A real scounteren, which the last run may have opened, is closed too. */
	if (record->has_scounteren)
		SBI_CSR_WRITE(SBI_CSR_SCOUNTEREN, 0);

	/* Declares the hart started, then forgets what it cached before. */
	__atomic_store_n(&record->state, SBI_HSM_STARTED, __ATOMIC_SEQ_CST);
	__asm__ volatile("fence rw, rw\n\tfence.i\n\tsfence.vma" : : : "memory");

	/* The trap vector finds the hart's record in mscratch from here on. */
	SBI_CSR_WRITE(SBI_CSR_MSCRATCH, (uintptr_t)record);

	/* Leaves machine mode for the supervisor. */
	sbi_enter_supervisor(pc, hart, a1);
}

/*
 * Starts a stopped hart at address with opaque in a1.
 *
 * The address must be RAM the supervisor may run, on a 4-byte boundary.  A
 * hart that stopped on a firmware error is refused: it takes no start.
 */
long
sbi_hart_start(
	uint64_t hart,
	uint64_t address,
	uint64_t opaque)
{
	struct sbi_hart *record;
	uint32_t expected;
	uint32_t flags;
	int available;
	int usable;
	int claimed;

	/* Refuses a hart there is none of. */
	available = sbi_hart_available(hart);
	if (!available)
		return SBI_ERR_INVALID_PARAM;

	/* Refuses an address the supervisor may not start at. */
	usable = sbi_supervisor_range(address, 4U);
	if (!usable || (address & 3U) != 0)
		return SBI_ERR_INVALID_ADDRESS;

	/* A hart that failed would never begin. */
	record = &hart_records[hart];
	flags = __atomic_load_n(&record->flags, __ATOMIC_ACQUIRE);
	if ((flags & SBI_HART_FAILED) != 0)
		return SBI_ERR_FAILED;

	/* Claims the stopped hart; another caller loses here. */
	expected = SBI_HSM_STOPPED;
	claimed = __atomic_compare_exchange_n(&record->state, &expected, SBI_HSM_START_PENDING, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	if (!claimed)
		return SBI_ERR_ALREADY_AVAILABLE;

	/* Leaves where to begin, then asks the hart to. */
	record->start_address = address;
	record->start_opaque = opaque;
	sbi_hart_send(1U << hart, SBI_REQUEST_START);

	/* Succeeded: the hart is on its way. */
	return SBI_SUCCESS;
}

/*
 * Stops the calling hart until another starts it.
 */
void
sbi_hart_stop(
	void)
{
	struct sbi_hart *record;
	uint64_t hart;

	/* Declares the calling hart on its way to a stop. */
	hart = sbi_hart_current();
	record = &hart_records[hart];
	__atomic_store_n(&record->state, SBI_HSM_STOP_PENDING, __ATOMIC_SEQ_CST);

	/* Nothing of the supervisor's run may wake or interrupt it. */
	sbi_timer_quiet(hart);
	sbi_pending_change(0, SBI_MIP_SSIP | SBI_MIP_STIP);

	/* The enables the supervisor set in sie are bits of mie: only the request's is kept. */
	SBI_CSR_WRITE(SBI_CSR_MIE, SBI_MIP_MSIP);

	/* The state says stopped only after all the cleaning, so a start cannot run into it. */
	__atomic_store_n(&record->state, SBI_HSM_STOPPED, __ATOMIC_SEQ_CST);

	/* Waits for a start, serving what the others ask. */
	sbi_hart_wait_forever();
}

/*
 * Reports the HSM state of a hart.
 */
long
sbi_hart_status(
	uint64_t hart,
	long *state)
{
	int available;

	/* Refuses a hart there is none of. */
	available = sbi_hart_available(hart);
	if (!available)
		return SBI_ERR_INVALID_PARAM;

	/* Reads the state as it is now. */
	*state = __atomic_load_n(&hart_records[hart].state, __ATOMIC_SEQ_CST);

	/* Succeeded: the state is the caller's. */
	return SBI_SUCCESS;
}

/*
 * Tells whether the number names a hart the supervisor may use.
 */
int
sbi_hart_available(
	uint64_t hart)
{
	uint32_t state;

	/* A number beyond the table names no hart. */
	if (hart >= SBI_HART_MAX)
		return 0;

	/* A hart that did not arrive, or was closed, is no hart to the supervisor. */
	state = __atomic_load_n(&hart_records[hart].state, __ATOMIC_SEQ_CST);
	if (state > SBI_HSM_STOP_PENDING)
		return 0;

	/* Succeeded: the hart is in one of the specification's states. */
	return 1;
}

/*
 * Gives the harts the supervisor may use, a bit each.
 */
uint32_t
sbi_hart_available_set(
	void)
{
	uint32_t set;
	uint32_t hart;
	int available;

	/* Adds each available hart's bit. */
	set = 0;
	for (hart = 0; hart < SBI_HART_MAX; hart++) {
		available = sbi_hart_available(hart);
		if (available)
			set |= 1U << hart;
	}

	/* Succeeded: the set. */
	return set;
}

/*
 * Gives the harts of the set that run a supervisor: started, or stopping.
 *
 * A stopped or starting hart needs no IPI or fence, as it flushes all its
 * translations when it starts.
 */
uint32_t
sbi_hart_running_set(
	uint32_t set)
{
	uint32_t running;
	uint32_t hart;
	uint32_t state;

	/* A fence or an IPI must not be ordered before what the caller wrote. */
	__asm__ volatile("fence rw, rw" : : : "memory");

	/* Keeps the started and stopping harts. */
	running = 0;
	for (hart = 0; hart < SBI_HART_MAX; hart++) {
		/* A hart outside the set is not asked about. */
		if ((set & (1U << hart)) == 0)
			continue;

		/* A stopping hart may still be running supervisor code. */
		state = __atomic_load_n(&hart_records[hart].state, __ATOMIC_SEQ_CST);
		if (state == SBI_HSM_STARTED || state == SBI_HSM_STOP_PENDING)
			running |= 1U << hart;
	}

	/* Succeeded: the harts to reach. */
	return running;
}

/*
 * Leaves a request for each hart of the set and serves the caller's own at
 * once.
 */
void
sbi_hart_send(
	uint32_t set,
	uint32_t request)
{
	uint64_t self;
	uint32_t hart;

	/* Finds which hart is asking. */
	self = sbi_hart_current();

	/* Records the request before raising the interrupt that announces it. */
	for (hart = 0; hart < SBI_HART_MAX; hart++) {
		/* The caller is served below. */
		if ((set & (1U << hart)) == 0 || hart == self)
			continue;

		/* Leaves the bit, then interrupts. */
		__atomic_fetch_or(&hart_records[hart].requests, request, __ATOMIC_ACQ_REL);
		__asm__ volatile("fence rw, o" : : : "memory");
		raise_software(hart);
	}

	/* The caller's own share is done here rather than through an interrupt. */
	if ((set & (1U << self)) != 0) {
		__atomic_fetch_or(&hart_records[self].requests, request, __ATOMIC_ACQ_REL);
		sbi_hart_serve();
	}
}

/*
 * Takes the calling hart's requests and carries them out; returns the bits
 * taken.
 *
 * A reset request does not return.  A start request is left to the caller
 * that waits for it.
 */
uint32_t
sbi_hart_serve(
	void)
{
	struct sbi_hart *record;
	uint64_t self;
	uint32_t bits;

	/* Takes what was asked of the calling hart. */
	self = sbi_hart_current();
	record = &hart_records[self];
	bits = take_requests(record);

	/* Runs the remote fence, then tells the sender this hart is done. */
	if ((bits & SBI_REQUEST_FENCE) != 0) {
		apply_fence();
		__atomic_fetch_and(&hart_fence_pending, ~(1U << self), __ATOMIC_ACQ_REL);
	}

	/* An IPI is the supervisor's software interrupt. */
	if ((bits & SBI_REQUEST_SSIP) != 0)
		sbi_pending_change(SBI_MIP_SSIP, 0);

	/* A reset takes the hart out of the firmware for good. */
	if ((bits & SBI_REQUEST_RESET) != 0)
		sbi_reset_depart();

	/* Succeeded: what was asked. */
	return bits;
}

/*
 * Runs a remote fence on the harts of the set and returns once each has run
 * it.
 *
 * The caller waits its turn for the single fence record, and every wait
 * serves the caller's own requests.  A target that failed will never run
 * it, so it is not waited for.
 */
void
sbi_hart_fence(
	uint32_t set,
	unsigned kind,
	uint64_t start,
	uint64_t size,
	uint64_t asid)
{
	uint64_t self;
	uint32_t targets;
	uint32_t held;
	uint32_t pending;
	uint32_t failed;
	uint32_t abandoned;
	int taken;

	/* Finds which hart is asking. */
	self = sbi_hart_current();

	/* Takes the fence record, serving requests while another holds it. */
	for (;;) {
		held = 0;
		taken = __atomic_compare_exchange_n(&hart_fence_lock, &held, (uint32_t)self + 1U, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
		if (taken)
			break;

		/* The holder may be waiting for this hart. */
		sbi_hart_serve();
	}

	/* Describes the fence, unless the record was given up. */
	abandoned = __atomic_load_n(&hart_fence_abandoned, __ATOMIC_ACQUIRE);
	if (!abandoned)
		describe_fence(kind, start, size, asid);

	/* Asks the running harts other than this one. */
	targets = sbi_hart_running_set(set) & ~(1U << self);
	__atomic_store_n(&hart_fence_pending, targets, __ATOMIC_RELEASE);
	sbi_hart_send(targets, SBI_REQUEST_FENCE);

	/* This hart's own share is run directly. */
	if ((set & (1U << self)) != 0)
		apply_fence();

	/* Waits for the others, serving the requests they make meanwhile. */
	for (;;) {
		pending = __atomic_load_n(&hart_fence_pending, __ATOMIC_ACQUIRE);
		failed = failed_harts();
		if ((pending & ~failed) == 0)
			break;

		/* A target may be waiting for this hart. */
		sbi_hart_serve();
	}

	/*
	 * After a holder failed, a target's run of that holder's request may
	 * clear its bit before it has taken this one: each is waited for until
	 * it has taken this one too, after which it flushes before it returns to
	 * the supervisor.
	 */
	if (abandoned)
		wait_for_takes(targets);

	/* The record is free for the next fence. */
	__atomic_store_n(&hart_fence_lock, 0U, __ATOMIC_RELEASE);
}

/*
 * Gives up the fence lock if the calling hart holds it, as a hart that fails
 * will not come back to release it, and gives up the record with it.
 */
void
sbi_hart_release_fence(
	void)
{
	uint64_t self;
	uint32_t held;

	/* Only this hart can free a lock that holds its number. */
	self = sbi_hart_current();
	held = __atomic_load_n(&hart_fence_lock, __ATOMIC_RELAXED);
	if (held != (uint32_t)self + 1U)
		return;

	/* The record is marked before the lock is free, so that the next holder sees it. */
	__atomic_store_n(&hart_fence_abandoned, 1U, __ATOMIC_RELEASE);
	__atomic_store_n(&hart_fence_lock, 0U, __ATOMIC_RELEASE);
}

/*
 * Waits, stopped, for a start; every other request is served as it comes.
 */
void
sbi_hart_wait_forever(
	void)
{
	struct sbi_hart *record;
	uint64_t self;
	uint32_t bits;

	/* Finds the calling hart's record. */
	self = sbi_hart_current();
	record = &hart_records[self];

	/* Serves before it sleeps: an interrupt raised meanwhile wakes the wfi. */
	for (;;) {
		bits = sbi_hart_serve();
		if ((bits & SBI_REQUEST_START) != 0)
			sbi_hart_enter(record->start_address, record->start_opaque);

		/* Sleeps until the next request. */
		__asm__ volatile("wfi" : : : "memory");
	}
}

/*
 * Keeps a hart that is not to be used, or that failed, out of the way; only a
 * reset is served.
 */
void
sbi_hart_wait_closed(
	void)
{
	struct sbi_hart *record;
	uint64_t self;
	uint32_t bits;

	/* Finds the calling hart's record. */
	self = sbi_hart_current();
	record = &hart_records[self];

	/* A hart that must reach this one for a reboot can see that it will. */
	__atomic_fetch_or(&record->flags, SBI_HART_WAITS_RESET, __ATOMIC_ACQ_REL);

	/* Sleeps until asked, and leaves only for a reset. */
	for (;;) {
		bits = take_requests(record);
		if ((bits & SBI_REQUEST_RESET) != 0)
			sbi_reset_depart();

		/* Sleeps until the next request. */
		__asm__ volatile("wfi" : : : "memory");
	}
}

/* Writes the fence record the targets read. */
static void
describe_fence(
	unsigned kind,
	uint64_t start,
	uint64_t size,
	uint64_t asid)
{
	uint64_t end;
	uint64_t pages;

	/* The kind is taken as given, the address space cut to the bits it has. */
	hart_fence_request.kind = kind;
	hart_fence_request.asid = asid & SBI_SATP_ASID_MASK;

	/*
	 * The whole space for a size of zero or of all ones (the specification's
	 * forms, a zero size of any start included, as flushing more is
	 * harmless), for a range that wraps, and for one too long to walk.
	 */
	end = start + size;
	pages = 0;
	hart_fence_request.whole = 0;
	if (size == 0 ||
	    size == ~(uint64_t)0 ||
	    end < start)
		hart_fence_request.whole = 1;
	else
		pages = ((end - 1U) >> HART_PAGE_SHIFT) - (start >> HART_PAGE_SHIFT) + 1U;

	/* A long range costs more page by page than all at once. */
	if (pages > HART_FENCE_MAX_PAGES)
		hart_fence_request.whole = 1;

	/* The range in pages, its start rounded down. */
	hart_fence_request.address = start & ~(uint64_t)((1U << HART_PAGE_SHIFT) - 1U);
	hart_fence_request.pages = pages;
}

/* Runs the recorded fence on the calling hart. */
static void
apply_fence(
	void)
{
	uint64_t address;
	uint64_t index;
	uint32_t abandoned;

	/* A record given up is not read: everything is flushed. */
	abandoned = __atomic_load_n(&hart_fence_abandoned, __ATOMIC_ACQUIRE);
	if (abandoned) {
		__asm__ volatile("fence.i\n\tsfence.vma" : : : "memory");

		/* Every kind of fence is covered. */
		return;
	}

	/* An instruction fence covers the whole hart. */
	if (hart_fence_request.kind == SBI_FENCE_I) {
		__asm__ volatile("fence.i" : : : "memory");

		/* Nothing more is flushed for it. */
		return;
	}

	/* The whole space, of every address space or of one. */
	if (hart_fence_request.whole) {
		/* Only the ASID form names the address space. */
		if (hart_fence_request.kind == SBI_FENCE_VMA)
			__asm__ volatile("sfence.vma" : : : "memory");
		else
			__asm__ volatile("sfence.vma x0, %0" : : "r"(hart_fence_request.asid) : "memory");

		/* The range is inside what was flushed. */
		return;
	}

	/* The range, a page at a time. */
	address = hart_fence_request.address;
	for (index = 0; index < hart_fence_request.pages; index++) {
		/* Flushes the page, in every address space or the one named. */
		if (hart_fence_request.kind == SBI_FENCE_VMA)
			__asm__ volatile("sfence.vma %0, x0" : : "r"(address) : "memory");
		else
			__asm__ volatile("sfence.vma %0, %1" : : "r"(address), "r"(hart_fence_request.asid) : "memory");

		/* Steps to the next page. */
		address += 1U << HART_PAGE_SHIFT;
	}
}

/*
 * Waits until each target has taken its fence request or has failed, serving
 * the requests made meanwhile.  The wait ends after a while, or where the
 * counter stands still, so that a target that takes nothing cannot hold the
 * caller.
 */
static void
wait_for_takes(
	uint32_t targets)
{
	struct sbi_wait wait;
	uint32_t untaken;
	uint32_t requests;
	uint32_t failed;
	uint32_t hart;
	int over;

	/* Polls the targets' requests until none still holds a fence. */
	sbi_timer_wait_begin(&wait, HART_FENCE_TAKE_US);
	for (;;) {
		/* Looks for a target that has not taken it. */
		untaken = 0;
		for (hart = 0; hart < SBI_HART_MAX; hart++) {
			requests = __atomic_load_n(&hart_records[hart].requests, __ATOMIC_ACQUIRE);
			if ((targets & (1U << hart)) != 0 && (requests & SBI_REQUEST_FENCE) != 0)
				untaken |= 1U << hart;
		}

		/* A failed hart will take nothing. */
		failed = failed_harts();
		if ((untaken & ~failed) == 0)
			break;

		/* Gives up when the time is up. */
		over = sbi_timer_wait_over(&wait);
		if (over)
			break;

		/* A target may be waiting for this hart. */
		sbi_hart_serve();
	}
}

/* Gives the harts that stopped on a firmware error, a bit each. */
static uint32_t
failed_harts(
	void)
{
	uint32_t failed;
	uint32_t hart;
	uint32_t flags;

	/* Adds each failed hart's bit. */
	failed = 0;
	for (hart = 0; hart < SBI_HART_MAX; hart++) {
		flags = __atomic_load_n(&hart_records[hart].flags, __ATOMIC_ACQUIRE);
		if ((flags & SBI_HART_FAILED) != 0)
			failed |= 1U << hart;
	}

	/* Succeeded: the set. */
	return failed;
}

/* Raises a hart's machine software interrupt. */
static void
raise_software(
	uint64_t hart)
{
	*(volatile uint32_t *)(uintptr_t)(sbi_machine.clint_base + HART_MSIP_STRIDE * hart) = 1U;
}

/* Drops a hart's machine software interrupt. */
static void
clear_software(
	uint64_t hart)
{
	*(volatile uint32_t *)(uintptr_t)(sbi_machine.clint_base + HART_MSIP_STRIDE * hart) = 0;
}

/*
 * Drops the software interrupt and then takes the request bits.
 *
 * The order matters: a sender records its bit before it raises the
 * interrupt, so a bit set after this exchange raises the interrupt again.
 */
static uint32_t
take_requests(
	struct sbi_hart *record)
{
	uint32_t bits;

	/* Drops the interrupt, then takes the bits, in that order. */
	clear_software(record->id);
	__asm__ volatile("fence o, rw" : : : "memory");
	bits = __atomic_exchange_n(&record->requests, 0U, __ATOMIC_ACQ_REL);

	/* Succeeded: what was asked. */
	return bits;
}
