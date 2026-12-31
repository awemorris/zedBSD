/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the Moonphaser SoC v1 device tree (moonphaser-soc's
 * fw/mp1-bootloader/dts/mp1.dts).
 *
 * The tree is read by the two readers the kernel uses, the riscv64 HAL's
 * (built for a system without compressed instructions) and the drivers'
 * one, and the answers are compared with the board's values written here by
 * hand.  It is read as the kernel gets it, with the firmware's reservation
 * added, once as built and once after the boot loader has written a command
 * line and a ramdisk's range into it.  Two more trees, one saying the DMA of
 * the SoC is coherent and one saying nothing of it, check how the drivers
 * read that.
 *
 * The writing of the clock rates is checked against trees whose frequencies
 * are changed in the source, and against trees that lack a place for a rate or
 * have one of another size.  Those are in the directory CLOCKS.
 *
 * The Ethernet address must go into the MAC's node when the place there is all
 * zeros, change nothing else, and leave an address the tree gives.
 *
 *   mp1-fdt-host-test mp1.dtb coherent.dtb silent.dtb CLOCKS
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/generic/fdt.h>
#include <hal/hal.h>
#include <kern/boot.h>
#include <uapi/errno.h>

#include "hal/riscv64/bootinfo.h"
#include "hal/riscv64/bsp.h"
#include "hal/riscv64/cons.h"
#include "hal/riscv64/fdt.h"
#include "mp1-common/fdt-walk.h"
#include "mp1-bootloader/fdt-fill.h"
#include "mp1-sbi/sbi.h"

/* The room a tree is loaded into, the firmware's place for it. */
#define TREE_ROOM		0x80000U

/* The command line and ramdisk the loader is given in this check. */
#define COMMAND_LINE		"rootpart=PARTLABEL=zedBSD-root cpus=1"
#define RAMDISK_START		0x88000000ULL
#define RAMDISK_END		0x89200000ULL

/* The rates the tree is built with. */
#define BUILT_CPU_HZ		200000000U
#define BUILT_PERIPHERAL_HZ	100000000U

/* How many checks failed, and how many ran. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static size_t load_tree(const char *path, unsigned char *blob);
static void reserve_firmware(unsigned char *blob);
static int range_listed(const struct riscv64_fdt_range *ranges, unsigned count, uint64_t base, uint64_t size);
static int range_holds(const struct riscv64_fdt_range *ranges, unsigned count, uint64_t address);
static void check_hal(const unsigned char *blob, size_t size, const char *command_line, uint64_t initrd_start, uint64_t initrd_end);
static uint32_t find_node(const struct drv_fdt *fdt, const char *compatible);
static void check_device(const struct drv_fdt *fdt, const char *compatible, uint64_t base, uint64_t size, uint32_t interrupt, int enabled);
static void check_pcie(const struct drv_fdt *fdt);
static void check_drivers(const unsigned char *blob, size_t size);
static void check_coherence(const unsigned char *blob, size_t size, int board_default, int expected, const char *name);
static int fill_named(const char *directory, const char *name, uint32_t cpu_hz, uint32_t peripheral_hz, unsigned char *blob, struct mp1_fdt_rates *rates, struct mp1_fdt_error *error);
static void check_rates(const char *directory);
static void check_rate_overlap(const char *directory);
static void check_ethernet_address(const char *directory);
static void check_simple_framebuffer(void);

/* Loads the trees, fills a copy as the loader does and checks them all. */
int
main(
	int argc,
	char **argv)
{
	static unsigned char tree[TREE_ROOM] __attribute__((aligned(8)));
	static unsigned char filled[TREE_ROOM] __attribute__((aligned(8)));
	static unsigned char coherent[TREE_ROOM] __attribute__((aligned(8)));
	static unsigned char silent[TREE_ROOM] __attribute__((aligned(8)));
	struct mp1_fdt_values values;
	struct mp1_fdt_rates rates;
	struct mp1_fdt_error error;
	uint32_t address_written;
	size_t size;
	size_t coherent_size;
	size_t silent_size;
	int status;

	/* Requires the three trees and the directory of the clock trees. */
	if (argc != 5) {
		fprintf(stderr, "usage: mp1-fdt-host-test mp1.dtb coherent.dtb silent.dtb CLOCKS\n");
		return 2;
	}
	size = load_tree(argv[1], tree);
	coherent_size = load_tree(argv[2], coherent);
	silent_size = load_tree(argv[3], silent);

	/* The loader writes into a copy, as it does into the loaded tree. */
	memcpy(filled, tree, size);
	values.command_line = COMMAND_LINE;
	values.command_line_bytes = (uint32_t)strlen(COMMAND_LINE);
	values.has_ramdisk = 1U;
	values.ramdisk_start = RAMDISK_START;
	values.ramdisk_end = RAMDISK_END;
	values.cpu_hz = BUILT_CPU_HZ;
	values.peripheral_hz = BUILT_PERIPHERAL_HZ;
	values.ethernet_address = NULL;
	status = mp1_fdt_fill(filled, size, &values, &rates, &address_written, &error);
	check(status == MP1_FDT_OK, "the loader fills the tree");
	check(address_written == 0U, "no Ethernet address is written without one");
	check(rates.cpu == MP1_FDT_RATE_SAME && rates.peripheral == MP1_FDT_RATE_SAME, "the built rates change nothing");

	/* The firmware adds its reservation before the kernel gets either tree. */
	reserve_firmware(tree);
	reserve_firmware(filled);

	/* As built: an empty command line and no ramdisk. */
	check_hal(tree, TREE_ROOM, "", 0U, 0U);

	/* As the loader leaves it. */
	check_hal(filled, TREE_ROOM, COMMAND_LINE, RAMDISK_START, RAMDISK_END);

	/* The drivers' view of the devices. */
	check_drivers(tree, TREE_ROOM);

	/* The SoC says its DMA is not coherent, and a board default does not change that. */
	check_coherence(tree, TREE_ROOM, 1, 0, "the SoC's DMA is not coherent");

	/* A tree that says it is coherent wins over the default. */
	check_coherence(coherent, coherent_size, 0, 1, "a coherent tree is coherent");

	/* A tree that says nothing leaves the default. */
	check_coherence(silent, silent_size, 0, 0, "a silent tree leaves the default of 0");
	check_coherence(silent, silent_size, 1, 1, "a silent tree leaves the default of 1");

	/* The clock rates of other builds of the SoC. */
	check_rates(argv[4]);
	check_rate_overlap(argv[4]);

	/* The Ethernet address the loader makes. */
	check_ethernet_address(argv[4]);

	/* Device tree simple-framebuffer parsing and bootinfo intake. */
	check_simple_framebuffer();

	/* Reports. */
	printf("%u checks, %u failed\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every answer is the board's. */
	return 0;
}

/* Counts one check and names it when it fails. */
static void
check(
	int condition,
	const char *name)
{
	/* A failure is named; a success is only counted. */
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", name);
	}
}

