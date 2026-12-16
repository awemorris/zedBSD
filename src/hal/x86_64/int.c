/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 interrupt descriptor table, exception, and syscall dispatcher.
 */

#include <hal/hal.h>
#include <uapi/errno.h>
#include "int.h"
#include "bsp.h"
#include "int-class.h"
#include "user-return.h"
#include "percpu.h"
#include "mce.h"
#include "nmi.h"
#include "task.h"
#include "irq.h"
#include "asm.h"
#include "space.h"
#include "smp.h"

struct amd64_idt_entry {
	uint16_t offset_low;
	uint16_t selector;
	uint8_t ist;
	uint8_t type_attr;
	uint16_t offset_middle;
	uint32_t offset_high;
	uint32_t reserved;
} __attribute__((packed));

struct amd64_idtr {
	uint16_t limit;
	uint64_t base;
} __attribute__((packed));

typedef char amd64_idt_entry_size_must_be_16[
	sizeof(struct amd64_idt_entry) == 16 ? 1 : -1];

static struct amd64_idt_entry idt[256] __attribute__((aligned(16)));

static int trap_cause(int vector);
static void set_gate(unsigned vector, unsigned dpl, void *handler);
static void handle_fault(struct amd64_interrupt_frame *frame);

/*
 * Loads the amd64 interrupt descriptor table.
 */
void
amd64_int_load(
	void)
{
	struct amd64_idtr idtr;

	/* Describes and installs the complete IDT. */
	idtr.limit = sizeof(idt) - 1U;
	idtr.base = (uintptr_t)idt;
	asm_lidt(&idtr);
}

/*
 * Initializes every amd64 interrupt descriptor.
 */
void
prekern_amd64_int_init(
	void)
{
	unsigned index;

	/* Installs a safe default for every vector. */
	for (index = 0; index < 256; index++)
		set_gate(index, 0, amd64_undefined_entry);

	/* Installs the architectural exception entry points. */
	for (index = 0; index < 32; index++)
		set_gate(index, 0, amd64_fault_table[index]);

	/*
	 * The breakpoint trap is the one exception a user program raises on
	 * purpose: a debugger plants the one-byte form of it in the text it
	 * is stopping.  Reaching it from ring three needs a gate that ring
	 * three may use, and the gate grants nothing else -- the trap ends
	 * in the same handler, which reports it to the process as its own.
	 */
	set_gate(3, 3, amd64_fault_table[3]);

	/*
	 * Selects the dedicated double-fault stack, the NMI stack, the
	 * machine-check stack and the debug stack: an NMI, a machine check or a
	 * debug exception may arrive right after SYSCALL, before the kernel
	 * stack is loaded.
	 */
	idt[8].ist = 1;
	idt[2].ist = 2;
	idt[18].ist = 3;
	idt[1].ist = 4;

	/* Installs the IRQ entry points (GSI 0..IRQ_MAX). */
	for (index = 0; index <= IRQ_MAX; index++)
		set_gate(INT_IRQ_BASE + index, 0, amd64_irq_table[index]);

	/* Installs the message-signaled interrupt entry points. */
	for (index = 0; index < AMD64_VECTOR_MSI_COUNT; index++) {
		set_gate(
			AMD64_VECTOR_MSI_BASE + index,
			0,
			amd64_msi_table[index]);
	}

	/* Installs the local APIC and syscall entry points. */
	set_gate(AMD64_VECTOR_NOTIFY, 0, amd64_notify_entry);
	set_gate(AMD64_VECTOR_TLB, 0, amd64_tlb_entry);
	set_gate(AMD64_VECTOR_ERROR, 0, amd64_error_entry);
	set_gate(AMD64_VECTOR_SPURIOUS, 0, amd64_spurious_entry);
	set_gate(INT_SYSCALL, 3, amd64_syscall_entry);

	/* Publishes the initialized IDT to this CPU. */
	amd64_int_load();
}

