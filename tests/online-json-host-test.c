/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for userland/desktop/libonline/json.[ch].
 *
 * Covers table-driven valid and invalid JSON inputs (depth, value count,
 * UTF-8, NUL bytes, leading BOM, trailing garbage), typed getters and setters,
 * 64-bit integer identifiers past 2^53, RFC 3339 timestamps, and round-trip
 * serialization.
 */

#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * One table entry testing ol_json_parse against an expected errno result.
 */
struct parse_case {
	const char *name;
	const char *bytes;
	size_t length;
	int expected_error;
};

/*
 * One table entry testing ol_json_integer against an expected errno and value.
 */
struct int_case {
	const char *name;
	const char *json;
	int expected_error;
	int64_t expected_value;
};

/*
 * One table entry testing ol_json_time against expected UTC seconds and nanoseconds.
 */
struct time_case {
	const char *name;
	const char *text;
	int expected_error;
	int64_t expected_sec;
	int expected_ns;
};

/*
 * Counts failed assertions across all test functions.
 *
 * Accessed only on the single main thread of the test process.
 */
static int test_failures;

static void fail_case(const char *group, const char *name, const char *detail);
static uint32_t next_rand(uint32_t *state);
static struct mj_value *build_random_tree(uint32_t *rng, unsigned depth, unsigned *budget);
static void test_parse_table(void);
static void test_escape_repairs(void);
static void test_parse_limits(void);
static void test_write_and_setters(void);
static void test_write_validation(void);
static void test_getters(void);
static void test_integer_table(void);
static void test_boolean_cases(void);
static void test_time_table(void);

/*
 * Runs every JSON helper test group and reports the aggregate pass or fail count.
 */
