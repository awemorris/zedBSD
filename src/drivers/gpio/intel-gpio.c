/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pads of the Intel PCH's GPIO controller that ACPI GpioInt resources
 * name.
 *
 * A GpioInt resource names its controller (\_SB.GPI0) and a pin in the
 * controller's GPIO numbering, where each pad group starts at a multiple of
 * 32.  Which group a pin is in, and where the group's pads are, is
 * platform data.  For the Tiger Lake LP family (and Alder Lake, which has
 * the same registers) Intel's reference ACPI code puts it in the firmware's
 * own tables: \_SB.GPCL holds one package per group (its community's offset
 * in the sideband space, its pad count, the offset of its first pad's
 * configuration, and, last on Alder Lake, its first GPIO number; Tiger
 * Lake's has none, its groups numbered by their place), and \SBRG is the
 * sideband space's base.  A group's community is then at SBRG + its offset.
 * The Meteor Lake-P firmware does not give that table, so the driver has one
 * of its own for that family: each group's community is one of the
 * controller's _CRS memory ranges, the community's register at 0x00c says
 * where its pads' configuration starts, and the group's place in the
 * community comes from the table.  Either way a pad's configuration (DW0) is
 * 16 bytes a pad from its group's first, and the address is checked against
 * the controller's own _CRS memory ranges before it is mapped.
 *
 * DW0's bit 1 is the pad's input as it is on the wire, before the pad's
 * input inversion.
 *
 * A pad's interrupt (the GPI interrupt of a pad the OS owns): the pad sets
 * its bit in its group's GPI_IS register as its RX event configuration
 * says (the 5330's touchpad pad: level, inverted, so while the line is
 * low), and while a bit is set in both GPI_IS and GPI_IE the controller
 * asserts its own interrupt line, the Interrupt of its _CRS (the 5330's
 * \_SB.GPI0: IRQ 14, level, active low; its MADT has no override for 14,
 * so the line is configured with kern_irq_set_mode).  A community holds
 * HOSTSW_OWN, GPI_IS and GPI_IE, one 32-bit register a group, at offsets
 * that depend on the controller's family: 0xb0, 0x100 and 0x120 for the
 * Tiger Lake LP family (INTC1055, INT34C5), 0x140, 0x200 and 0x210 for
 * Meteor Lake-P (INTC105E, INTC1083).  A group's index is where its
 * HOSTSW_OWN register is, 4 bytes a group from the family's first.  Another
 * family is refused, and the user watches the level instead.
 *
 * The handler of the controller's line looks at each pad that asked: one
 * whose bit is set in GPI_IS and GPI_IE has its GPI_IE bit cleared and its
 * GPI_IS bit cleared (written as a one), read back so the controller's
 * line has fallen before the EOI, and its user's handler called; the user
 * turns the interrupt on again when it has read the device
 * (drv_intel_gpio_pad_irq_arm), so a level that stays asserted meanwhile
 * does not fire again and again.
 *
 * When the line is taken, the GPI interrupts of every group of the
 * controller (the groups whose registers lie in the
 * controller's memory) are turned off and their status cleared: a pad the
 * firmware left enabled would otherwise assert the line with no pad of the
 * driver's to explain it.  A firing no pad of the driver's explains is looked into: a
 * pad of another group, or another pad of a pad's group, whose bit is set
 * in GPI_IS and GPI_IE has its interrupt turned off and is logged.  A
 * firing nothing explains is counted; only IRQ_UNEXPLAINED_MAX of them in
 * a row mask the controller's line for good, and the users go back to
 * watching their pads (drv_intel_gpio_pad_irq_alive).
 */

#include <drivers/acpi/acpi.h>
#include <drivers/gpio/intel-gpio.h>
#include <drivers/kapi/atomic.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/irq.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/thread.h>
#include <uapi/errno.h>

#include <stdbool.h>

/* The ACPI names of the pad groups' table and of the sideband space's base. */
#define GPIO_GROUP_TABLE	"\\_SB.GPCL"
#define GPIO_SIDEBAND_BASE	"\\SBRG"

/*
 * The fields of one group's package: the community's offset, the pad
 * count, the first pad's offset, HOSTSW_OWN's offset, and on Alder Lake
 * (nine fields) the first GPIO number.  Tiger Lake's package has seven
 * fields and no first number (the Latitude 5320): its groups
 * are numbered GROUP_NUMBER_STEP apart in the table's order (Linux's
 * pinctrl-tigerlake gives TGL-LP's groups the bases 0, 32, 64, ... in the
 * communities' order; Alder Lake's numbers have gaps, hence its field).
 */
#define GROUP_COMMUNITY		0U
#define GROUP_PADS		1U
#define GROUP_PAD_OFFSET	2U
#define GROUP_HOSTSW_OWN	3U
#define GROUP_FIRST_NUMBER	8U
#define GROUP_FIELDS		9U
#define GROUP_FIELDS_TGL	7U
#define GROUP_NUMBER_STEP	32U

/* The size of one pad's configuration, and the bit of DW0 that is the pad's input. */
#define PAD_CONFIG_SIZE		16U
#define PAD_RX_STATE		0x02U

/* The page the driver maps around a pad's DW0, and around its community's interrupt registers. */
#define PAD_PAGE_SIZE		4096U

/*
 * The registers every community has: its revision (all ones when there is
 * no community there) and the offset of its pads' configuration in it.
 *
 * Values referenced: Linux v7.2 drivers/pinctrl/intel/pinctrl-intel.c (the
 * revision and pad base registers of a community).
 */
#define COMMUNITY_REVISION	0x000U
#define COMMUNITY_PAD_BASE	0x00cU
#define COMMUNITY_ABSENT	0xffffffffU

/* How long a thread that finds the driver's lock taken sleeps before it tries again (milliseconds). */
#define LOCK_RETRY_MS		1U

/* The most pads that interrupt, and a group's most pads. */
#define IRQ_PADS_MAX		4U
#define GROUP_PADS_MAX		32U

/* The most groups of the controller whose interrupts the driver turns off and looks into, and the most community pages it maps for them. */
#define IRQ_GROUPS_MAX		32U
#define IRQ_PAGES_MAX		8U

/*
 * How many firings in a row that nothing explains give the controller's
 * line up.  A level line can fire once more right after a pad
 * was turned off, before the controller lowered it; a line that keeps
 * firing with no pad asking is another matter, and is given up, as the
 * I2C-HID's own Interrupt line is after 200.
 */
#define IRQ_UNEXPLAINED_MAX	200U

/*
 * One group in a family's own table: which memory range of the controller's
 * _CRS its community is, its register's place among the community's, the
 * place of its first pad in the community, its pad count and its first GPIO
 * number.
 */
struct table_group {
	uint8_t range;
	uint8_t index;
	uint8_t first_pad;
	uint8_t pads;
	uint16_t first_number;
};

/*
 * One family of controllers: its _HID, the offsets of HOSTSW_OWN, GPI_IS and
 * GPI_IE in its communities, how many groups those registers have room for,
 * and its own table of groups (NULL: the firmware's \_SB.GPCL).
 */
struct gpio_family {
	const char *hid;
	uint32_t hostsw;
	uint32_t status;
	uint32_t enable;
	uint32_t groups_max;
	const struct table_group *table;
	unsigned table_count;
};

/*
 * One group of a controller, wherever it was read from: the physical
 * addresses of its community and of its first pad's DW0, its pad count,
 * HOSTSW_OWN's offset in the community and its first GPIO number.  It lives
 * while the groups are read and looked through.
 */
struct gpio_group {
	uint64_t community;
	uint64_t first_dw0;
	uint64_t pads;
	uint64_t hostsw_offset;
	uint64_t first_number;
};

/*
 * One pad: its controller's path and pin, the physical address of its DW0,
 * and the mapped page that holds it.  It is allocated by
 * drv_intel_gpio_pad_find() and lives as long as its user keeps it (the
 * I2C-HID device, for the kernel's life).
 */
struct drv_intel_gpio_pad {
	uint32_t pin;
	uint64_t dw0;
	void *page;
	const volatile uint32_t *dw0_mapped;
	/* What its interrupt needs: its controller and family, its community, its group's HOSTSW_OWN offset, its bit in the group. */
	struct drv_acpi_node *controller;
	const struct gpio_family *family;
	uint64_t community;
	uint32_t hostsw_offset;
	uint32_t bit;
	/* Its interrupt, once enabled: the community's mapped page, the group's registers in it, the handler and its argument. */
	void *community_page;
	volatile uint32_t *hostsw;
	volatile uint32_t *status;
	volatile uint32_t *enable;
	drv_intel_gpio_handler_t handler;
	void *argument;
	/* The physical address of its group's GPI_IS, by which the controller's groups tell the pad's bit as the driver's. */
	uint64_t status_address;
};

/*
 * One group of the controller whose GPI interrupts the driver turns off
 * when it takes the line and looks into when the line fires for no pad of
 * its own: its GPIO numbers, for the log, and its registers in
 * the community's mapped page.  Filled when the line is taken; it lives
 * for the kernel's life.
 */
struct irq_group {
	/* Its first GPIO number and its pad count. */
	uint32_t first;
	uint32_t pads;

	/* The physical address of its GPI_IS, compared with a pad's. */
	uint64_t status_address;

	/* HOSTSW_OWN, GPI_IS and GPI_IE of the group, mapped. */
	volatile uint32_t *hostsw;
	volatile uint32_t *status;
	volatile uint32_t *enable;
};

/*
 * The controller whose line the driver took (one controller, the first a
 * pad asked for): its node, its interrupt, whether the line was given up,
 * the pads that interrupt through it, and the lock (taken with interrupts
 * off) over the pads' GPI_IE registers and the list.  Zero until the first
 * pad's interrupt is enabled; it lives for the kernel's life.
 */
struct irq_controller {
	struct drv_acpi_node *node;
	int irq;
	bool taken;
	bool dead;
	struct drv_intel_gpio_pad *pads[IRQ_PADS_MAX];
	unsigned pad_count;
	struct spinlock lock;

	/* The controller's groups, and the community pages mapped for them. */
	struct irq_group groups[IRQ_GROUPS_MAX];
	unsigned group_count;
	uint64_t page_addresses[IRQ_PAGES_MAX];
	void *page_mappings[IRQ_PAGES_MAX];
	unsigned page_count;

	/*
	 * How many firings in a row nothing explained (reset by any firing a
	 * pad explains), and how many pads not the driver's had their
	 * interrupt turned off; both are changed by the handler under the lock.
	 */
	unsigned unexplained;
	unsigned strays;
};

/* What the walk of the controller's _CRS found of its interrupt: its number, trigger mode and polarity. */
struct irq_search {
	bool found;
	int irq;
	bool level;
	bool active_low;
};

/*
 * What the walk of the controller's _CRS looks for: whether a memory range
 * holds the pad's DW0.  It lives on the stack of the search.
 */
struct range_search {
	uint64_t address;
	bool inside;
};

/*
 * What the walk of the controller's _CRS looks for: the memory range of a
 * place among its ranges.  It lives on the stack of the search.
 */
struct memory_search {
	unsigned wanted;
	unsigned seen;
	bool found;
	uint64_t base;
	uint64_t length;
};

/*
 * The groups of Meteor Lake-P, whose firmware gives no table of them: the
 * community (the place of its memory range in the _CRS), the register, the
 * first pad in the community, the pad count and the first GPIO number.
 *
 * Values referenced: Linux v7.2 drivers/pinctrl/intel/pinctrl-meteorlake.c
 * (the Meteor Lake-P community register offsets, groups and ACPI
 * identifiers).
 */
static const struct table_group meteorlake_groups[] = {
	{ 0U, 0U, 0U, 5U, 0U },
	{ 0U, 1U, 5U, 24U, 32U },
	{ 0U, 2U, 29U, 24U, 64U },
	{ 1U, 0U, 0U, 25U, 96U },
	{ 1U, 1U, 25U, 25U, 128U },
	{ 2U, 0U, 0U, 26U, 160U },
	{ 2U, 1U, 26U, 26U, 192U },
	{ 2U, 2U, 52U, 15U, 224U },
	{ 2U, 3U, 67U, 14U, 256U },
	{ 3U, 0U, 0U, 8U, 288U },
	{ 3U, 1U, 8U, 12U, 320U },
	{ 4U, 0U, 0U, 25U, 352U },
	{ 4U, 1U, 25U, 25U, 384U },
	{ 4U, 2U, 50U, 32U, 416U },
	{ 4U, 3U, 82U, 3U, 448U }
};

/*
 * The controllers whose registers the driver knows, by their _HID.
 *
 * Values referenced: Linux v7.2 drivers/pinctrl/intel/pinctrl-tigerlake.c
 * and pinctrl-meteorlake.c (the community register offsets and the ACPI
 * identifiers).
 */
static const struct gpio_family gpio_families[] = {
	{ "INTC1055", 0xb0U, 0x100U, 0x120U, 8U, NULL, 0U },
	{ "INT34C5", 0xb0U, 0x100U, 0x120U, 8U, NULL, 0U },
	{ "INTC105E", 0x140U, 0x200U, 0x210U, 4U, meteorlake_groups, sizeof(meteorlake_groups) / sizeof(meteorlake_groups[0]) },
	{ "INTC1083", 0x140U, 0x200U, 0x210U, 4U, meteorlake_groups, sizeof(meteorlake_groups) / sizeof(meteorlake_groups[0]) }
};

/*
 * Nonzero while a thread reads a controller's groups or takes its line: the
 * page table and the controller's state below are shared by the threads of
 * the pads.  The holder may sleep (ACPI, mapping), so it is no spinlock: a
 * thread that finds it set sleeps and tries again.  Zero when free, so it
 * needs no initialization.
 */
static atomic_uint_t gpio_busy;

/* The one controller whose line the driver took (see struct irq_controller). */
static struct irq_controller irq_controller;

static void gpio_lock(void);
static void gpio_unlock(void);
static const struct gpio_family *family_find(struct drv_acpi_node *node);
static int groups_read(struct drv_acpi_node *node, const struct gpio_family *family, struct gpio_group *groups, unsigned *count);
static int groups_read_firmware(struct gpio_group *groups, unsigned *count);
static int groups_read_table(struct drv_acpi_node *node, const struct gpio_family *family, struct gpio_group *groups, unsigned *count);
static int community_read(struct drv_acpi_node *node, unsigned range, uint64_t *community, uint64_t *length, uint32_t *pad_base);
static int memory_visitor(const struct drv_acpi_resource *resource, void *argument);
static int group_field(const struct drv_acpi_object *group, unsigned index, uint64_t *value);
static int group_first(const struct drv_acpi_object *group, unsigned index, uint64_t *first);
static void irq_groups_load(struct drv_acpi_node *node, const struct gpio_family *family);
static int irq_group_add(struct drv_acpi_node *node, const struct gpio_family *family, const struct gpio_group *group);
static int irq_page_map(uint64_t page, void **mapped);
static void irq_groups_quiet(void);
static bool irq_strays_off(struct irq_controller *controller, int irq);
static uint32_t irq_pads_mask(const struct irq_controller *controller, uint64_t status_address);
static int range_visitor(const struct drv_acpi_resource *resource, void *argument);
static int irq_visitor(const struct drv_acpi_resource *resource, void *argument);
static int irq_take(struct drv_acpi_node *node, const struct gpio_family *family);
static void irq_interrupt(int irq, kern_irq_ack_t acknowledge, void *argument);

/*
 * Finds the pad an ACPI GpioInt names (its controller's path and its pin)
 * and maps its configuration.
 */
int
drv_intel_gpio_pad_find(
	const char *controller,
	uint32_t pin,
	struct drv_intel_gpio_pad **result)
{
	const struct gpio_family *family;
	struct drv_acpi_node *node;
	struct drv_intel_gpio_pad *pad;
	struct gpio_group *groups;
	struct gpio_group group;
	struct range_search search;
	uint64_t page;
	unsigned count;
	unsigned index;
	bool found;
	int error;

	/* The controller's device. */
	error = drv_acpi_lookup(NULL, controller, &node);
	if (error != 0)
		return error;

	/* Its family, when its identifier is one the driver knows. */
	family = family_find(node);

	/* Room for the controller's groups. */
	groups = kern_calloc(IRQ_GROUPS_MAX, sizeof(*groups));
	if (groups == NULL)
		return ENOMEM;

	/* Reads them, from the family's table or the firmware's, one thread at a time. */
	gpio_lock();

	count = 0;
	error = groups_read(node, family, groups, &count);

	gpio_unlock();

	/* Without its groups no pin can be placed; says why. */
	if (error != 0) {
		kern_logf("intel-gpio: pin %u: no group table (%d)\n", pin, error);
		kern_free(groups);
		return error;
	}

	/* The group whose GPIO numbers hold the pin. */
	found = false;
	kern_memset(&group, 0, sizeof(group));
	for (index = 0; index < count; index++) {
		/* A group that starts past the pin or ends before it is passed over. */
		if (pin < groups[index].first_number || pin >= groups[index].first_number + groups[index].pads)
			continue;
		group = groups[index];
		found = true;
		break;
	}

	/* The groups are no longer needed. */
	kern_free(groups);
	if (!found) {
		kern_logf("intel-gpio: pin %u is in no group of %s\n", pin, controller);
		return ENOENT;
	}

	/* The pad's DW0 must lie in one of the controller's memory ranges. */
	search.address = group.first_dw0 + (uint64_t)(pin - group.first_number) * PAD_CONFIG_SIZE;
	search.inside = false;
	error = drv_acpi_resources_walk(node, NULL, range_visitor, &search);
	if (error != 0)
		return error;
	if (!search.inside) {
		kern_logf("intel-gpio: pin %u's configuration 0x%llx is outside %s\n", pin, (unsigned long long)search.address, controller);
		return ENODEV;
	}

	/* The pad's state. */
	pad = kern_calloc(1U, sizeof(*pad));
	if (pad == NULL)
		return ENOMEM;
	pad->pin = pin;
	pad->dw0 = search.address;
	pad->controller = node;
	pad->family = family;
	pad->community = group.community;
	pad->hostsw_offset = (uint32_t)group.hostsw_offset;
	pad->bit = pin - (uint32_t)group.first_number;
	if (group.pads > GROUP_PADS_MAX)
		pad->hostsw_offset = 0U;

	/* Maps the page that holds the pad's DW0, uncached. */
	page = pad->dw0 & ~(uint64_t)(PAD_PAGE_SIZE - 1U);
	error = kern_device_map(page, PAD_PAGE_SIZE, KERN_DEVICE_UNCACHED, &pad->page);
	if (error != 0) {
		kern_free(pad);
		return error;
	}

	/* The pad's DW0 within the page. */
	pad->dw0_mapped = (const volatile uint32_t *)((uint8_t *)pad->page + (pad->dw0 - page));

	/* Succeeded: the pad's level can be read. */
	*result = pad;
	return 0;
}

/*
 * Reads a pad's input as it is on the wire: 1 high, 0 low.
 */
int
drv_intel_gpio_pad_level(
	const struct drv_intel_gpio_pad *pad)
{
	uint32_t dw0;

	/* The pad's DW0. */
	dw0 = kern_mmio_read32(pad->dw0_mapped);

	/* Its input's state. */
	if ((dw0 & PAD_RX_STATE) == 0U)
		return 0;

	/* Succeeded: the input is high. */
	return 1;
}

/*
 * Turns a pad's interrupt on: maps its community's registers, takes the
 * controller's interrupt line (once), and enables the pad's GPI interrupt.
 */
int
drv_intel_gpio_pad_irq_enable(
	struct drv_intel_gpio_pad *pad,
	drv_intel_gpio_handler_t handler,
	void *argument)
{
	const struct gpio_family *family;
	struct range_search search;
	uint64_t page;
	uint32_t group;
	uint32_t owned;
	uint32_t dw0;
	unsigned long state;
	int error;

	/* A controller of a family whose registers the driver knows. */
	family = pad->family;
	if (family == NULL)
		return ENOTSUP;

	/* A group of at most 32 pads, whose HOSTSW_OWN register is one of the community's. */
	if (pad->hostsw_offset < family->hostsw || (pad->hostsw_offset & 3U) != 0U)
		return ENOTSUP;
	group = (pad->hostsw_offset - family->hostsw) / 4U;
	if (group >= family->groups_max)
		return ENOTSUP;

	/* The registers must lie in the controller's memory too. */
	search.address = pad->community + family->enable + 4U * group;
	search.inside = false;
	error = drv_acpi_resources_walk(pad->controller, NULL, range_visitor, &search);
	if (error != 0)
		return error;
	if (!search.inside)
		return ENODEV;

	/* The community's first page, which holds them. */
	page = pad->community & ~(uint64_t)(PAD_PAGE_SIZE - 1U);
	error = kern_device_map(page, PAD_PAGE_SIZE, KERN_DEVICE_UNCACHED, &pad->community_page);
	if (error != 0)
		return error;
	pad->hostsw = (volatile uint32_t *)((uint8_t *)pad->community_page + (pad->community - page) + pad->hostsw_offset);
	pad->status = (volatile uint32_t *)((uint8_t *)pad->community_page + (pad->community - page) + family->status + 4U * group);
	pad->enable = (volatile uint32_t *)((uint8_t *)pad->community_page + (pad->community - page) + family->enable + 4U * group);
	pad->status_address = pad->community + family->status + 4U * group;

	/* The pad must be the OS's (HOSTSW_OWN set): one the firmware keeps interrupts through ACPI. */
	owned = kern_mmio_read32(pad->hostsw);
	if ((owned & (1U << pad->bit)) == 0U)
		return EPERM;

	/* The controller's line, once, taken by one thread at a time. */
	gpio_lock();

	error = 0;
	if (!irq_controller.taken)
		error = irq_take(pad->controller, family);

	gpio_unlock();

	/* A line that could not be had leaves the pad to be watched. */
	if (error != 0)
		return error;

	/* That controller's line, alive, with room for the pad. */
	if (irq_controller.node != pad->controller || irq_controller.dead)
		return ENOTSUP;
	if (irq_controller.pad_count >= IRQ_PADS_MAX)
		return ENOSPC;

	/* The pad joins the list, its status cleared and its interrupt on. */
	pad->handler = handler;
	pad->argument = argument;
	state = spin_lock_irqsave(&irq_controller.lock);

	irq_controller.pads[irq_controller.pad_count] = pad;
	irq_controller.pad_count++;
	kern_mmio_write32(pad->status, 1U << pad->bit);
	kern_mmio_write32(pad->enable, kern_mmio_read32(pad->enable) | (1U << pad->bit));

	spin_unlock_irqrestore(&irq_controller.lock, state);

	/* The pad's configuration, which says how it raises its status. */
	dw0 = kern_mmio_read32(pad->dw0_mapped);

	/* Succeeded: the pad interrupts through the controller's line. */
	kern_logf("intel-gpio: pin %u interrupts through irq %d (DW0 %08x)\n", pad->pin, irq_controller.irq, dw0);
	return 0;
}

/*
 * Turns a pad's interrupt on again after its handler ran: its status
 * cleared first, so only a new assertion (or a level still there) fires.
 */
void
drv_intel_gpio_pad_irq_arm(
	struct drv_intel_gpio_pad *pad)
{
	unsigned long state;

	/* A pad whose interrupt was never enabled, or a line given up. */
	if (pad->enable == NULL || irq_controller.dead)
		return;

	/* The status cleared, the enable set, under the lock of the group's register. */
	state = spin_lock_irqsave(&irq_controller.lock);

	kern_mmio_write32(pad->status, 1U << pad->bit);
	kern_mmio_write32(pad->enable, kern_mmio_read32(pad->enable) | (1U << pad->bit));

	spin_unlock_irqrestore(&irq_controller.lock, state);
}

/* Says whether a pad's interrupt still comes: enabled, and its controller's line not given up. */
int
drv_intel_gpio_pad_irq_alive(
	const struct drv_intel_gpio_pad *pad)
{
	/* Never enabled. */
	if (pad->enable == NULL)
		return 0;

	/* The line given up. */
	if (irq_controller.dead)
		return 0;

	/* Succeeded: it comes. */
	return 1;
}

/* Takes the driver's lock, sleeping while another thread holds it. */
static void
gpio_lock(void)
{
	uint64_t deadline;
	int acquired;

	/* Tries until the holder lets it go. */
	for (;;) {
		acquired = atomic_try_acquire_zero(&gpio_busy);
		if (acquired)
			break;

		/* Held by another thread: looks again a little later. */
		deadline = clock_ticks() + kern_ms_to_ticks(LOCK_RETRY_MS) + 1U;
		kern_thread_sleep_until(deadline);
	}
}

/* Lets the driver's lock go. */
static void
gpio_unlock(void)
{
	/* The next thread's try finds it free. */
	atomic_store_release(&gpio_busy, 0U);
}

/* Gives the family of a controller by its _HID, or NULL when the driver does not know it. */
static const struct gpio_family *
family_find(
	struct drv_acpi_node *node)
{
	const struct gpio_family *family;
	struct drv_acpi_object *hid;
	enum drv_acpi_type type;
	const char *text;
	size_t length;
	unsigned index;
	int same;
	int error;

	/* The controller's _HID. */
	hid = NULL;
	error = drv_acpi_evaluate(node, "_HID", NULL, 0U, &hid);
	if (error != 0 || hid == NULL)
		return NULL;

	/* The family whose identifier the string is. */
	family = NULL;
	text = NULL;
	type = drv_acpi_object_type(hid);
	if (type == DRV_ACPI_TYPE_STRING)
		text = drv_acpi_object_string(hid, &length);
	for (index = 0; text != NULL && index < sizeof(gpio_families) / sizeof(gpio_families[0]); index++) {
		same = kern_strcmp(text, gpio_families[index].hid);
		if (same == 0)
			family = &gpio_families[index];
	}

	/* The identifier is no longer needed. */
	drv_acpi_object_release(hid);

	/* Succeeded: known or not. */
	return family;
}

/*
 * Reads a controller's groups, into room for IRQ_GROUPS_MAX of them: from
 * its family's own table when it has one, from the firmware's otherwise.
 * The caller holds the driver's lock.
 */
static int
groups_read(
	struct drv_acpi_node *node,
	const struct gpio_family *family,
	struct gpio_group *groups,
	unsigned *count)
{
	int error;

	/* A family with a table of its own is read from it, another from the firmware's. */
	if (family != NULL && family->table != NULL) {
		error = groups_read_table(node, family, groups, count);
	} else {
		error = groups_read_firmware(groups, count);
	}
	if (error != 0)
		return error;

	/* Succeeded: the groups are read. */
	return 0;
}

/*
 * Reads the groups of the firmware's \_SB.GPCL, whose communities are at
 * \SBRG plus their offsets.  A group whose fields cannot be read is left out.
 */
static int
groups_read_firmware(
	struct gpio_group *groups,
	unsigned *count)
{
	struct drv_acpi_object *table;
	struct drv_acpi_object *element;
	enum drv_acpi_type type;
	uint64_t sideband;
	uint64_t community;
	uint64_t pads;
	uint64_t pad_offset;
	uint64_t hostsw;
	uint64_t first;
	unsigned elements;
	unsigned index;
	int error;

	/* The sideband space's base. */
	error = drv_acpi_evaluate_integer(NULL, GPIO_SIDEBAND_BASE, &sideband);
	if (error != 0)
		return error;
	if (sideband == 0U)
		return ENODEV;

	/* The pad groups' table. */
	table = NULL;
	error = drv_acpi_evaluate(NULL, GPIO_GROUP_TABLE, NULL, 0U, &table);
	if (error != 0)
		return error;
	type = drv_acpi_object_type(table);
	if (type != DRV_ACPI_TYPE_PACKAGE) {
		drv_acpi_object_release(table);
		return ENODEV;
	}

	/* Keeps each group whose fields can be read, as many as there is room for. */
	*count = 0;
	elements = drv_acpi_object_package_count(table);
	for (index = 0; index < elements && *count < IRQ_GROUPS_MAX; index++) {
		/* A group's package, with its fields. */
		element = drv_acpi_object_package_element(table, index);
		error = group_field(element, GROUP_COMMUNITY, &community);
		if (error == 0)
			error = group_field(element, GROUP_PADS, &pads);
		if (error == 0)
			error = group_field(element, GROUP_PAD_OFFSET, &pad_offset);
		if (error == 0)
			error = group_field(element, GROUP_HOSTSW_OWN, &hostsw);
		if (error != 0)
			continue;

		/* Its first GPIO number: Alder Lake's last field, or Tiger Lake's place in the table. */
		error = group_first(element, index, &first);
		if (error != 0)
			continue;

		/* The group as the driver uses it. */
		groups[*count].community = sideband + community;
		groups[*count].first_dw0 = sideband + community + pad_offset;
		groups[*count].pads = pads;
		groups[*count].hostsw_offset = hostsw;
		groups[*count].first_number = first;
		(*count)++;
	}

	/* The table is no longer needed. */
	drv_acpi_object_release(table);

	/* Succeeded: the groups are read. */
	return 0;
}

/*
 * Reads the groups of a family's own table, each community from its memory
 * range in the controller's _CRS.  A community that is not there, or whose
 * pads would not fit its range, fails the whole table.
 */
static int
groups_read_table(
	struct drv_acpi_node *node,
	const struct gpio_family *family,
	struct gpio_group *groups,
	unsigned *count)
{
	const struct table_group *row;
	uint64_t community;
	uint64_t length;
	uint64_t end;
	uint32_t pad_base;
	unsigned index;
	int error;

	/* Reads each row's group, its community looked at once, at its first row. */
	*count = 0;
	community = 0;
	length = 0;
	pad_base = 0;
	for (index = 0; index < family->table_count && *count < IRQ_GROUPS_MAX; index++) {
		row = &family->table[index];

		/* A community the rows before did not name is read. */
		if (index == 0U || row->range != family->table[index - 1U].range) {
			error = community_read(node, row->range, &community, &length, &pad_base);
			if (error != 0)
				return error;
		}

		/* The group's pads must lie in the community's memory. */
		end = (uint64_t)pad_base + ((uint64_t)row->first_pad + row->pads) * PAD_CONFIG_SIZE;
		if (end > length)
			return ENODEV;

		/* The group as the driver uses it. */
		groups[*count].community = community;
		groups[*count].first_dw0 = community + pad_base + (uint64_t)row->first_pad * PAD_CONFIG_SIZE;
		groups[*count].pads = row->pads;
		groups[*count].hostsw_offset = family->hostsw + 4U * row->index;
		groups[*count].first_number = row->first_number;
		(*count)++;
	}

	/* Succeeded: the groups are read. */
	return 0;
}

/*
 * Reads a community: the memory range at a place in the controller's _CRS,
 * and where its pads' configuration starts, which its registers say.
 *
 * Procedure referenced: Linux v7.2 drivers/pinctrl/intel/pinctrl-intel.c
 * (intel_pinctrl_probe).
 */
static int
community_read(
	struct drv_acpi_node *node,
	unsigned range,
	uint64_t *community,
	uint64_t *length,
	uint32_t *pad_base)
{
	struct memory_search search;
	const volatile uint8_t *registers;
	uint64_t page;
	uint32_t revision;
	uint32_t base;
	void *mapped;
	int error;

	/* The community's memory range in the controller's _CRS. */
	search.wanted = range;
	search.seen = 0;
	search.found = false;
	search.base = 0;
	search.length = 0;
	error = drv_acpi_resources_walk(node, NULL, memory_visitor, &search);
	if (error != 0)
		return error;
	if (!search.found || search.length < PAD_PAGE_SIZE)
		return ENODEV;

	/* Its first page, which holds the registers. */
	page = search.base & ~(uint64_t)(PAD_PAGE_SIZE - 1U);
	error = irq_page_map(page, &mapped);
	if (error != 0)
		return error;
	registers = (const volatile uint8_t *)mapped + (search.base - page);

	/* A community that reads all ones is not there. */
	revision = kern_mmio_read32(registers + COMMUNITY_REVISION);
	if (revision == COMMUNITY_ABSENT)
		return ENODEV;

	/* Where its pads' configuration starts. */
	base = kern_mmio_read32(registers + COMMUNITY_PAD_BASE);
	if (base == 0U || (base & 3U) != 0U)
		return ENODEV;

	/* Succeeded: the community's address, its range's length and its pads' offset. */
	*community = search.base;
	*length = search.length;
	*pad_base = base;
	return 0;
}

/* Notes the controller's memory range at the wanted place. */
static int
memory_visitor(
	const struct drv_acpi_resource *resource,
	void *argument)
{
	struct memory_search *search;

	/* Only memory ranges count. */
	search = argument;
	if (resource->kind != DRV_ACPI_RESOURCE_MEMORY)
		return 0;

	/* The range at the wanted place. */
	if (search->seen == search->wanted) {
		search->found = true;
		search->base = resource->base;
		search->length = resource->length;
	}

	/* One more range seen; goes on. */
	search->seen++;
	return 0;
}

/*
 * Takes a controller's interrupt line: the Interrupt of its _CRS,
 * configured as it says (level, active low on the 5330), registered and
 * unmasked.
 */
static int
irq_take(
	struct drv_acpi_node *node,
	const struct gpio_family *family)
{
	struct irq_search search;
	unsigned trigger;
	unsigned polarity;
	int error;

	/* The line, from the controller's _CRS. */
	search.found = false;
	search.irq = -1;
	search.level = false;
	search.active_low = false;
	error = drv_acpi_resources_walk(node, NULL, irq_visitor, &search);
	if (error != 0)
		return error;
	if (!search.found)
		return ENOENT;

	/* The controller, its line taken from here on (whatever comes next). */
	spin_init(&irq_controller.lock, LOCK_RANK_DEVICE, "intel gpio");
	irq_controller.node = node;
	irq_controller.irq = search.irq;
	irq_controller.taken = true;
	irq_controller.dead = true;

	/* Every group's GPI interrupts off and their status cleared, while the line is still masked. */
	irq_groups_load(node, family);
	irq_groups_quiet();

	/* The handler, while the line is still masked. */
	error = kern_irq_register(search.irq, irq_interrupt, &irq_controller);
	if (error != 0) {
		kern_logf("intel-gpio: irq %d not taken (%d)\n", search.irq, error);
		return error;
	}

	/* Names the line for lsirq. */
	kern_irq_name(search.irq, irq_interrupt, &irq_controller, "intel-gpio");

	/* The line's trigger mode and polarity as the _CRS says. */
	trigger = KERN_IRQ_TRIGGER_EDGE;
	if (search.level)
		trigger = KERN_IRQ_TRIGGER_LEVEL;
	polarity = KERN_IRQ_POLARITY_HIGH;
	if (search.active_low)
		polarity = KERN_IRQ_POLARITY_LOW;
	error = kern_irq_set_mode(search.irq, trigger, polarity);
	if (error != 0) {
		kern_logf("intel-gpio: irq %d cannot be made level=%d active_low=%d (%d)\n", search.irq, (int)search.level, (int)search.active_low, error);
		(void)kern_irq_unregister(search.irq, irq_interrupt, &irq_controller);
		return error;
	}

	/* Succeeded: the line is live. */
	irq_controller.dead = false;
	kern_irq_unmask(search.irq);
	return 0;
}

/* Notes the controller's interrupt in its _CRS. */
static int
irq_visitor(
	const struct drv_acpi_resource *resource,
	void *argument)
{
	struct irq_search *search;

	/* Only the first interrupt the controller consumes. */
	search = argument;
	if (resource->kind != DRV_ACPI_RESOURCE_IRQ || resource->producer || search->found)
		return 0;

	/* Its number, trigger mode and polarity. */
	search->found = true;
	search->irq = (int)resource->base;
	search->level = resource->level != 0U;
	search->active_low = resource->active_low != 0U;

	/* Goes on (the rest is not looked at). */
	return 0;
}

/*
 * The controller's line fired: each pad of the driver's that fired has its
 * interrupt turned off and acknowledged, and its handler called.  A firing
 * no pad of the driver's explains turns off the pads not the driver's that
 * asked; a run of IRQ_UNEXPLAINED_MAX firings that nothing explains gives
 * the line up.
 */
static void
irq_interrupt(
	int irq,
	kern_irq_ack_t acknowledge,
	void *argument)
{
	struct irq_controller *controller;
	struct drv_intel_gpio_pad *pad;
	uint32_t status;
	uint32_t enable;
	uint32_t bit;
	unsigned index;
	unsigned unexplained;
	bool explained;
	bool give_up;

	/* Looks at each pad that asked, under the lock of the groups' registers. */
	controller = argument;
	explained = false;
	spin_lock(&controller->lock);

	for (index = 0; index < controller->pad_count; index++) {
		/* A pad fired when its bit is set in both GPI_IS and GPI_IE. */
		pad = controller->pads[index];
		bit = 1U << pad->bit;
		status = kern_mmio_read32(pad->status);
		enable = kern_mmio_read32(pad->enable);
		if ((status & enable & bit) == 0U)
			continue;

		/* Turns it off until its user arms it, acknowledges it, and reads the enable back so the line falls before the EOI. */
		kern_mmio_write32(pad->enable, enable & ~bit);
		kern_mmio_write32(pad->status, bit);
		(void)kern_mmio_read32(pad->enable);

		/* Then its user hears it. */
		pad->handler(pad->argument);
		explained = true;
	}

	/* A firing no pad of the driver's explains: a pad not the driver's may have asked. */
	if (!explained)
		explained = irq_strays_off(controller, irq);

	/* Counts a run of firings nothing explains; one that is explained ends the run. */
	give_up = false;
	if (explained) {
		controller->unexplained = 0U;
	} else {
		controller->unexplained++;
		if (controller->unexplained >= IRQ_UNEXPLAINED_MAX)
			give_up = true;
	}

	/* The run's length, for the log outside the lock. */
	unexplained = controller->unexplained;

	spin_unlock(&controller->lock);

	/* The first firing of a run that nothing explains is logged. */
	if (unexplained == 1U)
		kern_logf("intel-gpio: irq %d fired for no pad; the line stays taken\n", irq);

	/* A line that keeps firing for no pad goes for good, and the users watch their pads. */
	if (give_up) {
		controller->dead = true;
		kern_irq_mask(irq);
		kern_logf("intel-gpio: irq %d fired for no pad %u times in a row; given up\n", irq, unexplained);
	}

	/* The interrupt is over (the level is quiet: every pad that fired is off). */
	kern_irq_send_eoi(acknowledge);
}

/*
 * Turns off the GPI interrupt of every pad not the driver's that asked on
 * the controller's line, and acknowledges it; the caller holds the lock.
 * Reports whether one was found.
 */
static bool
irq_strays_off(
	struct irq_controller *controller,
	int irq)
{
	struct irq_group *group;
	uint32_t status;
	uint32_t enable;
	uint32_t ours;
	uint32_t strays;
	unsigned index;
	unsigned pad;
	bool found;

	/* Looks at every group the driver keeps an eye on. */
	found = false;
	for (index = 0; index < controller->group_count; index++) {
		group = &controller->groups[index];

		/* The pads that asked: set in both GPI_IS and GPI_IE, other than the driver's own. */
		status = kern_mmio_read32(group->status);
		enable = kern_mmio_read32(group->enable);
		ours = irq_pads_mask(controller, group->status_address);
		strays = status & enable & ~ours;
		if (strays == 0U)
			continue;

		/* Turns them off and acknowledges them, reading the enable back so the line falls before the EOI. */
		kern_mmio_write32(group->enable, enable & ~strays);
		kern_mmio_write32(group->status, strays);
		(void)kern_mmio_read32(group->enable);
		found = true;

		/* Names each of them in the log. */
		for (pad = 0; pad < GROUP_PADS_MAX; pad++) {
			if ((strays & (1U << pad)) == 0U)
				continue;

			/* Counts and names the stray pad. */
			controller->strays++;
			kern_logf("intel-gpio: irq %d: pin %u (GPI_IS 0x%llx bit %u), not a driver's pad, fired; its interrupt turned off\n",
			    irq,
			    group->first + pad,
			    (unsigned long long)group->status_address,
			    pad);
		}
	}

	/* Reports whether a pad not the driver's explained the firing. */
	return found;
}

/* Gives the bits of the driver's own pads in the group whose GPI_IS is at an address; the caller holds the lock. */
static uint32_t
irq_pads_mask(
	const struct irq_controller *controller,
	uint64_t status_address)
{
	uint32_t mask;
	unsigned index;

	/* Collects the bit of each pad of that group. */
	mask = 0U;
	for (index = 0; index < controller->pad_count; index++) {
		if (controller->pads[index]->status_address == status_address)
			mask |= 1U << controller->pads[index]->bit;
	}

	/* Succeeded: the driver's pads of the group. */
	return mask;
}

/*
 * Finds the controller's groups whose GPI interrupt registers lie in its
 * memory and maps their community pages.  Groups that cannot be read leave
 * none: the driver then only knows its own pads, as before.  The caller
 * holds the driver's lock.
 */
static void
irq_groups_load(
	struct drv_acpi_node *node,
	const struct gpio_family *family)
{
	struct gpio_group *groups;
	unsigned count;
	unsigned index;
	int error;

	/* Room for the controller's groups. */
	groups = kern_calloc(IRQ_GROUPS_MAX, sizeof(*groups));
	if (groups == NULL) {
		kern_logf("intel-gpio: no memory for the pad groups; only the driver's pads are watched\n");
		return;
	}

	/* Reads them, from the family's table or the firmware's. */
	count = 0;
	error = groups_read(node, family, groups, &count);
	if (error != 0) {
		kern_logf("intel-gpio: the pad groups cannot be read (%d); only the driver's pads are watched\n", error);
		kern_free(groups);
		return;
	}

	/* Adds each group whose registers the driver can reach; one that cannot be added is left out. */
	for (index = 0; index < count; index++) {
		error = irq_group_add(node, family, &groups[index]);
		(void)error;
	}

	/* The groups are no longer needed. */
	kern_free(groups);
}

/*
 * Adds one group to the controller's: its interrupt registers must be the
 * family's of a group of at most 32 pads and lie in the controller's memory.
 * Returns 0, or why it was left out.
 */
static int
irq_group_add(
	struct drv_acpi_node *node,
	const struct gpio_family *family,
	const struct gpio_group *group)
{
	struct irq_group *entry;
	struct range_search search;
	uint64_t page;
	void *mapped;
	uint32_t register_index;
	int error;

	/* A group of more than 32 pads, or a HOSTSW_OWN outside the family's registers, has no interrupt register of its own. */
	if (group->pads > GROUP_PADS_MAX)
		return ENOTSUP;
	if (group->hostsw_offset < family->hostsw || (group->hostsw_offset & 3U) != 0U)
		return ENOTSUP;
	register_index = (uint32_t)((group->hostsw_offset - family->hostsw) / 4U);
	if (register_index >= family->groups_max)
		return ENOTSUP;

	/* The group's GPI_IE, the last of its registers, must lie in the controller's memory. */
	search.address = group->community + family->enable + 4U * register_index;
	search.inside = false;
	error = drv_acpi_resources_walk(node, NULL, range_visitor, &search);
	if (error != 0)
		return error;
	if (!search.inside)
		return ENODEV;

	/* The community's first page, which holds the registers. */
	page = group->community & ~(uint64_t)(PAD_PAGE_SIZE - 1U);
	error = irq_page_map(page, &mapped);
	if (error != 0)
		return error;

	/* The group's registers in the page. */
	entry = &irq_controller.groups[irq_controller.group_count];
	entry->first = (uint32_t)group->first_number;
	entry->pads = (uint32_t)group->pads;
	entry->status_address = group->community + family->status + 4U * register_index;
	entry->hostsw = (volatile uint32_t *)((uint8_t *)mapped + (group->community - page) + (uint32_t)group->hostsw_offset);
	entry->status = (volatile uint32_t *)((uint8_t *)mapped + (group->community - page) + family->status + 4U * register_index);
	entry->enable = (volatile uint32_t *)((uint8_t *)mapped + (group->community - page) + family->enable + 4U * register_index);
	irq_controller.group_count++;

	/* Succeeded: the group is watched. */
	return 0;
}

/* Maps a community page for the controller's groups once, or gives the mapping made before. */
static int
irq_page_map(
	uint64_t page,
	void **mapped)
{
	unsigned index;
	int error;

	/* A page mapped before. */
	for (index = 0; index < irq_controller.page_count; index++) {
		if (irq_controller.page_addresses[index] == page) {
			*mapped = irq_controller.page_mappings[index];
			return 0;
		}
	}

	/* No room for another page. */
	if (irq_controller.page_count >= IRQ_PAGES_MAX)
		return ENOSPC;

	/* Maps the page, uncached. */
	error = kern_device_map(page, PAD_PAGE_SIZE, KERN_DEVICE_UNCACHED, mapped);
	if (error != 0)
		return error;

	/* Succeeded: the page is kept for the other groups of its community. */
	irq_controller.page_addresses[irq_controller.page_count] = page;
	irq_controller.page_mappings[irq_controller.page_count] = *mapped;
	irq_controller.page_count++;
	return 0;
}

/*
 * Turns off the GPI interrupts of every group of the controller and clears
 * their status, logging what the firmware left there; the line is still
 * masked.
 *
 * Procedure referenced: Linux v6.8.12 drivers/pinctrl/intel/pinctrl-intel.c
 * (intel_gpio_irq_init).
 */

static void
irq_groups_quiet(void)
{
	struct irq_group *group;
	uint32_t owned;
	uint32_t status;
	uint32_t enable;
	uint32_t all;
	unsigned index;

	/* Each group, in the table's order. */
	for (index = 0; index < irq_controller.group_count; index++) {
		group = &irq_controller.groups[index];

		/* What the firmware left: who owns the pads, which asked, which may ask. */
		owned = kern_mmio_read32(group->hostsw);
		status = kern_mmio_read32(group->status);
		enable = kern_mmio_read32(group->enable);
		kern_logf("intel-gpio: GPI_IS 0x%llx (pins %u-%u): HOSTSW_OWN %08x GPI_IS %08x GPI_IE %08x\n",
		    (unsigned long long)group->status_address,
		    group->first,
		    group->first + group->pads - 1U,
		    owned,
		    status,
		    enable);

		/* The bits of the group's pads. */
		all = 0xffffffffU;
		if (group->pads < GROUP_PADS_MAX)
			all = (1U << group->pads) - 1U;

		/* Off, and the status of every pad cleared. */
		kern_mmio_write32(group->enable, 0U);
		kern_mmio_write32(group->status, all);
	}

	/* How many groups the line watches. */
	kern_logf("intel-gpio: %u groups' interrupts turned off before the line is taken\n", irq_controller.group_count);
}

/* Reads one integer field of a group's package. */
static int
group_field(
	const struct drv_acpi_object *group,
	unsigned index,
	uint64_t *value)
{
	struct drv_acpi_object *field;
	enum drv_acpi_type type;
	unsigned count;

	/* A group that is no package of all its fields. */
	if (group == NULL)
		return EINVAL;
	type = drv_acpi_object_type(group);
	if (type != DRV_ACPI_TYPE_PACKAGE)
		return EINVAL;
	count = drv_acpi_object_package_count(group);
	if (count < GROUP_FIELDS_TGL || index >= count)
		return EINVAL;

	/* The field, an integer. */
	field = drv_acpi_object_package_element(group, index);
	if (field == NULL)
		return EINVAL;
	type = drv_acpi_object_type(field);
	if (type != DRV_ACPI_TYPE_INTEGER)
		return EINVAL;

	/* Succeeded: the field's value. */
	*value = drv_acpi_object_integer(field);
	return 0;
}

/*
 * Gives a group's first GPIO number: Alder Lake's last field, or, for
 * Tiger Lake's seven fields, its place in the table GROUP_NUMBER_STEP
 * apart.
 */
static int
group_first(
	const struct drv_acpi_object *group,
	unsigned index,
	uint64_t *first)
{
	unsigned fields;
	int error;

	/* Tiger Lake's number, unless the package has Alder Lake's field. */
	*first = (uint64_t)index * GROUP_NUMBER_STEP;
	fields = drv_acpi_object_package_count(group);
	if (fields < GROUP_FIELDS)
		return 0;

	/* Alder Lake's last field. */
	error = group_field(group, GROUP_FIRST_NUMBER, first);
	if (error != 0)
		return error;

	/* Succeeded: the group's first number. */
	return 0;
}

/* Notes whether a memory range of the controller holds the pad's DW0. */
static int
range_visitor(
	const struct drv_acpi_resource *resource,
	void *argument)
{
	struct range_search *search;

	/* Only memory ranges. */
	search = argument;
	if (resource->kind != DRV_ACPI_RESOURCE_MEMORY)
		return 0;

	/* The range holds the four bytes of DW0. */
	if (search->address >= resource->base && search->address + 4U <= resource->base + resource->length)
		search->inside = true;

	/* Goes on: every range is looked at. */
	return 0;
}
