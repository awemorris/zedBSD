/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entries the HAL calls for a trap it cannot finish itself.
 *
 * The HAL reports every user-mode interrupt and fault to
 * kernel_user_fault_handler().  A page fault is first offered to the address
 * space; every other fault, or a page fault the address space rejects,
 * becomes a signal.  A fault of the kernel's own mode goes to
 * kernel_sys_fault_handler(), which gives it to the panic path.
 */

#include "kern/fpe-code.h"
#include "kern/user-probe.h"
#include "kern/process.h"
#include "kern/sched.h"
#include "kern/signal.h"
#include "kern/thread.h"
#include "kern/vmspace.h"
#include "kern/panic.h"

#include <uapi/errno.h>
#include <hal/hal.h>

/* Forward declarations. */
static int page_fault_is_bus(int error);
static int fault_fpe_code(uintptr_t vector, uintptr_t error_code);

/*
 * Handles a user-mode fault.
 *
 * A page fault that the address space resolves is retried transparently.
 * Every other fault is recorded in the fault probe and delivered to the
 * faulting thread as the matching signal.
 */
int
kernel_user_fault_handler(
	enum hal_trap_cause cause,
	enum hal_trap_mode mode,
	uintptr_t pc,
	uintptr_t address,
	uintptr_t vector,
	uintptr_t error_code)
{
	struct thread *thread;
	struct signal_info info;
	uint32_t required;
	int signo;
	int page_fault_error;
	int bus;
	int send_error;
	int withdrawn;
	int result;

	thread = curthread;
	page_fault_error = 0;
	result = HAL_TRAP_RET_FAILED;

	/* User-fault callbacks use the same masked HAL frame contract as syscalls. */
	if (hal_irq_disable())
		HAL_FATAL("user fault callback entered with IRQs enabled");
	sched_accounting_kernel_enter();
	hal_irq_enable();

	/* Ignores a fault outside any process. */
	if (thread == NULL || thread->proc == NULL)
		goto out;

	/*
	 * A step or a watched point that a tracer armed and then let go of is
	 * taken back, and its trap makes no signal.  A breakpoint instruction
	 * is the program's own and goes on.
	 */
	if (cause == HAL_TRAP_CAUSE_SINGLE_STEP ||
	    cause == HAL_TRAP_CAUSE_DEBUG_POINT) {
		withdrawn = process_trace_withdraw_current();
		if (withdrawn != 0) {
			result = HAL_TRAP_RET_SUCCESS;
			goto out;
		}
	}

	/* Offers a page fault to the address space first. */
	if (cause == HAL_TRAP_CAUSE_PAGE_FAULT && thread->proc->vmspace != NULL) {
		if (mode == HAL_TRAP_MODE_EXEC)
			required = HAL_SPACE_EXEC;
		else if (mode == HAL_TRAP_MODE_WRITE)
			required = HAL_SPACE_WRITE;
		else
			required = HAL_SPACE_READ;
		page_fault_error = vmspace_fault_user(thread->proc->vmspace,
		    address, required);
		if (page_fault_error == 0) {
			result = HAL_TRAP_RET_SUCCESS;
			goto out;
		}
	}

	/* Retains the fault on the thread for the signal frame. */
	thread->fault_vector = (uint32_t)vector;
	thread->fault_eip = pc;
	thread->fault_address = address;

	/* Records the fault, publishing the magic last. */
	user_fault_probe.count++;
	user_fault_probe.vector = (uint32_t)vector;
	user_fault_probe.cs = 0;
	user_fault_probe.eip = pc;
	user_fault_probe.error_code = error_code;
	user_fault_probe.fault_address = address;
	user_fault_probe.pid = thread->proc->pid;
	user_fault_probe.tid = thread->tid;
	hal_compiler_barrier();
	user_fault_probe.magic = USER_FAULT_PROBE_MAGIC;

	/* Maps the fault cause to a signal. */
	switch (cause) {
	case HAL_TRAP_CAUSE_ARITHMETIC:
		signo = SIGFPE;
		break;
	case HAL_TRAP_CAUSE_BREAKPOINT:
	case HAL_TRAP_CAUSE_SINGLE_STEP:
	case HAL_TRAP_CAUSE_DEBUG_POINT:
		signo = SIGTRAP;
		break;
	case HAL_TRAP_CAUSE_ILLEGAL_INSN:
		signo = SIGILL;
		break;
	case HAL_TRAP_CAUSE_PAGE_FAULT:
		bus = page_fault_is_bus(page_fault_error);
		if (bus != 0)
			signo = SIGBUS;
		else
			signo = SIGSEGV;
		break;
	case HAL_TRAP_CAUSE_PROTECTION:
		signo = SIGSEGV;
		break;
	default:
		signo = SIGBUS;
		break;
	}

	/* Describes the fault for the signal handler. */
	kern_memset(&info, 0, sizeof(info));
	if (cause == HAL_TRAP_CAUSE_PAGE_FAULT ||
	    cause == HAL_TRAP_CAUSE_DEBUG_POINT)
		info.address = address;
	else
		info.address = pc;

	/* Selects the signal code. */
	switch (signo) {
	case SIGFPE:
		info.code = fault_fpe_code(vector, error_code);
		break;
	case SIGTRAP:
		/*
		 * Which of the three kinds of stop this is decides what a
		 * debugger does next, so the cause is carried through
		 * rather than flattened into one code.
		 */
		if (cause == HAL_TRAP_CAUSE_SINGLE_STEP)
			info.code = TRAP_TRACE;
		else if (cause == HAL_TRAP_CAUSE_DEBUG_POINT)
			info.code = TRAP_HWBKPT;
		else
			info.code = TRAP_BRKPT;
		break;
	case SIGILL:
		info.code = ILL_ILLOPC;
		break;
	case SIGSEGV:
		if (page_fault_error == EACCES)
			info.code = SEGV_ACCERR;
		else
			info.code = SEGV_MAPERR;
		break;
	case SIGBUS:
		if (cause == HAL_TRAP_CAUSE_ALIGNMENT)
			info.code = BUS_ADRALN;
		else
			info.code = BUS_ADRERR;
		break;
	default:
		info.code = SI_KERNEL;
		break;
	}

	/*
	 * Sends the signal to the faulting thread; a sent signal completes
	 * the trap.  A blocked or ignored fault signal is forced to its
	 * default action, since the thread would otherwise retake the same
	 * fault for ever.
	 */
	send_error = signal_send_fault_info(thread, signo, &info);
	if (send_error == 0)
		result = HAL_TRAP_RET_SUCCESS;

out:
	/* Restores the masked frame contract before returning to the HAL. */
	if (!hal_irq_disable())
		HAL_FATAL("user fault callback returned with IRQs disabled");
	sched_accounting_kernel_leave();

	/* Reports whether the trap was handled. */
	return result;
}

