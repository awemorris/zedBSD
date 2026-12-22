/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A small UEFI application for the test that runs a converted image on the
 * host: it uses the firmware interface header, calls the console and the boot
 * services with two to six arguments (the fifth and sixth go on the stack),
 * keeps pointers to strings and to functions in static tables (they need base
 * relocations), copies a structure larger than 128 bytes, and returns a
 * status.  The host side gives the services fixed answers and checks every
 * argument it receives, so each number below is one the host side expects.
 */

#include "uefi.h"

/* The status the application returns when its own check number n fails. */
#define CHECK_FAILED(n) (0x8000000000010000ULL + (n))

/* A function of five arguments, the fifth of which goes on the stack. */
typedef EFI_STATUS(EFIAPI *five_function)(UINT64, UINT64, UINT64, UINT64, UINT64);

/* OpenProtocol, which has six arguments. */
typedef EFI_STATUS(EFIAPI *open_protocol_function)(EFI_HANDLE, const EFI_GUID *,
    void **, EFI_HANDLE, EFI_HANDLE, UINT32);

/* A structure of 160 bytes, which the compiler copies with a call to memcpy. */
struct big {
	uint64_t word[20];
};

/* How many times the block copy and fill of the application have been called. */
extern unsigned long efi_mem_calls;

/* The strings written to the console, as a table of pointers. */
static const CHAR16 *const messages[] = {
	u"Hello, UEFI",
	u"second line"
};

/* The structure that is copied: its words are 1 to 20. */
static struct big big_source = {
	{ 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20 }
};

/* The structure the copy fills; it has no initial value. */
static struct big big_destination;

/* Forward declarations of the functions the table names. */
static EFI_STATUS EFIAPI subtract_all(UINT64 a, UINT64 b, UINT64 c, UINT64 d, UINT64 e);
static EFI_STATUS EFIAPI weigh_all(UINT64 a, UINT64 b, UINT64 c, UINT64 d, UINT64 e);

/* The functions called through a table of pointers to functions. */
static const five_function five_table[] = { subtract_all, weigh_all };

/* The first argument minus the other four. */
static EFI_STATUS EFIAPI subtract_all(UINT64 a, UINT64 b, UINT64 c, UINT64 d, UINT64 e)
{
	return a - b - c - d - e;
}

/* The five arguments with the weights 1, 10, 100, 1000 and 10000. */
static EFI_STATUS EFIAPI weigh_all(UINT64 a, UINT64 b, UINT64 c, UINT64 d, UINT64 e)
{
	return a + 10 * b + 100 * c + 1000 * d + 10000 * e;
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *table)
{
	EFI_BOOT_SERVICES *services;
	EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *console;
	EFI_BLOCK_IO_PROTOCOL *block_io;
	EFI_STATUS status;
	void *pool;
	void *interface;
	uint64_t sum;
	uint64_t index;

	services = table->BootServices;
	console = table->ConOut;
	pool = 0;
	interface = 0;
	block_io = 0;

	/* Two strings, each reached through a pointer of the static table. */
	console->OutputString(console, messages[0]);
	console->OutputString(console, messages[1]);

	/* A pool of 512 bytes; the application writes to it, the host looks. */
	status = services->AllocatePool(EfiLoaderData, 512, &pool);
	if (status != EFI_SUCCESS) {
		return CHECK_FAILED(1);
	}
	if (pool == 0) {
		return CHECK_FAILED(2);
	}
	((uint64_t *)pool)[0] = 0x0123456789ABCDEFULL;

	/* A protocol is found by its identifier, which is data of the image. */
	status = services->LocateProtocol(&EFI_BLOCK_IO_PROTOCOL_GUID, 0,
	    (void **)&block_io);
	if (status != EFI_SUCCESS) {
		return CHECK_FAILED(3);
	}
	if (block_io == 0) {
		return CHECK_FAILED(4);
	}

	/* Five arguments: the buffer goes on the stack, after the shadow space. */
	status = block_io->ReadBlocks(block_io, 7, 0x1122334455ULL, 512, pool);
	if (status != EFI_SUCCESS) {
		return CHECK_FAILED(5);
	}
	if (((uint64_t *)pool)[2] != 0x5AA55AA5C33CC33CULL) {
		return CHECK_FAILED(6);
	}

	/* A structure of 160 bytes is copied, which the compiler does with memcpy. */
	big_destination = big_source;
	sum = 0;
	for (index = 0; index < 20; index++) {
		if (big_destination.word[index] != index + 1) {
			return CHECK_FAILED(7);
		}
		sum += big_destination.word[index];
	}
	if (efi_mem_calls == 0) {
		return CHECK_FAILED(8);
	}
	services->Stall(sum);

	/* Two calls through the table of pointers to functions. */
	services->Stall(five_table[1](1, 2, 3, 4, 5));
	services->Stall(five_table[0](100, 1, 2, 3, 4));

	/* Six arguments: the last two go on the stack; the status is the result. */
	return ((open_protocol_function)services->OpenProtocol)(image,
	    &EFI_LOADED_IMAGE_PROTOCOL_GUID, &interface, image,
	    (EFI_HANDLE)(uintptr_t)0x77, 0x20);
}
