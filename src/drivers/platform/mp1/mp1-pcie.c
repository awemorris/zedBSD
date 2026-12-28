/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PCI Express root port of the Moonphaser SoC v1 (mp1).
 *
 * The root port leads to bus 1 alone, whose device 0 is the one device the
 * driver finds: a card with a switch is not supported.  The driver waits for
 * the link, numbers the bus below, places the device's memory BARs in the
 * 32-bit window and hands bus 0 to the PCI core, which binds the drivers
 * registered here.  A device is found at boot only; nothing follows a link
 * that drops later.
 *
 * The one rule that may not be broken: nothing of the root port -- its
 * control registers, its configuration space or its memory window -- is
 * touched until the system registers show the link up, or say that the block
 * is out of reset and its clock runs.  A SoC built without
 * the root port answers every such access with a bus error, which stops the
 * kernel; one built with it, but with no link or the block in reset, answers
 * reads with all-ones and drops writes.  The system registers can be read on
 * any SoC, and are only read.
 *
 * The device's DMA does not see the CPU's caches, so the drivers above take
 * their memory from the DMA layer, which hands out an uncached view.
 *
 * The eight message interrupts have a line of the interrupt controller each.
 * The four legacy pins do too; the PCI core drives them itself, as no pin
 * hooks are given to it.  The spinlock guards the message table and the
 * enabled messages' copy of the register; configuration accesses need no
 * lock.
 */

#include <drivers/platform/mp1/mp1-pcie.h>

#include <drivers/generic/dma.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/irq.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/pmem.h>
#include <drivers/pci/pci.h>
#include <drivers/pci/pci-nvme.h>
#include <drivers/pci/pci-xhci.h>
#include <drivers/usb/usb.h>
#include <drivers/usb/usb-hid.h>
#include <drivers/usb/usb-hub.h>
#include <drivers/usb/usb-storage.h>
#include <uapi/errno.h>

#include <stdbool.h>

/*
 * The system registers the driver reads: the status word, its link bit, and
 * the bits that say the SoC has the root port, that the card's reset line is
 * released, and that the block is out of reset, which its clock makes it.
 * The word is read on every SoC, whether or not it has the root port.  Older
 * builds leave the last three bits zero.
 *
 * Values referenced: Moonphaser SoC rtl/mp1/sysregs/mp_sysregs.v (STATUS)
 */
#define MP1_SYSREGS_STATUS		0x008U
#define MP1_SYSREGS_STATUS_LINK		0x00000040U
#define MP1_SYSREGS_STATUS_PRESENT	0x00000100U
#define MP1_SYSREGS_STATUS_RELEASED	0x00000200U
#define MP1_SYSREGS_STATUS_RUNNING	0x00000400U
#define MP1_SYSREGS_SPAN		0x1000U

/*
 * The root port's control registers, offsets from the node's csr entry.
 * Every one is 32 bits wide.
 *
 * Values referenced: Lumiere GPU c1170156
 * rtl/soc/mp1/pcierp/mp_pcie_rp_csr.v (the RP Control CSR register map)
 */
#define MP1_PCIE_ID			0x000U
#define MP1_PCIE_LINK_STATUS		0x004U
#define MP1_PCIE_CONTROL		0x008U
#define MP1_PCIE_MSI_ADDRESS_LOW	0x010U
#define MP1_PCIE_MSI_ADDRESS_HIGH	0x014U
#define MP1_PCIE_MSI_ENABLE		0x018U
#define MP1_PCIE_MSI_PENDING		0x01cU
#define MP1_PCIE_MSI_STATUS		0x020U
#define MP1_PCIE_COMPLETION_TIMEOUT	0x028U
#define MP1_PCIE_DMA_BASE_LOW		0x02cU
#define MP1_PCIE_DMA_BASE_HIGH		0x030U
#define MP1_PCIE_DMA_LIMIT_LOW		0x034U
#define MP1_PCIE_DMA_LIMIT_HIGH		0x038U
#define MP1_PCIE_ERROR_TIMEOUTS		0x040U
#define MP1_PCIE_ERROR_UNSUPPORTED	0x044U
#define MP1_PCIE_ERROR_ABORTS		0x048U
#define MP1_PCIE_ERROR_OUT_OF_RANGE	0x04cU
#define MP1_PCIE_ERROR_STATUS		0x050U
#define MP1_PCIE_CSR_SPAN		0x1000U

/*
 * The controller's identifier without its revision byte, the link status
 * register's fields, the control value (catch message writes, let DMA in,
 * answer configuration accesses, clear the counters; errors stay OKAY
 * responses) and the value every bit of an absent answer has.
 *
 * Values referenced: Lumiere GPU c1170156
 * rtl/soc/mp1/pcierp/mp_pcie_rp_csr.v (RP_ID, RP_LINK_STATUS, RP_CTRL)
 */
#define MP1_PCIE_IDENTIFIER		0x004d5001U
#define MP1_PCIE_TRAINING_SHIFT		1U
#define MP1_PCIE_TRAINING_MASK		0x3fU
#define MP1_PCIE_SPEED_SHIFT		8U
#define MP1_PCIE_SPEED_MASK		0x3U
#define MP1_PCIE_WIDTH_SHIFT		12U
#define MP1_PCIE_WIDTH_MASK		0x7U
#define MP1_PCIE_CONTROL_RUN		0x0000010bU
#define MP1_PCIE_ALL_ONES		0xffffffffU

/*
 * How the training state is read when there is no link: this many looks this
 * far apart.  The state machine's states up to Detect.Active look for a
 * receiver; every later one has found it.
 *
 * Values referenced: PG213 (cfg_ltssm_state)
 */
#define MP1_PCIE_TRAINING_LOOKS		100U
#define MP1_PCIE_TRAINING_LOOK_US	1000U
#define MP1_PCIE_TRAINING_DETECT	0x01U

/*
 * How long a completion may take, in the hard block's clock cycles (0.5 ms
 * at 250 MHz).  The block retries a device that asks for more time up to
 * eight times, and all of it must end before the CPU's bus gives up, which
 * leaves the block unable to answer until it is reset.
 *
 * Values referenced: Lumiere GPU c1170156
 * rtl/soc/mp1/pcierp/mp_pcie_rp_csr.v (RP_CPL_TIMEOUT)
 */
#define MP1_PCIE_TIMEOUT_CYCLES		125000U

/*
 * The memory the device's DMA may reach: DDR at 0x80000000, one GiB, both
 * ends included.
 *
 * Values referenced: Lumiere GPU c1170156
 * rtl/soc/mp1/pcierp/mp_pcie_rp_csr.v (RP_DMA_BASE, RP_DMA_LIMIT)
 */
#define MP1_PCIE_DMA_BASE		0x80000000U
#define MP1_PCIE_DMA_LIMIT		0xbfffffffU

/*
 * The configuration window: the layout of the PCI Express enhanced access
 * mechanism, of which the first two buses are mapped.
 *
 * Values referenced: PCI Express Base Specification, Revision 4.0,
 * section 7.2.2 (the enhanced configuration access layout).
 */
#define MP1_PCIE_BUS_SHIFT		20U
#define MP1_PCIE_DEVICE_SHIFT		15U
#define MP1_PCIE_FUNCTION_SHIFT		12U
#define MP1_PCIE_BUSES			2U
#define MP1_PCIE_FUNCTION_SPACE		4096U
#define MP1_PCIE_CONFIG_SPAN		((size_t)MP1_PCIE_BUSES << MP1_PCIE_BUS_SHIFT)

/* The root port's bus, and the one bus below it. */
#define MP1_PCIE_ROOT_BUS		0U
#define MP1_PCIE_SECONDARY_BUS		1U

/*
 * The root port's registers beyond the standard header that the driver
 * writes: the root control register of its PCI Express capability, whose
 * bit 4 makes a device that is still starting answer a vendor ID read with
 * 0001h.
 *
 * Values referenced: Lumiere GPU c1170156
 * rtl/soc/mp1/pcierp/mp_pcie_rp_ecam.v (Root Control at 0x5c), and PCI
 * Express Base Specification, Revision 4.0, section 2.3.2 (Configuration
 * Request Retry Status, CRS Software Visibility).
 */
#define MP1_PCIE_ROOT_CONTROL		0x5cU
#define MP1_PCIE_ROOT_CONTROL_CRS	0x0010U
#define MP1_PCIE_VENDOR_NONE		0xffffU
#define MP1_PCIE_VENDOR_NOT_READY	0x0001U

