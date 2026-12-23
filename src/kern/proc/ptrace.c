/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tracing another process.
 *
 * Every request here needs the same two things first: that the caller is
 * the one tracing the named process, and that the process has stopped.  A
 * debugger reads and writes a stopped program; letting it do so while the
 * program runs would report registers that were true a moment ago.  The
 * stop holds until the request ends: after another thread's detach, continue
 * or kill, or a signal from outside, the process moves only when the request
 * is done.  That the caller is the tracer is checked only at the start: a
 * detach takes effect at once, a request already begun still ends as it
 * would have, and each thread then takes back the stepping and debug points
 * set on it before it returns to user mode.
 *
 * The register sets the hardware layer holds are copied field by field
 * into the ones this system publishes, rather than handed outward: what a
 * process may see is an interface that is kept, and the kernel's internal
 * form belongs to the machine it describes.
 */

#include <kern/cred.h>
#include "kern/process.h"
#include "kern/thread.h"
#include "kern/vmspace.h"
#include "kern/kmem.h"
#include "kern/page.h"
#include "kern/signal.h"
#include "kern/sched.h"
#include <uapi/ptrace.h>
#include <uapi/reg.h>
#include <uapi/errno.h>
#include <hal/hal.h>
#include <kern/kcrt.h>

/*
 * Finds a thread of a process by the identifier a debugger names it with.
 * A zero identifier means the thread the stop was reported for.
 *
 * An exiting thread is not found.  The stop does not count it, so it can be
 * reaped at any moment, and its task is destroyed before it leaves the list.
 * Every other thread is held in the stop: the one found keeps its task until
 * the request ends, whatever the request waits for.
 */
static struct thread *
trace_thread(
	struct process *process,
	tid_t tid)
{
	struct thread *thread;
	struct thread *found;
	tid_t requested;
	unsigned long irq;

	found = NULL;
	irq = spin_lock_irqsave(&process->lock);

	/* Takes the stopping thread when none is named. */
	requested = tid;
	if (tid == 0)
		tid = process->trace_thread;

	/* Looks for the thread among those the stop holds. */
	for (thread = process->threads; thread != NULL;
	     thread = thread->proc_next) {
		if (thread->tid == tid && !thread->exit_committed) {
			found = thread;
			break;
		}
	}

	/*
	 * The thread the stop was reported for can have left since (exec
	 * retires every thread but one), and a stop recorded for no thread
	 * names none; the stop belongs to the process, so a request that
	 * named no thread takes the first one still alive.
	 */
	if (found == NULL && requested == 0) {
		for (thread = process->threads; thread != NULL;
		     thread = thread->proc_next) {
			if (!thread->exit_committed &&
			    thread->state != THREAD_EXITING &&
			    thread->state != THREAD_ZOMBIE &&
			    thread->state != THREAD_REAPING &&
			    thread->state != THREAD_DEAD) {
				found = thread;
				break;
			}
		}
	}

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports the thread, or that the process has no such thread. */
	return found;
}

/*
 * Finds the thread that follows one in the process's list, or the first
 * when none is named.  The order is whatever the list holds; what a
 * caller needs is to reach every thread exactly once.  An exiting thread is
 * passed over, as trace_thread() would not find it.
 */
static struct thread *
trace_thread_after(
	struct process *process,
	tid_t previous)
{
	struct thread *thread;
	struct thread *found;
	unsigned long irq;
	int passed;

	found = NULL;
	irq = spin_lock_irqsave(&process->lock);

	/* With none named, the first of all is past it already. */
	passed = 0;
	if (previous == 0)
		passed = 1;

	/* Takes the first thread past the named one. */
	for (thread = process->threads; thread != NULL;
	     thread = thread->proc_next) {
		if (passed && !thread->exit_committed) {
			found = thread;
			break;
		}

		/* What follows the named thread can be taken. */
		if (thread->tid == previous)
			passed = 1;
	}

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports the thread, or that none follows the named one. */
	return found;
}

/*
 * Translates between the kinds a process asks for and the kinds the
 * hardware layer is told, which are two spellings of the same four.
 */
static unsigned
trace_debug_kind(
	unsigned request)
{
	/* Dispatch the selected operation case. */
	switch (request) {
	case PTRACE_DEBUG_EXECUTE:
		return HAL_DEBUG_KIND_EXECUTE;
	case PTRACE_DEBUG_WRITE:
		return HAL_DEBUG_KIND_WRITE;
	case PTRACE_DEBUG_READ:
		return HAL_DEBUG_KIND_READ;
	default:
		return HAL_DEBUG_KIND_ACCESS;
	}
}

