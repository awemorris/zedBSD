/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * Noct Programming Language
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Bytecode shape validation test.
 *
 * Registers small bytecode sequences by hand and verifies that malformed
 * descriptors are rejected at registration time with "Invalid bytecode
 * function descriptor." while matching valid sequences run in both the
 * interpreter and the JIT.
 */

#include <noct/noct.h>
#include "runtime.h"
#include "bytecode.h"
#include "lir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CODE_MAX		64
#define EXPECTED_INT		7
#define INVALID_OPCODE		255
#define OPT_ONLY_OPCODE		47
#define EXPECTED_ERR		"Invalid bytecode function descriptor."

static void put_u16(uint8_t *code, uint32_t *size, uint16_t val);
static void put_u32(uint8_t *code, uint32_t *size, uint32_t val);
static void put_string(uint8_t *code, uint32_t *size, const char *s, uint32_t len, bool nul_terminate);
static bool build_case(const char *name, bool valid, struct lir_func *lir, uint32_t *func_count, uint8_t *code, int *expect_kind);
static int run_case(const char *name, bool jit, bool valid);

int
main(
	int argc,
	char *argv[])
{
	bool jit;
	bool valid;
	int status;

	/* Validates command-line arguments. */
	if (argc != 4) {
		fprintf(stderr, "usage: %s CASE interpreter|jit valid|invalid\n", argv[0]);
		return 2;
	}

	/* Parses execution mode and expected outcome. */
	jit = strcmp(argv[2], "jit") == 0;
	if (strcmp(argv[3], "valid") == 0) {
		valid = true;
	} else if (strcmp(argv[3], "invalid") == 0) {
		valid = false;
	} else {
		fprintf(stderr, "expected valid or invalid, got %s\n", argv[3]);
		return 2;
	}

	/* Executes the requested bytecode registration test case. */
	status = run_case(argv[1], jit, valid);

	/* Reports the test exit status. */
	return status;
}

/* Appends a big-endian 16-bit value to the bytecode buffer. */
static void
put_u16(
	uint8_t *code,
	uint32_t *size,
	uint16_t val)
{
	code[*size] = (uint8_t)((val >> 8) & 0xff);
	code[*size + 1] = (uint8_t)(val & 0xff);
	*size += 2;
}

/* Appends a big-endian 32-bit value to the bytecode buffer. */
static void
put_u32(
	uint8_t *code,
	uint32_t *size,
	uint32_t val)
{
	code[*size] = (uint8_t)((val >> 24) & 0xff);
	code[*size + 1] = (uint8_t)((val >> 16) & 0xff);
	code[*size + 2] = (uint8_t)((val >> 8) & 0xff);
	code[*size + 3] = (uint8_t)(val & 0xff);
	*size += 4;
}

/* Appends a length-and-hash-prefixed string operand. */
static void
put_string(
	uint8_t *code,
	uint32_t *size,
	const char *s,
	uint32_t len,
	bool nul_terminate)
{
	uint32_t hash;
	uint32_t i;

	hash = noct_string_hash(s);
	put_u32(code, size, len);
	put_u32(code, size, hash);

	/* Copies the payload bytes when a short literal is provided. */
	if (len > 0 && len <= 16) {
		for (i = 0; i < len - 1; i++)
			code[*size + i] = (uint8_t)s[i];
		code[*size + len - 1] = (uint8_t)(nul_terminate ? '\0' : 'x');
		*size += len;
	}
}

