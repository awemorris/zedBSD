/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of device tree cell-count bounds in the PCI and platform drivers.
 *
 * Each driver is exercised against both a well-formed device tree and trees
 * carrying out-of-range #interrupt-cells, #address-cells, #clock-cells, or
 * #reset-cells values, verifying that valid trees succeed and out-of-range
 * cell counts are rejected with the expected error code.
 *
 * Build and run with tests/dtb-cells-bounds-host-test.sh.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/generic/fdt.h>
#include <drivers/pci/pci.h>
#include <drivers/pci/pci-brcmstb.h>
#include <drivers/pci/pci-ecam-fdt.h>
#include <drivers/pci/pci-plda.h>
#include <drivers/platform/rpi5/rp1.h>
#include <kern/device-io.h>
#include <kern/klog.h>
#include <kern/lock.h>
#include <kern/pmem.h>

/* Thin wrappers compiled with the static-only platform driver readers. */
int test_vf2_input_rate(const void *blob, size_t size, const char *compatible, const char *input, uint64_t *rate);
int test_vf2_lookup_specifier(const struct drv_fdt *fdt, uint32_t node, const char *list, const char *cells_name, unsigned position, uint32_t *index);
int test_hdmi_einval(void);
int test_hdmi_find_entry(const struct drv_fdt *fdt, uint32_t node, const char *list, const char *cells, unsigned wanted, uint32_t *provider, uint32_t *argument);
int test_pcie_find_reset(const struct drv_fdt *fdt, uint32_t node, const char *name, uint32_t *controller, uint32_t *line);

/* Sentinel returned by kern_device_map so drv_rp1_init stops right after read_window(). */
#define TEST_MAP_STOP	999

/* Test counters. */
static int test_checks;
static int test_failures;

/* Minimal kernel support stubs for host execution of the FDT readers. */
void *
kern_memset(
	void *dest,
	int value,
	size_t count)
{
	return memset(dest, value, count);
}

void *
kern_memcpy(
	void *dest,
	const void *src,
	size_t count)
{
	return memcpy(dest, src, count);
}

int
kern_memcmp(
	const void *left,
	const void *right,
	size_t count)
{
	return memcmp(left, right, count);
}

size_t
kern_strlen(
	const char *text)
{
	return strlen(text);
}

int
kern_strcmp(
	const char *left,
	const char *right)
{
	return strcmp(left, right);
}

int
kern_strncmp(
	const char *left,
	const char *right,
	size_t count)
{
	return strncmp(left, right, count);
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	(void)log_class;
	(void)format;
}

void *
kern_pmem_to_kernel(
	kern_physaddr_t phys)
{
	return (void *)(uintptr_t)phys;
}

int
kern_device_map(
	uint64_t base,
	size_t size,
	unsigned attributes,
	void **mapped)
{
	(void)base;
	(void)size;
	(void)attributes;
	(void)mapped;
	return TEST_MAP_STOP;
}

int
kern_device_unmap(
	void *address,
	size_t size)
{
	(void)address;
	(void)size;
	return 0;
}

uint8_t
kern_mmio_read8(
	const volatile void *address)
{
	(void)address;
	return 0;
}

uint16_t
kern_mmio_read16(
	const volatile void *address)
{
	(void)address;
	return 0;
}

uint32_t
kern_mmio_read32(
	const volatile void *address)
{
	(void)address;
	return 0;
}

void
kern_mmio_write8(
	volatile void *address,
	uint8_t value)
{
	(void)address;
	(void)value;
}

void
kern_mmio_write16(
	volatile void *address,
	uint16_t value)
{
	(void)address;
	(void)value;
}

void
kern_mmio_write32(
	volatile void *address,
	uint32_t value)
{
	(void)address;
	(void)value;
}

void
kern_usleep_range(
	uint64_t minimum_us,
	uint64_t maximum_us)
{
	(void)minimum_us;
	(void)maximum_us;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)lock;
	(void)flags;
}

struct drv_pci_bus *
drv_pci_device_bus(
	const struct drv_pci_device *device)
{
	(void)device;
	return NULL;
}

struct drv_pci_bus *
drv_pci_bus_parent(
	const struct drv_pci_bus *bus)
{
	(void)bus;
	return NULL;
}

struct drv_pci_device *
drv_pci_bus_bridge(
	const struct drv_pci_bus *bus)
{
	(void)bus;
	return NULL;
}

void
drv_pci_device_address(
	const struct drv_pci_device *device,
	struct drv_pci_address *address)
{
	(void)device;
	if (address != NULL)
		memset(address, 0, sizeof(*address));
}

