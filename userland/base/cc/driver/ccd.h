/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler driver behind cc, c89, c99, c11, c17 and c23: the options, the target's
 * default paths, and the stages of each operand (preprocess, compile,
 * assemble) called in this process as libraries, then the link.  No
 * temporary file is made: an object compiled for the link stays in memory.
 */

#ifndef ZCC_DRIVER_CCD_H
#define ZCC_DRIVER_CCD_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "as/as.h"

/*
 * Which utility the user ran: fixes the defaults and the accepted option set.
 */
enum ccd_utility {
	CCD_UTILITY_CC,			/* cc: C17 by default (-std= selects another), clang-compatible extra flags */
	CCD_UTILITY_C89,		/* XPG4 c89: strict C89 diagnostics */
	CCD_UTILITY_C99,		/* POSIX Issue 7 c99 (later phase) */
	CCD_UTILITY_C17,		/* POSIX.1-2024 c17 (later phase) */
	CCD_UTILITY_C11,		/* c11: C11 with the c17 options (a convenience name POSIX does not define) */
	CCD_UTILITY_C23			/* c23: C23 with the c17 options (a convenience name POSIX does not define) */
};

/*
 * How far to go.
 */
enum ccd_mode {
	CCD_MODE_LINK,			/* default: produce an executable or shared object */
	CCD_MODE_COMPILE,		/* -c: stop at objects */
	CCD_MODE_ASSEMBLY,		/* -S: stop at assembly text */
	CCD_MODE_PREPROCESS,		/* -E: preprocessed text to the output */
	CCD_MODE_SYNTAX			/* -fsyntax-only without -E: diagnostics only, no output but the dependencies */
};

/*
 * What the link produces.
 */
enum ccd_link_kind {
	CCD_LINK_DYNAMIC,		/* PIE using /lib/ld.so and libc.so (the default) */
	CCD_LINK_STATIC,		/* ET_EXEC with crt0.o and the archives */
	CCD_LINK_SHARED			/* -G / -shared: a shared object */
};

/*
 * How an input file is treated.
 */
enum ccd_language {
	CCD_LANG_BY_SUFFIX,		/* decide from the file name (-x none) */
	CCD_LANG_C,			/* .c */
	CCD_LANG_PREPROCESSED,		/* .i */
	CCD_LANG_HEADER,		/* .h: checked as C, no code */
	CCD_LANG_ASM,			/* .s */
	CCD_LANG_ASM_CPP,		/* .S */
	CCD_LANG_LINKER_INPUT		/* .o .a .so and anything else */
};

/*
 * One operand, kept in command-line order because the position of -l matters.
 */
enum ccd_operand_kind {
	CCD_OPERAND_FILE,		/* a path operand */
	CCD_OPERAND_LIBRARY,		/* -l name, or -l:file, of the driver or in -Wl or -Xlinker */
	CCD_OPERAND_LINKER_ARGUMENT	/* one word of -Wl,a,b or -Xlinker a */
};

/*
 * One operand of the command line.
 */
struct ccd_operand {
	enum ccd_operand_kind kind;
	const char *text;		/* path, library name, or linker word (argv storage or arena) */
	enum ccd_language language;	/* FILE: the -x in effect when it appeared */
};

/*
 * What the command prints in place of any work (-dumpmachine, -dumpversion,
 * --version).
 */
enum ccd_print {
	CCD_PRINT_NONE,			/* the default: process the operands */
	CCD_PRINT_MACHINE,		/* -dumpmachine: the target triple */
	CCD_PRINT_VERSION,		/* -dumpversion, -dumpfullversion: the version */
	CCD_PRINT_IDENTITY		/* --version: the name and version, then the target triple */
};

/*
 * Dependency output (-MD, -MMD).
 */
enum ccd_dependencies {
	CCD_DEPS_NONE,
	CCD_DEPS_ALL,			/* -MD: every header */
	CCD_DEPS_USER			/* -MMD: headers not found through system directories */
};

/*
 * The parsed command line of cc, c89, c99, c11, c17 or c23.
 */
