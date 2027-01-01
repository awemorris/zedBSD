/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Probes and attaches SDHCI controllers discovered through ACPI namespace
 * enumeration, such as standard SD host controllers (PNP0D40) on Intel Atom
 * SoCs (Moorefield / Merrifield / Bay Trail).
 *
 * A controller whose slot has no card is watched too, with a unit number left
 * over after the walk, so that the numbers of the cards found at the boot do
 * not depend on an empty slot ahead of them.
 */

#include "drivers/mmc/sdhci-acpi.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/acpi/acpi.h>
#include <drivers/mmc/mmc-slot.h>
#include <drivers/mmc/sdhci.h>
#include <drivers/kapi/disk.h>
#include <uapi/errno.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/pmem.h>

/* PNP0D40 as a string and as the EISA identifier _HID and _CID may give instead. */
#define SDHCI_ACPI_ID_STRING		"PNP0D40"
#define SDHCI_ACPI_ID_EISA		0x400dd041U

/* _STA present bit */
#define ACPI_STATUS_PRESENT		0x01U

/* Default window size if not specified in CRS */
#define SDHCI_ACPI_DEFAULT_WINDOW	0x1000U

/*
 * A controller whose slot had no card, kept mapped until the walk is over and
 * the units the cards did not take are known.
 */
struct sdhci_acpi_empty {
	struct drv_sdhci_config config;
	uint64_t length;
	char path[64];
};

/* State maintained across the ACPI namespace walk */
struct sdhci_acpi_walk_state {
	unsigned unit_count;
	unsigned attached;

	/* The empty slots, in the order the walk found them. */
	struct sdhci_acpi_empty empty[DRV_SDHCI_UNIT_MAX];
	unsigned empty_count;
};

/* Resource info extracted from _CRS */
struct sdhci_acpi_resource_info {
	uint64_t base;
	uint64_t length;
	bool found;
};

static bool sdhci_acpi_probed;

static void log_attach_failure(uint64_t physical_base, const char *path, int error);
static void watch_empty_slots(struct sdhci_acpi_walk_state *state);
static int watch_slot(unsigned unit, struct disk *disk, const char *path);

/* Tells whether an identifier object is PNP0D40 (or compatible Intel SDHCI). */
static bool
sdhci_acpi_id_matches(
	const struct drv_acpi_object *object)
{
	enum drv_acpi_type type;
	const char *text;
	uint64_t value;
	size_t length;

	if (object == NULL)
		return false;

	type = drv_acpi_object_type(object);
	if (type == DRV_ACPI_TYPE_INTEGER) {
		value = drv_acpi_object_integer(object);
		if (value == SDHCI_ACPI_ID_EISA)
			return true;
		return false;
	}

	if (type != DRV_ACPI_TYPE_STRING)
		return false;

	text = drv_acpi_object_string(object, &length);
	if (text == NULL)
		return false;

	if (kern_strcmp(text, SDHCI_ACPI_ID_STRING) == 0)
		return true;
	if (kern_strcmp(text, "INT33BB") == 0)
		return true;
	if (kern_strcmp(text, "INT3436") == 0)
		return true;
	if (kern_strcmp(text, "INT344D") == 0)
		return true;
	if (kern_strcmp(text, "80860F14") == 0)
		return true;
	if (kern_strcmp(text, "80860F16") == 0)
		return true;

	return false;
}

/* Tells whether a device's _HID or _CID names an SDHCI controller. */
static bool
sdhci_acpi_matches(
	struct drv_acpi_node *node)
{
	struct drv_acpi_object *object;
	struct drv_acpi_object *element;
	enum drv_acpi_type type;
	unsigned count;
	unsigned index;
	bool matched;
	int error;

	/* The hardware identifier first. */
	object = NULL;
	error = drv_acpi_evaluate(node, "_HID", NULL, 0U, &object);
	if (error == 0 && object != NULL) {
		matched = sdhci_acpi_id_matches(object);
		drv_acpi_object_release(object);
		if (matched)
			return true;
	}

	/* Then the compatible identifiers: one, or a package of them. */
	object = NULL;
	error = drv_acpi_evaluate(node, "_CID", NULL, 0U, &object);
	if (error != 0 || object == NULL)
		return false;

