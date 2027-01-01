/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * Noct Programming Language
 * Copyright (c) 2025, 2026, Awe Morris
 */

#define _POSIX_C_SOURCE 200809L

#include <noct/noct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* Forward declarations. */
static int require_global(NoctEnv *env, const char *name);
static int test_fileutil_euc_jp(NoctEnv *env);
static int test_regex_api_boundary(NoctEnv *env);
static int test_console_print(void);
static char *build_expected_console_output(size_t *out_len);

/*
 * Run the public API boundary tests.
 */
int
main(
	void)
{
	NoctVM *vm;
	NoctEnv *env;

	if (!noct_create_vm(&vm, &env, NULL))
		return 10;
	if (!test_regex_api_boundary(env))
		return 11;
	if (!noct_register_api_file(env))
		return 12;
	if (!noct_register_api_term(env))
		return 12;
	if (!require_global(env, "File"))
		return 13;
	if (!require_global(env, "FileUtil"))
		return 13;
	if (!require_global(env, "Term"))
		return 13;
	if (!test_fileutil_euc_jp(env))
		return 14;
	if (!noct_destroy_vm(vm))
		return 15;
	if (!test_console_print())
		return 16;

	puts("Public Regex API boundary: PASS");
	puts("Public File/Term API registration: PASS");
	puts("Public FileUtil EUC-JP decoding: PASS");
	puts("Public Console.print serialization: PASS");

	return 0;
}

/* Check whether one public global is registered. */
static int
require_global(
	NoctEnv *env,
	const char *name)
{
	NoctValue value;

	memset(&value, 0, sizeof(value));
	if (!noct_get_global(env, name, &value))
		return 0;

	return 1;
}

/* Check public EUC-JP file decoding. */
static int
test_fileutil_euc_jp(
	NoctEnv *env)
{
	static const unsigned char encoded[] = {
		'A', 0xa4, 0xa2, 0x8e, 0xb1
	};
	static const char expected[] = "A\xe3\x81\x82\xef\xbd\xb1";
	NoctValue fileutil;
	NoctValue function_value;
	NoctValue argument;
	NoctValue result;
	NoctFunc *function;
	const char *decoded;
	char path[sizeof("/tmp/noct-api-euc-jp-XXXXXX")];
	ssize_t written;
	int descriptor;
	int ok;

	memcpy(path, "/tmp/noct-api-euc-jp-XXXXXX", sizeof(path));
	ok = 0;
	memset(&fileutil, 0, sizeof(fileutil));
	memset(&function_value, 0, sizeof(function_value));
	memset(&argument, 0, sizeof(argument));
	memset(&result, 0, sizeof(result));
	descriptor = mkstemp(path);
	if (descriptor < 0)
		return 0;
	written = write(descriptor, encoded, sizeof(encoded));
	if (close(descriptor) != 0)
		goto cleanup_file;
	if (written != (ssize_t)sizeof(encoded))
		goto cleanup_file;

	if (!noct_pin_local(
		env,
		4,
		&fileutil,
		&function_value,
		&argument,
		&result))
		goto cleanup_file;
	if (!noct_get_global(env, "FileUtil", &fileutil))
		goto cleanup_values;
	if (!noct_get_dict_elem_check_func(
		env,
		&fileutil,
		"readTextEucJp",
		&function_value,
		&function))
		goto cleanup_values;
	if (!noct_make_string(env, &argument, path))
		goto cleanup_values;
	if (!noct_call(env, function, 1, &argument, &result))
		goto cleanup_values;
	if (!noct_get_string(env, &result, &decoded))
		goto cleanup_values;
	ok = strcmp(decoded, expected) == 0;

cleanup_values:
	(void)noct_unpin_local(
		env,
		4,
		&fileutil,
		&function_value,
		&argument,
		&result);
cleanup_file:
	(void)unlink(path);

	return ok;
}