static unsigned
trace_debug_request(
	unsigned kind)
{
	/* Dispatch the selected operation case. */
	switch (kind) {
	case HAL_DEBUG_KIND_EXECUTE:
		return PTRACE_DEBUG_EXECUTE;
	case HAL_DEBUG_KIND_WRITE:
		return PTRACE_DEBUG_WRITE;
	case HAL_DEBUG_KIND_READ:
		return PTRACE_DEBUG_READ;
	default:
		return PTRACE_DEBUG_ACCESS;
	}
}

/*
 * Answers whether the caller may make requests about this process, and
 * gives back a reference to it, held in its stop.  The caller ends the
 * request with process_trace_request_end() before it drops the reference.
 */
static int
trace_subject(
	pid_t pid,
	struct process **result)
{
	struct process *process;
	struct process *caller;
	int error;

	caller = curthread != NULL ? curthread->proc : NULL;

	/* Rejects a caller with no process. */
	if (caller == NULL)
		return EINVAL;
	process = process_find_ref(pid);

	/* Rejects a process that is not there. */
	if (process == NULL)
		return ESRCH;

	/* Rejects a process this caller is not tracing, or that has not stopped. */
	error = process_trace_request_begin(process, caller);
	if (error != 0) {
		process_release(process);
		return error;
	}
	*result = process;

	/* Succeeded. */
	return 0;
}

static int trace_write(struct process *process, uintptr_t address, const void *source, size_t length);
static void trace_gpregs_out(const struct hal_gpregs *from, struct reg *to);
static void trace_gpregs_in(const struct reg *from, struct hal_gpregs *to);
static void trace_fpregs_out(const struct hal_fpregs *from, struct fpreg *to);
static void trace_fpregs_in(const struct fpreg *from, struct hal_fpregs *to);

/*
 * Moves a block of memory between the tracer and the traced process.
 *
 * A debugger writes into the text it is stopping, which is mapped without
 * write permission.  Where the mapping was allowed to become writable the
 * permission is raised for the copy and put back afterwards; the process
 * is stopped, so no thread of it sees the difference.
 */
static int
trace_io(
	struct process *process,
	struct ptrace_io_desc *request)
{
	struct vmspace *vmspace;
	uintptr_t address;
	int error;
	void *buffer;

	address = (uintptr_t)request->piod_offs;

	/*
	 * The auxiliary vector is read from where exec left it, by offset
	 * within the vector; a read past its end returns what is left,
	 * which at the end is nothing.
	 */
	if (request->piod_op == PIOD_READ_AUXV) {
		if (address >= process->auxv_size)
			request->piod_len = 0;
		else if (request->piod_len > process->auxv_size - address)
			request->piod_len = process->auxv_size - address;
		if (request->piod_len == 0)
			return 0;
		address += process->auxv_address;
		request->piod_op = PIOD_READ_D;
	}

	/* Rejects an empty or unreasonable transfer. */
	if (request->piod_len == 0 || request->piod_len > 0x100000U)
		return EINVAL;
	buffer = kern_malloc(request->piod_len);

	/* Rejects a transfer there is no room to stage. */
	if (buffer == NULL)
		return ENOMEM;

	/* Reads from the traced process. */
	if (request->piod_op == PIOD_READ_D ||
	    request->piod_op == PIOD_READ_I) {
		/* The address space is held for the copy. */
		vmspace = process_vmspace_ref(process);
		if (vmspace == NULL) {
			kern_free(buffer);
			return ESRCH;
		}
		error = vmspace_copy_from(vmspace, buffer, address,
		    request->piod_len);
		vmspace_put(vmspace);
		if (error == 0) {
			error = vmspace_copy_to(curthread->proc->vmspace,
			    (uintptr_t)request->piod_addr, buffer,
			    request->piod_len);
		}
		kern_free(buffer);

		/* Reports the outcome of the read. */
		return error;
	}

	/* Rejects an operation this call does not define. */
	if (request->piod_op != PIOD_WRITE_D &&
	    request->piod_op != PIOD_WRITE_I) {
		kern_free(buffer);
		return EINVAL;
	}

	/* Takes what is to be written from the tracer. */
	error = vmspace_copy_from(curthread->proc->vmspace, buffer,
	    (uintptr_t)request->piod_addr, request->piod_len);
	if (error == 0) {
		error = trace_write(process, address, buffer,
		    request->piod_len);
	}
	kern_free(buffer);

	/* Reports the outcome of the write. */
	return error;
}