/* Standard configuration header offsets and bits. */
#define PCI_VENDOR_ID			0x00U
#define PCI_COMMAND			0x04U
#define PCI_HEADER_TYPE			0x0eU
#define PCI_BAR0			0x10U
#define PCI_BRIDGE_BUSES		0x18U
#define PCI_BRIDGE_IO_BASE		0x1cU
#define PCI_BRIDGE_IO_LIMIT		0x1dU
#define PCI_BRIDGE_MEMORY		0x20U
#define PCI_BRIDGE_PREFETCH		0x24U
#define PCI_BRIDGE_PREFETCH_BASE_HI	0x28U
#define PCI_BRIDGE_PREFETCH_LIMIT_HI	0x2cU
#define PCI_BRIDGE_IO_HI		0x30U
#define PCI_INTERRUPT_PIN		0x3dU
#define PCI_COMMAND_MEMORY		0x0002U
#define PCI_COMMAND_MASTER		0x0004U
#define PCI_HEADER_LAYOUT		0x7fU
#define PCI_HEADER_MULTIFUNCTION	0x80U
#define PCI_HEADER_ENDPOINT		0x00U
#define PCI_BAR_IO			0x00000001U
#define PCI_BAR_TYPE			0x00000006U
#define PCI_BAR_TYPE_64			0x00000004U
#define PCI_BAR_MEMORY_MASK		0xfffffff0U
#define PCI_ENDPOINT_BARS		6U
#define PCI_FUNCTIONS			8U

/* The capability that describes a function's MSI. */
#define PCI_CAPABILITY_MSI		0x05U

/*
 * The smallest place a BAR is given: a page, so that the mapping of one
 * device's registers reaches no other device's.
 */
#define MP1_PCIE_BAR_GRANULE		4096U

/*
 * The node's flags cell of a ranges entry: the address space, of which only
 * 32-bit memory is used.
 *
 * Values referenced: IEEE Std 1275-1994 PCI Bus Binding, revision 2.1,
 * section 2.2.1 (the three cells of a PCI address and the space code).
 */
#define FDT_PCI_SPACE_SHIFT		24U
#define FDT_PCI_SPACE_MASK		3U
#define FDT_PCI_SPACE_MEMORY32		2U
#define FDT_PCI_ADDRESS_CELLS		3U
#define FDT_PCI_ADDRESS_LOW_CELL	1U

/* The space below 4 GiB, where the BARs are placed. */
#define MP1_PCIE_32BIT_LIMIT		(UINT64_C(1) << 32)

/* The message interrupts and the legacy pins the root port has. */
#define MP1_PCIE_MESSAGES		8U
#define MP1_PCIE_PINS			4U

/* How many times one interrupt looks for its message again before it ends. */
#define MP1_PCIE_MESSAGE_PASSES		8U

/*
 * The waits: how often the link and the device are looked for and for how
 * long, and the time a device gets after the link is up before its first
 * configuration request.
 *
 * Values referenced: PCI Express Base Specification, Revision 4.0,
 * section 6.6.1 (100 ms from the link coming up before the first
 * configuration request).
 */
#define MP1_PCIE_POLL_US		10000U
#define MP1_PCIE_POLLS			100U
#define MP1_PCIE_SETTLE_US		100000U

/* What devices behind the root port reach with DMA: memory below 4 GiB. */
#define MP1_PCIE_DMA_ADDRESS_BITS	32U
#define MP1_PCIE_DMA_MAX_SEGMENT	(16U * 1024U * 1024U)

/* How long a message's removal waits for interrupts still running it: one second. */
#define MP1_PCIE_DRAIN_POLL_US		1000U
#define MP1_PCIE_DRAIN_POLLS		1000U

/* Marks a parameter that the PCI core passes but this host does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * What the device tree says about the root port, read once by the start.
 *
 * window is the node's 32-bit memory range, seen at cpu_base by the CPU and
 * at pci_base on the bus.  The message and pin numbers are the interrupt
 * controller's.
 */
struct mp1_pcie_node {
	uint64_t csr_address;
	uint64_t config_address;
	uint64_t sysregs_address;
	uint64_t window_pci_base;
	uint64_t window_cpu_base;
	uint64_t window_size;
	uint64_t msi_address;
	unsigned message_irq[MP1_PCIE_MESSAGES];
	unsigned pin_irq[MP1_PCIE_PINS];
	int coherent;
};

/*
 * One message vector's entry in the host's table.
 *
 * run and argument are empty while no PCI core cookie owns the vector.
 * in_flight counts the interrupts that took the entry and have not yet come
 * back from run; a removal waits for it to reach zero.
 */
struct mp1_pcie_message {
	unsigned vector;
	drv_pci_msi_run_t run;
	void *argument;
	unsigned in_flight;
};

/*
 * The root port.
 *
 * There is one, filled by the start and kept for the life of the system: the
 * PCI core keeps it as the host of the root bus.  The lock guards the
 * message table and enabled_messages, the copy of the enable register, and
 * is taken with interrupts off.  window_next is where the next BAR goes in
 * the window.
 */
struct mp1_pcie {
	struct mp1_pcie_node node;
	volatile uint8_t *csr;
	volatile uint8_t *config_space;
	struct spinlock lock;
	struct mp1_pcie_message messages[MP1_PCIE_MESSAGES];
	uint32_t enabled_messages;
	uint64_t window_next;
	struct drv_dma_device *dma;
	struct drv_pci_bus *root;
};

/* The one root port; its registers are NULL until the start maps them. */
static struct mp1_pcie mp1_pcie_state;

/* Nonzero once a start was tried; set by the boot thread alone. */
static int mp1_pcie_tried;

/*
 * Nonzero once the bus was handed to the PCI core and enumerated; set by the
 * boot thread alone, before the calls that test it.
 */
static int mp1_pcie_started;

/* The names the node gives the message interrupts and the pins. */
static const char *const mp1_pcie_message_names[MP1_PCIE_MESSAGES] = {
	"msi0", "msi1", "msi2", "msi3", "msi4", "msi5", "msi6", "msi7"
};
static const char *const mp1_pcie_pin_names[MP1_PCIE_PINS] = {
	"inta", "intb", "intc", "intd"
};

static int describe_node(const struct drv_fdt *fdt, uint32_t node, int dma_default_coherent, struct mp1_pcie_node *description);
static int describe_registers(const struct drv_fdt *fdt, uint32_t node, struct mp1_pcie_node *description);
static int describe_window(const struct drv_fdt *fdt, uint32_t node, struct mp1_pcie_node *description);
static int describe_interrupts(const struct drv_fdt *fdt, uint32_t node, struct mp1_pcie_node *description);
static int describe_interrupt(const struct drv_fdt *fdt, uint32_t node, const char *name, const uint8_t *value, uint32_t length, unsigned *irq);
static int wait_link(struct mp1_pcie *host);
static void report_no_link(struct mp1_pcie *host, uint32_t status);
static int map_csr(struct mp1_pcie *host);
static int map_config_space(struct mp1_pcie *host);
static void unmap_registers(struct mp1_pcie *host);
static void configure_registers(struct mp1_pcie *host);
static uint32_t csr_read(const struct mp1_pcie *host, uint32_t offset);
static void csr_write(struct mp1_pcie *host, uint32_t offset, uint32_t value);
static void number_buses(struct mp1_pcie *host);
static int wait_endpoint(struct mp1_pcie *host);
static void assign_resources(struct mp1_pcie *host);
static void assign_function(struct mp1_pcie *host, const struct drv_pci_address *address, bool *multifunction);
static void assign_bar(struct mp1_pcie *host, const struct drv_pci_address *address, unsigned index, bool *wide);
static void configure_root_port(struct mp1_pcie *host);
static int install_messages(struct mp1_pcie *host);
static int publish_bus(struct mp1_pcie *host);
static void register_drivers(void);
static void report_errors(const struct mp1_pcie *host);
static int config_address(struct mp1_pcie *host, const struct drv_pci_address *address, unsigned offset, unsigned width, volatile uint8_t **target);
static int host_config_read(void *context, const struct drv_pci_address *address, unsigned offset, unsigned width, uint32_t *value);
static int host_config_write(void *context, const struct drv_pci_address *address, unsigned offset, unsigned width, uint32_t value);
static int host_map_bar(void *context, struct drv_pci_device *device, const struct drv_pci_bar *bar, unsigned flags, struct drv_pci_mapping *mapping);
static void host_unmap_bar(void *context, struct drv_pci_mapping *mapping);
static int host_allocate_irqs(void *context, struct drv_pci_device *device, enum drv_pci_irq_type type, unsigned minimum, unsigned maximum, struct drv_pci_irq *irqs, unsigned *count);
static void host_free_irqs(void *context, struct drv_pci_device *device, struct drv_pci_irq *irqs, unsigned count);
static int host_msi_establish(void *context, struct drv_pci_device *device, drv_pci_msi_run_t run, void *argument, unsigned *handle, uint64_t *address, uint32_t *data);
static int host_msi_disestablish(void *context, unsigned handle);
static void message_interrupt(int irq, kern_irq_ack_t acknowledge, void *argument);

