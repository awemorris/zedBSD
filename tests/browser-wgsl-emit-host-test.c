/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The common part of the translation's host test: the checks' count, the
 * modules kept for spirv-val and read by the drivers' front ends, and the run
 * of every case file.
 *
 * usage: test MODULES SHADERS
 *   MODULES  the directory each module is written into for spirv-val
 *   SHADERS  the directory holding the modules glslc made
 * The exit status is 0 when every check passed, 3 when they passed but no
 * module could be run on a device, 1 when a check failed.
 */

#include "browser-wgsl-emit-host-test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The largest module the test loads, in words, and how many it loads. */
#define HOST_MODULE_WORDS	(1U << 16)
#define HOST_MODULES		32U

/* The most characters of a path. */
#define HOST_PATH		1024U

/* The case files, run in order; a bundle adds its function here. */
static void (*const host_cases[])(void) = {
	emit_tools_cases
};

/* The directory of the modules kept for spirv-val and the one of glslc's, from the command line. */
static const char *host_modules;
static const char *host_shaders;

/* The checks made and failed. */
static unsigned host_checks;
static unsigned host_failures;

/* Whether lavapipe is there. */
static int host_device;

/* The modules emit_load handed out, kept until the end, and how many. */
static uint32_t *host_loaded[HOST_MODULES];
static unsigned host_loaded_count;

/* How many modules were kept, which numbers their files. */
static unsigned host_kept;

/*
 * Runs every case file and reports the count.
 */
int
main(
	int argc,
	char **argv)
{
	size_t index;
	unsigned loaded;
	int validating;

	/* The two directories. */
	if (argc != 3) {
		fprintf(stderr, "usage: %s MODULES SHADERS\n", argv[0]);
		return 1;
	}
	host_modules = argv[1];
	host_shaders = argv[2];

	/* The device, where the host has lavapipe. */
	host_device = emit_device_open();
	if (!host_device)
		printf("NOT RUN: no lavapipe on this host\n");
	validating = emit_device_validating();
	if (host_device && !validating)
		printf("NOT RUN: no validation layer on this host\n");

	/* Every case file. */
	for (index = 0U; index < sizeof(host_cases) / sizeof(host_cases[0]); index++)
		host_cases[index]();

	/* The device and the loaded modules let go. */
	if (host_device)
		emit_device_close();
	for (loaded = 0U; loaded < host_loaded_count; loaded++)
		free(host_loaded[loaded]);

	/* The counts. */
	printf("%u checks, %u failed\n", host_checks, host_failures);
	if (host_failures != 0U)
		return 1;
	if (!host_device)
		return 3;

	/* Succeeded: every check passed. */
	return 0;
}

/*
 * Counts one check.
 */
void
emit_check(
	const char *name,
	int passed,
	const char *detail)
{
	/* A failure prints what was seen. */
	host_checks++;
	if (!passed) {
		host_failures++;
		printf("FAIL %s: %s\n", name, detail);
	}
}

/*
 * Lets the next module's front ends refuse it with this reason.
 */
void
emit_driver_refuses(
	const char *reason)
{
	/* The front ends keep the allowance until the next module. */
	emit_front_allow(reason);
}

/*
 * Keeps a module for spirv-val and reads it with every driver's front end.
 */
int
emit_module(
	const char *name,
	const uint32_t *words,
	size_t count,
	int stage)
{
	char path[HOST_PATH];
	char check[HOST_PATH];
	char detail[HOST_PATH];
	const char *driver;
	const char *reason;
	FILE *file;
	size_t written;
	int status;
	int closed;

	/* The file spirv-val reads at the end. */
	host_kept++;
	(void)snprintf(path, sizeof(path), "%s/%03u-%s.spv", host_modules, host_kept, name);
	written = 0U;
	file = fopen(path, "wb");
	if (file != NULL) {
		written = fwrite(words, sizeof(uint32_t), count, file);
		closed = fclose(file);
		if (closed != 0)
			written = 0U;
	}
	(void)snprintf(check, sizeof(check), "%s is kept", name);
	emit_check(check, written == count, path);

	/* The front ends. */
	driver = NULL;
	reason = NULL;
	status = emit_front_read(words, count, stage, &driver, &reason);
	(void)snprintf(check, sizeof(check), "%s passes the drivers", name);
	(void)snprintf(detail, sizeof(detail), "%s: %s", driver != NULL ? driver : "-", reason != NULL ? reason : "-");
	emit_check(check, status == 0, detail);
	if (status != 0)
		return 0;

	/* Succeeded: every driver takes it. */
	return 1;
}

/*
 * Reads the module of this name that glslc made.
 */
const uint32_t *
emit_load(
	const char *name,
	size_t *count)
{
	char path[HOST_PATH];
	uint32_t *words;
	FILE *file;
	size_t read;

	/* The words, from the file the script made. */
	words = NULL;
	read = 0U;
	(void)snprintf(path, sizeof(path), "%s/%s.spv", host_shaders, name);
	file = fopen(path, "rb");
	if (file != NULL && host_loaded_count < HOST_MODULES) {
		words = malloc(HOST_MODULE_WORDS * sizeof(uint32_t));
		if (words != NULL)
			read = fread(words, sizeof(uint32_t), HOST_MODULE_WORDS, file);
	}
	if (file != NULL)
		(void)fclose(file);

	/* Nothing read is a failed check. */
	if (read == 0U) {
		free(words);
		emit_check(name, 0, "the module was not made");
		return NULL;
	}

	/* Succeeded: the module, freed at the end. */
	host_loaded[host_loaded_count] = words;
	host_loaded_count++;
	*count = read;
	return words;
}

/*
 * Tells whether lavapipe is there.
 */
int
emit_with_device(void)
{
	/* Set when the device was opened. */
	return host_device;
}
