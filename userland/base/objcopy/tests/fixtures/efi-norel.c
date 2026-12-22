/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A small freestanding program for the tests of the UEFI application output
 * that holds no pointer in its data, so the linked file has no relative
 * relocation at all.
 */

typedef unsigned long long word;

static int counter = 3;
static char efi_big[5000];

word efi_main(word handle, word system_table)
{
	efi_big[1] = 1;
	counter++;
	return handle + system_table + (word)counter + (word)efi_big[1];
}
