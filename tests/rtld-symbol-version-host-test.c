/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host program that asks the run-time loader's own code which definition a
 * reference binds to.  tests/rtld-symbol-version-host-test.sh builds it, links
 * the objects it reads, and holds the expected values.
 *
 *   rtld-symbol-version ref OBJECT SYMBOL[@VERSION] MAIN [LIBRARY...] [+ OPENED...]
 *   rtld-symbol-version sym OBJECT SYMBOL[@VERSION] MAIN [LIBRARY...] [+ OPENED...]
 *
 * MAIN and the libraries are x86_64 ELF files in the order the loader would
 * hold them; those after a "+" stand for objects opened later with dlopen().
 * OBJECT is the number of one of them, from 0 for MAIN.  "ref" binds the
 * reference that OBJECT makes with a dynamic relocation, and "sym" asks OBJECT
 * for a symbol like dlsym() or dlvsym().  The definition is a 32-bit integer,
 * and its value is printed; a thread-local one is read from the initial image
 * of its module.  "none" is printed when nothing is found, and "local" when
 * the linker left no relocation for the name.
 *
 * The loader's source is included, so its static functions run unchanged.  Its
 * system calls end in rtld_syscall6() below: only the anonymous pages the
 * loader keeps records in, the diagnostics and the exit of a fatal error are
 * carried out.
 */

#include "src/rtld/rtld.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most objects one run holds. */
#define TEST_OBJECTS_MAX	8

/* The largest file the test reads. */
#define TEST_FILE_MAX		(256U * 1024U)

/* The objects of the command line, in their order. */
static struct rtld_object *test_objects[TEST_OBJECTS_MAX];

/* How many of test_objects are filled. */
static int test_object_count;

/* Holds one file while its segments are copied. */
static unsigned char test_file[TEST_FILE_MAX];

/* The pages the loader's mmap() hands out, for the records it keeps. */
static unsigned char test_pages[4U * RTLD_PAGE_SIZE] __attribute__((aligned(RTLD_PAGE_SIZE)));
static size_t test_pages_used;

static void test_load(const char *path, int opened);
static void test_print_reference(struct rtld_object *object, const char *name, const char *version);
static int test_reference_is(struct rtld_object *object, uint32_t index, const char *name, const char *version);
static void test_print_tls(struct rtld_object *object, uint32_t index);

/*
 * Stands in for the assembly part of the loader; no test calls a descriptor.
 */
uintptr_t
d_tlsdesc_resolver(
	void)
{
	return 0;
}

/*
 * Carries out the system calls a symbol lookup and a fatal error of the loader
 * make.
 */
intptr_t
rtld_syscall6(
	uint32_t number,
	uintptr_t a0,
	uintptr_t a1,
	uintptr_t a2,
	uintptr_t a3,
	uintptr_t a4,
	uintptr_t a5)
{
	unsigned char *pages;

	(void)a3;
	(void)a4;
	(void)a5;

	/* Anonymous pages for the loader's records, which it never returns. */
	if (number == KERN_SYS_mmap && a1 <= sizeof(test_pages) - test_pages_used) {
		pages = test_pages + test_pages_used;
		test_pages_used += (size_t)a1;
		return (intptr_t)pages;
	}

	/* The text of the error, or the end of the process. */
	if (number == KERN_SYS_write)
		return (intptr_t)write((int)a0, (const void *)a1, (size_t)a2);
	if (number == KERN_SYS_exit)
		_exit((int)a0);

	/* No other system call belongs to a symbol lookup. */
	printf("unexpected system call %u\n", (unsigned)number);
	exit(2);
}

/*
 * Loads the objects of the command line and answers its one question.
 */
int
main(
	int argc,
	char **argv)
{
	struct rtld_symbol_name wanted;
	struct rtld_object *object;
	Elf_Sym *symbol;
	char *name;
	char *version;
	int number;
	int opened;
	int i;

	/* The four arguments every question has. */
	if (argc < 5) {
		fputs("usage: rtld-symbol-version ref|sym OBJECT SYMBOL[@VERSION] MAIN [LIBRARY...] [+ OPENED...]\n", stderr);
		return 2;
	}

	/* The program takes the first slot and the loader the second, as at a start. */
	test_load(argv[4], 0);
	main_object = test_objects[0];
	interpreter_object = new_object("ld.so");

	/* The libraries follow; what comes after the sign is opened later. */
	opened = 0;
	for (i = 5; i < argc; i++) {
		if (strcmp(argv[i], "+") == 0)
			opened = 1;
		else
			test_load(argv[i], opened);
	}

	/* Splits the version from the name. */
	name = argv[3];
	version = strchr(name, '@');
	if (version != NULL) {
		*version = '\0';
		version++;
	}

	/* The object the question is about. */
	number = atoi(argv[2]);
	if (number < 0 || number >= test_object_count) {
		fputs("no such object\n", stderr);
		return 2;
	}
	object = test_objects[number];

	/*
	 * An object dlopen() brought in binds its references in the global scope
	 * and then in the group it was opened with, as during its relocation.
	 */
	if (!object->global) {
		lookup_group(object);
		relocation_group = object;
	}

	/* A reference is bound as a relocation binds it. */
	if (strcmp(argv[1], "ref") == 0) {
		test_print_reference(object, name, version);
		return 0;
	}

	/* A request searches the one object, with the version as it was given. */
	wanted.name = name;
	wanted.hashed = 0;
	wanted.unversioned = NULL;
	symbol = lookup_for_request(object, &wanted, version);
	if (symbol == NULL)
		puts("none");
	else
		printf("%d\n", *(const int *)symbol_value(object, symbol));

	/* Succeeded: the answer is printed. */
	return 0;
}