/*
 * The operations the PCI core calls on the root bus and the bus below it.
 *
 * The table is constant; the host each call works on arrives as its context.
 * No pin hooks are set, so the core takes each pin's line from the interrupt
 * controller itself.
 */
static const struct drv_pci_bus_ops mp1_pcie_bus_ops = {
	.config_space_size = MP1_PCIE_FUNCTION_SPACE,
	.config_read = host_config_read,
	.config_write = host_config_write,
	.map_bar = host_map_bar,
	.unmap_bar = host_unmap_bar,
	.allocate_irqs = host_allocate_irqs,
	.free_irqs = host_free_irqs,
	.msi_establish = host_msi_establish,
	.msi_disestablish = host_msi_disestablish
};

/*
 * Brings up the root port the device tree describes and enumerates the
 * device below it.
 */
int
drv_mp1_pcie_init(
	const struct drv_fdt *fdt,
	int dma_default_coherent)
{
	struct mp1_pcie *host;
	uint32_t node;
	uint32_t status;
	uint32_t identifier;
	uint32_t speed;
	uint32_t width;
	bool enabled;
	int error;

	/* Refuses a missing tree. */
	if (fdt == NULL)
		return EINVAL;

	/* The SoC has one root port, which is brought up once. */
	if (mp1_pcie_tried)
		return EALREADY;

	/* The attempt is the only one, whatever comes of it. */
	mp1_pcie_tried = 1;

	/* Finds the root port; a tree without it, or with it switched off, has none. */
	error = drv_fdt_find_compatible(fdt, "lumiere,mp1-pcie", DRV_FDT_NO_NODE, &node);
	if (error != 0)
		return ENOENT;

	/* A node switched off names no root port either. */
	enabled = drv_fdt_node_enabled(fdt, node);
	if (!enabled)
		return ENOENT;

	/* Takes the one slot, and readies its lock. */
	host = &mp1_pcie_state;
	kern_memset(host, 0, sizeof(*host));
	spin_init(&host->lock, LOCK_RANK_DEVICE, "mp1-pcie");

	/* Reads everything the node says before anything is touched. */
	error = describe_node(fdt, node, dma_default_coherent, &host->node);
	if (error != 0) {
		kern_logf("mp1-pcie: the device tree's node is incomplete (%d)\n", error);
		return error;
	}

	/* Waits for the link, which the system registers report on any SoC. */
	error = wait_link(host);
	if (error != 0)
		return error;

	/* Maps the control registers now that the link says the root port is there. */
	error = map_csr(host);
	if (error != 0)
		return error;

	/* Refuses a block that does not identify itself as the root port. */
	identifier = csr_read(host, MP1_PCIE_ID);
	if ((identifier >> 8) != MP1_PCIE_IDENTIFIER) {
		kern_logf("mp1-pcie: no root port (id %08x)\n", identifier);
		unmap_registers(host);
		return ENODEV;
	}

	/* Reports the speed and width the link trained at. */
	status = csr_read(host, MP1_PCIE_LINK_STATUS);
	speed = ((status >> MP1_PCIE_SPEED_SHIFT) & MP1_PCIE_SPEED_MASK) + 1U;
	width = 1U << ((status >> MP1_PCIE_WIDTH_SHIFT) & MP1_PCIE_WIDTH_MASK);
	kern_logf("mp1-pcie: link up, Gen%u x%u\n", speed, width);

	/* Sets the block up: no message enabled yet, the DMA window and the timeout. */
	configure_registers(host);

	/* Maps the configuration space of the root port's bus and the one below. */
	error = map_config_space(host);
	if (error != 0) {
		unmap_registers(host);
		return error;
	}

	/* Numbers the bus below the root port. */
	number_buses(host);

	/* Waits for the device to answer on that bus. */
	error = wait_endpoint(host);
	if (error != 0) {
		kern_logf("mp1-pcie: the link is up but no device answers\n");
		unmap_registers(host);
		return error;
	}

	/* Places the device's BARs, with its decoding and its DMA off. */
	assign_resources(host);

	/* Opens the root port's forwarding over what was placed. */
	configure_root_port(host);

	/*
	 * Takes the interrupt lines.  A failure from here on leaves the
	 * mappings and lines as they are: a bound handler reaches them.
	 */
	error = install_messages(host);
	if (error != 0) {
		kern_logf("mp1-pcie: failed at interrupts (%d)\n", error);
		return error;
	}

	/* Hands the bus to the PCI core, which binds the registered drivers. */
	error = publish_bus(host);
	if (error != 0)
		return error;

	/* Lets the later calls reach the drivers. */
	mp1_pcie_started = 1;

	/* Reports any error the enumeration left in the counters. */
	report_errors(host);

	/* Succeeded: the PCI core owns the tree below the root port. */
	return 0;
}

/*
 * Looks behind the USB root ports and publishes the NVMe namespaces.
 */
void
drv_mp1_pcie_refresh(
	void)
{
	/* A root port that did not start has nothing below it. */
	if (!mp1_pcie_started)
		return;

	/* Has each xHCI controller look at its root ports. */
#if CONFIG_DRIVER_PCI_XHCI
	drv_pci_xhci_probe_roots();
#endif

	/* Has each NVMe controller publish its namespace. */
#if CONFIG_DRIVER_PCI_NVME
	drv_pci_nvme_probe_namespaces();
#endif

	/* Reports the errors the devices' traffic left in the counters. */
	report_errors(&mp1_pcie_state);
}

/*
 * Lets the USB keyboards and mice type once the input core is ready.
 */
void
drv_mp1_pcie_input_ready(
	void)
{
	/* A root port that did not start has no keyboard below it. */
	if (!mp1_pcie_started)
		return;

	/* Starts the HID devices found so far and those found later. */
#if CONFIG_DRIVER_USB_HID
	drv_usb_hid_input_ready();
#endif
}

/*
 * Reads the root port's node, and the system registers' place.
 *
 * Reports ENXIO for a property that is missing or unusable.
 */
static int
describe_node(
	const struct drv_fdt *fdt,
	uint32_t node,
	int dma_default_coherent,
	struct mp1_pcie_node *description)
{
	const uint8_t *value;
	uint32_t length;
	int error;

	/* Reads the registers of the root port and of the system. */
	error = describe_registers(fdt, node, description);
	if (error != 0)
		return error;

	/* Reads the 32-bit memory window the BARs go in. */
	error = describe_window(fdt, node, description);
	if (error != 0)
		return error;

	/* Reads the interrupt numbers of the messages and the pins. */
	error = describe_interrupts(fdt, node, description);
	if (error != 0)
		return error;

	/* Reads the address the devices write their messages to, two cells. */
	error = drv_fdt_property(fdt, node, "lumiere,msi-address", &value, &length);
	if (error != 0 || length < 8U)
		return ENXIO;
	description->msi_address = drv_fdt_cells_value(value, 0, 2U);

	/* Takes the DMA coherency the tree states, or the board's. */
	description->coherent = drv_fdt_dma_coherent(fdt, node, dma_default_coherent);

	/* Succeeded: the node says all the driver needs. */
	return 0;
}

/* Reads where the control registers, the configuration space and the system registers are. */
static int
describe_registers(
	const struct drv_fdt *fdt,
	uint32_t node,
	struct mp1_pcie_node *description)
{
	uint64_t size;
	uint32_t sysregs;
	unsigned index;
	int error;

	/* Finds the configuration space by its name, at least two buses of it. */
	error = drv_fdt_string_index(fdt, node, "reg-names", "config", &index);
	if (error != 0)
		return ENXIO;
	error = drv_fdt_reg(fdt, node, index, &description->config_address, &size);
	if (error != 0 || size < MP1_PCIE_CONFIG_SPAN)
		return ENXIO;

	/* Finds the control registers by their name. */
	error = drv_fdt_string_index(fdt, node, "reg-names", "csr", &index);
	if (error != 0)
		return ENXIO;
	error = drv_fdt_reg(fdt, node, index, &description->csr_address, &size);
	if (error != 0 || size < MP1_PCIE_CSR_SPAN)
		return ENXIO;

	/* Finds the system registers, whose status says whether the link is up. */
	error = drv_fdt_find_compatible(fdt, "lumiere,mp1-sysregs", DRV_FDT_NO_NODE, &sysregs);
	if (error != 0)
		return ENXIO;
	error = drv_fdt_reg(fdt, sysregs, 0, &description->sysregs_address, &size);
	if (error != 0 || size < MP1_SYSREGS_SPAN)
		return ENXIO;

	/* Succeeded: the three places are known. */
	return 0;
}

/* Reads the first 32-bit memory entry of the node's ranges. */
static int
describe_window(
	const struct drv_fdt *fdt,
	uint32_t node,
	struct mp1_pcie_node *description)
{
	const uint8_t *value;
	uint32_t length;
	uint32_t parent;
	uint32_t parent_cells;
	uint32_t size_cells;
	uint32_t entry_cells;
	uint32_t entry;
	uint32_t flags;
	uint32_t space;
	uint64_t parent_address;
	int error;

