/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's user fault handler on the host for the page faults the
 * address space refuses, and checks the signal each one makes.
 *
 * The kernel source src/kern/fault.c is included into this file, so the
 * handler runs as it is built.  The address space is a model whose fault
 * reports the errno a case chose; the signal the handler sends is recorded.
 *
 * It checks that a fault refused for what is behind the mapping (no data past
 * the end of a file, no storage for a store, a read that failed) makes SIGBUS
 * with BUS_ADRERR, that a fault refused for the address or the access makes
 * SIGSEGV, both with the faulting address, and that a resolved fault makes no
 * signal.
 *
 * Build and run from the top of the tree:
 *   sh tests/user-fault-signal-host-test.sh
 *
 * The last line is "user-fault-signal-host-test: PASS".
 */

#include "../src/kern/fault.c"

int printf(const char *, ...);
void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The address every case faults at. */
#define FAULT_ADDRESS	((uintptr_t)0x2345U)

volatile struct user_fault_probe user_fault_probe;

static struct process process;
static struct thread thread;
static char space_model;

/* What the fault of the address space reports, and the signal the handler sends. */
static int fault_error;
static int irq_on;
static unsigned signals_sent;
static int sent_signo;
static int sent_code;
static uintptr_t sent_address;

struct thread *
thread_current(void)
{
	return &thread;
}

bool
hal_irq_disable(void)
{
	bool was;

	was = irq_on != 0;
	irq_on = 0;
	return was;
}

void hal_irq_enable(void) { irq_on = 1; }
void sched_accounting_kernel_enter(void) { }
void sched_accounting_kernel_leave(void) { }

int
vmspace_fault_user(struct vmspace *vm, uintptr_t address, uint32_t required)
{
	CHECK(vm == (struct vmspace *)&space_model);
	CHECK(address == FAULT_ADDRESS);
	CHECK(required == HAL_SPACE_WRITE);
	return fault_error;
}

int
signal_send_fault_info(struct thread *target, int signo,
    const struct signal_info *info)
{
	CHECK(target == &thread);
	signals_sent++;
	sent_signo = signo;
	sent_code = info->code;
	sent_address = info->address;
	return 0;
}

/* Takes one store fault of a user instruction that the address space reports error for. */
static void
store_fault(int error)
{
	int result;

	process.vmspace = (struct vmspace *)&space_model;
	thread.proc = &process;
	fault_error = error;
	irq_on = 0;
	signals_sent = 0;
	sent_signo = 0;
	sent_code = 0;
	sent_address = 0;
	result = kernel_user_fault_handler(HAL_TRAP_CAUSE_PAGE_FAULT,
	    HAL_TRAP_MODE_WRITE, 0x1000U, FAULT_ADDRESS, 14U, 0U);
	CHECK(result == HAL_TRAP_RET_SUCCESS);
	CHECK(irq_on == 0);
}

/* What is behind the mapping cannot be had: SIGBUS at the address. */
static void
test_bus(void)
{
	static const int errors[] = {
		ENXIO, ENOSPC, EDQUOT, EROFS, EFBIG, EIO, EBUSY
	};
	unsigned index;

	for (index = 0; index < sizeof(errors) / sizeof(errors[0]); index++) {
		store_fault(errors[index]);
		printf("errno %d: signal %d code %d\n", errors[index], sent_signo, sent_code);
		fflush(NULL);
		CHECK(signals_sent == 1);
		CHECK(sent_signo == SIGBUS);
		CHECK(sent_code == BUS_ADRERR);
		CHECK(sent_address == FAULT_ADDRESS);
	}
}

/* The address or the access is refused: SIGSEGV at the address. */
static void
test_segv(void)
{
	store_fault(EFAULT);
	CHECK(signals_sent == 1);
	CHECK(sent_signo == SIGSEGV);
	CHECK(sent_code == SEGV_MAPERR);
	CHECK(sent_address == FAULT_ADDRESS);

	store_fault(EACCES);
	CHECK(signals_sent == 1);
	CHECK(sent_signo == SIGSEGV);
	CHECK(sent_code == SEGV_ACCERR);
	CHECK(sent_address == FAULT_ADDRESS);
}

/* A resolved fault makes no signal. */
static void
test_resolved(void)
{
	store_fault(0);
	CHECK(signals_sent == 0);
}

int
main(void)
{
	test_bus();
	test_segv();
	test_resolved();
	printf("user-fault-signal-host-test: PASS\n");
	return 0;
}
