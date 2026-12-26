/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The types and functions of the machine-mode firmware.
 *
 * The firmware implements the RISC-V Supervisor Binary Interface for a
 * machine of up to SBI_HART_MAX harts.  It lives at SBI_FIRMWARE_BASE and
 * keeps SBI_RESERVED_SIZE bytes from there for itself and the device tree
 * it hands to the supervisor.
 */

#ifndef BOOTLOADER_SBI_SBI_H
#define BOOTLOADER_SBI_SBI_H

#include "csr.h"

/* The most harts the firmware runs; a hart with a larger number is parked. */
#define SBI_HART_MAX			8

/* The bytes of each hart's stack, which holds the trap frame. */
#define SBI_HART_STACK_SIZE		4096

/*
 * The memory the firmware occupies and the places it uses inside it.
 *
 * The first megabyte is the firmware's own image and stacks, the next half
 * megabyte the device tree's copy; the reservation covers two megabytes, up
 * to where the kernel is entered.
 */
#define SBI_FIRMWARE_BASE		0x80000000
#define SBI_RESERVED_SIZE		0x200000
#define SBI_DTB_ADDRESS			0x80100000
#define SBI_DTB_CAPACITY		0x80000
#define SBI_KERNEL_ADDRESS		0x80200000

/*
 * What the supervisor and user are kept out of where the hart has PMP: the
 * firmware's image and stacks, up to the device tree's copy, which they read.
 * SBI_PMPADDR_FIRMWARE is that range in the NAPOT form of pmpaddr.
 */
#define SBI_FIRMWARE_BYTES		(SBI_DTB_ADDRESS - SBI_FIRMWARE_BASE)
#define SBI_PMPADDR_FIRMWARE		((SBI_FIRMWARE_BASE >> 2) | ((SBI_FIRMWARE_BYTES >> 3) - 1))

/*
 * What the entry after it opens, in the same form: every address, or, on the
 * Moonphaser SoC, the 64 GiB from zero that its physical addresses span.
 */
#define SBI_PMPADDR_EVERYTHING		0xffffffffffffffff
#define SBI_PMPADDR_MP1			((0x1000000000 >> 3) - 1)

/* The offsets trap.S reads in struct sbi_hart, and the size of struct sbi_frame. */
#define SBI_HART_STACK_TOP		0
#define SBI_HART_SCRATCH		8
#define SBI_FRAME_BYTES			256

#ifndef __ASSEMBLER__

#include <stddef.h>
#include <stdint.h>

/* The specification version, implementation number and implementation version the base extension reports. */
#define SBI_SPEC_VERSION		0x02000000UL
#define SBI_IMPLEMENTATION_ID		0x5a425344UL
#define SBI_IMPLEMENTATION_VERSION	1UL

/* The requests one hart leaves in another's record before it raises the machine software interrupt. */
#define SBI_REQUEST_SSIP		0x1U
#define SBI_REQUEST_FENCE		0x2U
#define SBI_REQUEST_START		0x4U
#define SBI_REQUEST_RESET		0x8U

/*
 * The facts a hart records about itself for the others.
 *
 * ARRIVED is set once the hart runs the firmware, DEPARTED once it has left
 * for the reset vector, FAILED when it has stopped on a firmware error and
 * will serve no request but a reset again, SAYING while it prints why,
 * WAITS_RESET once it waits for nothing else than a reset, and HALTED once it
 * has stopped for good and serves nothing.
 */
#define SBI_HART_ARRIVED		0x1U
#define SBI_HART_DEPARTED		0x2U
#define SBI_HART_FAILED			0x4U
#define SBI_HART_WAITS_RESET		0x8U
#define SBI_HART_SAYING			0x10U
#define SBI_HART_HALTED			0x20U

/*
 * The hart states beside the specification's four: a hart that has not
 * arrived, and a hart that is not to be used (not in the tree, or too
 * late).  The specification's calls treat both as no such hart.
 */
#define SBI_HART_ABSENT			0x100U
#define SBI_HART_CLOSED			0x101U

/* The kinds of remote fence, numbered as the function IDs of the extension. */
#define SBI_FENCE_I			SBI_RFENCE_FENCE_I
#define SBI_FENCE_VMA			SBI_RFENCE_SFENCE_VMA
#define SBI_FENCE_VMA_ASID		SBI_RFENCE_SFENCE_VMA_ASID

/* The results of reading a device tree. */
#define SBI_DTB_OK			0
#define SBI_DTB_BAD			(-1)
#define SBI_DTB_NO_SPACE		(-2)
#define SBI_DTB_MISSING			(-3)
#define SBI_DTB_TRANSLATED		(-4)

