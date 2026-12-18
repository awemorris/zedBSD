/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ACPI property reader of the Intel ACE audio driver.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/acpi/acpi.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <uapi/errno.h>

#include "ace-acpi.h"
#include "ace-dsd.h"
#include "ace-internal.h"

/*
 * The most devices a search for a device by name or for the functions of a
 * peripheral keeps as candidates, and the most devices the walk of the
 * manager's children can keep.
 */
#define ACPI_CANDIDATES_MAX 8U
#define ACPI_CANDIDATES_CAPACITY 16U

/* The size of the buffer a candidate's path is written into. */
#define ACPI_PATH_MAX 96U

/* The name of the SoundWire manager device in the namespace. */
#define ACPI_MANAGER_NAME "SNDW"

/*
 * The _ADR of the SoundWire manager device: link type 4 in bits 31:28 and
 * nothing else.
 *
 * Value(s) referenced: Linux 7.1 sound/hda/core/intel-sdw-acpi.c
 * (SDW_LINK_TYPE, ctrl_addr).
 */
#define ACPI_MANAGER_ADR ((uint64_t)0x40000000U)

/*
 * The position of the link number inside the _ADR of a SoundWire peripheral
 * and its width.
 *
 * Value(s) referenced: Linux 7.1 include/linux/soundwire/sdw.h
 * (SDW_DISCO_LINK_ID_MASK).
 */
#define ACPI_PERIPHERAL_LINK_SHIFT 48U
#define ACPI_PERIPHERAL_LINK_MASK 0xFU

/*
 * The _ADR of the peripheral's smart-amplifier function.
 *
 * Value(s) referenced: Linux 7.1 drivers/spi/spi-cs42l43.c
 * (cs42l43_find_xu_node, func_smart_amp).
 */
#define ACPI_SMART_AMP_FUNCTION ((uint64_t)1U)

/* The most sidecar amplifiers the smart-amplifier function lists that are read. */
#define ACPI_SIDECARS_MAX 4U

/*
 * The conventional name of a function's expansion package, tried when the
 * function's own properties do not name one.
 *
 * Some platform firmware gives a function the package without the _DSD that
 * would point at it; every function of such a platform that carries vendor
 * properties keeps them under this name.
 */
#define ACPI_EXPANSION_NAME "EXT0"

/*
 * The fields of a peripheral's _ADR the log shows: the manufacturer in bits
 * 39:24 and the part in bits 23:8.
 *
 * Value(s) referenced: Linux 7.1 include/linux/soundwire/sdw.h
 * (SDW_MFG_ID_MASK, SDW_PART_ID_MASK).
 */
#define ACPI_PERIPHERAL_MFG_SHIFT 24U
#define ACPI_PERIPHERAL_PART_SHIFT 8U

/* The size of the buffer a property name is formatted into. */
#define ACPI_NAME_MAX 48U

/*
 * The devices a namespace walk collected, as paths.
 *
 * The walk only records where candidates are; nothing is evaluated until it
 * has ended.  A name restricts the candidates to devices of that name, and
 * direct restricts them to the children of the walked scope.
 */
struct acpi_candidates {
	char path[ACPI_CANDIDATES_CAPACITY][ACPI_PATH_MAX];
	unsigned count;
	unsigned dropped;
	unsigned limit;
	const char *name;
	unsigned direct;
};

/*
 * A peripheral the walk of the manager's children found: its address and its
 * place in the list of candidates, from which its node is looked up again.
 */
struct acpi_peripheral_ref {
	uint64_t adr;
	unsigned candidate;
};

/*
 * An evaluated property package with its parsed tables.
 *
 * The tables borrow the object, so the two are released together and the
 * instance lives only inside the function that loaded it.
 */
struct acpi_package {
	struct drv_acpi_object *object;
	struct ace_dsd dsd;
};

/*
 * One 16-bit property of a link and where its value is kept.
 *
 * The properties are all read the same way: an optional integer that sets a
 * present bit and a field.
 */
struct acpi_link_property {
	const char *name;
	unsigned bit;
	size_t offset;
};

/*
 * The active-management properties of a link, each a small unsigned value
 * the firmware may leave out.
 *
 * Value(s) referenced: Linux 7.1 drivers/soundwire/intel_auxdevice.c
 * (sdw_master_read_intel_prop).
 */
static const struct acpi_link_property acpi_link_properties[] = {
	{ "intel-sdw-clde", ACE_ACPI_LINK_HAS_CLDE, offsetof(struct ace_acpi_link, clde) },
	{ "intel-sdw-doaise2", ACE_ACPI_LINK_HAS_DOAISE2, offsetof(struct ace_acpi_link, doaise2) },
	{ "intel-sdw-dodse2", ACE_ACPI_LINK_HAS_DODSE2, offsetof(struct ace_acpi_link, dodse2) },
	{ "intel-sdw-clds", ACE_ACPI_LINK_HAS_CLDS, offsetof(struct ace_acpi_link, clds) },
	{ "intel-sdw-clss", ACE_ACPI_LINK_HAS_CLSS, offsetof(struct ace_acpi_link, clss) },
	{ "intel-sdw-doaise", ACE_ACPI_LINK_HAS_DOAISE, offsetof(struct ace_acpi_link, doaise) },
	{ "intel-sdw-doais", ACE_ACPI_LINK_HAS_DOAIS, offsetof(struct ace_acpi_link, doais) },
	{ "intel-sdw-dodse", ACE_ACPI_LINK_HAS_DODSE, offsetof(struct ace_acpi_link, dodse) },
	{ "intel-sdw-dods", ACE_ACPI_LINK_HAS_DODS, offsetof(struct ace_acpi_link, dods) }
};

