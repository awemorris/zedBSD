/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ld program: the traditional linker options, -l and -L searches,
 * one link, and the version (-v, --version).  Exit status: 0, 1 for a link error, 2 for a usage error.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

/* The directory the linker searches after the ones named with -L; a build for another system layout names another. */
#ifndef LD_DEFAULT_LIBRARY_DIRECTORY
#define LD_DEFAULT_LIBRARY_DIRECTORY	"/usr/lib"
#endif

/* The bytes of an ELF file up to the end of e_type, which has the same place in both classes. */
#define LD_ELF_TYPE_OFFSET	16U
#define LD_ELF_TYPE_END		18U

static int parse_arguments(int argc, char **argv, struct lk_options *options, struct zc_vec *inputs, struct zc_vec *library_dirs, struct zc_diag *diag);
static int find_library(const struct zc_vec *library_dirs, const char *name, int static_only, char **path);
static int has_shared_operand(const struct zc_vec *inputs);
static int is_shared_object(const char *path);
static const struct zc_target *target_from_emulation(const char *emulation);
static void usage(void);
static int is_kind_word(const char *word);
static int is_state_kept(const struct zc_vec *inputs);

/*
 * Links the inputs named on the command line.
 */
int
main(
	int argc,
	char **argv)
{
	struct zc_diag diag;
	struct lk_options options;
	struct zc_vec inputs;
	struct zc_vec library_dirs;
	const struct zc_target *target;
	const struct zc_target *input_target;
	const struct lk_input *input;
	const char *word;
	size_t index;
	int status;
	int explicit_target;
	int identity;

	/* Diagnostics go to the standard error under the program's name. */
	zc_diag_init(&diag, "ld", stderr);

	/* Without any word there is nothing to link. */
	if (argc < 2) {
		usage();
		return 2;
	}

	/* The target comes from the words --target= and -m, else from the first input (below), else the CPU this tool runs on; it decides the defaults of the other options.  The word --version is looked for on the way. */
	target = NULL;
	identity = 0;
	for (index = 1; (int)index < argc; index++) {
		word = argv[index];
		if (strcmp(word, "--version") == 0) {
			identity = 1;
		} else if (strncmp(word, "--target=", 9) == 0) {
			target = zc_target_find(word + 9);
			if (target == NULL) {
				zc_error(&diag, NULL, "unknown target `%s'", word + 9);
				return 2;
			}
		} else if (strcmp(word, "-m") == 0 && (int)index + 1 < argc) {
			target = target_from_emulation(argv[index + 1]);
			if (target == NULL) {
				zc_error(&diag, NULL, "unknown emulation `%s'", argv[index + 1]);
				return 2;
			}
		} else if (strncmp(word, "-m", 2) == 0 && word[2] != '\0') {
			target = target_from_emulation(word + 2);
			if (target == NULL) {
				zc_error(&diag, NULL, "unknown emulation `%s'", word + 2);
				return 2;
			}
		}
	}
	explicit_target = target != NULL;
	if (target == NULL)
		target = zc_target_default();

	/* --version prints and stops, whatever else the line holds, even when no target is known. */
	if (identity != 0) {
		zc_print_identity(stdout, zc_path_basename(argv[0]), target);
		return 0;
	}
	if (target == NULL) {
		zc_error(&diag, NULL, "no default target; use --target");
		return 2;
	}

	/* Reads the words into options and inputs. */
	lk_options_init(&options, target);
	zc_vec_init(&inputs, sizeof(struct lk_input));
	zc_vec_init(&library_dirs, sizeof(const char *));
	status = parse_arguments(argc, argv, &options, &inputs, &library_dirs, &diag);
	if (status == 0 && inputs.count == 0 && options.verbose == 0) {
		usage();
		status = 2;
	}

	/* Without --target or -m the first input that names a CPU chooses the target, and the loader it names unless --dynamic-linker gave one. */
	if (status == 0 && explicit_target == 0) {
		input_target = lk_inputs_target(inputs.items, inputs.count);
		if (input_target != NULL && input_target != target) {
			if (options.interpreter == target->dynamic_linker)
				options.interpreter = input_target->dynamic_linker;
			options.target = input_target;
		}
	}

	/* The version line comes before the link; without an input it is all that -v does. */
	if (status != 2 && options.verbose != 0)
		zc_print_version_line(stdout, zc_path_basename(argv[0]), options.target);

	/* Links; the exit status says whether it worked. */
	if (status == 0 && inputs.count != 0) {
		status = lk_link(&options, inputs.items, inputs.count, &diag);
		if (status != 0)
			status = 1;
	}

	/* Frees the file names the library search made. */
	for (index = 0; index < inputs.count; index++) {
		input = zc_vec_at(&inputs, index);
		if (input->name != NULL)
			free((void *)input->path);
	}
	zc_vec_free(&inputs);
	zc_vec_free(&library_dirs);
	lk_options_free(&options);

	/* Succeeded when the link did: 0, 1 for a link error, 2 for a usage error. */
	return status;
}