struct ccd_options {
	enum ccd_utility utility;
	const char *program;		/* argv[0] basename, for diagnostics */
	enum ccd_mode mode;
	enum ccd_link_kind link_kind;
	const struct zc_target *target;	/* --target / -target, or zc_target_default() */
	unsigned features;		/* ZC_FEAT_* the options choose (-march, -mcpu, -msoft-float), starting from the target's defaults and the platform's default flags; set by ccd_parse_options */
	enum zc_tune tune;		/* the CPU the instructions are ordered for, by the last -mtune=, else by the last -mcpu= (riscv64 only); ZC_TUNE_NONE by default; set by ccd_parse_options */
	const char *sysroot;		/* --sysroot, "" for the running system's root */
	const char *output;		/* -o, or NULL */
	struct zc_vec operands;		/* struct ccd_operand */
	struct zc_vec include_dirs;	/* const char *, -I */
	struct zc_vec system_dirs;	/* const char *, -isystem */
	struct zc_vec quote_dirs;	/* const char *, -iquote in order: searched for "..." only, before include_dirs */
	struct zc_vec after_dirs;	/* const char *, -idirafter in order: searched after the standard directory */
	struct zc_vec forced_includes;	/* const char *, -include files in order, read before the main file */
	struct zc_vec macro_includes;	/* const char *, -imacros files in order, read before the -include files; only their macros are kept */
	struct zc_vec library_dirs;	/* const char *, -L */
	struct zc_vec runpath_dirs;	/* const char *, -R */
	struct zc_vec assembler_words;	/* const char *, the words of -Wa, and -Xassembler in order; read only by a command that assembles */
	struct zc_vec assembler_include_dirs;	/* const char *, -I directories from -Wa, and -Xassembler; appended after include_dirs */
	struct as_switches assembler;	/* what assembler_words and -w say to the assembler; set by ccd_main before the work */
	struct zc_vec defines;		/* struct pp_define, -D and -U */
	enum pp_standard standard;	/* -std= */
	int strict_ansi;		/* 1 for ISO C as named: -std= with an ISO name, -ansi, and every utility but cc; the driver then predefines __STRICT_ANSI__.  0 for cc without -std= and for -std=gnuNN */
	int pedantic;			/* -pedantic */
	int pedantic_errors;		/* -pedantic-errors */
	int warn_all;			/* -Wall */
	int warnings_are_errors;	/* -Werror */
	int no_warnings;		/* -w */
	int optimize;			/* 0 (-O0) or 1 (default, -O, -O1 and every other level) */
	int optimize_level;		/* the last -O: 0 (-O0), 1 (default, -O, -O1, -Og and any unknown word) or 2 (-O2, -O3, -Ofast, -Os, -Oz) */
	int optimize_size;		/* 1 when the last -O was -Os or -Oz */
	uint32_t passes;		/* the IR_PASS_* bits the level and the -fzcc-pass words choose; set by ccd_parse_options */
	uint32_t passes_added;		/* the passes of -fzcc-pass=, added to the level's set whatever the order of the words */
	uint32_t passes_removed;	/* the passes of -fno-zcc-pass=, taken out; of the two words for one pass the last wins */
	uint32_t opt_first;		/* -fzcc-opt-range=: the first and last function numbers that get the passes; 1 and every number by default */
	uint32_t opt_last;
	int opt_list;			/* -fzcc-opt-list: each function's number and name are written to the standard error */
	int freestanding;		/* 1 after the last of -ffreestanding and -fhosted was -ffreestanding: __STDC_HOSTED__ is 0; 0 by default */
	int trigraphs;			/* 1 after the last of -trigraphs, -ftrigraphs and -fno-trigraphs was one of the first two, 0 after -fno-trigraphs; -1 by default and after a later -std= or -ansi: then trigraphs are replaced only in ISO C as named (strict_ansi) before C23 */
	unsigned default_visibility;	/* the last -fvisibility=: the ZC_STV_* of the definitions with external linkage that name no visibility; ZC_STV_DEFAULT by default */
	int no_inline;			/* -fno-inline last (not cancelled by a later -finline): no function body is copied into a caller; 0 by default */
	int function_sections;		/* -ffunction-sections last (not cancelled by a later -fno-function-sections): each function has a section of its own; 0 by default */
	int data_sections;		/* -fdata-sections last (not cancelled by a later -fno-data-sections): each object has a section of its own; 0 by default */
	int has_frame_limit;		/* -Wframe-larger-than= last (not cancelled by a later -Wno-frame-larger-than); 0 by default */
	uint64_t frame_limit;		/* its value in bytes, when has_frame_limit */
	int frame_limit_is_error;	/* -Werror=frame-larger-than= was given and not cancelled by a later -Wno-frame-larger-than or -Wno-error=frame-larger-than; 0 by default */
	const char *lto_word;		/* the last -flto or -flto=, which the command cannot do and warns about; NULL when none was given or a later -fno-lto took it back */
	int debug;			/* -g: accepted; symbols are kept, no debugging sections are made */
	int strip;			/* -s */
	int no_standard_includes;	/* -nostdinc */
	int no_library_includes;	/* -nostdlibinc */
	int no_start_files;		/* -nostartfiles or -nostdlib */
	int no_default_libraries;	/* -nodefaultlibs or -nostdlib */
	int relocatable;		/* -r: the link makes one object of its inputs; sets no_start_files and no_default_libraries too */
	int allow_bool;			/* _Bool accepted as an extension in C89 mode; 1 by default */
	int shared_code;		/* -fPIC or -fpic last (not cancelled by a later -fno-pic or -fno-PIC), or -G or -shared: the objects may go into a shared object, so a _Thread_local access uses the general-dynamic model (ir_module.may_be_shared); 0 by default */
	int verbose;			/* -v */
	int show_include_dirs;		/* -Wp,-v: the preprocessor writes the list of the include directories, which -v writes too */
	enum ccd_print print;		/* the first of -dumpmachine, -dumpversion, -dumpfullversion and --version: print it and do nothing else */
	enum ccd_dependencies dependencies;
	int dependency_phony;		/* -MP */
	const char *dependency_file;	/* -MF, or NULL */
	const char *dependency_target;	/* the rule's targets as make reads them: each -MT as written and each -MQ quoted, in order and separated by spaces (in the arena); NULL when neither was given */
	int dependency_only;		/* -M or -MM: the rule is written in place of the preprocessed text */
	int no_line_markers;		/* -P: the preprocessed text has no line markers */
	int no_system_predefines;	/* -undef: the target's and the compiler's macros are not predefined */
	int keep_comments;		/* -C (1): the preprocessed text (-E) keeps the comments of its lines of text; -CC (2): also those of the #define lines; no effect without -E */
	int traditional;		/* -traditional, -traditional-cpp: the preprocessor reads text lines as text, for -E and for a .S; a C source that is compiled is refused, as the compiler reads tokens */
	int dump_macros;		/* -dM: -E writes the macros defined at the end in place of the text */
	enum pp_dump dump_directives;	/* -dD, -dN, -dU: -E also writes #define and #undef lines; no effect without -E */
	int dump_includes;		/* -dI: -E also writes the #include lines; no effect without -E */
	int has_source_epoch;		/* SOURCE_DATE_EPOCH */
	long source_epoch;
	struct zc_arena arena;		/* strings the parser builds (split -Wl words) */
	int pic;			/* 1 when the code must be position independent: -fPIC and its kin, or an output that is dynamic; set by ccd_finish_options */
	int pic_option;			/* 1 after the last of -fPIC -fpic -fPIE -fpie, -1 after the last of -fno-pic -fno-PIC -fno-pie -fno-PIE, 0 when none was given */
	int fixed_address;		/* 1 when pic_option is -1 and the command makes no dynamic output, so a const object that holds pointers is read-only data; set by ccd_finish_options */
	int link_kind_given;		/* 1 when -static, -shared, -pie or -B chose link_kind; 0 when it is the default */
	const char *default_flags;	/* the platform's default target options (words separated by spaces), read before the command line; "" for none */
	int openmp;			/* 1 after the last of -fopenmp and -fno-openmp was -fopenmp; 0 by default.  Passed on to the preprocessor, the front end, the module and the link only when the driver's OpenMP switch is on */
	int warn_newline_eof;		/* 2 after -Werror=newline-eof, 1 after -Wnewline-eof, -1 after -Wno-newline-eof, the last one winning; 0 when none was given: -pedantic decides */
	int warn_unknown_pragmas;	/* -1 when neither -Wunknown-pragmas nor -Wno-unknown-pragmas was given (no warning; -Wall does not imply it), 0 after -Wno-unknown-pragmas, 1 after -Wunknown-pragmas, the last one winning; -1 from ccd_options_init once the option is read (until then ccd_options_init leaves it 0 and nothing reads it) */
	int no_warn_pragmas;		/* 1 after the last of -Wpragmas and -Wno-pragmas was -Wno-pragmas; 0 by default, when #pragma pack is warned about */
};

