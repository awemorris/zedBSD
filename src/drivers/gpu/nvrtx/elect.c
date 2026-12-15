/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The election of the GPU the nvrtx driver starts when the firmware's
 * picture is on no GPU a driver keeps.
 *
 * The attach of each GPU decides alone, in the middle of the PCI scan, so it
 * can see neither the GPUs found after it nor the owner of the firmware's
 * picture.  A GPU the attach refuses for lack of a picture therefore offers
 * itself here.  Once the root file system is live, which is after every
 * device is found, a thread looks for the function that decodes the
 * firmware's picture.  When that function is absent or has no driver bound
 * (an older NVIDIA GPU, a baseboard controller, a GPU the system has no
 * driver for), one offered GPU is chosen and probed again, and the attach
 * then starts it like a forced one.  When a driver keeps the picture, the
 * election does nothing and every offered GPU stays with the firmware.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/pci/pci.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/platform.h>
#include <drivers/kapi/sysctl.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/sched-priority.h>
#include <uapi/errno.h>

#include "drivers/gpu/nvrtx/nvrtx-private.h"

/* The most GPUs one boot's election holds. */
#define ELECT_CANDIDATES_MAX		8U

/* The most memory BARs the owner search reads before it gives up. */
#define ELECT_WINDOWS_MAX		256U

/* The name the loader hands the firmware's framebuffer over under. */
#define ELECT_FRAMEBUFFER_HANDOFF	"pcat.framebuffer"

/* The longest place text of the primary parameter: ssss:bb:dd.f and a margin. */
#define ELECT_PLACE_TEXT_MAX		24U

/*
 * One GPU that offered itself.
 *
 * The PCI device outlives the election (the PCI core keeps it until power
 * off), so the election probes it again later from its own thread.
 */
struct elect_candidate {
	struct drv_pci_device *pci;
	struct drv_pci_address place;
	const char *chip;
};

/*
 * The memory BARs of every PCI function, gathered while the owner search
 * walks the functions.
 */
struct elect_scan {
	struct nvrtx_elect_window *windows;
	unsigned count;
	unsigned capacity;
	/* Nonzero when the table filled up and some BAR was not recorded. */
	int overflowed;
};

/*
 * The election's state: who offered, whether the thread exists, and the result.
 *
 * lock protects every field.  The attach, which offers and later asks who
 * won, and the election thread, which decides, both take it; it is not held
 * while a winner is probed again, because that probe enters the attach.  It
 * lives from the registration of the driver to power off.
 */
struct elect_state {
	struct mutex lock;
	struct elect_candidate candidates[ELECT_CANDIDATES_MAX];
	unsigned count;
	/* Nonzero once the election thread was created: it is created once. */
	int thread_made;
	/* Nonzero once the choice was made; later offers and probes are not counted. */
	int decided;
	/* Nonzero when a winner was chosen; winner is then its place. */
	int has_winner;
	struct drv_pci_address winner;
	/* Nonzero while the election holds the graphical login back as an attaching GPU. */
	int attach_counted;
};

/*
 * The one election of this boot.
 *
 * Its zero value is no candidate, no thread and no winner; nvrtx_elect_init
 * prepares the lock before the first function is offered.
 */
static struct elect_state elect_state;

static void elect_run(void *argument);
static int elect_collect(struct drv_pci_device *pci, void *argument);
static enum nvrtx_fb_owner elect_owner(uint64_t base, uint64_t bytes, const struct drv_pci_address *candidates, unsigned candidate_count, struct drv_pci_address *owner_place);

/*
 * Prepares the election's lock before the PCI driver is registered.
 *
 * Registering the driver probes the functions already listed at once, so
 * the lock must exist before that.
 */
void
nvrtx_elect_init(void)
{
	/* Creates the lock the attach and the election thread share. */
	(void)mutex_init(&elect_state.lock, LOCK_RANK_DEVICE, "nvrtx elect");
}

/*
 * Offers a GPU the attach refused for lack of a firmware picture.
 *
 * The first offer starts the election thread and makes the graphical login
 * wait, as a GPU that is still attaching does, until the election ends.
 */
int
nvrtx_elect_offer(
	struct nvrtx_device *device)
{
	struct thread *thread;
	struct elect_candidate *candidate;
	int error;

	/* Takes the election's state. */
	mutex_lock(&elect_state.lock);

	/* An offer after the choice (a probe of the winner, or a late function) is not counted. */
	if (elect_state.decided != 0) {
		mutex_unlock(&elect_state.lock);
		return 0;
	}

	/* The table holds a bounded number of GPUs; one more stays with the firmware, as before. */
	if (elect_state.count == ELECT_CANDIDATES_MAX) {
		mutex_unlock(&elect_state.lock);
		return ENOSPC;
	}

	/* Creates the election thread for the first offer. */
	thread = NULL;
	if (elect_state.thread_made == 0) {
		error = kthread_create(elect_run, NULL, SCHED_PRIORITY_DEFAULT, &thread);
		if (error != 0) {
			mutex_unlock(&elect_state.lock);
			return error;
		}

		elect_state.thread_made = 1;
	}

