/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the PCI Express root port driver of the Moonphaser SoC v1
 * (mp1) on a model of the system registers, the root port's control
 * registers, its own configuration header and one device below it.
 *
 * The system registers' status shows the link bit from the time the scenario
 * says.  The control registers keep what is written to them, the pending bits
 * clear when written with ones, and the status is the pending and enabled
 * bits.  The configuration space of bus 0 and bus 1 is a header with a
 * writable mask per byte; a device that is still starting answers its vendor
 * ID with 0001h while the root port's software visibility bit is set and with
 * all-ones otherwise.  The PCI core is replaced by fakes that record the
 * operations the driver gives it, and let a scenario call them.
 *
 * Every rule a driver must keep is watched in every scenario: no access of
 * the control registers, the configuration space or a window before the
 * status showed the link up, none of the configuration space or a window
 * before the controller's identifier was read and matched, no write of the
 * system registers, no access of a device other than 0 on bus 1, 32-bit
 * accesses only except configuration writes, no sleep and no nested lock
 * under the spinlock, lines bound only while masked, and level and high.
 *
 * Each scenario runs in its own process, since the driver is brought up once:
 *
 *   mp1-pcie-host-test list
 *   mp1-pcie-host-test SCENARIO
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONFIG_DRIVER_PCI_XHCI		1
#define CONFIG_DRIVER_PCI_NVME		1
#define CONFIG_DRIVER_USB_HUB		1
#define CONFIG_DRIVER_USB_HID		1
#define CONFIG_DRIVER_USB_STORAGE	1

#include DRIVER_SOURCE

/* The node's addresses, as the board's tree names them. */
#define SYSREGS_ADDRESS		0x10010000ULL
#define CSR_ADDRESS		0x10050000ULL
#define CONFIG_ADDRESS		0x30000000ULL
#define WINDOW_ADDRESS		0x40000000ULL
#define WINDOW_SIZE		0x20000000ULL
#define MSI_ADDRESS		0xfee00000ULL

/* The sizes the driver is to map. */
#define SYSREGS_MAP		0x1000U
#define CSR_MAP			0x1000U
#define ECAM_MAP		0x200000U
#define BAR_MAP			0x20000U

/* The interrupt controller's lines the model has. */
#define LINES			64

/* Where the device's MSI capability is. */
#define MSI_CAPABILITY_AT	0x50U

/* The options of the tree a scenario builds. */
struct tree_options {
	int node;
	int disabled;
	int without_msi_address;
	int first_message_irq;
	int first_pin_irq;
};

/* One function's configuration space and what of it can be written. */
struct config_function {
	int present;
	uint8_t space[4096];
	uint8_t writable[4096];
};

/* The fake windows. */
static uint8_t sysregs_window[SYSREGS_MAP];
static uint8_t csr_window[CSR_MAP];
static uint8_t ecam_window[ECAM_MAP];
static uint8_t bar_window[BAR_MAP];

/* The model's functions: the root port and up to two below it. */
static struct config_function root_port;
static struct config_function endpoint[2];

/* The control registers. */
static struct {
	uint32_t identifier;
	uint32_t link_status;
	uint32_t control;
	uint32_t msi_low;
	uint32_t msi_high;
	uint32_t enable;
	uint32_t pending;
	uint32_t timeout;
	uint32_t dma_base_low;
	uint32_t dma_base_high;
	uint32_t dma_limit_low;
	uint32_t dma_limit_high;
	uint32_t errors[4];
	uint32_t error_status;
	uint32_t pending_cleared;
	uint32_t status_cleared;
} csr;

/* The times, in microseconds, the link comes up and the device answers. */
static uint64_t now_us = 1000000;
static uint64_t link_at_us;
static uint64_t ready_after_link_us;
static int link_never;

/* What the model saw. */
static int link_seen;
static int identifier_checked;
static unsigned csr_accesses;
static unsigned ecam_accesses;
static unsigned bar_accesses;
static unsigned sysregs_reads;
static uint32_t sysregs_state;
static unsigned ecam_writes[5];
static unsigned command_at_first_sizing = 0xffffU;
static unsigned command_at_scan = 0xffffU;
static unsigned crs_visible_seen;
static int bar_writes;

/* The interrupt controller. */
static kern_irq_handler_t handlers[LINES];
static void *handler_arguments[LINES];
static int masked[LINES];
static int mode_set[LINES];
static unsigned eois;

/* The PCI core. */
static const struct drv_pci_bus_ops *bus_ops;
static void *bus_host;
static unsigned scans;
static unsigned registrations;
static unsigned registrations_at_scan;
static unsigned roots;
static unsigned usb_inits;
static unsigned probe_roots_calls;
static unsigned probe_namespaces_calls;
static unsigned hid_ready_calls;
static uint8_t interrupt_pin = 1;
static int device_has_msi = 1;
static void (*scan_hook)(void);
static void (*sleep_hook)(void);

/* The DMA device asked for. */
static unsigned dma_bits;
static size_t dma_segment;
static int dma_coherent = -1;

/* Locks, mappings and the log. */
static int spin_depth;
static unsigned sleeps;
static unsigned maps;
static unsigned unmaps;
static char log_text[65536];
static unsigned log_lines;

static unsigned violations;
static int failures;

static uint8_t blob[4096];
static uint8_t structure[2048];
static uint32_t structure_length;
static char strings[512];
static uint32_t strings_length;
static struct drv_fdt tree;

/* The fake objects the PCI core hands around. */
static uint32_t fake_device;
static uint32_t fake_bus;
static uint32_t fake_dma;

