/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A small freestanding program for the tests of the UEFI application output:
 * a table of pointers to data, a table of pointers to functions, and a large
 * zero-filled array, so that the linked file has relative relocations in a
 * writable section and bytes that are only in memory.
 */

typedef unsigned long long word;

static int value_a = 5;
static int value_b = 7;

/* A read-only table of pointers; the linker keeps it in a writable section. */
int *const efi_table[] = { &value_a, &value_b, &value_a };

/* A writable pointer that starts at null. */
int (*efi_handler)(int);

static int twice(int x)
{
	return x * 2;
}

/* A table of pointers to functions. */
int (*const efi_functions[])(int) = { twice, twice };

/* A large array with no initial value. */
static char efi_big[100000];

word efi_main(word handle, word system_table)
{
	efi_big[5] = 3;
	return (word)efi_table[1] + (word)efi_functions[0] + handle + system_table + (word)efi_big[5];
}