static int acpi_candidates_visitor(struct drv_acpi_node *node, unsigned depth, void *argument);
static void acpi_candidates_collect(struct drv_acpi_node *scope, const char *name, unsigned direct, unsigned limit, struct acpi_candidates *candidates);
static int acpi_package_load(struct drv_acpi_node *node, const char *name, struct acpi_package *package);
static void acpi_package_release(struct acpi_package *package);
static int acpi_optional_integer(const struct ace_dsd *dsd, const char *name, uint64_t maximum, uint64_t *value, unsigned *found);
static unsigned acpi_parent_matches(const char *path, uint32_t pci_adr, unsigned *vanished);
static int acpi_manager_find(uint32_t pci_adr, struct drv_acpi_node **manager, unsigned *vanished);
static int acpi_manager_read(struct drv_acpi_node *manager, struct acpi_package *package, struct ace_acpi_config *config);
static int acpi_link_read(struct drv_acpi_node *manager, const struct ace_dsd *manager_dsd, unsigned number, struct ace_acpi_link *link);
static int acpi_link_clocks_read(const struct ace_dsd *dsd, unsigned number, struct ace_acpi_link *link);
static int acpi_peripherals_read(struct drv_acpi_node *manager, struct ace_acpi_config *config);
static int acpi_peripheral_properties_read(struct drv_acpi_node *node, unsigned link, struct ace_acpi_peripheral *peripheral, unsigned primary);
static int acpi_functions_read(struct drv_acpi_node *node, unsigned link, struct ace_acpi_peripheral *peripheral, struct ace_acpi_config *config, unsigned primary);
static int acpi_sidecar_function_read(struct drv_acpi_node *function, struct ace_acpi_config *config);
static int acpi_sidecar_values_read(const struct ace_dsd *dsd, struct ace_acpi_config *config);
static int acpi_manager_locate(uint32_t pci_adr, struct drv_acpi_node **manager);
static int acpi_bag_function_read(struct drv_acpi_node *function, unsigned link, uint64_t peripheral_adr, uint64_t function_adr, struct ace_acpi_link_info *info);
static int acpi_bag_expansion_load(struct drv_acpi_node *function, struct acpi_package *extension);
static void acpi_bag_collect(const struct ace_dsd *dsd, uint64_t function_adr, struct ace_acpi_link_info *info);

/*
 * Reads the SoundWire manager, its links, their peripherals and the vendor
 * properties of the peripherals' functions.
 *
 * The namespace is walked for the manager device first, which only records
 * paths; the candidates are then looked up again and evaluated.  A candidate
 * that vanished between the two steps makes the whole search start again
 * once.
 *
 * Procedure referenced: Linux 7.1 sound/hda/core/intel-sdw-acpi.c
 * (sdw_intel_acpi_cb, sdw_intel_scan_controller).
 */
int
ace_acpi_read(
	uint32_t pci_adr,
	struct ace_acpi_config *config)
{
	struct drv_acpi_node *manager;
	struct acpi_package package;
	unsigned dropped;
	unsigned link;
	int error;

	/* Refuses a missing destination. */
	if (config == NULL)
		return EINVAL;

	/* Starts from an empty configuration, so that every absent property reads as zero. */
	kern_memset(config, 0, sizeof(*config));

	/* Finds the manager; a namespace that changed under the walk is walked once more. */
	error = acpi_manager_locate(pci_adr, &manager);
	if (error != 0)
		return error;

	/* Reads the manager's own properties and those of its links. */
	error = acpi_manager_read(manager, &package, config);
	if (error != 0)
		return error;

	/* Reads the peripherals of the links, their properties and their functions' vendor properties. */
	error = acpi_peripherals_read(manager, config);
	if (error != 0)
		return error;

	/* Reports once that vendor properties were left out. */
	dropped = 0;
	for (link = 0;
	     link < ACE_ACPI_LINKS_MAX;
	     link++)
		dropped += config->links[link].prop_dropped;
	if (dropped != 0U)
		kern_logf("ace: ACPI vendor properties overflow, %u dropped\n", dropped);

	/* Succeeded: config holds every property the firmware gave. */
	return 0;
}

/*
 * Records a device the walk passes, if it is a candidate.
 *
 * Nothing is evaluated here: the walk holds the namespace, and evaluating a
 * method can change it.  Only the type and the name of the node are read.
 */
static int
acpi_candidates_visitor(
	struct drv_acpi_node *node,
	unsigned depth,
	void *argument)
{
	struct acpi_candidates *candidates;
	char path[ACPI_PATH_MAX];
	size_t length;
	enum drv_acpi_type type;
	int error;
	int different;

	candidates = (struct acpi_candidates *)argument;

	/* A search of the children only does not go below them. */
	if (candidates->direct != 0 && depth != 0)
		return 1;

	/* Only devices are candidates; a search of the children skips what lies below another kind. */
	type = drv_acpi_node_type(node);
	if (type != DRV_ACPI_TYPE_DEVICE) {
		if (candidates->direct != 0)
			return 1;
		return 0;
	}

	/* Writes the node's path; one that does not fit cannot be a candidate. */
	error = drv_acpi_node_path(node, path, sizeof(path));
	if (error != 0)
		return 0;

	/* A search by name keeps only the devices whose last segment is the name. */
	if (candidates->name != NULL) {
		length = kern_strlen(path);
		if (length < 4U)
			return 0;
		different = kern_strncmp(path + length - 4U, candidates->name, 4U);
		if (different != 0)
			return 0;
	}

	/* Keeps the path while there is room; a device that does not fit is counted. */
	if (candidates->count < candidates->limit) {
		kern_memcpy(candidates->path[candidates->count], path, kern_strlen(path) + 1U);
		candidates->count++;
	} else {
		candidates->dropped++;
	}

	/* A candidate's own children are not candidates. */
	return 1;
}

