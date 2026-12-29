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
#include <sys/types.h>
#include <sys/stat.h>

#include "lib/zc.h"
#include "lib/zc_args.h"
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
static int find_library(const struct zc_vec *library_dirs, int standard_directories, const char *name, int static_only, char **path);
static int script_word(const char *word);
static int takes_next_word(const char *word);
static int is_nostdlib_word(const char *word);
static int has_shared_operand(const struct zc_vec *inputs);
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
	struct zc_args args;
	struct lk_options options;
	struct zc_vec inputs;
	struct zc_vec library_dirs;
	const struct zc_target *target;
	const struct zc_target *input_target;
	const struct lk_input *input;
	const char *word;
	char expand_error[256];
	size_t index;
	int status;
	int explicit_target;
	int identity;
	int options_ready;

	/* Diagnostics go to the standard error under the program's name. */
	zc_diag_init(&diag, "ld", stderr);

	/* Expands any @file response files before checking arguments; the parsed options point into the expanded strings until the link finishes. */
	status = zc_args_expand(&args, argc, argv, expand_error, sizeof(expand_error));
	if (status != 0) {
		zc_error(&diag, NULL, "%s", expand_error);
		return 2;
	}
	argc = args.count;
	argv = args.values;
	options_ready = 0;

	/* Without any word there is nothing to link. */
	if (argc < 2) {
		usage();
		status = 2;
		goto finish;
	}

	/* The target comes from the words --target= and -m, else from the first input (below), else the CPU this tool runs on; it decides the defaults of the other options.  The word --version is looked for on the way. */
	target = NULL;
	identity = 0;
	for (index = 1; (int)index < argc; index++) {
		word = argv[index];
		if (strcmp(word, "--version") == 0) {
			identity = 1;
		} else if (strncmp(word, "--target=", 9) == 0) {
			target = zc_target_find_triple(word + 9);
			if (target == NULL) {
				zc_error(&diag, NULL, "unknown target `%s'", word + 9);
				status = 2;
				goto finish;
			}
		} else if (strcmp(word, "-m") == 0 && (int)index + 1 < argc) {
			target = target_from_emulation(argv[index + 1]);
			if (target == NULL) {
				zc_error(&diag, NULL, "unknown emulation `%s'", argv[index + 1]);
				status = 2;
				goto finish;
			}
		} else if (strncmp(word, "-m", 2) == 0 && word[2] != '\0') {
			target = target_from_emulation(word + 2);
			if (target == NULL) {
				zc_error(&diag, NULL, "unknown emulation `%s'", word + 2);
				status = 2;
				goto finish;
			}
		}
	}
	explicit_target = target != NULL;
	if (target == NULL)
		target = zc_target_default();

	/* --version prints and stops, whatever else the line holds, even when no target is known. */
	if (identity != 0) {
		zc_print_identity(stdout, zc_path_basename(argv[0]), target);
		status = 0;
		goto finish;
	}
	if (target == NULL) {
		zc_error(&diag, NULL, "no default target; use --target");
		status = 2;
		goto finish;
	}

	/* Reads the words into options and inputs. */
	lk_options_init(&options, target);
	zc_vec_init(&inputs, sizeof(struct lk_input));
	zc_vec_init(&library_dirs, sizeof(const char *));
	options_ready = 1;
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