/*
 * Writes into the traced process, including where it is not writable.
 *
 * A debugger writes into the text it is stopping, which is mapped without
 * write permission.  Where the mapping was allowed to become writable the
 * permission is raised for the copy and put back afterwards; the process
 * is stopped, so no thread of it sees the difference.
 */
static int
trace_write(
	struct process *process,
	uintptr_t address,
	const void *source,
	size_t length)
{
	struct vmspace *vmspace;
	uintptr_t page;
	size_t span;
	uint32_t prot;
	uint32_t max_prot;
	uint32_t writable;
	int raised;
	int error;

	/* The address space is held until the write ends. */
	vmspace = process_vmspace_ref(process);
	if (vmspace == NULL)
		return ESRCH;

	/* Finds what the destination is allowed to become. */
	raised = 0;
	page = address & ~(uintptr_t)(KERN_PAGE_SIZE - 1U);
	span = (address + length - page + KERN_PAGE_SIZE - 1U) &
	    ~(size_t)(KERN_PAGE_SIZE - 1U);
	error = vmspace_region_protection(vmspace, address, length, &prot,
	    &max_prot);

	/* Rejects an address the process has nothing mapped at. */
	if (error != 0) {
		vmspace_put(vmspace);
		return error;
	}

	/*
	 * Raises the permission only where the mapping allows it.  A page is
	 * writable and executable at once only in a just-in-time compiler's
	 * region, so text is writable and not executable for the copy.
	 */
	if ((prot & HAL_SPACE_WRITE) == 0) {
		if ((max_prot & HAL_SPACE_WRITE) == 0) {
			vmspace_put(vmspace);
			return EACCES;
		}
		writable = (prot | HAL_SPACE_WRITE) & ~(uint32_t)HAL_SPACE_EXEC;
		error = vmspace_protect(vmspace, page, span,
		    writable);
		if (error != 0) {
			vmspace_put(vmspace);
			return error;
		}
		raised = 1;
	}

	/* Copies the bytes into the traced process. */
	error = vmspace_copy_to(vmspace, address, source, length);

	/*
	 * Puts the permission back before anything runs again.  Making the
	 * text executable again is also what makes instruction fetch see
	 * the written bytes: the hardware layer synchronizes the instruction
	 * stream of a page when it becomes executable.
	 */
	if (raised)
		(void)vmspace_protect(vmspace, page, span, prot);

	/*
	 * A page that stayed executable while it was written (one that was
	 * writable and executable already) is made visible to instruction
	 * fetch here.  The address belongs to the traced process, not to the
	 * caller, so the frames are synchronized through their kernel alias.
	 * A page that can no longer be pinned executable is no longer mapped
	 * so, and the mapping that makes it executable again synchronizes it.
	 */
	if (error == 0 && !raised && (prot & HAL_SPACE_EXEC) != 0)
		(void)vmspace_sync_instructions(vmspace, address, length);

	vmspace_put(vmspace);

	/* Reports the outcome. */
	return error;
}

#if defined(__x86_64__)

/*
 * Copies the integer registers outward, under the names a process sees.
 */
static void
trace_gpregs_out(
	const struct hal_gpregs *from,
	struct reg *to)
{
	to->r_rax = from->rax;
	to->r_rbx = from->rbx;
	to->r_rcx = from->rcx;
	to->r_rdx = from->rdx;
	to->r_rsi = from->rsi;
	to->r_rdi = from->rdi;
	to->r_rbp = from->rbp;
	to->r_rsp = from->rsp;
	to->r_r8 = from->r8;
	to->r_r9 = from->r9;
	to->r_r10 = from->r10;
	to->r_r11 = from->r11;
	to->r_r12 = from->r12;
	to->r_r13 = from->r13;
	to->r_r14 = from->r14;
	to->r_r15 = from->r15;
	to->r_rip = from->rip;
	to->r_rflags = from->rflags;
	to->r_cs = from->cs;
	to->r_ss = from->ss;
	to->r_fs_base = from->fs_base;
	to->r_gs_base = from->gs_base;
}

/*
 * Copies the integer registers inward.
 */