/* Reads the ld program's options and operands; 0, or 2 for a usage error. */
static int
parse_arguments(
	int argc,
	char **argv,
	struct lk_options *options,
	struct zc_vec *inputs,
	struct zc_vec *library_dirs,
	struct zc_diag *diag)
{
	struct lk_input *input;
	const char **slot;
	const char *word;
	const char *name;
	char *path;
	size_t position;
	int static_link;
	int relocatable;
	int kind_named;
	int archives_only;
	int shared_allowed;
	int status;
	int failed;

	/* The directories named with -L apply to every -l, wherever they stand, and the kind of output decides whether shared objects are looked for, so both are read first. */
	static_link = 0;
	relocatable = 0;
	kind_named = 0;
	for (position = 1; (int)position < argc; position++) {
		word = argv[position];
		if (strcmp(word, "-L") == 0 && (int)position + 1 < argc) {
			slot = zc_vec_push(library_dirs);
			*slot = argv[position + 1];
			position++;
		} else if (strncmp(word, "-L", 2) == 0 && word[2] != '\0') {
			slot = zc_vec_push(library_dirs);
			*slot = word + 2;
		} else if (strcmp(word, "-static") == 0) {
			options->kind = LK_OUTPUT_EXEC;
			kind_named = 1;
			static_link = 1;
		} else if (strcmp(word, "-shared") == 0) {
			options->kind = LK_OUTPUT_SHARED;
			kind_named = 1;
			static_link = 0;
		} else if (strcmp(word, "-pie") == 0) {
			options->kind = LK_OUTPUT_PIE;
			kind_named = 1;
			static_link = 0;
		} else if (strcmp(word, "-r") == 0 || strcmp(word, "--relocatable") == 0) {
			relocatable = 1;
			kind_named = 1;
		}
	}

	/* A relocatable output wins over the other kinds and cannot hold a shared object, so its libraries are archives only. */
	if (relocatable != 0)
		static_link = 1;

	/* Takes the words in order: operands and libraries become inputs in that order. */
	failed = 0;
	shared_allowed = 0;
	position = 1;
	while ((int)position < argc) {
		word = argv[position];

		/* Words already read above, and the ones that only the target choice used. */
		if (is_kind_word(word) != 0) {
			/* Where -static would have to go for the libraries after it alone, it is refused rather than taken for the whole output. */
			if (strcmp(word, "-static") == 0) {
				status = is_state_kept(inputs);
				if (status != 0) {
					zc_error(diag, NULL, "option %s after --push-state is not supported: it chooses the kind of the whole output", word);
					return 2;
				}
			}
			position++;
			continue;
		}
		if (strcmp(word, "-L") == 0 || strcmp(word, "-m") == 0) {
			if ((int)position + 1 >= argc) {
				zc_error(diag, NULL, "option %s needs a value", word);
				return 2;
			}
			position += 2;
			continue;
		}
		if ((strncmp(word, "-L", 2) == 0 || strncmp(word, "-m", 2) == 0) && word[2] != '\0') {
			position++;
			continue;
		}
		if (strncmp(word, "--target=", 9) == 0) {
			position++;
			continue;
		}

		/* The output file name. */
		if (strcmp(word, "-o") == 0) {
			if ((int)position + 1 >= argc) {
				zc_error(diag, NULL, "option -o needs a file name");
				return 2;
			}
			options->output = argv[position + 1];
			position += 2;
			continue;
		}

		/* The entry symbol. */
		if (strcmp(word, "-e") == 0) {
			if ((int)position + 1 >= argc) {
				zc_error(diag, NULL, "option -e needs a symbol name");
				return 2;
			}
			options->entry = argv[position + 1];
			position += 2;
			continue;
		}

		/* No symbol table. */
		if (strcmp(word, "-s") == 0) {
			options->strip = 1;
			position++;
			continue;
		}

		/* A library: -l name, -lname, or -l:file. */
		if (strncmp(word, "-l", 2) == 0) {
			if (word[2] != '\0') {
				name = word + 2;
				position++;
			} else if ((int)position + 1 < argc) {
				name = argv[position + 1];
				position += 2;
			} else {
				zc_error(diag, NULL, "option -l needs a library name");
				return 2;
			}
			archives_only = lk_inputs_archives_only(inputs);
			if (archives_only == 0)
				shared_allowed = 1;
			if (static_link != 0)
				archives_only = 1;
			status = find_library(library_dirs, name, archives_only, &path);
			if (status != 0) {
				zc_error(diag, NULL, "cannot find -l%s", name);
				failed = 1;
				continue;
			}
			input = zc_vec_push(inputs);
			input->path = path;
			input->name = path;
			continue;
		}

		/* Any other word starting with a dash is one of the linker's own options. */
		if (word[0] == '-' && word[1] != '\0') {
			status = lk_options_parse_word(options, inputs, argv, (size_t)argc, &position, diag);
			if (status != 0)
				return 2;
			continue;
		}

		/* An operand is an input file. */
		input = zc_vec_push(inputs);
		input->path = word;
		position++;
	}