/*
 * Walks the namespace below a scope and collects the candidate devices.
 */
static void
acpi_candidates_collect(
	struct drv_acpi_node *scope,
	const char *name,
	unsigned direct,
	unsigned limit,
	struct acpi_candidates *candidates)
{
	int error;

	/* Starts a new collection. */
	kern_memset(candidates, 0, sizeof(*candidates));
	candidates->name = name;
	candidates->direct = direct;
	candidates->limit = limit;

	/* Walks the scope; a walk that fails leaves what it had collected. */
	error = drv_acpi_walk(scope, acpi_candidates_visitor, candidates);
	if (error != 0)
		return;

	/* Reports the devices that did not fit, which a later change of the limit would show. */
	if (candidates->dropped != 0) {
		kern_logf("ace: acpi walk kept %u devices, %u more were ignored\n",
			  candidates->count, candidates->dropped);
	}
}

/*
 * Evaluates a named package under a node and parses it as a _DSD package.
 *
 * Returns ENOENT when the node has no such object.  The package is empty on
 * any failure.
 */
static int
acpi_package_load(
	struct drv_acpi_node *node,
	const char *name,
	struct acpi_package *package)
{
	int error;

	/* Starts with an empty package. */
	kern_memset(package, 0, sizeof(*package));

	/* Evaluates the object. */
	error = drv_acpi_evaluate(node, name, NULL, 0, &package->object);
	if (error == ENOENT)
		return ENOENT;
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return EINVAL;

	/* A method that returned nothing has no properties to read. */
	if (package->object == NULL)
		return EINVAL;

	/* Splits the package into its property tables. */
	error = ace_dsd_parse(package->object, &package->dsd);
	if (error != 0) {
		acpi_package_release(package);
		return EINVAL;
	}

	/* Succeeded: the tables borrow the object the package now owns. */
	return 0;
}

/*
 * Releases the object of a package and empties it.
 */
static void
acpi_package_release(
	struct acpi_package *package)
{
	/* Gives the interpreter's object back; the tables that borrowed it go with it. */
	drv_acpi_object_release(package->object);
	kern_memset(package, 0, sizeof(*package));
}

/*
 * Reads an optional integer property that must not exceed a limit.
 *
 * Sets found to whether the property exists; an absent property is no error.
 */
static int
acpi_optional_integer(
	const struct ace_dsd *dsd,
	const char *name,
	uint64_t maximum,
	uint64_t *value,
	unsigned *found)
{
	int error;

	/* Reads the property. */
	*found = 0;
	*value = 0;
	error = ace_dsd_integer(dsd, name, value);
	if (error == ENOENT) {
		*value = 0;
		return 0;
	}
	if (error != 0)
		return EINVAL;

	/* A value that does not fit the field it is for is not trusted. */
	if (*value > maximum) {
		*value = 0;
		return EINVAL;
	}

	/* Succeeded: the property exists and fits. */
	*found = 1;
	return 0;
}

/*
 * Tells whether the PCI function lies one or two levels above a path.
 *
 * Linux finds the manager as a child or a grandchild of the function's node,
 * and the answer is the same here: the parent or the grandparent of the
 * manager must have the function's address as its _ADR.  vanished is set
 * when a looked-up ancestor does not exist any more.
 */
static unsigned
acpi_parent_matches(
	const char *path,
	uint32_t pci_adr,
	unsigned *vanished)
{
	char ancestor[ACPI_PATH_MAX];
	struct drv_acpi_node *node;
	uint64_t adr;
	size_t length;
	unsigned level;
	int error;

	/* Works on a copy that is cut one segment shorter at a time. */
	length = kern_strlen(path);
	if (length >= sizeof(ancestor))
		return 0;
	kern_memcpy(ancestor, path, length + 1U);

	/* Looks at the parent and then the grandparent. */
	for (level = 0;
	     level < 2U;
	     level++) {
		/* Cuts the last segment off; a path with no segment left has no ancestor. */
		while (length > 0 && ancestor[length - 1U] != '.')
			length--;
		if (length <= 1U)
			return 0;
		length--;
		ancestor[length] = '\0';

		/* Looks the ancestor up again, as the walk only gave a path. */
		error = drv_acpi_lookup(NULL, ancestor, &node);
		if (error == ENOENT)
			*vanished = 1;
		if (error != 0)
			continue;

		/* An ancestor with the function's address is the function's node. */
		error = drv_acpi_evaluate_integer(node, "_ADR", &adr);
		if (error != 0)
			continue;
		if (adr == (uint64_t)pci_adr)
			return 1;
	}

	/* No ancestor has the function's address. */
	return 0;
}

/*
 * Finds the SoundWire manager device of the PCI function.
 *
 * Returns ENODEV when there is none and EAGAIN when a candidate vanished
 * between the walk and its lookup, so that the caller may search again.
 */