/* Reads a compiled tree into a room of zeros. */
static size_t
load_tree(
	const char *path,
	unsigned char *blob)
{
	FILE *file;
	size_t size;

	/* Opens the file. */
	file = fopen(path, "rb");
	if (file == NULL) {
		perror(path);
		exit(2);
	}

	/* Reads it whole; it must fit the room. */
	size = fread(blob, 1, TREE_ROOM, file);
	fclose(file);
	if (size == 0U || size >= TREE_ROOM) {
		fprintf(stderr, "%s: unexpected size\n", path);
		exit(2);
	}

	/* Succeeded: the tree is in the room. */
	return size;
}

/* Adds the firmware's memory reservation as the firmware does. */
static void
reserve_firmware(
	unsigned char *blob)
{
	int status;

	/* The firmware keeps its first 2 MiB, which holds the tree. */
	status = sbi_dtb_reserve(blob, TREE_ROOM, SBI_FIRMWARE_BASE, SBI_RESERVED_SIZE);
	check(status == SBI_DTB_OK, "the firmware reserves its memory");
}

/* Tells whether a range is one of a list. */
static int
range_listed(
	const struct riscv64_fdt_range *ranges,
	unsigned count,
	uint64_t base,
	uint64_t size)
{
	unsigned index;

	/* Looks for the exact range. */
	for (index = 0; index < count; index++) {
		if (ranges[index].base == base && ranges[index].size == size)
			return 1;
	}

	/* Succeeded: it is not there. */
	return 0;
}

/* Tells whether an address lies in one of the ranges of a list. */
static int
range_holds(
	const struct riscv64_fdt_range *ranges,
	unsigned count,
	uint64_t address)
{
	unsigned index;

	/* Looks for a range around the address. */
	for (index = 0; index < count; index++) {
		if (address >= ranges[index].base && address - ranges[index].base < ranges[index].size)
			return 1;
	}

	/* Succeeded: no range holds it. */
	return 0;
}

/* Checks what the HAL reads of a tree. */
static void
check_hal(
	const unsigned char *blob,
	size_t size,
	const char *command_line,
	uint64_t initrd_start,
	uint64_t initrd_end)
{
	static struct riscv64_fdt_info info;
	const char *bootargs;
	unsigned context;
	unsigned index;
	int status;

	/* Parses the tree as the HAL does at boot. */
	memset(&info, 0, sizeof(info));
	status = riscv64_fdt_parse(blob, size, &info);
	check(status == RISCV64_FDT_OK, "the HAL reads the tree");
	if (status != RISCV64_FDT_OK)
		return;

	/* Two harts at 200 MHz that the kernel may run, each with Zicbom. */
	check(info.timebase_frequency == 200000000U, "the time base");
	check(info.cpu_count == 2U, "two harts");
	for (index = 0; index < info.cpu_count && index < 2U; index++) {
		check(info.cpus[index].hart_id == index, "a hart's id");
		check(info.cpus[index].usable == 1, "a hart is usable");
		check((info.cpus[index].extensions & RISCV64_FDT_EXT_ZICBOM) != 0U, "a hart has Zicbom");
	}

	/* 1 GiB of memory at 2 GiB. */
	check(info.memory_count == 1U && range_listed(info.memory, info.memory_count, 0x80000000ULL, 0x40000000ULL), "the memory");

	/* The firmware's 1 MiB of no-map, and the 2 MiB it reserves besides. */
	check(info.reserved_count == 2U && range_listed(info.reserved, info.reserved_count, 0x80000000ULL, 0x100000ULL), "the firmware's node is reserved");
	check(range_listed(info.reserved, info.reserved_count, 0x80000000ULL, 0x200000ULL), "the firmware's reservation");
	check(info.nomap_count == 1U && range_listed(info.nomap, info.nomap_count, 0x80000000ULL, 0x100000ULL), "the no-map range");

	/* The tree's own place and the kernel's stay mapped. */
	check(!range_holds(info.nomap, info.nomap_count, 0x80100000ULL), "the tree's place is mapped");
	check(!range_holds(info.nomap, info.nomap_count, 0x80200000ULL), "the kernel's place is mapped");

	/* The PLIC, whose machine contexts come before the supervisor ones. */
	check(info.plic_base == 0x0c000000ULL && info.plic_size == 0x04000000ULL, "the PLIC's registers");
	check(info.plic_sources == 31U, "the PLIC's sources");
	check(info.plic_context_count == 4U, "the PLIC's contexts");
	context = 0U;
	status = riscv64_fdt_s_context(&info, 0U, &context);
	check(status == 0 && context == 2U, "hart 0's supervisor context");
	status = riscv64_fdt_s_context(&info, 1U, &context);
	check(status == 0 && context == 3U, "hart 1's supervisor context");

	/* The console: a 16550 with registers four bytes apart. */
	check(info.uart_kind == RISCV64_FDT_UART_NS16550A, "the UART's kind");
	check(info.uart_base == 0x10000000ULL && info.uart_size == 0x1000ULL, "the UART's registers");
	check(info.uart_reg_shift == 2U && info.uart_reg_io_width == 4U, "the UART's register layout");
	check(info.uart_irq == 4U, "the UART's interrupt");

	/* The room of the command line, and what is written into it. */
	check(info.bootargs_length == 3072U, "the command line's room");
	bootargs = (const char *)blob + info.bootargs_offset;
	check(strcmp(bootargs, command_line) == 0, "the command line");

	/* The ramdisk's range. */
	check(info.initrd_start == initrd_start && info.initrd_end == initrd_end, "the ramdisk's range");

	/* The stock tree has no enabled simple-framebuffer. */
	check(info.framebuffer_size == 0ULL && info.framebuffer_format == RISCV64_FDT_FB_FORMAT_NONE, "no framebuffer in the stock tree");
}