static void
trace_gpregs_in(
	const struct reg *from,
	struct hal_gpregs *to)
{
	to->rax = from->r_rax;
	to->rbx = from->r_rbx;
	to->rcx = from->r_rcx;
	to->rdx = from->r_rdx;
	to->rsi = from->r_rsi;
	to->rdi = from->r_rdi;
	to->rbp = from->r_rbp;
	to->rsp = from->r_rsp;
	to->r8 = from->r_r8;
	to->r9 = from->r_r9;
	to->r10 = from->r_r10;
	to->r11 = from->r_r11;
	to->r12 = from->r_r12;
	to->r13 = from->r_r13;
	to->r14 = from->r_r14;
	to->r15 = from->r_r15;
	to->rip = from->r_rip;
	to->rflags = from->r_rflags;
	to->cs = from->r_cs;
	to->ss = from->r_ss;
	to->fs_base = from->r_fs_base;
	to->gs_base = from->r_gs_base;
}

/*
 * Copies the x87 state outward.
 */
static void
trace_fpregs_out(
	const struct hal_fpregs *from,
	struct fpreg *to)
{
	to->fp_control = from->control;
	to->fp_status = from->status;
	to->fp_tag = from->tag;
	to->fp_opcode = from->opcode;
	to->fp_instruction_pointer = from->instruction_pointer;
	to->fp_data_pointer = from->data_pointer;
	kern_memcpy(to->fp_stack, from->stack, sizeof(to->fp_stack));
}

/*
 * Copies the x87 state inward.
 */
static void
trace_fpregs_in(
	const struct fpreg *from,
	struct hal_fpregs *to)
{
	to->control = from->fp_control;
	to->status = from->fp_status;
	to->tag = from->fp_tag;
	to->opcode = from->fp_opcode;
	to->instruction_pointer = from->fp_instruction_pointer;
	to->data_pointer = from->fp_data_pointer;
	kern_memcpy(to->stack, from->fp_stack, sizeof(to->stack));
}

#elif defined(__i386__)

/*
 * Copies the integer registers outward, under the names a process sees.
 */
static void
trace_gpregs_out(
	const struct hal_gpregs *from,
	struct reg *to)
{
	to->r_eax = from->eax;
	to->r_ebx = from->ebx;
	to->r_ecx = from->ecx;
	to->r_edx = from->edx;
	to->r_esi = from->esi;
	to->r_edi = from->edi;
	to->r_ebp = from->ebp;
	to->r_esp = from->esp;
	to->r_eip = from->eip;
	to->r_eflags = from->eflags;
	to->r_cs = from->cs;
	to->r_ss = from->ss;
	to->r_ds = from->ds;
	to->r_es = from->es;
	to->r_fs = from->fs;
	to->r_gs = from->gs;
}

/*
 * Copies the integer registers inward.
 */
static void
trace_gpregs_in(
	const struct reg *from,
	struct hal_gpregs *to)
{
	to->eax = from->r_eax;
	to->ebx = from->r_ebx;
	to->ecx = from->r_ecx;
	to->edx = from->r_edx;
	to->esi = from->r_esi;
	to->edi = from->r_edi;
	to->ebp = from->r_ebp;
	to->esp = from->r_esp;
	to->eip = from->r_eip;
	to->eflags = from->r_eflags;
	to->cs = from->r_cs;
	to->ss = from->r_ss;
	to->ds = from->r_ds;
	to->es = from->r_es;
	to->fs = from->r_fs;
	to->gs = from->r_gs;
}

/*
 * Copies the x87 state outward.
 */
static void
trace_fpregs_out(
	const struct hal_fpregs *from,
	struct fpreg *to)
{
	to->fp_control = from->control;
	to->fp_status = from->status;
	to->fp_tag = from->tag;
	to->fp_opcode = from->opcode;
	to->fp_instruction_pointer = from->instruction_pointer;
	to->fp_data_pointer = from->data_pointer;
	kern_memcpy(to->fp_stack, from->stack, sizeof(to->fp_stack));
}

/*
 * Copies the x87 state inward.
 */
static void
trace_fpregs_in(
	const struct fpreg *from,
	struct hal_fpregs *to)
{
	to->control = from->fp_control;
	to->status = from->fp_status;
	to->tag = from->fp_tag;
	to->opcode = from->fp_opcode;
	to->instruction_pointer = from->fp_instruction_pointer;
	to->data_pointer = from->fp_data_pointer;
	kern_memcpy(to->stack, from->fp_stack, sizeof(to->stack));
}

#elif defined(__aarch64__)

/*
 * Copies the integer registers outward, under the names a process sees.
 */
static void
trace_gpregs_out(
	const struct hal_gpregs *from,
	struct reg *to)
{
	unsigned index;

	/* Copies the general registers, x30 (the link register) included. */
	for (index = 0; index < 31U; index++)
		to->r_x[index] = from->x[index];

	/* Copies the stack pointer, the next instruction, the state and the thread pointer. */
	to->r_sp = from->sp;
	to->r_pc = from->pc;
	to->r_pstate = from->pstate;
	to->r_tpidr = from->tpidr;
}