static int
acpi_manager_find(
	uint32_t pci_adr,
	struct drv_acpi_node **manager,
	unsigned *vanished)
{
	struct acpi_candidates candidates;
	struct drv_acpi_node *node;
	struct drv_acpi_node *found;
	uint64_t adr;
	unsigned index;
	unsigned matches;
	int error;

	/* Walks the namespace for the devices named like the manager. */
	acpi_candidates_collect(NULL, ACPI_MANAGER_NAME, 0, ACPI_CANDIDATES_MAX, &candidates);

	/* Looks each candidate up again and keeps the first one that is the manager of this function. */
	found = NULL;
	for (index = 0;
	     index < candidates.count;
	     index++) {
		/* A candidate the namespace no longer has was removed after the walk. */
		error = drv_acpi_lookup(NULL, candidates.path[index], &node);
		if (error == ENOENT)
			*vanished = 1;
		if (error != 0)
			continue;

		/* The manager has the fixed address of the SoundWire link type. */
		error = drv_acpi_evaluate_integer(node, "_ADR", &adr);
		if (error != 0)
			continue;
		if (adr != ACPI_MANAGER_ADR)
			continue;

		/* It must belong to this PCI function, not to another controller. */
		matches = acpi_parent_matches(candidates.path[index], pci_adr, vanished);
		if (matches == 0)
			continue;

		/* The first manager is used; a second one is only reported. */
		if (found == NULL) {
			found = node;
		} else {
			kern_logf("ace: more than one SoundWire manager under %#x, using the first\n",
				  (unsigned)pci_adr);
		}
	}

	/* No manager was found; a vanished candidate means the search may be repeated. */
	if (found == NULL) {
		if (*vanished != 0)
			return EAGAIN;
		return ENODEV;
	}

	/* Hands over the manager. */
	*manager = found;

	/* Succeeded: the manager device is known. */
	return 0;
}

/*
 * Reads the manager's own properties and the properties of its links.
 *
 * The manager's list of links is required; when the firmware gives only a
 * count, the links are the lowest ones.  Link 0's package is required; the
 * package of another listed link is read when it can be and left empty
 * otherwise.
 */
static int
acpi_manager_read(
	struct drv_acpi_node *manager,
	struct acpi_package *package,
	struct ace_acpi_config *config)
{
	struct ace_acpi_link_info *info;
	uint64_t list;
	uint64_t count;
	unsigned list_found;
	unsigned count_found;
	unsigned bit;
	unsigned number;
	int error;

	/* Loads the manager's _DSD; a manager without one lists no links. */
	error = acpi_package_load(manager, "_DSD", package);
	if (error == ENOENT)
		return EINVAL;
	if (error != 0)
		return error;

	/* Reads the list of links and the link count; either may be missing. */
	error = acpi_optional_integer(&package->dsd, "mipi-sdw-manager-list", 0xFFFFFFFFU, &list, &list_found);
	if (error != 0) {
		acpi_package_release(package);
		return error;
	}
	error = acpi_optional_integer(&package->dsd, "mipi-sdw-master-count", 0xFFFFFFFFU, &count, &count_found);
	if (error != 0) {
		acpi_package_release(package);
		return error;
	}

	/* Completes the pair from the one the firmware gave. */
	if (list_found != 0 && count_found == 0) {
		count = 0;
		for (bit = 0;
		     bit < 32U;
		     bit++) {
			if ((list & ((uint64_t)1U << bit)) != 0)
				count++;
		}
	} else if (list_found == 0 && count_found != 0) {
		if (count > ACE_ACPI_LINKS_MAX) {
			acpi_package_release(package);
			return EINVAL;
		}
		list = ((uint64_t)1U << count) - 1U;
	} else if (list_found == 0 && count_found == 0) {
		acpi_package_release(package);
		return EINVAL;
	}

	/* A manager of no links, or of more than the hardware has, is not believed. */
	if (count == 0 || count > ACE_ACPI_LINKS_MAX) {
		acpi_package_release(package);
		return EINVAL;
	}

	/* Stores the pair. */
	config->manager_list = (uint32_t)list;
	config->master_count = (unsigned)count;

	/* Link 0's properties come from the child package the manager names and are required. */
	config->links[0].listed = (unsigned)(list & 1U);
	error = acpi_link_read(manager, &package->dsd, 0, &config->links[0].props);
	if (error != 0) {
		acpi_package_release(package);
		return error;
	}

	/* The other listed links are read as far as they can be; a link whose package is bad is left empty. */
	for (number = 1;
	     number < ACE_ACPI_LINKS_MAX;
	     number++) {
		if ((list & ((uint64_t)1U << number)) == 0)
			continue;

		info = &config->links[number];
		info->listed = 1;
		error = acpi_link_read(manager, &package->dsd, number, &info->props);
		if (error == ENOMEM) {
			acpi_package_release(package);
			return ENOMEM;
		}
		if (error != 0)
			kern_memset(&info->props, 0, sizeof(info->props));
	}
	acpi_package_release(package);

	/* The fields the rest of the driver still reads repeat what the links hold. */
	config->link0 = config->links[0].props;
	for (number = 1;
	     number < ACE_ACPI_LINKS_MAX;
	     number++) {
		config->other_quirk[number - 1U] = ACE_ACPI_QUIRK_UNKNOWN;
		if ((config->links[number].props.present & ACE_ACPI_LINK_HAS_QUIRKS) != 0U)
			config->other_quirk[number - 1U] = config->links[number].props.quirk_mask;
	}

	/* Succeeded: the manager and its links are read. */
	return 0;
}

/*
 * Reads the properties of one link.
 *
 * The manager names the link's package in its own child table; a manager
 * without that name, or a name with no object behind it, is refused.
 */
static int
acpi_link_read(
	struct drv_acpi_node *manager,
	const struct ace_dsd *manager_dsd,
	unsigned number,
	struct ace_acpi_link *link)
{
	struct acpi_package package;
	char name[ACPI_NAME_MAX];
	const char *child;
	uint64_t value;
	unsigned found;
	unsigned index;
	uint32_t *destination;
	int error;

	/* Finds the name of the link's package. */
	kern_snprintf(name, sizeof(name), "mipi-sdw-link-%u-subproperties", number);
	error = ace_dsd_child_name(manager_dsd, name, &child);
	if (error == ENOENT)
		return EINVAL;
	if (error != 0)
		return EINVAL;

	/* Loads the link's package. */
	error = acpi_package_load(manager, child, &package);
	if (error == ENOENT)
		return EINVAL;
	if (error != 0)
		return error;