/* Finds the node a driver would, or reports that it is missing. */
static uint32_t
find_node(
	const struct drv_fdt *fdt,
	const char *compatible)
{
	uint32_t node;
	int error;

	/* The first node that names the compatible string. */
	node = DRV_FDT_NO_NODE;
	error = drv_fdt_find_compatible(fdt, compatible, DRV_FDT_NO_NODE, &node);
	check(error == 0, compatible);
	if (error != 0)
		return DRV_FDT_NO_NODE;

	/* Succeeded: the node. */
	return node;
}

/* Checks a device's registers, its one interrupt and whether it is on. */
static void
check_device(
	const struct drv_fdt *fdt,
	const char *compatible,
	uint64_t base,
	uint64_t size,
	uint32_t interrupt,
	int enabled)
{
	const uint8_t *value;
	uint64_t address;
	uint64_t bytes;
	uint32_t length;
	uint32_t node;
	bool on;
	int error;

	/* The node. */
	node = find_node(fdt, compatible);
	if (node == DRV_FDT_NO_NODE)
		return;

	/* Its registers. */
	error = drv_fdt_reg(fdt, node, 0U, &address, &bytes);
	check(error == 0 && address == base && bytes == size, compatible);

	/* Its interrupt, or none. */
	error = drv_fdt_property(fdt, node, "interrupts", &value, &length);
	if (interrupt == 0U)
		check(error == ENOENT, compatible);
	else
		check(error == 0 && length == 4U && drv_fdt_cells_value(value, 0U, 1U) == interrupt, compatible);

	/* Whether the driver may use it. */
	on = drv_fdt_node_enabled(fdt, node);
	check(on == (enabled != 0), compatible);
}

/* Checks the PCI Express root port, which is off until the SoC holds it. */
static void
check_pcie(
	const struct drv_fdt *fdt)
{
	static const char *const names[] = {
		"msi0", "msi1", "msi2", "msi3", "msi4", "msi5", "msi6", "msi7",
		"inta", "intb", "intc", "intd",
	};
	static const uint32_t ranges[] = {
		0x02000000U, 0x0U, 0x40000000U, 0x0U, 0x40000000U, 0x0U, 0x20000000U,
		0x43000000U, 0x4U, 0x0U, 0x4U, 0x0U, 0x4U, 0x0U,
	};
	const uint8_t *value;
	uint64_t address;
	uint64_t bytes;
	uint32_t length;
	uint32_t node;
	unsigned index;
	unsigned position;
	bool on;
	int error;

	/* The node, which is disabled. */
	node = find_node(fdt, "lumiere,mp1-pcie");
	if (node == DRV_FDT_NO_NODE)
		return;
	on = drv_fdt_node_enabled(fdt, node);
	check(!on, "the root port is off");

	/* The configuration space and the control registers, by name. */
	error = drv_fdt_string_index(fdt, node, "reg-names", "config", &position);
	check(error == 0 && position == 0U, "reg-names config");
	error = drv_fdt_string_index(fdt, node, "reg-names", "csr", &position);
	check(error == 0 && position == 1U, "reg-names csr");
	error = drv_fdt_reg(fdt, node, 0U, &address, &bytes);
	check(error == 0 && address == 0x30000000ULL && bytes == 0x10000000ULL, "the configuration space");
	error = drv_fdt_reg(fdt, node, 1U, &address, &bytes);
	check(error == 0 && address == 0x10050000ULL && bytes == 0x10000ULL, "the control registers");

	/* Sources 8 to 19, named in order. */
	error = drv_fdt_property(fdt, node, "interrupts", &value, &length);
	check(error == 0 && length == 48U, "the root port's interrupts");
	for (index = 0; index < 12U; index++) {
		if (error == 0 && length == 48U)
			check(drv_fdt_cells_value(value, index, 1U) == 8U + index, names[index]);
	}
	for (index = 0; index < 12U; index++) {
		error = drv_fdt_string_index(fdt, node, "interrupt-names", names[index], &position);
		check(error == 0 && position == index, names[index]);
	}

	/* The two memory windows. */
	error = drv_fdt_property(fdt, node, "ranges", &value, &length);
	check(error == 0 && length == sizeof(ranges), "the root port's windows");
	for (index = 0; error == 0 && length == sizeof(ranges) && index < 14U; index++)
		check(drv_fdt_cells_value(value, index, 1U) == ranges[index], "a cell of the windows");
}

/* Checks the drivers' view of the SoC's devices. */
static void
check_drivers(
	const unsigned char *blob,
	size_t size)
{
	struct drv_fdt fdt;
	const uint8_t *value;
	uint32_t length;
	uint32_t node;
	int error;

	/* Opens the tree as the platform does. */
	error = drv_fdt_open(&fdt, blob, size);
	check(error == 0, "the drivers open the tree");
	if (error != 0)
		return;

	/* The devices with one window of registers. */
	check_device(&fdt, "lumiere,mp1-uart", 0x10000000ULL, 0x1000ULL, 4U, 1);
	check_device(&fdt, "lumiere,mp1-sysregs", 0x10010000ULL, 0x10000ULL, 0U, 1);
	check_device(&fdt, "lumiere,mp1-sdio", 0x10020000ULL, 0x10000ULL, 2U, 1);
	check_device(&fdt, "lumiere,mp1-gmac", 0x10040000ULL, 0x10000ULL, 3U, 1);

	/* The SD port is used at up to 17 MHz. */
	node = find_node(&fdt, "lumiere,mp1-sdio");
	error = drv_fdt_property(&fdt, node, "max-frequency", &value, &length);
	check(error == 0 && length == 4U && drv_fdt_cells_value(value, 0U, 1U) == 17000000U, "the SD port's frequency");

	/* The PCI Express root port. */
	check_pcie(&fdt);
}

