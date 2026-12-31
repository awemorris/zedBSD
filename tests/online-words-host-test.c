/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for userland/desktop/libonline/{words,stall,detail}.[ch].
 *
 * Covers the failure reason vocabulary table, the monotonic progress watchdog
 * (5-minute stall boundary, restart grace, 10 GB auto-retry, 5 consecutive
 * failures, pauses, 8-hour sleep jump, backwards clock and JSON persistence),
 * detail code/text sanitization across 45+ table cases and 10,000 randomized
 * secret-injection cases, JSON round-trip and formatted detail lines.
 */

#include "userland/desktop/libonline/words.h"
#include "userland/desktop/libonline/stall.h"
#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Number of randomized secret-injection trials run against ol_detail_clean. */
#define RANDOM_SECRET_TRIALS	10000U

/* Minimum leaked secret substring length checked in randomized trials. */
#define LEAK_SUBSTRING_LEN	12U

/*
 * One expected entry in the failure reason word table.
 */
struct word_expect {
	const char *word;
	unsigned flags;
};

/*
 * One table-driven test case for ol_detail_clean.
 */
struct clean_case {
	const char *name;
	const char *said;
	const char *secret0;
	const char *secret1;
	const char *expected;
};

/*
 * Counts failed assertions across all test groups in this single-threaded test.
 */
static int test_failures;

static void fail_case(const char *group, const char *name, const char *detail);
static int is_valid_utf8(const char *text);
static int mem_has_subseq(const char *haystack, size_t hlen, const char *needle, size_t nlen);
static uint64_t next_rand(uint64_t *state);
static size_t encode_b64_helper(const unsigned char *src, size_t slen, int url_safe, int pad, char *dst);
static size_t percent_encode_helper(const char *src, size_t slen, int lower, int partial, char *dst);
static void test_words_table(void);
static void test_stall_five_minute_boundary(void);
static void test_stall_cutoff_restarts(void);
static void test_stall_slow_transfer_one_hour(void);
static void test_stall_ten_gb_single_restart(void);
static void test_stall_five_failures(void);
static void test_stall_uncounted_and_sleep(void);
static void test_stall_monotonic_guard(void);
static void test_stall_retry_and_persist(void);
static void test_stall_ten_gb_auto_retry(void);
static void test_detail_code_cases(void);
static void test_detail_clean_table(void);
static void test_detail_clean_truncation(void);
static void test_detail_clean_random_secrets(void);
static void test_detail_store_read_lines(void);

/*
 * Runs every test group for words, stall and detail and prints the host-test
 * verdict line.
 */
