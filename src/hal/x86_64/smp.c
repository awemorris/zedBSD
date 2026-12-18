/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 xAPIC CPU discovery and INIT-SIPI-SIPI startup path.
 */

#include <hal/hal.h>
#include "asm.h"
#include "bsp.h"
#include "descriptor.h"
#include "int.h"
#include "percpu.h"
#include "../x86/nmi-policy.h"
#include "smp.h"
#include "space.h"
#include "task.h"
#include "bsp-pcat/early-init-policy.h"
#include "bsp-pcat/lapic.h"
#include "bsp-pcat/timecounter.h"
#include "../fatal-guard.h"
#include "debug-log.h"

/* The two names of "a CPU that cannot be named" must agree. */
_Static_assert(X86_NMI_CPU_UNKNOWN == HAL_FATAL_GUARD_CPU_UNKNOWN,
    "the NMI policy and the fatal guard name an unknown CPU alike");

extern uint8_t amd64_ap_trampoline_start[];
extern uint8_t amd64_ap_trampoline_end[];
extern uint8_t amd64_ap_trampoline_cr3[];
extern uint8_t amd64_ap_trampoline_stack[];
extern uint8_t amd64_ap_trampoline_cpu[];
extern uint8_t amd64_ap_trampoline_entry[];

static unsigned present_count = 1;
static struct hal_cpu_mask ready_mask;
static volatile unsigned panic_available;

/*
 * The stop request of a fatal stop: 0 while none is asked, else the value of
 * the CPU that asked plus one.  Written by the CPU that asks, read by the
 * NMI path of every CPU; never cleared.
 */
static volatile unsigned stop_requested;

static void short_delay(void);
static void request_stop(uint32_t requester);
static int start_one(struct amd64_percpu *cpu, int *timecounter_valid);

/*
 * Builds the logical amd64 CPU topology from ACPI.
 */
void
prekern_amd64_smp_init(
	const struct amd64_acpi_info *acpi)
{
	struct amd64_percpu *bsp;
	struct amd64_percpu *cpu;
	uint32_t bsp_apic;
	unsigned source;
	unsigned target;

	/* Reads the active BSP APIC identity before topology validation. */
	bsp_apic = amd64_lapic_id();
	target = 1;

	/* Requires a nonempty firmware CPU topology. */
	if (acpi == NULL || acpi->cpu_count == 0)
		HAL_FATAL("invalid amd64 CPU topology");

	/* Initializes the BSP's established per-CPU record. */
	bsp = amd64_percpu_get(0);
	if (bsp != amd64_percpu_current())
		HAL_FATAL("amd64 BSP per-CPU state mismatch");
	bsp->logical_id = 0;
	bsp->apic_id = bsp_apic;
	bsp->ready = 1;
	amd64_percpu_select(bsp);

	/* Publishes only the BSP in the initial ready mask. */
	hal_cpu_mask_zero(&ready_mask);
	hal_cpu_mask_set(&ready_mask, 0);

	/* Builds dense logical records for every non-BSP firmware CPU. */
	for (source = 0;
	     source < acpi->cpu_count && target < AMD64_SMP_MAX_CPUS;
	     source++) {
		/* Omits the BSP's firmware topology entry. */
		if (acpi->cpus[source].apic_id == bsp_apic)
			continue;

		/* Initializes the next dense logical record from firmware topology. */
		cpu = amd64_percpu_get(target);
		hal_memset(cpu, 0, sizeof(*cpu));
		cpu->logical_id = target;
		cpu->apic_id = acpi->cpus[source].apic_id;
		target++;
	}

	/* Publishes the discovered logical CPU count. */
	present_count = target;

	/*
	 * NMI panic broadcast is unsafe until every AP passes its local APIC
	 * preflight and publishes readiness.
	 */
	__atomic_store_n(&panic_available, 0U, __ATOMIC_RELEASE);
}

/*
 * Reports whether panic broadcast is safe for all CPUs.
 */
int
amd64_smp_panic_available(
	void)
{
	int available;

	/* Samples the readiness publication with acquire ordering. */
	available = __atomic_load_n(
		&panic_available,
		__ATOMIC_ACQUIRE) != 0;

	/* Returns the sampled broadcast state. */
	return available;
}

/*
 * Reports the current logical CPU identifier.
 */
hal_cpu_id_t
hal_cpu_current(
	void)
{
	struct amd64_percpu *cpu;

	/* Resolves the current GS-selected CPU record. */
	cpu = amd64_percpu_current();

	/* Returns its dense logical identifier. */
	return cpu->logical_id;
}