/* Checks how the DMA of the devices that use it is read. */
static void
check_coherence(
	const unsigned char *blob,
	size_t size,
	int board_default,
	int expected,
	const char *name)
{
	static const char *const devices[] = {
		"lumiere,mp1-sdio", "lumiere,mp1-gmac", "lumiere,mp1-pcie",
	};
	struct drv_fdt fdt;
	uint32_t node;
	unsigned index;
	int error;
	int coherent;

	/* Opens the tree. */
	error = drv_fdt_open(&fdt, blob, size);
	check(error == 0, name);
	if (error != 0)
		return;

	/* Every device that moves data by itself. */
	for (index = 0; index < 3U; index++) {
		node = find_node(&fdt, devices[index]);
		coherent = drv_fdt_dma_coherent(&fdt, node, board_default);
		check(node != DRV_FDT_NO_NODE && coherent == expected, name);
	}
}

/* Loads a tree of the clock directory and fills it with the given rates. */
static int
fill_named(
	const char *directory,
	const char *name,
	uint32_t cpu_hz,
	uint32_t peripheral_hz,
	unsigned char *blob,
	struct mp1_fdt_rates *rates,
	struct mp1_fdt_error *error)
{
	struct mp1_fdt_values values;
	uint32_t address_written;
	char path[1024];
	size_t size;

	/* The tree, in a room of zeros. */
	snprintf(path, sizeof(path), "%s/%s.dtb", directory, name);
	memset(blob, 0, TREE_ROOM);
	size = load_tree(path, blob);

	/* The same command line and ramdisk every time. */
	values.command_line = COMMAND_LINE;
	values.command_line_bytes = (uint32_t)strlen(COMMAND_LINE);
	values.has_ramdisk = 1U;
	values.ramdisk_start = RAMDISK_START;
	values.ramdisk_end = RAMDISK_END;
	values.cpu_hz = cpu_hz;
	values.peripheral_hz = peripheral_hz;
	values.ethernet_address = NULL;

	/* The loader's filling. */
	memset(rates, 0xff, sizeof(*rates));
	error->how = "";
	return mp1_fdt_fill(blob, size, &values, rates, &address_written, error);
}

/*
 * Checks the writing of the clock rates.  A tree filled with rates must be,
 * byte for byte, the tree whose source has those frequencies filled with no
 * rate believed: so each rate is written where it belongs, in both harts, and
 * nowhere else.
 */
static void
check_rates(
	const char *directory)
{
	static const struct {
		const char *tree;
		uint32_t cpu_hz;
		uint32_t peripheral_hz;
		const char *expected;
		enum mp1_fdt_rate cpu;
		enum mp1_fdt_rate peripheral;
	} writes[] = {
		{"mp1", 300000000U, 100000000U, "c300", MP1_FDT_RATE_WRITTEN, MP1_FDT_RATE_SAME},
		{"mp1", 400000000U, 200000000U, "c400p200", MP1_FDT_RATE_WRITTEN, MP1_FDT_RATE_WRITTEN},
		{"mp1", 200000000U, 150000000U, "p150", MP1_FDT_RATE_SAME, MP1_FDT_RATE_WRITTEN},
		{"mp1", 10000000U, 1000000000U, "edges", MP1_FDT_RATE_WRITTEN, MP1_FDT_RATE_WRITTEN},
		{"mp1", 1000000000U, 10000000U, "swapped", MP1_FDT_RATE_WRITTEN, MP1_FDT_RATE_WRITTEN},
		{"mp1", 0U, 0U, "mp1", MP1_FDT_RATE_IGNORED, MP1_FDT_RATE_IGNORED},
		{"mp1", 9999999U, 1000000001U, "mp1", MP1_FDT_RATE_IGNORED, MP1_FDT_RATE_IGNORED},
		{"mp1", 1000000001U, 9999999U, "mp1", MP1_FDT_RATE_IGNORED, MP1_FDT_RATE_IGNORED},
		{"mp1", 0xffffffffU, 150000000U, "p150", MP1_FDT_RATE_IGNORED, MP1_FDT_RATE_WRITTEN},
		{"mp1", 300000000U, 0U, "c300", MP1_FDT_RATE_WRITTEN, MP1_FDT_RATE_IGNORED},
		{"noserial", 300000000U, 150000000U, "noserial-new", MP1_FDT_RATE_WRITTEN, MP1_FDT_RATE_WRITTEN},
		{"notimebase", 0U, 150000000U, "notimebase-p150", MP1_FDT_RATE_IGNORED, MP1_FDT_RATE_WRITTEN},
		{"nocpu1rate", 0U, 0U, "nocpu1rate", MP1_FDT_RATE_IGNORED, MP1_FDT_RATE_IGNORED},
		{"nocpus", 0U, 0U, "nocpus", MP1_FDT_RATE_IGNORED, MP1_FDT_RATE_IGNORED},
		{"noperipheral", 300000000U, 0U, "noperipheral-c300", MP1_FDT_RATE_WRITTEN, MP1_FDT_RATE_IGNORED},
	};
	static const struct {
		const char *tree;
		uint32_t cpu_hz;
		uint32_t peripheral_hz;
		const char *how;
	} refusals[] = {
		{"notimebase", 300000000U, 150000000U, "no /cpus/timebase-frequency"},
		{"timebase8", 300000000U, 150000000U, "/cpus/timebase-frequency is not 4 bytes"},
		{"timebase8", 0U, 0U, "/cpus/timebase-frequency is not 4 bytes"},
		{"nocpu0rate", 300000000U, 150000000U, "a cpu node has no clock-frequency"},
		{"nocpu1rate", 300000000U, 150000000U, "a cpu node has no clock-frequency"},
		{"cpu0rate8", 300000000U, 150000000U, "a cpu node's clock-frequency is not 4 bytes"},
		{"cpu1rate8", 300000000U, 150000000U, "a cpu node's clock-frequency is not 4 bytes"},
		{"cpu1rate8", 0U, 0U, "a cpu node's clock-frequency is not 4 bytes"},
		{"nocpus", 300000000U, 150000000U, "no cpu node"},
		{"noperipheral", 300000000U, 150000000U, "no /clock-periph/clock-frequency"},
		{"peripheral8", 300000000U, 150000000U, "/clock-periph/clock-frequency is not 4 bytes"},
		{"peripheral8", 0U, 0U, "/clock-periph/clock-frequency is not 4 bytes"},
		{"serial8", 300000000U, 150000000U, "the serial port's clock-frequency is not 4 bytes"},
		{"serial8", 0U, 0U, "the serial port's clock-frequency is not 4 bytes"},
	};
	static unsigned char written[TREE_ROOM] __attribute__((aligned(8)));
	static unsigned char expected[TREE_ROOM] __attribute__((aligned(8)));
	static unsigned char untouched[TREE_ROOM] __attribute__((aligned(8)));
	struct mp1_fdt_rates rates;
	struct mp1_fdt_rates ignored;
	struct mp1_fdt_error error;
	char path[1024];
	char name[256];
	unsigned index;
	int status;

	/* Each rewrite against the tree whose source says the same. */
	for (index = 0; index < sizeof(writes) / sizeof(writes[0]); index++) {
		snprintf(name, sizeof(name), "rates %u and %u into %s", writes[index].cpu_hz, writes[index].peripheral_hz, writes[index].tree);
		status = fill_named(directory, writes[index].tree, writes[index].cpu_hz, writes[index].peripheral_hz, written, &rates, &error);
		check(status == MP1_FDT_OK, name);
		check(rates.cpu == writes[index].cpu && rates.peripheral == writes[index].peripheral, name);
		status = fill_named(directory, writes[index].expected, 0U, 0U, expected, &ignored, &error);
		check(status == MP1_FDT_OK, name);
		check(memcmp(written, expected, TREE_ROOM) == 0, name);
	}

	/* A refused tree has not been written to. */
	for (index = 0; index < sizeof(refusals) / sizeof(refusals[0]); index++) {
		snprintf(name, sizeof(name), "%s with rates %u: %s", refusals[index].tree, refusals[index].cpu_hz, refusals[index].how);
		status = fill_named(directory, refusals[index].tree, refusals[index].cpu_hz, refusals[index].peripheral_hz, written, &rates, &error);
		check(status == MP1_FDT_FAILED && strcmp(error.how, refusals[index].how) == 0, name);
		snprintf(path, sizeof(path), "%s/%s.dtb", directory, refusals[index].tree);
		memset(untouched, 0, TREE_ROOM);
		load_tree(path, untouched);
		check(memcmp(written, untouched, TREE_ROOM) == 0, name);
	}
}

