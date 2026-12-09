/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the EAPOL-Key parser of the WPA2 station codec
 * (src/kern/net/wifi/wlan-wpa2-codec.c) on group key message 1.
 *
 * An authenticator may send group message 1 with Key Length 0 (hostapd
 * does in RSN) or with the cipher's key length; the parser accepts both,
 * and still refuses a message 1 that breaks a rule that does carry meaning.
 *
 *   cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *      -fsanitize=address,undefined -fno-sanitize-recover=all \
 *      tests/wlan-wpa2-codec-host-test.c src/kern/net/wifi/wlan-wpa2-codec.c \
 *      -o build/tmp/wlan-wpa2-codec-host-test
 *
 * It prints one line a case and "wlan-wpa2-codec-host-test: PASS" at the end.
 */

#include "kern/net/wifi/wlan-wpa2-codec.h"

#include <uapi/errno.h>

#include <stdio.h>
#include <string.h>

#define FRAME_KEY_DATA_LENGTH 32U
#define FRAME_LENGTH (99U + FRAME_KEY_DATA_LENGTH)

/* One case: how the frame differs from a valid group message 1, and the verdict. */
struct group_case {
	const char *name;
	unsigned key_length;
	int nonce_set;
	int mic_clear;
	int error;
};

static void group_frame_build(uint8_t frame[FRAME_LENGTH], const struct group_case *item);
static int run_case(const struct group_case *item);

/*
 * The cases.
 *
 * The first two are the two Key Length values seen from real
 * authenticators; the others prove the parser still refuses what the
 * standard forbids in group message 1.
 */
static const struct group_case group_cases[] = {
	{ "group message 1 with key length 0", 0U, 0, 0, 0 },
	{ "group message 1 with key length 16", 16U, 0, 0, 0 },
	{ "group message 1 with a nonce", 0U, 1, 0, EINVAL },
	{ "group message 1 without a MIC", 16U, 0, 1, EINVAL }
};

/* Runs every case and reports the verdict. */
int
main(void)
{
	size_t index;
	int failures;

	failures = 0;

	/* Runs every case. */
	for (index = 0U;
	     index < sizeof(group_cases) / sizeof(group_cases[0]);
	     index++) {
		if (run_case(&group_cases[index]) != 0)
			failures++;
	}

	/* Reports the verdict. */
	if (failures != 0) {
		printf("wlan-wpa2-codec-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded. */
	printf("wlan-wpa2-codec-host-test: PASS\n");
	return 0;
}

/* Builds a group message 1 frame shaped by one case. */
static void
group_frame_build(
	uint8_t frame[FRAME_LENGTH],
	const struct group_case *item)
{
	size_t index;

	/* Starts from an all-zero frame. */
	memset(frame, 0, FRAME_LENGTH);

	/* The EAPOL header: version 2, a key packet, and the body length. */
	frame[0] = 2U;
	frame[1] = 3U;
	frame[2] = (uint8_t)((FRAME_LENGTH - 4U) >> 8);
	frame[3] = (uint8_t)(FRAME_LENGTH - 4U);

	/* The RSN descriptor and the key information of group message 1. */
	frame[4] = 2U;
	frame[5] = 0x13U;
	frame[6] = 0x82U;

	/* The Key Length the case is about. */
	frame[7] = (uint8_t)(item->key_length >> 8);
	frame[8] = (uint8_t)item->key_length;

	/* A replay counter above that of the four-way handshake. */
	frame[16] = 2U;

	/* A nonce, which group message 1 must not carry. */
	if (item->nonce_set)
		frame[17] = 1U;

	/* A non-zero receive sequence counter for the group key. */
	frame[65] = 0x10U;

	/* A MIC, which the parser requires to be present. */
	if (!item->mic_clear) {
		for (index = 0U; index < 16U; index++)
			frame[81U + index] = (uint8_t)(0xa0U + index);
	}

	/* The wrapped key data: length and opaque whole blocks. */
	frame[97] = 0U;
	frame[98] = (uint8_t)FRAME_KEY_DATA_LENGTH;
	for (index = 0U; index < FRAME_KEY_DATA_LENGTH; index++)
		frame[99U + index] = (uint8_t)(index * 7U + 1U);
}

/* Parses one case's frame and compares the verdict with the expected one. */
static int
run_case(
	const struct group_case *item)
{
	uint8_t frame[FRAME_LENGTH];
	struct wlan_wpa2_eapol_key key;
	int error;

	/* Parses the frame. */
	group_frame_build(frame, item);
	memset(&key, 0, sizeof(key));
	error = wlan_wpa2_eapol_key_parse(frame, sizeof(frame), &key);

	/* Refuses a verdict other than the expected one. */
	if (error != item->error) {
		printf("FAIL %s: error %d, expected %d\n", item->name, error,
		    item->error);
		return 1;
	}

	/* A refused frame has nothing more to compare. */
	if (error != 0) {
		printf("ok %s\n", item->name);
		return 0;
	}

	/* An accepted frame must be classified as group message 1 with its fields. */
	if (key.message != WLAN_WPA2_EAPOL_GROUP_MESSAGE_1 ||
	    key.key_length != item->key_length ||
	    key.replay_counter != 2U ||
	    key.key_data_length != FRAME_KEY_DATA_LENGTH) {
		printf("FAIL %s: parsed fields differ\n", item->name);
		return 1;
	}

	/* Succeeded. */
	printf("ok %s\n", item->name);
	return 0;
}