	/* When no word names the kind, and -Bstatic held for every library and shared object to the end of the line, the program needs no loader. */
	archives_only = lk_inputs_archives_only(inputs);
	if (kind_named == 0 && shared_allowed == 0 && archives_only != 0) {
		shared_allowed = has_shared_operand(inputs);
		if (shared_allowed == 0)
			options->kind = LK_OUTPUT_EXEC;
	}

	/* A library that was not found is a link failure, not a usage error: the link is not attempted. */
	if (failed != 0)
		return 1;

	/* Succeeded: the options and the inputs are read. */
	return 0;
}

/* Finds -lname (libname.so, then libname.a) or -l:file in the -L directories, then /usr/lib; 0 with a malloc'd path, or -1. */
static int
find_library(
	const struct zc_vec *library_dirs,
	const char *name,
	int static_only,
	char **path)
{
	const char *directory;
	char *file_name;
	char *candidate;
	size_t length;
	size_t index;
	int round;

	/* Each directory in turn: the -L ones in the order given, then the default. */
	for (index = 0; index <= library_dirs->count; index++) {
		if (index < library_dirs->count)
			directory = *(const char **)zc_vec_at(library_dirs, index);
		else
			directory = LD_DEFAULT_LIBRARY_DIRECTORY;

		/* A name that starts with a colon is a file name as it is. */
		if (name[0] == ':') {
			candidate = zc_path_join(directory, name + 1);
			if (zc_file_exists(candidate) != 0) {
				*path = candidate;
				return 0;
			}
			free(candidate);
			continue;
		}

		/* The shared object, unless the output takes archives only, then the archive. */
		length = strlen(name) + 8U;
		file_name = zc_xmalloc(length);
		for (round = 0; round < 2; round++) {
			if (round == 0 && static_only != 0)
				continue;
			sprintf(file_name, "lib%s.%s", name, round == 0 ? "so" : "a");
			candidate = zc_path_join(directory, file_name);
			if (zc_file_exists(candidate) != 0) {
				free(file_name);
				*path = candidate;
				return 0;
			}
			free(candidate);
		}
		free(file_name);
	}

	/* Nowhere to be found. */
	return -1;
}

/* Tells whether a shared object is among the inputs at a place where one is allowed: 1 or 0. */
static int
has_shared_operand(
	const struct zc_vec *inputs)
{
	const struct lk_input *input;
	struct zc_vec before;
	size_t index;
	int archives_only;
	int shared;

	/* Each file, under the words that stand before it. */
	before = *inputs;
	for (index = 0; index < inputs->count; index++) {
		input = zc_vec_at(inputs, index);
		if (input->path == NULL)
			continue;
		before.count = index;
		archives_only = lk_inputs_archives_only(&before);
		if (archives_only != 0)
			continue;
		shared = is_shared_object(input->path);
		if (shared != 0)
			return 1;
	}

	/* None. */
	return 0;
}

