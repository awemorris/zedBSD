/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the firmware file access: the wait for the root file system,
 * the read of a file into memory, and the names an amplifier looks for.
 *
 * The expected values are written out by hand from the rules the names
 * follow (the part, the version of the chip and firmware, the kind, the
 * subsystem identifier, the speaker identifier, the side) and from the
 * slice of 100 ms the wait is made of.
 */

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <kern/clock.h>
#include <kern/vfs.h>
#include <uapi/errno.h>

#include "ace-fw.h"

#include "check.h"
#include "fake-kern.h"

/* The directory every name starts with. */
#define DIR "/lib/firmware/cirrus/"

/* What the stop hook of a test sees and answers. */
struct stop_hook {
	unsigned calls;
	unsigned stop_at;
	void *seen_context;
};

/* A file big enough to need four reads of 64 KiB. */
static uint8_t big_file[200000];

/* The stop hook: counts its calls and asks to stop from the stop_at-th. */
static int
hook_requested(
	void *context)
{
	struct stop_hook *hook;

	hook = (struct stop_hook *)context;
	hook->calls++;
	hook->seen_context = context;
	if (hook->stop_at != 0 && hook->calls >= hook->stop_at)
		return 1;
	return 0;
}

/* Fills bytes with a pattern that differs at every offset. */
static void
fill_pattern(
	uint8_t *bytes,
	size_t size)
{
	size_t index;

	for (index = 0; index < size; index++)
		bytes[index] = (uint8_t)(index * 7U + (index >> 8) + 3U);
}

/* An X9 key: patch path, left, speaker identifier 0. */
static void
x9_key(
	struct cs35l56_fw_key *key)
{
	memset(key, 0, sizeof(*key));
	key->ssid = 0x17aa233bU;
	key->rev = 0xb0;
	key->secured = 0;
	key->reinit = 0;
	key->fw_version = 0;
	key->speaker_id = 0;
	key->side = 0;
}

/* The wait returns at once when the root is there, even with no time. */
static void
test_wait_root_present(void)
{
	struct stop_hook hook;
	struct ace_cancel cancel;

	memset(&hook, 0, sizeof(hook));
	cancel.requested = hook_requested;
	cancel.context = &hook;

	fake_root_config(0, 0);
	CHECK_EQ_INT(ace_fw_wait_root(NULL, 0), 0);
	CHECK_EQ_INT(ace_fw_wait_root(&cancel, 30000), 0);
	CHECK_EQ_U64(fake_clock_us(), 0);
	CHECK_EQ_U32(hook.calls, 1);
	CHECK(hook.seen_context == &hook);

	/* Time that passed before the call does not matter. */
	fake_clock_advance_us(250000);
	CHECK_EQ_INT(ace_fw_wait_root(NULL, 0), 0);
	CHECK_EQ_U64(fake_clock_us(), 250000);
}

/* A root that comes after 5 s is found when it comes, not at the deadline. */
static void
test_wait_root_arrives(void)
{
	struct stop_hook hook;
	struct ace_cancel cancel;

	memset(&hook, 0, sizeof(hook));
	cancel.requested = hook_requested;
	cancel.context = &hook;

	/* 5000 ms in slices of 100 ms is 50 looks at the stop request. */
	fake_root_config(1, 5000);
	CHECK_EQ_INT(ace_fw_wait_root(&cancel, 30000), 0);
	CHECK_EQ_U64(fake_clock_us(), 5000000);
	CHECK_EQ_U32(hook.calls, 50);
}

/* A very long time does not overflow the deadline. */
static void
test_wait_root_long_time(void)
{
	struct stop_hook hook;
	struct ace_cancel cancel;

	memset(&hook, 0, sizeof(hook));
	cancel.requested = hook_requested;
	cancel.context = &hook;

	/* A root after 250 ms is found with the largest time possible. */
	fake_root_config(1, 250);
	CHECK_EQ_INT(ace_fw_wait_root(&cancel, UINT_MAX), 0);
	CHECK_EQ_U64(fake_clock_us(), 250000);
	CHECK_EQ_U32(hook.calls, 3);
}