int
drv_pci_device_config_read8(
	struct drv_pci_device *device,
	unsigned offset,
	uint8_t *value)
{
	(void)device;
	(void)offset;
	*value = 0;
	return ENOTSUP;
}

int
drv_pci_device_config_read16(
	struct drv_pci_device *device,
	unsigned offset,
	uint16_t *value)
{
	(void)device;
	(void)offset;
	*value = 0;
	return ENOTSUP;
}

int
drv_pci_device_find_capability(
	struct drv_pci_device *device,
	uint8_t capability,
	unsigned *offset)
{
	(void)device;
	(void)capability;
	(void)offset;
	return ENOENT;
}

/* Records one check outcome. */
static void
check(
	const char *label,
	int actual,
	int expected)
{
	test_checks++;
	if (actual == expected)
		return;
	test_failures++;
	printf("FAIL: %s: got %d, expected %d\n", label, actual, expected);
}

/* Loads a compiled DTB file from disk into a heap buffer of its exact size. */
static uint8_t *
load_dtb(
	const char *dir,
	const char *name,
	size_t *out_size)
{
	char path[512];
	FILE *fp;
	long size;
	uint8_t *buf;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	fp = fopen(path, "rb");
	if (fp == NULL) {
		printf("FAIL: cannot open %s\n", path);
		test_failures++;
		return NULL;
	}
	if (fseek(fp, 0, SEEK_END) != 0) {
		fclose(fp);
		return NULL;
	}
	size = ftell(fp);
	if (size <= 0 || fseek(fp, 0, SEEK_SET) != 0) {
		fclose(fp);
		return NULL;
	}
	buf = (uint8_t *)malloc((size_t)size);
	if (buf == NULL) {
		fclose(fp);
		return NULL;
	}
	if (fread(buf, 1U, (size_t)size, fp) != (size_t)size) {
		free(buf);
		fclose(fp);
		return NULL;
	}
	fclose(fp);
	*out_size = (size_t)size;
	return buf;
}

/* Opens a DTB file and locates a node by compatible string. */
static int
open_node(
	const char *dir,
	const char *name,
	const char *compatible,
	uint8_t **blob_out,
	size_t *size_out,
	struct drv_fdt *fdt,
	uint32_t *node)
{
	uint8_t *blob;
	size_t size;
	int error;

	blob = load_dtb(dir, name, &size);
	if (blob == NULL)
		return ENOENT;
	error = drv_fdt_open(fdt, blob, size);
	if (error != 0) {
		free(blob);
		return error;
	}
	error = drv_fdt_find_compatible(fdt, compatible, 0U, node);
	if (error != 0) {
		free(blob);
		return error;
	}
	*blob_out = blob;
	*size_out = size;
	return 0;
}

/* Exercises pci-ecam-fdt.c describe_interrupts(). */
static void
run_ecam_tests(
	const char *dir)
{
	static const struct {
		const char *file;
		const char *label;
		int expected;
	} cases[] = {
		{ "ecam-valid.dtb", "pci-ecam-fdt valid interrupt-map", 0 },
		{ "ecam-child-cap.dtb", "pci-ecam-fdt #interrupt-cells above cap", EINVAL },
		{ "ecam-child-wrap.dtb", "pci-ecam-fdt #interrupt-cells 32-bit wrap", EINVAL },
		{ "ecam-ctrl-cap.dtb", "pci-ecam-fdt controller #address-cells above cap", EINVAL },
		{ "ecam-ctrl-wrap.dtb", "pci-ecam-fdt controller #address-cells 32-bit wrap", EINVAL },
	};
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		uint8_t *blob;
		size_t size;
		struct drv_fdt fdt;
		uint32_t node;
		struct drv_pci_ecam_fdt_config config;
		int error;

		error = open_node(dir, cases[i].file, "pci-host-ecam-generic", &blob, &size, &fdt, &node);
		if (error != 0) {
			check(cases[i].label, error, cases[i].expected);
			continue;
		}
		error = drv_pci_ecam_fdt_describe(&fdt, node, &config);
		check(cases[i].label, error, cases[i].expected);
		free(blob);
	}
}