	matched = false;
	type = drv_acpi_object_type(object);
	if (type == DRV_ACPI_TYPE_PACKAGE) {
		count = drv_acpi_object_package_count(object);
		for (index = 0; index < count; index++) {
			element = drv_acpi_object_package_element(object, index);
			matched = sdhci_acpi_id_matches(element);
			if (matched)
				break;
		}
	} else {
		matched = sdhci_acpi_id_matches(object);
	}

	drv_acpi_object_release(object);
	return matched;
}

/* Tells whether a device is present: its _STA says so, or it has none. */
static bool
sdhci_acpi_present(
	struct drv_acpi_node *node)
{
	uint64_t status;
	int error;

	error = drv_acpi_evaluate_integer(node, "_STA", &status);
	if (error != 0)
		return true;

	return (status & ACPI_STATUS_PRESENT) != 0U;
}

/* Resource visitor for _CRS */
static int
sdhci_acpi_resource_visitor(
	const struct drv_acpi_resource *resource,
	void *argument)
{
	struct sdhci_acpi_resource_info *info = argument;

	if (resource->kind != DRV_ACPI_RESOURCE_MEMORY)
		return 0;

	if (resource->length == 0)
		return 0;

	if (!info->found) {
		info->base = resource->base;
		info->length = resource->length;
		info->found = true;
	}

	return 0;
}

/* ACPI namespace walk visitor */
static int
sdhci_acpi_visitor(
	struct drv_acpi_node *node,
	unsigned depth,
	void *argument)
{
	struct sdhci_acpi_walk_state *state;
	struct sdhci_acpi_resource_info res_info;
	struct drv_sdhci_config config;
	struct sdhci_acpi_empty *empty;
	struct disk *disk;
	char path[64];
	void *registers;
	int error;

	(void)depth;
	state = argument;

	if (drv_acpi_node_type(node) != DRV_ACPI_TYPE_DEVICE)
		return 0;

	if (!sdhci_acpi_matches(node))
		return 0;

	if (!sdhci_acpi_present(node))
		return 0;

	if (state->unit_count >= DRV_SDHCI_UNIT_MAX)
		return -1;

	error = drv_acpi_node_path(node, path, sizeof(path));
	if (error != 0)
		(void)kern_snprintf(path, sizeof(path), "(sdhci-acpi)");

	res_info.base = 0;
	res_info.length = 0;
	res_info.found = false;

	error = drv_acpi_resources_walk(node, NULL, sdhci_acpi_resource_visitor, &res_info);
	if (error != 0 || !res_info.found) {
		kern_logf("sdhci-acpi: %s has no memory resource in _CRS\n", path);
		return 1;
	}

	if (res_info.length == 0)
		res_info.length = SDHCI_ACPI_DEFAULT_WINDOW;

	error = kern_device_map(res_info.base, res_info.length, KERN_DEVICE_UNCACHED, &registers);
	if (error != 0) {
		kern_logf("sdhci-acpi: failed to map MMIO 0x%llx for %s (error %d)\n",
			  (unsigned long long)res_info.base, path, error);
		return 1;
	}

	config.registers = registers;
	config.physical_base = res_info.base;
	config.base_clock_hz = 0;
	config.max_clock_hz = 0;
	config.quirks = DRV_SDHCI_QUIRK_FORCE_CD;
	config.card_present = NULL;
	config.context = NULL;
	config.unit = state->unit_count;

	disk = NULL;
	error = drv_sdhci_attach(&config, &disk);

	/* A slot without a card times out; it is kept mapped and watched once the walk is over. */
	if (error == ETIMEDOUT && state->empty_count < DRV_SDHCI_UNIT_MAX) {
		empty = &state->empty[state->empty_count];
		empty->config = config;
		empty->length = res_info.length;
		(void)kern_snprintf(empty->path, sizeof(empty->path), "%s", path);
		state->empty_count++;

		/* The unit stays free for a controller with a card further on. */
		return 1;
	}

	/* Any other failure gives the controller up. */
	if (error != 0) {
		log_attach_failure(res_info.base, path, error);
		(void)kern_device_unmap(registers, res_info.length);
		return 1;
	}

	state->unit_count++;
	state->attached++;

	kern_logf_debug(KERN_LOG_CLASS_STORAGE,
			"sdhci-acpi: %s at 0x%llx attached as %s\n",
			path, (unsigned long long)res_info.base, disk->d_name);

	/* Watches the slot for the card being taken out and put back. */
	(void)watch_slot(config.unit, disk, path);

	/* Return 1 to skip children of this controller device */
	return 1;
}