/*
 * Where the target's files are, with the sysroot applied.
 */
struct ccd_target_paths {
	const char *include_dir;	/* <sysroot>/usr/include */
	const char *library_dirs[2];	/* <sysroot>/usr/lib, <sysroot>/lib */
	const char *crt_static;		/* <sysroot>/usr/lib/crt0.o */
	const char *crt_dynamic;	/* <sysroot>/usr/lib/crt1.o */
	const char *static_libraries[4];	/* libm.a, libc.a, libzedbsd-compiler-rt.a, libzedbsd-builtins.a (libclang_rt.builtins.a when the sysroot has no such archive) under <sysroot>/usr/lib */
	const char *shared_libc;	/* <sysroot>/usr/lib/libc.so */
	const char *interpreter;	/* "/lib/ld.so" (never sysroot-prefixed: it is the run-time path) */
	uint64_t stack_size;		/* 0x100000 */
};


/*
 * Returns the platform's default target options: the words the cc of this
 * build reads before the command line (the target, the CPU level and the
 * floating point of the platform's own programs).  "" when the build gives
 * none.
 */
const char *ccd_default_machine_flags(void);

/*
 * Tells whether a link for target may be dynamic by default (a program that
 * uses the run-time loader): 1 or 0.
 */
int ccd_target_has_dynamic_link(const struct zc_target *target);