/* Exercises pci-plda.c describe_interrupts(). */
static void
run_plda_tests(
	const char *dir)
{
	static const struct {
		const char *file;
		const char *label;
		int expected;
	} cases[] = {
		{ "plda-valid.dtb", "pci-plda valid interrupt-map", 0 },
		{ "plda-child-cap.dtb", "pci-plda #interrupt-cells above cap", EINVAL },
		{ "plda-child-wrap.dtb", "pci-plda #interrupt-cells 32-bit wrap", EINVAL },
		{ "plda-ctrl-cap.dtb", "pci-plda controller #address-cells above cap", EINVAL },
		{ "plda-ctrl-wrap.dtb", "pci-plda controller #address-cells 32-bit wrap", EINVAL },
	};
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		uint8_t *blob;
		size_t size;
		struct drv_fdt fdt;
		uint32_t node;
		struct drv_pci_plda_config config;
		int error;

		error = open_node(dir, cases[i].file, "starfive,jh7110-pcie", &blob, &size, &fdt, &node);
		if (error != 0) {
			check(cases[i].label, error, cases[i].expected);
			continue;
		}
		error = drv_pci_plda_describe(&fdt, node, &config);
		check(cases[i].label, error, cases[i].expected);
		free(blob);
	}
}

/* Exercises pci-brcmstb.c describe_interrupts(). */
static void
run_brcmstb_tests(
	const char *dir)
{
	static const struct {
		const char *file;
		const char *label;
		int expected;
	} cases[] = {
		{ "brcmstb-valid.dtb", "pci-brcmstb valid interrupt-map", 0 },
		{ "brcmstb-child-cap.dtb", "pci-brcmstb #interrupt-cells above cap", EINVAL },
		{ "brcmstb-child-wrap.dtb", "pci-brcmstb #interrupt-cells 32-bit wrap", EINVAL },
		{ "brcmstb-ctrl-addr-cap.dtb", "pci-brcmstb controller #address-cells above cap", EINVAL },
		{ "brcmstb-ctrl-addr-wrap.dtb", "pci-brcmstb controller #address-cells 32-bit wrap", EINVAL },
		{ "brcmstb-ctrl-irq-cap.dtb", "pci-brcmstb controller #interrupt-cells above cap", EINVAL },
		{ "brcmstb-ctrl-irq-wrap.dtb", "pci-brcmstb controller #interrupt-cells 32-bit wrap", EINVAL },
	};
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		uint8_t *blob;
		size_t size;
		struct drv_fdt fdt;
		uint32_t node;
		struct drv_pci_brcmstb_config config;
		int error;

		error = open_node(dir, cases[i].file, "brcm,bcm2711-pcie", &blob, &size, &fdt, &node);
		if (error != 0) {
			check(cases[i].label, error, cases[i].expected);
			continue;
		}
		error = drv_pci_brcmstb_describe(&fdt, node, &config);
		check(cases[i].label, error, cases[i].expected);
		free(blob);
	}
}

/* Exercises vf2-crg.c input_rate() and lookup_specifier(). */
static void
run_vf2_crg_tests(
	const char *dir)
{
	static const struct {
		const char *file;
		const char *label;
		int expected;
	} input_cases[] = {
		{ "vf2-input-valid.dtb", "vf2-crg input_rate valid clock", 0 },
		{ "vf2-input-cap.dtb", "vf2-crg input_rate #clock-cells above cap", EINVAL },
		{ "vf2-input-wrap.dtb", "vf2-crg input_rate #clock-cells 32-bit wrap", EINVAL },
	};
	static const struct {
		const char *file;
		const char *label;
		int expected;
	} spec_cases[] = {
		{ "vf2-spec-valid.dtb", "vf2-crg lookup_specifier valid entry", 0 },
		{ "vf2-spec-cap.dtb", "vf2-crg lookup_specifier #clock-cells above cap", EINVAL },
		{ "vf2-spec-wrap.dtb", "vf2-crg lookup_specifier #clock-cells 32-bit wrap", EINVAL },
	};
	size_t i;

	for (i = 0; i < sizeof(input_cases) / sizeof(input_cases[0]); i++) {
		uint8_t *blob;
		size_t size;
		uint64_t rate;
		int error;

		blob = load_dtb(dir, input_cases[i].file, &size);
		if (blob == NULL)
			continue;
		rate = 0;
		error = test_vf2_input_rate(blob, size, "starfive,jh7110-syscrg", "osc", &rate);
		check(input_cases[i].label, error, input_cases[i].expected);
		free(blob);
	}

	for (i = 0; i < sizeof(spec_cases) / sizeof(spec_cases[0]); i++) {
		uint8_t *blob;
		size_t size;
		struct drv_fdt fdt;
		uint32_t node;
		uint32_t index;
		int error;

		error = open_node(dir, spec_cases[i].file, "test,consumer", &blob, &size, &fdt, &node);
		if (error != 0) {
			check(spec_cases[i].label, error, spec_cases[i].expected);
			continue;
		}
		index = 0;
		error = test_vf2_lookup_specifier(&fdt, node, "clocks", "#clock-cells", 1U, &index);
		check(spec_cases[i].label, error, spec_cases[i].expected);
		free(blob);
	}
}