/* A root that never comes ends the wait at the deadline of 30 s. */
static void
test_wait_root_timeout(void)
{
	struct stop_hook hook;
	struct ace_cancel cancel;

	memset(&hook, 0, sizeof(hook));
	cancel.requested = hook_requested;
	cancel.context = &hook;

	/* The default 30 s is 300 slices. */
	fake_root_config(2, 0);
	CHECK_EQ_INT(ace_fw_wait_root(&cancel, 30000), ETIMEDOUT);
	CHECK_EQ_U64(fake_clock_us(), 30000000);
	CHECK_EQ_U32(hook.calls, 300);
}

/* A root that comes after the deadline is a timeout. */
static void
test_wait_root_late(void)
{
	struct stop_hook hook;
	struct ace_cancel cancel;

	memset(&hook, 0, sizeof(hook));
	cancel.requested = hook_requested;
	cancel.context = &hook;

	/* 1000 ms is 10 slices, and the root comes at 5000 ms. */
	fake_root_config(1, 5000);
	CHECK_EQ_INT(ace_fw_wait_root(&cancel, 1000), ETIMEDOUT);
	CHECK_EQ_U64(fake_clock_us(), 1000000);
	CHECK_EQ_U32(hook.calls, 10);
}

/* A time that is not a whole number of slices ends on the deadline. */
static void
test_wait_root_partial_slice(void)
{
	fake_root_config(2, 0);
	CHECK_EQ_INT(ace_fw_wait_root(NULL, 250), ETIMEDOUT);
	CHECK_EQ_U64(fake_clock_us(), 250000);
}

/* No time at all looks once and gives up, wherever the clock is. */
static void
test_wait_root_no_time(void)
{
	fake_root_config(2, 0);
	fake_clock_advance_us(250000);
	CHECK_EQ_INT(ace_fw_wait_root(NULL, 0), ETIMEDOUT);
	CHECK_EQ_U64(fake_clock_us(), 250000);
}

/* A stop request ends the wait within one slice. */
static void
test_wait_root_cancel(void)
{
	struct stop_hook hook;
	struct ace_cancel cancel;

	memset(&hook, 0, sizeof(hook));
	cancel.requested = hook_requested;
	cancel.context = &hook;

	/* The third look sees the stop, 200 ms in. */
	hook.stop_at = 3;
	fake_root_config(2, 0);
	CHECK_EQ_INT(ace_fw_wait_root(&cancel, 30000), ECANCELED);
	CHECK_EQ_U64(fake_clock_us(), 200000);
	CHECK_EQ_U32(hook.calls, 3);
}

/* A stop that was there on entry ends the wait before any sleep. */
static void
test_wait_root_cancel_at_entry(void)
{
	struct stop_hook hook;
	struct ace_cancel cancel;

	memset(&hook, 0, sizeof(hook));
	cancel.requested = hook_requested;
	cancel.context = &hook;

	hook.stop_at = 1;
	fake_root_config(0, 0);
	CHECK_EQ_INT(ace_fw_wait_root(&cancel, 30000), ECANCELED);
	CHECK_EQ_U64(fake_clock_us(), 0);
	CHECK_EQ_U32(hook.calls, 1);
}

/* A port with no hook never stops the wait. */
static void
test_wait_root_no_hook(void)
{
	struct ace_cancel no_hook;

	no_hook.requested = NULL;
	no_hook.context = NULL;
	fake_root_config(1, 300);
	CHECK_EQ_INT(ace_fw_wait_root(&no_hook, 1000), 0);
	CHECK_EQ_U64(fake_clock_us(), 300000);
}

