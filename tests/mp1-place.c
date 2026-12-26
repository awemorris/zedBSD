/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Loads a card image with the loader's own plan (boot-plan.c) on a host and
 * writes what it put in memory, so that another machine model can be given it.
 *
 *     mp1-place IMAGE OUTDIR
 *
 * OUTDIR gets sbi.bin, dtb.bin, kernel-0x80200000.bin (from 0x80200000 to the
 * end of the last segment, the gaps zero), ramdisk.bin when there is one, and
 * layout.txt with one line "address bytes file" for each.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "boot-plan.h"

/* The most ranges one load asks for: the SBI, the tree, the segments, the ramdisk. */
#define PLACE_RANGES		(3U + ZBL_ELF_MAX_SEGMENTS)

/* The kernel's window, which its segments are gathered into. */
#define PLACE_KERNEL_WINDOW	0x01000000ULL

/* One range outside the kernel's window: the SBI, the tree or the ramdisk. */
struct place_range {
	uint64_t physical;
	uint64_t bytes;
	uint8_t *data;
};

/* What the load has asked for, and the card image it reads. */
struct place {
	FILE *image;
	struct place_range range[PLACE_RANGES];
	unsigned ranges;
	uint8_t *kernel;
	uint64_t kernel_end;
};

static int place_read(void *context, uint64_t lba, uint32_t blocks, void *buffer);
static void *place_memory(void *context, uint64_t physical, uint64_t bytes);
static void place_note(void *context, const char *what, uint64_t bytes);
static int place_write(const char *directory, const char *name, const uint8_t *data, uint64_t bytes, uint64_t physical, FILE *layout);
static const char *place_name(uint64_t physical);
static void place_sort(struct place *place);

/*
 * Loads the image and writes the files.
 */
int
main(
	int argc,
	char **argv)
{
	static struct mp1_boot_state state;
	struct mp1_boot_target target;
	struct mp1_boot_failure failure;
	struct place place;
	const struct place_range *range;
	char path[1024];
	FILE *layout;
	unsigned index;
	int status;
	int error;

	/* The image and the directory are the arguments. */
	if (argc != 3) {
		fprintf(stderr, "usage: %s IMAGE OUTDIR\n", argv[0]);
		return 2;
	}

	/* Opens the card image. */
	memset(&place, 0, sizeof(place));
	place.image = fopen(argv[1], "rb");
	if (place.image == NULL) {
		perror(argv[1]);
		return 1;
	}

	/* The kernel's window starts as zeros. */
	place.kernel = calloc(1, PLACE_KERNEL_WINDOW);
	if (place.kernel == NULL) {
		perror("calloc");
		return 1;
	}

	/* Loads it as stage 2 does. */
	target.read = place_read;
	target.read_context = &place;
	target.memory = place_memory;
	target.memory_context = &place;
	target.note = place_note;
	target.note_context = &place;

	/* A host reports no clock rates of the SoC, so the tree keeps its own. */
	target.cpu_hz = 0U;
	target.peripheral_hz = 0U;
	status = mp1_boot_load(&state, &target, &failure);
	if (status != MP1_BOOT_OK) {
		fprintf(stderr, "mp1-place: 0x%X %s: %s\n", failure.led, failure.what, failure.how);
		return 1;
	}

	/* Writes the layout and every range, in the order of the addresses. */
	snprintf(path, sizeof(path), "%s/layout.txt", argv[2]);
	layout = fopen(path, "w");
	if (layout == NULL) {
		perror(path);
		return 1;
	}

	/* The load asked for the tree before the SBI firmware. */
	place_sort(&place);

	/* The SBI firmware and the tree come before the kernel. */
	for (index = 0; index < place.ranges; index++) {
		range = &place.range[index];
		if (range->physical >= MP1_KERNEL_ADDRESS)
			continue;

		error = place_write(argv[2], place_name(range->physical), range->data, range->bytes, range->physical, layout);
		if (error != 0)
			return 1;
	}

	/* The kernel's window as one flat file. */
	error = place_write(argv[2], "kernel-0x80200000.bin", place.kernel, place.kernel_end - MP1_KERNEL_ADDRESS, MP1_KERNEL_ADDRESS, layout);
	if (error != 0)
		return 1;

	/* The ramdisk comes after it. */
	for (index = 0; index < place.ranges; index++) {
		range = &place.range[index];
		if (range->physical < MP1_KERNEL_ADDRESS)
			continue;

		error = place_write(argv[2], place_name(range->physical), range->data, range->bytes, range->physical, layout);
		if (error != 0)
			return 1;
	}

	/* Closes the layout; a failed write must not pass. */
	error = fclose(layout);
	if (error != 0) {
		perror(path);
		return 1;
	}

	/* Releases what the load took. */
	for (index = 0; index < place.ranges; index++)
		free(place.range[index].data);
	free(place.kernel);
	fclose(place.image);

	/* Succeeded: the files are written. */
	return 0;
}