/*
 * A reservation list that lies over a clock rate, and ends in zeros added
 * after the tree: the firmware would extend it over the tree, so the tree is
 * refused.
 */
static void
check_rate_overlap(
	const char *directory)
{
	static unsigned char blob[TREE_ROOM] __attribute__((aligned(8)));
	struct mp1_fdt_values values;
	struct mp1_fdt_rates rates;
	struct mp1_fdt_error error;
	struct zbl_fdt_property found;
	struct zbl_fdt_path node;
	uint32_t address_written;
	char text[64];
	char path[1024];
	uint32_t total;
	uint32_t list;
	size_t size;
	int status;
	int sound;

	/* The tree, and the place of its time base. */
	snprintf(path, sizeof(path), "%s/mp1.dtb", directory);
	memset(blob, 0, TREE_ROOM);
	size = load_tree(path, blob);
	node.text = text;
	node.bytes = sizeof(text);
	sound = zbl_fdt_find_property(blob, "/cpus", "timebase-frequency", &node, &found);
	check(sound && found.value != NULL, "the time base's place");
	if (!sound || found.value == NULL)
		return;

	/* The list starts over it, and the tree grows by zeros that end the list. */
	list = (uint32_t)(found.value - blob) & ~7U;
	total = (zbl_fdt_be32(blob + ZBL_FDT_HEADER_TOTALSIZE) + 7U) & ~7U;
	zbl_fdt_put_be32(blob + ZBL_FDT_HEADER_OFF_RESERVE, list);
	zbl_fdt_put_be32(blob + ZBL_FDT_HEADER_TOTALSIZE, total + 64U);
	size += 72U;
	check(zbl_fdt_check(blob, size) == ZBL_FDT_OK, "the header takes the moved list");

	/* The loader writes it and then finds that the firmware could not. */
	values.command_line = COMMAND_LINE;
	values.command_line_bytes = (uint32_t)strlen(COMMAND_LINE);
	values.has_ramdisk = 0U;
	values.ramdisk_start = 0U;
	values.ramdisk_end = 0U;
	values.cpu_hz = 300000000U;
	values.peripheral_hz = BUILT_PERIPHERAL_HZ;
	values.ethernet_address = NULL;
	status = mp1_fdt_fill(blob, size, &values, &rates, &address_written, &error);
	check(status == MP1_FDT_FAILED && strcmp(error.how, "damaged device tree") == 0, "a reservation list over a clock rate");
}

/*
 * Checks the writing of the Ethernet address: into a place of zeros, without
 * another change to the tree, and not over an address the tree gives.
 */