int
main(void)
{
	/* Runs all table-driven and boundary test groups. */
	test_failures = 0;
	test_parse_table();
	test_escape_repairs();
	test_parse_limits();
	test_write_and_setters();
	test_write_validation();
	test_getters();
	test_integer_table();
	test_boolean_cases();
	test_time_table();

	/* Reports aggregate result in the host-test format. */
	if (test_failures != 0) {
		printf("online-json: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: all JSON cases passed. */
	printf("online-json: PASS\n");
	return 0;
}

/* Records one assertion failure with its group and case name. */
static void
fail_case(
	const char *group,
	const char *name,
	const char *detail)
{
	fprintf(stderr, "FAIL [%s] %s: %s\n", group, name, detail);
	test_failures++;
}

/* Exercises ol_json_parse across valid and malformed inputs, BOM, UTF-8 and trailing bytes. */
static void
test_parse_table(void)
{
	static const struct parse_case cases[] = {
		{ "empty_object", "{}", 2U, 0 },
		{ "empty_array", "[]", 2U, 0 },
		{ "nested_basic", "{\"a\":[1,true,false,null,\"hi\"]}", 30U, 0 },
		{ "empty_string", "\"\"", 2U, 0 },
		{ "escapes", "\"\\\"\\\\\\/\\b\\f\\n\\r\\t\\u0041\"", 24U, 0 },
		{ "surrogate_pair_escape", "\"\\uD83D\\uDE00\"", 14U, 0 },
		{ "utf8_2byte", "\"\xc3\xa9\"", 4U, 0 },
		{ "utf8_3byte", "\"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\"", 11U, 0 },
		{ "utf8_4byte", "\"\xf0\x9f\x98\x80\"", 6U, 0 },
		{ "utf8_max_scalar", "\"\xf4\x8f\xbf\xbf\"", 6U, 0 },
		{ "leading_bom", "\xef\xbb\xbf{\"ok\":true}", 14U, 0 },
		{ "whitespace_wrapped", " \t\n\r{ \"a\" : 1 } \r\n", 18U, 0 },
		{ "negative_number", "-42", 3U, 0 },
		{ "negative_zero", "-0", 2U, 0 },
		{ "float_number", "3.14159", 7U, 0 },
		{ "exp_number", "1.5e-10", 7U, 0 },
		{ "exp_upper", "2E+8", 4U, 0 },
		{ "literal_true", "true", 4U, 0 },
		{ "literal_false", "false", 5U, 0 },
		{ "literal_null", "null", 4U, 0 },
		{ "zero_length", "", 0U, EINVAL },
		{ "only_space", "   \t\r\n", 6U, EINVAL },
		{ "only_bom", "\xef\xbb\xbf", 3U, EINVAL },
		{ "double_bom", "\xef\xbb\xbf\xef\xbb\xbf{}", 8U, EINVAL },
		{ "space_before_bom", " \xef\xbb\xbf{}", 6U, EINVAL },
		{ "trailing_word", "{} extra", 8U, EINVAL },
		{ "trailing_object", "{} {}", 5U, EINVAL },
		{ "trailing_number", "123 456", 7U, EINVAL },
		{ "trailing_comma_root", "{},", 3U, EINVAL },
		{ "trailing_nul", "{}\0", 3U, EINVAL },
		{ "embedded_nul_string", "\"a\0b\"", 5U, EINVAL },
		{ "escaped_nul", "\"\\u0000\"", 8U, 0 },
		{ "raw_ctrl_01", "\"\x01\"", 3U, EINVAL },
		{ "raw_ctrl_1f", "\"\x1f\"", 3U, EINVAL },
		{ "trailing_comma_obj", "{\"a\":1,}", 8U, EINVAL },
		{ "trailing_comma_arr", "[1,]", 4U, EINVAL },
		{ "unclosed_obj", "{\"a\":1", 6U, EINVAL },
		{ "unclosed_arr", "[1,2", 4U, EINVAL },
		{ "mismatched_brace", "{]", 2U, EINVAL },
		{ "missing_colon", "{\"a\" 1}", 7U, EINVAL },
		{ "leading_zero_num", "01", 2U, EINVAL },
		{ "bare_minus", "-", 1U, EINVAL },
		{ "trailing_dot_num", "1.", 2U, EINVAL },
		{ "incomplete_exp", "1e+", 3U, EINVAL },
		{ "bad_literal", "tru", 3U, EINVAL },
		{ "bad_escape", "\"\\x\"", 4U, EINVAL },
		{ "short_unicode_esc", "\"\\u123\"", 7U, EINVAL },
		{ "lone_high_surr_esc", "\"\\uD800\"", 8U, 0 },
		{ "lone_low_surr_esc", "\"\\uDC00\"", 8U, 0 },
		{ "high_then_short_esc", "\"\\uD83D\\u123\"", 13U, EINVAL },
		{ "utf8_overlong_2", "\"\xc0\xaf\"", 4U, EINVAL },
		{ "utf8_overlong_c1", "\"\xc1\xbf\"", 4U, EINVAL },
		{ "utf8_overlong_3", "\"\xe0\x80\xaf\"", 5U, EINVAL },
		{ "utf8_overlong_3b", "\"\xe0\x9f\xbf\"", 5U, EINVAL },
		{ "utf8_overlong_4", "\"\xf0\x80\x80\xaf\"", 6U, EINVAL },
		{ "utf8_overlong_4b", "\"\xf0\x8f\xbf\xbf\"", 6U, EINVAL },
		{ "utf8_surr_high", "\"\xed\xa0\x80\"", 5U, EINVAL },
		{ "utf8_surr_low", "\"\xed\xbf\xbf\"", 5U, EINVAL },
		{ "utf8_past_10ffff", "\"\xf4\x90\x80\x80\"", 6U, EINVAL },
		{ "utf8_lead_f5", "\"\xf5\x80\x80\x80\"", 6U, EINVAL },
		{ "utf8_lone_cont", "\"\x80\"", 3U, EINVAL },
		{ "utf8_trunc_2", "\"\xc2\"", 3U, EINVAL },
		{ "utf8_trunc_3", "\"\xe3\x81\"", 4U, EINVAL },
		{ "utf8_trunc_4", "\"\xf0\x9f\x98\"", 5U, EINVAL },
		{ "utf8_fe", "\"\xfe\"", 3U, EINVAL },
		{ "utf8_ff", "\"\xff\"", 3U, EINVAL }
	};
	struct mj_value *val;
	size_t i;
	size_t count;
	int error;

	/* Verifies NULL argument rejection first. */
	val = NULL;
	error = ol_json_parse(NULL, 2U, &val);
	if (error != EINVAL || val != NULL)
		fail_case("parse", "null_bytes", "expected EINVAL");
	error = ol_json_parse("{}", 2U, NULL);
	if (error != EINVAL)
		fail_case("parse", "null_out", "expected EINVAL");

	/* Runs every table entry and verifies expected return code and ownership. */
	count = sizeof(cases) / sizeof(cases[0]);
	for (i = 0U; i < count; i++) {
		val = NULL;
		error = ol_json_parse(cases[i].bytes, cases[i].length, &val);
		if (error != cases[i].expected_error) {
			fprintf(stderr,
				"FAIL [parse] %s: got %d expected %d\n",
				cases[i].name,
				error,
				cases[i].expected_error);
			test_failures++;
		}
		if (error == 0 && val == NULL)
			fail_case("parse", cases[i].name, "returned 0 with NULL value");
		if (error != 0 && val != NULL)
			fail_case("parse", cases[i].name, "returned error with non-NULL value");
		mj_free(val);
	}
}

/* Advances a deterministic 32-bit xorshift PRNG for random JSON tree generation. */
static uint32_t
next_rand(
	uint32_t *state)
{
	uint32_t x;

	x = *state;
	x ^= x << 13U;
	x ^= x >> 17U;
	x ^= x << 5U;
	*state = x;
	return x;
}

/* Builds a bounded random mj_value tree for write-parse-write round-trip testing. */
static struct mj_value *
build_random_tree(
	uint32_t *rng,
	unsigned depth,
	unsigned *budget)
{
	struct mj_value *node;
	struct mj_value *child;
	char key_buf[32];
	char str_buf[64];
	unsigned kind;
	unsigned count;
	unsigned i;
	size_t len;
	uint32_t r;
	int64_t num;

	/* Forces a scalar leaf when reaching max test depth or node budget. */
	if (depth >= 5U || *budget == 0U)
		kind = next_rand(rng) % 4U;
	else
		kind = next_rand(rng) % 6U;

	if (kind == 0U) {
		node = mj_new(MJ_LITERAL);
		if (node == NULL)
			return NULL;
		r = next_rand(rng) % 3U;
		if (r == 0U)
			node->text = strdup("true");
		else if (r == 1U)
			node->text = strdup("false");
		else
			node->text = strdup("null");
		if (node->text == NULL) {
			mj_free(node);
			return NULL;
		}
		return node;
	}
	if (kind == 1U) {
		node = mj_new(MJ_NUMBER);
		if (node == NULL)
			return NULL;
		r = next_rand(rng) % 5U;
		if (r == 0U)
			num = 0;
		else if (r == 1U)
			num = INT64_MAX;
		else if (r == 2U)
			num = INT64_MIN;
		else
			num = (int64_t)(int32_t)next_rand(rng);
		(void)snprintf(str_buf, sizeof(str_buf), "%lld", (long long)num);
		node->text = strdup(str_buf);
		if (node->text == NULL) {
			mj_free(node);
			return NULL;
		}
		return node;
	}
	if (kind == 2U || kind == 3U) {
		node = mj_new(MJ_STRING);
		if (node == NULL)
			return NULL;
		len = (size_t)(next_rand(rng) % 16U);
		for (i = 0U; i < len; i++) {
			r = next_rand(rng) % 10U;
			if (r == 0U)
				str_buf[i] = '"';
			else if (r == 1U)
				str_buf[i] = '\\';
			else if (r == 2U)
				str_buf[i] = '\n';
			else if (r == 3U)
				str_buf[i] = '\x01';
			else
				str_buf[i] = (char)('a' + (next_rand(rng) % 26U));
		}
		if (next_rand(rng) % 3U == 0U) {
			memcpy(str_buf + len, "\xe6\x97\xa5\xf0\x9f\x98\x80", 7U);
			len += 7U;
		}
		str_buf[len] = '\0';
		node->text = strdup(str_buf);
		if (node->text == NULL) {
			mj_free(node);
			return NULL;
		}
		return node;
	}
	if (kind == 4U) {
		node = mj_new(MJ_ARRAY);
		if (node == NULL)
			return NULL;
		count = next_rand(rng) % 5U;
		for (i = 0U; i < count && *budget > 0U; i++) {
			(*budget)--;
			child = build_random_tree(rng, depth + 1U, budget);
			if (child == NULL) {
				mj_free(node);
				return NULL;
			}
			mj_append(node, child);
		}
		return node;
	}

	/* Builds an object with distinct keys so parsing order is preserved verbatim. */
	node = mj_new(MJ_OBJECT);
	if (node == NULL)
		return NULL;
	count = next_rand(rng) % 5U;
	for (i = 0U; i < count && *budget > 0U; i++) {
		(*budget)--;
		(void)snprintf(key_buf, sizeof(key_buf), "k%u_%u", depth, i);
		child = build_random_tree(rng, depth + 1U, budget);
		if (child == NULL) {
			mj_free(node);
			return NULL;
		}
		if (mj_attach(node, key_buf, child) != 0) {
			mj_free(child);
			mj_free(node);
			return NULL;
		}
	}
	return node;
}

/* Verifies lone surrogate and \u0000 escape replacement in strings and object keys. */
static void
test_escape_repairs(void)
{
	static const struct {
		const char *name;
		const char *json;
		const char *expected_key;
		const char *expected_text;
	} cases[] = {
		{ "escaped_nul", "\"\\u0000\"", NULL, "\xef\xbf\xbd" },
		{ "lone_high", "\"\\ud83d\"", NULL, "\xef\xbf\xbd" },
		{ "lone_high_upper", "\"\\uD800\"", NULL, "\xef\xbf\xbd" },
		{ "lone_low", "\"\\uDC00\"", NULL, "\xef\xbf\xbd" },
		{ "nul_middle", "\"a\\u0000b\"", NULL, "a\xef\xbf\xbd" "b" },
		{ "lone_at_end", "\"end\\ud83d\"", NULL, "end\xef\xbf\xbd" },
		{ "valid_pair", "\"\\ud83d\\ude00\"", NULL, "\xf0\x9f\x98\x80" },
		{ "high_then_pair", "\"\\ud83d\\ud83d\\ude00\"", NULL, "\xef\xbf\xbd\xf0\x9f\x98\x80" },
		{ "two_lone_high", "\"\\ud83d\\ud83d\"", NULL, "\xef\xbf\xbd\xef\xbf\xbd" },
		{ "two_lone_low", "\"\\ude00\\udc00\"", NULL, "\xef\xbf\xbd\xef\xbf\xbd" },
		{ "reversed_pair", "\"\\ude00\\ud83d\"", NULL, "\xef\xbf\xbd\xef\xbf\xbd" },
		{ "high_then_nul", "\"\\ud83d\\u0000\"", NULL, "\xef\xbf\xbd\xef\xbf\xbd" },
		{ "escaped_backslash_surr", "\"\\\\ud83d\"", NULL, "\\ud83d" },
		{ "escaped_backslash_nul", "\"\\\\u0000\"", NULL, "\\u0000" },
		{ "escaped_bs_then_lone", "\"\\\\\\ud83d\"", NULL, "\\\xef\xbf\xbd" },
		{ "bom_lone_high", "\xef\xbb\xbf\"\\ud83d\"", NULL, "\xef\xbf\xbd" },
		{ "key_lone_high", "{\"\\ud83d\":\"v1\"}", "\xef\xbf\xbd", "v1" },
		{ "key_escaped_nul", "{\"\\u0000\":\"v2\"}", "\xef\xbf\xbd", "v2" },
		{ "key_high_then_pair", "{\"k\\ud83d\\ud83d\\ude00\":\"v3\"}", "k\xef\xbf\xbd\xf0\x9f\x98\x80", "v3" },
		{ "key_escaped_bs", "{\"\\\\ud83d\":\"v4\"}", "\\ud83d", "v4" },
		{ "key_valid_pair", "{\"\\ud83d\\ude00\":\"v5\"}", "\xf0\x9f\x98\x80", "v5" }
	};
	struct mj_value *val;
	const char *got;
	char *mut_in;
	size_t i;
	size_t count;
	size_t len;
	int error;

	/* Parses each case from a mutable copy and verifies exact decoded bytes and immutability. */
	count = sizeof(cases) / sizeof(cases[0]);
	for (i = 0U; i < count; i++) {
		len = strlen(cases[i].json);
		mut_in = malloc(len + 1U);
		if (mut_in == NULL) {
			fail_case("escape", cases[i].name, "out of memory");
			return;
		}
		memcpy(mut_in, cases[i].json, len + 1U);
		val = NULL;
		error = ol_json_parse(mut_in, len, &val);
		if (memcmp(mut_in, cases[i].json, len) != 0)
			fail_case("escape", cases[i].name, "input buffer was modified");
		free(mut_in);
		if (error != 0 || val == NULL) {
			fail_case("escape", cases[i].name, "parse failed");
			mj_free(val);
			continue;
		}
		if (cases[i].expected_key == NULL) {
			if (val->type != MJ_STRING || val->text == NULL ||
			    strcmp(val->text, cases[i].expected_text) != 0)
				fail_case("escape", cases[i].name, "decoded string mismatch");
		} else {
			got = ol_json_text(val, cases[i].expected_key);
			if (got == NULL || strcmp(got, cases[i].expected_text) != 0)
				fail_case("escape", cases[i].name, "decoded object key/value mismatch");
		}
		mj_free(val);
	}
}

/* Exercises UTF-8 checks in ol_json_set_text, ol_json_write limits, and 2,000 random trees. */
static void
test_write_validation(void)
{
	struct mj_value *root;
	struct mj_value *cur;
	struct mj_value *child;
	struct mj_value *parsed;
	char *before;
	char *after;
	char *text1;
	char *text2;
	char *big_str;
	size_t len_before;
	size_t len_after;
	size_t len1;
	size_t len2;
	uint32_t rng;
	unsigned budget;
	unsigned i;
	int error;

	/* Rejects Shift_JIS keys and values in ol_json_set_text without mutating object. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL) {
		fail_case("write_val", "alloc", "out of memory");
		return;
	}
	if (ol_json_set_text(root, "keep", "ok") != 0) {
		fail_case("write_val", "seed", "set_text failed");
		mj_free(root);
		return;
	}
	before = NULL;
	len_before = 0U;
	if (ol_json_write(root, &before, &len_before) != 0) {
		fail_case("write_val", "snapshot", "write failed");
		mj_free(root);
		return;
	}
	if (ol_json_set_text(root, "bad_val", "\x82\xa0\x82\xa2") != EINVAL)
		fail_case("write_val", "sjis_val", "expected EINVAL");
	if (ol_json_set_text(root, "\x93\xfa\x96\x7b", "ok") != EINVAL)
		fail_case("write_val", "sjis_key", "expected EINVAL");
	if (ol_json_set_text(root, "keep", "\x82\xa0") != EINVAL)
		fail_case("write_val", "sjis_overwrite", "expected EINVAL");
	after = NULL;
	len_after = 0U;
	if (ol_json_write(root, &after, &len_after) != 0 ||
	    len_after != len_before ||
	    memcmp(before, after, len_before) != 0)
		fail_case("write_val", "object_unchanged", "object mutated after EINVAL");
	free(before);
	free(after);

	/* Rejects Shift_JIS bytes inserted directly via mj_set during ol_json_write. */
	if (mj_set(root, "direct", MJ_STRING, "\x82\xa0") != 0) {
		fail_case("write_val", "mj_set_val", "mj_set failed");
		mj_free(root);
		return;
	}
	text1 = (char *)1;
	len1 = 99U;
	error = ol_json_write(root, &text1, &len1);
	if (error != EINVAL || text1 != NULL || len1 != 0U)
		fail_case("write_val", "write_direct_val", "expected EINVAL and NULL text");
	mj_free(root);

	root = mj_new(MJ_OBJECT);
	if (root != NULL) {
		if (mj_set(root, "\x93\xfa", MJ_STRING, "ok") == 0) {
			text1 = (char *)1;
			len1 = 99U;
			error = ol_json_write(root, &text1, &len1);
			if (error != EINVAL || text1 != NULL || len1 != 0U)
				fail_case("write_val", "write_direct_key", "expected EINVAL and NULL text");
		}
		mj_free(root);
	}

	/* Rejects depth 33 tree on ol_json_write with EMSGSIZE and NULL output. */
	root = mj_new(MJ_ARRAY);
	cur = root;
	for (i = 1U; i < OL_JSON_DEPTH_MAX + 1U && cur != NULL; i++) {
		child = mj_new(MJ_ARRAY);
		if (child == NULL)
			break;
		mj_append(cur, child);
		cur = child;
	}
	text1 = (char *)1;
	len1 = 99U;
	error = ol_json_write(root, &text1, &len1);
	if (error != EMSGSIZE || text1 != NULL || len1 != 0U)
		fail_case("write_val", "write_depth_33", "expected EMSGSIZE and NULL text");
	mj_free(root);

	/* Rejects 200,001 values on ol_json_write with EMSGSIZE and NULL output. */
	root = mj_new(MJ_ARRAY);
	if (root != NULL) {
		for (i = 0U; i < OL_JSON_VALUES_MAX; i++) {
			child = mj_new(MJ_NUMBER);
			if (child == NULL)
				break;
			child->text = strdup("0");
			if (child->text == NULL) {
				mj_free(child);
				break;
			}
			mj_append(root, child);
		}
		text1 = (char *)1;
		len1 = 99U;
		error = ol_json_write(root, &text1, &len1);
		if (error != EMSGSIZE || text1 != NULL || len1 != 0U)
			fail_case("write_val", "write_values_200001", "expected EMSGSIZE and NULL text");
		mj_free(root);
	}

	/* Rejects serialized output exceeding 16 MiB with EMSGSIZE and NULL output. */
	big_str = malloc(1024U * 1024U + 1U);
	root = mj_new(MJ_ARRAY);
	if (big_str != NULL && root != NULL) {
		memset(big_str, 'A', 1024U * 1024U);
		big_str[1024U * 1024U] = '\0';
		for (i = 0U; i < 17U; i++) {
			child = mj_new(MJ_STRING);
			if (child == NULL)
				break;
			child->text = strdup(big_str);
			if (child->text == NULL) {
				mj_free(child);
				break;
			}
			mj_append(root, child);
		}
		text1 = (char *)1;
		len1 = 99U;
		error = ol_json_write(root, &text1, &len1);
		if (error != EMSGSIZE || text1 != NULL || len1 != 0U)
			fail_case("write_val", "write_over_16m", "expected EMSGSIZE and NULL text");
	}
	free(big_str);
	mj_free(root);

	/* Verifies 2,000 random trees satisfy write -> parse -> write byte equality. */
	rng = 0x5eed1234U;
	for (i = 0U; i < 2000U; i++) {
		budget = 24U;
		root = build_random_tree(&rng, 0U, &budget);
		if (root == NULL) {
			fail_case("write_val", "random_alloc", "out of memory");
			return;
		}
		text1 = NULL;
		len1 = 0U;
		error = ol_json_write(root, &text1, &len1);
		mj_free(root);
		if (error != 0 || text1 == NULL) {
			fail_case("write_val", "random_write1", "first write failed");
			free(text1);
			return;
		}
		parsed = NULL;
		error = ol_json_parse(text1, len1, &parsed);
		if (error != 0 || parsed == NULL) {
			fail_case("write_val", "random_parse", "re-parse failed");
			free(text1);
			return;
		}
		text2 = NULL;
		len2 = 0U;
		error = ol_json_write(parsed, &text2, &len2);
		mj_free(parsed);
		if (error != 0 || text2 == NULL || len1 != len2 || memcmp(text1, text2, len1) != 0) {
			fail_case("write_val", "random_write2", "round-trip text mismatch");
			free(text1);
			free(text2);
			return;
		}
		free(text1);
		free(text2);
	}
}

/* Exercises exact depth (32 vs 33), value count (200,000 vs 200,001) and 16 MiB ceilings. */
static void
test_parse_limits(void)
{
	struct mj_value *val;
	char depth_ok[128];
	char depth_bad[128];
	char obj_ok[512];
	char obj_bad[512];
	char *many;
	size_t pos;
	size_t i;
	size_t cap;
	int error;

	/* Builds exact depth 32 nested arrays with a scalar inside. */
	pos = 0U;
	for (i = 0U; i < OL_JSON_DEPTH_MAX; i++)
		depth_ok[pos++] = '[';
	depth_ok[pos++] = '1';
	for (i = 0U; i < OL_JSON_DEPTH_MAX; i++)
		depth_ok[pos++] = ']';
	depth_ok[pos] = '\0';
	val = NULL;
	error = ol_json_parse(depth_ok, pos, &val);
	if (error != 0 || val == NULL)
		fail_case("limits", "depth_32_arr", "depth 32 should succeed");
	mj_free(val);

	/* Builds depth 33 nested arrays, which must fail with EMSGSIZE. */
	pos = 0U;
	for (i = 0U; i < OL_JSON_DEPTH_MAX + 1U; i++)
		depth_bad[pos++] = '[';
	for (i = 0U; i < OL_JSON_DEPTH_MAX + 1U; i++)
		depth_bad[pos++] = ']';
	depth_bad[pos] = '\0';
	val = NULL;
	error = ol_json_parse(depth_bad, pos, &val);
	if (error != EMSGSIZE || val != NULL)
		fail_case("limits", "depth_33_arr", "depth 33 should fail with EMSGSIZE");
	mj_free(val);

	/* Builds exact depth 32 and depth 33 nested objects. */
	pos = 0U;
	for (i = 0U; i < OL_JSON_DEPTH_MAX; i++) {
		memcpy(obj_ok + pos, "{\"a\":", 5U);
		pos += 5U;
	}
	obj_ok[pos++] = '0';
	for (i = 0U; i < OL_JSON_DEPTH_MAX; i++)
		obj_ok[pos++] = '}';
	obj_ok[pos] = '\0';
	val = NULL;
	error = ol_json_parse(obj_ok, pos, &val);
	if (error != 0 || val == NULL)
		fail_case("limits", "depth_32_obj", "depth 32 objects should succeed");
	mj_free(val);

	pos = 0U;
	for (i = 0U; i < OL_JSON_DEPTH_MAX + 1U; i++) {
		memcpy(obj_bad + pos, "{\"a\":", 5U);
		pos += 5U;
	}
	obj_bad[pos++] = '0';
	for (i = 0U; i < OL_JSON_DEPTH_MAX + 1U; i++)
		obj_bad[pos++] = '}';
	obj_bad[pos] = '\0';
	val = NULL;
	error = ol_json_parse(obj_bad, pos, &val);
	if (error != EMSGSIZE || val != NULL)
		fail_case("limits", "depth_33_obj", "depth 33 objects should fail with EMSGSIZE");
	mj_free(val);

	/* Builds an array containing 199,999 zeroes (total 200,000 values). */
	cap = OL_JSON_VALUES_MAX * 2U + 16U;
	many = malloc(cap);
	if (many == NULL) {
		fail_case("limits", "alloc_many", "out of memory");
		return;
	}
	pos = 0U;
	many[pos++] = '[';
	for (i = 0U; i < OL_JSON_VALUES_MAX - 1U; i++) {
		if (i > 0U)
			many[pos++] = ',';
		many[pos++] = '0';
	}
	many[pos++] = ']';
	val = NULL;
	error = ol_json_parse(many, pos, &val);
	if (error != 0 || val == NULL)
		fail_case("limits", "values_200000", "200000 values should succeed");
	mj_free(val);

	/* Adds one more element for 200,001 values, which must fail with EMSGSIZE. */
	pos--;
	many[pos++] = ',';
	many[pos++] = '0';
	many[pos++] = ']';
	val = NULL;
	error = ol_json_parse(many, pos, &val);
	if (error != EMSGSIZE || val != NULL)
		fail_case("limits", "values_200001", "200001 values should fail with EMSGSIZE");
	mj_free(val);
	free(many);

	/* Rejects a claimed byte length one past 16 MiB without touching memory. */
	val = NULL;
	error = ol_json_parse("{}", OL_JSON_BYTES_MAX + 1U, &val);
	if (error != EMSGSIZE || val != NULL)
		fail_case("limits", "bytes_over_16m", "16 MiB + 1 should fail with EMSGSIZE");
}

/* Tests ol_json_set_* and ol_json_write round-trip serialization. */
static void
test_write_and_setters(void)
{
	struct mj_value *root;
	struct mj_value *parsed;
	char *text;
	size_t length;
	const char *str;
	int64_t num;
	int flag;
	int error;

	/* Builds an object with text, integer extremes and booleans. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL) {
		fail_case("write", "mj_new", "allocation failed");
		return;
	}
	error = ol_json_set_text(root, "name", "hello\n\"world\" \xe6\x97\xa5");
	if (error != 0)
		fail_case("write", "set_text", "expected 0");
	error = ol_json_set_integer(root, "max", INT64_MAX);
	if (error != 0)
		fail_case("write", "set_int_max", "expected 0");
	error = ol_json_set_integer(root, "min", INT64_MIN);
	if (error != 0)
		fail_case("write", "set_int_min", "expected 0");
	error = ol_json_set_boolean(root, "yes", 42);
	if (error != 0)
		fail_case("write", "set_bool_true", "expected 0");
	error = ol_json_set_boolean(root, "no", 0);
	if (error != 0)
		fail_case("write", "set_bool_false", "expected 0");

	/* Overwrites an existing field with a different type. */
	error = ol_json_set_text(root, "overwrite", "first");
	if (error != 0)
		fail_case("write", "overwrite_1", "expected 0");
	error = ol_json_set_integer(root, "overwrite", 9007199254740993LL);
	if (error != 0)
		fail_case("write", "overwrite_2", "expected 0");

	/* Verifies invalid setter arguments return EINVAL. */
	error = ol_json_set_text(NULL, "k", "v");
	if (error != EINVAL)
		fail_case("write", "set_text_null", "expected EINVAL");
	error = ol_json_set_integer(NULL, "k", 1);
	if (error != EINVAL)
		fail_case("write", "set_int_null", "expected EINVAL");
	error = ol_json_set_boolean(NULL, "k", 1);
	if (error != EINVAL)
		fail_case("write", "set_bool_null", "expected EINVAL");

	/* Serializes and re-parses the document. */
	text = NULL;
	length = 0U;
	error = ol_json_write(root, &text, &length);
	if (error != 0 || text == NULL || length != strlen(text)) {
		fail_case("write", "ol_json_write", "serialization failed");
		free(text);
		mj_free(root);
		return;
	}
	parsed = NULL;
	error = ol_json_parse(text, length, &parsed);
	if (error != 0 || parsed == NULL) {
		fail_case("write", "roundtrip_parse", "re-parse failed");
		free(text);
		mj_free(root);
		return;
	}

	/* Verifies every field survived serialization intact. */
	str = ol_json_text(parsed, "name");
	if (str == NULL || strcmp(str, "hello\n\"world\" \xe6\x97\xa5") != 0)
		fail_case("write", "roundtrip_text", "text mismatch");
	error = ol_json_integer(parsed, "max", &num);
	if (error != 0 || num != INT64_MAX)
		fail_case("write", "roundtrip_max", "INT64_MAX mismatch");
	error = ol_json_integer(parsed, "min", &num);
	if (error != 0 || num != INT64_MIN)
		fail_case("write", "roundtrip_min", "INT64_MIN mismatch");
	error = ol_json_integer(parsed, "overwrite", &num);
	if (error != 0 || num != 9007199254740993LL)
		fail_case("write", "roundtrip_overwrite", "2^53+1 mismatch");
	error = ol_json_boolean(parsed, "yes", &flag);
	if (error != 0 || flag != 1)
		fail_case("write", "roundtrip_true", "true mismatch");
	error = ol_json_boolean(parsed, "no", &flag);
	if (error != 0 || flag != 0)
		fail_case("write", "roundtrip_false", "false mismatch");

	/* Rejects NULL arguments to ol_json_write. */
	free(text);
	text = NULL;
	error = ol_json_write(NULL, &text, &length);
	if (error != EINVAL || text != NULL)
		fail_case("write", "write_null_val", "expected EINVAL");
	error = ol_json_write(root, NULL, &length);
	if (error != EINVAL)
		fail_case("write", "write_null_out", "expected EINVAL");

	mj_free(parsed);
	mj_free(root);
}

/* Tests ol_json_text, ol_json_object and ol_json_array type checking. */
static void
test_getters(void)
{
	static const char sample[] =
		"{\"s\":\"abc\",\"n\":12,\"b\":true,\"z\":null,\"o\":{\"k\":\"v\"},\"a\":[1,2]}";
	struct mj_value *root;
	struct mj_value *obj;
	struct mj_value *arr;
	const char *text;
	int error;

	/* Parses the mixed-type sample object. */
	root = NULL;
	error = ol_json_parse(sample, strlen(sample), &root);
	if (error != 0 || root == NULL) {
		fail_case("getters", "parse_sample", "sample parse failed");
		return;
	}

	/* Checks ol_json_text on matching, missing and mismatched types. */
	text = ol_json_text(root, "s");
	if (text == NULL || strcmp(text, "abc") != 0)
		fail_case("getters", "text_ok", "expected abc");
	if (ol_json_text(root, "missing") != NULL)
		fail_case("getters", "text_missing", "expected NULL");
	if (ol_json_text(root, "n") != NULL || ol_json_text(root, "z") != NULL)
		fail_case("getters", "text_wrong_type", "expected NULL");
	if (ol_json_text(NULL, "s") != NULL || ol_json_text(root, NULL) != NULL)
		fail_case("getters", "text_null_args", "expected NULL");

	/* Checks ol_json_object on matching, missing and mismatched types. */
	obj = ol_json_object(root, "o");
	if (obj == NULL || ol_json_text(obj, "k") == NULL)
		fail_case("getters", "obj_ok", "expected nested object");
	if (ol_json_object(root, "a") != NULL || ol_json_object(root, "s") != NULL)
		fail_case("getters", "obj_wrong_type", "expected NULL");

	/* Checks ol_json_array on matching, missing and mismatched types. */
	arr = ol_json_array(root, "a");
	if (arr == NULL || arr->child == NULL)
		fail_case("getters", "arr_ok", "expected nested array");
	if (ol_json_array(root, "o") != NULL || ol_json_array(root, "n") != NULL)
		fail_case("getters", "arr_wrong_type", "expected NULL");

	mj_free(root);
}

/* Exercises ol_json_integer across numbers, digit strings, >2^53 ids, floats and bounds. */
static void
test_integer_table(void)
{
	static const struct int_case cases[] = {
		{ "zero_num", "{\"v\":0}", 0, 0LL },
		{ "neg_zero_num", "{\"v\":-0}", 0, 0LL },
		{ "pos_num", "{\"v\":42}", 0, 42LL },
		{ "neg_num", "{\"v\":-42}", 0, -42LL },
		{ "over_2p53_num", "{\"v\":9007199254740993}", 0, 9007199254740993LL },
		{ "neg_over_2p53_num", "{\"v\":-9007199254740993}", 0, -9007199254740993LL },
		{ "int64_max_num", "{\"v\":9223372036854775807}", 0, INT64_MAX },
		{ "int64_min_num", "{\"v\":-9223372036854775808}", 0, INT64_MIN },
		{ "zero_str", "{\"v\":\"0\"}", 0, 0LL },
		{ "over_2p53_str", "{\"v\":\"9007199254740993\"}", 0, 9007199254740993LL },
		{ "google_history_id", "{\"v\":\"1844674407370955161\"}", 0, 1844674407370955161LL },
		{ "int64_max_str", "{\"v\":\"9223372036854775807\"}", 0, INT64_MAX },
		{ "int64_min_str", "{\"v\":\"-9223372036854775808\"}", 0, INT64_MIN },
		{ "missing_key", "{\"other\":1}", ENOENT, 0LL },
		{ "overflow_pos_num", "{\"v\":9223372036854775808}", ERANGE, 0LL },
		{ "overflow_neg_num", "{\"v\":-9223372036854775809}", ERANGE, 0LL },
		{ "overflow_str", "{\"v\":\"99999999999999999999999\"}", ERANGE, 0LL },
		{ "decimal_num", "{\"v\":1.0}", EINVAL, 0LL },
		{ "fraction_num", "{\"v\":3.14}", EINVAL, 0LL },
		{ "exp_lower_num", "{\"v\":1e3}", EINVAL, 0LL },
		{ "exp_upper_num", "{\"v\":1E0}", EINVAL, 0LL },
		{ "decimal_str", "{\"v\":\"1.0\"}", EINVAL, 0LL },
		{ "exp_str", "{\"v\":\"1e5\"}", EINVAL, 0LL },
		{ "huge_decimal_str", "{\"v\":\"99999999999999999999999.5\"}", EINVAL, 0LL },
		{ "empty_str", "{\"v\":\"\"}", EINVAL, 0LL },
		{ "minus_only_str", "{\"v\":\"-\"}", EINVAL, 0LL },
		{ "plus_prefix_str", "{\"v\":\"+1\"}", EINVAL, 0LL },
		{ "space_prefix_str", "{\"v\":\" 1\"}", EINVAL, 0LL },
		{ "space_suffix_str", "{\"v\":\"1 \"}", EINVAL, 0LL },
		{ "alpha_str", "{\"v\":\"12a\"}", EINVAL, 0LL },
		{ "bool_value", "{\"v\":true}", EINVAL, 0LL },
		{ "null_value", "{\"v\":null}", EINVAL, 0LL },
		{ "obj_value", "{\"v\":{}}", EINVAL, 0LL },
		{ "arr_value", "{\"v\":[]}", EINVAL, 0LL }
	};
	struct mj_value *root;
	size_t i;
	size_t count;
	int64_t got;
	int error;

	/* Runs every integer case and checks error code and exact value. */
	count = sizeof(cases) / sizeof(cases[0]);
	for (i = 0U; i < count; i++) {
		root = NULL;
		error = ol_json_parse(cases[i].json, strlen(cases[i].json), &root);
		if (error != 0 || root == NULL) {
			fail_case("integer", cases[i].name, "fixture failed to parse");
			continue;
		}
		got = 0;
		error = ol_json_integer(root, "v", &got);
		if (error != cases[i].expected_error) {
			fprintf(stderr,
				"FAIL [integer] %s: got err %d expected %d\n",
				cases[i].name,
				error,
				cases[i].expected_error);
			test_failures++;
		} else if (error == 0 && got != cases[i].expected_value) {
			fprintf(stderr,
				"FAIL [integer] %s: got %lld expected %lld\n",
				cases[i].name,
				(long long)got,
				(long long)cases[i].expected_value);
			test_failures++;
		}
		mj_free(root);
	}
}

/* Exercises ol_json_boolean on true, false, missing and non-boolean types. */
static void
test_boolean_cases(void)
{
	static const char sample[] =
		"{\"t\":true,\"f\":false,\"z\":null,\"n\":1,\"s\":\"true\"}";
	struct mj_value *root;
	int val;
	int error;

	/* Parses the boolean fixture. */
	root = NULL;
	error = ol_json_parse(sample, strlen(sample), &root);
	if (error != 0 || root == NULL) {
		fail_case("boolean", "parse", "fixture parse failed");
		return;
	}

	/* Verifies true, false, ENOENT and type rejections. */
	val = -1;
	error = ol_json_boolean(root, "t", &val);
	if (error != 0 || val != 1)
		fail_case("boolean", "true", "expected 1");
	error = ol_json_boolean(root, "f", &val);
	if (error != 0 || val != 0)
		fail_case("boolean", "false", "expected 0");
	error = ol_json_boolean(root, "missing", &val);
	if (error != ENOENT)
		fail_case("boolean", "missing", "expected ENOENT");
	error = ol_json_boolean(root, "z", &val);
	if (error != EINVAL)
		fail_case("boolean", "null", "expected EINVAL");
	error = ol_json_boolean(root, "n", &val);
	if (error != EINVAL)
		fail_case("boolean", "number", "expected EINVAL");
	error = ol_json_boolean(root, "s", &val);
	if (error != EINVAL)
		fail_case("boolean", "string", "expected EINVAL");

	mj_free(root);
}

/* Exercises ol_json_time across UTC, offsets, fractions, leap seconds and invalid forms. */
static void
test_time_table(void)
{
	static const struct time_case cases[] = {
		{ "epoch_z", "1970-01-01T00:00:00Z", 0, 0LL, 0 },
		{ "epoch_lower_tz", "1970-01-01t00:00:00z", 0, 0LL, 0 },
		{ "epoch_plus_0900", "1970-01-01T09:00:00+09:00", 0, 0LL, 0 },
		{ "epoch_minus_0500", "1969-12-31T19:00:00-05:00", 0, 0LL, 0 },
		{ "epoch_minus_0000", "1970-01-01T00:00:00-00:00", 0, 0LL, 0 },
		{ "before_epoch", "1969-12-31T23:59:59Z", 0, -1LL, 0 },
		{ "frac_1digit", "1970-01-01T00:00:00.5Z", 0, 0LL, 500000000 },
		{ "frac_9digits", "1970-01-01T00:00:00.000000001Z", 0, 0LL, 1 },
		{ "frac_exact9", "1970-01-01T00:00:01.123456789Z", 0, 1LL, 123456789 },
		{ "frac_trunc_over9", "1970-01-01T00:00:01.1234567899876Z", 0, 1LL, 123456789 },
		{ "leap_second", "2016-12-31T23:59:60Z", 0, 1483228799LL, 0 },
		{ "leap_year_2000", "2000-02-29T00:00:00Z", 0, 951782400LL, 0 },
		{ "leap_year_2024", "2024-02-29T12:00:00+00:00", 0, 1709208000LL, 0 },
		{ "offset_half_hour", "1970-01-01T05:30:00+05:30", 0, 0LL, 0 },
		{ "no_offset", "2026-12-29T12:34:56", EINVAL, 0LL, 0 },
		{ "space_sep", "2026-12-29 12:34:56Z", EINVAL, 0LL, 0 },
		{ "non_leap_1900", "1900-02-29T00:00:00Z", EINVAL, 0LL, 0 },
		{ "non_leap_2023", "2023-02-29T00:00:00Z", EINVAL, 0LL, 0 },
		{ "april_31", "2026-04-31T00:00:00Z", EINVAL, 0LL, 0 },
		{ "month_00", "2026-00-01T00:00:00Z", EINVAL, 0LL, 0 },
		{ "month_13", "2026-13-01T00:00:00Z", EINVAL, 0LL, 0 },
		{ "day_00", "2026-01-00T00:00:00Z", EINVAL, 0LL, 0 },
		{ "hour_24", "2026-01-01T24:00:00Z", EINVAL, 0LL, 0 },
		{ "min_60", "2026-01-01T00:60:00Z", EINVAL, 0LL, 0 },
		{ "sec_61", "2026-01-01T00:00:61Z", EINVAL, 0LL, 0 },
		{ "off_hour_24", "2026-01-01T00:00:00+24:00", EINVAL, 0LL, 0 },
		{ "off_min_60", "2026-01-01T00:00:00-00:60", EINVAL, 0LL, 0 },
		{ "dot_no_digits", "2026-01-01T00:00:00.Z", EINVAL, 0LL, 0 },
		{ "trailing_space", "2026-01-01T00:00:00Z ", EINVAL, 0LL, 0 },
		{ "truncated", "2026-01-01", EINVAL, 0LL, 0 },
		{ "empty", "", EINVAL, 0LL, 0 }
	};
	size_t i;
	size_t count;
	int64_t sec;
	int ns;
	int error;

	/* Verifies NULL argument handling. */
	sec = 0;
	error = ol_json_time(NULL, &sec, &ns);
	if (error != EINVAL)
		fail_case("time", "null_text", "expected EINVAL");
	error = ol_json_time("1970-01-01T00:00:00Z", NULL, &ns);
	if (error != EINVAL)
		fail_case("time", "null_sec", "expected EINVAL");
	error = ol_json_time("1970-01-01T00:00:00.25Z", &sec, NULL);
	if (error != 0 || sec != 0LL)
		fail_case("time", "null_ns_ok", "optional nanoseconds failed");

	/* Runs every timestamp table entry. */
	count = sizeof(cases) / sizeof(cases[0]);
	for (i = 0U; i < count; i++) {
		sec = 0;
		ns = 0;
		error = ol_json_time(cases[i].text, &sec, &ns);
		if (error != cases[i].expected_error) {
			fprintf(stderr,
				"FAIL [time] %s: got err %d expected %d\n",
				cases[i].name,
				error,
				cases[i].expected_error);
			test_failures++;
		} else if (error == 0 && (sec != cases[i].expected_sec || ns != cases[i].expected_ns)) {
			fprintf(stderr,
				"FAIL [time] %s: got (%lld, %d) expected (%lld, %d)\n",
				cases[i].name,
				(long long)sec,
				ns,
				(long long)cases[i].expected_sec,
				cases[i].expected_ns);
			test_failures++;
		}
	}
}
