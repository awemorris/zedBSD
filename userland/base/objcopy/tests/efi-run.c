/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Loads a UEFI application of x86_64 into memory of the host the way a
 * firmware does, runs its entry point with the Microsoft calling convention
 * that the firmware uses, and checks what the application did.
 *
 * The loader follows the PE/COFF specification and does not use the
 * converter's code: it maps SizeOfImage bytes, copies the headers and each
 * section, adds the distance between the mapped address and ImageBase to the
 * place of every DIR64 base relocation, and gives each section the protection
 * its characteristics ask for.  The system table and the services it holds
 * are laid out by the UEFI specification's offsets, not by the application's
 * header.  Every service is a small assembly function that writes the
 * register and stack arguments it receives into a log, overwrites its shadow
 * space and every register it may, and returns a value fixed beforehand.  A
 * hand-written assembly trampoline calls the entry point as the firmware
 * does (the first four arguments in rcx, rdx, r8 and r9, 32 bytes of shadow
 * space, the stack aligned to 16), puts guard values in every register the
 * convention says the callee keeps, and reports the ones that changed.
 *
 * The expected values are written out by hand from the application's source
 * (fixtures/hello-efi.c).  The host's own C compiler is not asked for an
 * answer, and no function of the host is called with the Microsoft
 * convention except the application's own code.
 *
 * The program needs an x86_64 host with the System V convention.  Its last
 * line is "efi-run: PASS (N checks)" or "efi-run: FAIL (...)".
 *
 * usage: efi-run IMAGE.efi
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#if !defined(__x86_64__)
#error "efi-run runs the image on an x86_64 host"
#endif

/* The indexes of the services in the log, and in the table of results. */
#define SERVICE_OUTPUT_STRING 0
#define SERVICE_ALLOCATE_POOL 1
#define SERVICE_STALL 2
#define SERVICE_LOCATE_PROTOCOL 3
#define SERVICE_READ_BLOCKS 4
#define SERVICE_OPEN_PROTOCOL 5

/* The count of 64-bit words of one log entry (128 bytes), and of entries. */
#define LOG_WORDS 16
#define LOG_ENTRIES 32

/* The values the host makes up, and the application must pass back. */
#define IMAGE_HANDLE_VALUE 0x1111222233334444ULL

/* What the application is told the services return. */
#define STATUS_NOT_FOUND 0x800000000000000eULL

/* The write the service of ReadBlocks makes into the buffer, at byte 16. */
#define READ_PATTERN 0x5AA55AA5C33CC33CULL

/* The write the application makes into its pool, at byte 0. */
#define POOL_PATTERN 0x0123456789ABCDEFULL

/*
 * One service call as the service functions log it: word 0 the index of the
 * service, words 1 to 4 rcx, rdx, r8 and r9, words 5 and 6 the stack
 * arguments after the shadow space, and word 7 rsp at the entry.
 */
uint64_t efi_log[LOG_ENTRIES * LOG_WORDS];

/* How many entries the log holds. */
uint64_t efi_log_count;

/* The value each service returns, by index. */
uint64_t efi_result[8];

/* The pool the allocation service hands out, and the block I/O table it finds. */
uint64_t efi_pool_pointer;
uint64_t efi_block_io_pointer;

/* The mapped image and its protection ranges' record, for the checks. */
static unsigned char *image_base;
static uint64_t image_size;

/* How many checks have run, and how many failed. */
static int check_count;
static int check_failed;

/* The memory of the pool (512 bytes), the block I/O table and its medium. */
static uint64_t pool_words[64];
static uint64_t block_io_table[6];
static unsigned char block_media[48];

/*
 * The assembly side (AT&T syntax, for the host assembler).
 *
 * EFI_ENTER logs one call.  EFI_LEAVE destroys the shadow space and every
 * volatile register, then returns the fixed result of the service.  The
 * services destroy only the registers the Microsoft convention lets a callee
 * destroy (rax, rcx, rdx, r8 to r11, xmm0 to xmm5).
 */