finish:
	/* Frees the file names the library search made, the parsed options, and then the expanded arguments. */
	if (options_ready != 0) {
		for (index = 0; index < inputs.count; index++) {
			input = zc_vec_at(&inputs, index);
			if (input->name != NULL)
				free((void *)input->path);
		}
		zc_vec_free(&inputs);
		zc_vec_free(&library_dirs);
		lk_options_free(&options);
	}
	zc_args_free(&args);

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
	int differs;
	int short_name;
	int long_attached;
	int long_alone;
	int script_form;
	int script_named;
	int nostdlib;
	int takes;

	/* The directories named with -L apply to every -l, wherever they stand, and the kind of output decides whether shared objects are looked for, so both are read first. */
	static_link = 0;
	relocatable = 0;
	kind_named = 0;
	script_named = 0;
	for (position = 1; (int)position < argc; position++) {
		word = argv[position];

		/* The long name of -L has its directory after = or, standing alone, is read as -L is. */
		differs = strncmp(word, "--library-path=", 15);
		if (differs == 0) {
			slot = zc_vec_push(library_dirs);
			*slot = word + 15;
			continue;
		}
		differs = strcmp(word, "--library-path");
		if (differs == 0)
			word = "-L";

		/* The word after an option that takes one is its value, whatever it looks like; -L and the script's are read below. */
		takes = takes_next_word(word);
		if (takes != 0) {
			position++;
			continue;
		}

		/* -nostdlib and a linker script change how every -l is looked for; the option reader checks their words in the second pass. */
		nostdlib = is_nostdlib_word(word);
		if (nostdlib != 0) {
			options->no_standard_directories = 1;
			continue;
		}
		script_form = script_word(word);
		if (script_form != 0) {
			script_named = 1;
			if (script_form == 2)
				position++;
			continue;
		}

		/* A directory of -L, or a word that chooses the kind of output. */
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

	/* A linker script lays out a static executable, unless a word names another kind, which the link then refuses. */
	if (script_named != 0 && kind_named == 0) {
		options->kind = LK_OUTPUT_EXEC;
		kind_named = 1;
		static_link = 1;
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

		/* The long name of -L was read above: it is skipped as -L is, and a message names the word as written. */
		differs = strncmp(word, "--library-path=", 15);
		if (differs == 0) {
			position++;
			continue;
		}
		differs = strcmp(word, "--library-path");
		if (differs == 0)
			word = "-L";

		/* The words that take the next word as their value. */
		if (strcmp(word, "-L") == 0 || strcmp(word, "-m") == 0) {
			if ((int)position + 1 >= argc) {
				zc_error(diag, NULL, "option %s needs a value", argv[position]);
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

		/* No symbol table. */
		if (strcmp(word, "-s") == 0) {
			options->strip = 1;
			position++;
			continue;
		}

		/* A library: -l name, -lname or -l:file, or the long name --library with its name after = or in the next word. */
		name = NULL;
		short_name = strncmp(word, "-l", 2);
		long_attached = strncmp(word, "--library=", 10);
		long_alone = strcmp(word, "--library");
		if (long_attached == 0) {
			/* The name follows the = sign. */
			name = word + 10;
			position++;
		} else if (short_name == 0 && word[2] != '\0') {
			/* The name follows -l in the same word. */
			name = word + 2;
			position++;
		} else if (short_name == 0 || long_alone == 0) {
			/* The name is the next word, and either spelling needs one. */
			if ((int)position + 1 >= argc) {
				if (long_alone == 0)
					zc_error(diag, NULL, "option %s needs a value", word);
				else
					zc_error(diag, NULL, "option -l needs a library name");
				return 2;
			}
			name = argv[position + 1];
			position += 2;
		}

		/* Searches the directories for the library and takes it at this place. */
		if (name != NULL) {
			archives_only = lk_inputs_archives_only(inputs);
			if (archives_only == 0)
				shared_allowed = 1;
			if (static_link != 0)
				archives_only = 1;
			status = find_library(library_dirs, options->no_standard_directories == 0, name, archives_only, &path);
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

/* Finds -lname (libname.so, then libname.a) or -l:file in the -L directories, then, unless -nostdlib, /usr/lib; 0 with a malloc'd path, or -1. */
static int
find_library(
	const struct zc_vec *library_dirs,
	int standard_directories,
	const char *name,
	int static_only,
	char **path)
{
	const char *directory;
	char *file_name;
	char *candidate;
	size_t length;
	size_t index;
	size_t directories;
	int round;

	/* The default directory comes after the -L ones, when it is searched at all. */
	directories = library_dirs->count;
	if (standard_directories != 0)
		directories++;

	/* Each directory in turn: the -L ones in the order given, then the default. */
	for (index = 0; index < directories; index++) {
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
	unsigned char header[LD_ELF_TYPE_END];
	const struct lk_input *input;
	struct zc_vec before;
	struct stat info;
	FILE *file;
	uint64_t type;
	size_t length;
	size_t index;
	int archives_only;
	int status;

	/* Each file that the words before it allow to be one; the link reports a file that cannot be read. */
	before = *inputs;
	for (index = 0; index < inputs->count; index++) {
		input = zc_vec_at(inputs, index);
		before.count = index;
		archives_only = lk_inputs_archives_only(&before);
		if (input->path == NULL || archives_only != 0)
			continue;

		/* A pipe gives its contents only once, and they are the link's: it counts as no shared object. */
		status = stat(input->path, &info);
		if (status != 0 || !S_ISREG(info.st_mode))
			continue;
		file = fopen(input->path, "rb");
		if (file == NULL)
			continue;

		/* The start of the file has the magic bytes and the type, which is in the file's byte order. */
		length = fread(header, 1, sizeof(header), file);
		fclose(file);
		if (length != sizeof(header))
			continue;
		type = zc_get_endian(header + LD_ELF_TYPE_OFFSET, 2, header[ZC_EI_DATA] == ZC_ELFDATA2MSB);
		if (memcmp(header, "\177ELF", 4) == 0 && type == ZC_ET_DYN)
			return 1;
	}

	/* None. */
	return 0;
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
	fprintf(stderr, "usage: ld [-o file] [-static | -pie | -shared] [-e entry] [-u name]... [-L dir]... [-soname name | -h name]\n");
	fprintf(stderr, "          [-R dir | -rpath dir]... [-s] [-E] [--dynamic-linker path] [-m emulation] [--target=cpu]\n");
	fprintf(stderr, "          [-z keyword]... [--start-group] [--end-group] file... [-l name | -lname | -l:file]...\n");
	fprintf(stderr, "          [-r] [--whole-archive] [--no-whole-archive] [-Map file] [--export-dynamic-symbol-list file]\n");
	fprintf(stderr, "          [--as-needed] [--no-as-needed] [--push-state] [--pop-state] [-Bstatic] [-Bdynamic]\n");
	fprintf(stderr, "          [--no-undefined] [--fatal-warnings] [-O level] [-v] [--version]\n");
	fprintf(stderr, "          [-T script] [-nostdlib]\n");
	fprintf(stderr, "          [--wrap symbol]...\n");
}

/* Tells whether a word turns the default library directory off: 1 or 0. */
static int
is_nostdlib_word(
	const char *word)
{
	int differs;

	/* With one dash or two. */
	differs = strcmp(word, "-nostdlib");
	if (differs == 0)
		return 1;
	differs = strcmp(word, "--nostdlib");
	if (differs == 0)
		return 1;

	/* Another word. */
	return 0;
}

/* Tells how a word names a linker script: 0 not at all, 1 with the file in the word, 2 with the file in the next word. */
static int
script_word(
	const char *word)
{
	int differs;

	/* The long name, with one dash or two, then the short one. */
	differs = strcmp(word, "-T");
	if (differs != 0)
		differs = strcmp(word, "--script");
	if (differs != 0)
		differs = strcmp(word, "-script");
	if (differs == 0)
		return 2;
	differs = strncmp(word, "--script=", 9);
	if (differs != 0)
		differs = strncmp(word, "-script=", 8);
	if (differs != 0)
		differs = strncmp(word, "-T", 2);
	if (differs == 0)
		return 1;

	/* Another word. */
	return 0;
}

/* Tells whether a word takes the next word as its value: 1 or 0.  -L and the linker script's are told apart where they are read. */
static int
takes_next_word(
	const char *word)
{
	static const char *const names[] = {
		"-o", "-m", "-z", "-h", "-R", "-e", "-u", "-l", "-O", "--library",
		"-dynamic-linker", "--dynamic-linker", "-soname", "--soname", "-rpath", "--rpath", "-rpath-link", "--rpath-link",
		"-hash-style", "--hash-style", "-version-script", "--version-script",
		"-export-dynamic-symbol-list", "--export-dynamic-symbol-list", "-Map", "--Map", "-entry", "--entry", "-undefined", "--undefined",
		"-wrap", "--wrap"
	};
	size_t index;
	int differs;

	/* Each option whose value the option reader takes from the next word. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		differs = strcmp(word, names[index]);
		if (differs == 0)
			return 1;
	}

	/* Another word. */
	return 0;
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