/* Prints one check's outcome and counts a failure. */
static void
check(
	int condition,
	const char *what)
{
	if (condition) {
		printf("PASS: %s\n", what);
	} else {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Records a broken rule; only the first few are written. */
static void
violation(
	const char *what)
{
	violations++;
	if (violations <= 8U)
		printf("FAIL: rule broken: %s\n", what);
	failures++;
}

/* The number of log lines that hold a text. */
static unsigned
logged(
	const char *text)
{
	const char *at;
	unsigned count;

	count = 0;
	at = log_text;
	while ((at = strstr(at, text)) != NULL) {
		count++;
		at += strlen(text);
	}
	return count;
}

/* ------------------------------------------------------------- the model */

static uint32_t
get32(
	const uint8_t *space,
	unsigned offset)
{
	return (uint32_t)space[offset] |
	       ((uint32_t)space[offset + 1] << 8) |
	       ((uint32_t)space[offset + 2] << 16) |
	       ((uint32_t)space[offset + 3] << 24);
}

static void
set32(
	uint8_t *space,
	unsigned offset,
	uint32_t value)
{
	space[offset] = (uint8_t)value;
	space[offset + 1] = (uint8_t)(value >> 8);
	space[offset + 2] = (uint8_t)(value >> 16);
	space[offset + 3] = (uint8_t)(value >> 24);
}

/* The root port's header: a bridge with its PCI Express capability. */
static void
build_root_port(
	void)
{
	memset(&root_port, 0, sizeof(root_port));
	root_port.present = 1;
	set32(root_port.space, 0x00, 0x913410eeU);
	set32(root_port.space, 0x08, 0x06040001U);
	root_port.space[0x0e] = 0x01;
	root_port.space[0x34] = 0x40;
	root_port.space[0x40] = 0x10;
	set32(root_port.writable, 0x04, 0x0000ffffU);
	set32(root_port.writable, 0x18, 0x00ffffffU);
	set32(root_port.writable, 0x1c, 0x0000f0f0U);
	set32(root_port.writable, 0x20, 0xfff0fff0U);
	set32(root_port.writable, 0x24, 0xfff0fff0U);
	set32(root_port.writable, 0x28, 0xffffffffU);
	set32(root_port.writable, 0x2c, 0xffffffffU);
	set32(root_port.writable, 0x30, 0xffffffffU);
	set32(root_port.writable, 0x5c, 0x0000001fU);
}

/* Gives a function a memory BAR of a size; 64-bit when wide. */
static void
add_bar(
	struct config_function *function,
	unsigned index,
	uint32_t size,
	int wide)
{
	unsigned offset;

	offset = 0x10U + index * 4U;
	set32(function->writable, offset, ~(size - 1U));
	set32(function->space, offset, wide ? 0x00000004U : 0U);
	if (wide)
		set32(function->writable, offset + 4U, 0xffffffffU);
}

/* The header of an xHCI controller with one 64-bit BAR of 64 KiB and MSI. */
static void
build_endpoint(
	struct config_function *function)
{
	memset(function, 0, sizeof(*function));
	function->present = 1;
	set32(function->space, 0x00, 0x00141912U);
	set32(function->space, 0x04, 0x00100000U);
	set32(function->space, 0x08, 0x0c033001U);
	function->space[0x34] = MSI_CAPABILITY_AT;
	function->space[MSI_CAPABILITY_AT] = 0x05;
	function->space[0x3d] = 1;
	set32(function->writable, 0x04, 0x0000ffffU);
	add_bar(function, 0, 0x10000U, 1);
}

static void
model_reset(
	void)
{
	memset(&csr, 0, sizeof(csr));
	csr.identifier = 0x4d500100U;
	csr.link_status = 1U | (2U << 8) | (2U << 12);
	csr.control = 0x0bU;
	csr.timeout = 0;
	csr.dma_base_low = 0xdeadbeefU;
	csr.dma_limit_low = 0x12345678U;
	build_root_port();
	build_endpoint(&endpoint[0]);
	memset(&endpoint[1], 0, sizeof(endpoint[1]));
	link_at_us = now_us;
}

static int
link_is_up(
	void)
{
	return !link_never && now_us >= link_at_us;
}

static int
endpoint_ready(
	void)
{
	return now_us >= link_at_us + ready_after_link_us;
}

/* The function an offset of the window names, or NULL. */
static struct config_function *
model_function(
	unsigned offset,
	unsigned *bus,
	unsigned *device,
	unsigned *function)
{
	*bus = offset >> 20;
	*device = (offset >> 15) & 31U;
	*function = (offset >> 12) & 7U;
	if (*bus == 0 && *device == 0 && *function == 0)
		return &root_port;
	if (*bus == 1U && *device == 0 && *function < 2U && endpoint[*function].present)
		return &endpoint[*function];
	return NULL;
}

static uint32_t
model_config_read(
	unsigned offset,
	unsigned width)
{
	struct config_function *target;
	unsigned bus;
	unsigned device;
	unsigned function;
	unsigned at;
	uint32_t value;
	unsigned index;

	at = offset & 4095U;
	target = model_function(offset, &bus, &device, &function);
	if (bus == 1U && device != 0)
		violation("an access of a device other than 0 on bus 1");
	if (target == NULL)
		return 0xffffffffU;
	if (bus == 1U && !endpoint_ready()) {
		if (at == 0 && (root_port.space[0x5c] & 0x10U) != 0)
			return 0xffff0001U;
		return 0xffffffffU;
	}
	value = 0;
	for (index = 0; index < width; index++)
		value |= (uint32_t)target->space[at + index] << (index * 8U);
	return value;
}

static void
model_config_write(
	unsigned offset,
	unsigned width,
	uint32_t value)
{
	struct config_function *target;
	unsigned bus;
	unsigned device;
	unsigned function;
	unsigned at;
	unsigned index;
	uint8_t byte;
	uint8_t writable;

	at = offset & 4095U;
	target = model_function(offset, &bus, &device, &function);
	if (bus == 1U && device != 0)
		violation("a write of a device other than 0 on bus 1");
	if (target == NULL || (bus == 1U && !endpoint_ready()))
		return;
	if (bus == 1U && at >= 0x10U && at < 0x28U) {
		bar_writes++;
		if (value == 0xffffffffU && command_at_first_sizing == 0xffffU)
			command_at_first_sizing = get32(target->space, 4) & 0xffffU;
	}
	if (bus == 0 && at == 0x5cU && (value & 0x10U) != 0)
		crs_visible_seen++;
	for (index = 0; index < width; index++) {
		byte = (uint8_t)(value >> (index * 8U));
		writable = target->writable[at + index];
		target->space[at + index] = (uint8_t)((target->space[at + index] & ~writable) | (byte & writable));
	}
}

static uint32_t
model_csr_read(
	unsigned offset)
{
	switch (offset) {
	case 0x000:
		if ((csr.identifier >> 8) == 0x4d5001U)
			identifier_checked = 1;
		return csr.identifier;
	case 0x004:
		return csr.link_status;
	case 0x008:
		return csr.control;
	case 0x010:
		return csr.msi_low;
	case 0x014:
		return csr.msi_high;
	case 0x018:
		return csr.enable;
	case 0x01c:
		return csr.pending;
	case 0x020:
		return csr.pending & csr.enable;
	case 0x040:
		return csr.errors[0];
	case 0x044:
		return csr.errors[1];
	case 0x048:
		return csr.errors[2];
	case 0x04c:
		return csr.errors[3];
	case 0x050:
		return csr.error_status;
	default:
		violation("a read of a control register the driver does not use");
		return 0;
	}
}

static void
model_csr_write(
	unsigned offset,
	uint32_t value)
{
	switch (offset) {
	case 0x008:
		csr.control = value;
		break;
	case 0x010:
		csr.msi_low = value;
		break;
	case 0x014:
		csr.msi_high = value;
		break;
	case 0x018:
		csr.enable = value & 0xffU;
		break;
	case 0x01c:
		csr.pending &= ~value;
		csr.pending_cleared |= value;
		break;
	case 0x028:
		csr.timeout = value;
		break;
	case 0x02c:
		csr.dma_base_low = value;
		break;
	case 0x030:
		csr.dma_base_high = value;
		break;
	case 0x034:
		csr.dma_limit_low = value;
		break;
	case 0x038:
		csr.dma_limit_high = value;
		break;
	case 0x050:
		csr.error_status &= ~value;
		csr.status_cleared |= value;
		break;
	default:
		violation("a write of a read-only or unused control register");
		break;
	}
}

/* ------------------------------------------------------------- the kernel */

static uint32_t
model_read(
	const volatile void *address,
	unsigned width)
{
	const uint8_t *at;
	uint32_t status;

	at = (const uint8_t *)address;
	if (at >= sysregs_window && at < sysregs_window + SYSREGS_MAP) {
		if (width != 4U || at - sysregs_window != 8)
			violation("a system register read other than the status word");
		sysregs_reads++;
		status = 1U | 2U | sysregs_state;
		if (link_is_up()) {
			status |= 0x40U;
			link_seen = 1;
		}
		return status;
	}
	if (at >= csr_window && at < csr_window + CSR_MAP) {
		csr_accesses++;
		if (!link_seen)
			violation("a control register read before the link showed up");
		if (width != 4U)
			violation("a control register read that is not 32 bits");
		return model_csr_read((unsigned)(at - csr_window));
	}
	if (at >= ecam_window && at < ecam_window + ECAM_MAP) {
		ecam_accesses++;
		if (!link_seen || !identifier_checked)
			violation("a configuration read before the root port was checked");
		if (width != 4U)
			violation("a configuration read that is not 32 bits");
		return model_config_read((unsigned)(at - ecam_window), width);
	}
	if (at >= bar_window && at < bar_window + BAR_MAP) {
		bar_accesses++;
		if (!link_seen || !identifier_checked)
			violation("a window access before the root port was checked");
		return 0;
	}
	violation("a read outside every mapping");
	return 0xffffffffU;
}

static void
model_write(
	volatile void *address,
	unsigned width,
	uint32_t value)
{
	uint8_t *at;

	at = (uint8_t *)address;
	if (at >= sysregs_window && at < sysregs_window + SYSREGS_MAP) {
		violation("a write of the system registers");
		return;
	}
	if (at >= csr_window && at < csr_window + CSR_MAP) {
		csr_accesses++;
		if (!link_seen || !identifier_checked)
			violation("a control register write before the root port was checked");
		if (width != 4U)
			violation("a control register write that is not 32 bits");
		model_csr_write((unsigned)(at - csr_window), value);
		return;
	}
	if (at >= ecam_window && at < ecam_window + ECAM_MAP) {
		ecam_accesses++;
		if (!link_seen || !identifier_checked)
			violation("a configuration write before the root port was checked");
		ecam_writes[width]++;
		if (((uintptr_t)(at - ecam_window) & (width - 1U)) != 0)
			violation("a configuration write that is not aligned");
		model_config_write((unsigned)(at - ecam_window), width, value);
		return;
	}
	violation("a write outside every mapping");
}

uint8_t
kern_mmio_read8(
	const volatile void *address)
{
	return (uint8_t)model_read(address, 1U);
}

uint16_t
kern_mmio_read16(
	const volatile void *address)
{
	return (uint16_t)model_read(address, 2U);
}

uint32_t
kern_mmio_read32(
	const volatile void *address)
{
	return model_read(address, 4U);
}

void
kern_mmio_write8(
	volatile void *address,
	uint8_t value)
{
	model_write(address, 1U, value);
}

void
kern_mmio_write16(
	volatile void *address,
	uint16_t value)
{
	model_write(address, 2U, value);
}

void
kern_mmio_write32(
	volatile void *address,
	uint32_t value)
{
	model_write(address, 4U, value);
}

int
kern_device_map(
	uint64_t address,
	size_t size,
	unsigned attributes,
	void **mapped)
{
	if (attributes != KERN_DEVICE_UNCACHED)
		violation("a mapping that is not uncached");
	maps++;
	if (address == SYSREGS_ADDRESS && size == SYSREGS_MAP) {
		*mapped = sysregs_window;
		return 0;
	}
	if (address == CSR_ADDRESS && size == CSR_MAP) {
		*mapped = csr_window;
		return 0;
	}
	if (address == CONFIG_ADDRESS && size == ECAM_MAP) {
		*mapped = ecam_window;
		return 0;
	}
	if (address >= WINDOW_ADDRESS && address + size <= WINDOW_ADDRESS + WINDOW_SIZE && size <= BAR_MAP) {
		*mapped = bar_window;
		return 0;
	}
	violation("a mapping the node does not describe");
	return EINVAL;
}

int
kern_device_unmap(
	void *mapped,
	size_t size)
{
	(void)size;
	if (mapped != (void *)sysregs_window && mapped != (void *)csr_window &&
	    mapped != (void *)ecam_window && mapped != (void *)bar_window)
		violation("an unmapping of what was not mapped");
	unmaps++;
	return 0;
}

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	if (spin_depth != 0)
		violation("the spinlock taken twice");
	spin_depth++;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
	if (spin_depth != 1)
		violation("a free spinlock released");
	spin_depth--;
}

void
kern_usleep_range(
	unsigned min_us,
	unsigned max_us)
{
	(void)max_us;
	if (spin_depth != 0)
		violation("a sleep under a spinlock");
	sleeps++;
	now_us += min_us;
	if (sleep_hook != NULL)
		sleep_hook();
}

void
kern_logf(
	const char *format,
	...)
{
	char line[512];
	va_list arguments;

	log_lines++;
	va_start(arguments, format);
	vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	printf("  log: %s", line);
	if (strlen(log_text) + strlen(line) < sizeof(log_text))
		strcat(log_text, line);
}

void
kern_irq_mask(
	int irq)
{
	masked[irq] = 1;
}

void
kern_irq_unmask(
	int irq)
{
	masked[irq] = 0;
}

int
kern_irq_set_mode(
	int irq,
	unsigned trigger,
	unsigned polarity)
{
	if (trigger != KERN_IRQ_TRIGGER_LEVEL || polarity != KERN_IRQ_POLARITY_HIGH)
		violation("an interrupt mode that is not level and high");
	mode_set[irq] = 1;
	return 0;
}

/* A line's name is only for listing, so there is nothing to record. */
void
kern_irq_name(
	int irq,
	kern_irq_handler_t function,
	void *argument,
	const char *name)
{
	(void)irq;
	(void)function;
	(void)argument;
	(void)name;
}

int
kern_irq_register(
	int irq,
	kern_irq_handler_t function,
	void *argument)
{
	if (!masked[irq] || !mode_set[irq])
		violation("a handler bound to an unmasked line or one without its mode");
	handlers[irq] = function;
	handler_arguments[irq] = argument;
	return 0;
}

void
kern_irq_send_eoi(
	kern_irq_ack_t acknowledge)
{
	(void)acknowledge;
	eois++;
}

int
drv_dma_device_create(
	const struct drv_dma_constraints *constraints,
	struct drv_dma_device **result)
{
	dma_bits = constraints->address_bits;
	dma_segment = constraints->max_segment_size;
	dma_coherent = constraints->coherent;
	*result = (struct drv_dma_device *)&fake_dma;
	return 0;
}

/* ----------------------------------------------------------- the PCI core */

int
drv_pci_init(
	void)
{
	return EALREADY;
}

int
drv_pci_bus_create_root(
	uint16_t segment,
	uint8_t number,
	const struct drv_pci_bus_ops *ops,
	void *host,
	struct drv_dma_device *dma,
	struct drv_pci_bus **result)
{
	if (segment != 0 || number != 0 || dma != (struct drv_dma_device *)&fake_dma)
		violation("a root bus of the wrong number or DMA device");
	bus_ops = ops;
	bus_host = host;
	roots++;
	*result = (struct drv_pci_bus *)&fake_bus;
	return 0;
}

int
drv_pci_bus_scan_tree(
	struct drv_pci_bus *bus)
{
	(void)bus;
	scans++;
	registrations_at_scan = registrations;
	command_at_scan = get32(endpoint[0].space, 4) & 0xffffU;
	if (scan_hook != NULL)
		scan_hook();
	return 0;
}

int
drv_pci_device_find_capability(
	struct drv_pci_device *device,
	uint8_t id,
	unsigned *result)
{
	(void)device;
	if (id != 0x05U || !device_has_msi)
		return ENOENT;
	*result = MSI_CAPABILITY_AT;
	return 0;
}

int
drv_pci_device_config_read8(
	struct drv_pci_device *device,
	unsigned offset,
	uint8_t *value)
{
	(void)device;
	if (offset != 0x3dU)
		violation("a read of another register than the interrupt pin");
	*value = interrupt_pin;
	return 0;
}

int
drv_usb_init(
	void)
{
	usb_inits++;
	registrations++;
	return 0;
}

int
drv_usb_storage_driver_register(
	void)
{
	registrations++;
	return 0;
}

int
drv_usb_hid_driver_register(
	void)
{
	registrations++;
	return 0;
}

int
drv_usb_hub_driver_register(
	void)
{
	registrations++;
	return 0;
}

int
drv_pci_xhci_driver_register(
	void)
{
	registrations++;
	return 0;
}

int
drv_pci_nvme_driver_register(
	void)
{
	registrations++;
	return 0;
}

void
drv_pci_xhci_probe_roots(
	void)
{
	probe_roots_calls++;
}

void
drv_pci_nvme_probe_namespaces(
	void)
{
	probe_namespaces_calls++;
}

void
drv_usb_hid_input_ready(
	void)
{
	hid_ready_calls++;
}

/* ----------------------------------------------------------- device tree */

static void
put_be32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

static void
token(
	uint32_t value)
{
	put_be32(structure + structure_length, value);
	structure_length += 4U;
}

static void
bytes_padded(
	const void *data,
	uint32_t length)
{
	memcpy(structure + structure_length, data, length);
	structure_length += length;
	while ((structure_length & 3U) != 0)
		structure[structure_length++] = 0;
}

static void
begin_node(
	const char *name)
{
	token(1U);
	bytes_padded(name, (uint32_t)strlen(name) + 1U);
}

static void
end_node(
	void)
{
	token(2U);
}

static void
property(
	const char *name,
	const void *data,
	uint32_t length)
{
	uint32_t offset;

	offset = strings_length;
	strcpy(strings + strings_length, name);
	strings_length += (uint32_t)strlen(name) + 1U;
	token(3U);
	token(length);
	token(offset);
	bytes_padded(data, length);
}

static void
cells(
	const char *name,
	const uint32_t *values,
	unsigned count)
{
	uint8_t data[128];
	unsigned index;

	for (index = 0; index < count; index++)
		put_be32(data + index * 4U, values[index]);
	property(name, data, count * 4U);
}

static void
cell(
	const char *name,
	uint32_t value)
{
	cells(name, &value, 1U);
}

static void
build_tree(
	const struct tree_options *options)
{
	static const char names[] =
		"msi0\0msi1\0msi2\0msi3\0msi4\0msi5\0msi6\0msi7\0inta\0intb\0intc\0intd";
	uint32_t reg[8];
	uint32_t ranges[14];
	uint32_t interrupts[12];
	uint32_t msi[2];
	uint32_t total;
	uint32_t structure_offset;
	uint32_t strings_offset;
	unsigned index;
	int error;

	structure_length = 0;
	strings_length = 0;
	begin_node("");
	cell("#address-cells", 2U);
	cell("#size-cells", 2U);
	begin_node("soc");
	cell("#address-cells", 2U);
	cell("#size-cells", 2U);
	property("ranges", "", 0);
	property("dma-noncoherent", "", 0);
	begin_node("system-controller@10010000");
	property("compatible", "lumiere,mp1-sysregs\0syscon", 27U);
	reg[0] = 0;
	reg[1] = (uint32_t)SYSREGS_ADDRESS;
	reg[2] = 0;
	reg[3] = 0x10000U;
	cells("reg", reg, 4U);
	end_node();
	if (options->node) {
		begin_node("pcie@30000000");
		property("compatible", "lumiere,mp1-pcie", 17U);
		cell("#address-cells", 3U);
		cell("#size-cells", 2U);
		reg[0] = 0;
		reg[1] = (uint32_t)CONFIG_ADDRESS;
		reg[2] = 0;
		reg[3] = 0x10000000U;
		reg[4] = 0;
		reg[5] = (uint32_t)CSR_ADDRESS;
		reg[6] = 0;
		reg[7] = 0x10000U;
		cells("reg", reg, 8U);
		property("reg-names", "config\0csr", 11U);
		ranges[0] = 0x02000000U;
		ranges[1] = 0;
		ranges[2] = (uint32_t)WINDOW_ADDRESS;
		ranges[3] = 0;
		ranges[4] = (uint32_t)WINDOW_ADDRESS;
		ranges[5] = 0;
		ranges[6] = (uint32_t)WINDOW_SIZE;
		ranges[7] = 0x43000000U;
		ranges[8] = 4U;
		ranges[9] = 0;
		ranges[10] = 4U;
		ranges[11] = 0;
		ranges[12] = 4U;
		ranges[13] = 0;
		cells("ranges", ranges, 14U);
		for (index = 0; index < 8U; index++)
			interrupts[index] = (uint32_t)options->first_message_irq + index;
		for (index = 0; index < 4U; index++)
			interrupts[8U + index] = (uint32_t)options->first_pin_irq + index;
		cells("interrupts", interrupts, 12U);
		property("interrupt-names", names, (uint32_t)sizeof(names));
		msi[0] = 0;
		msi[1] = (uint32_t)MSI_ADDRESS;
		if (!options->without_msi_address)
			cells("lumiere,msi-address", msi, 2U);
		if (options->disabled)
			property("status", "disabled", 9U);
		else
			property("status", "okay", 5U);
		end_node();
	}
	end_node();
	end_node();
	token(9U);

	structure_offset = 40U + 16U;
	strings_offset = structure_offset + structure_length;
	total = strings_offset + strings_length;
	memset(blob, 0, sizeof(blob));
	put_be32(blob + 0, 0xd00dfeedU);
	put_be32(blob + 4, total);
	put_be32(blob + 8, structure_offset);
	put_be32(blob + 12, strings_offset);
	put_be32(blob + 16, 40U);
	put_be32(blob + 20, 17U);
	put_be32(blob + 24, 16U);
	put_be32(blob + 32, strings_length);
	put_be32(blob + 36, structure_length);
	memcpy(blob + structure_offset, structure, structure_length);
	memcpy(blob + strings_offset, strings, strings_length);
	error = drv_fdt_open(&tree, blob, total);
	if (error != 0) {
		printf("FAIL: the test's tree is bad (%d)\n", error);
		exit(1);
	}
}

/* The board's tree: enabled, not coherent, the SoC's interrupt numbers. */
static struct tree_options
board_tree(
	void)
{
	struct tree_options options;

	memset(&options, 0, sizeof(options));
	options.node = 1;
	options.first_message_irq = 8;
	options.first_pin_irq = 16;
	return options;
}

static int
init_tree(
	const struct tree_options *options)
{
	build_tree(options);
	return drv_mp1_pcie_init(&tree, 0);
}

static int
init_board(
	void)
{
	struct tree_options options;

	options = board_tree();
	return init_tree(&options);
}

/* ------------------------------------------------------------- helpers */

static uint32_t
root_config(
	unsigned offset)
{
	return get32(root_port.space, offset);
}

static uint32_t
device_config(
	unsigned function,
	unsigned offset)
{
	return get32(endpoint[function].space, offset);
}

static struct drv_pci_device *
a_device(
	void)
{
	return (struct drv_pci_device *)&fake_device;
}

/* Raises a message's line as the model has it pending. */
static void
raise_message(
	unsigned vector)
{
	int line;

	line = 8 + (int)vector;
	csr.pending |= 1U << vector;
	if (handlers[line] == NULL) {
		violation("a line with no handler raised");
		return;
	}
	handlers[line](line, 1, handler_arguments[line]);
}

/* ------------------------------------------------------------ scenarios */

static void
scenario_node_none(
	void)
{
	struct tree_options options;
	int error;

	options = board_tree();
	options.node = 0;
	error = init_tree(&options);
	check(error == ENOENT, "a tree without the node reports ENOENT");
	check(csr_accesses == 0 && ecam_accesses == 0 && sysregs_reads == 0 && maps == 0, "nothing is touched");
	check(log_lines == 0, "nothing is logged");
	drv_mp1_pcie_refresh();
	drv_mp1_pcie_input_ready();
	check(probe_roots_calls == 0 && hid_ready_calls == 0, "refresh and input_ready do nothing");
	check(drv_mp1_pcie_init(&tree, 0) == EALREADY, "a second call reports EALREADY");
}

static void
scenario_node_disabled(
	void)
{
	struct tree_options options;
	int error;

	options = board_tree();
	options.disabled = 1;
	error = init_tree(&options);
	check(error == ENOENT, "a disabled node reports ENOENT");
	check(csr_accesses == 0 && ecam_accesses == 0 && sysregs_reads == 0 && maps == 0, "nothing is touched");
	check(log_lines == 0, "nothing is logged");
}

static void
scenario_node_incomplete(
	void)
{
	struct tree_options options;
	int error;

	options = board_tree();
	options.without_msi_address = 1;
	error = init_tree(&options);
	check(error == ENXIO, "a node without the message address reports ENXIO");
	check(logged("the device tree's node is incomplete") == 1U, "one line says the node is incomplete");
	check(maps == 0, "nothing is mapped");
}

static void
scenario_no_link(
	void)
{
	uint64_t began;
	int error;

	link_never = 1;
	began = now_us;
	error = init_board();
	check(error == ENODEV, "a link that stays down reports ENODEV");
	check(now_us - began >= 1000000U && now_us - began < 1100000U, "the wait is one second");
	check(logged("mp1-pcie: no link") == 1U && log_lines == 1U, "one line says there is no link");
	check(csr_accesses == 0 && ecam_accesses == 0 && bar_accesses == 0, "nothing of the root port is touched");
	check(maps == 1U && unmaps == 1U, "only the system registers were mapped, and given back");
}

static void
no_link_with(
	uint32_t state,
	const char *text)
{
	int error;

	link_never = 1;
	sysregs_state = state;
	error = init_board();
	check(error == ENODEV, "a link that stays down reports ENODEV");
	check(logged(text) == 1U && log_lines == 1U, "one line says why");
	check(csr_accesses == 0 && ecam_accesses == 0 && bar_accesses == 0, "nothing of the root port is touched");
	check(maps == unmaps, "every mapping was given back");
}

static void
scenario_no_link_reset(
	void)
{
	no_link_with(0x100U, "mp1-pcie: no link: PERST# is held low");
}

static void
scenario_no_link_clock(
	void)
{
	no_link_with(0x300U, "mp1-pcie: no link: no reference clock");
}

static void
scenario_no_link_card(
	void)
{
	no_link_with(0x700U | (1U << 11), "mp1-pcie: no link: the reference clock runs, but no card is detected");
}

static void
scenario_no_link_training(
	void)
{
	no_link_with(0x700U | (4U << 11), "mp1-pcie: no link: a card is detected, but the training stops at state 04");
}

static void
scenario_csr_ones(
	void)
{
	int error;

	csr.identifier = 0xffffffffU;
	error = init_board();
	check(error == ENODEV, "registers that answer all-ones report ENODEV");
	check(logged("no root port (id ffffffff)") == 1U, "the identifier is logged");
	check(ecam_accesses == 0, "the configuration space is not touched");
	check(maps == 2U && unmaps == 2U, "the system and control registers were mapped, and given back");
}

static void
scenario_boot(
	void)
{
	unsigned index;
	int lines_ok;
	int error;

	link_at_us = now_us + 300000U;
	ready_after_link_us = 300000U;
	error = init_board();
	check(error == 0, "a boot with a late link and a late device succeeds");
	check(logged("link up, Gen3 x4") == 1U, "the link's speed and width are logged");
	check(csr.control == 0x10bU, "RP_CTRL is 0x10B");
	check(csr.enable == 0, "no message is enabled");
	check((csr.pending_cleared & 0xffU) == 0xffU && (csr.status_cleared & 0xffU) == 0xffU, "old pending and error bits are cleared");
	check(csr.msi_low == 0xfee00000U && csr.msi_high == 0, "the message address is the node's");
	check(csr.dma_base_low == 0x80000000U && csr.dma_base_high == 0, "the DMA window starts at DDR");
	check(csr.dma_limit_low == 0xbfffffffU && csr.dma_limit_high == 0, "the DMA window ends with 1 GiB");
	check(csr.timeout == 125000U, "the completion timeout is 125000 cycles");
	check((root_config(0x18) & 0x00ffffffU) == 0x00010100U, "bus 1 is the secondary and subordinate bus");
	check(device_config(0, 0x10) == (0x40000000U | 0x4U), "BAR0 is at the window's base, 64-bit");
	check(device_config(0, 0x14) == 0, "the BAR's upper half is 0");
	check(root_config(0x20) == 0x40004000U, "the root port forwards the used megabyte");
	check(root_config(0x24) == 0x0000fff0U, "the prefetchable window is closed");
	check(root_config(0x28) == 0 && root_config(0x2c) == 0 && root_config(0x30) == 0, "the upper halves are 0");
	check((root_config(0x1c) & 0xffffU) == 0x00f0U, "the I/O window is closed");
	check((root_config(0x04) & 0xffffU) == 0x0006U, "the root port forwards memory and DMA");
	check((root_config(0x5c) & 0xffffU) == 0 && crs_visible_seen == 1U, "CRS was made visible and put back off");
	check(command_at_scan == 0, "the device's command is left 0");
	check(registrations_at_scan == 6U && scans == 1U && roots == 1U, "the drivers are registered before the scan");
	check(dma_bits == 32U && dma_segment == 16U * 1024U * 1024U && dma_coherent == 0, "the DMA device is 32-bit, 16 MiB, not coherent");

	lines_ok = 1;
	for (index = 8; index < 16; index++) {
		if (handlers[index] == NULL || masked[index])
			lines_ok = 0;
	}
	check(lines_ok, "the eight message lines are bound and unmasked");
	lines_ok = 1;
	for (index = 16; index < 20; index++) {
		if (handlers[index] != NULL || !masked[index] || !mode_set[index])
			lines_ok = 0;
	}
	check(lines_ok, "the four pin lines are masked, set up and not bound");
	check(bus_ops->intx_establish == NULL && bus_ops->intx_disestablish == NULL &&
	      bus_ops->intx_mask == NULL && bus_ops->intx_unmask == NULL, "no pin hooks are given");
	check(bus_ops->config_space_size == 4096U, "the configuration space is 4 KiB");

	drv_mp1_pcie_refresh();
	check(probe_roots_calls == 1U && probe_namespaces_calls == 1U, "refresh probes the USB ports and NVMe");
	drv_mp1_pcie_input_ready();
	check(hid_ready_calls == 1U, "input_ready starts the keyboards");
	check(logged("errors:") == 0, "no error is reported");
	check(drv_mp1_pcie_init(&tree, 0) == EALREADY, "a second call reports EALREADY");
}

static void
scenario_no_device(
	void)
{
	int error;

	endpoint[0].present = 0;
	error = init_board();
	check(error == ENODEV, "a link with no device reports ENODEV");
	check(logged("the link is up but no device answers") == 1U, "one line says no device answers");
	check(maps == unmaps && scans == 0 && roots == 0, "the mappings are given back and no bus is made");
	check((root_config(0x5c) & 0xffffU) == 0, "CRS visibility is put back off");
}

static void
scenario_not_ready(
	void)
{
	int error;

	ready_after_link_us = 5000000U;
	error = init_board();
	check(error == ENODEV, "a device that stays not ready reports ENODEV");
	check(logged("no device answers") == 1U, "one line says no device answers");
	check((root_config(0x5c) & 0xffffU) == 0, "CRS visibility is put back off");
}

static void
scenario_running_card(
	void)
{
	int error;

	set32(endpoint[0].space, 0x04, 0x00100006U);
	set32(endpoint[0].space, 0x10, 0x40010004U);
	error = init_board();
	check(error == 0, "a card an earlier kernel left running is taken");
	check(command_at_first_sizing == 0, "the command is 0 before the BARs are measured");
	check(command_at_scan == 0, "the command is 0 at the scan");
	check(device_config(0, 0x10) == (0x40000000U | 0x4U), "the BAR is placed again");
}

static void
scenario_switch(
	void)
{
	int error;

	endpoint[0].space[0x0e] = 0x01;
	error = init_board();
	check(error == 0, "a switch leaves the root port up");
	check(logged("a PCI Express switch is not supported") == 1U, "one line says a switch is not supported");
	check(bar_writes == 0, "its BARs are left alone");
	check(root_config(0x20) == 0x0000fff0U, "the memory window stays closed");
}

static void
scenario_small_bars(
	void)
{
	int error;

	endpoint[0].space[0x0e] = 0x80;
	memset(endpoint[0].writable + 0x10, 0, 24);
	memset(endpoint[0].space + 0x10, 0, 24);
	add_bar(&endpoint[0], 0, 0x100U, 0);
	add_bar(&endpoint[0], 2, 0x1000U, 1);
	build_endpoint(&endpoint[1]);
	memset(endpoint[1].writable + 0x10, 0, 24);
	memset(endpoint[1].space + 0x10, 0, 24);
	add_bar(&endpoint[1], 0, 0x2000U, 0);
	error = init_board();
	check(error == 0, "a multifunction card with small BARs is taken");
	check(device_config(0, 0x10) == 0x40000000U, "the 256-byte BAR is at the base");
	check(device_config(0, 0x18) == (0x40001000U | 0x4U), "the next BAR is a page on");
	check(device_config(1, 0x10) == 0x40002000U, "the second function's BAR is aligned to its size");
	check(root_config(0x20) == 0x40004000U, "the root port forwards the used megabyte");
}

/* Reads and writes the configuration space through the operations. */
static void
scenario_config_access(
	void)
{
	struct drv_pci_address address;
	uint32_t value;
	unsigned before;
	unsigned writes8;
	unsigned writes16;
	int error;

	error = init_board();
	check(error == 0, "the root port starts");
	memset(&address, 0, sizeof(address));
	address.bus = 1;

	before = ecam_accesses;
	for (address.device = 1; address.device < 32U; address.device++) {
		value = 0;
		error = bus_ops->config_read(bus_host, &address, 0, 4, &value);
		if (error != 0 || value != 0xffffffffU)
			break;
		error = bus_ops->config_write(bus_host, &address, 4, 2, 7);
		if (error != 0)
			break;
	}
	check(address.device == 32U, "devices 1 to 31 on bus 1 read all-ones");
	address.device = 0;
	address.bus = 2;
	value = 0;
	error = bus_ops->config_read(bus_host, &address, 0, 2, &value);
	check(error == 0 && value == 0xffffU, "bus 2 reads all-ones in the width asked");
	address.bus = 0;
	address.device = 1;
	value = 0;
	error = bus_ops->config_read(bus_host, &address, 0, 1, &value);
	check(error == 0 && value == 0xffU, "device 1 on bus 0 reads all-ones");
	check(ecam_accesses == before, "none of them reaches the window");

	address.bus = 1;
	address.device = 0;
	value = 0;
	error = bus_ops->config_read(bus_host, &address, 0x02, 2, &value);
	check(error == 0 && value == 0x0014U, "a 16-bit read is cut from the word");
	value = 0;
	error = bus_ops->config_read(bus_host, &address, 0x0b, 1, &value);
	check(error == 0 && value == 0x0cU, "an 8-bit read is cut from the word");

	writes8 = ecam_writes[1];
	writes16 = ecam_writes[2];
	error = bus_ops->config_write(bus_host, &address, 0x04, 2, 0x0006);
	check(error == 0 && ecam_writes[2] == writes16 + 1U && ecam_writes[1] == writes8, "a 16-bit write is one 16-bit access");
	error = bus_ops->config_write(bus_host, &address, 0x3c, 1, 0x0b);
	check(error == 0 && ecam_writes[1] == writes8 + 1U, "an 8-bit write is one 8-bit access");

	before = ecam_accesses;
	error = bus_ops->config_read(bus_host, &address, 0x01, 2, &value);
	check(error == EINVAL, "a misaligned read reports EINVAL");
	error = bus_ops->config_write(bus_host, &address, 0x02, 4, 0);
	check(error == EINVAL, "a misaligned write reports EINVAL");
	error = bus_ops->config_read(bus_host, &address, 0x1000, 4, &value);
	check(error == EINVAL, "a read past the space reports EINVAL");
	check(ecam_accesses == before, "none of them reaches the window");
}

/* The second arrival the handler raises, and what was seen at each call. */
static unsigned handler_calls;
static unsigned pending_at_call[4];
static unsigned raise_again;

static int
counting_handler(
	void *argument)
{
	unsigned vector;

	vector = *(unsigned *)argument;
	if (handler_calls < 4U)
		pending_at_call[handler_calls] = csr.pending & (1U << vector);
	handler_calls++;
	if (raise_again != 0) {
		raise_again--;
		csr.pending |= 1U << vector;
	}
	return 1;
}

static void
scenario_msi_nine(
	void)
{
	static unsigned vectors[9];
	unsigned index;
	unsigned handle;
	uint64_t address;
	uint32_t data;
	int matched;
	int error;

	error = init_board();
	check(error == 0, "the root port starts");
	csr.pending = 0xffU;
	matched = 1;
	for (index = 0; index < 8U; index++) {
		vectors[index] = index;
		error = bus_ops->msi_establish(bus_host, a_device(), counting_handler, &vectors[index], &handle, &address, &data);
		if (error != 0 || handle != index || data != index || address != 0xfee00000ULL)
			matched = 0;
		if ((csr.pending & (1U << index)) != 0 || (csr.enable & (1U << index)) == 0)
			matched = 0;
	}
	check(matched, "eight messages are vectors 0 to 7, data the vector, pending dropped, enabled");
	error = bus_ops->msi_establish(bus_host, a_device(), counting_handler, &vectors[8], &handle, &address, &data);
	check(error == ENOSPC, "the ninth reports ENOSPC");
	check(csr.enable == 0xffU, "the enable register holds all eight");
}

static void
scenario_msi_again(
	void)
{
	static unsigned vector = 0;
	unsigned handle;
	uint64_t address;
	uint32_t data;
	unsigned before;
	int error;

	error = init_board();
	check(error == 0, "the root port starts");
	error = bus_ops->msi_establish(bus_host, a_device(), counting_handler, &vector, &handle, &address, &data);
	check(error == 0 && handle == 0, "a message is established");

	before = eois;
	raise_again = 1;
	raise_message(0);
	check(handler_calls == 2U, "a message arriving during the handler runs it again");
	check(pending_at_call[0] == 0 && pending_at_call[1] == 0, "the pending bit is clear before each call");
	check(eois == before + 1U, "one EOI");

	before = eois;
	handler_calls = 0;
	raise_again = 100;
	raise_message(0);
	check(handler_calls == 8U, "a message that keeps coming is taken eight times");
	check(eois == before + 1U, "one EOI");

	before = eois;
	handler_calls = 0;
	raise_again = 0;
	csr.pending = 0;
	handlers[8](8, 1, handler_arguments[8]);
	check(handler_calls == 0 && eois == before + 1U, "an empty interrupt only ends");
}

/* The vector a sleep releases from a running handler, and after how many. */
static unsigned release_after;

static void
release_handler(
	void)
{
	if (release_after != 0) {
		release_after--;
		if (release_after == 0)
			mp1_pcie_state.messages[0].in_flight = 0;
	}
}

static void
scenario_msi_disestablish(
	void)
{
	static unsigned vector = 0;
	unsigned handle;
	uint64_t address;
	uint32_t data;
	uint64_t began;
	int error;

	error = init_board();
	check(error == 0, "the root port starts");
	error = bus_ops->msi_establish(bus_host, a_device(), counting_handler, &vector, &handle, &address, &data);
	check(error == 0, "a message is established");

	mp1_pcie_state.messages[0].in_flight = 1;
	release_after = 5;
	sleep_hook = release_handler;
	began = now_us;
	error = bus_ops->msi_disestablish(bus_host, 0);
	check(error == 0 && now_us - began >= 5000U, "disestablish waits for the running handler");
	check((csr.enable & 1U) == 0, "the vector is no longer enabled");
	check(bus_ops->msi_disestablish(bus_host, 0) == EINVAL, "a free vector reports EINVAL");

	error = bus_ops->msi_establish(bus_host, a_device(), counting_handler, &vector, &handle, &address, &data);
	check(error == 0 && handle == 0, "the vector is taken again");
	mp1_pcie_state.messages[0].in_flight = 1;
	release_after = 0;
	began = now_us;
	error = bus_ops->msi_disestablish(bus_host, 0);
	check(error == EBUSY && now_us - began >= 1000000U, "a handler that never ends reports EBUSY after a second");
	check((csr.enable & 1U) != 0 && mp1_pcie_state.messages[0].run != NULL, "the message is put back");
	check(logged("still running after a second") == 1U, "one line says so");
	mp1_pcie_state.messages[0].in_flight = 0;
}

static void
scenario_intx(
	void)
{
	struct drv_pci_irq irq;
	unsigned count;
	unsigned pin;
	int matched;
	int error;

	error = init_board();
	check(error == 0, "the root port starts");
	matched = 1;
	for (pin = 1; pin <= 4U; pin++) {
		interrupt_pin = (uint8_t)pin;
		error = bus_ops->allocate_irqs(bus_host, a_device(), DRV_PCI_IRQ_INTX, 1, 1, &irq, &count);
		if (error != 0 || count != 1U || irq.type != DRV_PCI_IRQ_INTX || irq.vector != 15U + pin)
			matched = 0;
	}
	check(matched, "pins 1 to 4 are lines 16 to 19");
	interrupt_pin = 0;
	error = bus_ops->allocate_irqs(bus_host, a_device(), DRV_PCI_IRQ_INTX, 1, 1, &irq, &count);
	check(error == ENODEV, "a function without a pin reports ENODEV");

	error = bus_ops->allocate_irqs(bus_host, a_device(), DRV_PCI_IRQ_MSI, 1, 1, &irq, &count);
	check(error == 0 && irq.type == DRV_PCI_IRQ_MSI && count == 1U, "MSI is offered");
	device_has_msi = 0;
	error = bus_ops->allocate_irqs(bus_host, a_device(), DRV_PCI_IRQ_MSI, 1, 1, &irq, &count);
	check(error == ENOTSUP, "a function without the capability gets no MSI");
	error = bus_ops->allocate_irqs(bus_host, a_device(), DRV_PCI_IRQ_MSIX, 1, 1, &irq, &count);
	check(error == ENOTSUP, "MSI-X is not offered");
	error = bus_ops->allocate_irqs(bus_host, a_device(), DRV_PCI_IRQ_INTX, 2, 2, &irq, &count);
	check(error == ENOTSUP, "two lines are not offered");
}

static void
scenario_intx_moved(
	void)
{
	struct tree_options options;
	struct drv_pci_irq irq;
	unsigned count;
	int error;

	options = board_tree();
	options.first_message_irq = 30;
	options.first_pin_irq = 40;
	error = init_tree(&options);
	check(error == 0, "the root port starts");
	interrupt_pin = 3;
	error = bus_ops->allocate_irqs(bus_host, a_device(), DRV_PCI_IRQ_INTX, 1, 1, &irq, &count);
	check(error == 0 && irq.vector == 42U, "pin 3 is the node's third pin line");
	check(handlers[30] != NULL && handlers[37] != NULL && handlers[8] == NULL, "the messages are the node's lines");
}

static void
scenario_map_bar(
	void)
{
	struct drv_pci_bar bar;
	struct drv_pci_mapping mapping;
	int error;

	error = init_board();
	check(error == 0, "the root port starts");
	memset(&bar, 0, sizeof(bar));
	memset(&mapping, 0, sizeof(mapping));
	bar.type = DRV_PCI_BAR_MEMORY64;
	bar.bus_address = 0x40000000ULL;
	bar.size = 0x10000U;
	error = bus_ops->map_bar(bus_host, a_device(), &bar, DRV_PCI_MAP_READ, &mapping);
	check(error == 0 && mapping.physical_address == 0x40000000ULL && mapping.size == 0x10000U, "a BAR in the window is mapped");
	bus_ops->unmap_bar(bus_host, &mapping);
	check(mapping.address == NULL, "unmapping forgets it");

	bar.bus_address = 0x3fff0000ULL;
	check(bus_ops->map_bar(bus_host, a_device(), &bar, 0, &mapping) == EINVAL, "a BAR below the window is refused");
	bar.bus_address = 0x60000000ULL;
	check(bus_ops->map_bar(bus_host, a_device(), &bar, 0, &mapping) == EINVAL, "a BAR past the window is refused");
	bar.bus_address = 0x40000000ULL;
	bar.type = DRV_PCI_BAR_IO;
	check(bus_ops->map_bar(bus_host, a_device(), &bar, 0, &mapping) == EINVAL, "an I/O BAR is refused");
}

static void
raise_errors(
	void)
{
	csr.errors[1] = 3U;
	csr.errors[3] = 1U;
	csr.error_status = 0x42U;
}

static void
scenario_errors(
	void)
{
	int error;

	scan_hook = raise_errors;
	error = init_board();
	check(error == 0, "the root port starts");
	check(logged("errors: timeout 0, unsupported 3, abort 0, out of range 1, status 42") == 1U, "the counters are logged after the start");
	drv_mp1_pcie_refresh();
	check(logged("errors:") == 2U, "and again after the refresh");
}

struct scenario {
	const char *name;
	void (*run)(void);
};

static const struct scenario scenarios[] = {
	{ "node-none", scenario_node_none },
	{ "node-disabled", scenario_node_disabled },
	{ "node-incomplete", scenario_node_incomplete },
	{ "no-link", scenario_no_link },
	{ "no-link-reset", scenario_no_link_reset },
	{ "no-link-clock", scenario_no_link_clock },
	{ "no-link-card", scenario_no_link_card },
	{ "no-link-training", scenario_no_link_training },
	{ "csr-ones", scenario_csr_ones },
	{ "boot", scenario_boot },
	{ "no-device", scenario_no_device },
	{ "not-ready", scenario_not_ready },
	{ "running-card", scenario_running_card },
	{ "switch", scenario_switch },
	{ "small-bars", scenario_small_bars },
	{ "config-access", scenario_config_access },
	{ "msi-nine", scenario_msi_nine },
	{ "msi-again", scenario_msi_again },
	{ "msi-disestablish", scenario_msi_disestablish },
	{ "intx", scenario_intx },
	{ "intx-moved", scenario_intx_moved },
	{ "map-bar", scenario_map_bar },
	{ "errors", scenario_errors },
};

int
main(
	int argc,
	char **argv)
{
	unsigned index;
	unsigned count;

	count = sizeof(scenarios) / sizeof(scenarios[0]);
	if (argc == 2 && strcmp(argv[1], "list") == 0) {
		for (index = 0; index < count; index++)
			printf("%s\n", scenarios[index].name);
		return 0;
	}
	for (index = 0; index < count; index++) {
		if (argc != 2 || strcmp(argv[1], scenarios[index].name) != 0)
			continue;
		model_reset();
		scenarios[index].run();

		check(spin_depth == 0, "no lock is left held");
		check(violations == 0, "no rule of the root port is broken");
		if (failures != 0) {
			printf("%s: FAIL (%d)\n", scenarios[index].name, failures);
			return 1;
		}
		printf("%s: PASS\n", scenarios[index].name);
		return 0;
	}
	fprintf(stderr, "usage: %s list | SCENARIO\n", argv[0]);
	return 2;
}