/* What sbi_fetch_word() says about the instruction it was asked for. */
enum sbi_fetch_result {
	SBI_FETCH_OK,		/* the word was read */
	SBI_FETCH_RETRY,	/* the page went away: flush, serve and run it again */
	SBI_FETCH_REDIRECT	/* the word cannot be read: give the trap to the supervisor */
};

/*
 * The registers of the interrupted code, saved by trap.S.
 *
 * x[n] is register xn.  Register x0 is always zero, so its slot holds the
 * hart's record while the trap is handled.
 */
struct sbi_frame {
	uint64_t x[32];
};

/* The registers of the calling convention the SBI call uses, as indexes into sbi_frame. */
#define SBI_REG_A0			10
#define SBI_REG_A1			11
#define SBI_REG_A2			12
#define SBI_REG_A3			13
#define SBI_REG_A4			14
#define SBI_REG_A6			16
#define SBI_REG_A7			17

/*
 * What the device tree says of the machine.
 *
 * sbi_dtb_scan() fills it once on the boot hart, before any other hart
 * reads it; it does not change afterwards.
 */
struct sbi_machine {
	uint64_t memory_base;		/* the memory range that holds the firmware */
	uint64_t memory_size;
	uint64_t uart_base;		/* 0: no UART */
	uint32_t uart_shift;		/* the register stride, as a shift */
	uint32_t uart_width;		/* the bytes of one access, 1 or 4 */
	uint64_t clint_base;		/* required */
	uint32_t timebase;		/* required: the counter's frequency in hertz */
	uint32_t hart_present;		/* a bit per hart an enabled cpu node names */
	uint64_t release_address[SBI_HART_MAX];	/* 0: the hart arrives by itself */
	uint64_t test_base;		/* the sifive,test0 finisher, or 0 */
	uint64_t sysregs_base;		/* the mp1 system registers, or 0 */
	uint64_t reset_vector;		/* the mp1 boot ROM's entry, or 0 */
};

/*
 * One hart's record.
 *
 * It lives as long as the firmware.  While the hart runs the supervisor or
 * the user, mscratch holds its address; in the firmware mscratch is zero.
 * trap.S reads the first two fields at fixed offsets.
 */
struct sbi_hart {
	uint64_t stack_top;		/* the top of this hart's firmware stack */
	uint64_t scratch;		/* a register trap.S parks while it switches stacks */
	uint32_t id;			/* the hart number */
	uint32_t state;			/* the HSM state, atomic */
	uint32_t requests;		/* SBI_REQUEST_ bits, atomic */
	uint32_t flags;			/* SBI_HART_ facts, atomic */
	uint32_t scounteren;		/* the emulated register, where the hart has none */
	uint32_t has_scounteren;	/* 1: the hart has the register itself */
	uint64_t start_address;		/* where hart_start begins the hart */
	uint64_t start_opaque;		/* what hart_start hands it in a1 */
	uint64_t mvendorid;		/* 0 where the register is missing */
	uint64_t marchid;
	uint64_t mimpid;
};

/*
 * A wait that ends when its time has passed or the counter stands still, so
 * that a clock that has stopped holds no hart for good.
 */
struct sbi_wait {
	uint64_t start;		/* the counter when it began */
	uint64_t ticks;		/* how long it lasts */
	uint64_t last;		/* the counter as last read */
	uint32_t still;		/* the reads since it last moved */
};

/* trap.S reads the record and builds the frame by these numbers. */
_Static_assert(offsetof(struct sbi_hart, stack_top) == SBI_HART_STACK_TOP, "trap.S finds the stack's top elsewhere");
_Static_assert(offsetof(struct sbi_hart, scratch) == SBI_HART_SCRATCH, "trap.S finds the scratch word elsewhere");
_Static_assert(sizeof(struct sbi_frame) == SBI_FRAME_BYTES, "trap.S makes room for another frame");

/*
 * What an emulated CSR instruction reads and changes besides the registers.
 */
struct sbi_emulation {
	uint64_t time;			/* the counter's value now */
	uint32_t scounteren;		/* the hart's scounteren, real or shadow */
	uint32_t shadowed;		/* 1: the hart has no scounteren and writes go to the field */
};

/*
 * Reads width bytes (4 or 8) of RAM at address for sbi_fetch_word();
 * returns 0 when the address is not RAM.
 */
typedef int (*sbi_read_ram)(void *context, uint64_t address, unsigned width, uint64_t *number);

/*
 * The words start.S defines in .data, which the harts touch before the boot
 * hart has cleared .bss: the lottery that picks the boot hart, and the flag
 * the boot hart raises once .bss, the machine and the harts are ready.
 */