/* Maps an x86 exception vector onto the generic trap cause. */
static int
trap_cause(
	int vector)
{
	/* Page faults carry an address and an access mode. */
	if (vector == 14)
		return HAL_TRAP_CAUSE_PAGE_FAULT;

	/* Instruction and breakpoint traps. */
	if (vector == 6)
		return HAL_TRAP_CAUSE_ILLEGAL_INSN;
	if (vector == 3)
		return HAL_TRAP_CAUSE_BREAKPOINT;

	/*
	 * The debug exception is raised both by a task that was asked to
	 * take one instruction and by a hardware debug point; which of the
	 * two it was is in the debug status register, so the caller reads
	 * that rather than the vector.
	 */
	if (vector == INT_DEBUG)
		return HAL_TRAP_CAUSE_SINGLE_STEP;
	if (vector == 17)
		return HAL_TRAP_CAUSE_ALIGNMENT;
	if (vector == 18)
		return HAL_TRAP_CAUSE_MACHINE_CHECK;

	/* Divide error, overflow, x87 and SIMD exceptions. */
	if (vector == 0 || vector == 4 || vector == 16 || vector == 19)
		return HAL_TRAP_CAUSE_ARITHMETIC;

	/* Invalid TSS, segment not present, stack and general protection. */
	if (vector >= 10 && vector <= 13)
		return HAL_TRAP_CAUSE_PROTECTION;

	/* Everything else is reported with its raw vector only. */
	return HAL_TRAP_CAUSE_OTHER;
}

/*
 * Dispatches an amd64 interrupt frame.
 */
void
int_handler(
	struct amd64_interrupt_frame *frame)
{
	uintptr_t args[HAL_SYSCALL_ARGS];
	enum amd64_int_class class;
	int vector;
	int user_interrupt;

	/* Classifies the interrupted context before dispatch. */
	vector = (int)frame->vector;
	class = amd64_int_classify(vector, frame->cs);

	/*
	 * An NMI has its own path whichever ring it hit.  It is not an
	 * exception of the interrupted program: no signal, no user frame, no
	 * user-return work, and the frame goes back by IRET as it came.
	 */
	if (class == AMD64_INT_CLASS_NMI) {
		amd64_nmi_handle(frame);
		return;
	}

	/*
	 * A machine check has its own path whichever ring it hit, for the same
	 * reasons: it reports the machine, not the program.  It never returns.
	 */
	if (class == AMD64_INT_CLASS_MCE) {
		amd64_mce_handle(frame);
		return;
	}
	user_interrupt = amd64_int_returns_to_user(class, frame->cs);

	/*
	 * Asynchronous interrupts are a user-return safe point just like syscalls
	 * and user faults. Register the interrupted frame only when the CPU will
	 * actually return to ring 3; kernel-origin interrupts must not expose a
	 * kernel frame to signal delivery.
	 */
	if (user_interrupt)
		amd64_task_enter_user_frame(frame);

	/* Dispatches the vector to its single architectural owner. */
	if (class == AMD64_INT_CLASS_IRQ) {
		irq_handler(vector - INT_IRQ_BASE);
	} else if (class == AMD64_INT_CLASS_MSI) {
		irq_handler(IRQ_MSI_BASE + vector - AMD64_VECTOR_MSI_BASE);
	} else if (class == AMD64_INT_CLASS_NOTIFY) {
		amd64_notify_interrupt();
	} else if (class == AMD64_INT_CLASS_TLB) {
		amd64_tlb_interrupt();
	} else if (class == AMD64_INT_CLASS_ERROR) {
		amd64_error_interrupt();
	} else if (class == AMD64_INT_CLASS_SPURIOUS) {
		/* Leaves the unacknowledged APIC spurious vector untouched. */
	} else if (class == AMD64_INT_CLASS_SYSCALL) {
		/*
		 * Copies syscall arguments in the established register order;
		 * SYSCALL uses rcx for the return address, so its second
		 * argument comes in r10.
		 */
		args[0] = (uintptr_t)frame->rbx;
		args[1] = (uintptr_t)frame->rcx;
		if (vector == INT_SYSCALL_FAST)
			args[1] = (uintptr_t)frame->r10;
		args[2] = (uintptr_t)frame->rdx;
		args[3] = (uintptr_t)frame->rsi;
		args[4] = (uintptr_t)frame->rdi;
		args[5] = (uintptr_t)frame->rbp;

		/* Exposes the user frame throughout the interruptible syscall. */
		amd64_task_enter_user_frame(frame);

		/* Lets the generic kernel own accounting and interruption. */
		frame->rax = (uint64_t)kernel_syscall_handler(
			(uint32_t)frame->rax,
			args);

		/* Completes delivery before withdrawing the user frame. */
		kernel_user_return_handler();
		amd64_task_leave_user_frame();
	} else if (class == AMD64_INT_CLASS_FAULT) {
		handle_fault(frame);
	} else {
		HAL_FATAL("undefined amd64 interrupt");
	}