static void
check_ethernet_address(
	const char *directory)
{
	static const uint8_t given[MP1_ETHERNET_ADDRESS_BYTES] = { 0x02U, 0x4dU, 0xd9U, 0x98U, 0xccU, 0x6dU };
	static const uint8_t own[MP1_ETHERNET_ADDRESS_BYTES] = { 0U, 0U, 0U, 0U, 0U, 0x01U };
	static const uint8_t zeros[MP1_ETHERNET_ADDRESS_BYTES];
	static unsigned char plain[TREE_ROOM] __attribute__((aligned(8)));
	static unsigned char written[TREE_ROOM] __attribute__((aligned(8)));
	struct mp1_fdt_values values;
	struct mp1_fdt_rates rates;
	struct mp1_fdt_error error;
	struct zbl_fdt_property found;
	struct zbl_fdt_path node;
	uint32_t address_written;
	char text[64];
	char path[1024];
	size_t offset;
	size_t size;
	int status;
	int sound;

	/* The tree, and the place of the address, which is built as zeros. */
	snprintf(path, sizeof(path), "%s/mp1.dtb", directory);
	size = load_tree(path, plain);
	memcpy(written, plain, TREE_ROOM);
	node.text = text;
	node.bytes = sizeof(text);
	sound = zbl_fdt_find_property(plain, "/soc/ethernet@10040000", "local-mac-address", &node, &found);
	check(sound && found.value != NULL && found.length == MP1_ETHERNET_ADDRESS_BYTES, "the Ethernet address's place");
	if (!sound || found.value == NULL || found.length != MP1_ETHERNET_ADDRESS_BYTES)
		return;
	offset = (size_t)(found.value - plain);
	check(memcmp(plain + offset, zeros, sizeof(zeros)) == 0, "the tree is built with an address of zeros");

	/* The same filling without an address and with one. */
	values.command_line = COMMAND_LINE;
	values.command_line_bytes = (uint32_t)strlen(COMMAND_LINE);
	values.has_ramdisk = 0U;
	values.ramdisk_start = 0U;
	values.ramdisk_end = 0U;
	values.cpu_hz = BUILT_CPU_HZ;
	values.peripheral_hz = BUILT_PERIPHERAL_HZ;
	values.ethernet_address = NULL;
	status = mp1_fdt_fill(plain, size, &values, &rates, &address_written, &error);
	check(status == MP1_FDT_OK && address_written == 0U, "a filling without an address says so");
	check(memcmp(plain + offset, zeros, sizeof(zeros)) == 0, "without an address the zeros stay");
	values.ethernet_address = given;
	status = mp1_fdt_fill(written, size, &values, &rates, &address_written, &error);
	check(status == MP1_FDT_OK && address_written == 1U, "a filling with an address says so");
	check(memcmp(written + offset, given, sizeof(given)) == 0, "the address goes into the place of zeros");

	/* The address is all that differs between the two. */
	memcpy(plain + offset, given, sizeof(given));
	check(memcmp(plain, written, TREE_ROOM) == 0, "the address changes nothing else");

	/* An address the tree gives, though only its last byte is not zero, stays. */
	memcpy(written + offset, own, sizeof(own));
	status = mp1_fdt_fill(written, size, &values, &rates, &address_written, &error);
	check(status == MP1_FDT_OK && address_written == 0U, "a tree with its own address is not written");
	check(memcmp(written + offset, own, sizeof(own)) == 0, "the tree's own address stays");
}

/* The kernel's string length, which the drivers' reader uses, from the host's. */
size_t
kern_strlen(
	const char *string)
{
	/* The host's. */
	return strlen(string);
}

/* The kernel's byte compare, which the drivers' reader uses, from the host's. */
int
kern_memcmp(
	const void *first,
	const void *second,
	size_t bytes)
{
	/* The host's. */
	return memcmp(first, second, bytes);
}

/* Minimal FDT builder for synthetic simple-framebuffer test blobs. */
struct test_fdt {
	uint8_t struct_buf[1024];
	uint32_t struct_len;
	char strings_buf[512];
	uint32_t strings_len;
};

static void
tfdt_put32(
	uint8_t *dst,
	uint32_t val)
{
	dst[0] = (uint8_t)(val >> 24);
	dst[1] = (uint8_t)(val >> 16);
	dst[2] = (uint8_t)(val >> 8);
	dst[3] = (uint8_t)val;
}

static void
tfdt_emit32(
	struct test_fdt *f,
	uint32_t val)
{
	tfdt_put32(f->struct_buf + f->struct_len, val);
	f->struct_len += 4U;
}

static void
tfdt_emit_bytes(
	struct test_fdt *f,
	const void *data,
	uint32_t len)
{
	if (len != 0U)
		memcpy(f->struct_buf + f->struct_len, data, len);
	f->struct_len += len;
	while ((f->struct_len & 3U) != 0U)
		f->struct_buf[f->struct_len++] = 0U;
}

static uint32_t
tfdt_string(
	struct test_fdt *f,
	const char *name)
{
	uint32_t off;
	size_t len;

	off = f->strings_len;
	len = strlen(name) + 1U;
	memcpy(f->strings_buf + off, name, len);
	f->strings_len += (uint32_t)len;
	return off;
}

static void
tfdt_begin(
	struct test_fdt *f,
	const char *name)
{
	tfdt_emit32(f, 1U);
	tfdt_emit_bytes(f, name, (uint32_t)(strlen(name) + 1U));
}

static void
tfdt_end(
	struct test_fdt *f)
{
	tfdt_emit32(f, 2U);
}

static void
tfdt_prop_raw(
	struct test_fdt *f,
	const char *name,
	const void *data,
	uint32_t len)
{
	uint32_t nameoff;

	nameoff = tfdt_string(f, name);
	tfdt_emit32(f, 3U);
	tfdt_emit32(f, len);
	tfdt_emit32(f, nameoff);
	tfdt_emit_bytes(f, data, len);
}

static void
tfdt_prop_u32(
	struct test_fdt *f,
	const char *name,
	uint32_t val)
{
	uint8_t buf[4];

	tfdt_put32(buf, val);
	tfdt_prop_raw(f, name, buf, 4U);
}

static void
tfdt_prop_str(
	struct test_fdt *f,
	const char *name,
	const char *str)
{
	tfdt_prop_raw(f, name, str, (uint32_t)(strlen(str) + 1U));
}

static void
tfdt_prop_reg64(
	struct test_fdt *f,
	uint64_t base,
	uint64_t size)
{
	uint8_t buf[16];

	tfdt_put32(buf + 0, (uint32_t)(base >> 32));
	tfdt_put32(buf + 4, (uint32_t)base);
	tfdt_put32(buf + 8, (uint32_t)(size >> 32));
	tfdt_put32(buf + 12, (uint32_t)size);
	tfdt_prop_raw(f, "reg", buf, 16U);
}