	/* Reads the IP clock the controller runs the link from. */
	error = acpi_optional_integer(&package.dsd, "intel-sdw-ip-clock", 0xFFFFFFFFU, &value, &found);
	if (error != 0)
		goto failed;
	if (found != 0) {
		link->ip_clock_hz = (uint32_t)value;
		link->present |= ACE_ACPI_LINK_HAS_IP_CLOCK;
	}

	/* Reads the vendor's quirk mask. */
	error = acpi_optional_integer(&package.dsd, "intel-quirk-mask", 0xFFFFFFFFU, &value, &found);
	if (error != 0)
		goto failed;
	if (found != 0) {
		link->quirk_mask = (uint32_t)value;
		link->present |= ACE_ACPI_LINK_HAS_QUIRKS;
	}

	/* Reads the clock frequencies the link supports. */
	error = acpi_link_clocks_read(&package.dsd, number, link);
	if (error != 0)
		goto failed;

	/* Reads the default frame rate. */
	error = acpi_optional_integer(&package.dsd, "mipi-sdw-default-frame-rate", 0xFFFFFFFFU, &value, &found);
	if (error != 0)
		goto failed;
	if (found != 0) {
		link->frame_rate = (uint32_t)value;
		link->present |= ACE_ACPI_LINK_HAS_FRAME_RATE;
	}

	/* Reads the default number of rows of a frame. */
	error = acpi_optional_integer(&package.dsd, "mipi-sdw-default-frame-row-size", 0xFFFFFFFFU, &value, &found);
	if (error != 0)
		goto failed;
	if (found != 0) {
		link->rows = (unsigned)value;
		link->present |= ACE_ACPI_LINK_HAS_ROWS;
	}

	/* Reads the active-management values, each of which is a 16-bit field of the register. */
	for (index = 0;
	     index < sizeof(acpi_link_properties) / sizeof(acpi_link_properties[0]);
	     index++) {
		error = acpi_optional_integer(&package.dsd, acpi_link_properties[index].name, 0xFFFFU, &value, &found);
		if (error != 0)
			goto failed;
		if (found == 0)
			continue;

		/* Stores the value in its field of the link and marks the field as given. */
		destination = (uint32_t *)((char *)link + acpi_link_properties[index].offset);
		*destination = (uint32_t)value;
		link->present |= acpi_link_properties[index].bit;
	}

	/* Gives the package back. */
	acpi_package_release(&package);

	/* Succeeded: the link's properties are stored. */
	return 0;

failed:
	/* Gives the package back and reports why the link could not be read. */
	acpi_package_release(&package);
	return error;
}

/*
 * Reads the list of clock frequencies of a link.
 *
 * A list longer than the link keeps is cut short and reported.
 */
static int
acpi_link_clocks_read(
	const struct ace_dsd *dsd,
	unsigned number,
	struct ace_acpi_link *link)
{
	uint64_t values[ACE_ACPI_CLOCKS_MAX];
	unsigned total;
	unsigned index;
	int error;

	/* Reads the array property. */
	total = 0;
	error = ace_dsd_integer_array(dsd, "mipi-sdw-clock-frequencies-supported", values, ACE_ACPI_CLOCKS_MAX, &total);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return EINVAL;

	/* An empty list is the same as no list. */
	if (total == 0)
		return 0;

	/* Keeps the frequencies that fit and reports the ones that do not. */
	if (total > ACE_ACPI_CLOCKS_MAX) {
		kern_logf("ace: link %u lists %u clock frequencies, %u are kept\n",
			  number, total, (unsigned)ACE_ACPI_CLOCKS_MAX);
		total = ACE_ACPI_CLOCKS_MAX;
	}
	for (index = 0;
	     index < total;
	     index++) {
		if (values[index] > 0xFFFFFFFFU)
			return EINVAL;
		link->clock_hz[index] = (uint32_t)values[index];
	}
	link->clock_count = total;
	link->present |= ACE_ACPI_LINK_HAS_CLOCKS;

	/* Succeeded: the clock list is stored. */
	return 0;
}

/*
 * Reads the peripherals of the manager's links.
 *
 * Every device child of the manager whose _ADR names a listed link is a
 * peripheral of that link.  They are kept in the order of their addresses, at
 * most the number a link keeps; what is beyond is counted and reported.  The
 * first peripheral of link 0 is also copied into the fields the rest of the
 * driver still reads.  A listed link that is not disabled and has no
 * peripheral is reported.
 */
static int
acpi_peripherals_read(
	struct drv_acpi_node *manager,
	struct ace_acpi_config *config)
{
	struct acpi_candidates candidates;
	struct acpi_peripheral_ref refs[ACPI_CANDIDATES_CAPACITY];
	struct ace_acpi_link_info *info;
	struct ace_acpi_peripheral *peripheral;
	struct drv_acpi_node *node;
	uint64_t adr;
	unsigned count;
	unsigned index;
	unsigned place;
	unsigned link;
	unsigned primary;
	unsigned dropped;
	int error;

	/* Walks the manager for its device children. */
	acpi_candidates_collect(manager, NULL, 1, ACPI_CANDIDATES_CAPACITY, &candidates);

	/* Looks each child up again and keeps those of a listed link, in the order of their addresses. */
	count = 0;
	for (index = 0;
	     index < candidates.count;
	     index++) {
		error = drv_acpi_lookup(NULL, candidates.path[index], &node);
		if (error != 0)
			continue;
		error = drv_acpi_evaluate_integer(node, "_ADR", &adr);
		if (error != 0)
			continue;

		link = (unsigned)((adr >> ACPI_PERIPHERAL_LINK_SHIFT) & ACPI_PERIPHERAL_LINK_MASK);
		if (link >= ACE_ACPI_LINKS_MAX || config->links[link].listed == 0U)
			continue;

		place = count;
		while (place > 0U && refs[place - 1U].adr > adr) {
			refs[place] = refs[place - 1U];
			place--;
		}
		refs[place].adr = adr;
		refs[place].candidate = index;
		count++;
	}