/* Exercises rpi5-hdmi-audio.c find_entry(). */
static void
run_hdmi_audio_tests(
	const char *dir)
{
	int hdmi_einval;
	struct {
		const char *file;
		const char *label;
		int expected;
	} cases[3];
	size_t i;

	hdmi_einval = test_hdmi_einval();
	cases[0].file = "hdmi-valid.dtb";
	cases[0].label = "rpi5-hdmi-audio find_entry valid list";
	cases[0].expected = 0;
	cases[1].file = "hdmi-cap.dtb";
	cases[1].label = "rpi5-hdmi-audio find_entry cells above cap";
	cases[1].expected = hdmi_einval;
	cases[2].file = "hdmi-wrap.dtb";
	cases[2].label = "rpi5-hdmi-audio find_entry cells 32-bit wrap";
	cases[2].expected = hdmi_einval;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		uint8_t *blob;
		size_t size;
		struct drv_fdt fdt;
		uint32_t node;
		uint32_t provider;
		uint32_t argument;
		int error;

		error = open_node(dir, cases[i].file, "test,hdmi", &blob, &size, &fdt, &node);
		if (error != 0) {
			check(cases[i].label, error, cases[i].expected);
			continue;
		}
		provider = 0;
		argument = 0;
		error = test_hdmi_find_entry(&fdt, node, "clocks", "#clock-cells", 1U, &provider, &argument);
		check(cases[i].label, error, cases[i].expected);
		free(blob);
	}
}

/* Exercises rpi5-pcie.c find_reset(). */
static void
run_rpi5_pcie_tests(
	const char *dir)
{
	static const struct {
		const char *file;
		const char *label;
		int expected;
	} cases[] = {
		{ "pcie-reset-valid.dtb", "rpi5-pcie find_reset valid list", 0 },
		{ "pcie-reset-cap.dtb", "rpi5-pcie find_reset #reset-cells above cap", EINVAL },
		{ "pcie-reset-wrap.dtb", "rpi5-pcie find_reset #reset-cells 32-bit wrap", EINVAL },
	};
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		uint8_t *blob;
		size_t size;
		struct drv_fdt fdt;
		uint32_t node;
		uint32_t controller;
		uint32_t line;
		int error;

		error = open_node(dir, cases[i].file, "test,pcie-reset", &blob, &size, &fdt, &node);
		if (error != 0) {
			check(cases[i].label, error, cases[i].expected);
			continue;
		}
		controller = 0;
		line = 0;
		error = test_pcie_find_reset(&fdt, node, "bridge", &controller, &line);
		check(cases[i].label, error, cases[i].expected);
		free(blob);
	}
}

/* Exercises rp1.c read_window() via drv_rp1_init(). */
static void
run_rp1_tests(
	const char *dir)
{
	static const struct {
		const char *file;
		const char *label;
		int expected;
	} cases[] = {
		{ "rp1-valid.dtb", "rp1 read_window valid parent_cells", TEST_MAP_STOP },
		{ "rp1-zero.dtb", "rp1 read_window parent_cells == 0", ERANGE },
		{ "rp1-cap.dtb", "rp1 read_window parent_cells != 3", ERANGE },
		{ "rp1-wrap.dtb", "rp1 read_window parent_cells 32-bit wrap", ERANGE },
	};
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		uint8_t *blob;
		size_t size;
		int error;

		blob = load_dtb(dir, cases[i].file, &size);
		if (blob == NULL)
			continue;
		error = drv_rp1_init((uint64_t)(uintptr_t)blob);
		check(cases[i].label, error, cases[i].expected);
		free(blob);
	}
}

int
main(
	int argc,
	char **argv)
{
	const char *dir;

	if (argc != 2) {
		fprintf(stderr, "usage: %s DTB_DIR\n", argv[0]);
		return 2;
	}
	dir = argv[1];

	run_ecam_tests(dir);
	run_plda_tests(dir);
	run_brcmstb_tests(dir);
	run_vf2_crg_tests(dir);
	run_hdmi_audio_tests(dir);
	run_rpi5_pcie_tests(dir);
	run_rp1_tests(dir);

	if (test_failures != 0) {
		printf("dtb-cells-bounds-host-test: FAIL (%d of %d)\n", test_failures, test_checks);
		return 1;
	}
	printf("dtb-cells-bounds-host-test: PASS (%d checks)\n", test_checks);
	return 0;
}