static size_t
tfdt_finish(
	struct test_fdt *f,
	uint8_t *out)
{
	uint32_t off_rsv;
	uint32_t off_struct;
	uint32_t off_strings;
	uint32_t totalsize;

	tfdt_emit32(f, 9U);
	off_rsv = 40U;
	off_struct = off_rsv + 16U;
	off_strings = off_struct + f->struct_len;
	totalsize = off_strings + f->strings_len;
	memset(out, 0, totalsize);
	tfdt_put32(out + 0, 0xd00dfeedU);
	tfdt_put32(out + 4, totalsize);
	tfdt_put32(out + 8, off_struct);
	tfdt_put32(out + 12, off_strings);
	tfdt_put32(out + 16, off_rsv);
	tfdt_put32(out + 20, 17U);
	tfdt_put32(out + 24, 16U);
	tfdt_put32(out + 28, 0U);
	tfdt_put32(out + 32, f->strings_len);
	tfdt_put32(out + 36, f->struct_len);
	memcpy(out + off_struct, f->struct_buf, f->struct_len);
	memcpy(out + off_strings, f->strings_buf, f->strings_len);
	return totalsize;
}

static size_t
build_fb_dtb(
	uint8_t *out,
	const char *status,
	uint64_t base,
	uint64_t size,
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	const char *format)
{
	struct test_fdt f;

	memset(&f, 0, sizeof(f));
	tfdt_begin(&f, "");
	tfdt_prop_u32(&f, "#address-cells", 2U);
	tfdt_prop_u32(&f, "#size-cells", 2U);
	tfdt_begin(&f, "chosen");
	tfdt_prop_u32(&f, "#address-cells", 2U);
	tfdt_prop_u32(&f, "#size-cells", 2U);
	tfdt_begin(&f, "framebuffer@bfe00000");
	tfdt_prop_str(&f, "compatible", "simple-framebuffer");
	tfdt_prop_reg64(&f, base, size);
	tfdt_prop_u32(&f, "width", width);
	tfdt_prop_u32(&f, "height", height);
	tfdt_prop_u32(&f, "stride", stride);
	if (format != NULL)
		tfdt_prop_str(&f, "format", format);
	if (status != NULL)
		tfdt_prop_str(&f, "status", status);
	tfdt_end(&f);
	tfdt_end(&f);
	tfdt_end(&f);
	return tfdt_finish(&f, out);
}

