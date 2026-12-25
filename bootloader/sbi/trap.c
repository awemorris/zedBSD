/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The traps the firmware takes from the supervisor and the user, and the
 * pending bits it hands them.
 *
 * Only the machine's own interrupts, the supervisor's environment calls and
 * illegal instructions reach the firmware; the rest are delegated.  An
 * illegal instruction is either one the firmware stands in for, a register
 * the hart lacks, or it is handed to the supervisor as if it had trapped
 * there.
 */

#include "sbi.h"

/* The bytes of an instruction the firmware emulates. */
#define TRAP_INSTRUCTION_BYTES		4U

static void handle_illegal(struct sbi_frame *frame);
static void redirect_to_supervisor(uint32_t word);
static int read_ram(void *context, uint64_t address, unsigned width, uint64_t *number);

/*
 * Sets and clears the supervisor's software and timer pending bits.
 *
 * It may be called only in machine mode with interrupts closed, on the hart
 * whose bits change.  mip is read, only SSIP and STIP are kept of it, and the
 * result is written whole, so SEIP's software bit is always written as zero.
 * The specification has a read-modify-write of mip use only the software
 * SEIP bit, but on some harts the interrupt controller's signal enters it, so
 * a csrs or csrc of mip while that signal is up would leave the software bit
 * set.
 *
 * Procedure referenced: Privileged Architecture 1.12, section 3.1.9 (mip,
 * and how its SEIP reads and is written).
 */
void
sbi_pending_change(
	uint64_t set,
	uint64_t clear)
{
	uint64_t pending;

	/* Keeps of mip only the two bits the firmware sets, changes them and writes the whole value back. */
	SBI_CSR_READ(SBI_CSR_MIP, pending);
	pending &= SBI_MIP_SSIP | SBI_MIP_STIP;
	pending |= set & (SBI_MIP_SSIP | SBI_MIP_STIP);
	pending &= ~clear;
	SBI_CSR_WRITE(SBI_CSR_MIP, pending);
}

/*
 * Handles a trap taken from below machine mode and returns to it.
 *
 * trap.S calls it with the interrupted registers in the frame and mscratch
 * zero.
 */
void
sbi_trap(
	struct sbi_frame *frame)
{
	uint64_t cause;
	uint64_t pc;
	uint64_t value;
	uint64_t hart;

	/* Reads why the trap was taken and where. */
	SBI_CSR_READ(SBI_CSR_MCAUSE, cause);
	SBI_CSR_READ(SBI_CSR_MEPC, pc);

	/* The interrupts are a request from another hart or this one's timer. */
	if ((cause & SBI_CAUSE_INTERRUPT) != 0) {
		hart = sbi_hart_current();

		/* Answers the machine interrupt that came. */
		switch (cause & ~SBI_CAUSE_INTERRUPT) {
		case SBI_CAUSE_MACHINE_SOFTWARE:
			/* Carries out what other harts asked. */
			sbi_hart_serve();

			/* The interrupted code goes on. */
			return;
		case SBI_CAUSE_MACHINE_TIMER:
			/* Passes the timer on to the supervisor. */
			sbi_timer_take(hart);

			/* The interrupted code goes on. */
			return;
		default:
			break;
		}
	} else if (cause == SBI_CAUSE_SUPERVISOR_ECALL) {
		/* The call returns past the ecall; a stop or reset never comes back. */
		SBI_CSR_WRITE(SBI_CSR_MEPC, pc + TRAP_INSTRUCTION_BYTES);
		sbi_call(frame);

		/* The supervisor goes on with the answer. */
		return;
	} else if (cause == SBI_CAUSE_ILLEGAL_INSTRUCTION) {
		/* Emulates the instruction or hands the trap on. */
		handle_illegal(frame);

		/* The trap is dealt with. */
		return;
	}

	/* Anything else should have gone to the supervisor. */
	SBI_CSR_READ(SBI_CSR_MTVAL, value);
	sbi_fault(cause, pc, value);
}

/*
 * Reports a trap the firmware cannot take and stops the hart.
 *
 * The UART or the CLINT may be what trapped; the second trap on the way
 * stops the hart without a word.
 */
void
sbi_fault(
	uint64_t cause,
	uint64_t pc,
	uint64_t value)
{
	/* Marks the hart before it touches any device. */
	sbi_panic_begin();

	/* Says what happened, for the one who reads the console. */
	sbi_uart_puts("SBI: trap cause ");
	sbi_uart_puthex(cause);
	sbi_uart_puts(" at ");
	sbi_uart_puthex(pc);
	sbi_uart_puts(" value ");
	sbi_uart_puthex(value);
	sbi_uart_puts("\n");

	/* Stops this hart for good. */
	sbi_panic_end("unexpected trap");
}

/*
 * Emulates the instruction that trapped as illegal, or gives the trap to the
 * supervisor.
 *
 * The word is taken from mtval where mtval holds the instruction; a hart
 * that reports the pc there instead leaves its low two bits zero, and the
 * word is read through the supervisor's translation.
 */
static void
handle_illegal(
	struct sbi_frame *frame)
{
	struct sbi_emulation state;
	struct sbi_hart *record;
	uint64_t value;
	uint64_t pc;
	uint64_t status;
	uint64_t satp;
	uint64_t scounteren;
	uint32_t word;
	unsigned mode;
	uint64_t hart;
	enum sbi_fetch_result fetched;
	int direct;
	int emulated;

	/* Reads what the trap reports and where it was taken. */
	SBI_CSR_READ(SBI_CSR_MTVAL, value);
	SBI_CSR_READ(SBI_CSR_MEPC, pc);