extern uint32_t sbi_boot_lottery;
extern uint32_t sbi_boot_ready;

/* The machine, filled by the boot hart before any other hart uses it. */
extern struct sbi_machine sbi_machine;

/*
 * The entries in start.S and trap.S.
 *
 * sbi_release_entry is where a hart released through a mailbox begins (a0
 * is its number).  sbi_enter_supervisor() returns from machine mode to pc
 * with a0 and a1, after the caller has set the supervisor's state.
 * sbi_jump() leaves the firmware for pc with translation and interrupts
 * off.  sbi_halt_entry stops a hart that traps before its stack is ready.
 * sbi_trap_entry is the trap vector.
 */
void sbi_release_entry(void);
__attribute__((noreturn)) void sbi_enter_supervisor(uint64_t pc, uint64_t a0, uint64_t a1);
__attribute__((noreturn)) void sbi_jump(uint64_t pc);
void sbi_halt_entry(void);
void sbi_trap_entry(void);

/*
 * The accesses that may trap on a hart that lacks the register.  Each
 * returns 1 when the instruction ran and 0 when it trapped; a read stores
 * the value only meaningfully when it returns 1.
 */
int sbi_csr_try_write_pmpaddr0(uint64_t number);
int sbi_csr_try_write_pmpaddr1(uint64_t number);
int sbi_csr_try_write_pmpcfg0(uint64_t number);
int sbi_csr_try_write_mcounteren(uint64_t number);
int sbi_csr_try_write_menvcfg(uint64_t number);
int sbi_csr_try_read_menvcfg(uint64_t *number);
int sbi_csr_try_read_scounteren(uint64_t *number);
int sbi_csr_try_read_mvendorid(uint64_t *number);
int sbi_csr_try_read_marchid(uint64_t *number);
int sbi_csr_try_read_mimpid(uint64_t *number);

/*
 * main.c.  sbi_boot() is the boot hart's C entry with the device tree the
 * loader gave (0 when the loader placed it at SBI_DTB_ADDRESS);
 * sbi_secondary() is every other hart's.  sbi_panic() stops the calling
 * hart for good after it says why on the UART; a hart the others know of
 * still leaves on a reset request.  It is made of sbi_panic_begin(), which
 * marks the hart failed and does not return for a hart already marked, and
 * sbi_panic_end(), so that a caller can say more in between.
 */
__attribute__((noreturn)) void sbi_boot(uint64_t hart, uint64_t dtb);
__attribute__((noreturn)) void sbi_secondary(uint64_t hart);
__attribute__((noreturn)) void sbi_panic(const char *text);
void sbi_panic_begin(void);
__attribute__((noreturn)) void sbi_panic_end(const char *text);

/*
 * trap.c.  sbi_trap() handles a trap taken from the supervisor or the user
 * and returns to it.  sbi_fault() reports a trap taken inside the firmware
 * and stops the hart.  sbi_pending_change() is the one way the firmware
 * changes mip: it sets and clears SSIP and STIP, and may be called only in
 * machine mode with interrupts closed.
 */
void sbi_pending_change(uint64_t set, uint64_t clear);
void sbi_trap(struct sbi_frame *frame);
__attribute__((noreturn)) void sbi_fault(uint64_t cause, uint64_t pc, uint64_t value);

/*
 * call.c.  sbi_call() handles the environment call in the frame; a0 and a1
 * carry the answer.  sbi_supervisor_range() tells whether the supervisor may
 * use the bytes of RAM from address.
 */
void sbi_call(struct sbi_frame *frame);
int sbi_supervisor_range(uint64_t address, uint64_t size);

/*
 * emulate.c.  sbi_emulate_csr() carries out word if it is a CSR
 * instruction the firmware stands in for, made from mode (SBI_MODE_USER or
 * SBI_MODE_SUPERVISOR); it returns 1 and updates the frame and the state,
 * or 0 and changes nothing.  sbi_fetch_word() reads the instruction at pc
 * through satp's translation.
 */
int sbi_emulate_csr(struct sbi_frame *frame, uint32_t word, unsigned mode, struct sbi_emulation *state);
enum sbi_fetch_result sbi_fetch_word(uint64_t satp, uint64_t pc, sbi_read_ram read, void *context, uint32_t *word);