/* Checks simple-framebuffer parsing and bootinfo intake rules. */
static void
check_simple_framebuffer(
	void)
{
	static uint8_t blob[2048] __attribute__((aligned(8)));
	static struct riscv64_fdt_info info;
	struct zbl6_riscv64_handoff handoff;
	const struct riscv64_framebuffer *fb;
	struct test_fdt f;
	size_t len;
	int status;

	/* status="okay" with x8r8g8b8 -> BGRX8888 taken. */
	len = build_fb_dtb(blob, "okay", 0xbfe00000ULL, 1228800ULL, 640U, 480U, 2560U, "x8r8g8b8");
	status = riscv64_fdt_parse(blob, len, &info);
	check(status == RISCV64_FDT_OK, "fb okay parses");
	check(info.framebuffer_base == 0xbfe00000ULL && info.framebuffer_size == 1228800ULL, "fb okay reg");
	check(info.framebuffer_width == 640U && info.framebuffer_height == 480U && info.framebuffer_stride == 2560U, "fb okay geometry");
	check(info.framebuffer_format == RISCV64_FDT_FB_FORMAT_BGRX8888, "fb okay format bgrx");
	riscv64_boot_record(0U, 0U, &info);
	fb = riscv64_boot_framebuffer();
	check(fb != NULL && fb->phys == 0xbfe00000ULL && fb->size == 1228800ULL &&
	      fb->width == 640U && fb->height == 480U && fb->pitch == 2560U &&
	      fb->format == KERN_BOOT_FRAMEBUFFER_BGRX8888, "bootinfo takes dt fb okay");

	/* status="ok" with x8b8g8r8 -> RGBX8888 taken. */
	len = build_fb_dtb(blob, "ok", 0xbfe00000ULL, 1228800ULL, 640U, 480U, 2560U, "x8b8g8r8");
	status = riscv64_fdt_parse(blob, len, &info);
	check(status == RISCV64_FDT_OK && info.framebuffer_format == RISCV64_FDT_FB_FORMAT_RGBX8888, "fb ok rgbx");
	riscv64_boot_record(0U, 0U, &info);
	fb = riscv64_boot_framebuffer();
	check(fb != NULL && fb->format == KERN_BOOT_FRAMEBUFFER_RGBX8888, "bootinfo takes dt fb ok");

	/* status="disabled" -> ignored, no framebuffer. */
	len = build_fb_dtb(blob, "disabled", 0xbfe00000ULL, 1228800ULL, 640U, 480U, 2560U, "x8r8g8b8");
	status = riscv64_fdt_parse(blob, len, &info);
	check(status == RISCV64_FDT_OK && info.framebuffer_size == 0ULL, "fb disabled ignored");
	riscv64_boot_record(0U, 0U, &info);
	check(riscv64_boot_framebuffer() == NULL, "bootinfo returns NULL when disabled");

	/* Loader handoff precedence: valid loader screen wins over DT screen. */
	len = build_fb_dtb(blob, "okay", 0xbfe00000ULL, 1228800ULL, 640U, 480U, 2560U, "x8r8g8b8");
	status = riscv64_fdt_parse(blob, len, &info);
	check(status == RISCV64_FDT_OK, "fb precedence parse");
	riscv64_boot_record(0U, 0U, &info);
	memset(&handoff, 0, sizeof(handoff));
	handoff.version = 2U;
	handoff.size = ZBL6_RISCV64_HANDOFF_V2_SIZE;
	handoff.framebuffer_phys = 0x90000000ULL;
	handoff.framebuffer_size = 1024ULL * 768ULL * 4ULL;
	handoff.framebuffer_width = 1024U;
	handoff.framebuffer_height = 768U;
	handoff.framebuffer_pitch = 4096U;
	handoff.framebuffer_format = KERN_BOOT_FRAMEBUFFER_BGRX8888;
	check(riscv64_boot_take_loader(&handoff) == RISCV64_LOADER_OK, "loader handoff valid");
	fb = riscv64_boot_framebuffer();
	check(fb != NULL && fb->phys == 0x90000000ULL && fb->width == 1024U, "loader handoff wins over dt");

	/* Loader handoff without screen falls back to DT screen. */
	riscv64_boot_record(0U, 0U, &info);
	memset(&handoff, 0, sizeof(handoff));
	handoff.version = 2U;
	handoff.size = ZBL6_RISCV64_HANDOFF_V2_SIZE;
	check(riscv64_boot_take_loader(&handoff) == RISCV64_LOADER_OK, "loader handoff empty screen");
	fb = riscv64_boot_framebuffer();
	check(fb != NULL && fb->phys == 0xbfe00000ULL && fb->width == 640U, "dt fb used when loader has none");

	/* Loader handoff with refused screen does not silently substitute DT screen. */
	riscv64_boot_record(0U, 0U, &info);
	memset(&handoff, 0, sizeof(handoff));
	handoff.version = 2U;
	handoff.size = ZBL6_RISCV64_HANDOFF_V2_SIZE;
	handoff.framebuffer_phys = 0x90000000ULL;
	handoff.framebuffer_size = 4096ULL;
	handoff.framebuffer_width = 1024U;
	handoff.framebuffer_height = 768U;
	handoff.framebuffer_pitch = 100U;
	handoff.framebuffer_format = KERN_BOOT_FRAMEBUFFER_BGRX8888;
	check(riscv64_boot_take_loader(&handoff) == RISCV64_LOADER_OK, "loader handoff refused screen");
	check(riscv64_boot_framebuffer() == NULL, "refused loader screen stays refused");

	/* Malformed: unsupported format, zero dims, short/unaligned stride, short size, overflow. */
	len = build_fb_dtb(blob, "okay", 0xbfe00000ULL, 1228800ULL, 640U, 480U, 2560U, "r5g6b5");
	riscv64_fdt_parse(blob, len, &info);
	riscv64_boot_record(0U, 0U, &info);
	check(riscv64_boot_framebuffer() == NULL, "unsupported format rejected");

	len = build_fb_dtb(blob, "okay", 0xbfe00000ULL, 1228800ULL, 0U, 480U, 2560U, "x8r8g8b8");
	riscv64_fdt_parse(blob, len, &info);
	riscv64_boot_record(0U, 0U, &info);
	check(riscv64_boot_framebuffer() == NULL, "zero width rejected");

	len = build_fb_dtb(blob, "okay", 0xbfe00000ULL, 1228800ULL, 640U, 480U, 2556U, "x8r8g8b8");
	riscv64_fdt_parse(blob, len, &info);
	riscv64_boot_record(0U, 0U, &info);
	check(riscv64_boot_framebuffer() == NULL, "short stride rejected");

	len = build_fb_dtb(blob, "okay", 0xbfe00000ULL, 1228800ULL, 640U, 480U, 2562U, "x8r8g8b8");
	riscv64_fdt_parse(blob, len, &info);
	riscv64_boot_record(0U, 0U, &info);
	check(riscv64_boot_framebuffer() == NULL, "unaligned stride rejected");

	len = build_fb_dtb(blob, "okay", 0xbfe00000ULL, 1228799ULL, 640U, 480U, 2560U, "x8r8g8b8");
	riscv64_fdt_parse(blob, len, &info);
	riscv64_boot_record(0U, 0U, &info);
	check(riscv64_boot_framebuffer() == NULL, "short size rejected");

	len = build_fb_dtb(blob, "okay", 0xfffffffffffff000ULL, 1228800ULL, 640U, 480U, 2560U, "x8r8g8b8");
	riscv64_fdt_parse(blob, len, &info);
	riscv64_boot_record(0U, 0U, &info);
	check(riscv64_boot_framebuffer() == NULL, "address overflow rejected");

	/* Disabled first node skipped, second enabled node taken. */
	memset(&f, 0, sizeof(f));
	tfdt_begin(&f, "");
	tfdt_prop_u32(&f, "#address-cells", 2U);
	tfdt_prop_u32(&f, "#size-cells", 2U);
	tfdt_begin(&f, "chosen");
	tfdt_prop_u32(&f, "#address-cells", 2U);
	tfdt_prop_u32(&f, "#size-cells", 2U);
	tfdt_begin(&f, "framebuffer@1");
	tfdt_prop_str(&f, "compatible", "simple-framebuffer");
	tfdt_prop_reg64(&f, 0x90000000ULL, 1228800ULL);
	tfdt_prop_u32(&f, "width", 640U);
	tfdt_prop_u32(&f, "height", 480U);
	tfdt_prop_u32(&f, "stride", 2560U);
	tfdt_prop_str(&f, "format", "x8r8g8b8");
	tfdt_prop_str(&f, "status", "disabled");
	tfdt_end(&f);
	tfdt_begin(&f, "framebuffer@2");
	tfdt_prop_str(&f, "compatible", "simple-framebuffer");
	tfdt_prop_reg64(&f, 0xbfe00000ULL, 1228800ULL);
	tfdt_prop_u32(&f, "width", 640U);
	tfdt_prop_u32(&f, "height", 480U);
	tfdt_prop_u32(&f, "stride", 2560U);
	tfdt_prop_str(&f, "format", "a8r8g8b8");
	tfdt_prop_str(&f, "status", "okay");
	tfdt_end(&f);
	tfdt_end(&f);
	tfdt_end(&f);
	len = tfdt_finish(&f, blob);
	status = riscv64_fdt_parse(blob, len, &info);
	check(status == RISCV64_FDT_OK && info.framebuffer_base == 0xbfe00000ULL &&
	      info.framebuffer_format == RISCV64_FDT_FB_FORMAT_BGRX8888, "second enabled fb taken after disabled first");
}

/* Host stubs for bootinfo.c and loader.c. */
void *
hal_memset(
	void *dst,
	int value,
	size_t bytes)
{
	return memset(dst, value, bytes);
}

void *
hal_memcpy(
	void *dst,
	const void *src,
	size_t bytes)
{
	return memcpy(dst, src, bytes);
}

int
hal_printf(
	const char *format,
	...)
{
	(void)format;
	return 0;
}

void *
riscv64_board_handoff(
	const char *name)
{
	(void)name;
	return NULL;
}

const struct drv_early_text *
riscv64_cons_early_text(
	void)
{
	return NULL;
}