/*
 * Reports the number of discovered logical CPUs.
 */
unsigned
hal_cpu_count(
	void)
{
	/* Returns the topology count established during SMP initialization. */
	return present_count;
}

/*
 * Copies the current CPU-ready mask.
 */
void
hal_cpu_ready_mask(
	struct hal_cpu_mask *result)
{
	unsigned word;

	/* Ignores an absent destination mask. */
	if (result == NULL)
		return;

	/* Acquires each independently published ready-mask word. */
	for (word = 0; word < HAL_CPU_MASK_WORDS; word++) {
		result->bits[word] = __atomic_load_n(
			&ready_mask.bits[word],
			__ATOMIC_ACQUIRE);
	}
}

/*
 * Resolves a logical CPU to its APIC identifier.
 */
uint32_t
amd64_smp_apic_id(
	hal_cpu_id_t logical_cpu)
{
	struct amd64_percpu *cpu;

	/* Resolves the dense per-CPU record. */
	cpu = amd64_percpu_get(logical_cpu);

	/* Rejects a logical CPU outside the architecture limit. */
	if (cpu == NULL)
		return UINT32_MAX;

	/* Returns the firmware APIC identifier. */
	return cpu->apic_id;
}

/*
 * Starts every discovered secondary processor.
 */
int
hal_cpu_start_others(
	void)
{
	hal_cpu_id_t logical_cpu;
	int complete_counter_set;
	int timecounter_valid;
	int error;

	/* Starts with the BSP timecounter candidate state. */
	complete_counter_set = amd64_timecounter_bsp_candidate_valid();

	/* Starts and validates each secondary CPU in logical order. */
	for (logical_cpu = 1; logical_cpu < present_count; logical_cpu++) {
		error = start_one(
			amd64_percpu_get(logical_cpu),
			&timecounter_valid);

		/* Releases waiting APs when any startup operation fails. */
		if (error != HAL_OK) {
			amd64_timecounter_release_boot_validation();
			return error;
		}

		/* Records an incomplete cross-CPU timecounter set. */
		if (!timecounter_valid)
			complete_counter_set = 0;
	}

	/* Completes timecounter validation for the admitted CPU set. */
	amd64_timecounter_complete_boot_validation(
		complete_counter_set != 0,
		present_count);

	/* Enables NMI panic broadcast only after every AP is ready. */
	__atomic_store_n(&panic_available, 1U, __ATOMIC_RELEASE);

	/* Reports successful startup of every secondary CPU. */
	return HAL_OK;
}

/*
 * Initializes one secondary processor after trampoline entry.
 */
void
amd64_ap_entry(
	uint64_t logical_cpu)
{
	struct amd64_percpu *cpu;
	unsigned startup_error;
	int xstate_error;
	int error;

	/* Resolves and validates the trampoline-provided CPU identity. */
	cpu = amd64_percpu_get((hal_cpu_id_t)logical_cpu);
	if (cpu == NULL || cpu->logical_id != logical_cpu)
		HAL_FATAL("invalid amd64 AP logical ID");

	/* Establishes CPU-local architectural state, including the extended state. */
	xstate_error = amd64_cpu_init();
	amd64_percpu_select(cpu);
	cpu->current_space = HAL_SPACE_SYS;

	/* Stops a CPU whose extended state does not fit the boot CPU's. */
	if (xstate_error != 0) {
		hal_printf("hal: CPU %u halted: its extended state does not match the boot CPU's\n", cpu->logical_id);
		__atomic_store_n(
			&cpu->startup_error,
			AMD64_STARTUP_ERROR_XSTATE,
			__ATOMIC_RELEASE);
		(void)hal_irq_disable();

		/* Halts the mismatched secondary CPU permanently. */
		for (;;)
			asm_hlt();
	}

	/* Establishes this CPU's descriptor, interrupt and system-call state. */
	amd64_descriptor_init();
	amd64_int_load();
	amd64_syscall_init();

	/* Turns machine checks on now that their gate and stack are loaded. */
	amd64_cpu_enable_mce();

	/* Validates and enables this secondary CPU's local APIC. */
	error = amd64_lapic_init_secondary(cpu->apic_id, &startup_error);
	if (error != HAL_OK) {
		hal_printf(
			"hal: CPU %u halted: its local APIC check failed (expected id %u)\n",
			cpu->logical_id,
			cpu->apic_id);

		/* Ensures the BSP receives a concrete APIC policy failure. */
		if (startup_error == AMD64_APIC_POLICY_OK)
			startup_error = AMD64_APIC_POLICY_INVALID_MODE;
		__atomic_store_n(
			&cpu->startup_error,
			startup_error,
			__ATOMIC_RELEASE);
		(void)hal_irq_disable();

		/* Halts the rejected secondary CPU permanently. */
		for (;;)
			asm_hlt();
	}

	/* Completes the boot-time counter probe and task setup. */
	amd64_timecounter_ap_probe(cpu);
	if (hal_task_create_for_init_context() == NULL)
		HAL_FATAL("amd64 AP initial task allocation failed");

	/* Starts this CPU's local scheduler tick. */
	error = amd64_lapic_timer_start();
	if (error != HAL_OK) {
		hal_printf("hal: CPU %u halted: its local timer did not start\n", cpu->logical_id);
		__atomic_store_n(
			&cpu->startup_error,
			AMD64_STARTUP_ERROR_TIMER,
			__ATOMIC_RELEASE);
		(void)hal_irq_disable();

		/* Halts the timerless secondary CPU permanently. */
		for (;;)
			asm_hlt();
	}

	/* Publishes this CPU first through its record and then the ready mask. */
	__atomic_store_n(&cpu->ready, 1U, __ATOMIC_RELEASE);
	(void)__atomic_fetch_or(
		&ready_mask.bits[cpu->logical_id / 64U],
		(uint64_t)1U << (cpu->logical_id % 64U),
		__ATOMIC_RELEASE);

	/* Validates runtime counter ordering before entering the kernel. */
	amd64_timecounter_ap_runtime_validate(cpu);
	kernel_secondary_entry(cpu->logical_id);
	HAL_FATAL("kernel_secondary_entry returned");

	/* Retains a physical halt fallback for a returning fatal handler. */
	for (;;)
		asm_hlt();
}