__asm__(
	".text\n"
	".macro EFI_ENTER id\n"
	"	mov efi_log_count(%rip), %r11\n"
	"	incq efi_log_count(%rip)\n"
	"	shl $7, %r11\n"
	"	lea efi_log(%rip), %r10\n"
	"	add %r11, %r10\n"
	"	movq $\\id, 0(%r10)\n"
	"	mov %rcx, 8(%r10)\n"
	"	mov %rdx, 16(%r10)\n"
	"	mov %r8, 24(%r10)\n"
	"	mov %r9, 32(%r10)\n"
	"	mov 40(%rsp), %rax\n"
	"	mov %rax, 40(%r10)\n"
	"	mov 48(%rsp), %rax\n"
	"	mov %rax, 48(%r10)\n"
	"	mov %rsp, 56(%r10)\n"
	".endm\n"
	".macro EFI_LEAVE id\n"
	"	movabs $0xBADBADBADBADBAD0, %rax\n"
	"	mov %rax, 8(%rsp)\n"
	"	mov %rax, 16(%rsp)\n"
	"	mov %rax, 24(%rsp)\n"
	"	mov %rax, 32(%rsp)\n"
	"	mov %rax, %rcx\n"
	"	mov %rax, %rdx\n"
	"	mov %rax, %r8\n"
	"	mov %rax, %r9\n"
	"	mov %rax, %r11\n"
	"	movq %rax, %xmm0\n"
	"	movq %rax, %xmm1\n"
	"	movq %rax, %xmm2\n"
	"	movq %rax, %xmm3\n"
	"	movq %rax, %xmm4\n"
	"	movq %rax, %xmm5\n"
	"	lea efi_result(%rip), %r10\n"
	"	movq $\\id, %r11\n"
	"	mov (%r10,%r11,8), %rax\n"
	"	ret\n"
	".endm\n"
);

__asm__(
	/* OutputString(this, string). */
	".globl efi_service_output_string\n"
	"efi_service_output_string:\n"
	"	EFI_ENTER 0\n"
	"	EFI_LEAVE 0\n"
	/* AllocatePool(type, size, pointer): stores the pool's address where r8 points. */
	".globl efi_service_allocate_pool\n"
	"efi_service_allocate_pool:\n"
	"	EFI_ENTER 1\n"
	"	mov efi_pool_pointer(%rip), %rax\n"
	"	mov %rax, (%r8)\n"
	"	EFI_LEAVE 1\n"
	/* Stall(microseconds). */
	".globl efi_service_stall\n"
	"efi_service_stall:\n"
	"	EFI_ENTER 2\n"
	"	EFI_LEAVE 2\n"
	/* LocateProtocol(guid, registration, interface): stores the block I/O table where r8 points. */
	".globl efi_service_locate_protocol\n"
	"efi_service_locate_protocol:\n"
	"	EFI_ENTER 3\n"
	"	mov efi_block_io_pointer(%rip), %rax\n"
	"	mov %rax, (%r8)\n"
	"	EFI_LEAVE 3\n"
	/* ReadBlocks(this, media, lba, size, buffer): writes a pattern at byte 16 of the buffer. */
	".globl efi_service_read_blocks\n"
	"efi_service_read_blocks:\n"
	"	EFI_ENTER 4\n"
	"	mov 40(%rsp), %rax\n"
	"	movabs $0x5AA55AA5C33CC33C, %r11\n"
	"	mov %r11, 16(%rax)\n"
	"	EFI_LEAVE 4\n"
	/* OpenProtocol(handle, guid, interface, agent, controller, attributes). */
	".globl efi_service_open_protocol\n"
	"efi_service_open_protocol:\n"
	"	EFI_ENTER 5\n"
	"	EFI_LEAVE 5\n"
);