	/* A 32-bit instruction in mtval ends in 11 and fills no more than 32 bits. */
	direct = 0;
	if ((value & 3U) == 3U && (value >> 32) == 0)
		direct = 1;

#ifdef SBI_TEST_FORCE_WALK
	/* A test build walks the tables even where mtval holds the word. */
	direct = 0;
#endif

	/* Otherwise the word is read through the page tables. */
	word = (uint32_t)value;
	if (!direct) {
		/* Reads the instruction through the translation the hart ran it under. */
		SBI_CSR_READ(SBI_CSR_SATP, satp);
		fetched = sbi_fetch_word(satp, pc, read_ram, &sbi_machine, &word);
		if (fetched == SBI_FETCH_RETRY) {
			/* The page went away: this hart drops its translations and serves the sender before it runs on. */
			__asm__ volatile("sfence.vma" : : : "memory");
			sbi_hart_serve();

			/* The instruction runs again. */
			return;
		}

		/* A word that cannot be read leaves the trap to the supervisor. */
		if (fetched == SBI_FETCH_REDIRECT) {
			redirect_to_supervisor(0);

			/* The trap is the supervisor's now. */
			return;
		}
	}

	/* The mode the instruction ran in, and the registers the emulation reads. */
	SBI_CSR_READ(SBI_CSR_MSTATUS, status);
	mode = (unsigned)((status & SBI_STATUS_MPP_MASK) >> SBI_STATUS_MPP_SHIFT);
	hart = sbi_hart_current();
	record = sbi_hart_record(hart);
	state.time = sbi_timer_now();
	state.shadowed = 1;
	state.scounteren = record->scounteren;

	/* A hart with the register gives its real value, and no shadow is written. */
	if (record->has_scounteren) {
		SBI_CSR_READ(SBI_CSR_SCOUNTEREN, scounteren);
		state.shadowed = 0;
		state.scounteren = (uint32_t)scounteren;
	}

	/* A CSR instruction the firmware stands in for is done and stepped over. */
	emulated = sbi_emulate_csr(frame, word, mode, &state);
	if (emulated) {
		/* Keeps what the instruction wrote to the shadow. */
		if (state.shadowed)
			record->scounteren = state.scounteren;

		/* Steps past the instruction. */
		SBI_CSR_WRITE(SBI_CSR_MEPC, pc + TRAP_INSTRUCTION_BYTES);

		/* The interrupted code goes on. */
		return;
	}

	/* Every other instruction is the supervisor's to handle. */
	redirect_to_supervisor(word);
}

/*
 * Makes the trap look as though the supervisor had taken it: an illegal
 * instruction with the word in stval.
 *
 * Procedure referenced: Privileged Architecture 1.12, sections 4.1.1 and
 * 4.1.7 to 4.1.9 (what a supervisor trap writes to sstatus, sepc, scause
 * and stval).
 */
static void
redirect_to_supervisor(
	uint32_t word)
{
	uint64_t pc;
	uint64_t status;
	uint64_t supervisor;
	uint64_t vector;
	uint64_t set;
	unsigned mode;

	/* Reads the state the trap was taken in. */
	SBI_CSR_READ(SBI_CSR_MEPC, pc);
	SBI_CSR_READ(SBI_CSR_MSTATUS, status);
	SBI_CSR_READ(SBI_CSR_SSTATUS, supervisor);
	mode = (unsigned)((status & SBI_STATUS_MPP_MASK) >> SBI_STATUS_MPP_SHIFT);

	/* SPP is where it came from, SPIE the interrupt enable it had, SIE off. */
	set = 0;
	if (mode == SBI_MODE_SUPERVISOR)
		set |= SBI_STATUS_SPP;

	/* An interrupt enable the supervisor had is remembered. */
	if ((supervisor & SBI_STATUS_SIE) != 0)
		set |= SBI_STATUS_SPIE;

	/* Writes the three bits, leaving the rest of sstatus. */
	SBI_CSR_CLEAR(SBI_CSR_SSTATUS, SBI_STATUS_SPP | SBI_STATUS_SPIE | SBI_STATUS_SIE);
	SBI_CSR_SET(SBI_CSR_SSTATUS, set);

	/* The trap's facts. */
	SBI_CSR_WRITE(SBI_CSR_SEPC, pc);
	SBI_CSR_WRITE(SBI_CSR_SCAUSE, SBI_CAUSE_ILLEGAL_INSTRUCTION);
	SBI_CSR_WRITE(SBI_CSR_STVAL, word);

	/* Returns to the supervisor's trap vector, whatever its mode for interrupts. */
	SBI_CSR_CLEAR(SBI_CSR_MSTATUS, SBI_STATUS_MPP_MASK);
	SBI_CSR_SET(SBI_CSR_MSTATUS, SBI_STATUS_MPP_SUPERVISOR);
	SBI_CSR_READ(SBI_CSR_STVEC, vector);
	SBI_CSR_WRITE(SBI_CSR_MEPC, vector & ~(uint64_t)3U);
}

/* Reads 4 or 8 aligned bytes of the machine's memory, for the page walk. */
static int
read_ram(
	void *context,
	uint64_t address,
	unsigned width,
	uint64_t *number)
{
	const struct sbi_machine *machine;
	uint64_t offset;

	/* The access must be aligned and not start below the memory. */
	machine = context;
	if ((address & (width - 1U)) != 0 || address < machine->memory_base)
		return 0;

	/* Nor may it end beyond the memory. */
	offset = address - machine->memory_base;
	if (offset >= machine->memory_size || width > machine->memory_size - offset)
		return 0;

	/* Reads the width asked. */
	if (width == 8U)
		*number = *(const volatile uint64_t *)(uintptr_t)address;
	else
		*number = *(const volatile uint32_t *)(uintptr_t)address;

	/* Succeeded: the bytes are read. */
	return 1;
}