/* Says a controller was given up, with the error that stopped it. */
static void
log_attach_failure(
	uint64_t physical_base,
	const char *path,
	int error)
{
	/* The same line serves a controller given up during and after the walk. */
	kern_logf("sdhci-acpi: attach failed at 0x%llx for %s (error %d)\n",
		  (unsigned long long)physical_base, path, error);
}

/*
 * Takes over the empty slots with the units the cards left, and watches them
 * for a card.  A slot that cannot be watched is unmapped.
 */
static void
watch_empty_slots(
	struct sdhci_acpi_walk_state *state)
{
	struct sdhci_acpi_empty *empty;
	unsigned index;
	void *registers;
	int error;

	/* Takes the empty slots in the order the walk found them. */
	for (index = 0; index < state->empty_count; index++) {
		empty = &state->empty[index];
		registers = (void *)(uintptr_t)empty->config.registers;

		/* With no unit left, the slot is given up as its failed attach. */
		if (state->unit_count >= DRV_SDHCI_UNIT_MAX) {
			log_attach_failure(empty->config.physical_base, empty->path, ETIMEDOUT);
			(void)kern_device_unmap(registers, empty->length);
			continue;
		}

		/* Takes the controller under the next unit, unless it is not a removable card's slot or does not answer. */
		empty->config.unit = state->unit_count;
		error = drv_sdhci_attach_empty(&empty->config);
		if (error != 0) {
			log_attach_failure(empty->config.physical_base, empty->path, ETIMEDOUT);
			kern_logf("sdhci-acpi: %s is not watched (%d)\n", empty->path, error);
			(void)kern_device_unmap(registers, empty->length);
			continue;
		}

		/* The unit is the slot's from now on. */
		state->unit_count++;

		/* The watcher brings up a card put into the slot later. */
		error = watch_slot(empty->config.unit, NULL, empty->path);
		if (error != 0)
			continue;

		/* Says which disk a card put into the slot becomes. */
		kern_logf_debug(KERN_LOG_CLASS_STORAGE,
				"sdhci-acpi: %s at 0x%llx has no card, watched as mmcblk%u\n",
				empty->path,
				(unsigned long long)empty->config.physical_base,
				empty->config.unit);
	}
}

/* Registers a unit's slot with the watcher; without a detect line the card is asked. */
static int
watch_slot(
	unsigned unit,
	struct disk *disk,
	const char *path)
{
	struct mmc_slot_config slot;
	int error;

	/* Describes the slot to the watcher. */
	slot.unit = unit;
	slot.check = drv_sdhci_check;
	slot.attach = drv_sdhci_reattach;
	slot.card_present = NULL;
	slot.context = NULL;

	/* Hands it over, with the disk of the card or none yet. */
	error = mmc_slot_register(&slot, disk);
	if (error != 0) {
		kern_logf("sdhci-acpi: %s is not watched (%d)\n", path, error);
		return error;
	}

	/* Succeeded: the slot is watched. */
	return 0;
}

/*
 * Probes the ACPI namespace for SD host controllers and attaches them.
 * Returns the number of successfully attached controllers.
 */
int
drv_sdhci_acpi_probe(
	void)
{
	struct sdhci_acpi_walk_state state;
	int error;

	if (sdhci_acpi_probed)
		return 0;
	sdhci_acpi_probed = true;

	state.unit_count = 0;
	state.attached = 0;
	state.empty_count = 0;

	error = drv_acpi_walk(NULL, sdhci_acpi_visitor, &state);

	/* Watches the empty slots with the units left over, even when the walk ended early. */
	watch_empty_slots(&state);

	if (error < 0 && state.attached == 0)
		return error;

	return (int)state.attached;
}