/* Reads blocks of the card image. */
static int
place_read(
	void *context,
	uint64_t lba,
	uint32_t blocks,
	void *buffer)
{
	struct place *place;
	size_t count;
	int error;

	/* Moves to the block and reads the whole run. */
	place = context;
	error = fseek(place->image, (long)(lba * MP1_BLOCK_BYTES), SEEK_SET);
	if (error != 0)
		return 1;
	count = fread(buffer, MP1_BLOCK_BYTES, blocks, place->image);
	if (count != blocks)
		return 1;

	/* Succeeded: the buffer holds the blocks. */
	return 0;
}

/* Gives room for a range: a part of the kernel's window, or its own. */
static void *
place_memory(
	void *context,
	uint64_t physical,
	uint64_t bytes)
{
	struct place *place;
	struct place_range *range;
	uint64_t offset;

	place = context;

	/* A segment goes into the kernel's window, which ends at the furthest one. */
	if (physical >= MP1_KERNEL_ADDRESS && physical < MP1_KERNEL_ADDRESS + PLACE_KERNEL_WINDOW) {
		offset = physical - MP1_KERNEL_ADDRESS;
		if (bytes > PLACE_KERNEL_WINDOW - offset)
			return NULL;
		if (physical + bytes > place->kernel_end)
			place->kernel_end = physical + bytes;
		return place->kernel + offset;
	}

	/* Anything else gets room of its own. */
	if (place->ranges == PLACE_RANGES)
		return NULL;
	range = &place->range[place->ranges];
	range->physical = physical;
	range->bytes = bytes;
	range->data = calloc(1, bytes);
	if (range->data == NULL)
		return NULL;
	place->ranges++;

	/* Succeeded: the range has room. */
	return range->data;
}

/* Says which file is being read. */
static void
place_note(
	void *context,
	const char *what,
	uint64_t bytes)
{
	(void)context;
	printf("mp1-place: %s: %llu bytes\n", what, (unsigned long long)bytes);
}

/* Writes one file and its line of the layout. */
static int
place_write(
	const char *directory,
	const char *name,
	const uint8_t *data,
	uint64_t bytes,
	uint64_t physical,
	FILE *layout)
{
	char path[1024];
	FILE *stream;
	size_t count;
	int error;

	/* Writes the bytes. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	stream = fopen(path, "wb");
	if (stream == NULL) {
		perror(path);
		return 1;
	}
	count = fwrite(data, 1, bytes, stream);
	error = fclose(stream);
	if (count != bytes || error != 0) {
		perror(path);
		return 1;
	}

	/* Names them in the layout. */
	fprintf(layout, "0x%llx %llu %s\n", (unsigned long long)physical, (unsigned long long)bytes, name);

	/* Succeeded: the file is written. */
	return 0;
}

/* Puts the ranges in the order of their addresses. */
static void
place_sort(
	struct place *place)
{
	struct place_range moving;
	unsigned index;
	unsigned at;

	/* Moves each range down past the higher ones; there are only a few. */
	for (index = 1; index < place->ranges; index++) {
		moving = place->range[index];
		for (at = index; at != 0U && place->range[at - 1U].physical > moving.physical; at--)
			place->range[at] = place->range[at - 1U];
		place->range[at] = moving;
	}
}

/* The file a range outside the kernel's window is written to. */
static const char *
place_name(
	uint64_t physical)
{
	/* The memory map names what lies at each address. */
	if (physical == MP1_SBI_ADDRESS)
		return "sbi.bin";
	if (physical == MP1_DEVICE_TREE_ADDRESS)
		return "dtb.bin";

	/* The only other range is the ramdisk's. */
	return "ramdisk.bin";
}