	/* Records the GPU; its PCI device and chip name stay valid for the election. */
	candidate = &elect_state.candidates[elect_state.count];
	candidate->pci = device->pci;
	candidate->place = device->address;
	candidate->chip = device->chip.name;
	elect_state.count++;

	/* The graphical login waits for a GPU that may still be started. */
	if (elect_state.attach_counted == 0) {
		elect_state.attach_counted = 1;
		kern_gpu_attach_begin();
	}

	/* Starts the thread only now that its candidate is recorded. */
	if (thread != NULL)
		kern_thread_start_detached(thread);

	mutex_unlock(&elect_state.lock);

	/* Succeeded: the GPU is offered and the election will run after the root is live. */
	return 0;
}

/*
 * Reports whether the election chose the function at this place.
 */
bool
nvrtx_elect_won(
	const struct drv_pci_address *place)
{
	bool won;
	int order;

	/* Asks the state under the lock. */
	won = false;
	mutex_lock(&elect_state.lock);

	if (elect_state.has_winner != 0) {
		order = nvrtx_elect_place_compare(&elect_state.winner, place);
		if (order == 0)
			won = true;
	}

	mutex_unlock(&elect_state.lock);

	/* Reports whether this function was chosen. */
	return won;
}

/*
 * Runs the election once the root file system is live.
 *
 * It reads the loader's framebuffer, finds who decodes it, chooses among
 * the offered GPUs by the boot parameter or the smallest place, and probes
 * the winner again, which starts it through the attach.
 */
static void
elect_run(
	void *argument)
{
	struct drv_pci_address candidate_places[ELECT_CANDIDATES_MAX];
	struct drv_pci_address owner_place;
	struct drv_pci_address primary;
	struct drv_pci_address winner_place;
	const struct drv_pci_address *primary_place;
	struct drv_pci_device *winner_pci;
	struct drv_pci_device *owner_pci;
	struct kern_boot_framebuffer framebuffer;
	enum nvrtx_fb_owner owner;
	const char *winner_chip;
	const char *owner_text;
	char text[ELECT_PLACE_TEXT_MAX];
	uint64_t base;
	uint64_t bytes;
	unsigned count;
	unsigned index;
	unsigned vendor;
	unsigned product;
	bool found;
	int picked;
	int counted;
	int error;

	UNUSED_PARAMETER(argument);

	/* Waits until every device is found: the root file system mounts after the platform's discovery. */
	(void)nvrtx_file_root_wait();

	/* Reads the framebuffer the loader handed over; none means no picture to own. */
	base = 0U;
	bytes = 0U;
	error = kern_boot_framebuffer(ELECT_FRAMEBUFFER_HANDOFF, &framebuffer);
	if (error == 0) {
		base = framebuffer.physical_base;
		bytes = framebuffer.size;
	}

	/* Copies the offered places out, so the owner search runs without the lock. */
	mutex_lock(&elect_state.lock);

	count = elect_state.count;
	for (index = 0U; index < count; index++)
		candidate_places[index] = elect_state.candidates[index].place;

	mutex_unlock(&elect_state.lock);

	/* Finds who decodes the framebuffer and whether a driver keeps it. */
	owner = elect_owner(base, bytes, candidate_places, count, &owner_place);

	/* Reads the boot parameter that names the GPU to start. */
	primary_place = NULL;
	found = nvrtx_stage_value("nvrtx.primary", text, sizeof(text));
	if (found) {
		error = nvrtx_elect_place_parse(text, kern_strlen(text), &primary);
		if (error == 0) {
			primary_place = &primary;
		} else {
			nvrtx_stage_mark("elect: nvrtx.primary=%s is not a PCI place", text);
		}
	}

	/* Chooses and records the result in one step, so the attach of the winner sees it. */
	mutex_lock(&elect_state.lock);

	picked = nvrtx_elect_pick(candidate_places, count, owner, primary_place);
	winner_pci = NULL;
	winner_chip = NULL;
	kern_memset(&winner_place, 0, sizeof(winner_place));
	if (picked >= 0) {
		winner_place = elect_state.candidates[picked].place;
		elect_state.winner = winner_place;
		elect_state.has_winner = 1;
		winner_pci = elect_state.candidates[picked].pci;
		winner_chip = elect_state.candidates[picked].chip;
	}

	elect_state.decided = 1;

	mutex_unlock(&elect_state.lock);

	/* Names who owns the picture for the log. */
	owner_text = "a driver keeps it";
	if (owner == NVRTX_FB_OWNER_ABSENT)
		owner_text = "none handed over";
	if (owner == NVRTX_FB_OWNER_NONE)
		owner_text = "on no function";
	if (owner == NVRTX_FB_OWNER_UNBOUND)
		owner_text = "no driver";

	vendor = 0U;
	product = 0U;
	owner_pci = NULL;
	if (owner == NVRTX_FB_OWNER_UNBOUND || owner == NVRTX_FB_OWNER_BOUND)
		owner_pci = drv_pci_find_device(&owner_place);

	if (owner_pci != NULL) {
		vendor = drv_pci_device_vendor(owner_pci);
		product = drv_pci_device_product(owner_pci);
	}

	if (owner_pci != NULL) {
		nvrtx_stage_mark("elect: fb at %llx on %02x:%02x.%u %04x:%04x, %s; %u offered",
		    (unsigned long long)base,
		    (unsigned)owner_place.bus,
		    (unsigned)owner_place.device,
		    (unsigned)owner_place.function,
		    vendor,
		    product,
		    owner_text,
		    count);
	} else {
		nvrtx_stage_mark("elect: fb at %llx, %s; %u offered", (unsigned long long)base, owner_text, count);
	}

	/* Probes the winner again; the attach starts it as a chosen GPU. */
	if (winner_pci != NULL) {
		error = drv_pci_device_probe(winner_pci);
		nvrtx_stage_mark("elect: %s at %02x:%02x.%u probed (%d)",
		    winner_chip,
		    (unsigned)winner_place.bus,
		    (unsigned)winner_place.device,
		    (unsigned)winner_place.function,
		    error);
	}

	/* The winner's own start counts as attaching by now, so the login keeps waiting without a gap. */
	mutex_lock(&elect_state.lock);

	counted = elect_state.attach_counted;
	elect_state.attach_counted = 0;

	mutex_unlock(&elect_state.lock);

	if (counted != 0)
		kern_gpu_attach_end();
}

