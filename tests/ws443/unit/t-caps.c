/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A test of the capability walk, the link enumeration and the choice of the
 * SoundWire link, run against fabricated register images.
 *
 * The expected values are worked out by hand from the layouts.  A capability
 * header is the version in bits 31:28, the identifier in bits 27:16 and the
 * next offset in bits 15:0.  A link capability word has the alternate-link
 * flag in bit 28, the interrupt-capable flag in bit 27 and the sublink count
 * less one in bits 22:20.  An extended-link pointer has the identifier in bits
 * 31:24, the version in bits 23:20 and the pointer in bits 19:0.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <uapi/errno.h>

#include "ace-caps.h"
#include "check.h"
#include "fake-kern.h"

#define BAR_SIZE 0x100000U
#define IMAGE_MAX 64U

struct image_word {
	uint32_t offset;
	uint32_t value;
};

/*
 * A sparse register image: a word that was not set reads as all ones, and a
 * read outside the window or not aligned is a failure.
 */
struct image {
	struct image_word word[IMAGE_MAX];
	unsigned count;
	unsigned reads;
	uint32_t bar_size;
};

static void
image_clear(
	struct image *image,
	uint32_t bar_size)
{
	memset(image, 0, sizeof(*image));
	image->bar_size = bar_size;
}

static void
image_set(
	struct image *image,
	uint32_t offset,
	uint32_t value)
{
	unsigned i;

	for (i = 0; i < image->count; i++) {
		if (image->word[i].offset == offset) {
			image->word[i].value = value;
			return;
		}
	}
	CHECK(image->count < IMAGE_MAX);
	image->word[image->count].offset = offset;
	image->word[image->count].value = value;
	image->count++;
}

static uint32_t
image_read(
	void *context,
	uint32_t offset)
{
	struct image *image = context;
	unsigned i;

	image->reads++;
	CHECK((offset & 3U) == 0);
	CHECK(offset <= image->bar_size && image->bar_size - offset >= 4U);
	for (i = 0; i < image->count; i++) {
		if (image->word[i].offset == offset)
			return image->word[i].value;
	}
	return 0xFFFFFFFFU;
}

/*
 * Builds a list of capability headers: GTS, ML, PP, SPB and DRSM at
 * increasing offsets, each header naming the next.
 */
static void
build_full_list(
	struct image *image)
{
	image_clear(image, BAR_SIZE);
	image_set(image, 0x14, 0x00000520U);
	image_set(image, 0x520, 0x10010700U);
	image_set(image, 0x700, 0x10020800U);
	image_set(image, 0x800, 0x10030900U);
	image_set(image, 0x900, 0x10040A00U);
	image_set(image, 0xA00, 0x10050000U);
}