/*
 * Sends a notification interrupt to one logical CPU.
 */
int
hal_cpu_notify(
	hal_cpu_id_t logical_cpu)
{
	struct amd64_percpu *target;
	int error;

	/* Rejects logical CPUs absent from the discovered topology. */
	if (logical_cpu >= present_count)
		return HAL_ERR_INVALID;

	/* Requires the target CPU to have published readiness. */
	target = amd64_percpu_get(logical_cpu);
	if (__atomic_load_n(&target->ready, __ATOMIC_ACQUIRE) == 0)
		return HAL_ERR_STATE;

	/* Sends the notification through the target local APIC. */
	error = amd64_lapic_notify(target->apic_id);

	/* Returns the APIC delivery result unchanged. */
	return error;
}

/*
 * Sends notification interrupts to a logical CPU mask.
 */
int
hal_cpu_notify_mask(
	const struct hal_cpu_mask *targets)
{
	struct amd64_percpu *target;
	hal_cpu_id_t logical_cpu;
	int named_count;
	int error;

	/* Rejects an absent target mask. */
	if (targets == NULL)
		return HAL_ERR_INVALID;

	/* Refuses a mask that names a CPU absent from the discovered topology. */
	for (logical_cpu = present_count; logical_cpu < HAL_CPU_MAX; logical_cpu++) {
		/* A bit past the present CPUs makes the whole mask invalid. */
		if (hal_cpu_mask_test(targets, logical_cpu))
			return HAL_ERR_INVALID;
	}

	/* Validates every requested CPU before sending any interrupt. */
	named_count = 0;
	for (logical_cpu = 0; logical_cpu < present_count; logical_cpu++) {
		/* Skips CPUs absent from the requested mask. */
		if (!hal_cpu_mask_test(targets, logical_cpu))
			continue;

		/* Counts the CPU the mask names. */
		named_count++;

		/* Resolves the requested logical CPU's readiness record. */
		target = amd64_percpu_get(logical_cpu);

		/* Rejects targets that have not published readiness. */
		if (__atomic_load_n(&target->ready, __ATOMIC_ACQUIRE) == 0)
			return HAL_ERR_STATE;
	}

	/* An empty mask is not a request. */
	if (named_count == 0)
		return HAL_ERR_INVALID;

	/* Sends notifications to each validated requested CPU. */
	for (logical_cpu = 0; logical_cpu < present_count; logical_cpu++) {
		/* Skips discovered CPUs absent from the requested mask. */
		if (!hal_cpu_mask_test(targets, logical_cpu))
			continue;

		/* Resolves and notifies this requested logical CPU. */
		target = amd64_percpu_get(logical_cpu);
		error = amd64_lapic_notify(target->apic_id);

		/* Treats a post-validation delivery failure as fatal. */
		if (error != HAL_OK)
			HAL_FATAL("amd64 CPU notify delivery failed");
	}

	/* Reports delivery to the complete requested mask. */
	return HAL_OK;
}