	/*
	 * Prints an NMI this CPU noted since its last report.  The NMI path
	 * only notes, because it cannot print; an ordinary interrupt, which
	 * runs with interrupts off here, reports it.
	 */
	if (class == AMD64_INT_CLASS_IRQ ||
	    class == AMD64_INT_CLASS_MSI ||
	    class == AMD64_INT_CLASS_NOTIFY ||
	    class == AMD64_INT_CLASS_TLB ||
	    class == AMD64_INT_CLASS_ERROR)
		amd64_nmi_report();

	/* Delivers pending user work before the asynchronous return. */
	if (user_interrupt) {
		kernel_user_return_handler();
		amd64_task_leave_user_frame();
	}

	/*
	 * Returns by SYSRET only to a user code segment and a canonical
	 * address: SYSRET to a non-canonical one faults in ring zero with the
	 * user's stack.  User space ends below the top page of the canonical
	 * half, so a return address is canonical unless the saved frame was
	 * changed.  Anything else returns by IRETQ.
	 */
	if (frame->vector == INT_SYSCALL_FAST &&
	    (frame->cs != (SEG_USER_CODE | 3U) ||
	    frame->ss != (SEG_USER_DATA | 3U) ||
	    (uint64_t)((int64_t)(frame->rip << 16) >> 16) != frame->rip))
		frame->vector = INT_SYSCALL;

	/* Puts the user's debug points back on if a ring-0 hit turned them off. */
	if ((frame->cs & 3U) == 3U)
		amd64_debug_user_return();
}

/*
 * Deals with a fault taken on an instruction that returns to ring 3.
 *
 * A return to ring 3 that the processor refused for a return address outside
 * the canonical form is the program's own fault: the frame is rebuilt as if
 * the fault had been taken in ring 3 and goes back to the process through
 * the dispatcher, whose frame is returned.  Any other fault is a state the
 * kernel cannot resume; the report shows the frame the return was about to
 * pop, and the kernel stops.
 */
struct amd64_interrupt_frame *
amd64_user_return_fault(
	struct amd64_interrupt_frame *frame)
{
	const uint64_t *words;
	uintptr_t stack_top;
	int convertible;

	/* The top of this processor's kernel stack, where a return frame ends. */
	stack_top = (uintptr_t)amd64_percpu_current()->syscall_rsp;

	/* Turns a refused return address into a fault of the process, silently. */
	convertible = amd64_user_return_convertible(frame, (uintptr_t)amd64_user_return_iretq, stack_top);
	if (convertible)
		return amd64_user_return_rebuild(frame);

	/* Reports the fault; the return was to a state the kernel cannot resume. */
	pcat_cons_output_fatal();
	hal_printf(
		"amd64 fault on return to user v=%u rip=%08X:%08X err=%08X\n",
		(uint32_t)frame->vector,
		(uint32_t)(frame->rip >> 32),
		(uint32_t)frame->rip,
		(uint32_t)frame->error_code);