static void
test_walk_full(void)
{
	struct image image;
	struct ace_caps caps;
	int error;

	/* Every capability is found at the offset its predecessor names. */
	build_full_list(&image);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(caps.gts, 0x520);
	CHECK_EQ_U32(caps.ml, 0x700);
	CHECK_EQ_U32(caps.pp, 0x800);
	CHECK_EQ_U32(caps.spb, 0x900);
	CHECK_EQ_U32(caps.drsm, 0xA00);

	/* The upper half of the list register is not part of the offset. */
	image_set(&image, 0x14, 0xABCD0520U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(caps.gts, 0x520);
	CHECK_EQ_U32(caps.drsm, 0xA00);
}

static void
test_walk_partial(void)
{
	struct image image;
	struct ace_caps caps;
	int error;

	/* An empty list leaves every capability absent. */
	build_full_list(&image);
	image_set(&image, 0x14, 0);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(caps.gts, ACE_CAP_ABSENT);
	CHECK_EQ_U32(caps.ml, ACE_CAP_ABSENT);
	CHECK_EQ_U32(caps.pp, ACE_CAP_ABSENT);
	CHECK_EQ_U32(caps.spb, ACE_CAP_ABSENT);
	CHECK_EQ_U32(caps.drsm, ACE_CAP_ABSENT);

	/* A list with only the multiple-link capability. */
	build_full_list(&image);
	image_set(&image, 0x14, 0x00000700U);
	image_set(&image, 0x700, 0x10020000U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(caps.gts, ACE_CAP_ABSENT);
	CHECK_EQ_U32(caps.ml, 0x700);
	CHECK_EQ_U32(caps.drsm, ACE_CAP_ABSENT);

	/*
	 * A capability the driver does not use (identifier 7) is skipped, and
	 * an identifier whose high bits differ is another capability: 0x802 is
	 * not the multiple-link capability.
	 */
	build_full_list(&image);
	image_set(&image, 0x520, 0x10070700U);
	image_set(&image, 0x700, 0x18020800U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(caps.gts, ACE_CAP_ABSENT);
	CHECK_EQ_U32(caps.ml, ACE_CAP_ABSENT);
	CHECK_EQ_U32(caps.pp, 0x800);

	/* The version bits are not part of the identifier. */
	build_full_list(&image);
	image_set(&image, 0x700, 0xF0020800U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(caps.ml, 0x700);

	/* A capability that appears twice keeps its first offset. */
	build_full_list(&image);
	image_set(&image, 0x800, 0x10020900U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(caps.ml, 0x700);
	CHECK_EQ_U32(caps.pp, ACE_CAP_ABSENT);
	build_full_list(&image);
	image_set(&image, 0x900, 0x10010A00U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(caps.gts, 0x520);
	CHECK_EQ_U32(caps.spb, ACE_CAP_ABSENT);
}

static void
test_walk_length(void)
{
	struct image image;
	struct ace_caps caps;
	uint32_t offset;
	unsigned entries;
	int error;

	/*
	 * A list of exactly ACE_CAPS_MAX headers is accepted: header n sits at
	 * 0x100 * n and names the next, and the last names 0.
	 */
	image_clear(&image, BAR_SIZE);
	image_set(&image, 0x14, 0x00000100U);
	for (entries = 1; entries <= ACE_CAPS_MAX; entries++) {
		offset = 0x100U * entries;
		if (entries == ACE_CAPS_MAX)
			image_set(&image, offset, 0x10070000U);
		else
			image_set(&image, offset,
				  0x10070000U | (offset + 0x100U));
	}
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, 0);

	/* One header more than that is a corrupt list. */
	image_set(&image, 0x100U * ACE_CAPS_MAX,
		  0x10070000U | (0x100U * (ACE_CAPS_MAX + 1U)));
	image_set(&image, 0x100U * (ACE_CAPS_MAX + 1U), 0x10070000U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);
}

static void
test_walk_corrupt(void)
{
	struct image image;
	struct ace_caps caps;
	int error;

	/* A header that reads all ones ends the walk with an error. */
	build_full_list(&image);
	image_set(&image, 0x700, 0xFFFFFFFFU);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);

	/* A list register that reads all ones points at nothing real. */
	build_full_list(&image);
	image_set(&image, 0x14, 0xFFFFFFFFU);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);

	/* A header that names itself loops. */
	build_full_list(&image);
	image_set(&image, 0x520, 0x10010520U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);

	/* A header that names an earlier one loops. */
	build_full_list(&image);
	image_set(&image, 0x800, 0x10030520U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);

	/* A link that points backwards to a new header is followed. */
	build_full_list(&image);
	image_set(&image, 0x800, 0x10030000U | 0x600U);
	image_set(&image, 0x600, 0x10040000U | 0xA00U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(caps.pp, 0x800);
	CHECK_EQ_U32(caps.spb, 0x600);
	CHECK_EQ_U32(caps.drsm, 0xA00);

	/* The list register itself is not a header. */
	build_full_list(&image);
	image_set(&image, 0x14, 0x00000014U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);
	image_set(&image, 0x14, 0x00000010U);
	image_set(&image, 0x10, 0x10010700U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);

	/* A header outside the window is refused without a read. */
	build_full_list(&image);
	image_set(&image, 0xA00, 0x10050000U | 0x1000U);
	image.bar_size = 0x1000;
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);

	/* A header far outside the window is refused without a read. */
	build_full_list(&image);
	image_set(&image, 0xA00, 0x10050000U | 0x2000U);
	image.bar_size = 0x1000;
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);

	/* The last word of the window is a header, the word after it is not. */
	build_full_list(&image);
	image_set(&image, 0xA00, 0x10050000U | 0xFFFCU);
	image_set(&image, 0xFFFC, 0x10070000U);
	image.bar_size = 0x10000;
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, 0);
	image.bar_size = 0xFFFC;
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);

	/* A header that is not aligned is refused without a read. */
	build_full_list(&image);
	image_set(&image, 0x520, 0x10010702U);
	error = ace_caps_walk(image_read, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);

	/* Missing arguments. */
	build_full_list(&image);
	error = ace_caps_walk(NULL, &image, image.bar_size, &caps);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_caps_walk(image_read, &image, image.bar_size, NULL);
	CHECK_EQ_INT(error, EINVAL);
}

/*
 * Builds a multiple-link capability at 0x700 of three links: a plain one, a
 * SoundWire one and a DMIC one.
 */
static void
build_links(
	struct image *image)
{
	image_clear(image, BAR_SIZE);
	image_set(image, 0x700, 0x10020000U);
	image_set(image, 0x704, 2U);
	image_set(image, 0x740, 0x00000003U);
	image_set(image, 0x780, 0x18300000U);
	image_set(image, 0x7A0, 0x00130000U);
	image_set(image, 0x7C0, 0x10000000U);
	image_set(image, 0x7E0, 0xC1134000U);
}