/*
 * Parks the current CPU permanently.
 */
void __attribute__((noreturn))
hal_cpu_park(
	void)
{
	/*
	 * Gives up the console ownership first: this CPU never runs again, and
	 * a CPU waiting for the console would wait for ever.
	 */
	pcat_cons_output_abandon();

	/* Stops the local tick and disables local interrupts. */
	amd64_lapic_timer_stop();
	(void)hal_irq_disable();

	/* Halts the parked CPU permanently. */
	for (;;)
		asm_hlt();
}

/*
 * Stops every other CPU and then this one.
 *
 * The request names no CPU, so this CPU takes the stop NMI that follows
 * for a request to stop as well.
 */
void __attribute__((noreturn))
hal_cpu_panic_all(
	void)
{
	/* Only broadcast once every secondary can receive the terminal NMI. */
	if (amd64_smp_panic_available())
		request_stop(X86_NMI_CPU_UNKNOWN);

	/* Gives up the console ownership, which this CPU will never release. */
	pcat_cons_output_abandon();

	/* Stops the calling CPU, which early boot has no safe peer broadcast to stop either. */
	(void)hal_irq_disable();
	for (;;)
		asm_hlt();
}

/*
 * Names the calling CPU for the fatal stop.
 */
uint32_t
amd64_fatal_cpu_value(
	void)
{
	uint32_t identity;

	/* Reads the APIC identity, which needs no per-CPU state. */
	identity = pcat_cpu_identity();

	/* Folds a value the guard cannot take into the unknown one. */
	if (identity >= HAL_FATAL_GUARD_CPU_UNKNOWN)
		return HAL_FATAL_GUARD_CPU_UNKNOWN;

	/* Reports the identity. */
	return identity;
}

/*
 * Asks every other CPU that is up to stop, and returns.
 */
void
amd64_smp_stop_others(
	void)
{
	/* Only broadcast once every secondary can receive the terminal NMI. */
	if (!amd64_smp_panic_available())
		return;

	/* Names the calling CPU, which does not stop for it. */
	request_stop(amd64_fatal_cpu_value());
}

/*
 * Distinguishes the terminal stop NMI from an unrelated hardware fault.
 */
int
amd64_smp_stop_requested(
	void)
{
	uint32_t requested;

	/* Reads the request; no request means no CPU value is read. */
	requested = __atomic_load_n(&stop_requested, __ATOMIC_ACQUIRE);
	if (requested == 0U)
		return 0;

	/* Stops every CPU but the one that asked. */
	return x86_nmi_stop_applies(requested, amd64_fatal_cpu_value());
}

/*
 * Publishes a stop request that names requester and broadcasts it.
 */
static void
request_stop(
	uint32_t requester)
{
	/* Stores the requester plus one, so that no requester is taken for none. */
	__atomic_store_n(&stop_requested, requester + 1U, __ATOMIC_RELEASE);

	/* Broadcasts the stop NMI to every other CPU. */
	amd64_lapic_stop_others();
}

/* Delays between architectural AP startup messages. */
static void
short_delay(
	void)
{
	volatile unsigned count;

	/* Executes a bounded processor-friendly delay loop. */
	for (count = 0; count < 100000U; count++)
		__asm__ volatile("pause");
}