/*
 * Copies the integer registers inward.
 */
static void
trace_gpregs_in(
	const struct reg *from,
	struct hal_gpregs *to)
{
	unsigned index;

	/* Copies the general registers, x30 (the link register) included. */
	for (index = 0; index < 31U; index++)
		to->x[index] = from->r_x[index];

	/* Copies the stack pointer, the next instruction, the state and the thread pointer. */
	to->sp = from->r_sp;
	to->pc = from->r_pc;
	to->pstate = from->r_pstate;
	to->tpidr = from->r_tpidr;
}

/*
 * Copies the floating-point and SIMD state outward.
 */
static void
trace_fpregs_out(
	const struct hal_fpregs *from,
	struct fpreg *to)
{
	kern_memcpy(to->fp_v, from->v, sizeof(to->fp_v));
	to->fp_fpsr = from->fpsr;
	to->fp_fpcr = from->fpcr;
}

/*
 * Copies the floating-point and SIMD state inward.
 */
static void
trace_fpregs_in(
	const struct fpreg *from,
	struct hal_fpregs *to)
{
	kern_memcpy(to->v, from->fp_v, sizeof(to->v));
	to->fpsr = from->fp_fpsr;
	to->fpcr = from->fp_fpcr;
}

#elif defined(__riscv) && __riscv_xlen == 64

/*
 * Copies the integer registers outward, under the names a process sees.
 */
static void
trace_gpregs_out(
	const struct hal_gpregs *from,
	struct reg *to)
{
	unsigned index;

	for (index = 0; index < 32U; index++)
		to->r_x[index] = from->x[index];
	to->r_pc = from->pc;
}

/*
 * Copies the integer registers inward.
 */
static void
trace_gpregs_in(
	const struct reg *from,
	struct hal_gpregs *to)
{
	unsigned index;

	for (index = 0; index < 32U; index++)
		to->x[index] = from->r_x[index];
	to->pc = from->r_pc;
}

/*
 * Copies the floating-point state outward.
 */
static void
trace_fpregs_out(
	const struct hal_fpregs *from,
	struct fpreg *to)
{
	kern_memcpy(to->fp_f, from->f, sizeof(to->fp_f));
	to->fp_fcsr = from->fcsr;
	to->fp_reserved = 0;
}

/*
 * Copies the floating-point state inward.
 */
static void
trace_fpregs_in(
	const struct fpreg *from,
	struct hal_fpregs *to)
{
	kern_memcpy(to->f, from->fp_f, sizeof(to->f));
	to->fcsr = from->fp_fcsr;
	to->reserved = 0;
}

#elif defined(__powerpc__)

/*
 * Copies the integer registers outward, under the names a process sees.
 */
static void
trace_gpregs_out(
	const struct hal_gpregs *from,
	struct reg *to)
{
	unsigned index;

	for (index = 0; index < 32U; index++)
		to->r_r[index] = from->r[index];
	to->r_pc = from->pc;
	to->r_msr = from->msr;
	to->r_lr = from->lr;
	to->r_ctr = from->ctr;
	to->r_cr = from->cr;
	to->r_xer = from->xer;
}

/*
 * Copies the integer registers inward.  The machine state is passed
 * along, and the hardware layer keeps the task's own.
 */
static void
trace_gpregs_in(
	const struct reg *from,
	struct hal_gpregs *to)
{
	unsigned index;

	for (index = 0; index < 32U; index++)
		to->r[index] = from->r_r[index];
	to->pc = from->r_pc;
	to->msr = from->r_msr;
	to->lr = from->r_lr;
	to->ctr = from->r_ctr;
	to->cr = from->r_cr;
	to->xer = from->r_xer;
}

/*
 * Copies the floating-point state outward.
 */
static void
trace_fpregs_out(
	const struct hal_fpregs *from,
	struct fpreg *to)
{
	kern_memcpy(to->fp_f, from->f, sizeof(to->fp_f));
	to->fp_fpscr = from->fpscr;
	to->fp_reserved = 0;
}

/*
 * Copies the floating-point state inward.
 */
static void
trace_fpregs_in(
	const struct fpreg *from,
	struct hal_fpregs *to)
{
	kern_memcpy(to->f, from->fp_f, sizeof(to->f));
	to->fpscr = from->fp_fpscr;
	to->reserved = 0;
}

#elif defined(__m68k__)

/*
 * Copies the integer registers outward, under the names a process sees.
 */