__asm__(
	".macro CHECK_GPR reg, val, bit\n"
	"	movabs $\\val, %rax\n"
	"	cmp %rax, \\reg\n"
	"	je 1f\n"
	"	bts $\\bit, %r10\n"
	"1:\n"
	".endm\n"
	".macro SET_XMM idx\n"
	"	movabs $0x7FF0DEAD00000000+\\idx, %rax\n"
	"	movq %rax, %xmm\\idx\n"
	".endm\n"
	".macro CHECK_XMM idx\n"
	"	movq %xmm\\idx, %rdx\n"
	"	movabs $0x7FF0DEAD00000000+\\idx, %rax\n"
	"	cmp %rax, %rdx\n"
	"	je 1f\n"
	"	bts $(\\idx+1), %r10\n"
	"1:\n"
	".endm\n"
	/*
	 * void efi_tramp(void *entry, uint64_t handle, void *table, uint64_t *out), System V.
	 * Calls entry(handle, table) with the Microsoft convention.  out[0] is rax;
	 * out[1] is a mask of the guards that changed: bit 0 rbx, 1 r12, 2 r13, 3 r14,
	 * 4 r15, 5 rsi, 6 rdi, 7 to 16 xmm6 to xmm15, 17 rsp not back.
	 */
	".globl efi_tramp\n"
	"efi_tramp:\n"
	"	push %rbp\n"
	"	mov %rsp, %rbp\n"
	"	push %rbx\n"
	"	push %r12\n"
	"	push %r13\n"
	"	push %r14\n"
	"	push %r15\n"
	"	push %rcx\n"
	"	sub $32, %rsp\n"
	"	mov %rdi, %r11\n"
	"	mov %rsi, %rcx\n"
	"	movabs $0xC0DE000000000001, %rbx\n"
	"	movabs $0xC0DE000000000002, %r12\n"
	"	movabs $0xC0DE000000000003, %r13\n"
	"	movabs $0xC0DE000000000004, %r14\n"
	"	movabs $0xC0DE000000000005, %r15\n"
	"	movabs $0xC0DE000000000006, %rsi\n"
	"	movabs $0xC0DE000000000007, %rdi\n"
	"	.irp idx,6,7,8,9,10,11,12,13,14,15\n"
	"	SET_XMM \\idx\n"
	"	.endr\n"
	"	call *%r11\n"
	"	mov -48(%rbp), %r11\n"
	"	mov %rax, 0(%r11)\n"
	"	xor %r10d, %r10d\n"
	"	CHECK_GPR %rbx, 0xC0DE000000000001, 0\n"
	"	CHECK_GPR %r12, 0xC0DE000000000002, 1\n"
	"	CHECK_GPR %r13, 0xC0DE000000000003, 2\n"
	"	CHECK_GPR %r14, 0xC0DE000000000004, 3\n"
	"	CHECK_GPR %r15, 0xC0DE000000000005, 4\n"
	"	CHECK_GPR %rsi, 0xC0DE000000000006, 5\n"
	"	CHECK_GPR %rdi, 0xC0DE000000000007, 6\n"
	"	.irp idx,6,7,8,9,10,11,12,13,14,15\n"
	"	CHECK_XMM \\idx\n"
	"	.endr\n"
	"	lea -80(%rbp), %rax\n"
	"	cmp %rax, %rsp\n"
	"	je 2f\n"
	"	bts $17, %r10\n"
	"2:\n"
	"	mov %r10, 8(%r11)\n"
	"	lea -40(%rbp), %rsp\n"
	"	pop %r15\n"
	"	pop %r14\n"
	"	pop %r13\n"
	"	pop %r12\n"
	"	pop %rbx\n"
	"	pop %rbp\n"
	"	ret\n"
);

/* The assembly functions, as the C code sees them. */
extern void efi_tramp(void *entry, uint64_t handle, void *table, uint64_t *out);
extern void efi_service_output_string(void);
extern void efi_service_allocate_pool(void);
extern void efi_service_stall(void);
extern void efi_service_locate_protocol(void);
extern void efi_service_read_blocks(void);
extern void efi_service_open_protocol(void);