/* Builds the LIR descriptor array for a named test case. */
static bool
build_case(
	const char *name,
	bool valid,
	struct lir_func *lir,
	uint32_t *func_count,
	uint8_t *code,
	int *expect_kind)
{
	static char param0[] = "x";
	uint32_t size;

	size = 0;
	*func_count = 1;
	*expect_kind = 0;
	memset(lir, 0, sizeof(struct lir_func) * 2);

	lir[0].file_name = "bytecode-shape";
	lir[0].func_name = "entry";
	lir[0].param_count = 0;
	lir[0].tmpvar_size = 2;
	lir[0].bytecode = code;

	/* Selects the bytecode sequence for the requested case. */
	if (strcmp(name, "opcode") == 0) {
		if (valid) {
			code[size++] = OP_NOP;
		} else {
			code[size++] = INVALID_OPCODE;
		}
	} else if (strcmp(name, "opt-opcode") == 0) {
		if (valid) {
			code[size++] = OP_NOP;
		} else {
			code[size++] = OPT_ONLY_OPCODE;
			put_u16(code, &size, 0);
			put_u16(code, &size, 0);
			put_u16(code, &size, 0);
			code[size++] = 0;
			code[size++] = 0;
		}
	} else if (strcmp(name, "operand-length") == 0) {
		code[size++] = OP_ICONST;
		put_u16(code, &size, 0);
		if (valid) {
			put_u32(code, &size, EXPECTED_INT);
			*expect_kind = 1;
		} else {
			code[size++] = 0;
			code[size++] = 0;
			code[size++] = 0;
		}
	} else if (strcmp(name, "operand-range") == 0) {
		code[size++] = OP_ICONST;
		put_u16(code, &size, (uint16_t)(valid ? 1 : 2));
		put_u32(code, &size, EXPECTED_INT);
		if (valid) {
			code[size++] = OP_ASSIGN;
			put_u16(code, &size, 0);
			put_u16(code, &size, 1);
			*expect_kind = 1;
		}
	} else if (strcmp(name, "call-arg-range") == 0) {
		lir[0].func_name = "callee";
		lir[0].param_count = 1;
		lir[0].param_name[0] = param0;
		lir[0].tmpvar_size = 2;
		lir[0].bytecode = NULL;
		lir[0].bytecode_size = 0;

		lir[1].file_name = "bytecode-shape";
		lir[1].func_name = "entry";
		lir[1].param_count = 0;
		lir[1].tmpvar_size = 2;
		lir[1].bytecode = code;
		*func_count = 2;

		if (valid) {
			code[size++] = OP_LOADSYMBOL;
			put_u16(code, &size, 1);
			put_string(code, &size, "callee", 7, true);
			code[size++] = OP_ICONST;
			put_u16(code, &size, 0);
			put_u32(code, &size, EXPECTED_INT);
			code[size++] = OP_CALL;
			put_u16(code, &size, 0);
			put_u16(code, &size, 1);
			code[size++] = 1;
			put_u16(code, &size, 0);
			*expect_kind = 1;
		} else {
			code[size++] = OP_CALL;
			put_u16(code, &size, 0);
			put_u16(code, &size, 1);
			code[size++] = 1;
			put_u16(code, &size, 2);
		}

		lir[1].bytecode_size = size;
		return true;
	} else if (strcmp(name, "string-empty") == 0) {
		code[size++] = OP_SCONST;
		put_u16(code, &size, 0);
		if (valid) {
			put_string(code, &size, "a", 2, true);
			*expect_kind = 2;
		} else {
			put_string(code, &size, "", 0, true);
			code[size++] = 0;
			code[size++] = 0;
		}
	} else if (strcmp(name, "string-length") == 0) {
		code[size++] = OP_SCONST;
		put_u16(code, &size, 0);
		if (valid) {
			put_string(code, &size, "a", 2, true);
			*expect_kind = 2;
		} else {
			put_u32(code, &size, 0xfffffff9U);
			put_u32(code, &size, 0);
			code[size++] = 'a';
			code[size++] = '\0';
		}
	} else if (strcmp(name, "string-nul") == 0) {
		code[size++] = OP_SCONST;
		put_u16(code, &size, 0);
		put_string(code, &size, "a", 2, valid);
		if (valid)
			*expect_kind = 2;
	} else if (strcmp(name, "jump-target") == 0) {
		code[size++] = OP_JMP;
		put_u32(code, &size, (uint32_t)(valid ? 5 : 6));
		code[size++] = OP_ICONST;
		put_u16(code, &size, 0);
		put_u32(code, &size, EXPECTED_INT);
		if (valid)
			*expect_kind = 1;
	} else if (strcmp(name, "jump-end") == 0) {
		code[size++] = OP_ICONST;
		put_u16(code, &size, 0);
		put_u32(code, &size, EXPECTED_INT);
		code[size++] = OP_JMP;
		put_u32(code, &size, (uint32_t)(valid ? 12 : 13));
		if (valid)
			*expect_kind = 1;
#if defined(NOCT_USE_OPTIMIZER)
	} else if (strcmp(name, "vector-range") == 0) {
		code[size++] = OP_VMOV128;
		code[size++] = (uint8_t)(valid ? 15 : 16);
		code[size++] = 0;
		if (valid) {
			code[size++] = OP_ICONST;
			put_u16(code, &size, 0);
			put_u32(code, &size, EXPECTED_INT);
			*expect_kind = 1;
		}
	} else if (strcmp(name, "lane-range") == 0) {
		if (valid) {
			code[size++] = OP_ICONST;
			put_u16(code, &size, 1);
			put_u32(code, &size, EXPECTED_INT);
			code[size++] = OP_VSPLATI32;
			code[size++] = 0;
			put_u16(code, &size, 1);
			code[size++] = OP_VGETLANEI32;
			put_u16(code, &size, 0);
			code[size++] = 0;
			code[size++] = 3;
			*expect_kind = 1;
		} else {
			code[size++] = OP_VGETLANEI32;
			put_u16(code, &size, 0);
			code[size++] = 0;
			code[size++] = 4;
		}
	} else if (strcmp(name, "predicate-range") == 0) {
		code[size++] = OP_VCMPI32X4;
		code[size++] = 0;
		code[size++] = 0;
		code[size++] = 0;
		code[size++] = (uint8_t)(valid ? 5 : 6);
		if (valid) {
			code[size++] = OP_ICONST;
			put_u16(code, &size, 0);
			put_u32(code, &size, EXPECTED_INT);
			*expect_kind = 1;
		}
	} else if (strcmp(name, "subjnz-target") == 0) {
		code[size++] = OP_ICONST;
		put_u16(code, &size, 0);
		put_u32(code, &size, 2);
		code[size++] = OP_SUBJNZ;
		put_u16(code, &size, 0);
		code[size++] = 1;
		put_u32(code, &size, (uint32_t)(valid ? 7 : 1));
#endif
	} else {
		fprintf(stderr, "unknown case: %s\n", name);
		return false;
	}

	lir[0].bytecode_size = size;

	/* Succeeded: built the test case descriptor. */
	return true;
}