/*
 * Copies the segments of a file to memory and reads its dynamic section.
 *
 * The object joins the global scope as one the loader holds at the start of the
 * program does, or stays out of it like one dlopen() brings in later.
 */
static void
test_load(
	const char *path,
	int opened)
{
	struct rtld_object *object;
	Elf_Ehdr *header;
	Elf_Phdr *phdr;
	unsigned char *image;
	size_t span;
	ssize_t length;
	int fd;
	int i;

	/* Refuses more objects than the table holds. */
	if (test_object_count == TEST_OBJECTS_MAX) {
		fputs("too many objects\n", stderr);
		exit(2);
	}

	/* Reads the file whole. */
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "cannot open %s\n", path);
		exit(2);
	}
	length = read(fd, test_file, sizeof(test_file));
	close(fd);
	if (length < (ssize_t)sizeof(Elf_Ehdr) || (size_t)length == sizeof(test_file)) {
		fprintf(stderr, "cannot read %s\n", path);
		exit(2);
	}

	/* The memory from address 0 to the end of the last segment. */
	header = (Elf_Ehdr *)test_file;
	phdr = (Elf_Phdr *)(test_file + header->e_phoff);
	span = 0;
	for (i = 0; i < header->e_phnum; i++) {
		if (phdr[i].p_type == PT_LOAD && phdr[i].p_vaddr + phdr[i].p_memsz > span)
			span = (size_t)(phdr[i].p_vaddr + phdr[i].p_memsz);
	}

	/* Allocates it zeroed, which is what follows the file's part of a segment. */
	image = calloc(1, span);
	if (image == NULL) {
		fputs("out of memory\n", stderr);
		exit(2);
	}

	/* Copies each segment to its address. */
	for (i = 0; i < header->e_phnum; i++) {
		if (phdr[i].p_type == PT_LOAD)
			memcpy(image + phdr[i].p_vaddr, test_file + phdr[i].p_offset, (size_t)phdr[i].p_filesz);
	}

	/* Registers the object as the loader does after it has mapped one. */
	object = new_object(path);
	object->base = (uintptr_t)image;
	object->phnum = header->e_phnum;
	object->phdr = calloc(header->e_phnum, sizeof(*phdr));
	if (object->phdr == NULL) {
		fputs("out of memory\n", stderr);
		exit(2);
	}
	memcpy(object->phdr, phdr, header->e_phnum * sizeof(*phdr));

	/* Reads the tables the lookup uses. */
	parse_dynamic(object);
	if (!opened)
		global_scope_add(object);
	test_objects[test_object_count] = object;
	test_object_count++;
}

/* Binds the first reference an object makes to a name and prints the value it reaches. */
static void
test_print_reference(
	struct rtld_object *object,
	const char *name,
	const char *version)
{
	const Elf_Rela *table;
	uintptr_t address;
	uint32_t index;
	size_t count;
	size_t i;
	int part;

	/* Looks through the data relocations and then the PLT's. */
	for (part = 0; part < 2; part++) {
		table = object->rela;
		count = object->rela_count;
		if (part == 1) {
			table = object->jmprel;
			count = object->jmprel_size / sizeof(Elf_Rela);
		}

		/* Stops at the first one that names the symbol. */
		for (i = 0; i < count; i++) {
			index = (uint32_t)ELF_R_SYM(table[i].r_info);
			if (!test_reference_is(object, index, name, version))
				continue;

			/* A thread-local symbol is bound by a function of its own. */
			if (ELF_ST_TYPE(object->symtab[index].st_info) == STT_TLS) {
				test_print_tls(object, index);
				return;
			}

			/* A weak reference may be left without an address. */
			address = resolve_relocation_symbol(object, index);
			if (address == 0)
				puts("none");
			else
				printf("%d\n", *(const int *)address);

			return;
		}
	}

	/* The linker bound the name itself and left no relocation. */
	puts("local");
}

/* Tells whether a relocation's symbol has the name, and the version when one is given. */
static int
test_reference_is(
	struct rtld_object *object,
	uint32_t index,
	const char *name,
	const char *version)
{
	const char *carried;

	/* A relocation without a symbol, or of another name. */
	if (index == 0)
		return 0;
	if (strcmp(object->strtab + object->symtab[index].st_name, name) != 0)
		return 0;
	if (version == NULL)
		return 1;

	/* The version the reference carries. */
	carried = relocation_version_name(object, index);
	if (carried == NULL)
		return 0;
	if (strcmp(carried, version) != 0)
		return 0;

	/* Both agree. */
	return 1;
}

/* Binds a thread-local reference and prints the value in the initial image of its module. */
static void
test_print_tls(
	struct rtld_object *object,
	uint32_t index)
{
	struct rtld_object *owner;
	const Elf_Sym *symbol;
	unsigned i;

	/* A weak reference may be left without a module. */
	owner = NULL;
	symbol = resolve_tls_symbol(object, index, &owner);
	if (symbol == NULL) {
		puts("none");
		return;
	}

	/* The value lies at the symbol's offset in the module's image. */
	for (i = 0; i < owner->phnum; i++) {
		if (owner->phdr[i].p_type == PT_TLS) {
			printf("%d\n", *(const int *)(owner->base + owner->phdr[i].p_vaddr + symbol->st_value));
			return;
		}
	}

	/* A symbol that is not thread-local would be a wrong answer. */
	puts("no thread-local image");
}