/* Counts one check; a failed check is told on the standard error. */
static void check(int condition, const char *what)
{
	check_count++;
	if (!condition) {
		check_failed++;
		fprintf(stderr, "efi-run: check failed: %s\n", what);
	}
}

/* Reads a little-endian 16-bit value. */
static uint16_t get16(const unsigned char *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

/* Reads a little-endian 32-bit value. */
static uint32_t get32(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Reads a little-endian 64-bit value. */
static uint64_t get64(const unsigned char *p)
{
	return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32);
}

/* Tells whether an address of the application is inside the mapped image. */
static int in_image(uint64_t address, uint64_t length)
{
	uint64_t low;
	uint64_t high;

	low = (uint64_t)(uintptr_t)image_base;
	high = low + image_size;
	if (address < low) {
		return 0;
	}
	if (length > high - low) {
		return 0;
	}
	if (address > high - length) {
		return 0;
	}
	return 1;
}

/* Reads a whole file into a new memory block, or returns null. */
static unsigned char *read_file(const char *path, size_t *size)
{
	FILE *file;
	long length;
	unsigned char *data;

	file = fopen(path, "rb");
	if (file == NULL) {
		return NULL;
	}
	if (fseek(file, 0, SEEK_END) != 0) {
		fclose(file);
		return NULL;
	}
	length = ftell(file);
	if (length <= 0 || fseek(file, 0, SEEK_SET) != 0) {
		fclose(file);
		return NULL;
	}
	data = malloc((size_t)length);
	if (data == NULL) {
		fclose(file);
		return NULL;
	}
	if (fread(data, 1, (size_t)length, file) != (size_t)length) {
		free(data);
		fclose(file);
		return NULL;
	}
	fclose(file);
	*size = (size_t)length;
	return data;
}

/*
 * Loads the application: maps the image, copies the headers and sections,
 * applies the base relocations and sets the protections.  Returns the entry
 * point, or null with a sentence on the standard error.
 */
static unsigned char *load_image(const unsigned char *file, size_t file_size)
{
	uint32_t pe;
	uint32_t optional;
	uint32_t section_table;
	uint16_t section_count;
	uint16_t optional_size;
	uint64_t image_origin;
	uint32_t headers_size;
	uint32_t entry_rva;
	uint32_t reloc_rva;
	uint32_t reloc_size;
	uint32_t i;
	unsigned char *mapped;
	uint64_t delta;
	uint32_t block;

	/* The DOS header: "MZ" and the offset of the PE signature. */
	if (file_size < 0x40 || file[0] != 'M' || file[1] != 'Z') {
		fprintf(stderr, "efi-run: no MZ header\n");
		return NULL;
	}
	pe = get32(file + 0x3c);
	if ((uint64_t)pe + 24 + 240 > file_size || memcmp(file + pe, "PE\0\0", 4) != 0) {
		fprintf(stderr, "efi-run: no PE signature\n");
		return NULL;
	}

	/* The COFF header: machine, section count and optional header size. */
	if (get16(file + pe + 4) != 0x8664) {
		fprintf(stderr, "efi-run: not an x86_64 image\n");
		return NULL;
	}
	section_count = get16(file + pe + 6);
	optional_size = get16(file + pe + 20);
	optional = pe + 24;
	section_table = optional + optional_size;
	if (get16(file + optional) != 0x20b) {
		fprintf(stderr, "efi-run: not a PE32+ image\n");
		return NULL;
	}
	if (get16(file + optional + 68) != 10) {
		fprintf(stderr, "efi-run: not an EFI application\n");
		return NULL;
	}
	if ((uint64_t)section_table + 40ULL * section_count > file_size) {
		fprintf(stderr, "efi-run: section table is outside the file\n");
		return NULL;
	}

	/* The optional header: entry, ImageBase, SizeOfImage and SizeOfHeaders. */
	entry_rva = get32(file + optional + 16);
	image_origin = get64(file + optional + 24);
	image_size = get32(file + optional + 56);
	headers_size = get32(file + optional + 60);
	if (image_size == 0 || headers_size > file_size || headers_size > image_size) {
		fprintf(stderr, "efi-run: bad sizes\n");
		return NULL;
	}

	/* The memory of the whole image, zero-filled, as a firmware gives it. */
	mapped = mmap(NULL, (size_t)image_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mapped == MAP_FAILED) {
		fprintf(stderr, "efi-run: mmap: %s\n", strerror(errno));
		return NULL;
	}
	image_base = mapped;

	/* The headers, and each section's file bytes (the rest of it stays zero). */
	memcpy(mapped, file, headers_size);
	for (i = 0; i < section_count; i++) {
		const unsigned char *section;
		uint32_t virtual_size;
		uint32_t virtual_address;
		uint32_t raw_size;
		uint32_t raw_pointer;
		uint32_t copy;

		section = file + section_table + 40 * i;
		virtual_size = get32(section + 8);
		virtual_address = get32(section + 12);
		raw_size = get32(section + 16);
		raw_pointer = get32(section + 20);
		copy = raw_size < virtual_size ? raw_size : virtual_size;
		if ((uint64_t)virtual_address + virtual_size > image_size) {
			fprintf(stderr, "efi-run: a section is outside the image\n");
			return NULL;
		}
		if (copy != 0) {
			if ((uint64_t)raw_pointer + copy > file_size) {
				fprintf(stderr, "efi-run: a section is outside the file\n");
				return NULL;
			}
			memcpy(mapped + virtual_address, file + raw_pointer, copy);
		}
	}

	/* The base relocations: the data directory number 5, in blocks of one page. */
	delta = (uint64_t)(uintptr_t)mapped - image_origin;
	reloc_rva = get32(file + optional + 112 + 5 * 8);
	reloc_size = get32(file + optional + 112 + 5 * 8 + 4);
	block = 0;
	while (block + 8 <= reloc_size) {
		uint32_t page;
		uint32_t block_size;
		uint32_t entry;

		page = get32(mapped + reloc_rva + block);
		block_size = get32(mapped + reloc_rva + block + 4);
		if (block_size < 8 || block + block_size > reloc_size || (block_size & 3) != 0) {
			fprintf(stderr, "efi-run: bad relocation block\n");
			return NULL;
		}
		for (entry = 8; entry < block_size; entry += 2) {
			uint16_t item;
			uint32_t where;

			item = get16(mapped + reloc_rva + block + entry);
			where = page + (item & 0xfff);
			if ((item >> 12) == 0) {
				continue;
			}
			if ((item >> 12) != 10) {
				fprintf(stderr, "efi-run: relocation type %u\n", (unsigned)(item >> 12));
				return NULL;
			}
			if ((uint64_t)where + 8 > image_size) {
				fprintf(stderr, "efi-run: relocation outside the image\n");
				return NULL;
			}
			{
				uint64_t value;

				value = get64(mapped + where);
				value += delta;
				memcpy(mapped + where, &value, 8);
			}
		}
		block += block_size;
	}

	/* The protections: the headers read only, each section as its flags say. */
	if (mprotect(mapped, 0x1000, PROT_READ) != 0) {
		fprintf(stderr, "efi-run: mprotect of the headers\n");
		return NULL;
	}
	for (i = 0; i < section_count; i++) {
		const unsigned char *section;
		uint32_t flags;
		uint32_t virtual_size;
		uint32_t virtual_address;
		int protection;
		size_t length;

		section = file + section_table + 40 * i;
		virtual_size = get32(section + 8);
		virtual_address = get32(section + 12);
		flags = get32(section + 36);
		protection = PROT_READ;
		if ((flags & 0x80000000U) != 0) {
			protection |= PROT_WRITE;
		}
		if ((flags & 0x20000000U) != 0) {
			protection |= PROT_EXEC;
		}
		if ((flags & 0x80000000U) != 0 && (flags & 0x20000000U) != 0) {
			fprintf(stderr, "efi-run: a section is writable and executable\n");
			return NULL;
		}
		length = (virtual_size + 0xfff) & ~(size_t)0xfff;
		if (mprotect(mapped + virtual_address, length, protection) != 0) {
			fprintf(stderr, "efi-run: mprotect of a section\n");
			return NULL;
		}
	}

	return mapped + entry_rva;
}

/*
 * Checks one entry of the service log: the service it calls and, for the
 * words after it, the values the caller's registers and stack held.
 */
static void check_entry(unsigned n, uint64_t service)
{
	const uint64_t *entry;

	entry = efi_log + (size_t)n * LOG_WORDS;
	check(entry[0] == service, "the service of the call is the expected one");

	/* The stack pointer at the entry of a function: 16-byte aligned plus the return address. */
	check((entry[7] & 15) == 8, "the stack is aligned to 16 bytes at the call");
}

/* Runs the application once, from a new mapping, and checks it. */
static void run_once(const unsigned char *file, size_t file_size)
{
	unsigned char *entry;
	unsigned char *pool_memory;
	const unsigned char *previous_base;
	uint64_t system_table[16];
	uint64_t console_table[10];
	uint64_t boot_services[48];
	uint64_t out[2];
	uint64_t pool_address;
	const uint64_t *log;
	const unsigned char *text;
	uint64_t string_pointer;
	static const unsigned char block_io_guid[16] = {
		0x21, 0x5b, 0x4e, 0x96, 0x59, 0x64, 0xd2, 0x11,
		0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b
	};
	static const unsigned char loaded_image_guid[16] = {
		0xa1, 0x31, 0x1b, 0x5b, 0x62, 0x95, 0xd2, 0x11,
		0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b
	};
	static const unsigned char hello[] = { 'H', 0, 'e', 0, 'l', 0, 'l', 0, 'o', 0, ',', 0, ' ', 0, 'U', 0, 'E', 0, 'F', 0, 'I', 0, 0, 0 };
	static const unsigned char second[] = { 's', 0, 'e', 0, 'c', 0, 'o', 0, 'n', 0, 'd', 0, ' ', 0, 'l', 0, 'i', 0, 'n', 0, 'e', 0, 0, 0 };

	pool_memory = (unsigned char *)pool_words;
	previous_base = image_base;
	entry = load_image(file, file_size);
	if (entry == NULL) {
		check(0, "the image loads");
		return;
	}
	check(1, "the image loads");
	check(image_base != previous_base, "each run has its own mapping");

	/* The console: Reset at byte 0 and OutputString at byte 8 (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL). */
	memset(console_table, 0, sizeof(console_table));
	console_table[1] = (uint64_t)(uintptr_t)efi_service_output_string;

	/* The boot services: AllocatePool at byte 64, Stall 248, OpenProtocol 280, LocateProtocol 320. */
	memset(boot_services, 0, sizeof(boot_services));
	boot_services[8] = (uint64_t)(uintptr_t)efi_service_allocate_pool;
	boot_services[31] = (uint64_t)(uintptr_t)efi_service_stall;
	boot_services[35] = (uint64_t)(uintptr_t)efi_service_open_protocol;
	boot_services[40] = (uint64_t)(uintptr_t)efi_service_locate_protocol;

	/* The block I/O protocol: ReadBlocks at byte 24. */
	memset(block_io_table, 0, sizeof(block_io_table));
	memset(block_media, 0, sizeof(block_media));
	block_io_table[1] = (uint64_t)(uintptr_t)block_media;
	block_io_table[3] = (uint64_t)(uintptr_t)efi_service_read_blocks;

	/* The system table: ConOut at byte 64 and BootServices at byte 96. */
	memset(system_table, 0, sizeof(system_table));
	system_table[0] = 0x5453595320494249ULL;
	system_table[8] = (uint64_t)(uintptr_t)console_table;
	system_table[12] = (uint64_t)(uintptr_t)boot_services;

	/* What the services answer, and what they hand out. */
	memset(efi_log, 0, sizeof(efi_log));
	efi_log_count = 0;
	memset(efi_result, 0, sizeof(efi_result));
	efi_result[SERVICE_OPEN_PROTOCOL] = STATUS_NOT_FOUND;
	memset(pool_words, 0, sizeof(pool_words));
	efi_pool_pointer = (uint64_t)(uintptr_t)pool_words;
	efi_block_io_pointer = (uint64_t)(uintptr_t)block_io_table;
	pool_address = efi_pool_pointer;

	/* Runs the application. */
	out[0] = 0;
	out[1] = 0xFFFFFFFFULL;
	efi_tramp(entry, IMAGE_HANDLE_VALUE, system_table, out);

	/* The status the application returns is OpenProtocol's, which is "not found". */
	check(out[0] == STATUS_NOT_FOUND, "the entry returns the status of the last service");

	/* No register the callee keeps was changed, and the stack came back. */
	check(out[1] == 0, "rbx, rsi, rdi, r12 to r15, xmm6 to xmm15 and rsp are kept");

	/* Nine service calls, in the order of the application's source. */
	check(efi_log_count == 9, "nine service calls were made");
	if (efi_log_count != 9) {
		return;
	}
	log = efi_log;

	/* Call 0: OutputString(console, "Hello, UEFI"). */
	check_entry(0, SERVICE_OUTPUT_STRING);
	check(log[0 * LOG_WORDS + 1] == (uint64_t)(uintptr_t)console_table, "OutputString gets the console");
	string_pointer = log[0 * LOG_WORDS + 2];
	check(in_image(string_pointer, sizeof(hello)), "the first string is in the image");
	if (in_image(string_pointer, sizeof(hello))) {
		text = (const unsigned char *)(uintptr_t)string_pointer;
		check(memcmp(text, hello, sizeof(hello)) == 0, "the first string is Hello, UEFI in 16-bit characters");
	}

	/* Call 1: OutputString(console, "second line"). */
	check_entry(1, SERVICE_OUTPUT_STRING);
	check(log[1 * LOG_WORDS + 1] == (uint64_t)(uintptr_t)console_table, "OutputString gets the console again");
	string_pointer = log[1 * LOG_WORDS + 2];
	check(in_image(string_pointer, sizeof(second)), "the second string is in the image");
	if (in_image(string_pointer, sizeof(second))) {
		text = (const unsigned char *)(uintptr_t)string_pointer;
		check(memcmp(text, second, sizeof(second)) == 0, "the second string is second line in 16-bit characters");
	}

	/* Call 2: AllocatePool(EfiLoaderData = 2, 512, a variable of the application's stack). */
	check_entry(2, SERVICE_ALLOCATE_POOL);
	check(log[2 * LOG_WORDS + 1] == 2, "AllocatePool asks for the loader data type");
	check(log[2 * LOG_WORDS + 2] == 512, "AllocatePool asks for 512 bytes");
	check(log[2 * LOG_WORDS + 3] != 0 && !in_image(log[2 * LOG_WORDS + 3], 8), "AllocatePool gets a pointer to a stack variable");

	/* Call 3: LocateProtocol(the block I/O identifier, 0, a stack variable). */
	check_entry(3, SERVICE_LOCATE_PROTOCOL);
	check(in_image(log[3 * LOG_WORDS + 1], 16), "the block I/O identifier is in the image");
	if (in_image(log[3 * LOG_WORDS + 1], 16)) {
		text = (const unsigned char *)(uintptr_t)log[3 * LOG_WORDS + 1];
		check(memcmp(text, block_io_guid, 16) == 0, "the identifier is the block I/O protocol's");
	}
	check(log[3 * LOG_WORDS + 2] == 0, "LocateProtocol gets no registration");
	check(log[3 * LOG_WORDS + 3] != 0, "LocateProtocol gets a pointer for the answer");

	/* Call 4: ReadBlocks(block I/O, 7, 0x1122334455, 512, the pool): five arguments. */
	check_entry(4, SERVICE_READ_BLOCKS);
	check(log[4 * LOG_WORDS + 1] == (uint64_t)(uintptr_t)block_io_table, "ReadBlocks gets the block I/O protocol");
	check((log[4 * LOG_WORDS + 2] & 0xFFFFFFFFULL) == 7, "ReadBlocks gets the media id 7");
	check(log[4 * LOG_WORDS + 3] == 0x1122334455ULL, "ReadBlocks gets the block 0x1122334455");
	check(log[4 * LOG_WORDS + 4] == 512, "ReadBlocks gets the size 512");
	check(log[4 * LOG_WORDS + 5] == pool_address, "ReadBlocks gets the pool as its fifth argument, on the stack");

	/* Calls 5 to 7: Stall(210), Stall(54321) and Stall(90). */
	check_entry(5, SERVICE_STALL);
	check(log[5 * LOG_WORDS + 1] == 210, "Stall gets the sum 1 to 20, which is 210");
	check_entry(6, SERVICE_STALL);
	check(log[6 * LOG_WORDS + 1] == 54321, "the function of five arguments gives 1 + 20 + 300 + 4000 + 50000");
	check_entry(7, SERVICE_STALL);
	check(log[7 * LOG_WORDS + 1] == 90, "the other function gives 100 - 1 - 2 - 3 - 4");

	/* Call 8: OpenProtocol(image, loaded image identifier, a stack variable, image, 0x77, 0x20): six arguments. */
	check_entry(8, SERVICE_OPEN_PROTOCOL);
	check(log[8 * LOG_WORDS + 1] == IMAGE_HANDLE_VALUE, "OpenProtocol gets the image handle");
	check(in_image(log[8 * LOG_WORDS + 2], 16), "the loaded image identifier is in the image");
	if (in_image(log[8 * LOG_WORDS + 2], 16)) {
		text = (const unsigned char *)(uintptr_t)log[8 * LOG_WORDS + 2];
		check(memcmp(text, loaded_image_guid, 16) == 0, "the identifier is the loaded image protocol's");
	}
	check(log[8 * LOG_WORDS + 3] != 0, "OpenProtocol gets a pointer for the interface");
	check(log[8 * LOG_WORDS + 4] == IMAGE_HANDLE_VALUE, "OpenProtocol gets the agent handle");
	check(log[8 * LOG_WORDS + 5] == 0x77, "OpenProtocol gets the controller handle 0x77 as the fifth argument");
	/* A 32-bit argument has an undefined upper half in its slot. */
	check((log[8 * LOG_WORDS + 6] & 0xFFFFFFFFULL) == 0x20, "OpenProtocol gets the attributes 0x20 as the sixth argument");

	/* What the application and the read service wrote into the pool. */
	check(get64(pool_memory) == POOL_PATTERN, "the application wrote its pattern into the pool");
	check(get64(pool_memory + 16) == READ_PATTERN, "the read service's pattern reached the pool");
}

int main(int argc, char **argv)
{
	unsigned char *file;
	size_t file_size;
	int round;

	if (argc != 2) {
		fprintf(stderr, "usage: efi-run IMAGE.efi\n");
		return 2;
	}
	file = read_file(argv[1], &file_size);
	if (file == NULL) {
		printf("efi-run: FAIL (cannot read %s)\n", argv[1]);
		return 1;
	}

	/* The image is mapped twice, at two addresses, and run from each. */
	for (round = 0; round < 2; round++) {
		run_once(file, file_size);
	}

	free(file);
	if (check_failed != 0) {
		printf("efi-run: FAIL (%d of %d checks failed)\n", check_failed, check_count);
		return 1;
	}
	printf("efi-run: PASS (%d checks)\n", check_count);
	return 0;
}
