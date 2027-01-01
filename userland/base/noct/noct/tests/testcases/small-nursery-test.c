/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * Noct Programming Language
 * Copyright (c) 2026, Awe Morris
 */

/*
 * Small nursery regression test.
 *
 * Creates VMs whose nursery fills during the start, so that collections move
 * the packages while they are being built.  The core library has to come out
 * complete at every size.
 */

#include <noct/noct.h>

#include <stdio.h>

/* Nursery sizes spanning both the bypass range and active young-GC range. */
#define NURSERY_STEP	64
#define NURSERY_LAST	32768

/* A graduate space that overflows into the tenure space. */
#define GRADUATE_SIZE	4096
#define TENURE_SIZE	1048576

/* Uses the first and the last function of several packages. */
static const char source[] =
	"func main(): int {\n"
	"    var d = {a: 1};\n"
	"    var n = Int.from(\"40\") + Dict.size(d);\n"
	"    var kept = \"x\" + n;\n"
	"    GC.youngGC();\n"
	"    GC.compactGC();\n"
	"    if (kept != \"x41\" || !Global.hasVariable(\"main\")) { return 0; }\n"
	"    return n + Math.abs(-1);\n"
	"}\n";

/* Forward declarations. */
static bool run_vm(size_t nursery_size, bool jit_enable);

int
main(void)
{
	size_t size;

	for (size = 0; size <= NURSERY_LAST; size += NURSERY_STEP) {
		if (!run_vm(size, false) || !run_vm(size, true)) {
			fprintf(stderr, "a nursery of %lu bytes failed\n", (unsigned long)size);
			return 1;
		}
	}

	puts("Small nursery tests passed.");
	return 0;
}

/* Runs the program in a VM with the given nursery size. */
static bool
run_vm(
	size_t nursery_size,
	bool jit_enable)
{
	NoctConfig config;
	NoctVM *vm;
	NoctEnv *env;
	NoctValue result;
	const char *message;
	int value;
	bool ok;

	noct_set_default_config(&config);
	config.jit_enable = jit_enable;
	config.gc_nursery_size = nursery_size;
	config.gc_graduate_size = GRADUATE_SIZE;
	config.gc_tenure_size = TENURE_SIZE;

	if (!noct_create_vm(&vm, &env, &config)) {
		fprintf(stderr, "cannot create a VM\n");
		return false;
	}

	ok = noct_register_source(env, "small-nursery.noct", source) &&
	     noct_enter_vm(env, "main", 0, NULL, &result) &&
	     noct_get_int(env, &result, &value);
	if (!ok) {
		(void)noct_get_error_message(env, &message);
		fprintf(stderr, "%s\n", message);
	} else if (value != 42) {
		fprintf(stderr, "wrong result %d\n", value);
		ok = false;
	}

	if (!noct_destroy_vm(vm))
		return false;

	return ok;
}