	/* Reads each peripheral's properties and its functions. */
	dropped = 0;
	for (index = 0;
	     index < count;
	     index++) {
		link = (unsigned)((refs[index].adr >> ACPI_PERIPHERAL_LINK_SHIFT) & ACPI_PERIPHERAL_LINK_MASK);
		info = &config->links[link];

		/* A link keeps a fixed number of peripherals. */
		if (info->peripheral_count >= ACE_ACPI_PERIPHERALS_MAX) {
			dropped++;
			continue;
		}

		peripheral = &info->peripheral[info->peripheral_count];
		info->peripheral_count++;
		peripheral->adr = refs[index].adr;
		primary = 0;
		if (link == 0U && info->peripheral_count == 1U) {
			primary = 1;
			config->peripheral_adr = peripheral->adr;
		}

		/* A peripheral that vanished after the walk keeps only its address. */
		error = drv_acpi_lookup(NULL, candidates.path[refs[index].candidate], &node);
		if (error != 0)
			continue;

		error = acpi_peripheral_properties_read(node, link, peripheral, primary);
		if (error != 0)
			return error;

		error = acpi_functions_read(node, link, peripheral, config, primary);
		if (error != 0)
			return error;

		if (primary != 0U) {
			config->paging_supported = peripheral->paging_supported;
			config->source_ports = peripheral->source_ports;
			config->sink_ports = peripheral->sink_ports;
		}
	}

	/* Reports the peripherals that did not fit. */
	if (dropped != 0U) {
		kern_logf("ace: %u SoundWire peripherals beyond %u per link were ignored\n",
			  dropped, (unsigned)ACE_ACPI_PERIPHERALS_MAX);
	}

	/* Reports a listed link that nothing was found on, unless the platform disables the link. */
	for (link = 0;
	     link < ACE_ACPI_LINKS_MAX;
	     link++) {
		info = &config->links[link];
		if (info->listed == 0U || info->peripheral_count != 0U)
			continue;
		if ((info->props.present & ACE_ACPI_LINK_HAS_QUIRKS) != 0U &&
		    (info->props.quirk_mask & ACE_ACPI_LINK_QUIRK_BUS_DISABLE) != 0U)
			continue;

		kern_logf("ace: no SoundWire peripheral listed for link %u\n", link);
	}

	/* Succeeded: the peripherals of the links are read. */
	return 0;
}

/*
 * Reads the device properties of a peripheral: whether it pages and which
 * data ports it drives and receives.
 *
 * A peripheral without a _DSD has no properties.  A malformed property of the
 * primary peripheral (the first on link 0) is an error; that of another
 * peripheral is logged and leaves its properties empty, because the driver
 * may not use the peripheral at all.
 */
static int
acpi_peripheral_properties_read(
	struct drv_acpi_node *node,
	unsigned link,
	struct ace_acpi_peripheral *peripheral,
	unsigned primary)
{
	struct acpi_package package;
	uint64_t value;
	unsigned found;
	int error;

	/* Loads the peripheral's _DSD; a peripheral without one has no properties. */
	error = acpi_package_load(node, "_DSD", &package);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		goto failed;

	/* Reads whether the peripheral supports paging. */
	error = acpi_optional_integer(&package.dsd, "mipi-sdw-paging-supported", UINT64_MAX, &value, &found);
	if (error != 0) {
		acpi_package_release(&package);
		goto failed;
	}
	peripheral->paging_supported = 0;
	if (value != 0)
		peripheral->paging_supported = 1;

	/* Reads the masks of the data ports the peripheral drives and receives. */
	error = acpi_optional_integer(&package.dsd, "mipi-sdw-source-port-list", 0xFFFFFFFFU, &value, &found);
	if (error != 0) {
		acpi_package_release(&package);
		goto failed;
	}
	peripheral->source_ports = (uint32_t)value;
	error = acpi_optional_integer(&package.dsd, "mipi-sdw-sink-port-list", 0xFFFFFFFFU, &value, &found);
	if (error != 0) {
		acpi_package_release(&package);
		goto failed;
	}
	peripheral->sink_ports = (uint32_t)value;

	/* Gives the package back. */
	acpi_package_release(&package);

	/* Succeeded: the peripheral's properties are stored. */
	return 0;

failed:
	/* An allocation failure and a malformed primary peripheral are errors. */
	if (error == ENOMEM || primary != 0U)
		return error;

	/* Another peripheral is left without properties. */
	kern_logf("ace: link %u peripheral %04x:%04x properties unreadable: %d\n",
		  link,
		  (unsigned)((peripheral->adr >> ACPI_PERIPHERAL_MFG_SHIFT) & 0xFFFFU),
		  (unsigned)((peripheral->adr >> ACPI_PERIPHERAL_PART_SHIFT) & 0xFFFFU),
		  error);
	peripheral->paging_supported = 0;
	peripheral->source_ports = 0;
	peripheral->sink_ports = 0;

	return 0;
}

/*
 * Reads the functions of a peripheral.
 *
 * The functions are the peripheral's device children.  Each one's vendor
 * properties go into the pool of the link, and the records of the peripheral
 * are named by the first and the count.  For the primary peripheral the
 * smart-amplifier function's sidecars are read as well; a second function
 * with that address is only reported.
 *
 * Procedure referenced: Linux 7.1 drivers/spi/spi-cs42l43.c
 * (cs42l43_find_xu_node).
 */