/* A file is read whole, with its size, and freed. */
static void
test_load_basic(void)
{
	uint8_t content[100];
	struct ace_fw_image image;

	fake_firmware_clear();
	fill_pattern(content, sizeof(content));
	fake_firmware_add(DIR "a.bin", content, sizeof(content));

	/* A limit equal to the size accepts the file. */
	memset(&image, 0xAA, sizeof(image));
	CHECK_EQ_INT(ace_fw_load(DIR "a.bin", 100, &image), 0);
	CHECK_EQ_U32(image.size, 100);
	CHECK(image.data != NULL);
	if (image.data != NULL)
		CHECK(memcmp(image.data, content, sizeof(content)) == 0);
	CHECK_EQ_U32(fake_alloc_count(), 1);

	/* Freeing returns the memory and empties the image. */
	ace_fw_free(&image);
	CHECK_EQ_U32(fake_alloc_count(), 0);
	CHECK(image.data == NULL);
	CHECK_EQ_U32(image.size, 0);

	/* Freeing again, and freeing nothing, is harmless. */
	ace_fw_free(&image);
	ace_fw_free(NULL);
	CHECK_EQ_U32(fake_alloc_count(), 0);
}

/* A file larger than the limit is refused before any memory is taken. */
static void
test_load_too_big(void)
{
	uint8_t content[100];
	struct ace_fw_image image;

	fake_firmware_clear();
	fill_pattern(content, sizeof(content));
	fake_firmware_add(DIR "a.bin", content, sizeof(content));

	/* One byte over the limit is EFBIG, with nothing left allocated. */
	memset(&image, 0xAA, sizeof(image));
	CHECK_EQ_INT(ace_fw_load(DIR "a.bin", 99, &image), EFBIG);
	CHECK(image.data == NULL);
	CHECK_EQ_U32(image.size, 0);
	CHECK_EQ_U32(fake_alloc_count(), 0);

	/* A limit of zero refuses every file. */
	CHECK_EQ_INT(ace_fw_load(DIR "a.bin", 0, &image), EFBIG);
	CHECK_EQ_U32(fake_alloc_count(), 0);
}

/* A file that is not there, an empty file and a bad call. */
static void
test_load_missing_and_bad(void)
{
	uint8_t one;
	struct ace_fw_image image;

	fake_firmware_clear();
	one = 0;
	fake_firmware_add(DIR "empty.bin", &one, 0);

	/* A missing file is ENOENT and leaves the image empty. */
	memset(&image, 0xAA, sizeof(image));
	CHECK_EQ_INT(ace_fw_load(DIR "none.bin", 100, &image), ENOENT);
	CHECK(image.data == NULL);
	CHECK_EQ_U32(image.size, 0);
	CHECK_EQ_U32(fake_alloc_count(), 0);

	/* An empty file cannot be firmware. */
	CHECK_EQ_INT(ace_fw_load(DIR "empty.bin", 100, &image), EIO);
	CHECK(image.data == NULL);
	CHECK_EQ_U32(fake_alloc_count(), 0);

	/* A call without a path or without an image is refused. */
	CHECK_EQ_INT(ace_fw_load(NULL, 100, &image), EINVAL);
	CHECK_EQ_INT(ace_fw_load(DIR "none.bin", 100, NULL), EINVAL);
}

/* A file larger than one read of 64 KiB is read in pieces. */
static void
test_load_large(void)
{
	struct ace_fw_image image;

	fake_firmware_clear();
	fill_pattern(big_file, sizeof(big_file));
	fake_firmware_add(DIR "big.bin", big_file, sizeof(big_file));

	/* The whole file arrives, from the first byte to the last. */
	CHECK_EQ_INT(ace_fw_load(DIR "big.bin", sizeof(big_file), &image), 0);
	CHECK_EQ_U32(image.size, sizeof(big_file));
	CHECK(image.data != NULL);
	if (image.data != NULL) {
		CHECK(memcmp(image.data, big_file, sizeof(big_file)) == 0);
	}
	ace_fw_free(&image);
	CHECK_EQ_U32(fake_alloc_count(), 0);

	/* A file of exactly one piece and of one piece and a byte. */
	fake_firmware_clear();
	fake_firmware_add(DIR "one.bin", big_file, 65536);
	fake_firmware_add(DIR "two.bin", big_file, 65537);
	CHECK_EQ_INT(ace_fw_load(DIR "one.bin", 65536, &image), 0);
	CHECK_EQ_U32(image.size, 65536);
	CHECK(image.data != NULL);
	if (image.data != NULL)
		CHECK(memcmp(image.data, big_file, 65536) == 0);
	ace_fw_free(&image);
	CHECK_EQ_INT(ace_fw_load(DIR "two.bin", 65537, &image), 0);
	CHECK_EQ_U32(image.size, 65537);
	CHECK(image.data != NULL);
	if (image.data != NULL)
		CHECK(memcmp(image.data, big_file, 65537) == 0);
	ace_fw_free(&image);
	CHECK_EQ_U32(fake_alloc_count(), 0);
}