/* Check that Regex is an explicitly registered API package. */
static int
test_regex_api_boundary(
	NoctEnv *env)
{
	NoctValue string_package;
	NoctValue regex_package;
	NoctValue function_value;
	NoctValue argument[2];
	NoctValue result;
	NoctFunc *function;
	bool present;
	int matches;
	int ok;

	memset(&string_package, 0, sizeof(string_package));
	memset(&regex_package, 0, sizeof(regex_package));
	memset(&function_value, 0, sizeof(function_value));
	memset(argument, 0, sizeof(argument));
	memset(&result, 0, sizeof(result));
	ok = 0;

	if (!noct_pin_local(
		env,
		6,
		&string_package,
		&regex_package,
		&function_value,
		&argument[0],
		&argument[1],
		&result))
		return 0;

	/* Regex must not be installed by the core VM. */
	if (!noct_check_global(env, "Regex", &present))
		goto cleanup;
	if (present)
		goto cleanup;
	if (!noct_get_global(env, "String", &string_package))
		goto cleanup;
	if (!noct_check_dict_key_cstr(
		env,
		&string_package,
		"search",
		&present))
		goto cleanup;
	if (present)
		goto cleanup;
	if (!noct_check_dict_key_cstr(
		env,
		&string_package,
		"matches",
		&present))
		goto cleanup;
	if (present)
		goto cleanup;
	if (!noct_check_dict_key_cstr(
		env,
		&string_package,
		"replaceAll",
		&present))
		goto cleanup;
	if (present)
		goto cleanup;

	if (!noct_register_api_regex(env))
		goto cleanup;
	if (!noct_check_global(env, "Regex", &present))
		goto cleanup;
	if (!present)
		goto cleanup;
	if (!noct_get_global(env, "Regex", &regex_package))
		goto cleanup;
	if (!noct_get_dict_elem_check_func(
		env,
		&regex_package,
		"matches",
		&function_value,
		&function))
		goto cleanup;
	if (!noct_make_string(env, &argument[0], "a+b*"))
		goto cleanup;
	if (!noct_make_string(env, &argument[1], "aaabb"))
		goto cleanup;
	if (!noct_call(env, function, 2, argument, &result))
		goto cleanup;
	if (!noct_get_int(env, &result, &matches))
		goto cleanup;
	if (matches != 1)
		goto cleanup;

	ok = 1;

cleanup:
	(void)noct_unpin_local(
		env,
		6,
		&string_package,
		&regex_package,
		&function_value,
		&argument[0],
		&argument[1],
		&result);

	return ok;
}

/* Build the expected stdout bytes for Console.print(). */
static char *
build_expected_console_output(
	size_t *out_len)
{
	static const char mixed[] =
		"\n[, 42]\n{b: {c: [3, 4], f: <func>, p: }, a: [1, \"two\", {}, []]}\n";
	char *buf;
	size_t cap;
	size_t len;
	size_t i;
	size_t line_start;
	size_t line_len;

	cap = 131072;
	len = 0;
	buf = malloc(cap);
	if (buf == NULL)
		return NULL;

	/* Depth 40 array. */
	for (i = 0; i < 40; i++)
		buf[len++] = '[';
	buf[len++] = '1';
	for (i = 0; i < 40; i++)
		buf[len++] = ']';
	buf[len++] = '\n';

	/* Depth 2000 array (4001 bytes). */
	for (i = 0; i < 2000; i++)
		buf[len++] = '[';
	buf[len++] = '1';
	for (i = 0; i < 2000; i++)
		buf[len++] = ']';
	buf[len++] = '\n';
	memcpy(buf + len, "after_d2000\n", 12);
	len += 12;

	/* 6000-element array (truncated at 8191 bytes). */
	line_start = len;
	buf[len++] = '[';
	for (i = 0; i < 6000; i++) {
		if (i > 0) {
			if (len - line_start < 8191)
				buf[len++] = ',';
			if (len - line_start < 8191)
				buf[len++] = ' ';
		}
		if (len - line_start < 8191)
			buf[len++] = '1';
		if (len - line_start >= 8191)
			break;
	}
	buf[len++] = '\n';
	memcpy(buf + len, "after_big\n", 10);
	len += 10;

	/* Self-referential array (truncated at 8191 bytes). */
	line_start = len;
	while (len - line_start < 8191) {
		const char *pat = "[1, ";
		for (i = 0; i < 4 && len - line_start < 8191; i++)
			buf[len++] = pat[i];
	}
	buf[len++] = '\n';
	memcpy(buf + len, "after_cyc_arr\n", 14);
	len += 14;

	/* Self-referential dict (truncated at 8191 bytes). */
	line_start = len;
	while (len - line_start < 8191) {
		const char *pat = "{self: ";
		for (i = 0; i < 7 && len - line_start < 8191; i++)
			buf[len++] = pat[i];
	}
	buf[len++] = '\n';
	memcpy(buf + len, "after_cyc_dict\n", 15);
	len += 15;

	/* Empty containers. */
	memcpy(buf + len, "[]\n{}\n", 6);
	len += 6;

	/* Packed and mixed dict/array. */
	memcpy(buf + len, mixed, sizeof(mixed) - 1);
	len += sizeof(mixed) - 1;

	/* 5000-byte string followed by next line. */
	for (i = 0; i < 5000; i++)
		buf[len++] = 'x';
	buf[len++] = '\n';
	memcpy(buf + len, "after_long_str\n", 15);
	len += 15;

	/* 9000-byte string (truncated at 8191 bytes) followed by next line. */
	for (i = 0; i < 8191; i++)
		buf[len++] = 'y';
	buf[len++] = '\n';
	memcpy(buf + len, "after_over_str\n", 15);
	len += 15;

	/* 1500-element array (4500 bytes) followed by next line. */
	line_len = len;
	buf[len++] = '[';
	for (i = 0; i < 1500; i++) {
		if (i > 0) {
			buf[len++] = ',';
			buf[len++] = ' ';
		}
		buf[len++] = '1';
	}
	buf[len++] = ']';
	buf[len++] = '\n';
	(void)line_len;
	memcpy(buf + len, "after_long_arr\n", 15);
	len += 15;

	buf[len] = '\0';
	*out_len = len;
	return buf;
}