	/*
	 * Reports what the return was about to load.  A SYSRET has no frame:
	 * the processor pushes the fault on the user's stack, so its registers
	 * are shown and the stack is not read.  The other returns have the
	 * five words of an IRETQ at the saved stack pointer.
	 */
	if (frame->rip == (uintptr_t)amd64_user_return_sysretq) {
		hal_printf(
			"amd64 sysret rcx=%08X:%08X r11=%08X rsp=%08X:%08X\n",
			(uint32_t)(frame->rcx >> 32),
			(uint32_t)frame->rcx,
			(uint32_t)frame->r11,
			(uint32_t)(frame->rsp >> 32),
			(uint32_t)frame->rsp);
	} else {
		words = amd64_user_return_iret_words(frame);
		if (words != NULL) {
			hal_printf(
				"amd64 return frame rip=%08X:%08X cs=%04X rflags=%08X rsp=%08X:%08X ss=%04X\n",
				(uint32_t)(words[AMD64_IRET_WORD_RIP] >> 32),
				(uint32_t)words[AMD64_IRET_WORD_RIP],
				(uint32_t)words[AMD64_IRET_WORD_CS],
				(uint32_t)words[AMD64_IRET_WORD_RFLAGS],
				(uint32_t)(words[AMD64_IRET_WORD_RSP] >> 32),
				(uint32_t)words[AMD64_IRET_WORD_RSP],
				(uint32_t)words[AMD64_IRET_WORD_SS]);
		} else {
			hal_printf(
				"amd64 return frame not in place rsp=%08X:%08X\n",
				(uint32_t)(frame->rsp >> 32),
				(uint32_t)frame->rsp);
		}
	}

	/* Stops the kernel. */
	HAL_FATAL("amd64 fault on return to user");

	/* The stop does not return; the type needs a value. */
	return NULL;
}

/* Installs one interrupt-gate descriptor. */
static void
set_gate(
	unsigned vector,
	unsigned dpl,
	void *handler)
{
	struct amd64_idt_entry *entry;
	uintptr_t address;

	/* Encodes the handler address and requested privilege level. */
	address = (uintptr_t)handler;
	entry = &idt[vector];
	entry->offset_low = (uint16_t)address;
	entry->selector = SEG_KERNEL_CODE;
	entry->ist = 0;
	entry->type_attr = (uint8_t)(0x8eU | (dpl << 5));
	entry->offset_middle = (uint16_t)(address >> 16);
	entry->offset_high = (uint32_t)(address >> 32);
	entry->reserved = 0;
}

/* Handles one architectural fault. */
static void
handle_fault(
	struct amd64_interrupt_frame *frame)
{
	uintptr_t guard_address;
	uintptr_t address;
	uintptr_t error_code;
	int guard_hit;
	int vector;
	int mode;
	int cause;
	int handled;

	/*
	 * Refuses the NMI, which has its own path and must never be given to
	 * a process or to the kernel's fault callbacks.
	 */
	vector = (int)frame->vector;
	if (vector == AMD64_INT_VECTOR_NMI)
		HAL_FATAL("amd64 NMI reached the fault path");

	/* Refuses the machine check likewise: it has its own path and stack. */
	if (vector == AMD64_INT_VECTOR_MCE)
		HAL_FATAL("amd64 machine check reached the fault path");

	/* Decodes the page-fault address. */
	if (vector == INT_PAGEFAULT)
		address = asm_get_cr2();
	else
		address = 0;

	/* Decodes the access mode of a page fault; other traps have none. */
	if (vector != INT_PAGEFAULT)
		mode = HAL_TRAP_MODE_NONE;
	else if ((frame->error_code & 16U) != 0)
		mode = HAL_TRAP_MODE_EXEC;
	else if ((frame->error_code & 2U) != 0)
		mode = HAL_TRAP_MODE_WRITE;
	else
		mode = HAL_TRAP_MODE_READ;

	/* Maps the architectural vector onto the generic trap causes. */
	cause = trap_cause(vector);

	/*
	 * A debug exception taken in ring 0 comes from a point or a step the
	 * user armed: the processor holds a trap back for one instruction after
	 * a stack-segment load, and the kernel's entry is that instruction when
	 * the user follows the load with SYSCALL or a software interrupt.  The
	 * kernel has no use for it and tells the user nothing; it also takes no
	 * part in what follows, which runs on the debug stack.
	 */
	if (vector == INT_DEBUG && (frame->cs & 3U) == 0U) {
		amd64_debug_kernel(frame);
		return;
	}

