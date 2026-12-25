/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the Moonphaser SoC v1 device tree (mk/platform-mp1/mp1.dts).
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
 *   mp1-fdt-host-test mp1.dtb coherent.dtb silent.dtb
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/generic/fdt.h>
#include <uapi/errno.h>

#include "hal/riscv64/fdt.h"
#include "bootloader/common/fdt-walk.h"
#include "bootloader/mp1/fdt-fill.h"
#include "bootloader/sbi/sbi.h"

/* The room a tree is loaded into, the firmware's place for it. */
#define TREE_ROOM		0x80000U

/* The command line and ramdisk the loader is given in this check. */
#define COMMAND_LINE		"rootpart=PARTLABEL=zedBSD-root cpus=1"
#define RAMDISK_START		0x88000000ULL
#define RAMDISK_END		0x89200000ULL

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
	struct mp1_fdt_error error;
	size_t size;
	size_t coherent_size;
	size_t silent_size;
	int status;

	/* Requires the three trees. */
	if (argc != 4) {
		fprintf(stderr, "usage: mp1-fdt-host-test mp1.dtb coherent.dtb silent.dtb\n");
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
	status = mp1_fdt_fill(filled, size, &values, &error);
	check(status == MP1_FDT_OK, "the loader fills the tree");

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
