/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A test thread that maps and unmaps a PCI BAR through the device window.
 *
 * The thread takes the longest memory BAR of the machine and, every
 * millisecond, maps a view of it and unmaps the view, cycling through three
 * lengths.  The mappings make the HAL build the page tables of the device
 * window, which the kernel counts and the verify build checks.  With the
 * boot token vmwindowfail also present, every 1000 turns the thread holds
 * up to 128 views of the one length that the HAL's failure injection hits,
 * so that some of the calls fail for lack of memory and the thread counts
 * them.  The thread logs what it saw and never ends.
 */

#include <drivers/pci/pci.h>
#include <drivers/pci/pci-vm-window-test.h>
#include <drivers/kapi/boot.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/platform.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/sched-priority.h>
#include <drivers/kapi/thread.h>
#include <uapi/errno.h>

/* The token that starts the thread. */
#define VM_WINDOW_TEST_TOKEN		"vmwindowtest"

/* The token that turns on the failure injection of the HAL; the thread also holds views then. */
#define VM_WINDOW_TEST_FAIL_TOKEN	"vmwindowfail"

/* The length the HAL's failure injection hits: 2 MiB and 8 KiB.  It is HAL_WINDOW_FAULT_SIZE of src/hal/window-fault.h and KERN_HAL_WINDOW_FAULT_SIZE of include/kern/hal-window.h; change the three together. */
#define VM_WINDOW_TEST_FAULT_SIZE	(0x200000ULL + 0x2000ULL)

/* The step between the views held in the fault phase: one page. */
#define VM_WINDOW_TEST_VIEW_STEP	0x1000ULL

/* The most views held at once in the fault phase. */
#define VM_WINDOW_TEST_VIEWS		128U

/* The number of lengths the plain phase cycles through. */
#define VM_WINDOW_TEST_LENGTHS		3U

/* The turns between two fault phases. */
#define VM_WINDOW_TEST_FAULT_PERIOD	1000U

/* The turns between two lines of the log. */
#define VM_WINDOW_TEST_LOG_PERIOD	1000U

/* The choice of a BAR: the longest memory BAR seen so far. */
struct vm_window_test_choice {
	uint64_t address;	/* the BAR's address; 0 while none is chosen */
	uint64_t size;		/* the BAR's size in bytes */
	int prefetchable;	/* nonzero when the BAR is prefetchable */
};

/* The counts of one length: calls that took the three kinds of answer. */
struct vm_window_test_count {
	uint64_t ok;		/* mapped */
	uint64_t enomem;	/* refused for lack of memory */
	uint64_t other;		/* any other answer */
};

/* The lengths of the plain phase, before they are cut to the BAR. */
static const uint64_t vm_window_test_lengths[VM_WINDOW_TEST_LENGTHS] = {
	0x1000ULL,
	0x10000ULL,
	0x200000ULL + 0x1000ULL
};

static int vm_window_test_choose_visit(struct drv_pci_device *device, void *argument);
static void vm_window_test_thread(void *argument);
static void vm_window_test_map_once(const struct vm_window_test_choice *choice,
    uint64_t offset, uint64_t length, void **mapped, struct vm_window_test_count *count);
static void vm_window_test_fault_phase(const struct vm_window_test_choice *choice,
    uint64_t *maps, uint64_t *enomem);
static void vm_window_test_log(const struct vm_window_test_count *counts, uint64_t turns);

/* Starts the thread when the boot command line asks for it. */
void
drv_pci_vm_window_test_start(void)
{
	const char *line;
	struct thread *thread;
	int present;
	int error;

	/* The boot command line; without the token there is nothing to do. */
	line = kern_boot_handoff("boot.command-line");
	if (line == NULL)
		return;
	present = kern_boot_parameters_token_present(line, VM_WINDOW_TEST_TOKEN);
	if (!present)
		return;

	/* The thread does the work, so that boot goes on. */
	thread = NULL;
	error = kthread_create(vm_window_test_thread, NULL, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		kern_logf("vmwintest: cannot create the thread: %d\n", error);
		return;
	}
	thread_start(thread);
	kern_logf("vmwintest: started\n");

	/* Succeeded: the thread runs. */
}