static int
acpi_functions_read(
	struct drv_acpi_node *node,
	unsigned link,
	struct ace_acpi_peripheral *peripheral,
	struct ace_acpi_config *config,
	unsigned primary)
{
	struct acpi_candidates candidates;
	struct ace_acpi_link_info *info;
	struct drv_acpi_node *function;
	uint64_t function_adr;
	unsigned matched;
	unsigned index;
	int error;

	/* The records of this peripheral follow those of the peripherals before it. */
	info = &config->links[link];
	peripheral->prop_first = info->prop_count;

	/* Walks the peripheral for its functions. */
	acpi_candidates_collect(node, NULL, 1, ACPI_CANDIDATES_MAX, &candidates);

	/* Reads each function. */
	matched = 0;
	for (index = 0;
	     index < candidates.count;
	     index++) {
		error = drv_acpi_lookup(NULL, candidates.path[index], &function);
		if (error != 0)
			continue;

		/* A function with no address cannot be told from the others. */
		error = drv_acpi_evaluate_integer(function, "_ADR", &function_adr);
		if (error != 0)
			continue;

		error = acpi_bag_function_read(function, link, peripheral->adr, function_adr, info);
		if (error == ENOMEM)
			return ENOMEM;

		/* The smart-amplifier function of the primary peripheral lists the sidecars. */
		if (primary == 0U || function_adr != ACPI_SMART_AMP_FUNCTION)
			continue;

		/* The first such function is used; a second one is only reported. */
		if (matched == 0U) {
			error = acpi_sidecar_function_read(function, config);
			if (error != 0)
				return error;
		} else {
			kern_logf("ace: more than one device matches, using the first\n");
		}
		matched++;
	}

	peripheral->prop_count = info->prop_count - peripheral->prop_first;

	/* Succeeded: the functions are read. */
	return 0;
}

/*
 * Reads the sidecar amplifiers of the smart-amplifier function.
 *
 * The function names an extension package in its child table; a function
 * with no _DSD, or one with no extension, has no sidecars, which is not an
 * error.
 *
 * Procedure referenced: Linux 7.1 drivers/spi/spi-cs42l43.c
 * (cs42l43_find_xu_node).
 */
static int
acpi_sidecar_function_read(
	struct drv_acpi_node *function_node,
	struct ace_acpi_config *config)
{
	struct acpi_package function;
	struct acpi_package extension;
	const char *child;
	int error;

	/* Loads the function's _DSD to learn where its extension is. */
	error = acpi_package_load(function_node, "_DSD", &function);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* Finds the extension package's name. */
	error = ace_dsd_child_name(&function.dsd, "mipi-sdca-function-expansion-subproperties", &child);
	if (error == ENOENT) {
		acpi_package_release(&function);
		return 0;
	}
	if (error != 0) {
		acpi_package_release(&function);
		return EINVAL;
	}

	/* Loads the extension package. */
	error = acpi_package_load(function_node, child, &extension);
	acpi_package_release(&function);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* Reads the sidecars from the extension. */
	error = acpi_sidecar_values_read(&extension.dsd, config);
	acpi_package_release(&extension);
	if (error != 0)
		return error;

	/* Succeeded: the sidecars are stored. */
	return 0;
}

/*
 * Reads the speaker identifier and the sidecars from an extension package.
 *
 * Value(s) referenced: Linux 7.1 drivers/spi/spi-cs42l43.c
 * (cs42l43_spi_probe: 01fa-sidecar-instances, 01fa-spk-id-val); the
 * per-sidecar names are the ones the platform firmware itself carries.
 */
static int
acpi_sidecar_values_read(
	const struct ace_dsd *dsd,
	struct ace_acpi_config *config)
{
	char name[ACPI_NAME_MAX];
	uint64_t value;
	unsigned found;
	unsigned count;
	unsigned index;
	int error;

	/* Reads the speaker identifier the firmware gives, if any. */
	error = acpi_optional_integer(dsd, "01fa-spk-id-val", 0xFFFFFFFFU, &value, &found);
	if (error != 0)
		return error;
	if (found != 0) {
		config->spk_id_valid = 1;
		config->spk_id = (unsigned)value;
	}

	/* Reads how many sidecars there are; more than the configuration holds is not believed. */
	error = acpi_optional_integer(dsd, "01fa-sidecar-instances", ACPI_SIDECARS_MAX, &value, &found);
	if (error != 0)
		return error;
	count = (unsigned)value;

	/* Reads each sidecar's type, chip select and calibration index. */
	for (index = 0;
	     index < count;
	     index++) {
		kern_snprintf(name, sizeof(name), "01fa-sidecar-%u-sidecar-type", index);
		error = acpi_optional_integer(dsd, name, 0xFFFFFFFFU, &value, &found);
		if (error != 0)
			return error;
		config->sidecar_type[index] = (uint32_t)value;

		kern_snprintf(name, sizeof(name), "01fa-sidecar-%u-spi-ss-gpio-mask", index);
		error = acpi_optional_integer(dsd, name, 0xFFFFFFFFU, &value, &found);
		if (error != 0)
			return error;
		config->sidecar_spi_mask[index] = (uint32_t)value;

		kern_snprintf(name, sizeof(name), "01fa-sidecar-%u-cal-data-index", index);
		error = acpi_optional_integer(dsd, name, 0xFFFFFFFFU, &value, &found);
		if (error != 0)
			return error;
		config->sidecar_cal_valid[index] = found;
		config->sidecar_cal_index[index] = (unsigned)value;
	}

	/* The sidecars are stored last, so that a failure above reports none. */
	config->sidecar_count = count;

	/* Succeeded: the extension's values are stored. */
	return 0;
}