/* Tells whether a file is a shared object: 1 or 0 (also for one that cannot be read, which the link reports). */
static int
is_shared_object(
	const char *path)
{
	unsigned char header[LD_ELF_TYPE_END];
	FILE *file;
	uint64_t type;
	size_t length;

	/* Reads the start of the file. */
	file = fopen(path, "rb");
	if (file == NULL)
		return 0;
	length = fread(header, 1, sizeof(header), file);
	fclose(file);
	if (length != sizeof(header))
		return 0;

	/* An ELF file starts with the four magic bytes. */
	if (header[0] != ZC_ELFMAG0 ||
	    header[1] != ZC_ELFMAG1 ||
	    header[2] != ZC_ELFMAG2 ||
	    header[3] != ZC_ELFMAG3)
		return 0;

	/* e_type is in the file's byte order. */
	type = zc_get_endian(header + LD_ELF_TYPE_OFFSET, 2, header[ZC_EI_DATA] == ZC_ELFDATA2MSB);
	if (type != ZC_ET_DYN)
		return 0;

	/* The file is one. */
	return 1;
}

/* Returns the target of an -m emulation name, or NULL. */
static const struct zc_target *
target_from_emulation(
	const char *emulation)
{
	/* The names the traditional linkers use for the CPUs. */
	if (strcmp(emulation, "elf_x86_64") == 0)
		return zc_target_find("x86_64");
	if (strcmp(emulation, "aarch64elf") == 0 || strcmp(emulation, "aarch64linux") == 0)
		return zc_target_find("arm64");
	if (strcmp(emulation, "elf64lriscv") == 0)
		return zc_target_find("riscv64");
	if (strcmp(emulation, "elf_i386") == 0)
		return zc_target_find("i386");
	if (strcmp(emulation, "elf32ppc") == 0)
		return zc_target_find("ppc32");
	if (strcmp(emulation, "elf64ppc") == 0)
		return zc_target_find("ppc64");
	if (strcmp(emulation, "m68kelf") == 0 || strcmp(emulation, "elf32-m68k") == 0)
		return zc_target_find("m68k");

	/* No such emulation. */
	return NULL;
}

/* Prints the ld program's usage. */
static void
usage(void)
{
	/* The command line form. */
	fprintf(stderr, "usage: ld [-o file] [-static | -pie | -shared] [-e entry] [-L dir]... [-soname name | -h name]\n");
	fprintf(stderr, "          [-R dir | -rpath dir]... [-s] [-E] [--dynamic-linker path] [-m emulation] [--target=cpu]\n");
	fprintf(stderr, "          [-z keyword]... [--start-group] [--end-group] file... [-l name | -lname | -l:file]...\n");
	fprintf(stderr, "          [-r] [--whole-archive] [--no-whole-archive] [-Map file] [--export-dynamic-symbol-list file]\n");
	fprintf(stderr, "          [--as-needed] [--no-as-needed] [--push-state] [--pop-state] [-Bstatic] [-Bdynamic]\n");
	fprintf(stderr, "          [--no-undefined] [--fatal-warnings] [-O level] [-v] [--version]\n");
}

/* Tells whether a word only chooses the kind of output (read before the options): 1 or 0. */
static int
is_kind_word(
	const char *word)
{
	/* The words that set the kind of output. */
	if (strcmp(word, "-static") == 0 || strcmp(word, "-shared") == 0 || strcmp(word, "-pie") == 0)
		return 1;

	/* Any other word. */
	return 0;
}

/* Tells whether a --push-state among the inputs has no --pop-state yet: 1 or 0. */
static int
is_state_kept(
	const struct zc_vec *inputs)
{
	const struct lk_input *input;
	size_t depth;
	size_t index;

	/* Each --pop-state ends the last --push-state; one too many is an error of the link. */
	depth = 0;
	for (index = 0; index < inputs->count; index++) {
		input = zc_vec_at(inputs, index);
		if (input->state_push != 0)
			depth++;
		else if (input->state_pop != 0 && depth != 0)
			depth--;
	}
	if (depth != 0)
		return 1;

	/* Every one has ended. */
	return 0;
}