	/*
	 * The debug exception is one vector for two events.  The status
	 * register says which, and reading it also clears it, so it is read
	 * exactly once here and what it said is carried onward as an
	 * ordinary cause, mode and address.
	 */
	if (vector == INT_DEBUG) {
		uintptr_t point_address;
		int point_mode;

		point_address = 0;
		point_mode = HAL_TRAP_MODE_NONE;
		if (amd64_debug_hit(&point_address, &point_mode)) {
			cause = HAL_TRAP_CAUSE_DEBUG_POINT;
			mode = point_mode;
			address = point_address;
		}
	}

	/*
	 * Chooses what the kernel is told as the error code.  The processor
	 * pushes none for an x87 or a SIMD floating-point error, so those two
	 * carry the state that says which exception it was: the x87 control and
	 * status words, or MXCSR.  Nothing between the entry and here has
	 * touched the floating-point unit, so the state is still the user's.
	 */
	error_code = frame->error_code;
	if (vector == INT_X87_FP)
		error_code = asm_get_x87_status_control();
	else if (vector == INT_SIMD_FP)
		error_code = asm_get_mxcsr();

	/* Gives a userspace fault to the kernel's user-fault entry. */
	if ((frame->cs & 3U) == 3U) {
		amd64_task_enter_user_frame(frame);
		handled = kernel_user_fault_handler(
			cause,
			mode,
			frame->rip,
			address,
			(uintptr_t)vector,
			error_code) == HAL_TRAP_RET_SUCCESS;

		/* Completes a handled user fault at the user-return safe point. */
		if (handled) {
			kernel_user_return_handler();
			amd64_task_leave_user_frame();
			return;
		}

		/* Withdraws the frame before reporting a fatal callback return. */
		amd64_task_leave_user_frame();
		HAL_FATAL("amd64 user fault handler returned");
	}

	/*
	 * Stops at a kernel stack that has grown past its bottom.  It faults on
	 * the unmapped guard below the stack: as a page fault, or, when the
	 * page fault could not be pushed on the overflowed stack, as a double
	 * fault taken on its own stack, with CR2 still naming the guard.
	 */
	if (vector == INT_PAGEFAULT || vector == INT_DOUBLE_FAULT) {
		guard_address = asm_get_cr2();
		guard_hit = amd64_stack_guard_contains(guard_address);
		if (!guard_hit && vector == INT_DOUBLE_FAULT)
			guard_hit = amd64_stack_guard_contains((uintptr_t)frame->rsp);
		if (guard_hit) {
			/* Bounds the console waits of the report. */
			pcat_cons_output_fatal();
			hal_printf("amd64 kernel stack overflow v=%u rip=%08X:%08X rsp=%08X:%08X cr2=%08X:%08X\n",
				   (uint32_t)vector,
				   (uint32_t)(frame->rip >> 32),
				   (uint32_t)frame->rip,
				   (uint32_t)(frame->rsp >> 32),
				   (uint32_t)frame->rsp,
				   (uint32_t)(guard_address >> 32),
				   (uint32_t)guard_address);
			HAL_FATAL("amd64 kernel stack overflow");
		}
	}

	/* Gives a supervisor fault to the kernel's fixed entry. */
	handled = kernel_sys_fault_handler(
		cause,
		mode,
		frame->rip,
		address,
		(uintptr_t)vector,
		frame->error_code) == HAL_TRAP_RET_SUCCESS;

	/* Resumes the kernel when the entry handled the fault. */
	if (handled)
		return;

	/* Reports the complete unhandled fault before stopping the machine. */
	pcat_cons_output_fatal();
	hal_printf(
		"amd64 fault v=%u rip=%08X:%08X err=%08X cr2=%08X:%08X\n",
		(uint32_t)vector,
		(uint32_t)(frame->rip >> 32),
		(uint32_t)frame->rip,
		(uint32_t)frame->error_code,
		(uint32_t)(address >> 32),
		(uint32_t)address);
	HAL_FATAL("unhandled amd64 fault");
}