/*
 * Gathers one function's memory BARs into the owner search's table.
 */
static int
elect_collect(
	struct drv_pci_device *pci,
	void *argument)
{
	struct elect_scan *scan;
	struct drv_pci_bar bar;
	struct nvrtx_elect_window *window;
	struct drv_pci_driver *driver;
	unsigned count;
	unsigned index;
	int error;

	scan = argument;

	/* Reads every BAR slot of the function. */
	count = drv_pci_device_bar_count(pci);
	for (index = 0U; index < count; index++) {
		error = drv_pci_device_bar(pci, index, &bar);
		if (error != 0)
			continue;

		/* Only a memory BAR can hold a framebuffer; an unassigned one decodes nothing. */
		if (bar.type != DRV_PCI_BAR_MEMORY32 && bar.type != DRV_PCI_BAR_MEMORY64)
			continue;

		if (bar.size == 0U || bar.bus_address == 0U)
			continue;

		/* A full table drops the rest and says so to the caller. */
		if (scan->count == scan->capacity) {
			scan->overflowed = 1;
			continue;
		}

		/* Records the BAR with the function's place and whether a driver is bound to it. */
		window = &scan->windows[scan->count];
		drv_pci_device_address(pci, &window->place);
		window->base = bar.bus_address;
		window->size = bar.size;
		window->bound = 0;
		driver = drv_pci_device_driver(pci);
		if (driver != NULL)
			window->bound = 1;

		scan->count++;
	}

	/* Succeeded: keeps walking the functions. */
	return 0;
}

/*
 * Finds who decodes the firmware's picture among all PCI functions.
 *
 * A table that overflowed cannot show the owner, so the picture is taken as
 * owned by no function; the election then offers the GPUs as it would for any
 * picture no driver keeps.
 */
static enum nvrtx_fb_owner
elect_owner(
	uint64_t base,
	uint64_t bytes,
	const struct drv_pci_address *candidates,
	unsigned candidate_count,
	struct drv_pci_address *owner_place)
{
	struct elect_scan scan;
	enum nvrtx_fb_owner owner;
	int error;

	/* Allocates the table off the stack. */
	scan.windows = kern_calloc(ELECT_WINDOWS_MAX, sizeof(scan.windows[0]));
	if (scan.windows == NULL) {
		nvrtx_stage_mark("elect: no memory for the owner search");
		owner_place->segment = 0U;
		owner_place->bus = 0U;
		owner_place->device = 0U;
		owner_place->function = 0U;

		return NVRTX_FB_OWNER_NONE;
	}

	scan.count = 0U;
	scan.capacity = ELECT_WINDOWS_MAX;
	scan.overflowed = 0;

	/* Gathers every function's memory BARs. */
	error = drv_pci_foreach_device(elect_collect, &scan);
	if (error != 0)
		nvrtx_stage_mark("elect: the PCI walk stopped (%d)", error);

	if (scan.overflowed != 0) {
		nvrtx_stage_mark("elect: more than %u BARs; the owner is not looked for", ELECT_WINDOWS_MAX);
		scan.count = 0U;
	}

	/* Classifies the owner from the table. */
	owner = nvrtx_elect_owner(base, bytes, scan.windows, scan.count, candidates, candidate_count, owner_place);

	kern_free(scan.windows);

	/* Reports who owns the picture. */
	return owner;
}