int
main(void)
{
	/* Executes all unit, boundary, persistence and randomized test groups. */
	test_failures = 0;
	test_words_table();
	test_stall_five_minute_boundary();
	test_stall_cutoff_restarts();
	test_stall_slow_transfer_one_hour();
	test_stall_ten_gb_single_restart();
	test_stall_five_failures();
	test_stall_uncounted_and_sleep();
	test_stall_monotonic_guard();
	test_stall_retry_and_persist();
	test_stall_ten_gb_auto_retry();
	test_detail_code_cases();
	test_detail_clean_table();
	test_detail_clean_truncation();
	test_detail_clean_random_secrets();
	test_detail_store_read_lines();

	/* Reports failure count and exits non-zero if any assertion failed. */
	if (test_failures != 0) {
		printf("online-words: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: all tests passed. */
	printf("online-words: PASS\n");
	return 0;
}

/* Records one assertion failure with its group, case name and reason. */
static void
fail_case(
	const char *group,
	const char *name,
	const char *detail)
{
	fprintf(stderr, "FAIL [%s] %s: %s\n", group, name, detail);
	test_failures++;
}

/* Verifies that NUL-terminated text consists solely of valid RFC 3629 UTF-8. */
static int
is_valid_utf8(
	const char *text)
{
	const unsigned char *bytes;
	size_t len;
	size_t pos;
	size_t need;
	size_t k;
	uint32_t code;
	uint32_t smallest;
	unsigned char ch;

	/* Validates every byte sequence from start to terminating NUL. */
	bytes = (const unsigned char *)text;
	len = strlen(text);
	pos = 0U;
	while (pos < len) {
		ch = bytes[pos];
		if (ch < 0x80U) {
			pos++;
			continue;
		}

		/* Classifies multi-byte lead byte. */
		if (ch >= 0xc2U && ch <= 0xdfU) {
			need = 1U;
			code = (uint32_t)(ch & 0x1fU);
			smallest = 0x80U;
		} else if (ch >= 0xe0U && ch <= 0xefU) {
			need = 2U;
			code = (uint32_t)(ch & 0x0fU);
			smallest = 0x800U;
		} else if (ch >= 0xf0U && ch <= 0xf4U) {
			need = 3U;
			code = (uint32_t)(ch & 0x07U);
			smallest = 0x10000U;
		} else {
			return 0;
		}

		/* Verifies enough continuation bytes remain. */
		if (need > len - pos - 1U)
			return 0;
		for (k = 1U; k <= need; k++) {
			ch = bytes[pos + k];
			if ((ch & 0xc0U) != 0x80U)
				return 0;
			code = (code << 6U) | (uint32_t)(ch & 0x3fU);
		}

		/* Rejects overlong forms, surrogates and values past U+10FFFF. */
		if (code < smallest || code > 0x10ffffU)
			return 0;
		if (code >= 0xd800U && code <= 0xdfffU)
			return 0;
		pos += need + 1U;
	}

	/* Entire string is valid UTF-8. */
	return 1;
}

/* Searches haystack[0..hlen) for needle[0..nlen) without GNU extensions. */
static int
mem_has_subseq(
	const char *haystack,
	size_t hlen,
	const char *needle,
	size_t nlen)
{
	size_t i;
	size_t limit;
	int cmp;

	/* Rejects empty needles or needles longer than the haystack. */
	if (nlen == 0U || nlen > hlen)
		return 0;

	/* Scans every candidate offset. */
	limit = hlen - nlen;
	for (i = 0U; i <= limit; i++) {
		if (haystack[i] != needle[0])
			continue;
		cmp = memcmp(haystack + i, needle, nlen);
		if (cmp == 0)
			return 1;
	}

	/* Subsequence not found. */
	return 0;
}

/* Advances a deterministic 64-bit xorshift generator for randomized tests. */
static uint64_t
next_rand(
	uint64_t *state)
{
	uint64_t x;

	/* Applies standard xorshift64* mixing steps. */
	x = *state;
	x ^= x >> 12U;
	x ^= x << 25U;
	x ^= x >> 27U;
	*state = x;

	/* Reports the next pseudo-random 64-bit word. */
	return x * 2685821657736338717ULL;
}

/* Encodes bytes as standard base64 or base64url for test vector generation. */
static size_t
encode_b64_helper(
	const unsigned char *src,
	size_t slen,
	int url_safe,
	int pad,
	char *dst)
{
	static const char std_alpha[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	static const char url_alpha[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	const char *alpha;
	size_t i;
	size_t out;
	size_t rem;
	unsigned int b0;
	unsigned int b1;
	unsigned int b2;

	/* Picks standard or URL-safe base64 alphabet. */
	alpha = std_alpha;
	if (url_safe != 0)
		alpha = url_alpha;

	/* Encodes 3-byte input groups. */
	i = 0U;
	out = 0U;
	while (i + 3U <= slen) {
		b0 = src[i];
		b1 = src[i + 1U];
		b2 = src[i + 2U];
		dst[out] = alpha[b0 >> 2];
		dst[out + 1U] = alpha[((b0 & 0x03U) << 4) | (b1 >> 4)];
		dst[out + 2U] = alpha[((b1 & 0x0fU) << 2) | (b2 >> 6)];
		dst[out + 3U] = alpha[b2 & 0x3fU];
		out += 4U;
		i += 3U;
	}

	/* Encodes leftover 1 or 2 bytes with optional '=' padding. */
	rem = slen - i;
	if (rem == 2U) {
		b0 = src[i];
		b1 = src[i + 1U];
		dst[out] = alpha[b0 >> 2];
		dst[out + 1U] = alpha[((b0 & 0x03U) << 4) | (b1 >> 4)];
		dst[out + 2U] = alpha[(b1 & 0x0fU) << 2];
		out += 3U;
		if (pad != 0) {
			dst[out] = '=';
			out++;
		}
	} else if (rem == 1U) {
		b0 = src[i];
		dst[out] = alpha[b0 >> 2];
		dst[out + 1U] = alpha[(b0 & 0x03U) << 4];
		out += 2U;
		if (pad != 0) {
			dst[out] = '=';
			dst[out + 1U] = '=';
			out += 2U;
		}
	}

	/* Terminates the encoded string. */
	dst[out] = '\0';

	/* Reports encoded character count. */
	return out;
}

/* Percent-encodes src completely or on every other byte for test vectors. */
static size_t
percent_encode_helper(
	const char *src,
	size_t slen,
	int lower,
	int partial,
	char *dst)
{
	const char *hex;
	size_t i;
	size_t out;
	unsigned char ch;

	/* Chooses lowercase or uppercase hexadecimal digits. */
	hex = "0123456789ABCDEF";
	if (lower != 0)
		hex = "0123456789abcdef";

	/* Emits %XX triples for every byte (or alternating bytes in partial mode). */
	out = 0U;
	for (i = 0U; i < slen; i++) {
		ch = (unsigned char)src[i];
		if (partial != 0 && (i & 1U) == 0U && ch != '%') {
			dst[out] = (char)ch;
			out++;
		} else {
			dst[out] = '%';
			dst[out + 1U] = hex[ch >> 4];
			dst[out + 2U] = hex[ch & 0x0fU];
			out += 3U;
		}
	}

	/* Terminates the percent-encoded string. */
	dst[out] = '\0';

	/* Reports encoded byte length. */
	return out;
}

/* Verifies every reason word, uniqueness, non-empty keys and unknown fallbacks. */
static void
test_words_table(void)
{
	static const struct word_expect expected[] = {
		{ "name", OL_WORD_USER },
		{ "long", OL_WORD_USER },
		{ "large", OL_WORD_USER },
		{ "read_only", OL_WORD_USER },
		{ "gone", OL_WORD_USER },
		{ "source", OL_WORD_USER },
		{ "conflict", OL_WORD_USER },
		{ "needs", OL_WORD_USER },
		{ "returned", OL_WORD_USER },
		{ "unknown", OL_WORD_USER },
		{ "unreadable", OL_WORD_USER },
		{ "damaged", OL_WORD_USER },
		{ "address", OL_WORD_USER },
		{ "crossing", OL_WORD_USER },
		{ "rule", OL_WORD_USER },
		{ "not_invited", OL_WORD_USER },
		{ "unsafe", OL_WORD_USER },
		{ "refused", OL_WORD_USER },
		{ "stalled", OL_WORD_AUTO },
		{ "failing", OL_WORD_AUTO },
		{ "busy", OL_WORD_AUTO },
		{ "locked", OL_WORD_AUTO },
		{ "disk", OL_WORD_AUTO },
		{ "full", OL_WORD_ACCOUNT },
		{ "sign_in", OL_WORD_ACCOUNT },
		{ "denied", OL_WORD_ACCOUNT },
		{ "offline", OL_WORD_ACCOUNT },
		{ "newer", OL_WORD_ACCOUNT },
		{ "mount", OL_WORD_ACCOUNT },
		{ "cloud_folder", OL_WORD_ACCOUNT },
		{ "cloud_access", OL_WORD_ACCOUNT },
		{ "crowded", OL_WORD_ACCOUNT },
		{ "service", OL_WORD_ACCOUNT }
	};
	static const char *const unknowns[] = {
		NULL,
		"",
		"not_a_word",
		"REFUSED",
		"name ",
		"clash",
		"stalled_extra"
	};
	const struct ol_word *seen[64];
	const struct ol_word *entry;
	const struct ol_word *refused;
	const struct ol_word *unreadable;
	const struct ol_word *damaged;
	size_t count;
	size_t ucount;
	size_t i;
	size_t j;
	int cmp;
	int valid_utf8;

	/* Verifies each known word resolves to a distinct, complete descriptor. */
	count = sizeof(expected) / sizeof(expected[0]);
	for (i = 0U; i < count; i++) {
		entry = ol_word_find(expected[i].word);
		seen[i] = entry;
		if (entry == NULL) {
			fail_case("words", expected[i].word, "ol_word_find returned NULL");
			continue;
		}

		/* Checks returned word name, flags and non-empty UTF-8 message keys. */
		cmp = strcmp(entry->word, expected[i].word);
		if (cmp != 0)
			fail_case("words", expected[i].word, "returned wrong word");
		if (entry->flags != expected[i].flags)
			fail_case("words", expected[i].word, "unexpected classification flags");
		if (entry->reason == NULL || entry->reason[0] == '\0')
			fail_case("words", expected[i].word, "missing reason key");
		if (entry->next == NULL) {
			fail_case("words", expected[i].word, "missing next key");
		} else if (strcmp(expected[i].word, "crowded") == 0) {
			if (entry->next[0] != '\0')
				fail_case("words", expected[i].word, "crowded next key must be empty");
		} else if (entry->next[0] == '\0') {
			fail_case("words", expected[i].word, "missing next key");
		}
		if (entry->reason != NULL) {
			valid_utf8 = is_valid_utf8(entry->reason);
			if (valid_utf8 == 0)
				fail_case("words", expected[i].word, "reason is not valid UTF-8");
		}

		/* Verifies next key is valid UTF-8. */
		if (entry->next != NULL) {
			valid_utf8 = is_valid_utf8(entry->next);
			if (valid_utf8 == 0)
				fail_case("words", expected[i].word, "next is not valid UTF-8");
		}
	}

	/* Verifies no two distinct word names collide onto the same table entry. */
	for (i = 0U; i < count; i++) {
		for (j = i + 1U; j < count; j++) {
			if (seen[i] == seen[j])
				fail_case("words", expected[i].word, "duplicate table entry pointer");
			cmp = strcmp(expected[i].word, expected[j].word);
			if (cmp == 0)
				fail_case("words", expected[i].word, "duplicate word in expected list");
		}
	}

	/* Verifies unreadable and damaged have distinct words with matching keys. */
	unreadable = ol_word_find("unreadable");
	damaged = ol_word_find("damaged");
	cmp = strcmp(unreadable->reason, damaged->reason);
	if (cmp != 0)
		fail_case("words", "unreadable_damaged", "reason mismatch");
	cmp = strcmp(unreadable->next, damaged->next);
	if (cmp != 0)
		fail_case("words", "unreadable_damaged", "next mismatch");

	/* Verifies unknown, NULL and empty inputs always fall back to "refused". */
	refused = ol_word_find("refused");
	ucount = sizeof(unknowns) / sizeof(unknowns[0]);
	for (i = 0U; i < ucount; i++) {
		entry = ol_word_find(unknowns[i]);
		if (entry != refused)
			fail_case("words", "unknown_fallback", "did not fall back to refused entry");
	}
}

/* Verifies exact 5-minute stall boundary (299,999 ms vs 300,000 ms). */
static void
test_stall_five_minute_boundary(void)
{
	struct ol_stall stall;
	const char *state;
	int64_t now;
	int step;
	int cmp;

	/* Advances nine 30-second heartbeats (270,000 ms total) with zero progress. */
	ol_stall_new(&stall);
	now = 10000LL;
	ol_stall_begin(&stall, now, 0U);
	for (step = 0; step < 9; step++) {
		now += 30000LL;
		ol_stall_run(&stall, now, 1);
		state = ol_stall_state(&stall, now);
		if (state != NULL)
			fail_case("stall", "five_min_before", "stalled early during first 270s");
	}

	/* Checks 299,999 ms (1 ms short of 5 minutes) and exact 300,000 ms. */
	state = ol_stall_state(&stall, now + 29999LL);
	if (state != NULL)
		fail_case("stall", "five_min_minus_1ms", "stalled at 299,999 ms");

	state = ol_stall_state(&stall, now + 30000LL);
	if (state == NULL) {
		fail_case("stall", "five_min_exact", "did not stall at 300,000 ms");
	} else {
		cmp = strcmp(state, "stalled");
		if (cmp != 0)
			fail_case("stall", "five_min_exact", "expected stalled at 300,000 ms");
	}

	/* Commits the heartbeat at 299,999 ms and then steps 1 ms to 300,000 ms. */
	ol_stall_run(&stall, now + 29999LL, 1);
	state = ol_stall_state(&stall, now + 29999LL);
	if (state != NULL)
		fail_case("stall", "five_min_run_minus_1ms", "stalled after run at 299,999 ms");

	ol_stall_run(&stall, now + 30000LL, 1);
	state = ol_stall_state(&stall, now + 30000LL);
	if (state == NULL) {
		fail_case("stall", "five_min_run_exact", "did not stall after run at 300,000 ms");
	} else {
		cmp = strcmp(state, "stalled");
		if (cmp != 0)
			fail_case("stall", "five_min_run_exact", "expected stalled after run");
	}
}

/*
 * Verifies repeated cutoffs at the same offset: the first restart is allowed
 * to take more than 5 minutes while advancing now_at, while the second restart
 * stalls after 5 minutes because most did not advance.
 */
static void
test_stall_cutoff_restarts(void)
{
	struct ol_stall stall;
	const char *state;
	int64_t now;
	uint64_t pos;
	int step;
	int cmp;

	/* Initial transfer climbs to 100 MB, then fails. */
	ol_stall_new(&stall);
	now = 1000LL;
	ol_stall_begin(&stall, now, 0U);
	for (step = 1; step <= 10; step++) {
		now += 10000LL;
		ol_stall_at(&stall, now, (uint64_t)step * 10000000ULL);
	}

	/* Ends the initial upload with a failure. */
	ol_stall_failed(&stall, now);

	/* First restart from 0 takes 10 minutes to reach 90 MB without stalling. */
	now += 5000LL;
	ol_stall_begin(&stall, now, 0U);
	pos = 0U;
	for (step = 0; step < 20; step++) {
		now += 30000LL;
		pos += 4500000ULL;
		ol_stall_at(&stall, now, pos);
		state = ol_stall_state(&stall, now);
		if (state != NULL)
			fail_case("stall", "first_restart_grace", "stalled during first restart");
	}

	/* Ends the first restart with a failure before reaching 100 MB. */
	ol_stall_failed(&stall, now);

	/* Second restart from 0 cannot reset still below most; must stall at 5 minutes. */
	now += 5000LL;
	ol_stall_begin(&stall, now, 0U);
	pos = 0U;
	for (step = 0; step < 9; step++) {
		now += 30000LL;
		pos += 4500000ULL;
		ol_stall_at(&stall, now, pos);
		state = ol_stall_state(&stall, now);
		if (state != NULL)
			fail_case("stall", "second_restart_early", "stalled before 5 min on second restart");
	}

	/* Still NULL at 299,999 ms, then "stalled" at 300,000 ms even though now_at moved. */
	state = ol_stall_state(&stall, now + 29999LL);
	if (state != NULL)
		fail_case("stall", "second_restart_299999", "stalled at 299,999 ms");

	now += 30000LL;
	pos += 4500000ULL;
	ol_stall_at(&stall, now, pos);
	state = ol_stall_state(&stall, now);
	if (state == NULL) {
		fail_case("stall", "second_restart_stalled", "did not catch repeated restart loop");
	} else {
		cmp = strcmp(state, "stalled");
		if (cmp != 0)
			fail_case("stall", "second_restart_stalled", "expected stalled on second restart");
	}
}

/* Verifies a very slow transfer advancing 1 byte every 270s runs 1 hour without stalling. */
static void
test_stall_slow_transfer_one_hour(void)
{
	struct ol_stall stall;
	const char *state;
	int64_t now;
	int64_t end;
	int64_t next_byte;
	uint64_t confirmed;

	/* Steps every 30s for 1 hour (3,600,000 ms), advancing 1 byte every 270s. */
	ol_stall_new(&stall);
	now = 0LL;
	end = 3600000LL;
	next_byte = 270000LL;
	confirmed = 0U;
	ol_stall_begin(&stall, now, 0U);
	while (now < end) {
		now += 30000LL;
		if (now >= next_byte) {
			confirmed++;
			ol_stall_at(&stall, now, confirmed);
			next_byte += 270000LL;
		} else {
			ol_stall_run(&stall, now, 1);
		}

		/* Ensures the slow transfer never triggers a stall. */
		state = ol_stall_state(&stall, now);
		if (state != NULL) {
			fail_case("stall", "slow_one_hour", "slow transfer was stopped");
			break;
		}
	}
}

/* Verifies a 10 GB upload that restarts once in the middle completes all 10 GB. */
static void
test_stall_ten_gb_single_restart(void)
{
	struct ol_stall stall;
	const char *state;
	uint64_t total;
	uint64_t chunk;
	uint64_t pos;
	int64_t now;

	/* Uploads 0..5 GB over 10 minutes, then session drops. */
	total = 10000000000ULL;
	chunk = 250000000ULL;
	ol_stall_new(&stall);
	now = 5000LL;
	ol_stall_begin(&stall, now, 0U);
	for (pos = chunk; pos <= 5000000000ULL; pos += chunk) {
		now += 30000LL;
		ol_stall_at(&stall, now, pos);
		state = ol_stall_state(&stall, now);
		if (state != NULL)
			fail_case("stall", "ten_gb_part1", "stalled during initial upload");
	}

	/* Drops the upload session halfway through the 10 GB file. */
	ol_stall_failed(&stall, now);

	/* Restarts once from 0, taking 10 minutes to catch up to 5 GB and 10 more to finish. */
	now += 10000LL;
	ol_stall_begin(&stall, now, 0U);
	for (pos = chunk; pos <= total; pos += chunk) {
		now += 30000LL;
		ol_stall_at(&stall, now, pos);
		state = ol_stall_state(&stall, now);
		if (state != NULL) {
			fail_case("stall", "ten_gb_restart", "stalled during single restart to 10 GB");
			break;
		}
	}

	/* Confirms final high-water mark and cleared failure/restart counters. */
	if (stall.most != total || stall.failures != 0U || stall.restarts != 0U)
		fail_case("stall", "ten_gb_final", "final counters did not reset after passing most");
}

/* Verifies 5 consecutive failures trigger "failing" and progress resets the count. */
static void
test_stall_five_failures(void)
{
	struct ol_stall stall;
	const char *state;
	int64_t now;
	int i;
	int cmp;

	/* Four failures leave state NULL. */
	ol_stall_new(&stall);
	now = 1000LL;
	for (i = 0; i < 4; i++) {
		ol_stall_begin(&stall, now, 0U);
		now += 1000LL;
		ol_stall_failed(&stall, now);
		now += 1000LL;
		state = ol_stall_state(&stall, now);
		if (state != NULL)
			fail_case("stall", "four_failures", "reported failing before 5th failure");
	}

	/* Advancing most clears failures back to 0. */
	ol_stall_begin(&stall, now, 0U);
	now += 1000LL;
	ol_stall_at(&stall, now, 4096U);
	if (stall.failures != 0U)
		fail_case("stall", "progress_clears_failures", "failures did not clear on progress");

	/* Five new failures trigger "failing". */
	for (i = 0; i < 4; i++) {
		ol_stall_begin(&stall, now, 4096U);
		now += 1000LL;
		ol_stall_failed(&stall, now);
		now += 1000LL;
		state = ol_stall_state(&stall, now);
		if (state != NULL)
			fail_case("stall", "five_failures_early", "reported failing at < 5");
	}

	/* Fifth consecutive failure must report "failing". */
	ol_stall_begin(&stall, now, 4096U);
	now += 1000LL;
	ol_stall_failed(&stall, now);
	state = ol_stall_state(&stall, now);
	if (state == NULL) {
		fail_case("stall", "five_failures_exact", "did not report failing at 5 failures");
	} else {
		cmp = strcmp(state, "failing");
		if (cmp != 0)
			fail_case("stall", "five_failures_exact", "expected failing at 5 failures");
	}
}

/* Verifies offline, sync off, Retry-After, queue waits and 8-hour sleep jumps do not stall. */
static void
test_stall_uncounted_and_sleep(void)
{
	struct ol_stall stall;
	const char *state;
	int64_t now;
	int step;
	int cmp;

	/* Runs actively for 2 minutes (120,000 ms). */
	ol_stall_new(&stall);
	now = 0LL;
	ol_stall_begin(&stall, now, 0U);
	for (step = 0; step < 4; step++) {
		now += 30000LL;
		ol_stall_run(&stall, now, 1);
	}

	/* Confirms active baseline before testing uncounted pauses. */
	if (stall.still != 120000LL)
		fail_case("stall", "pre_pause_still", "expected 120,000 ms before pauses");

	/* Offline pause (20 min). */
	ol_stall_run(&stall, now, 0);
	now += 20LL * 60000LL;
	ol_stall_run(&stall, now, 1);

	/* Sync off pause (1 hour). */
	ol_stall_run(&stall, now, 0);
	now += 60LL * 60000LL;
	ol_stall_run(&stall, now, 1);

	/* Service Retry-After wait (15 min). */
	ol_stall_run(&stall, now, 0);
	now += 15LL * 60000LL;
	ol_stall_run(&stall, now, 1);

	/* Queue turn wait (10 min). */
	ol_stall_run(&stall, now, 0);
	now += 10LL * 60000LL;
	ol_stall_run(&stall, now, 1);

	if (stall.still != 120000LL)
		fail_case("stall", "pauses_uncounted", "paused time was counted into still");
	state = ol_stall_state(&stall, now);
	if (state != NULL)
		fail_case("stall", "pauses_state", "stalled during uncounted pauses");

	/* Tests an 8-hour sleep jump while running: at most 60,000 ms is charged. */
	ol_stall_new(&stall);
	now = 1000LL;
	ol_stall_begin(&stall, now, 0U);
	now += 8LL * 3600LL * 1000LL;
	ol_stall_run(&stall, now, 1);
	if (stall.still != 60000LL)
		fail_case("stall", "sleep_cap", "8-hour sleep jump was not capped at 60s");
	state = ol_stall_state(&stall, now);
	if (state != NULL)
		fail_case("stall", "sleep_no_stall", "8-hour sleep jump caused immediate stall");

	/* Verifies state query after another 8-hour jump also caps the delta at 60s. */
	state = ol_stall_state(&stall, now + 8LL * 3600LL * 1000LL);
	if (state != NULL)
		fail_case("stall", "sleep_state_cap", "8-hour jump in ol_stall_state was not capped");

	/* Verifies 4 additional active minutes (240,000 ms) reach 300,000 ms and stall. */
	for (step = 0; step < 8; step++) {
		now += 30000LL;
		ol_stall_run(&stall, now, 1);
	}

	/* Confirms stall at 300,000 ms total counted time. */
	state = ol_stall_state(&stall, now);
	if (state == NULL) {
		fail_case("stall", "post_sleep_stall", "did not stall after 240s following 60s cap");
	} else {
		cmp = strcmp(state, "stalled");
		if (cmp != 0)
			fail_case("stall", "post_sleep_stall", "expected stalled after 240s");
	}
}

/* Verifies backwards monotonic timestamps never corrupt still or wrap to huge values. */
static void
test_stall_monotonic_guard(void)
{
	struct ol_stall stall;
	const char *state;

	/* Advances 60s, then passes backwards timestamps to run, at and state. */
	ol_stall_new(&stall);
	ol_stall_begin(&stall, 100000LL, 0U);
	ol_stall_run(&stall, 130000LL, 1);
	ol_stall_run(&stall, 160000LL, 1);
	if (stall.still != 60000LL)
		fail_case("stall", "monotonic_setup", "expected 60,000 ms");

	ol_stall_run(&stall, 50000LL, 1);
	ol_stall_at(&stall, 10000LL, 0U);
	state = ol_stall_state(&stall, 0LL);
	if (state != NULL || stall.still != 60000LL || stall.last != 160000LL)
		fail_case("stall", "monotonic_backwards", "backwards clock corrupted stall state");

	state = ol_stall_state(&stall, -1000000LL);
	if (state != NULL)
		fail_case("stall", "monotonic_negative", "negative clock falsely stalled");

	/* Resumes advancing forward past last = 160,000 ms. */
	ol_stall_run(&stall, 190000LL, 1);
	if (stall.still != 90000LL)
		fail_case("stall", "monotonic_resume", "expected 90,000 ms after resuming forward");
}

/* Verifies ol_stall_retry and persisting/restoring most and failures through JSON. */
static void
test_stall_retry_and_persist(void)
{
	struct ol_stall stall;
	struct ol_stall restored;
	struct mj_value *obj;
	struct mj_value *parsed;
	char *json_text;
	const char *state;
	int64_t saved_most;
	int64_t saved_failures;
	int64_t now;
	int step;
	int error;
	int cmp;

	/* Builds state with most = 50 MB and 4 failures. */
	ol_stall_new(&stall);
	ol_stall_begin(&stall, 1000LL, 0U);
	ol_stall_at(&stall, 2000LL, 50000000ULL);
	ol_stall_failed(&stall, 3000LL);
	ol_stall_begin(&stall, 4000LL, 50000000ULL);
	ol_stall_failed(&stall, 5000LL);
	ol_stall_begin(&stall, 6000LL, 50000000ULL);
	ol_stall_failed(&stall, 7000LL);
	ol_stall_begin(&stall, 8000LL, 50000000ULL);
	ol_stall_failed(&stall, 9000LL);

	/* Persists most and failures in JSON and restores them into a fresh detector. */
	obj = mj_new(MJ_OBJECT);
	if (obj == NULL) {
		fail_case("stall", "persist_alloc", "mj_new returned NULL");
		return;
	}

	/* Encodes most and failures as JSON integer fields. */
	error = ol_json_set_integer(obj, "most", (int64_t)stall.most);
	if (error != 0)
		fail_case("stall", "persist_set_most", "ol_json_set_integer failed");
	error = ol_json_set_integer(obj, "failures", (int64_t)stall.failures);
	if (error != 0)
		fail_case("stall", "persist_set_failures", "ol_json_set_integer failed");

	json_text = NULL;
	error = ol_json_write(obj, &json_text, NULL);
	mj_free(obj);
	if (error != 0 || json_text == NULL) {
		fail_case("stall", "persist_write", "ol_json_write failed");
		return;
	}

	parsed = NULL;
	error = ol_json_parse(json_text, strlen(json_text), &parsed);
	free(json_text);
	if (error != 0 || parsed == NULL) {
		fail_case("stall", "persist_parse", "ol_json_parse failed");
		return;
	}

	/* Extracts persisted most and failures from the parsed JSON object. */
	saved_most = 0;
	saved_failures = 0;
	error = ol_json_integer(parsed, "most", &saved_most);
	if (error != 0)
		fail_case("stall", "persist_get_most", "ol_json_integer failed");
	error = ol_json_integer(parsed, "failures", &saved_failures);
	if (error != 0)
		fail_case("stall", "persist_get_failures", "ol_json_integer failed");
	mj_free(parsed);

	/* One more failure on the restored detector reaches 5 and reports "failing". */
	ol_stall_new(&restored);
	restored.most = (uint64_t)saved_most;
	restored.failures = (unsigned)saved_failures;
	ol_stall_begin(&restored, 20000LL, restored.most);
	ol_stall_failed(&restored, 21000LL);
	state = ol_stall_state(&restored, 21000LL);
	if (state == NULL) {
		fail_case("stall", "persist_failing", "restored 4 failures + 1 did not report failing");
	} else {
		cmp = strcmp(state, "failing");
		if (cmp != 0)
			fail_case("stall", "persist_failing", "expected failing after restore");
	}

	/* ol_stall_retry resets time and counts while preserving most. */
	ol_stall_retry(&restored);
	if (restored.most != 50000000ULL ||
	    restored.still != 0 ||
	    restored.failures != 0U ||
	    restored.restarts != 0U ||
	    restored.running != 0)
		fail_case("stall", "retry_fields", "ol_stall_retry did not preserve most and zero rest");
	state = ol_stall_state(&restored, 25000LL);
	if (state != NULL)
		fail_case("stall", "retry_state", "state not NULL right after ol_stall_retry");

	/* Behavioral check: after retry, two cutoffs below preserved most stall at 5 minutes. */
	now = 30000LL;
	ol_stall_begin(&restored, now, 0U);
	now += 30000LL;
	ol_stall_at(&restored, now, 20000000ULL);
	ol_stall_failed(&restored, now);

	now += 5000LL;
	ol_stall_begin(&restored, now, 0U);
	for (step = 0; step < 10; step++) {
		now += 30000LL;
		ol_stall_at(&restored, now, (uint64_t)(step + 1) * 2000000ULL);
	}

	/* Confirms the second restart stalled because most remained at 50 MB. */
	state = ol_stall_state(&restored, now);
	if (state == NULL) {
		fail_case("stall", "retry_keeps_most_behavior", "second restart after retry did not stall");
	} else {
		cmp = strcmp(state, "stalled");
		if (cmp != 0)
			fail_case("stall", "retry_keeps_most_behavior", "expected stalled on second restart");
	}
}

/*
 * Verifies that a 10 GB upload that stalled can recover from byte 0 to 10 GB
 * on the 30-minute automatic retry, even when catching back up to the previous
 * high-water mark takes longer than 5 minutes.
 */
static void
test_stall_ten_gb_auto_retry(void)
{
	struct ol_stall stall;
	const char *state;
	uint64_t total;
	uint64_t chunk;
	uint64_t pos;
	int64_t now;
	int step;
	int cmp;

	/* Uploads to 6 GB, then loops twice from 0 until it stalls. */
	total = 10000000000ULL;
	chunk = 250000000ULL;
	ol_stall_new(&stall);
	now = 0LL;
	ol_stall_begin(&stall, now, 0U);
	for (pos = chunk; pos <= 6000000000ULL; pos += chunk) {
		now += 15000LL;
		ol_stall_at(&stall, now, pos);
	}

	/* Drops the initial upload at 6 GB. */
	ol_stall_failed(&stall, now);

	/* First restart gets cut at 3 GB. */
	now += 5000LL;
	ol_stall_begin(&stall, now, 0U);
	now += 30000LL;
	ol_stall_at(&stall, now, 3000000000ULL);
	ol_stall_failed(&stall, now);

	/* Second restart stalls after 5 minutes without passing 6 GB. */
	now += 5000LL;
	ol_stall_begin(&stall, now, 0U);
	for (step = 0; step < 10; step++) {
		now += 30000LL;
		ol_stall_at(&stall, now, (uint64_t)(step + 1) * 100000000ULL);
	}

	/* Confirms the transfer entered the stalled state before waiting 30 minutes. */
	state = ol_stall_state(&stall, now);
	if (state == NULL) {
		fail_case("stall", "ten_gb_auto_pre", "expected stalled before 30-min retry");
		return;
	}

	/* Confirms the exact reason word is "stalled". */
	cmp = strcmp(state, "stalled");
	if (cmp != 0)
		fail_case("stall", "ten_gb_auto_pre", "expected stalled word before 30-min retry");

	/* Waits 30 minutes, starts the automatic retry with ol_stall_retry, and runs to 10 GB. */
	now += 30LL * 60000LL;
	ol_stall_retry(&stall);
	if (stall.most != 6000000000ULL)
		fail_case("stall", "ten_gb_auto_keep_most", "ol_stall_retry lost most");

	/* Re-uploads 0..6 GB over 12 minutes (24 steps * 30s > 5 min), then 6..10 GB. */
	ol_stall_begin(&stall, now, 0U);
	for (pos = chunk; pos <= total; pos += chunk) {
		now += 30000LL;
		ol_stall_at(&stall, now, pos);
		state = ol_stall_state(&stall, now);
		if (state != NULL) {
			fail_case("stall", "ten_gb_auto_retry", "30-minute automatic retry stalled");
			break;
		}
	}

	if (stall.most != total || stall.restarts != 0U || stall.failures != 0U)
		fail_case("stall", "ten_gb_auto_done", "10 GB automatic retry did not finish cleanly");
}

/* Exercises ol_detail_code on valid codes, disallowed delimiters, length cap and small rooms. */
static void
test_detail_code_cases(void)
{
	char buf[80];
	char long_in[96];
	size_t len;
	int cmp;

	/* Keeps alphanumerics, '.', '_' and '-' and stops at the first other character. */
	ol_detail_code("serviceNotAvailable", buf, sizeof(buf));
	cmp = strcmp(buf, "serviceNotAvailable");
	if (cmp != 0)
		fail_case("detail_code", "basic", "valid code altered");

	ol_detail_code("err.code_1-2 extra/path", buf, sizeof(buf));
	cmp = strcmp(buf, "err.code_1-2");
	if (cmp != 0)
		fail_case("detail_code", "cut_at_space", "did not cut at space");

	ol_detail_code("abc/def", buf, sizeof(buf));
	cmp = strcmp(buf, "abc");
	if (cmp != 0)
		fail_case("detail_code", "cut_at_slash", "did not cut at slash");

	ol_detail_code(" leading", buf, sizeof(buf));
	if (buf[0] != '\0')
		fail_case("detail_code", "leading_bad", "expected empty string");

	ol_detail_code(NULL, buf, sizeof(buf));
	if (buf[0] != '\0')
		fail_case("detail_code", "null_input", "expected empty string");

	/* Caps at 64 characters even when input and buffer are longer. */
	memset(long_in, 'A', 80U);
	long_in[80] = '\0';
	ol_detail_code(long_in, buf, sizeof(buf));
	len = strlen(buf);
	if (len != 64U)
		fail_case("detail_code", "max_64", "expected exactly 64 characters");

	/* Respects small destination buffers including room == 1. */
	ol_detail_code("abcdef", buf, 4U);
	cmp = strcmp(buf, "abc");
	if (cmp != 0)
		fail_case("detail_code", "small_room", "did not respect room == 4");

	ol_detail_code("abcdef", buf, 1U);
	if (buf[0] != '\0')
		fail_case("detail_code", "room_1", "expected empty string for room == 1");
}

/* Exercises 45+ table-driven sanitization cases covering tokens, URLs, encodings, UTF-8 and bidi. */
static void
test_detail_clean_table(void)
{
	static const struct clean_case cases[] = {
		/* Basic valid messages */
		{ "plain_english", "The service is temporarily unavailable.", NULL, NULL,
		  "The service is temporarily unavailable." },
		{ "plain_japanese", "\xe3\x82\xb5\xe3\x83\xbc\xe3\x83\x93\xe3\x82\xb9\xe3\x81\x8c\xe5\xbf\x9c\xe7\xad\x94\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x9b\xe3\x82\x93\xe3\x80\x82",
		  NULL, NULL,
		  "\xe3\x82\xb5\xe3\x83\xbc\xe3\x83\x93\xe3\x82\xb9\xe3\x81\x8c\xe5\xbf\x9c\xe7\xad\x94\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x9b\xe3\x82\x93\xe3\x80\x82" },
		{ "empty_input", "", NULL, NULL, "" },
		{ "whitespace_only", "   \r\n\t\v\f  ", NULL, NULL, "" },

		/* Control characters, newlines and whitespace collapsing */
		{ "newlines_crlf", "Line one\r\nLine two\nLine three\rLine four", NULL, NULL,
		  "Line one Line two Line three Line four" },
		{ "tabs_and_spaces", "  alpha\t\t  beta  \n  gamma  ", NULL, NULL,
		  "alpha beta gamma" },
		{ "c0_controls", "err\x01\x02\x07\x1b[31mred\x7f" "end", NULL, NULL,
		  "err [31mred end" },
		{ "c1_controls", "before\xc2\x80\xc2\x85\xc2\x9f" "after", NULL, NULL,
		  "before after" },
		{ "unicode_line_seps", "first\xe2\x80\xa8second\xe2\x80\xa9third", NULL, NULL,
		  "first second third" },

		/* Bidirectional control characters (all 12 UAX #9 code points) */
		{ "bidi_rlo_pdf", "file\xe2\x80\xae" "txt.exe\xe2\x80\xac" "done", NULL, NULL,
		  "file txt.exe done" },
		{ "bidi_lre_rle_lro", "a\xe2\x80\xaa" "b\xe2\x80\xab" "c\xe2\x80\xad" "d", NULL, NULL,
		  "a b c d" },
		{ "bidi_isolates", "a\xe2\x81\xa6" "b\xe2\x81\xa7" "c\xe2\x81\xa8" "d\xe2\x81\xa9" "e", NULL, NULL,
		  "a b c d e" },
		{ "bidi_marks", "a\xd8\x9c" "b\xe2\x80\x8e" "c\xe2\x80\x8f" "d", NULL, NULL,
		  "a b c d" },

		/* Invalid UTF-8 sequences replaced with U+FFFD */
		{ "utf8_lone_cont", "bad\x80" "ok", NULL, NULL,
		  "bad\xef\xbf\xbd" "ok" },
		{ "utf8_ff", "bad\xff" "ok", NULL, NULL,
		  "bad\xef\xbf\xbd" "ok" },
		{ "utf8_overlong_2", "a\xc0\xaf" "b", NULL, NULL,
		  "a\xef\xbf\xbd\xef\xbf\xbd" "b" },
		{ "utf8_overlong_3", "a\xe0\x80\xaf" "b", NULL, NULL,
		  "a\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd" "b" },
		{ "utf8_surrogate", "a\xed\xa0\x80" "b", NULL, NULL,
		  "a\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd" "b" },
		{ "utf8_past_max", "a\xf4\x90\x80\x80" "b", NULL, NULL,
		  "a\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd" "b" },
		{ "utf8_truncated_tail", "ok\xe3\x81", NULL, NULL,
		  "ok\xef\xbf\xbd\xef\xbf\xbd" },

		/* URL stripping (query, fragment, user:pass@) */
		{ "url_http_query", "GET http://example.com/v1/items?a=1&b=2 failed", NULL, NULL,
		  "GET http://example.com/v1/items failed" },
		{ "url_https_query_frag", "PUT https://api.example.com/a/b?k=v#top failed", NULL, NULL,
		  "PUT https://api.example.com/a/b failed" },
		{ "url_frag_before_query", "See https://api.example.com/a#sec?k=v now", NULL, NULL,
		  "See https://api.example.com/a now" },
		{ "url_userinfo", "PUT https://alice:s3cr3t@api.example.com/a?x=1 failed", NULL, NULL,
		  "PUT https://api.example.com/a failed" },
		{ "url_userinfo_at_in_pass", "GET https://alice:p@ss@api.example.com:8443/a#f", NULL, NULL,
		  "GET https://api.example.com:8443/a" },
		{ "url_user_only", "GET https://tok@api.example.com/p", NULL, NULL,
		  "GET https://api.example.com/p" },
		{ "url_uppercase_scheme", "See HTTPS://User:Pass@Host.Example/Path?Sig=1", NULL, NULL,
		  "See HTTPS://Host.Example/Path" },
		{ "url_two_urls", "From http://u:p@h1/p1?a=1 to https://c:d@h2/p2#z", NULL, NULL,
		  "From http://h1/p1 to https://h2/p2" },
		{ "url_in_quotes_parens", "(\"https://u:p@h/p?q=1\")", NULL, NULL,
		  "(\"https://h/p\")" },
		{ "url_at_in_path_kept", "GET https://host/users/alice@example.com?x=1", NULL, NULL,
		  "GET https://host/users/alice@example.com" },
		{ "non_url_email_kept", "Mailbox alice@example.com is full.", NULL, NULL,
		  "Mailbox alice@example.com is full." },

		/* Built-in JWT ("eyJ" >= 20) and "Bearer " rules */
		{ "jwt_at_start", "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0", NULL, NULL, "" },
		{ "jwt_exact_20", "token=eyJhbGciOiJIUzI1NiJ9 rejected", NULL, NULL, "" },
		{ "jwt_inside_url_query", "PUT https://host/p?jwt=eyJhbGciOiJIUzI1NiJ9 failed",
		  NULL, NULL, "" },
		{ "jwt_19_chars_ok", "word eyJ1234567890123456. ok", NULL, NULL,
		  "word eyJ1234567890123456. ok" },
		{ "jwt_mid_word_ok", "keyJsonSerializationError occurred", NULL, NULL,
		  "keyJsonSerializationError occurred" },
		{ "bearer_upper", "Authorization: Bearer abc123xyz failed", NULL, NULL, "" },
		{ "bearer_lower", "rejected bearer mytokenvalue", NULL, NULL, "" },
		{ "bearer_tab", "header BEARER\tsecret_tok", NULL, NULL, "" },
		{ "bearer_percent_space", "header Bearer%20secret_tok", NULL, NULL, "" },
		{ "basic_prose_not_wiped", "Basic authentication is disabled for this tenant.",
		  "MyActualPassword99", NULL,
		  "Basic authentication is disabled for this tenant." },

		/* Secret matching (raw, URL query/userinfo, percent, base64, base64url, Basic) */
		{ "secret_raw", "Error processing tok_9876543210abcdef on server",
		  "tok_9876543210abcdef", NULL, "" },
		{ "secret_in_url_query_wipes_all",
		  "PUT https://upload.example.com/v1/item?tempauth=SIG_SECRET_VALUE_42 failed",
		  "SIG_SECRET_VALUE_42", NULL, "" },
		{ "secret_in_url_userinfo_wipes_all",
		  "GET https://alice:PASS_SECRET_99@dav.example.com/cal failed",
		  "PASS_SECRET_99", NULL, "" },
		{ "secret_full_session_url_wipes_all",
		  "Failed PUT https://upload.example.com/sess/xyz?sig=12345",
		  "https://upload.example.com/sess/xyz?sig=12345", NULL, "" },
		{ "secret_percent_upper",
		  "Rejected p%40ss%2Fw%3Ao%2Br%3Fd%3D1%262 in request",
		  "p@ss/w:o+r?d=1&2", NULL, "" },
		{ "secret_percent_lower_partial",
		  "Rejected p%40ss/w%3ao+r?d=1%262 in request",
		  "p@ss/w:o+r?d=1&2", NULL, "" },
		{ "secret_percent_double",
		  "Rejected tok%252Fsecret%253D1 in request",
		  "tok/secret=1", NULL, "" },
		{ "secret_percent_plus_space",
		  "Rejected my+secret+passphrase in query",
		  "my secret passphrase", NULL, "" },
		{ "secret_percent_nul_smuggle",
		  "prefix%00MY_SECRET_TOKEN_XYZ suffix",
		  "MY_SECRET_TOKEN_XYZ", NULL, "" },
		{ "secret_b64_standard",
		  "Token czNjcjN0LXBAc3N3MHJkIQ== was refused",
		  "s3cr3t-p@ssw0rd!", NULL, "" },
		{ "secret_b64url",
		  "Value czNjcjN0LXBAc3N3MHJkIQ rejected",
		  "s3cr3t-p@ssw0rd!", NULL, "" },
		{ "secret_b64url_special_chars",
		  "Value Pz4_Pj8-Pz4_ rejected",
		  "?>?>?>?>?", NULL, "" },
		{ "secret_basic_align0",
		  "Authorization: Basic dXM6czNjcjN0LXBAc3N3MHJkIQ==",
		  "s3cr3t-p@ssw0rd!", NULL, "" },
		{ "secret_basic_align1",
		  "Authorization: Basic dXNlOnMzY3IzdC1wQHNzdzByZCE=",
		  "s3cr3t-p@ssw0rd!", NULL, "" },
		{ "secret_basic_align2",
		  "Authorization: Basic dXNlcjpzM2NyM3QtcEBzc3cwcmQh",
		  "s3cr3t-p@ssw0rd!", NULL, "" },
		{ "secret_basic_percent_encoded",
		  "Header Basic%20dXNlcjpzM2NyM3QtcEBzc3cwcmQh failed",
		  "s3cr3t-p@ssw0rd!", NULL, "" },
		{ "secret_second_slot",
		  "Session /upload/opaque_session_path_8899 expired",
		  "other_secret", "/upload/opaque_session_path_8899", "" }
	};
	const char *secrets[2];
	char out[501];
	size_t count;
	size_t nsec;
	size_t i;
	int cmp;
	int valid_utf8;

	/* Runs every table entry and verifies exact output and UTF-8 validity. */
	count = sizeof(cases) / sizeof(cases[0]);
	for (i = 0U; i < count; i++) {
		nsec = 0U;
		if (cases[i].secret0 != NULL) {
			secrets[nsec] = cases[i].secret0;
			nsec++;
		}

		/* Appends optional second secret for multi-secret table cases. */
		if (cases[i].secret1 != NULL) {
			secrets[nsec] = cases[i].secret1;
			nsec++;
		}

		/* Sanitizes the input and checks UTF-8 validity and exact output. */
		ol_detail_clean(cases[i].said,
				nsec > 0U ? secrets : NULL,
				nsec,
				out,
				sizeof(out));
		valid_utf8 = is_valid_utf8(out);
		if (valid_utf8 == 0)
			fail_case("detail_clean", cases[i].name, "output is not valid UTF-8");
		cmp = strcmp(out, cases[i].expected);
		if (cmp != 0)
			fail_case("detail_clean", cases[i].name, "output mismatch");
	}
}

/* Verifies 500-byte truncation, UTF-8 character boundaries and secrets past byte 500. */
static void
test_detail_clean_truncation(void)
{
	const char *secrets[1];
	char input[700];
	char out[501];
	char small[12];
	size_t len;
	int valid_utf8;

	/* Truncates 600 ASCII bytes cleanly to 500 bytes. */
	memset(input, 'x', 600U);
	input[600] = '\0';
	ol_detail_clean(input, NULL, 0U, out, sizeof(out));
	len = strlen(out);
	if (len != 500U)
		fail_case("detail_trunc", "ascii_600", "expected 500 bytes");

	/* Does not split a 3-byte Japanese character at byte 498..500. */
	memset(input, 'a', 498U);
	memcpy(input + 498U, "\xe3\x81\x82", 3U);
	input[501] = '\0';
	ol_detail_clean(input, NULL, 0U, out, sizeof(out));
	len = strlen(out);
	valid_utf8 = is_valid_utf8(out);
	if (len != 498U || valid_utf8 == 0)
		fail_case("detail_trunc", "utf8_3byte_498", "split 3-byte UTF-8 character");

	/* Fits a 3-byte Japanese character ending exactly at byte 500. */
	memset(input, 'a', 497U);
	memcpy(input + 497U, "\xe3\x81\x82\xe3\x81\x84", 6U);
	input[503] = '\0';
	ol_detail_clean(input, NULL, 0U, out, sizeof(out));
	len = strlen(out);
	valid_utf8 = is_valid_utf8(out);
	if (len != 500U || valid_utf8 == 0)
		fail_case("detail_trunc", "utf8_3byte_500", "did not fit exact 500 bytes");

	/* Does not split a 4-byte emoji at byte 498..501. */
	memset(input, 'b', 498U);
	memcpy(input + 498U, "\xf0\x9f\x98\x80", 4U);
	input[502] = '\0';
	ol_detail_clean(input, NULL, 0U, out, sizeof(out));
	len = strlen(out);
	valid_utf8 = is_valid_utf8(out);
	if (len != 498U || valid_utf8 == 0)
		fail_case("detail_trunc", "utf8_4byte_498", "split 4-byte UTF-8 character");

	/* Detects a secret placed past byte 500 and clears the entire text. */
	memset(input, 'm', 550U);
	memcpy(input + 550U, "LATE_SECRET_TOKEN_9999", 22U);
	input[572] = '\0';
	secrets[0] = "LATE_SECRET_TOKEN_9999";
	ol_detail_clean(input, secrets, 1U, out, sizeof(out));
	if (out[0] != '\0')
		fail_case("detail_trunc", "secret_after_500", "missed secret past byte 500");

	/* Detects a secret straddling byte 495..515 and clears the entire text. */
	memset(input, 'n', 495U);
	memcpy(input + 495U, "STRADDLE_SECRET_1234", 20U);
	input[515] = '\0';
	secrets[0] = "STRADDLE_SECRET_1234";
	ol_detail_clean(input, secrets, 1U, out, sizeof(out));
	if (out[0] != '\0')
		fail_case("detail_trunc", "secret_straddle_500", "leaked prefix of straddling secret");

	/* Respects a small caller buffer without splitting UTF-8 or leaving trailing space. */
	ol_detail_clean("hello \xe3\x81\x82\xe3\x81\x84", NULL, 0U, small, 9U);
	valid_utf8 = is_valid_utf8(small);
	len = strlen(small);
	if (valid_utf8 == 0 || len != 5U)
		fail_case("detail_trunc", "small_room_utf8", "bad small-buffer UTF-8 truncation");
}

/*
 * Injects random secrets in 10 encoding and placement modes into 10,000 random
 * messages and verifies that no 12-character substring of the secret survives.
 */
static void
test_detail_clean_random_secrets(void)
{
	static const char sec_alpha[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_/.:@+?=!" "%";
	static const char noise_alpha[] =
		"abcdefgABCDEFG0123456789 .:,-/()[]\"'\n\r\t\x01\x1b\x80\xff";
	const char *secrets[1];
	char secret[64];
	char encoded[512];
	char combined[640];
	char basic_plain[96];
	char msg[1600];
	char out[501];
	uint64_t rng;
	size_t alpha_len;
	size_t noise_len;
	size_t slen;
	size_t pre_len;
	size_t post_len;
	size_t ulen;
	size_t elen;
	size_t pos;
	size_t out_len;
	size_t k;
	unsigned trial;
	unsigned mode;
	int leaked;
	int valid_utf8;

	/* Seeds deterministic PRNG and loops 10,000 secret-injection trials. */
	rng = 0x5eed12349abcdef0ULL;
	alpha_len = strlen(sec_alpha);
	noise_len = strlen(noise_alpha);
	for (trial = 0U; trial < RANDOM_SECRET_TRIALS; trial++) {
		/* Generates a random 16..47 byte secret. */
		slen = 16U + (size_t)(next_rand(&rng) % 32U);
		for (k = 0U; k < slen; k++)
			secret[k] = sec_alpha[next_rand(&rng) % alpha_len];
		secret[slen] = '\0';

		/* Picks one of ten injection encodings/placements. */
		mode = trial % 10U;
		if (mode == 0U) {
			memcpy(combined, secret, slen + 1U);
			elen = slen;
		} else if (mode == 1U) {
			elen = percent_encode_helper(secret, slen, 0, 0, combined);
		} else if (mode == 2U) {
			elen = percent_encode_helper(secret, slen, 1, 1, combined);
		} else if (mode == 3U) {
			elen = percent_encode_helper(secret, slen, 0, 0, encoded);
			elen = percent_encode_helper(encoded, elen, 0, 1, combined);
		} else if (mode == 4U) {
			elen = encode_b64_helper((const unsigned char *)secret, slen, 0, 1, combined);
		} else if (mode == 5U) {
			elen = encode_b64_helper((const unsigned char *)secret, slen, 1, 0, combined);
		} else if (mode == 6U) {
			ulen = 1U + (size_t)(next_rand(&rng) % 9U);
			for (k = 0U; k < ulen; k++)
				basic_plain[k] = (char)('a' + (next_rand(&rng) % 26U));
			basic_plain[ulen] = ':';
			memcpy(basic_plain + ulen + 1U, secret, slen);
			elen = encode_b64_helper((const unsigned char *)basic_plain,
						 ulen + 1U + slen,
						 0,
						 1,
						 encoded);
			(void)snprintf(combined, sizeof(combined), "Basic %s", encoded);
			elen = strlen(combined);
		} else if (mode == 7U) {
			(void)snprintf(combined, sizeof(combined),
				       "https://upload.example.com/v1/obj?sig=%s", secret);
			elen = strlen(combined);
		} else if (mode == 8U) {
			(void)snprintf(combined, sizeof(combined),
				       "https://usr:%s@upload.example.com/v1/obj", secret);
			elen = strlen(combined);
		} else {
			(void)snprintf(combined, sizeof(combined),
				       "https://upload.example.com/s/%s/part?x=1", secret);
			elen = strlen(combined);
		}

		/* Surrounds the injected secret with random noise before and after. */
		pre_len = (size_t)(next_rand(&rng) % 520U);
		post_len = (size_t)(next_rand(&rng) % 200U);
		pos = 0U;
		for (k = 0U; k < pre_len; k++) {
			msg[pos] = noise_alpha[next_rand(&rng) % noise_len];
			pos++;
		}

		/* Inserts the encoded secret payload between prefix and suffix noise. */
		memcpy(msg + pos, combined, elen);
		pos += elen;
		for (k = 0U; k < post_len; k++) {
			msg[pos] = noise_alpha[next_rand(&rng) % noise_len];
			pos++;
		}

		/* Terminates the randomized message buffer. */
		msg[pos] = '\0';

		/* Cleans the message and verifies the entire output is empty and leak-free. */
		secrets[0] = secret;
		ol_detail_clean(msg, secrets, 1U, out, sizeof(out));
		out_len = strlen(out);
		valid_utf8 = is_valid_utf8(out);
		if (valid_utf8 == 0) {
			fail_case("detail_random", "utf8", "random trial produced invalid UTF-8");
			break;
		}

		/* Checks 500-byte length cap on sanitized output. */
		if (out_len > OL_DETAIL_TEXT_MAX) {
			fail_case("detail_random", "length", "random trial exceeded 500 bytes");
			break;
		}

		/* Checks that the injected secret caused the entire text to be cleared. */
		if (out[0] != '\0') {
			fail_case("detail_random", "not_empty", "injected secret did not clear output");
			break;
		}

		/* Verifies no 12-character contiguous slice of the secret survived. */
		for (k = 0U; k + LEAK_SUBSTRING_LEN <= slen; k++) {
			leaked = mem_has_subseq(out, out_len, secret + k, LEAK_SUBSTRING_LEN);
			if (leaked != 0) {
				fail_case("detail_random", "leak_12", "12-char secret substring leaked");
				return;
			}
		}
	}
}

/* Exercises ol_detail_store, ol_detail_read and ol_detail_lines formatting and edge cases. */
static void
test_detail_store_read_lines(void)
{
	struct ol_detail in;
	struct ol_detail out;
	struct ol_detail empty;
	struct tm local_tm;
	const struct tm *converted;
	time_t when;
	char *json;
	char lines1[1024];
	char lines2[1024];
	char expected[1024];
	char hhmm[16];
	char small[24];
	int error;
	int cmp;
	int cmp_code;
	int cmp_text;
	int cmp_req;
	int valid_utf8;

	/* Populates all fields and round-trips through JSON. */
	memset(&in, 0, sizeof(in));
	in.time = 1735440120LL;
	in.status = 503;
	ol_detail_code("serviceNotAvailable", in.code, sizeof(in.code));
	ol_detail_clean("The service is temporarily unavailable.", NULL, 0U, in.text, sizeof(in.text));
	ol_detail_code("7c1e-9a40", in.request, sizeof(in.request));
	in.done = 32000000ULL;
	in.total = 48000000ULL;
	in.attempts = 6U;

	json = NULL;
	error = ol_detail_store(&in, &json);
	if (error != 0 || json == NULL) {
		fail_case("detail_json", "store_full", "ol_detail_store failed");
		return;
	}

	error = ol_detail_read(json, &out);
	free(json);
	if (error != 0) {
		fail_case("detail_json", "read_full", "ol_detail_read failed");
		return;
	}

	cmp_code = strcmp(out.code, in.code);
	cmp_text = strcmp(out.text, in.text);
	cmp_req = strcmp(out.request, in.request);
	if (out.time != in.time ||
	    out.status != in.status ||
	    cmp_code != 0 ||
	    cmp_text != 0 ||
	    cmp_req != 0 ||
	    out.done != in.done ||
	    out.total != in.total ||
	    out.attempts != in.attempts)
		fail_case("detail_json", "roundtrip_mismatch", "parsed struct differs from stored");

	/* Verifies ol_detail_lines output format and display == Copy identity. */
	when = (time_t)out.time;
	converted = localtime_r(&when, &local_tm);
	if (converted == NULL) {
		fail_case("detail_lines", "localtime_r", "localtime_r returned NULL");
		return;
	}

	/* Builds expected 4-line output using the local HH:MM time. */
	(void)snprintf(hhmm, sizeof(hhmm), "%02d:%02d", local_tm.tm_hour, local_tm.tm_min);
	(void)snprintf(expected, sizeof(expected),
		       "%s HTTP 503 serviceNotAvailable\n"
		       "\"The service is temporarily unavailable.\"\n"
		       "32.0 / 48.0 MB received \xc2\xb7 Attempts: 6\n"
		       "Request ID 7c1e-9a40",
		       hhmm);

	error = ol_detail_lines(&out, lines1, sizeof(lines1));
	if (error != 0)
		fail_case("detail_lines", "full_rc", "ol_detail_lines returned error");
	error = ol_detail_lines(&out, lines2, sizeof(lines2));
	if (error != 0)
		fail_case("detail_lines", "full_rc2", "second ol_detail_lines returned error");
	cmp = strcmp(lines1, expected);
	if (cmp != 0)
		fail_case("detail_lines", "full_format", "formatted lines did not match expected");
	cmp = strcmp(lines1, lines2);
	if (cmp != 0)
		fail_case("detail_lines", "display_equals_copy", "repeated calls differed");

	/* Verifies empty struct round-trip omits every line cleanly. */
	memset(&empty, 0, sizeof(empty));
	json = NULL;
	error = ol_detail_store(&empty, &json);
	if (error != 0 || json == NULL) {
		fail_case("detail_json", "store_empty", "ol_detail_store failed on empty struct");
		return;
	}

	/* Reads back the empty JSON record and verifies ol_detail_lines emits "". */
	error = ol_detail_read(json, &out);
	free(json);
	if (error != 0)
		fail_case("detail_json", "read_empty", "ol_detail_read failed on empty JSON");
	error = ol_detail_lines(&out, lines1, sizeof(lines1));
	if (error != 0 || lines1[0] != '\0')
		fail_case("detail_lines", "empty_lines", "expected empty string for empty detail");

	/* Verifies total == 0 omits bytes even when done > 0. */
	memset(&in, 0, sizeof(in));
	in.done = 12345U;
	in.total = 0U;
	in.attempts = 3U;
	error = ol_detail_lines(&in, lines1, sizeof(lines1));
	cmp = strcmp(lines1, "Attempts: 3");
	if (error != 0 || cmp != 0)
		fail_case("detail_lines", "total_zero_omits_bytes", "bytes shown when total == 0");

	/* Verifies total > 0 without attempts omits attempts and formats B / KB / GB / TB. */
	memset(&in, 0, sizeof(in));
	in.done = 200U;
	in.total = 500U;
	error = ol_detail_lines(&in, lines1, sizeof(lines1));
	cmp = strcmp(lines1, "200 / 500 B received");
	if (error != 0 || cmp != 0)
		fail_case("detail_lines", "bytes_unit", "wrong B formatting");

	in.done = 5000000000ULL;
	in.total = 10000000000ULL;
	error = ol_detail_lines(&in, lines1, sizeof(lines1));
	cmp = strcmp(lines1, "5.0 / 10.0 GB received");
	if (error != 0 || cmp != 0)
		fail_case("detail_lines", "gb_unit", "wrong GB formatting");

	/* Verifies uint64_t values past 2^53 and UINT64_MAX round-trip without overflow. */
	memset(&in, 0, sizeof(in));
	in.done = 9007199254740993ULL;
	in.total = UINT64_MAX;
	json = NULL;
	error = ol_detail_store(&in, &json);
	if (error != 0 || json == NULL) {
		fail_case("detail_json", "store_uint64_max", "failed to store UINT64_MAX");
	} else {
		error = ol_detail_read(json, &out);
		free(json);
		if (error != 0 || out.done != in.done || out.total != in.total)
			fail_case("detail_json", "read_uint64_max", "uint64_t did not round-trip");
		error = ol_detail_lines(&out, lines1, sizeof(lines1));
		if (error != 0 || lines1[0] == '\0')
			fail_case("detail_lines", "uint64_max_lines", "failed to format UINT64_MAX");
	}

	/* Verifies dirty JSON is sanitized on read and unknown fields are ignored. */
	error = ol_detail_read("{\"status\":401,\"code\":\"bad/code\",\"text\":\"Bearer secret\","
			       "\"request\":\"req_1 bad\",\"extra_unknown\":true}",
			       &out);
	cmp_code = strcmp(out.code, "bad");
	cmp_req = strcmp(out.request, "req_1");
	if (error != 0 ||
	    out.status != 401 ||
	    cmp_code != 0 ||
	    out.text[0] != '\0' ||
	    cmp_req != 0)
		fail_case("detail_json", "sanitize_on_read", "dirty JSON was not sanitized");

	/* Verifies malformed JSON and wrong member types fail with EINVAL/ERANGE. */
	error = ol_detail_read("[]", &out);
	if (error != EINVAL)
		fail_case("detail_json", "reject_array", "expected EINVAL for array");
	error = ol_detail_read("{\"status\":\"bad\"}", &out);
	if (error != EINVAL)
		fail_case("detail_json", "reject_bad_status", "expected EINVAL for string status");
	error = ol_detail_read("{\"done\":-5}", &out);
	if (error != EINVAL)
		fail_case("detail_json", "reject_negative_done", "expected EINVAL for negative done");
	error = ol_detail_read("{\"attempts\":999999999999999}", &out);
	if (error != ERANGE)
		fail_case("detail_json", "reject_huge_attempts", "expected ERANGE for huge attempts");

	/* Verifies small room truncation in ol_detail_lines returns ERANGE with valid UTF-8. */
	memset(&in, 0, sizeof(in));
	in.done = 1000000U;
	in.total = 2000000U;
	in.attempts = 2U;
	error = ol_detail_lines(&in, small, sizeof(small));
	valid_utf8 = is_valid_utf8(small);
	if (error != ERANGE || valid_utf8 == 0)
		fail_case("detail_lines", "small_room_erange", "expected ERANGE with valid UTF-8");
}