/* Registers and optionally runs one bytecode test case. */
static int
run_case(
	const char *name,
	bool jit,
	bool valid)
{
	static uint8_t code[CODE_MAX];
	static struct lir_func lir[2];
	NoctConfig config;
	NoctVM *vm;
	NoctEnv *env;
	NoctValue ret;
	const char *message;
	const char *str;
	uint32_t func_count;
	int expect_kind;
	int value;
	bool ok;

	memset(code, 0, sizeof(code));
	if (!build_case(name, valid, lir, &func_count, code, &expect_kind))
		return 2;

	/* Initializes a fresh VM for this case. */
	noct_set_default_config(&config);
	config.jit_enable = jit;
	if (!noct_create_vm(&vm, &env, &config)) {
		fprintf(stderr, "cannot create a VM\n");
		return 1;
	}

	/* Registers the hand-crafted bytecode descriptors. */
	ok = noct_register_bytecode(env,
				    (uint8_t *)lir,
				    (uint32_t)(func_count * sizeof(lir[0])));
	if (!valid) {
		if (ok) {
			fprintf(stderr, "%s %s invalid: registration succeeded unexpectedly\n",
				name, jit ? "jit" : "interpreter");
			noct_destroy_vm(vm);
			return 1;
		}
		noct_get_error_message(env, &message);
		if (strcmp(message, EXPECTED_ERR) != 0) {
			fprintf(stderr, "%s %s invalid: unexpected error \"%s\"\n",
				name, jit ? "jit" : "interpreter", message);
			noct_destroy_vm(vm);
			return 1;
		}
		printf("%s %s invalid: rejected (%s)\n",
		       name, jit ? "jit" : "interpreter", message);
		noct_destroy_vm(vm);
		return 0;
	}

	/* Requires valid descriptors to register without error. */
	if (!ok) {
		noct_get_error_message(env, &message);
		fprintf(stderr, "%s %s valid: registration failed (%s)\n",
			name, jit ? "jit" : "interpreter", message);
		noct_destroy_vm(vm);
		return 1;
	}

	/* Runs the entry function and verifies its return value. */
	if (!noct_enter_vm(env, "entry", 0, NULL, &ret)) {
		noct_get_error_message(env, &message);
		fprintf(stderr, "%s %s valid: execution failed (%s)\n",
			name, jit ? "jit" : "interpreter", message);
		noct_destroy_vm(vm);
		return 1;
	}

	if (expect_kind == 1) {
		if (!noct_get_int(env, &ret, &value) || value != EXPECTED_INT) {
			fprintf(stderr, "%s %s valid: wrong integer result\n",
				name, jit ? "jit" : "interpreter");
			noct_destroy_vm(vm);
			return 1;
		}
	} else if (expect_kind == 2) {
		if (!noct_get_string(env, &ret, &str) || strcmp(str, "a") != 0) {
			fprintf(stderr, "%s %s valid: wrong string result\n",
				name, jit ? "jit" : "interpreter");
			noct_destroy_vm(vm);
			return 1;
		}
	} else {
		if (!noct_get_int(env, &ret, &value) || value != 0) {
			fprintf(stderr, "%s %s valid: expected 0 result\n",
				name, jit ? "jit" : "interpreter");
			noct_destroy_vm(vm);
			return 1;
		}
	}

	printf("%s %s valid: ran\n", name, jit ? "jit" : "interpreter");
	noct_destroy_vm(vm);

	/* Succeeded: the test case matched its expected behavior. */
	return 0;
}