/* An allocation that fails leaves nothing behind. */
static void
test_load_no_memory(void)
{
	uint8_t content[100];
	struct ace_fw_image image;

	fake_firmware_clear();
	fill_pattern(content, sizeof(content));
	fake_firmware_add(DIR "a.bin", content, sizeof(content));

	/* The first allocation is the file handle of the open. */
	fake_alloc_fail_nth(1);
	CHECK_EQ_INT(ace_fw_load(DIR "a.bin", 100, &image), ENOMEM);
	CHECK(image.data == NULL);
	CHECK_EQ_U32(fake_alloc_count(), 0);

	/* The second is the buffer: the handle must be closed again. */
	fake_alloc_fail_nth(2);
	CHECK_EQ_INT(ace_fw_load(DIR "a.bin", 100, &image), ENOMEM);
	CHECK(image.data == NULL);
	CHECK_EQ_U32(image.size, 0);
	CHECK_EQ_U32(fake_alloc_count(), 0);

	/* With the injection off the same load works. */
	fake_alloc_fail_nth(0);
	CHECK_EQ_INT(ace_fw_load(DIR "a.bin", 100, &image), 0);
	ace_fw_free(&image);
	CHECK_EQ_U32(fake_alloc_count(), 0);
}

/* The patch path names the program image and the tuning, left and right. */
static void
test_names_patch(void)
{
	struct cs35l56_fw_key key;
	char names[6][ACE_FW_NAME_MAX];
	unsigned count;

	/* The X9 left amplifier, speaker identifier 0. */
	x9_key(&key);
	count = 99;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK_EQ_U32(count, 4);
	CHECK(strcmp(names[0], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampl.wmfw") == 0);
	CHECK(strcmp(names[1], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0.wmfw") == 0);
	CHECK(strcmp(names[2], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampl.bin") == 0);
	CHECK(strcmp(names[3], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0.bin") == 0);

	/* The right amplifier differs only in the qualifier. */
	key.side = 1;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK_EQ_U32(count, 4);
	CHECK(strcmp(names[0], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampr.wmfw") == 0);
	CHECK(strcmp(names[1], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0.wmfw") == 0);
	CHECK(strcmp(names[2], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampr.bin") == 0);
	CHECK(strcmp(names[3], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0.bin") == 0);

	/* A different speaker identifier changes the machine part. */
	key.speaker_id = 1;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK(strcmp(names[0], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampr.wmfw") == 0);
	CHECK(strcmp(names[3], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid1.bin") == 0);

	/* No speaker identifier leaves it out, and any negative value means none. */
	key.speaker_id = -1;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK(strcmp(names[0], DIR "cs35l56-b0-dsp1-misc-17aa233b-ampr.wmfw") == 0);
	CHECK(strcmp(names[1], DIR "cs35l56-b0-dsp1-misc-17aa233b.wmfw") == 0);
	key.speaker_id = -5;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK(strcmp(names[2], DIR "cs35l56-b0-dsp1-misc-17aa233b-ampr.bin") == 0);

	/* The revision is two hex digits with a leading zero, in lower case. */
	x9_key(&key);
	key.rev = 0x0a;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK(strcmp(names[0], DIR "cs35l56-0a-dsp1-misc-17aa233b-spkid0-ampl.wmfw") == 0);
	key.rev = 0xb2;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK(strcmp(names[1], DIR "cs35l56-b2-dsp1-misc-17aa233b-spkid0.wmfw") == 0);

	/* The subsystem identifier is eight hex digits with leading zeros. */
	x9_key(&key);
	key.ssid = 0x0001000fU;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK(strcmp(names[3], DIR "cs35l56-b0-dsp1-misc-0001000f-spkid0.bin") == 0);

	/* The secured flag and the firmware version do not change the patch path. */
	x9_key(&key);
	key.secured = 1;
	key.fw_version = 0x030404;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK(strcmp(names[0], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampl.wmfw") == 0);
}

/* The reinit path names the files of the running firmware's version. */
static void
test_names_reinit(void)
{
	struct cs35l56_fw_key key;
	char names[6][ACE_FW_NAME_MAX];
	unsigned count;

	/* A running firmware of version 3.4.4, not secured. */
	x9_key(&key);
	key.reinit = 1;
	key.fw_version = 0x030404;
	count = 99;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK_EQ_U32(count, 4);
	CHECK(strcmp(names[0], DIR "cs35l56-b0-030404-dsp1-misc-17aa233b-spkid0-ampl.wmfw") == 0);
	CHECK(strcmp(names[1], DIR "cs35l56-b0-030404-dsp1-misc-17aa233b-spkid0.wmfw") == 0);
	CHECK(strcmp(names[2], DIR "cs35l56-b0-030404-dsp1-misc-17aa233b-spkid0-ampl.bin") == 0);
	CHECK(strcmp(names[3], DIR "cs35l56-b0-030404-dsp1-misc-17aa233b-spkid0.bin") == 0);

	/* A secured chip puts -s before the version. */
	key.secured = 1;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK_EQ_U32(count, 4);
	CHECK(strcmp(names[0], DIR "cs35l56-b0-s-030404-dsp1-misc-17aa233b-spkid0-ampl.wmfw") == 0);
	CHECK(strcmp(names[1], DIR "cs35l56-b0-s-030404-dsp1-misc-17aa233b-spkid0.wmfw") == 0);
	CHECK(strcmp(names[2], DIR "cs35l56-b0-s-030404-dsp1-misc-17aa233b-spkid0-ampl.bin") == 0);
	CHECK(strcmp(names[3], DIR "cs35l56-b0-s-030404-dsp1-misc-17aa233b-spkid0.bin") == 0);

	/* The right amplifier, speaker identifier 1, a version with zeros. */
	key.side = 1;
	key.speaker_id = 1;
	key.fw_version = 0x000102;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK(strcmp(names[0], DIR "cs35l56-b0-s-000102-dsp1-misc-17aa233b-spkid1-ampr.wmfw") == 0);
	CHECK(strcmp(names[1], DIR "cs35l56-b0-s-000102-dsp1-misc-17aa233b-spkid1.wmfw") == 0);
	CHECK(strcmp(names[2], DIR "cs35l56-b0-s-000102-dsp1-misc-17aa233b-spkid1-ampr.bin") == 0);
	CHECK(strcmp(names[3], DIR "cs35l56-b0-s-000102-dsp1-misc-17aa233b-spkid1.bin") == 0);

	/* The largest version still fits in six digits. */
	key.fw_version = 0xFFFFFFU;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK(strcmp(names[3], DIR "cs35l56-b0-s-ffffff-dsp1-misc-17aa233b-spkid1.bin") == 0);
}

/* A key or a list that cannot work is refused, and the count says nothing. */
static void
test_names_errors(void)
{
	struct cs35l56_fw_key key;
	char names[6][ACE_FW_NAME_MAX];
	unsigned count;
	unsigned index;
	size_t length;

	/* A call missing an argument is refused. */
	x9_key(&key);
	count = 99;
	CHECK_EQ_INT(ace_fw_cs35l56_names(NULL, names, 6, &count), EINVAL);
	CHECK_EQ_U32(count, 0);
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, NULL, 6, &count), EINVAL);
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, NULL), EINVAL);

	/* A side other than left and right, and a revision over a byte. */
	key.side = 2;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), EINVAL);
	x9_key(&key);
	key.rev = 0x100;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), EINVAL);

	/* A firmware version over 24 bits is refused, but only if it is used. */
	x9_key(&key);
	key.reinit = 1;
	key.fw_version = 0x1000000U;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), EINVAL);
	key.reinit = 0;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);

	/* A list too short for the names is ENOMEM and writes nothing. */
	x9_key(&key);
	memset(names, 'x', sizeof(names));
	count = 99;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 3, &count), ENOMEM);
	CHECK_EQ_U32(count, 0);
	CHECK(names[0][0] == 'x');
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 4, &count), 0);
	CHECK_EQ_U32(count, 4);
	key.reinit = 1;
	key.fw_version = 0x030404;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 3, &count), ENOMEM);
	CHECK_EQ_U32(count, 0);
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 4, &count), 0);
	CHECK_EQ_U32(count, 4);

	/* The longest name that can be built stays under the limit. */
	x9_key(&key);
	key.reinit = 1;
	key.secured = 1;
	key.fw_version = 0xFFFFFFU;
	key.ssid = 0xFFFFFFFFU;
	key.rev = 0xFF;
	key.speaker_id = INT_MAX;
	key.side = 1;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK_EQ_U32(count, 4);
	for (index = 0; index < count; index++) {
		length = strlen(names[index]);
		CHECK(length > 0 && length < ACE_FW_NAME_MAX);
	}
	CHECK(strcmp(names[2], DIR "cs35l56-ff-s-ffffff-dsp1-misc-ffffffff-spkid2147483647-ampr.bin") == 0);
	CHECK(strcmp(names[1], DIR "cs35l56-ff-s-ffffff-dsp1-misc-ffffffff-spkid2147483647.wmfw") == 0);
}

/* The names found by the load: the amplifier's own file wins by order. */
static void
test_names_with_load(void)
{
	struct cs35l56_fw_key key;
	char names[6][ACE_FW_NAME_MAX];
	unsigned count;
	uint8_t content[8];
	struct ace_fw_image image;

	/* Only the file without the qualifier exists for the left amplifier. */
	x9_key(&key);
	fake_firmware_clear();
	fill_pattern(content, sizeof(content));
	fake_firmware_add(DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0.bin", content, sizeof(content));
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK_EQ_INT(ace_fw_load(names[2], 64, &image), ENOENT);
	CHECK_EQ_INT(ace_fw_load(names[3], 64, &image), 0);
	CHECK_EQ_U32(image.size, 8);
	ace_fw_free(&image);

	/* A name built for another machine is never found. */
	key.ssid = 0x17aa2340U;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, &count), 0);
	CHECK_EQ_INT(ace_fw_load(names[3], 64, &image), ENOENT);
	CHECK_EQ_U32(fake_alloc_count(), 0);
}

/* The cases of the test, run one after the other. */
static const struct {
	const char *name;
	void (*run)(void);
} cases[] = {
	{ "wait-root-present", test_wait_root_present },
	{ "wait-root-arrives", test_wait_root_arrives },
	{ "wait-root-long-time", test_wait_root_long_time },
	{ "wait-root-timeout", test_wait_root_timeout },
	{ "wait-root-late", test_wait_root_late },
	{ "wait-root-partial-slice", test_wait_root_partial_slice },
	{ "wait-root-no-time", test_wait_root_no_time },
	{ "wait-root-cancel", test_wait_root_cancel },
	{ "wait-root-cancel-at-entry", test_wait_root_cancel_at_entry },
	{ "wait-root-no-hook", test_wait_root_no_hook },
	{ "load-basic", test_load_basic },
	{ "load-too-big", test_load_too_big },
	{ "load-missing-and-bad", test_load_missing_and_bad },
	{ "load-large", test_load_large },
	{ "load-no-memory", test_load_no_memory },
	{ "names-patch", test_names_patch },
	{ "names-reinit", test_names_reinit },
	{ "names-errors", test_names_errors },
	{ "names-with-load", test_names_with_load }
};

int
main(void)
{
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index].run();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-fw: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	if (failed == 0)
		printf("t-fw: all passed\n");
	return failed;
}