/* Check Console.print() for nested, large, cyclic, and long outputs. */
static int
test_console_print(
	void)
{
	static const char script[] =
		"func main() {\n"
		"    var d40 = [1];\n"
		"    for (i in 0..39) { d40 = [d40]; }\n"
		"    Console.print(d40);\n"
		"    var d2000 = [1];\n"
		"    for (i in 0..1999) { d2000 = [d2000]; }\n"
		"    Console.print(d2000);\n"
		"    Console.print(\"after_d2000\");\n"
		"    var big = [];\n"
		"    for (i in 0..6000) { big[i] = 1; }\n"
		"    Console.print(big);\n"
		"    Console.print(\"after_big\");\n"
		"    var cyc_arr = [1];\n"
		"    cyc_arr[1] = cyc_arr;\n"
		"    Console.print(cyc_arr);\n"
		"    Console.print(\"after_cyc_arr\");\n"
		"    var cyc_dict = {};\n"
		"    cyc_dict[\"self\"] = cyc_dict;\n"
		"    Console.print(cyc_dict);\n"
		"    Console.print(\"after_cyc_dict\");\n"
		"    Console.print([]);\n"
		"    Console.print({});\n"
		"    var p = Packed.int8(4);\n"
		"    Console.print(p);\n"
		"    Console.print([p, 42]);\n"
		"    Console.print({a: [1, \"two\", {}, []], b: {c: [3, 4], f: main, p: p}});\n"
		"    var long_str = \"\";\n"
		"    for (i in 0..5000) { long_str = long_str + \"x\"; }\n"
		"    Console.print(long_str);\n"
		"    Console.print(\"after_long_str\");\n"
		"    var over_str = \"\";\n"
		"    for (i in 0..9000) { over_str = over_str + \"y\"; }\n"
		"    Console.print(over_str);\n"
		"    Console.print(\"after_over_str\");\n"
		"    var long_arr = [];\n"
		"    for (i in 0..1500) { long_arr[i] = 1; }\n"
		"    Console.print(long_arr);\n"
		"    Console.print(\"after_long_arr\");\n"
		"}\n";
	int fds[2];
	pid_t pid;
	char *actual;
	size_t actual_len;
	size_t actual_cap;
	char *expected;
	size_t expected_len;
	ssize_t n;
	int status;
	int ok;

	expected = build_expected_console_output(&expected_len);
	if (expected == NULL)
		return 0;

	if (pipe(fds) != 0) {
		free(expected);
		return 0;
	}

	fflush(stdout);
	pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		free(expected);
		return 0;
	}

	if (pid == 0) {
		NoctVM *vm;
		NoctEnv *env;
		NoctValue result;

		close(fds[0]);
		if (dup2(fds[1], STDOUT_FILENO) < 0)
			_exit(2);
		close(fds[1]);

		memset(&result, 0, sizeof(result));
		if (!noct_create_vm(&vm, &env, NULL))
			_exit(3);
		if (!noct_register_api_console(env))
			_exit(4);
		if (!noct_register_source(env, "console_test.noct", script))
			_exit(5);
		if (!noct_enter_vm(env, "main", 0, NULL, &result))
			_exit(6);
		fflush(stdout);
		if (!noct_destroy_vm(vm))
			_exit(7);
		_exit(0);
	}

	close(fds[1]);
	actual_cap = 131072;
	actual_len = 0;
	actual = malloc(actual_cap);
	if (actual == NULL) {
		close(fds[0]);
		waitpid(pid, &status, 0);
		free(expected);
		return 0;
	}

	for (;;) {
		if (actual_len + 4096 > actual_cap) {
			char *grown;
			actual_cap *= 2;
			grown = realloc(actual, actual_cap);
			if (grown == NULL) {
				free(actual);
				close(fds[0]);
				waitpid(pid, &status, 0);
				free(expected);
				return 0;
			}
			actual = grown;
		}
		n = read(fds[0], actual + actual_len, 4096);
		if (n <= 0)
			break;
		actual_len += (size_t)n;
	}
	close(fds[0]);

	ok = 0;
	if (waitpid(pid, &status, 0) == pid &&
	    WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0 &&
	    actual_len == expected_len &&
	    memcmp(actual, expected, expected_len) == 0) {
		ok = 1;
	}

	free(actual);
	free(expected);
	return ok;
}