/*
 * hart.c.  sbi_hart_init() prepares the record of the hart it names and
 * the hart's own interrupt devices.  sbi_hart_enter() sets the
 * supervisor's starting state and enters it at pc with the hart number in
 * a0 and a1 as given.  sbi_hart_start(), sbi_hart_stop() and
 * sbi_hart_status() are the HSM calls.  sbi_hart_send() leaves a request
 * for each hart of the set (a bit per hart) and serves the caller's own at
 * once.  sbi_hart_serve() takes and carries out the caller's requests and
 * returns the bits it took.  sbi_hart_running_set() keeps the harts of a
 * set that run a supervisor.  sbi_hart_fence() is the remote fence of the
 * set; start, size and asid mean what the extension says.
 * sbi_hart_release_fence() gives up the fence a failing hart holds; from
 * then every remote fence flushes everything.  The two waits hold a hart that
 * runs no supervisor: one until it is started, the other for good.
 */
struct sbi_hart *sbi_hart_record(uint64_t hart);
uint64_t sbi_hart_current(void);
void sbi_hart_init(uint64_t hart, uint64_t stack_top);
__attribute__((noreturn)) void sbi_hart_enter(uint64_t pc, uint64_t a1);
long sbi_hart_start(uint64_t hart, uint64_t address, uint64_t opaque);
__attribute__((noreturn)) void sbi_hart_stop(void);
long sbi_hart_status(uint64_t hart, long *state);
int sbi_hart_available(uint64_t hart);
uint32_t sbi_hart_available_set(void);
uint32_t sbi_hart_running_set(uint32_t set);
void sbi_hart_send(uint32_t set, uint32_t request);
uint32_t sbi_hart_serve(void);
void sbi_hart_fence(uint32_t set, unsigned kind, uint64_t start, uint64_t size, uint64_t asid);
void sbi_hart_release_fence(void);
__attribute__((noreturn)) void sbi_hart_wait_forever(void);
__attribute__((noreturn)) void sbi_hart_wait_closed(void);

/*
 * timer.c.  sbi_timer_init() records the CLINT and the counter's rate, and
 * decides how a timer interrupt reaches the supervisor.  sbi_timer_set()
 * arms the hart's next timer interrupt; sbi_timer_take() answers the
 * machine timer interrupt.  sbi_timer_quiet() disarms the hart.
 */
void sbi_timer_init(uint64_t clint_base, uint32_t timebase);
uint64_t sbi_timer_now(void);
int sbi_timer_ready(void);
void sbi_timer_set(uint64_t hart, uint64_t deadline);
void sbi_timer_take(uint64_t hart);
void sbi_timer_quiet(uint64_t hart);
void sbi_timer_wait_us(uint64_t microseconds);

/*
 * sbi_timer_wait_begin() starts a wait of the given time and
 * sbi_timer_wait_over() tells, each time round the caller's loop, whether it
 * has ended.
 */
void sbi_timer_wait_begin(struct sbi_wait *wait, uint64_t microseconds);
int sbi_timer_wait_over(struct sbi_wait *wait);

/*
 * uart.c.  The console of the machine.  With no UART the output is
 * dropped.  sbi_uart_puts() ends each line with a carriage return and a
 * line feed; sbi_uart_putc() sends the byte as it is.  sbi_uart_drop()
 * gives the console up for every hart, and sbi_uart_dropped() tells whether
 * it was; the two string writers ask, sbi_uart_putc() leaves it to its
 * caller.
 */
void sbi_uart_init(uint64_t base, uint32_t shift, uint32_t width);
void sbi_uart_putc(char byte);
void sbi_uart_puts(const char *text);
void sbi_uart_puthex(uint64_t number);
void sbi_uart_drop(void);
int sbi_uart_dropped(void);

/*
 * reset.c.  sbi_reset_supported() tells whether the machine can do the
 * reset type.  sbi_reset() carries it out and does not return; it returns
 * only with the error to report where a hart the reset needs is not there to
 * take it.
 * sbi_reset_depart() is what a hart does on a reset request.
 */
int sbi_reset_supported(uint32_t type);
long sbi_reset(uint32_t type);
__attribute__((noreturn)) void sbi_reset_depart(void);

/*
 * dtb.c.  sbi_dtb_check() accepts a tree only if every block of it lies
 * within the limit bytes given; the other functions take a tree it
 * accepted.  sbi_dtb_move() copies the tree to a place of capacity bytes.
 * sbi_dtb_reserve() adds a memory reservation in place.  sbi_dtb_scan()
 * reads what the firmware needs into *machine, which it fills as far as
 * the tree allows even when it refuses the tree.
 */
int sbi_dtb_check(const void *blob, size_t limit);
int sbi_dtb_move(void *destination, size_t capacity, const void *source);
int sbi_dtb_reserve(void *blob, size_t capacity, uint64_t base, uint64_t size);
int sbi_dtb_scan(const void *blob, struct sbi_machine *machine);

#endif

#endif