/*
 * Closes the implications between the CPU level bits of features (686 has
 * 586, 586 has 486) and settles the 68881 of an m68k (a soft-float or a
 * 68040 has none, anything else has it): returns the closed bits.
 */
unsigned ccd_close_features(const struct zc_target *target, unsigned features);

/*
 * Adds the macros that the CPU level bits of features define (__i486__,
 * __mc68030__, __HAVE_68881__ and the like) to the predefined macros of
 * pp_options.  The strings are those of a static table.
 */
void ccd_add_feature_macros(struct pp_options *pp_options, const struct zc_target *target, unsigned features);

/*
 * Initializes options for utility with the defaults: link, dynamic, -O1,
 * C17 for cc (C89 for c89), no sysroot given; c89 is pedantic by default.  program is the
 * basename used in messages.
 */
void ccd_options_init(struct ccd_options *options, enum ccd_utility utility, const char *program);

/*
 * Frees the vectors and the arena of options.
 */
void ccd_options_free(struct ccd_options *options);

/*
 * Reads argv[1..] into options.
 *
 * The argv strings must live as long as options.  Every usage error is
 * diagnosed, and parsing goes on to report them all.  Returns 0, or -1
 * after usage errors.
 */
int ccd_parse_options(struct ccd_options *options, int argc, char **argv, struct zc_diag *diag);

/*
 * Applies the defaults that depend on other options and checks their
 * combinations: 0, or -1 after a usage error.
 */
int ccd_finish_options(struct ccd_options *options, struct zc_diag *diag);

/*
 * Returns how an operand of the kind CCD_OPERAND_FILE is treated: by its -x,
 * or else by its suffix (never CCD_LANG_BY_SUFFIX).
 */
enum ccd_language ccd_operand_language(const struct ccd_operand *operand);

/*
 * Fills the target's include directory, library directories, start files,
 * default libraries and interpreter under the sysroot.
 *
 * The strings live in a file-scope arena until ccd_target_paths_release.
 * Returns 0.
 */
int ccd_target_paths(const struct ccd_options *options, struct ccd_target_paths *paths);

/*
 * Frees the strings of every ccd_target_paths result.
 */
void ccd_target_paths_release(void);

/*
 * Searches -L directories, then the target's, for a library name (-l
 * name, or -l:file).
 *
 * allow_shared 1 prefers lib<name>.so over lib<name>.a.  Returns 0 with a
 * malloc'd path, or ENOENT.
 */
int ccd_find_library(const struct ccd_options *options, const char *name, int allow_shared, char **path);

/*
 * Processes every operand and links unless -c, -S or -E: 0 without errors,
 * or 1.
 *
 * An operand that fails to compile is reported and the others are still
 * compiled, but nothing is linked.
 */
int ccd_run(const struct ccd_options *options, struct zc_diag *diag);

/*
 * Runs the driver as utility: the exit status (0, 1 for errors, 2 for usage
 * errors).
 */
int ccd_main(int argc, char **argv, enum ccd_utility utility);

#endif