static void
test_links(void)
{
	struct image image;
	struct ace_ml_link links[ACE_ML_LINKS_MAX];
	unsigned count;
	unsigned index;
	int error;

	/* The three links are described from their words. */
	build_links(&image);
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 links, ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(count, 3);
	CHECK_EQ_U32(links[0].index, 0);
	CHECK_EQ_U32(links[0].offset, 0x740);
	CHECK_EQ_U32(links[0].cap, 0x00000003U);
	CHECK_EQ_U32(links[0].alt, 0);
	CHECK_EQ_U32(links[0].sublinks, 1);
	CHECK_EQ_U32(links[0].id, 0);
	CHECK_EQ_U32(links[0].ptr, 0);
	CHECK_EQ_U32(links[1].index, 1);
	CHECK_EQ_U32(links[1].offset, 0x780);
	CHECK_EQ_U32(links[1].cap, 0x18300000U);
	CHECK_EQ_U32(links[1].leptr, 0x00130000U);
	CHECK_EQ_U32(links[1].alt, 1);
	CHECK_EQ_U32(links[1].sublinks, 4);
	CHECK_EQ_U32(links[1].id, 0);
	CHECK_EQ_U32(links[1].ptr, 0x30000);
	CHECK_EQ_U32(links[2].offset, 0x7C0);
	CHECK_EQ_U32(links[2].alt, 1);
	CHECK_EQ_U32(links[2].sublinks, 1);
	CHECK_EQ_U32(links[2].id, 0xC1);
	CHECK_EQ_U32(links[2].ptr, 0x34000);

	/* The SoundWire link is the alternate one with identifier 0. */
	error = ace_ml_find_soundwire(links, count, &index);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(index, 1);

	/* A plain link's pointer word is not read, so it cannot qualify. */
	build_links(&image);
	image_set(&image, 0x780, 0x00300000U);
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 links, ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(links[1].alt, 0);
	CHECK_EQ_U32(links[1].sublinks, 1);
	error = ace_ml_find_soundwire(links, count, &index);
	CHECK_EQ_INT(error, ENODEV);
}

static void
test_links_bad(void)
{
	struct image image;
	struct ace_ml_link links[ACE_ML_LINKS_MAX];
	unsigned count;
	unsigned index;
	int error;

	/* Two SoundWire links are ambiguous. */
	build_links(&image);
	image_set(&image, 0x7E0, 0x00100000U);
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 links, ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, 0);
	error = ace_ml_find_soundwire(links, count, &index);
	CHECK_EQ_INT(error, EINVAL);

	/* No link at all. */
	error = ace_ml_find_soundwire(links, 0, &index);
	CHECK_EQ_INT(error, ENODEV);
	error = ace_ml_find_soundwire(NULL, 0, &index);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_ml_find_soundwire(links, 3, NULL);
	CHECK_EQ_INT(error, EINVAL);

	/* More links than the array holds. */
	build_links(&image);
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 links, 2, &count);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(count, 0);

	/* A count that is exactly max is accepted, one more is not. */
	build_links(&image);
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 links, 3, &count);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(count, 3);

	/* A huge declared count is refused before any link is read. */
	build_links(&image);
	image_set(&image, 0x704, 0xFFFFFFFFU);
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 links, ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(count, 0);

	/* A link block that does not fit in the window. */
	build_links(&image);
	image.bar_size = 0x7C0 + 0x20;
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 links, ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(count, 0);
	image.bar_size = 0x7C0 + 0x40;
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 links, ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(count, 3);

	/* A link capability word that reads all ones. */
	build_links(&image);
	image_set(&image, 0x780, 0xFFFFFFFFU);
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 links, ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(count, 0);

	/* A capability at the end of the window or not aligned. */
	build_links(&image);
	image.bar_size = 0x704;
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 links, ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, EINVAL);
	image.bar_size = BAR_SIZE;
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x702,
				 links, ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_ml_enumerate(image_read, &image, image.bar_size,
				 image.bar_size + 4U, links,
				 ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, EINVAL);

	/* Missing arguments. */
	build_links(&image);
	error = ace_ml_enumerate(NULL, &image, image.bar_size, 0x700, links,
				 ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 NULL, ACE_ML_LINKS_MAX, &count);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_ml_enumerate(image_read, &image, image.bar_size, 0x700,
				 links, ACE_ML_LINKS_MAX, NULL);
	CHECK_EQ_INT(error, EINVAL);
}

int
main(void)
{
	static void (*const cases[])(void) = {
		test_walk_full,
		test_walk_partial,
		test_walk_length,
		test_walk_corrupt,
		test_links,
		test_links_bad
	};
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index]();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-caps: case %u failed\n", index);
			failed = 1;
		}
	}
	return failed;
}