static void
trace_gpregs_out(
	const struct hal_gpregs *from,
	struct reg *to)
{
	unsigned index;

	/* The data and address registers, then the status and the next instruction. */
	for (index = 0; index < 8U; index++)
		to->r_d[index] = from->d[index];
	for (index = 0; index < 8U; index++)
		to->r_a[index] = from->a[index];
	to->r_sr = from->sr;
	to->r_pc = from->pc;
}

/*
 * Copies the integer registers inward.  The status register is passed
 * along, and the hardware layer keeps all of it but the condition codes.
 */
static void
trace_gpregs_in(
	const struct reg *from,
	struct hal_gpregs *to)
{
	unsigned index;

	/* The data and address registers, then the status and the next instruction. */
	for (index = 0; index < 8U; index++)
		to->d[index] = from->r_d[index];
	for (index = 0; index < 8U; index++)
		to->a[index] = from->r_a[index];
	to->sr = from->r_sr;
	to->pc = from->r_pc;
}

/*
 * Copies the floating-point state outward.
 */
static void
trace_fpregs_out(
	const struct hal_fpregs *from,
	struct fpreg *to)
{
	/* The registers, then the control, status and instruction address. */
	kern_memcpy(to->fp_fp, from->fp, sizeof(to->fp_fp));
	to->fp_fpcr = from->fpcr;
	to->fp_fpsr = from->fpsr;
	to->fp_fpiar = from->fpiar;
}

/*
 * Copies the floating-point state inward.
 */
static void
trace_fpregs_in(
	const struct fpreg *from,
	struct hal_fpregs *to)
{
	/* The registers, then the control, status and instruction address. */
	kern_memcpy(to->fp, from->fp_fp, sizeof(to->fp));
	to->fpcr = from->fp_fpcr;
	to->fpsr = from->fp_fpsr;
	to->fpiar = from->fp_fpiar;
}

#endif

/*
 * Handles ptrace(2).
 */