/* Keeps the longer of two memory BARs, over every device. */
static int
vm_window_test_choose_visit(
	struct drv_pci_device *device,
	void *argument)
{
	struct vm_window_test_choice *choice;
	struct drv_pci_bar bar;
	unsigned count;
	unsigned index;
	int error;

	/* The choice that every device updates. */
	choice = (struct vm_window_test_choice *)argument;

	/* Looks at each BAR of the device. */
	count = drv_pci_device_bar_count(device);
	for (index = 0U; index < count; index++) {
		error = drv_pci_device_bar(device, index, &bar);
		if (error != 0)
			continue;
		if (bar.type != DRV_PCI_BAR_MEMORY32 && bar.type != DRV_PCI_BAR_MEMORY64)
			continue;
		if (bar.bus_address == 0ULL || bar.size <= choice->size)
			continue;

		/* A longer BAR than the one held. */
		choice->address = bar.bus_address;
		choice->size = bar.size;
		choice->prefetchable = bar.prefetchable ? 1 : 0;
	}

	/* Succeeded: goes on to the next device. */
	return 0;
}

/* Maps one view and unmaps it, and counts how the map ended. */
static void
vm_window_test_map_once(
	const struct vm_window_test_choice *choice,
	uint64_t offset,
	uint64_t length,
	void **mapped,
	struct vm_window_test_count *count)
{
	unsigned attributes;
	int error;

	/* A prefetchable BAR may be written combined; any other is uncached. */
	attributes = choice->prefetchable ? KERN_DEVICE_WRITECOMBINE : KERN_DEVICE_UNCACHED;

	/* Maps the view; the caller unmaps it. */
	*mapped = NULL;
	error = kern_device_map(choice->address + offset, (size_t)length, attributes, mapped);
	if (error == 0) {
		count->ok++;
		return;
	}
	if (error == ENOMEM)
		count->enomem++;
	else
		count->other++;
}

/* Holds up to 128 views of the injected length at once, then unmaps them. */
static void
vm_window_test_fault_phase(
	const struct vm_window_test_choice *choice,
	uint64_t *maps,
	uint64_t *enomem)
{
	void *views[VM_WINDOW_TEST_VIEWS];
	struct vm_window_test_count count;
	unsigned wanted;
	unsigned index;
	uint64_t spare;

	/* The number of views the BAR can hold, at one page apart; none when the BAR is too short. */
	wanted = 0U;
	if (choice->size >= VM_WINDOW_TEST_FAULT_SIZE) {
		spare = choice->size - VM_WINDOW_TEST_FAULT_SIZE;
		spare /= VM_WINDOW_TEST_VIEW_STEP;
		wanted = spare >= (uint64_t)(VM_WINDOW_TEST_VIEWS - 1U) ?
		    VM_WINDOW_TEST_VIEWS : (unsigned)spare + 1U;
	}
	if (wanted == 0U)
		return;

	/* Maps every view before any is unmapped, so that the tables pile up. */
	count.ok = 0ULL;
	count.enomem = 0ULL;
	count.other = 0ULL;
	for (index = 0U; index < wanted; index++) {
		views[index] = NULL;
		vm_window_test_map_once(choice, (uint64_t)index * VM_WINDOW_TEST_VIEW_STEP,
		    VM_WINDOW_TEST_FAULT_SIZE, &views[index], &count);
	}

	/* Unmaps what was mapped. */
	for (index = 0U; index < wanted; index++) {
		if (views[index] == NULL)
			continue;
		(void)kern_device_unmap(views[index], (size_t)VM_WINDOW_TEST_FAULT_SIZE);
	}

	/* What the phase saw. */
	*maps += (uint64_t)wanted;
	*enomem += count.enomem;
}