/*
 * Handles a supervisor-mode fault.
 *
 * Nothing in the kernel can resume from one yet, so the fault goes to the
 * panic path.  It keeps the fault in the log's ring, shows the console so
 * that the stop is readable and not mistaken for a freeze (BUG-158), and
 * either resets the machine after the wait the policy gives or returns, in
 * which case the HAL prints its register diagnostics and stops.  The
 * arguments are the same as for a user fault so that a later fixup table
 * can use them.  A HAL may give up locks of its own before calling here (the
 * i386 atomic guard), so a fixup that resumes has to agree on them with the
 * HAL first.
 */
int
kernel_sys_fault_handler(
	enum hal_trap_cause cause,
	enum hal_trap_mode mode,
	uintptr_t pc,
	uintptr_t address,
	uintptr_t vector,
	uintptr_t error_code)
{
	(void)cause;
	(void)mode;

	/* Nothing on this CPU interrupts the stop from here on. */
	(void)hal_irq_disable();

	/* The panic path records, shows the console, and resets or leaves the stop to the HAL. */
	kern_panic_fault(vector, pc, address, error_code);

	/* Failed: the HAL prints the registers and stops. */
	return HAL_TRAP_RET_FAILED;
}

/* Reports whether a page fault failed for what is behind the mapping, not for the mapping itself. */
static int
page_fault_is_bus(
	int error)
{
	/* The mapping stands, but the file's data or its storage cannot be had. */
	switch (error) {
	case ENXIO:
	case ENOSPC:
	case EDQUOT:
	case EROFS:
	case EFBIG:
	case EIO:
	case EBUSY:
		return 1;
	default:
		break;
	}

	/* Every other failure is of the address or the access. */
	return 0;
}

/*
 * Chooses the si_code of a SIGFPE for the architecture the kernel is built for.
 *
 * The vector and error code are the ones the HAL passed with the trap; see
 * <kern/fpe-code.h> for what the error code of an arithmetic trap carries.
 */
static int
fault_fpe_code(
	uintptr_t vector,
	uintptr_t error_code)
{
#if defined(__x86_64__) || defined(__i386__)
	return fpe_code_x86(vector, error_code);
#elif defined(__m68k__)
	(void)error_code;

	return fpe_code_m68k(vector);
#elif defined(__mips__)
	return fpe_code_mips(vector, error_code);
#elif defined(__arm__)
	(void)vector;

	return fpe_code_armv7(error_code);
#elif defined(__sparc__)
	(void)error_code;

	return fpe_code_sparcv9(vector);
#else
	(void)vector;
	(void)error_code;

	return FPE_INTDIV;
#endif
}