	/* Reads the ranges and the widths of the parent's addresses and the sizes. */
	error = drv_fdt_property(fdt, node, "ranges", &value, &length);
	if (error != 0)
		return ENXIO;
	error = drv_fdt_parent(fdt, node, &parent);
	if (error != 0)
		return ENXIO;
	parent_cells = drv_fdt_node_cells(fdt, parent, "#address-cells", 2U);
	size_cells = drv_fdt_node_cells(fdt, node, "#size-cells", 2U);
	if (parent_cells == 0 || parent_cells > 2U)
		return ENXIO;
	if (size_cells == 0 || size_cells > 2U)
		return ENXIO;

	/* Looks for the first entry of 32-bit memory space. */
	entry_cells = FDT_PCI_ADDRESS_CELLS + parent_cells + size_cells;
	for (entry = 0; (entry + 1U) * entry_cells * 4U <= length; entry++) {
		/* Skips any other space. */
		flags = (uint32_t)drv_fdt_cells_value(value, entry * entry_cells, 1U);
		space = (flags >> FDT_PCI_SPACE_SHIFT) & FDT_PCI_SPACE_MASK;
		if (space != FDT_PCI_SPACE_MEMORY32)
			continue;

		/* Decodes the bus address, the parent-bus address and the size. */
		description->window_pci_base = drv_fdt_cells_value(value, entry * entry_cells + FDT_PCI_ADDRESS_LOW_CELL, 2U);
		parent_address = drv_fdt_cells_value(value, entry * entry_cells + FDT_PCI_ADDRESS_CELLS, parent_cells);
		description->window_size = drv_fdt_cells_value(value, entry * entry_cells + FDT_PCI_ADDRESS_CELLS + parent_cells, size_cells);

		/* A window that 32-bit BARs cannot name is no use. */
		if (description->window_size == 0 ||
		    description->window_pci_base >= MP1_PCIE_32BIT_LIMIT ||
		    description->window_size > MP1_PCIE_32BIT_LIMIT - description->window_pci_base)
			return ENXIO;

		/* Moves the parent-bus address into the CPU's space. */
		error = drv_fdt_translate(fdt, node, parent_address, &description->window_cpu_base);
		if (error != 0)
			return ENXIO;

		/* Succeeded: the window is known. */
		return 0;
	}

	/* The node names no 32-bit memory window. */
	return ENXIO;
}

/* Reads the interrupt numbers the node names. */
static int
describe_interrupts(
	const struct drv_fdt *fdt,
	uint32_t node,
	struct mp1_pcie_node *description)
{
	const uint8_t *value;
	uint32_t length;
	unsigned index;
	int error;

	/* Reads the numbers, one cell each. */
	error = drv_fdt_property(fdt, node, "interrupts", &value, &length);
	if (error != 0)
		return ENXIO;

	/* Finds each message's number by its name. */
	for (index = 0; index < MP1_PCIE_MESSAGES; index++) {
		error = describe_interrupt(fdt, node, mp1_pcie_message_names[index], value, length, &description->message_irq[index]);
		if (error != 0)
			return error;
	}