/* Logs the counts of the three lengths. */
static void
vm_window_test_log(
	const struct vm_window_test_count *counts,
	uint64_t turns)
{
	unsigned index;

	/* One line for each length. */
	for (index = 0U; index < VM_WINDOW_TEST_LENGTHS; index++)
		kern_logf("vmwintest: turns=%llu length=0x%llx ok=%llu enomem=%llu other=%llu\n",
		    (unsigned long long)turns,
		    (unsigned long long)vm_window_test_lengths[index],
		    (unsigned long long)counts[index].ok,
		    (unsigned long long)counts[index].enomem,
		    (unsigned long long)counts[index].other);
}

/* The thread: map and unmap a BAR every millisecond until the machine stops. */
static void
vm_window_test_thread(
	void *argument)
{
	struct vm_window_test_choice choice;
	struct vm_window_test_count counts[VM_WINDOW_TEST_LENGTHS];
	const char *line;
	uint64_t fault_maps;
	uint64_t fault_enomem;
	uint64_t turns;
	uint64_t length;
	uint64_t period;
	void *mapped;
	unsigned slot;
	int fault_on;

	(void)argument;

	/* The BAR to map: the longest memory BAR of the machine. */
	choice.address = 0ULL;
	choice.size = 0ULL;
	choice.prefetchable = 0;
	(void)drv_pci_foreach_device(vm_window_test_choose_visit, &choice);
	if (choice.address == 0ULL) {
		kern_logf("vmwintest: no memory BAR; stopped\n");
		thread_exit(0);
	}
	kern_logf("vmwintest: BAR 0x%llx size 0x%llx prefetchable %d\n",
	    (unsigned long long)choice.address, (unsigned long long)choice.size, choice.prefetchable);

	/* Whether the fault phase runs; it needs the HAL's injection to be on. */
	fault_on = 0;
	line = kern_boot_handoff("boot.command-line");
	if (line != NULL)
		fault_on = kern_boot_parameters_token_present(line, VM_WINDOW_TEST_FAIL_TOKEN);
	if (fault_on && choice.size < VM_WINDOW_TEST_FAULT_SIZE) {
		kern_logf("vmwintest: no fault phase: the BAR is shorter than the injected length\n");
		fault_on = 0;
	}

	/* The counts start at zero. */
	for (slot = 0U; slot < VM_WINDOW_TEST_LENGTHS; slot++) {
		counts[slot].ok = 0ULL;
		counts[slot].enomem = 0ULL;
		counts[slot].other = 0ULL;
	}
	fault_maps = 0ULL;
	fault_enomem = 0ULL;
	turns = 0ULL;

	/* Every turn maps and unmaps one view, and sleeps for a millisecond. */
	period = kern_ms_to_ticks(1ULL);
	for (;;) {
		slot = (unsigned)(turns % VM_WINDOW_TEST_LENGTHS);
		length = vm_window_test_lengths[slot];
		if (length > choice.size)
			length = choice.size;
		mapped = NULL;
		vm_window_test_map_once(&choice, 0ULL, length, &mapped, &counts[slot]);
		if (mapped != NULL)
			(void)kern_device_unmap(mapped, (size_t)length);
		turns++;

		/* The fault phase every 1000 turns. */
		if (fault_on && (turns % VM_WINDOW_TEST_FAULT_PERIOD) == 0ULL) {
			vm_window_test_fault_phase(&choice, &fault_maps, &fault_enomem);
			kern_logf("vmwintest: fault phase maps=%llu enomem=%llu\n",
			    (unsigned long long)fault_maps, (unsigned long long)fault_enomem);
		}

		/* The log every 1000 turns. */
		if ((turns % VM_WINDOW_TEST_LOG_PERIOD) == 0ULL)
			vm_window_test_log(counts, turns);

		kern_thread_sleep_until(clock_ticks() + period);
	}
}