/* Starts and admits one secondary processor. */
static int
start_one(
	struct amd64_percpu *cpu,
	int *timecounter_valid)
{
	uint8_t *destination;
	const char *reason;
	size_t image_size;
	unsigned timeout;
	unsigned startup_error;
	int error;

	/* Resolves and validates the low-memory trampoline image. */
	destination = (void *)(uintptr_t)AMD64_AP_TRAMPOLINE;
	image_size = (size_t)(amd64_ap_trampoline_end -
	    amd64_ap_trampoline_start);
	if (timecounter_valid == NULL || image_size == 0 || image_size > 4096U)
		return HAL_ERR_NOMEM;

	/* Allocates the secondary CPU's bootstrap stack. */
	cpu->bootstrap_stack_size = AMD64_AP_STACK_SIZE;
	error = hal_pmem_alloc(
		cpu->bootstrap_stack_size,
		PAGE_SIZE,
		&cpu->bootstrap_stack_paddr);
	if (error != HAL_OK)
		return HAL_ERR_NOMEM;

	/* Makes the secondary CPU's exception stacks before it runs. */
	error = amd64_descriptor_prepare(cpu->logical_id);
	if (error != HAL_OK)
		return HAL_ERR_NOMEM;

	/* Resets the startup and cross-CPU timecounter handshake state. */
	*timecounter_valid = 0;
	__atomic_store_n(&cpu->startup_error, 0U, __ATOMIC_RELEASE);
	__atomic_store_n(
		&cpu->timecounter_probe_ready,
		0U,
		__ATOMIC_RELAXED);
	__atomic_store_n(
		&cpu->timecounter_probe_request,
		0U,
		__ATOMIC_RELAXED);
	__atomic_store_n(
		&cpu->timecounter_probe_ack,
		0U,
		__ATOMIC_RELAXED);
	__atomic_store_n(
		&cpu->timecounter_probe_release,
		0U,
		__ATOMIC_RELAXED);
	__atomic_store_n(
		&cpu->timecounter_runtime_ready,
		0U,
		__ATOMIC_RELAXED);
	__atomic_store_n(
		&cpu->timecounter_runtime_done,
		0U,
		__ATOMIC_RELAXED);
	cpu->timecounter_probe_sample = 0U;
	cpu->timecounter_probe_valid = 0;
	cpu->timecounter_runtime_status = 0U;
	cpu->timecounter_runtime_reads = 0U;

	/* Copies and patches the shared trampoline for this CPU. */
	hal_memcpy(destination, amd64_ap_trampoline_start, image_size);
	*(uint32_t *)(destination + (amd64_ap_trampoline_cr3 -
	    amd64_ap_trampoline_start)) = (uint32_t)amd64_system_cr3();
	*(uint64_t *)(destination + (amd64_ap_trampoline_stack -
	    amd64_ap_trampoline_start)) =
	    (uint64_t)(uintptr_t)amd64_phys_to_direct(
		cpu->bootstrap_stack_paddr) +
	    cpu->bootstrap_stack_size;
	*(uint64_t *)(destination + (amd64_ap_trampoline_cpu -
	    amd64_ap_trampoline_start)) = cpu->logical_id;
	*(uint64_t *)(destination + (amd64_ap_trampoline_entry -
	    amd64_ap_trampoline_start)) =
	    (uint64_t)(uintptr_t)amd64_ap_entry;
	hal_wmb();

	/* Sends the INIT message before either startup message. */
	error = amd64_lapic_send_init(cpu->apic_id);
	if (error != HAL_OK) {
		__atomic_store_n(
			&cpu->timecounter_probe_release,
			1U,
			__ATOMIC_RELEASE);
		return HAL_ERR_IO;
	}
	short_delay();

	/* Sends the first SIPI after the architectural delay. */
	error = amd64_lapic_send_startup(
		cpu->apic_id,
		AMD64_AP_TRAMPOLINE >> 12);
	if (error != HAL_OK) {
		__atomic_store_n(
			&cpu->timecounter_probe_release,
			1U,
			__ATOMIC_RELEASE);
		return HAL_ERR_IO;
	}
	short_delay();

	/* Sends the architecturally conventional second SIPI. */
	(void)amd64_lapic_send_startup(
		cpu->apic_id,
		AMD64_AP_TRAMPOLINE >> 12);

	/* Performs the boot-time TSC bracket handshake with this AP. */
	*timecounter_valid = amd64_timecounter_bsp_validate_ap(cpu);

	/* Waits for readiness or a published startup failure. */
	for (timeout = 0; timeout < 10000000U; timeout++) {
		hal_rmb();

		/* Admits a secondary CPU once it publishes readiness. */
		if (__atomic_load_n(&cpu->ready, __ATOMIC_ACQUIRE) != 0)
			return HAL_OK;

		/* Observes any startup failure published by the secondary CPU. */
		startup_error = __atomic_load_n(
			&cpu->startup_error,
			__ATOMIC_ACQUIRE);

		/* Reports a concrete startup policy failure. */
		if (startup_error != 0) {
			/* Selects a stable diagnostic for the published failure. */
			if (startup_error == AMD64_STARTUP_ERROR_TIMER) {
				reason = "timer-start-failed";
			} else if (startup_error == AMD64_STARTUP_ERROR_XSTATE) {
				reason = "xstate-mismatch";
			} else {
				reason = amd64_apic_policy_result_name(
					(enum amd64_apic_policy_result)startup_error);
			}
			hal_printf(
				"hal: CPU %u (APIC id %u) failed to start: %s\n",
				cpu->logical_id,
				cpu->apic_id,
				reason);
			return HAL_ERR_UNSUPPORTED;
		}

		/* Reduces contention while waiting for the next publication. */
		__asm__ volatile("pause");
	}

	/* Reports expiration of the bounded startup wait. */
	return HAL_ERR_TIMEOUT;
}