	/* Finds each pin's number by its name. */
	for (index = 0; index < MP1_PCIE_PINS; index++) {
		error = describe_interrupt(fdt, node, mp1_pcie_pin_names[index], value, length, &description->pin_irq[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: every interrupt has a number. */
	return 0;
}

/* Reads the number of the interrupt that interrupt-names calls name. */
static int
describe_interrupt(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char *name,
	const uint8_t *value,
	uint32_t length,
	unsigned *irq)
{
	unsigned index;
	int error;

	/* Finds the name's place in the list. */
	error = drv_fdt_string_index(fdt, node, "interrupt-names", name, &index);
	if (error != 0)
		return ENXIO;

	/* Refuses a place past the numbers. */
	if (index >= length / 4U)
		return ENXIO;

	/* Takes the number at that place. */
	*irq = (unsigned)drv_fdt_cells_value(value, index, 1U);

	/* Succeeded: irq holds the number. */
	return 0;
}

/*
 * Waits up to a second for the system registers to show the link up.
 *
 * Before this succeeds nothing of the root port is touched, but for the
 * training state that report_no_link reads.
 */
static int
wait_link(
	struct mp1_pcie *host)
{
	volatile uint8_t *registers;
	void *mapped;
	uint32_t status;
	unsigned poll;
	int error;

	/* Maps the system registers, which are only read. */
	error = kern_device_map(host->node.sysregs_address, MP1_SYSREGS_SPAN, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0) {
		kern_logf("mp1-pcie: failed at system registers (%d)\n", error);
		return error;
	}
	registers = mapped;

	/* Looks every 10 ms until the link bit shows, for at most a second. */
	status = 0;
	for (poll = 0; poll <= MP1_PCIE_POLLS; poll++) {
		status = kern_mmio_read32(registers + MP1_SYSREGS_STATUS);
		if ((status & MP1_SYSREGS_STATUS_LINK) != 0)
			break;

		/* No wait follows the last look. */
		if (poll < MP1_PCIE_POLLS)
			kern_usleep_range(MP1_PCIE_POLL_US, MP1_PCIE_POLL_US);
	}

	/* Gives the mapping back; the answer is in status. */
	(void)kern_device_unmap(mapped, MP1_SYSREGS_SPAN);

	/* A link that stays down leaves the root port untouched. */
	if ((status & MP1_SYSREGS_STATUS_LINK) == 0) {
		report_no_link(host, status);
		return ENODEV;
	}

	/* Succeeded: the root port is there and its link is up. */
	return 0;
}

/*
 * Says in one line why there is no link, as far as the SoC can tell.
 *
 * status is the system registers' status word.
 */
static void
report_no_link(
	struct mp1_pcie *host,
	uint32_t status)
{
	uint32_t training;
	uint32_t furthest;
	unsigned look;
	int error;

	/* A SoC that does not say it has the root port may have it in an older build. */
	if ((status & MP1_SYSREGS_STATUS_PRESENT) == 0) {
		kern_logf("mp1-pcie: no link: no card, no reference clock, or a SoC without the root port\n");
		return;
	}

	/* The card's reset line is low: nothing beyond it can be told. */
	if ((status & MP1_SYSREGS_STATUS_RELEASED) == 0) {
		kern_logf("mp1-pcie: no link: PERST# is held low\n");
		return;
	}

	/* The block stays in reset for as long as its clock does not run. */
	if ((status & MP1_SYSREGS_STATUS_RUNNING) == 0) {
		kern_logf("mp1-pcie: no link: no reference clock\n");
		return;
	}

	/* The block answers now, so its training state can be read. */
	error = map_csr(host);
	if (error != 0)
		return;

	/* Keeps the furthest state of a tenth of a second, as the training starts over and over. */
	furthest = 0;
	for (look = 0; look < MP1_PCIE_TRAINING_LOOKS; look++) {
		training = (csr_read(host, MP1_PCIE_LINK_STATUS) >> MP1_PCIE_TRAINING_SHIFT) & MP1_PCIE_TRAINING_MASK;
		if (training > furthest)
			furthest = training;
		kern_usleep_range(MP1_PCIE_TRAINING_LOOK_US, MP1_PCIE_TRAINING_LOOK_US);
	}
	unmap_registers(host);

	/* The first two states only look for a receiver at the other end. */
	if (furthest <= MP1_PCIE_TRAINING_DETECT)
		kern_logf("mp1-pcie: no link: the reference clock runs, but no card is detected\n");
	else
		kern_logf("mp1-pcie: no link: a card is detected, but the training stops at state %02x\n", furthest);
}

/* Maps the control registers. */
static int
map_csr(
	struct mp1_pcie *host)
{
	void *mapped;
	int error;

	/* Maps the one page the registers lie in. */
	error = kern_device_map(host->node.csr_address, MP1_PCIE_CSR_SPAN, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0) {
		kern_logf("mp1-pcie: failed at control registers (%d)\n", error);
		return error;
	}
	host->csr = mapped;

	/* Succeeded: the registers are reachable. */
	return 0;
}

/* Maps the configuration space of the root port's bus and the one below. */
static int
map_config_space(
	struct mp1_pcie *host)
{
	void *mapped;
	int error;

	/* Maps the two buses' share of the window. */
	error = kern_device_map(host->node.config_address, MP1_PCIE_CONFIG_SPAN, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0) {
		kern_logf("mp1-pcie: failed at configuration space (%d)\n", error);
		return error;
	}
	host->config_space = mapped;

	/* Succeeded: the configuration space is reachable. */
	return 0;
}

/* Gives back the mappings of a start that found no root port or no device. */
static void
unmap_registers(
	struct mp1_pcie *host)
{
	/* Releases the configuration space, when it was mapped. */
	if (host->config_space != NULL) {
		(void)kern_device_unmap((void *)host->config_space, MP1_PCIE_CONFIG_SPAN);
		host->config_space = NULL;
	}

	/* Releases the control registers, when they were mapped. */
	if (host->csr != NULL) {
		(void)kern_device_unmap((void *)host->csr, MP1_PCIE_CSR_SPAN);
		host->csr = NULL;
	}
}

/*
 * Sets up the block: no message let through, what an earlier owner raised
 * cleared, the message address, the DMA window and the completion timeout.
 */
static void
configure_registers(
	struct mp1_pcie *host)
{
	uint32_t address_low;
	uint32_t address_high;

	/* Turns the message writes, the DMA and the configuration access on. */
	csr_write(host, MP1_PCIE_CONTROL, MP1_PCIE_CONTROL_RUN);

	/* Lets no message through until one is established, and drops the old ones. */
	csr_write(host, MP1_PCIE_MSI_ENABLE, 0);
	csr_write(host, MP1_PCIE_MSI_PENDING, (1U << MP1_PCIE_MESSAGES) - 1U);
	csr_write(host, MP1_PCIE_ERROR_STATUS, 0xffU);

	/* Sets the address the devices' messages are caught at. */
	address_low = (uint32_t)host->node.msi_address;
	address_high = (uint32_t)(host->node.msi_address >> 32);
	csr_write(host, MP1_PCIE_MSI_ADDRESS_LOW, address_low);
	csr_write(host, MP1_PCIE_MSI_ADDRESS_HIGH, address_high);

	/* Lets the devices' DMA reach DDR alone. */
	csr_write(host, MP1_PCIE_DMA_BASE_LOW, MP1_PCIE_DMA_BASE);
	csr_write(host, MP1_PCIE_DMA_BASE_HIGH, 0);
	csr_write(host, MP1_PCIE_DMA_LIMIT_LOW, MP1_PCIE_DMA_LIMIT);
	csr_write(host, MP1_PCIE_DMA_LIMIT_HIGH, 0);

	/* Gives a device time to answer, but less than the CPU's bus waits. */
	csr_write(host, MP1_PCIE_COMPLETION_TIMEOUT, MP1_PCIE_TIMEOUT_CYCLES);
}

/* Reads one control register of the block. */
static uint32_t
csr_read(
	const struct mp1_pcie *host,
	uint32_t offset)
{
	uint32_t value;

	/* Reads the 32-bit register. */
	value = kern_mmio_read32(host->csr + offset);

	/* Succeeded: the register's value. */
	return value;
}

/* Writes one control register of the block. */
static void
csr_write(
	struct mp1_pcie *host,
	uint32_t offset,
	uint32_t value)
{
	/* Writes the 32-bit register. */
	kern_mmio_write32(host->csr + offset, value);
}

/* Makes bus 1 the root port's secondary and subordinate bus. */
static void
number_buses(
	struct mp1_pcie *host)
{
	struct drv_pci_address address;
	uint32_t buses;

	/* Addresses the root port. */
	kern_memset(&address, 0, sizeof(address));
	address.bus = MP1_PCIE_ROOT_BUS;

	/* Writes the primary, secondary and subordinate numbers at once. */
	buses = (uint32_t)MP1_PCIE_ROOT_BUS;
	buses |= (uint32_t)MP1_PCIE_SECONDARY_BUS << 8;
	buses |= (uint32_t)MP1_PCIE_SECONDARY_BUS << 16;
	(void)host_config_write(host, &address, PCI_BRIDGE_BUSES, 4U, buses);
}

/*
 * Waits for device 0 on bus 1 to answer.
 *
 * The root port is told to report a device that is still starting as such,
 * so that it is told apart from an empty slot; the report is switched off
 * again before the PCI core reads anything.  Reports ENODEV when the second
 * passes without a device.
 */
static int
wait_endpoint(
	struct mp1_pcie *host)
{
	struct drv_pci_address root;
	struct drv_pci_address endpoint;
	uint32_t identity;
	uint32_t vendor;
	bool present;
	unsigned poll;

	/* Addresses the root port and the device below it. */
	kern_memset(&root, 0, sizeof(root));
	root.bus = MP1_PCIE_ROOT_BUS;
	kern_memset(&endpoint, 0, sizeof(endpoint));
	endpoint.bus = MP1_PCIE_SECONDARY_BUS;

	/* Gives the device its time after the link came up. */
	kern_usleep_range(MP1_PCIE_SETTLE_US, MP1_PCIE_SETTLE_US);

	/* Makes a device that is not ready yet read as vendor 0001h. */
	(void)host_config_write(host, &root, MP1_PCIE_ROOT_CONTROL, 2U, MP1_PCIE_ROOT_CONTROL_CRS);

	/* Reads the vendor ID every 10 ms until it is a real one, for at most a second. */
	present = false;
	for (poll = 0; poll < MP1_PCIE_POLLS; poll++) {
		identity = MP1_PCIE_ALL_ONES;
		(void)host_config_read(host, &endpoint, PCI_VENDOR_ID, 4U, &identity);
		vendor = identity & 0xffffU;

		/* A device that answers with a vendor of its own is there. */
		if (vendor != MP1_PCIE_VENDOR_NONE && vendor != MP1_PCIE_VENDOR_NOT_READY) {
			present = true;
			break;
		}

		/* Lets the device come on. */
		kern_usleep_range(MP1_PCIE_POLL_US, MP1_PCIE_POLL_US);
	}

	/* Puts the report back off. */
	(void)host_config_write(host, &root, MP1_PCIE_ROOT_CONTROL, 2U, 0);

	/* A device that never answered is not there. */
	if (!present)
		return ENODEV;

	/* Succeeded: device 0 answers on bus 1. */
	return 0;
}

/* Places the memory BARs of every function of the device on bus 1. */
static void
assign_resources(
	struct mp1_pcie *host)
{
	struct drv_pci_address address;
	bool multifunction;
	unsigned function;

	/* The BARs start at the window's base. */
	host->window_next = host->node.window_pci_base;

	/* Addresses the device below the root port. */
	kern_memset(&address, 0, sizeof(address));
	address.bus = MP1_PCIE_SECONDARY_BUS;

	/* Places the BARs of each function. */
	multifunction = false;
	for (function = 0; function < PCI_FUNCTIONS; function++) {
		/* Stops after function 0 unless the device has more. */
		if (function != 0 && !multifunction)
			break;

		/* Places the function's BARs. */
		address.function = (uint8_t)function;
		assign_function(host, &address, &multifunction);
	}
}

/*
 * Places the memory BARs of one function.
 *
 * The function's command register is cleared and left clear: whatever an
 * earlier kernel left it doing stops, and its driver enables what it uses.
 * multifunction reports, for function 0, whether the device has others.
 */
static void
assign_function(
	struct mp1_pcie *host,
	const struct drv_pci_address *address,
	bool *multifunction)
{
	uint32_t identity;
	uint32_t header;
	unsigned index;
	bool wide;

	/* Skips an absent function. */
	identity = MP1_PCIE_ALL_ONES;
	(void)host_config_read(host, address, PCI_VENDOR_ID, 4U, &identity);
	if ((identity & 0xffffU) == MP1_PCIE_VENDOR_NONE)
		return;

	/* Learns whether the device has more functions and what this one is. */
	header = 0xffU;
	(void)host_config_read(host, address, PCI_HEADER_TYPE, 1U, &header);
	if (address->function == 0 && (header & PCI_HEADER_MULTIFUNCTION) != 0)
		*multifunction = true;

	/* A bridge below the root port is a switch, which the driver does not number. */
	if ((header & PCI_HEADER_LAYOUT) != PCI_HEADER_ENDPOINT) {
		kern_logf("mp1-pcie: a PCI Express switch is not supported\n");
		return;
	}

	/* Stops the function decoding and doing DMA while its BARs are measured. */
	(void)host_config_write(host, address, PCI_COMMAND, 2U, 0);

	/* Places each BAR; a 64-bit BAR takes the next slot as its upper half. */
	for (index = 0; index < PCI_ENDPOINT_BARS; index++) {
		assign_bar(host, address, index, &wide);

		/* Skips the upper half of a 64-bit BAR. */
		if (wide)
			index++;
	}
}

/*
 * Measures one BAR and places it in the window, at a multiple of its size
 * and of a page.
 *
 * wide reports a 64-bit BAR, whose upper half is the next slot.  An I/O BAR
 * is left unassigned: there is no I/O window.  A BAR that does not fit what
 * is left of the window is set to 0 and left unassigned.
 */
static void
assign_bar(
	struct mp1_pcie *host,
	const struct drv_pci_address *address,
	unsigned index,
	bool *wide)
{
	uint32_t original;
	uint32_t low_mask;
	uint32_t high_mask;
	uint64_t mask;
	uint64_t size;
	uint64_t taken;
	uint64_t placed;
	uint64_t window_end;
	unsigned offset;

	/* Reads the BAR's kind; an I/O BAR is left alone. */
	offset = PCI_BAR0 + index * 4U;
	*wide = false;
	original = MP1_PCIE_ALL_ONES;
	(void)host_config_read(host, address, offset, 4U, &original);
	if ((original & PCI_BAR_IO) != 0)
		return;

	/* A 64-bit BAR in the last slot has no upper half and is sized as 32-bit. */
	if ((original & PCI_BAR_TYPE) == PCI_BAR_TYPE_64 && index + 1U < PCI_ENDPOINT_BARS)
		*wide = true;

	/* Measures the BAR by writing all-ones and reading back what sticks. */
	low_mask = 0;
	(void)host_config_write(host, address, offset, 4U, MP1_PCIE_ALL_ONES);
	(void)host_config_read(host, address, offset, 4U, &low_mask);
	high_mask = MP1_PCIE_ALL_ONES;
	if (*wide) {
		(void)host_config_write(host, address, offset + 4U, 4U, MP1_PCIE_ALL_ONES);
		(void)host_config_read(host, address, offset + 4U, 4U, &high_mask);
	}

	/* A BAR that keeps no address bits is not implemented. */
	if ((low_mask & PCI_BAR_MEMORY_MASK) == 0) {
		(void)host_config_write(host, address, offset, 4U, 0);
		if (*wide)
			(void)host_config_write(host, address, offset + 4U, 4U, 0);
		return;
	}

	/* Takes at least a page, at a multiple of what is taken. */
	mask = ((uint64_t)high_mask << 32) | (low_mask & PCI_BAR_MEMORY_MASK);
	size = ~mask + 1U;
	taken = size;
	if (taken < MP1_PCIE_BAR_GRANULE)
		taken = MP1_PCIE_BAR_GRANULE;
	placed = (host->window_next + taken - 1U) & ~(taken - 1U);
	window_end = host->node.window_pci_base + host->node.window_size;

	/* Leaves a BAR that does not fit at 0, not at the sizing value, and goes on. */
	if (size == 0 ||
	    placed < host->window_next ||
	    placed > window_end ||
	    taken > window_end - placed) {
		(void)host_config_write(host, address, offset, 4U, 0);
		if (*wide)
			(void)host_config_write(host, address, offset + 4U, 4U, 0);
		kern_logf("mp1-pcie: 01:00.%u BAR%u (%llu bytes) does not fit the window, left unassigned\n",
			  address->function,
			  index,
			  (unsigned long long)size);
		return;
	}

	/* Programs the address; the window lies below 4 GiB. */
	(void)host_config_write(host, address, offset, 4U, (uint32_t)placed);
	if (*wide)
		(void)host_config_write(host, address, offset + 4U, 4U, (uint32_t)(placed >> 32));

	/* Records the space as used. */
	host->window_next = placed + taken;

	/* Reports where the BAR went. */
	kern_logf("mp1-pcie: 01:00.%u BAR%u at %llx (%llu bytes)\n",
		  address->function,
		  index,
		  (unsigned long long)placed,
		  (unsigned long long)size);
}

/*
 * Lets the root port forward the assigned part of the window.
 *
 * The I/O and prefetchable windows stay closed (base above limit).  The root
 * port also becomes a bus master, so that devices below it reach memory.
 */
static void
configure_root_port(
	struct mp1_pcie *host)
{
	struct drv_pci_address address;
	uint32_t base;
	uint32_t limit;
	uint32_t memory;

	/* Addresses the root port. */
	kern_memset(&address, 0, sizeof(address));
	address.bus = MP1_PCIE_ROOT_BUS;

	/* Forwards the used megabytes of the window, or nothing if none was used. */
	memory = 0x0000fff0U;
	if (host->window_next != host->node.window_pci_base) {
		base = (uint32_t)(host->node.window_pci_base >> 16) & 0xfff0U;
		limit = (uint32_t)((host->window_next - 1U) >> 16) & 0xfff0U;
		memory = base | (limit << 16);
	}

	/* Programs the memory window. */
	(void)host_config_write(host, &address, PCI_BRIDGE_MEMORY, 4U, memory);

	/* Closes the prefetchable and I/O windows. */
	(void)host_config_write(host, &address, PCI_BRIDGE_PREFETCH, 4U, 0x0000fff0U);
	(void)host_config_write(host, &address, PCI_BRIDGE_PREFETCH_BASE_HI, 4U, 0);
	(void)host_config_write(host, &address, PCI_BRIDGE_PREFETCH_LIMIT_HI, 4U, 0);
	(void)host_config_write(host, &address, PCI_BRIDGE_IO_BASE, 1U, 0xf0U);
	(void)host_config_write(host, &address, PCI_BRIDGE_IO_LIMIT, 1U, 0);
	(void)host_config_write(host, &address, PCI_BRIDGE_IO_HI, 4U, 0);

	/* Enables forwarding of memory and of the devices' DMA. */
	(void)host_config_write(host, &address, PCI_COMMAND, 2U, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
}

/*
 * Takes the message interrupt lines, with no message let through, and sets
 * the pins' lines up for the PCI core.
 */
static int
install_messages(
	struct mp1_pcie *host)
{
	struct mp1_pcie_message *message;
	unsigned index;
	int irq;
	int error;

	/* Binds the handler of each message's line. */
	for (index = 0; index < MP1_PCIE_MESSAGES; index++) {
		/* Names the entry the handler serves. */
		message = &host->messages[index];
		message->vector = index;
		irq = (int)host->node.message_irq[index];

		/* Holds the line off while it is set to the level the block drives. */
		kern_irq_mask(irq);
		error = kern_irq_set_mode(irq, KERN_IRQ_TRIGGER_LEVEL, KERN_IRQ_POLARITY_HIGH);
		if (error != 0)
			return error;

		/* Binds the handler and lets the line through; no message is enabled. */
		error = kern_irq_register(irq, message_interrupt, message);
		if (error != 0)
			return error;
		kern_irq_unmask(irq);
	}

	/* Sets the pins' lines, which the PCI core binds and unmasks itself. */
	for (index = 0; index < MP1_PCIE_PINS; index++) {
		irq = (int)host->node.pin_irq[index];
		kern_irq_mask(irq);
		error = kern_irq_set_mode(irq, KERN_IRQ_TRIGGER_LEVEL, KERN_IRQ_POLARITY_HIGH);
		if (error != 0)
			return error;
	}

	/* Succeeded: the lines are the driver's. */
	return 0;
}

/* Creates the DMA device and the root bus, and enumerates the tree. */
static int
publish_bus(
	struct mp1_pcie *host)
{
	struct drv_dma_constraints constraints;
	int error;

	/* Keeps DMA below 4 GiB, with no translation between the bus and memory. */
	kern_memset(&constraints, 0, sizeof(constraints));
	constraints.address_bits = MP1_PCIE_DMA_ADDRESS_BITS;
	constraints.max_segment_size = MP1_PCIE_DMA_MAX_SEGMENT;
	constraints.segment_boundary = 0;
	constraints.coherent = host->node.coherent;
	error = drv_dma_device_create(&constraints, &host->dma);
	if (error != 0) {
		kern_logf("mp1-pcie: failed at DMA device (%d)\n", error);
		return error;
	}

	/* Brings the PCI core into service, unless something else already did. */
	error = drv_pci_init();
	if (error != 0 && error != EALREADY) {
		kern_logf("mp1-pcie: failed at PCI core (%d)\n", error);
		return error;
	}

	/* Registers the drivers, so that the enumeration binds the device. */
	register_drivers();

	/* Creates bus 0, whose only function is the root port. */
	error = drv_pci_bus_create_root(0, MP1_PCIE_ROOT_BUS, &mp1_pcie_bus_ops, host, host->dma, &host->root);
	if (error != 0) {
		kern_logf("mp1-pcie: failed at root bus (%d)\n", error);
		return error;
	}

	/* Enumerates the tree, which attaches the registered drivers. */
	error = drv_pci_bus_scan_tree(host->root);
	if (error != 0) {
		kern_logf("mp1-pcie: failed at enumeration (%d)\n", error);
		return error;
	}

	/* Succeeded: the PCI core owns the tree. */
	return 0;
}

/*
 * Registers the drivers the configuration selects behind the root port:
 * xHCI with its USB class drivers, and NVMe.
 */
static void
register_drivers(
	void)
{
#if CONFIG_DRIVER_PCI_XHCI || CONFIG_DRIVER_PCI_NVME
	int error;
#endif

#if CONFIG_DRIVER_PCI_XHCI
	/* Brings up the USB core. */
	error = drv_usb_init();
	if (error != 0) {
		kern_logf("usb: core initialization failed (%d)\n", error);
	} else {
		/* Registers bulk-only USB disks. */
#if CONFIG_DRIVER_USB_STORAGE
		error = drv_usb_storage_driver_register();
		if (error != 0)
			kern_logf("usb: storage registration failed (%d)\n", error);
#endif

		/* Registers the keyboard and mouse driver. */
#if CONFIG_DRIVER_USB_HID
		error = drv_usb_hid_driver_register();
		if (error != 0)
			kern_logf("usb: HID input driver registration failed (%d)\n", error);
#endif

		/* Registers the hub driver. */
#if CONFIG_DRIVER_USB_HUB
		error = drv_usb_hub_driver_register();
		if (error != 0)
			kern_logf("usb: hub driver registration failed (%d)\n", error);
#endif

		/* Registers the host controller driver. */
		error = drv_pci_xhci_driver_register();
		if (error != 0)
			kern_logf("usb: xHCI PCI driver registration failed (%d)\n", error);
	}
#endif

	/* Registers the NVMe controller driver. */
#if CONFIG_DRIVER_PCI_NVME
	error = drv_pci_nvme_driver_register();
	if (error != 0)
		kern_logf("nvme: PCI driver registration failed (%d)\n", error);
#endif
}

/* Logs the block's error counters when any of them is not zero. */
static void
report_errors(
	const struct mp1_pcie *host)
{
	uint32_t timeouts;
	uint32_t unsupported;
	uint32_t aborts;
	uint32_t out_of_range;
	uint32_t status;

	/* Reads the four counters. */
	timeouts = csr_read(host, MP1_PCIE_ERROR_TIMEOUTS);
	unsupported = csr_read(host, MP1_PCIE_ERROR_UNSUPPORTED);
	aborts = csr_read(host, MP1_PCIE_ERROR_ABORTS);
	out_of_range = csr_read(host, MP1_PCIE_ERROR_OUT_OF_RANGE);

	/* Says nothing while nothing went wrong. */
	if (timeouts == 0 &&
	    unsupported == 0 &&
	    aborts == 0 &&
	    out_of_range == 0)
		return;

	/* Reports the counts and which kinds of error happened. */
	status = csr_read(host, MP1_PCIE_ERROR_STATUS);
	kern_logf("mp1-pcie: errors: timeout %u, unsupported %u, abort %u, out of range %u, status %02x\n",
		  timeouts,
		  unsupported,
		  aborts,
		  out_of_range,
		  status);
}

/*
 * Finds a function's configuration register in the window.
 *
 * Bus 0 holds the root port alone and bus 1 its one device.  Reports ENODEV
 * for a function that cannot exist and EINVAL for a malformed access.
 */
static int
config_address(
	struct mp1_pcie *host,
	const struct drv_pci_address *address,
	unsigned offset,
	unsigned width,
	volatile uint8_t **target)
{
	uint64_t position;

	/* Requires a function address the bus can carry. */
	if (address == NULL)
		return EINVAL;
	if (address->device >= 32U || address->function >= PCI_FUNCTIONS)
		return EINVAL;

	/* Requires an aligned byte, halfword or word inside the function's space. */
	if (width != 1U && width != 2U && width != 4U)
		return EINVAL;
	if (offset >= MP1_PCIE_FUNCTION_SPACE || MP1_PCIE_FUNCTION_SPACE - offset < width)
		return EINVAL;
	if ((offset & (width - 1U)) != 0)
		return EINVAL;

	/* The root port is the only function on bus 0. */
	if (address->bus == MP1_PCIE_ROOT_BUS) {
		if (address->device != 0 || address->function != 0)
			return ENODEV;
	} else if (address->bus == MP1_PCIE_SECONDARY_BUS) {
		/* The link leads to device 0 only. */
		if (address->device != 0)
			return ENODEV;
	} else {
		/* No bus is numbered below the device. */
		return ENODEV;
	}

	/* Succeeded: the register's place in the window. */
	position = (uint64_t)address->bus << MP1_PCIE_BUS_SHIFT;
	position |= (uint64_t)address->device << MP1_PCIE_DEVICE_SHIFT;
	position |= (uint64_t)address->function << MP1_PCIE_FUNCTION_SHIFT;
	*target = host->config_space + position + offset;
	return 0;
}

/*
 * Reads a function's configuration space for the PCI core.
 *
 * The register is read as a whole 32-bit word and the part asked for is cut
 * out.  A function that cannot exist reads as all-ones, as an absent
 * function does on a real bus, and is not asked for on the link.
 */
static int
host_config_read(
	void *context,
	const struct drv_pci_address *address,
	unsigned offset,
	unsigned width,
	uint32_t *value)
{
	volatile uint8_t *target;
	uint32_t word;
	uint32_t mask;
	unsigned shift;
	int error;

	/* Refuses a malformed access. */
	if (value == NULL)
		return EINVAL;
	error = config_address(context, address, offset, width, &target);
	if (error == EINVAL)
		return EINVAL;

	/* The mask of the bytes asked for. */
	mask = MP1_PCIE_ALL_ONES;
	if (width != 4U)
		mask = (1U << (width * 8U)) - 1U;

	/* An impossible function reads as all-ones. */
	if (error != 0) {
		*value = mask;
		return 0;
	}

	/* Reads the word the register lies in and cuts the register out. */
	shift = (offset & 3U) * 8U;
	word = kern_mmio_read32(target - (offset & 3U));
	*value = (word >> shift) & mask;

	/* Succeeded: value holds the register. */
	return 0;
}

/*
 * Writes a function's configuration space for the PCI core.
 *
 * The write keeps its own width, so that the bytes beside it, some of which
 * clear when written with ones, are left alone.  A write to a function that
 * cannot exist is dropped.
 */
static int
host_config_write(
	void *context,
	const struct drv_pci_address *address,
	unsigned offset,
	unsigned width,
	uint32_t value)
{
	volatile uint8_t *target;
	int error;

	/* Refuses a malformed access and drops one no function would receive. */
	error = config_address(context, address, offset, width, &target);
	if (error == EINVAL)
		return EINVAL;
	if (error != 0)
		return 0;

	/* Writes the register at the access's own width. */
	if (width == 1U) {
		kern_mmio_write8(target, (uint8_t)value);
	} else if (width == 2U) {
		kern_mmio_write16(target, (uint16_t)value);
	} else {
		kern_mmio_write32(target, value);
	}

	/* Succeeded: the write reached the function. */
	return 0;
}

/*
 * Maps a memory BAR for its driver.
 *
 * The BAR's bus address lies in the window; the CPU reaches it at the same
 * offset from the window's CPU base.
 */
static int
host_map_bar(
	void *context,
	struct drv_pci_device *device,
	const struct drv_pci_bar *bar,
	unsigned flags,
	struct drv_pci_mapping *mapping)
{
	struct mp1_pcie *host;
	uint64_t offset;
	uint64_t cpu_address;
	void *address;
	int error;

	UNUSED_PARAMETER(device);
	UNUSED_PARAMETER(flags);

	/* Refuses an I/O BAR, an empty one and missing storage. */
	host = context;
	if (bar == NULL || mapping == NULL)
		return EINVAL;
	if (bar->type == DRV_PCI_BAR_IO ||
	    bar->type == DRV_PCI_BAR_NONE ||
	    bar->size == 0)
		return EINVAL;

	/* Refuses a BAR outside the window. */
	if (bar->bus_address < host->node.window_pci_base)
		return EINVAL;
	offset = bar->bus_address - host->node.window_pci_base;
	if (offset >= host->node.window_size)
		return EINVAL;
	if (bar->size > host->node.window_size - offset)
		return EINVAL;

	/* Maps the CPU side of the BAR as uncached device memory. */
	cpu_address = host->node.window_cpu_base + offset;
	error = kern_device_map(cpu_address, (size_t)bar->size, KERN_DEVICE_UNCACHED, &address);
	if (error != 0)
		return error;

	/* Describes the mapping; the first private word marks it as owned here. */
	mapping->address = address;
	mapping->physical_address = cpu_address;
	mapping->size = (size_t)bar->size;
	mapping->type = bar->type;
	mapping->private_data[0] = 1U;
	mapping->private_data[1] = 0;

	/* Succeeded: the driver reaches the BAR at address. */
	return 0;
}

/* Removes a BAR mapping made by host_map_bar(). */
static void
host_unmap_bar(
	void *context,
	struct drv_pci_mapping *mapping)
{
	UNUSED_PARAMETER(context);

	/* Ignores storage that holds no mapping of ours. */
	if (mapping == NULL || mapping->private_data[0] != 1U)
		return;

	/* Releases the window. */
	(void)kern_device_unmap(mapping->address, mapping->size);
	kern_memset(mapping, 0, sizeof(*mapping));
}

/*
 * Gives a device one MSI message, or its legacy interrupt.
 *
 * MSI is offered to a function with the capability; the message hooks then
 * give the vector.  A pin's vector is the interrupt controller's number of
 * its line: the one device sits at device 0 under the root port, so its pin
 * arrives unchanged.  MSI-X is not offered.
 */
static int
host_allocate_irqs(
	void *context,
	struct drv_pci_device *device,
	enum drv_pci_irq_type type,
	unsigned minimum,
	unsigned maximum,
	struct drv_pci_irq *irqs,
	unsigned *count)
{
	struct mp1_pcie *host;
	unsigned capability;
	uint8_t pin;
	int error;

	/* Refuses missing arguments and a request for more than one line. */
	host = context;
	if (device == NULL || irqs == NULL || count == NULL)
		return EINVAL;
	if (minimum != 1U || maximum < minimum)
		return ENOTSUP;

	/* Offers one MSI message to a function that has the capability. */
	if (type == DRV_PCI_IRQ_MSI) {
		error = drv_pci_device_find_capability(device, PCI_CAPABILITY_MSI, &capability);
		if (error != 0)
			return ENOTSUP;

		/* Succeeded: the core establishes the message through the hooks. */
		irqs[0].type = DRV_PCI_IRQ_MSI;
		irqs[0].index = 0;
		irqs[0].vector = 0;
		irqs[0].private_data[0] = capability;
		irqs[0].private_data[1] = 0;
		*count = 1U;
		return 0;
	}

	/* Offers no other kind but the legacy pins. */
	if (type != DRV_PCI_IRQ_INTX)
		return ENOTSUP;

	/* Reads which pin the function uses; zero means none. */
	error = drv_pci_device_config_read8(device, PCI_INTERRUPT_PIN, &pin);
	if (error != 0)
		return ENODEV;
	if (pin == 0 || pin > MP1_PCIE_PINS)
		return ENODEV;

	/* Succeeded: the device's line is the pin's line of the interrupt controller. */
	irqs[0].type = DRV_PCI_IRQ_INTX;
	irqs[0].index = 0;
	irqs[0].vector = host->node.pin_irq[pin - 1U];
	irqs[0].private_data[0] = 0;
	irqs[0].private_data[1] = 0;
	*count = 1U;
	return 0;
}

/* Releases interrupts from host_allocate_irqs(), which hold nothing. */
static void
host_free_irqs(
	void *context,
	struct drv_pci_device *device,
	struct drv_pci_irq *irqs,
	unsigned count)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(device);
	UNUSED_PARAMETER(irqs);
	UNUSED_PARAMETER(count);
}

/*
 * Takes a free message vector for a PCI core cookie.
 *
 * The function writes the vector as its data to the block's message address.
 * Called in thread context.  Reports ENOSPC when every vector is taken.
 */
static int
host_msi_establish(
	void *context,
	struct drv_pci_device *device,
	drv_pci_msi_run_t run,
	void *argument,
	unsigned *handle,
	uint64_t *address,
	uint32_t *data)
{
	struct mp1_pcie *host;
	struct mp1_pcie_message *message;
	unsigned long enabled;
	unsigned vector;

	UNUSED_PARAMETER(device);

	/* Refuses missing arguments. */
	host = context;
	if (run == NULL || handle == NULL || address == NULL || data == NULL)
		return EINVAL;

	/* Fills the first free entry, drops what the vector had pending and lets it through. */
	enabled = spin_lock_irqsave(&host->lock);

	for (vector = 0; vector < MP1_PCIE_MESSAGES; vector++) {
		message = &host->messages[vector];

		/* A vector no cookie owns and no interrupt still runs is free. */
		if (message->run == NULL && message->in_flight == 0)
			break;
	}
	if (vector < MP1_PCIE_MESSAGES) {
		message->run = run;
		message->argument = argument;
		csr_write(host, MP1_PCIE_MSI_PENDING, 1U << vector);
		host->enabled_messages |= 1U << vector;
		csr_write(host, MP1_PCIE_MSI_ENABLE, host->enabled_messages);
	}

	spin_unlock_irqrestore(&host->lock, enabled);

	/* Failed: every vector is taken. */
	if (vector == MP1_PCIE_MESSAGES)
		return ENOSPC;

	/* Succeeded: the vector is the handle and the data. */
	*handle = vector;
	*address = host->node.msi_address;
	*data = vector;
	return 0;
}

/*
 * Empties a message vector's entry and waits until no interrupt still runs
 * it.
 *
 * Called in thread context.  After one second of waiting the entry is put
 * back and EBUSY is reported.
 */
static int
host_msi_disestablish(
	void *context,
	unsigned handle)
{
	struct mp1_pcie *host;
	struct mp1_pcie_message *message;
	drv_pci_msi_run_t run;
	unsigned long enabled;
	unsigned in_flight;
	unsigned poll;
	void *argument;

	/* Refuses a vector the host does not have. */
	host = context;
	if (handle >= MP1_PCIE_MESSAGES)
		return EINVAL;

	/* Empties the entry and masks the vector, after checking it was given out. */
	enabled = spin_lock_irqsave(&host->lock);

	message = &host->messages[handle];
	run = message->run;
	argument = message->argument;
	if (run == NULL) {
		spin_unlock_irqrestore(&host->lock, enabled);
		return EINVAL;
	}
	message->run = NULL;
	message->argument = NULL;
	host->enabled_messages &= ~(1U << handle);
	csr_write(host, MP1_PCIE_MSI_ENABLE, host->enabled_messages);

	spin_unlock_irqrestore(&host->lock, enabled);

	/* Waits, a millisecond at a time, for the interrupts still inside run. */
	in_flight = 0;
	for (poll = 0; poll < MP1_PCIE_DRAIN_POLLS; poll++) {
		/* Reads how many interrupts still hold the vector. */
		enabled = spin_lock_irqsave(&host->lock);

		in_flight = message->in_flight;

		spin_unlock_irqrestore(&host->lock, enabled);

		/* Drained: no hart runs the vector and none will. */
		if (in_flight == 0)
			break;

		/* Lets the other hart finish. */
		kern_usleep_range(MP1_PCIE_DRAIN_POLL_US, MP1_PCIE_DRAIN_POLL_US);
	}

	/* Puts the entry back when an interrupt did not come back within the bound. */
	if (in_flight != 0) {
		enabled = spin_lock_irqsave(&host->lock);

		message->run = run;
		message->argument = argument;
		host->enabled_messages |= 1U << handle;
		csr_write(host, MP1_PCIE_MSI_ENABLE, host->enabled_messages);

		spin_unlock_irqrestore(&host->lock, enabled);

		/* Reports the vector whose interrupt did not come back. */
		kern_logf("mp1-pcie: MSI %u still running after a second\n", handle);
		return EBUSY;
	}

	/* Succeeded: the entry is free and no interrupt runs it. */
	return 0;
}

/*
 * Serves one interrupt of a message's line.
 *
 * The pending bit is cleared before the handler runs, so a message that
 * arrives while it runs sets the bit again and is served by the next look.
 * The interrupt is ended once, whatever it found.
 */
static void
message_interrupt(
	int irq,
	kern_irq_ack_t acknowledge,
	void *argument)
{
	struct mp1_pcie *host;
	struct mp1_pcie_message *message;
	drv_pci_msi_run_t run;
	unsigned long enabled;
	uint32_t status;
	uint32_t bit;
	unsigned pass;
	void *cookie;

	UNUSED_PARAMETER(irq);

	/* Takes the vector's entry the line was registered with. */
	host = &mp1_pcie_state;
	message = argument;
	bit = 1U << message->vector;

	/* Serves the vector while it shows pending and enabled. */
	for (pass = 0; pass < MP1_PCIE_MESSAGE_PASSES; pass++) {
		/* A block that no longer answers has nothing to serve. */
		status = csr_read(host, MP1_PCIE_MSI_STATUS);
		if (status == MP1_PCIE_ALL_ONES || (status & bit) == 0)
			break;

		/* Clears the pending bit before the handler looks for its work. */
		csr_write(host, MP1_PCIE_MSI_PENDING, bit);

		/* Takes the handler and counts this interrupt on it. */
		enabled = spin_lock_irqsave(&host->lock);

		run = message->run;
		cookie = message->argument;
		if (run != NULL)
			message->in_flight++;

		spin_unlock_irqrestore(&host->lock, enabled);

		/* An empty vector is not served. */
		if (run == NULL)
			continue;

		/* Runs the cookie's handler with the host lock released. */
		(void)run(cookie);

		/* Gives the vector back to a waiting removal. */
		enabled = spin_lock_irqsave(&host->lock);

		message->in_flight--;

		spin_unlock_irqrestore(&host->lock, enabled);
	}

	/* Ends the line's interrupt once. */
	kern_irq_send_eoi(acknowledge);
}