int
kern_ptrace(
	int request,
	pid_t pid,
	uintptr_t address,
	int data,
	intptr_t *result)
{
	struct process *process;
	struct process *caller;
	struct thread *thread;
	struct hal_gpregs gpregs;
	struct hal_fpregs fpregs;
#if defined(__x86_64__)
	struct hal_vregs vregs;
	struct xmmreg user_xmmreg;
#endif
	struct reg user_reg;
	struct fpreg user_fpreg;
	struct ptrace_io_desc io;
	struct ptrace_state state;
	struct ucred *tracer_cred;
	int error;

	caller = curthread != NULL ? curthread->proc : NULL;
	*result = 0;

	/* Rejects a caller with no process. */
	if (caller == NULL)
		return EINVAL;

	/* A process asking to be traced names nothing else. */
	if (request == PT_TRACE_ME)
		return process_trace_self();

	/* Attaching is the one request the process has not stopped for. */
	if (request == PT_ATTACH) {
		process = process_find_ref(pid);
		if (process == NULL)
			return ESRCH;

		/* The attach checks that this credential may trace the process. */
		tracer_cred = cred_process_ref(caller);
		error = process_trace_attach(process, caller, tracer_cred);
		cred_release(tracer_cred);
		if (error == 0)
			error = signal_send_process(process, SIGSTOP);
		process_release(process);
		return error;
	}

	error = trace_subject(pid, &process);
	if (error != 0)
		return error;

	switch (request) {
	case PT_DETACH:
		/*
		 * A process that is let go runs as though it had never been
		 * traced.  The detach ends its stop and drops the attach's
		 * SIGSTOP when it is still pending, and the end of the last
		 * request marks every thread to take back its stepping and
		 * debug points before it returns to user mode, and lets them
		 * move.
		 */
		error = process_trace_detach(process, caller);
		break;

	case PT_CONTINUE:
	case PT_STEP:
		thread = trace_thread(process, 0);
		if (thread == NULL) {
			error = ESRCH;
			break;
		}

		/*
		 * The request says whether the thread takes one instruction
		 * or runs on, and which signal it carries out of the stop.
		 */
		if (data < 0 || data >= NSIG) {
			error = EINVAL;
			break;
		}
		if (hal_task_set_single_step(thread->task,
		    request == PT_STEP) != 0) {
			error = ENOTSUP;
			break;
		}
		process->trace_signal = data;
		(void)process_continue(process, 0);
		error = 0;
		break;

	case PT_KILL:
		error = signal_send_process(process, SIGKILL);
		if (error == 0)
			(void)process_continue(process, 0);
		break;

	case PT_GETREGS:
		thread = trace_thread(process, (tid_t)data);
		if (thread == NULL) {
			error = ESRCH;
			break;
		}
		if (hal_task_get_user_gpregs(thread->task, &gpregs) != 0) {
			error = EIO;
			break;
		}
		trace_gpregs_out(&gpregs, &user_reg);
		error = vmspace_copy_to(caller->vmspace, address, &user_reg,
		    sizeof(user_reg));
		break;

	case PT_SETREGS:
		thread = trace_thread(process, (tid_t)data);
		if (thread == NULL) {
			error = ESRCH;
			break;
		}
		error = vmspace_copy_from(caller->vmspace, &user_reg, address,
		    sizeof(user_reg));
		if (error != 0)
			break;
		trace_gpregs_in(&user_reg, &gpregs);
		if (hal_task_set_user_gpregs(thread->task, &gpregs) != 0)
			error = EINVAL;
		break;

	case PT_GETFPREGS:
		thread = trace_thread(process, (tid_t)data);
		if (thread == NULL) {
			error = ESRCH;
			break;
		}
		if (hal_task_get_user_fpregs(thread->task, &fpregs) != 0) {
			error = EIO;
			break;
		}
		trace_fpregs_out(&fpregs, &user_fpreg);
		error = vmspace_copy_to(caller->vmspace, address, &user_fpreg,
		    sizeof(user_fpreg));
		break;

	case PT_SETFPREGS:
		thread = trace_thread(process, (tid_t)data);
		if (thread == NULL) {
			error = ESRCH;
			break;
		}
		error = vmspace_copy_from(caller->vmspace, &user_fpreg,
		    address, sizeof(user_fpreg));
		if (error != 0)
			break;
		trace_fpregs_in(&user_fpreg, &fpregs);
		if (hal_task_set_user_fpregs(thread->task, &fpregs) != 0)
			error = EINVAL;
		break;

#if defined(__x86_64__)
	case PT_GETXMMREGS:
		thread = trace_thread(process, (tid_t)data);
		if (thread == NULL) {
			error = ESRCH;
			break;
		}
		if (hal_task_get_user_vregs(thread->task, &vregs) != 0) {
			error = EIO;
			break;
		}
		user_xmmreg.xmm_control = vregs.control;
		user_xmmreg.xmm_control_mask = vregs.control_mask;
		kern_memcpy(user_xmmreg.xmm_register, vregs.xmm,
		    sizeof(user_xmmreg.xmm_register));
		error = vmspace_copy_to(caller->vmspace, address,
		    &user_xmmreg, sizeof(user_xmmreg));
		break;

	case PT_SETXMMREGS:
		thread = trace_thread(process, (tid_t)data);
		if (thread == NULL) {
			error = ESRCH;
			break;
		}
		error = vmspace_copy_from(caller->vmspace, &user_xmmreg,
		    address, sizeof(user_xmmreg));
		if (error != 0)
			break;
		vregs.control = user_xmmreg.xmm_control;
		vregs.control_mask = user_xmmreg.xmm_control_mask;
		kern_memcpy(vregs.xmm, user_xmmreg.xmm_register,
		    sizeof(vregs.xmm));
		if (hal_task_set_user_vregs(thread->task, &vregs) != 0)
			error = EINVAL;
		break;
#endif

	case PT_IO:
		error = vmspace_copy_from(caller->vmspace, &io, address,
		    sizeof(io));
		if (error == 0)
			error = trace_io(process, &io);
		if (error == 0)
			error = vmspace_copy_to(caller->vmspace, address, &io,
			    sizeof(io));
		break;

	case PT_READ_I:
	case PT_READ_D:
		/*
		 * The word forms exist because software written for another
		 * system asks for them.  A debugger of any size uses PT_IO
		 * instead, which moves a block rather than a word.
		 */
		{
			struct vmspace *target;
			uintptr_t word;

			target = process_vmspace_ref(process);
			if (target == NULL) {
				error = ESRCH;
				break;
			}
			error = vmspace_copy_from(target, &word, address,
			    sizeof(word));
			vmspace_put(target);
			if (error == 0)
				*result = (intptr_t)word;
		}
		break;

	case PT_WRITE_I:
	case PT_WRITE_D:
		/*
		 * What is written is the request's own data word, so what
		 * reaches the process is as wide as that word and no wider.
		 */
		{
			int word;

			word = data;
			error = trace_write(process, address, &word,
			    sizeof(word));
		}
		break;

	case PT_GET_THREAD_FIRST:
	case PT_GET_THREAD_NEXT:
		{
			struct ptrace_thread_state threads;

			error = vmspace_copy_from(caller->vmspace, &threads,
			    address, sizeof(threads));
			if (error != 0)
				break;
			thread = trace_thread_after(process,
			    request == PT_GET_THREAD_FIRST
			    ? 0 : (tid_t)threads.pts_thread);

			/* Reports the end of the list as no such thread. */
			if (thread == NULL) {
				error = ESRCH;
				break;
			}
			threads.pts_thread = (int)thread->tid;
			error = vmspace_copy_to(caller->vmspace, address,
			    &threads, sizeof(threads));
		}
		break;

	case PT_SET_DEBUG_POINTS:
		{
			struct ptrace_debug_points points;
			struct hal_debug_point hardware[HAL_DEBUG_POINT_MAX];
			unsigned index;

			error = vmspace_copy_from(caller->vmspace, &points,
			    address, sizeof(points));
			if (error != 0)
				break;

			/* Refuses a set larger than this processor holds. */
			if (points.pdps_count > HAL_DEBUG_POINT_MAX) {
				error = ENOSPC;
				break;
			}
			thread = trace_thread(process,
			    (tid_t)points.pdps_thread);
			if (thread == NULL) {
				error = ESRCH;
				break;
			}

			/*
			 * A point is placed only inside the process's own
			 * address range.  A processor may match an address
			 * whatever privilege level reaches it, so a point in
			 * the kernel's range would stop the kernel itself.
			 * The whole set is refused when any one point lies
			 * outside, and the processor is left as it was.
			 */
			for (index = 0; index < points.pdps_count; index++) {
				/* Handles a point outside the user range. */
				if (!vmspace_user_range_valid(
				    points.pdps_point[index].pdp_address,
				    points.pdps_point[index].pdp_length))
					break;
			}
			if (index < points.pdps_count) {
				error = EINVAL;
				break;
			}

			/* Process each element required by the operation. */
			for (index = 0; index < points.pdps_count; index++) {
				hardware[index].address =
				    points.pdps_point[index].pdp_address;
				hardware[index].length =
				    points.pdps_point[index].pdp_length;
				hardware[index].kind =
				    trace_debug_kind(
					points.pdps_point[index].pdp_kind);
			}

			/*
			 * The processor decides whether this particular set
			 * fits; the count and the kinds were already what it
			 * publishes as possible.
			 */
			if (hal_task_set_debug_points(thread->task, hardware,
			    points.pdps_count) != 0)
				error = ENOSPC;
		}
		break;

	case PT_GET_DEBUG_POINTS:
		{
			struct ptrace_debug_points points;
			struct hal_debug_point hardware[HAL_DEBUG_POINT_MAX];
			unsigned held;
			unsigned index;

			error = vmspace_copy_from(caller->vmspace, &points,
			    address, sizeof(points));
			if (error != 0)
				break;
			thread = trace_thread(process,
			    (tid_t)points.pdps_thread);
			if (thread == NULL) {
				error = ESRCH;
				break;
			}
			held = 0;
			if (hal_task_get_debug_points(thread->task, hardware,
			    HAL_DEBUG_POINT_MAX, &held) != 0) {
				error = EIO;
				break;
			}
			points.pdps_count = held;

			/* Process each element required by the operation. */
			for (index = 0; index < held; index++) {
				points.pdps_point[index].pdp_address =
				    hardware[index].address;
				points.pdps_point[index].pdp_length =
				    hardware[index].length;
				points.pdps_point[index].pdp_kind =
				    trace_debug_request(hardware[index].kind);
			}
			error = vmspace_copy_to(caller->vmspace, address,
			    &points, sizeof(points));
		}
		break;

	case PT_GET_SIGINFO:
		{
			struct ptrace_siginfo siginfo;

			kern_memset(&siginfo, 0, sizeof(siginfo));
			siginfo.psi_siginfo = process->trace_siginfo;
			siginfo.psi_thread = (int)process->trace_thread;
			error = vmspace_copy_to(caller->vmspace, address,
			    &siginfo, sizeof(siginfo));
		}
		break;

	case PT_GET_PROCESS_STATE:
		state.pe_report_event = process->trace_stop_kind;
		state.pe_thread = (int)process->trace_thread;
		error = vmspace_copy_to(caller->vmspace, address, &state,
		    sizeof(state));
		break;

	default:
		error = EINVAL;
		break;
	}

	/* Lets the process move again if the request, or anything else, resumed it. */
	process_trace_request_end(process);
	process_release(process);

	/* Reports the outcome. */
	return error;
}