/*
 * Finds the manager of the PCI function, searching once more when the
 * namespace changed under the first search.
 *
 * Returns ENODEV when there is no manager, also when one kept vanishing.
 */
static int
acpi_manager_locate(
	uint32_t pci_adr,
	struct drv_acpi_node **manager)
{
	unsigned vanished;
	unsigned attempt;
	int error;

	/* Finds the manager; a namespace that changed under the walk is walked once more. */
	*manager = NULL;
	error = ENODEV;
	for (attempt = 0;
	     attempt < 2U;
	     attempt++) {
		vanished = 0;
		error = acpi_manager_find(pci_adr, manager, &vanished);
		if (error != EAGAIN)
			break;
	}

	/* A manager that kept vanishing is no manager. */
	if (error == EAGAIN)
		return ENODEV;
	if (error != 0)
		return error;

	/* Succeeded: manager is the node of the controller's manager. */
	return 0;
}

/*
 * Copies the vendor properties of one function into the pool of its link.
 *
 * A function whose expansion package cannot be read is logged and skipped,
 * not an error; only an allocation failure is passed on.
 */
static int
acpi_bag_function_read(
	struct drv_acpi_node *function,
	unsigned link,
	uint64_t peripheral_adr,
	uint64_t function_adr,
	struct ace_acpi_link_info *info)
{
	struct acpi_package extension;
	unsigned manufacturer;
	unsigned part;
	int error;

	/* Finds and loads the function's expansion package. */
	error = acpi_bag_expansion_load(function, &extension);
	if (error == ENOENT)
		return 0;
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0) {
		manufacturer = (unsigned)((peripheral_adr >> ACPI_PERIPHERAL_MFG_SHIFT) & 0xFFFFU);
		part = (unsigned)((peripheral_adr >> ACPI_PERIPHERAL_PART_SHIFT) & 0xFFFFU);
		kern_logf("ace: link %u peripheral %04x:%04x function %u properties unreadable: %d\n",
			  link, manufacturer, part, (unsigned)function_adr, error);

		return 0;
	}

	/* Copies the package's integer properties into the pool. */
	acpi_bag_collect(&extension.dsd, function_adr, info);
	acpi_package_release(&extension);

	/* Succeeded: the function's properties are in the pool. */
	return 0;
}

/*
 * Loads the expansion package of a function.
 *
 * The function's _DSD names it.  A function without a _DSD, or whose _DSD
 * names none, is tried under the conventional name, because some platform
 * firmware leaves the pointer out and keeps the package beside the function.
 * Returns ENOENT when the function has no expansion package.
 */
static int
acpi_bag_expansion_load(
	struct drv_acpi_node *function,
	struct acpi_package *extension)
{
	struct acpi_package own;
	const char *child;
	int error;

	/* Loads the function's own properties to learn where its expansion is. */
	child = ACPI_EXPANSION_NAME;
	error = acpi_package_load(function, "_DSD", &own);
	if (error != 0 && error != ENOENT)
		return error;
	if (error == 0) {
		/* The package's own name is used when it gives one; the object holds the name until it is released. */
		error = ace_dsd_child_name(&own.dsd, "mipi-sdca-function-expansion-subproperties", &child);
		if (error == ENOENT) {
			child = ACPI_EXPANSION_NAME;
		} else if (error != 0) {
			acpi_package_release(&own);

			return EINVAL;
		}

		error = acpi_package_load(function, child, extension);
		acpi_package_release(&own);
	} else {
		/* No _DSD of its own: the conventional name is tried. */
		error = acpi_package_load(function, child, extension);
	}

	/* Reports a package that is absent or unreadable. */
	if (error != 0)
		return error;

	/* Succeeded: extension holds the expansion package. */
	return 0;
}

/*
 * Appends the integer properties of a package to the pool of a link.
 *
 * A property that is not an integer is not a vendor value and is skipped.  A
 * name that does not fit the record, or a pool that is full, counts the
 * property as dropped.
 */
static void
acpi_bag_collect(
	const struct ace_dsd *dsd,
	uint64_t function_adr,
	struct ace_acpi_link_info *info)
{
	const struct drv_acpi_object *entry;
	const struct drv_acpi_object *key;
	const struct drv_acpi_object *value;
	const char *text;
	size_t length;
	unsigned count;
	unsigned index;
	struct ace_fn_prop *record;

	/* A package without a property table has nothing to copy. */
	if (dsd->properties == NULL)
		return;

	/* Walks the entries, which the parse checked to be a name and a value each. */
	count = drv_acpi_object_package_count(dsd->properties);
	for (index = 0;
	     index < count;
	     index++) {
		entry = drv_acpi_object_package_element(dsd->properties, index);
		if (entry == NULL)
			continue;
		key = drv_acpi_object_package_element(entry, 0);
		value = drv_acpi_object_package_element(entry, 1);
		if (key == NULL || value == NULL)
			continue;

		/* Only integers are kept. */
		if (drv_acpi_object_type(value) != DRV_ACPI_TYPE_INTEGER)
			continue;

		/* A name that leaves no room for the terminator does not fit. */
		length = 0;
		text = drv_acpi_object_string(key, &length);
		if (text == NULL)
			continue;
		if (length >= ACE_FN_PROP_KEY_MAX) {
			info->prop_dropped++;

			continue;
		}

		/* A full pool drops what comes after. */
		if (info->prop_count >= ACE_ACPI_PROPS_MAX) {
			info->prop_dropped++;

			continue;
		}

		/* Stores the record. */
		record = &info->prop[info->prop_count];
		kern_memset(record, 0, sizeof(*record));
		record->function_adr = (unsigned)function_adr;
		kern_memcpy(record->key, text, length);
		record->key[length] = '\0';
		record->value = drv_acpi_object_integer(value);
		info->prop_count++;
	}
}
