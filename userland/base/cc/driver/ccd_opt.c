/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The command line of cc and c89: the POSIX options, the traditional cc
 * options the tree's makefiles use, and operands in their order.
 */

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "driver/ccd.h"

/*
 * What one option that stands alone does.
 */
enum flag_action {
	FLAG_COMPILE_ONLY,
	FLAG_ASSEMBLY_ONLY,
	FLAG_PREPROCESS_ONLY,
	FLAG_DEBUG,
	FLAG_STRIP,
	FLAG_STATIC,
	FLAG_SHARED,
	FLAG_PIE,
	FLAG_RELOCATABLE,
	FLAG_NO_PIE,
	FLAG_PIC,
	FLAG_NO_PIC,
	FLAG_PIC_SHARED,
	FLAG_NO_PIC_SHARED,
	FLAG_NO_STANDARD_INCLUDES,
	FLAG_NO_LIBRARY_INCLUDES,
	FLAG_NO_STANDARD_LIBRARIES,
	FLAG_NO_START_FILES,
	FLAG_NO_DEFAULT_LIBRARIES,
	FLAG_ANSI,
	FLAG_PEDANTIC,
	FLAG_PEDANTIC_ERRORS,
	FLAG_NO_PEDANTIC,
	FLAG_NO_WARNINGS,
	FLAG_WARN_ALL,
	FLAG_WARNINGS_ARE_ERRORS,
	FLAG_WARNINGS_ARE_NOT_ERRORS,
	FLAG_VERBOSE,
	FLAG_SHOW_INCLUDE_DIRS,
	FLAG_PRINT_MACHINE,
	FLAG_PRINT_VERSION,
	FLAG_PRINT_IDENTITY,
	FLAG_DEPENDENCIES_ALL,
	FLAG_DEPENDENCIES_USER,
	FLAG_DEPENDENCIES_PHONY,
	FLAG_DEPENDENCY_RULE_ALL,
	FLAG_DEPENDENCY_RULE_USER,
	FLAG_NO_LINE_MARKERS,
	FLAG_NO_SYSTEM_PREDEFINES,
	FLAG_KEEP_COMMENTS,
	FLAG_KEEP_ALL_COMMENTS,
	FLAG_TRADITIONAL,
	FLAG_EXPORT_DYNAMIC,
	FLAG_OPENMP,
	FLAG_NO_OPENMP,
	FLAG_INLINE,
	FLAG_NO_INLINE,
	FLAG_FUNCTION_SECTIONS,
	FLAG_NO_FUNCTION_SECTIONS,
	FLAG_DATA_SECTIONS,
	FLAG_NO_DATA_SECTIONS,
	FLAG_FRAME_LIMIT_NO_VALUE,
	FLAG_NO_FRAME_LIMIT,
	FLAG_NO_FRAME_LIMIT_ERROR,
	FLAG_FREESTANDING,
	FLAG_HOSTED,
	FLAG_TRIGRAPHS,
	FLAG_NO_TRIGRAPHS,
	FLAG_WARN_NEWLINE_EOF,
	FLAG_NO_WARN_NEWLINE_EOF,
	FLAG_NEWLINE_EOF_IS_ERROR,
	FLAG_NEWLINE_EOF_IS_NO_ERROR,
	FLAG_WARN_UNKNOWN_PRAGMAS,
	FLAG_NO_WARN_UNKNOWN_PRAGMAS,
	FLAG_WARN_PRAGMAS,
	FLAG_NO_WARN_PRAGMAS,
	FLAG_SYNTAX_ONLY,
	FLAG_NO_DEBUG,
	FLAG_ZCC_OPT_LIST,
	FLAG_ACCEPTED
};

/*
 * One spelling of an option that takes no argument.
 */
struct flag_entry {
	const char *text;
	enum flag_action action;
};

/*
 * What one option that takes an argument does with it.
 */
enum value_action {
	VALUE_DEFINE,
	VALUE_UNDEFINE,
	VALUE_INCLUDE_DIR,
	VALUE_SYSTEM_DIR,
	VALUE_QUOTE_DIR,
	VALUE_AFTER_DIR,
	VALUE_FORCED_INCLUDE,
	VALUE_MACRO_INCLUDE,
	VALUE_PREPROCESSOR_LIST,
	VALUE_LIBRARY_DIR,
	VALUE_LIBRARY,
	VALUE_OUTPUT,
	VALUE_RUNPATH,
	VALUE_LANGUAGE,
	VALUE_DEPENDENCY_FILE,
	VALUE_DEPENDENCY_TARGET,
	VALUE_DEPENDENCY_QUOTED_TARGET,
	VALUE_ASSEMBLER_WORD,
	VALUE_ASSEMBLER_LIST,
	VALUE_LINKER_WORD,
	VALUE_LINKER_LIST,
	VALUE_LINKER_UNDEF,
	VALUE_LINKER_ENTRY,
	VALUE_SYSROOT,
	VALUE_TARGET,
	VALUE_STANDARD,
	VALUE_VISIBILITY,
	VALUE_ZCC_PASS,
	VALUE_ZCC_NO_PASS,
	VALUE_ZCC_OPT_RANGE,
	VALUE_FRAME_LIMIT,
	VALUE_FRAME_LIMIT_ERROR,
	VALUE_NO_FRAME_LIMIT
};

/*
 * How an option's argument is written.
 */
enum value_form {
	FORM_EITHER,		/* the rest of the word, or the next word (-Idir, -I dir) */
	FORM_ATTACHED,		/* only the rest of the word, after a prefix such as "--sysroot=" */
	FORM_NEXT		/* only the next word, after an exact spelling such as "-Xlinker" */
};

/*
 * One spelling of an option that takes an argument.
 */
struct value_entry {
	const char *text;
	enum value_form form;
	enum value_action action;
};

/*
 * One -m word (other than -mabi=), kept with where it came from because its
 * meaning depends on the target, which the whole command line decides.
 */
struct machine_word {
	const char *text;
	int from_default;		/* 1 when the platform's default flags had it, 0 when the command line did */
};

/*
 * The -f options that change the meaning of the program or its ABI, grouped by
 * what they choose. The target fixes each of these, so an option is taken only
 * when it asks for what the target does.  MG_LTO, link-time optimization, is
 * no such choice: it is here because its last word wins too.
 */
enum meaning_group {
	MG_CHAR,
	MG_SHORT_WCHAR,
	MG_SHORT_ENUMS,
	MG_PACK_STRUCT,
	MG_UNSIGNED_BITFIELDS,
	MG_LEADING_UNDERSCORE,
	MG_STRUCT_RETURN,
	MG_SINGLE_PRECISION_CONSTANT,
	MG_TRAPV,
	MG_SANITIZE,
	MG_INSTRUMENT,
	MG_PROFILE_ARCS,
	MG_TEST_COVERAGE,
	MG_PROFILE_GENERATE,
	MG_PROFILE_INSTR_GENERATE,
	MG_EXEC_CHARSET,
	MG_WIDE_EXEC_CHARSET,
	MG_INPUT_CHARSET,
	MG_LTO,
	MG_COUNT
};

/*
 * What the parser carries from one word to the next: the language -x
 * chose, whether "--" ended the options, the words that are only judged
 * once the whole command line is known (-no-pie in a link needs -static;
 * -mabi= and every other -m word need the target).
 */
struct parse_state {
	enum ccd_language language;
	int only_operands;
	int no_pie;
	int fpic;			/* 1 after -fPIC or -fpic, 0 after the last -fno-pic or -fno-PIC or when none was given */
	int shared_output;		/* 1 once -shared or -G was given */
	int syntax_only;		/* 1 once -fsyntax-only was given: the mode it chooses is settled after the whole line, since -c and -S give way to it and it gives way to -E */
	int in_default;			/* 1 while the platform's default flags are being read */
	const struct zc_target *default_target;	/* the target those flags chose, or NULL */
	struct zc_vec abis;		/* const char *, the values of -mabi= */
	struct zc_vec machine;		/* struct machine_word, every other -m word in order */
	int meaning[MG_COUNT];		/* per group: 0 when no word named it, else the value of the last word (1 or 2, see meaning_table) */
	const char *meaning_word[MG_COUNT];	/* the last word that named the group */
};

/*
 * What is wrong with the extensions after a "+" of an arm64 -march= or
 * -mcpu= value.
 */
enum arm64_extension_status {
	ARM64_EXTENSION_OK,
	ARM64_EXTENSION_MALFORMED,
	ARM64_EXTENSION_UNSUPPORTED
};

/*
 * The architecture names an arm64 -march= value may start with, before any
 * "+extension".
 *
 * Values referenced: the architecture names Armv8-A (Armv8.0-A to
 * Armv8.9-A) and Armv9-A (Armv9.0-A to Armv9.5-A) of the Arm Architecture
 * Reference Manual for A-profile architecture, in the lower-case spelling
 * of the command line.  The code the back end makes is the Armv8.0-A
 * baseline, which every later level includes.
 */
static const char *const arm64_architectures[] = {
	"armv8-a", "armv8.1-a", "armv8.2-a", "armv8.3-a", "armv8.4-a",
	"armv8.5-a", "armv8.6-a", "armv8.7-a", "armv8.8-a", "armv8.9-a",
	"armv9-a", "armv9.1-a", "armv9.2-a", "armv9.3-a", "armv9.4-a",
	"armv9.5-a"
};

/*
 * The CPU names an arm64 -mcpu= value may start with, before any
 * "+extension".
 *
 * Values referenced: the Armv8-A CPUs the Arm Cortex-A and Neoverse
 * product documentation names (Cortex-A35 to Cortex-A78, Neoverse N1;
 * Raspberry Pi 4 is a Cortex-A72 and Raspberry Pi 5 a Cortex-A76), and
 * "generic" for an unnamed Armv8.0-A CPU.  Every one of them runs the
 * Armv8.0-A baseline the back end makes.
 */
static const char *const arm64_cpus[] = {
	"generic", "cortex-a35", "cortex-a53", "cortex-a55", "cortex-a57",
	"cortex-a72", "cortex-a73", "cortex-a75", "cortex-a76", "cortex-a77",
	"cortex-a78", "neoverse-n1"
};

/*
 * The words that turn off the x86 units and instructions that the code never
 * uses: the vector units, and the saving of their state (FXSAVE).
 *
 * Values referenced: the x86 options of the GCC and Clang manuals (the
 * MMX, 3DNow!, SSE and AVX families).  The names are whole words, so that a
 * misspelt one is refused.
 */
static const char *const x86_unused_off[] = {
	"-mno-mmx", "-mno-3dnow", "-mno-3dnowa", "-mno-fxsr",
	"-mno-sse3", "-mno-ssse3", "-mno-sse4", "-mno-sse4.1", "-mno-sse4.2", "-mno-sse4a",
	"-mno-avx", "-mno-avx2",
	"-mno-avx512f", "-mno-avx512cd", "-mno-avx512bw", "-mno-avx512dq", "-mno-avx512vl",
	"-mno-avx512er", "-mno-avx512pf", "-mno-avx512ifma", "-mno-avx512vbmi", "-mno-avx512vbmi2",
	"-mno-avx512vnni", "-mno-avx512bitalg", "-mno-avx512vpopcntdq", "-mno-avx512vp2intersect",
	"-mno-avx512bf16", "-mno-avx512fp16", "-mno-avx5124fmaps", "-mno-avx5124vnniw",
	"-mno-avxvnni", "-mno-avxvnniint8", "-mno-avxvnniint16", "-mno-avxifma", "-mno-avxneconvert",
	"-mno-avx10.1", "-mno-avx10.1-256", "-mno-avx10.1-512"
};

/*
 * One CPU a riscv64 -mcpu= or -mtune= value may name, whether it runs the
 * compressed instructions, and the CPU whose issue rules instructions are
 * ordered for.  The table is constant for the life of the program.
 */
struct riscv64_cpu {
	const char *name;
	int has_c;
	enum zc_tune tune;
};

/*
 * The CPU names a riscv64 -mcpu= value may be.
 *
 * Values referenced: the SiFive U-series 54 and 74 and the P550 core
 * documentation and the SpacemiT X60 core (the StarFive JH7110 of the
 * VisionFive 2 has SiFive U-series 74 cores), all of which implement RV64GC; "generic-rv64" is an unnamed
 * RV64GC CPU; "sukuna" is an RV64G CPU that does not run the compressed
 * instructions.  The code the back end makes is RV64G (IMAFD).
 */
static const struct riscv64_cpu riscv64_cpus[] = {
	{ "generic-rv64", 1, ZC_TUNE_NONE }, { "sifive-u54", 1, ZC_TUNE_NONE }, { "sifive-u74", 1, ZC_TUNE_NONE },
	{ "sifive-p550", 1, ZC_TUNE_NONE }, { "spacemit-x60", 1, ZC_TUNE_NONE }, { "sukuna", 0, ZC_TUNE_SUKUNA }
};

/*
 * The options that take no argument, with the exact spellings.  Constant
 * for the life of the program.
 */
static const struct flag_entry flag_table[] = {
	{ "-c", FLAG_COMPILE_ONLY },
	{ "-S", FLAG_ASSEMBLY_ONLY },
	{ "-E", FLAG_PREPROCESS_ONLY },
	{ "-g", FLAG_DEBUG },
	{ "-ggdb", FLAG_DEBUG },
	{ "-g0", FLAG_NO_DEBUG },
	{ "-g1", FLAG_DEBUG },
	{ "-g2", FLAG_DEBUG },
	{ "-g3", FLAG_DEBUG },
	{ "-gdwarf", FLAG_DEBUG },
	{ "-gdwarf-2", FLAG_DEBUG },
	{ "-gdwarf-3", FLAG_DEBUG },
	{ "-gdwarf-4", FLAG_DEBUG },
	{ "-gdwarf-5", FLAG_DEBUG },
	{ "-pthread", FLAG_ACCEPTED },
	{ "-pipe", FLAG_ACCEPTED },
	{ "-s", FLAG_STRIP },
	{ "-static", FLAG_STATIC },
	{ "-shared", FLAG_SHARED },
	{ "-G", FLAG_SHARED },
	{ "-pie", FLAG_PIE },
	{ "-r", FLAG_RELOCATABLE },
	{ "-no-pie", FLAG_NO_PIE },
	{ "-fPIC", FLAG_PIC_SHARED },
	{ "-fpic", FLAG_PIC_SHARED },
	{ "-fPIE", FLAG_PIC },
	{ "-fpie", FLAG_PIC },
	{ "-fno-pic", FLAG_NO_PIC_SHARED },
	{ "-fno-PIC", FLAG_NO_PIC_SHARED },
	{ "-fno-pie", FLAG_NO_PIC },
	{ "-fno-PIE", FLAG_NO_PIC },
	{ "-nostdinc", FLAG_NO_STANDARD_INCLUDES },
	{ "-nostdlibinc", FLAG_NO_LIBRARY_INCLUDES },
	{ "-nostdlib", FLAG_NO_STANDARD_LIBRARIES },
	{ "-nostartfiles", FLAG_NO_START_FILES },
	{ "-nodefaultlibs", FLAG_NO_DEFAULT_LIBRARIES },
	{ "-ansi", FLAG_ANSI },
	{ "-pedantic", FLAG_PEDANTIC },
	{ "-pedantic-errors", FLAG_PEDANTIC_ERRORS },
	{ "-Wpedantic", FLAG_PEDANTIC },
	{ "-Wno-pedantic", FLAG_NO_PEDANTIC },
	{ "-w", FLAG_NO_WARNINGS },
	{ "-Wall", FLAG_WARN_ALL },
	{ "-Werror", FLAG_WARNINGS_ARE_ERRORS },
	{ "-Wno-error", FLAG_WARNINGS_ARE_NOT_ERRORS },
	{ "-v", FLAG_VERBOSE },
	{ "-dumpmachine", FLAG_PRINT_MACHINE },
	{ "-dumpversion", FLAG_PRINT_VERSION },
	{ "-dumpfullversion", FLAG_PRINT_VERSION },
	{ "--version", FLAG_PRINT_IDENTITY },
	{ "-MD", FLAG_DEPENDENCIES_ALL },
	{ "-MMD", FLAG_DEPENDENCIES_USER },
	{ "-MP", FLAG_DEPENDENCIES_PHONY },
	{ "-M", FLAG_DEPENDENCY_RULE_ALL },
	{ "-MM", FLAG_DEPENDENCY_RULE_USER },
	{ "-P", FLAG_NO_LINE_MARKERS },
	{ "-undef", FLAG_NO_SYSTEM_PREDEFINES },
	{ "-C", FLAG_KEEP_COMMENTS },
	{ "-CC", FLAG_KEEP_ALL_COMMENTS },
	{ "-traditional", FLAG_TRADITIONAL },
	{ "-traditional-cpp", FLAG_TRADITIONAL },
	{ "-rdynamic", FLAG_EXPORT_DYNAMIC },
	{ "-fopenmp", FLAG_OPENMP },
	{ "-fno-openmp", FLAG_NO_OPENMP },
	{ "-finline", FLAG_INLINE },
	{ "-fno-inline", FLAG_NO_INLINE },
	{ "-ffunction-sections", FLAG_FUNCTION_SECTIONS },
	{ "-fno-function-sections", FLAG_NO_FUNCTION_SECTIONS },
	{ "-fdata-sections", FLAG_DATA_SECTIONS },
	{ "-fno-data-sections", FLAG_NO_DATA_SECTIONS },
	{ "-Wframe-larger-than", FLAG_FRAME_LIMIT_NO_VALUE },
	{ "-Wno-frame-larger-than", FLAG_NO_FRAME_LIMIT },
	{ "-Wno-error=frame-larger-than", FLAG_NO_FRAME_LIMIT_ERROR },
	{ "-Wno-error=frame-larger-than=", FLAG_NO_FRAME_LIMIT_ERROR },
	{ "-ffreestanding", FLAG_FREESTANDING },
	{ "-fhosted", FLAG_HOSTED },
	{ "-trigraphs", FLAG_TRIGRAPHS },
	{ "-ftrigraphs", FLAG_TRIGRAPHS },
	{ "-fno-trigraphs", FLAG_NO_TRIGRAPHS },
	{ "-Wnewline-eof", FLAG_WARN_NEWLINE_EOF },
	{ "-Wno-newline-eof", FLAG_NO_WARN_NEWLINE_EOF },
	{ "-Werror=newline-eof", FLAG_NEWLINE_EOF_IS_ERROR },
	{ "-Wno-error=newline-eof", FLAG_NEWLINE_EOF_IS_NO_ERROR },
	{ "-Wunknown-pragmas", FLAG_WARN_UNKNOWN_PRAGMAS },
	{ "-Wno-unknown-pragmas", FLAG_NO_WARN_UNKNOWN_PRAGMAS },
	{ "-Wpragmas", FLAG_WARN_PRAGMAS },
	{ "-Wno-pragmas", FLAG_NO_WARN_PRAGMAS },
	{ "-fsyntax-only", FLAG_SYNTAX_ONLY },
	{ "-fzcc-opt-list", FLAG_ZCC_OPT_LIST }
};

/*
 * The options that take an argument.  The prefix spellings cannot be
 * confused with one another or with the flags above (every flag is
 * compared first, and no spelling here is the start of another).  Constant
 * for the life of the program.
 */
static const struct value_entry value_table[] = {
	{ "-D", FORM_EITHER, VALUE_DEFINE },
	{ "-U", FORM_EITHER, VALUE_UNDEFINE },
	{ "-I", FORM_EITHER, VALUE_INCLUDE_DIR },
	{ "-isystem", FORM_EITHER, VALUE_SYSTEM_DIR },
	{ "-iquote", FORM_EITHER, VALUE_QUOTE_DIR },
	{ "-idirafter", FORM_EITHER, VALUE_AFTER_DIR },
	{ "-include", FORM_NEXT, VALUE_FORCED_INCLUDE },
	{ "-imacros", FORM_NEXT, VALUE_MACRO_INCLUDE },
	{ "-L", FORM_EITHER, VALUE_LIBRARY_DIR },
	{ "-l", FORM_EITHER, VALUE_LIBRARY },
	{ "-o", FORM_EITHER, VALUE_OUTPUT },
	{ "-R", FORM_EITHER, VALUE_RUNPATH },
	{ "-x", FORM_EITHER, VALUE_LANGUAGE },
	{ "-MF", FORM_EITHER, VALUE_DEPENDENCY_FILE },
	{ "-MT", FORM_EITHER, VALUE_DEPENDENCY_TARGET },
	{ "-MQ", FORM_EITHER, VALUE_DEPENDENCY_QUOTED_TARGET },
	{ "-Xassembler", FORM_NEXT, VALUE_ASSEMBLER_WORD },
	{ "-Wa,", FORM_ATTACHED, VALUE_ASSEMBLER_LIST },
	{ "-Xlinker", FORM_NEXT, VALUE_LINKER_WORD },
	{ "-Wl,", FORM_ATTACHED, VALUE_LINKER_LIST },
	{ "-u", FORM_EITHER, VALUE_LINKER_UNDEF },
	{ "-e", FORM_NEXT, VALUE_LINKER_ENTRY },
	{ "-Wp,", FORM_ATTACHED, VALUE_PREPROCESSOR_LIST },
	{ "--sysroot=", FORM_ATTACHED, VALUE_SYSROOT },
	{ "--sysroot", FORM_NEXT, VALUE_SYSROOT },
	{ "--target=", FORM_ATTACHED, VALUE_TARGET },
	{ "--target", FORM_NEXT, VALUE_TARGET },
	{ "-target", FORM_NEXT, VALUE_TARGET },
	{ "-std=", FORM_ATTACHED, VALUE_STANDARD },
	{ "-fvisibility=", FORM_ATTACHED, VALUE_VISIBILITY },
	{ "-fzcc-pass=", FORM_ATTACHED, VALUE_ZCC_PASS },
	{ "-fno-zcc-pass=", FORM_ATTACHED, VALUE_ZCC_NO_PASS },
	{ "-fzcc-opt-range=", FORM_ATTACHED, VALUE_ZCC_OPT_RANGE },
	{ "-Wframe-larger-than=", FORM_ATTACHED, VALUE_FRAME_LIMIT },
	{ "-Werror=frame-larger-than=", FORM_ATTACHED, VALUE_FRAME_LIMIT_ERROR },
	{ "-Wno-frame-larger-than=", FORM_ATTACHED, VALUE_NO_FRAME_LIMIT }
};

static int parse_word(struct ccd_options *options, struct parse_state *state, int argc, char **argv, int *index, struct zc_diag *diag);
static int apply_flag(struct ccd_options *options, struct parse_state *state, enum flag_action action, struct zc_diag *diag);
static int apply_value(struct ccd_options *options, struct parse_state *state, enum value_action action, const char *value, struct zc_diag *diag);
static int apply_dump_letters(struct ccd_options *options, const char *word, struct zc_diag *diag);
static void set_mode(struct ccd_options *options, enum ccd_mode mode);
static void add_dependency_target(struct ccd_options *options, const char *value, int quoted);
static int parse_target(struct ccd_options *options, const char *value, struct zc_diag *diag);
static int parse_visibility(struct ccd_options *options, const char *value, struct zc_diag *diag);
static int parse_optimize_word(struct ccd_options *options, int argc, char **argv, int *index, struct zc_diag *diag);
static int parse_link_kind_word(struct ccd_options *options, int argc, char **argv, int *index, struct zc_diag *diag);
static int parse_machine_word(struct parse_state *state, const char *word);
static void parse_default_flags(struct ccd_options *options, struct parse_state *state, struct zc_diag *diag);
static int machine_word_applies(const struct parse_state *state, const struct machine_word *word, const struct zc_target *target);
static void apply_machine_words(struct ccd_options *options, const struct parse_state *state, struct zc_diag *diag);
static int apply_machine_word(const struct zc_target *target, const char *word, unsigned *features, struct zc_diag *diag);
static int apply_lp64_word(const struct zc_target *target, const char *word, unsigned *features, struct zc_diag *diag);
static int apply_i386_word(const char *word, unsigned *features, struct zc_diag *diag);
static int apply_ppc32_word(const char *word, struct zc_diag *diag);
static int apply_ppc64_word(const char *word, struct zc_diag *diag);
static int apply_m68k_word(const char *word, unsigned *features, struct zc_diag *diag);
static int i386_level(const char *name, unsigned *level);
static int name_in_list(const char *name, const char *const *list, size_t count);
static void check_abis(const struct ccd_options *options, const struct parse_state *state, struct zc_diag *diag);
static int uses_riscv64_soft_abi(const struct ccd_options *options, const struct parse_state *state);
static void check_cpu_options(const struct ccd_options *options, const struct parse_state *state, struct zc_diag *diag);
static enum arm64_extension_status check_arm64_extensions(const char *text, const char **unsupported);
static void check_arm64_march(const char *value, struct zc_diag *diag);
static void check_arm64_mcpu(const char *value, struct zc_diag *diag);
static void check_riscv64_march(const char *value, int soft_float, struct zc_diag *diag);
static void check_riscv64_mcpu(const char *value, struct zc_diag *diag);
static int riscv64_march_has_c(const char *value);
static int riscv64_forbids_c(const struct ccd_options *options, const struct parse_state *state, struct zc_diag *diag);
static enum zc_tune riscv64_tune(const struct ccd_options *options, const struct parse_state *state);
static const char *skip_isa_version(const char *text);
static int read_source_epoch(struct ccd_options *options);
static int uses_target_files(const struct ccd_options *options);
static int has_prefix(const char *word, const char *prefix);
static int parse_meaning_word(struct parse_state *state, const char *word);
static void check_meaning_words(const struct ccd_options *options, const struct parse_state *state, struct zc_diag *diag);
static int same_name_ignoring_case(const char *left, const char *right);
static int charset_is_one_of(const char *word, const char *const *names, size_t count);

static int option_argument(int argc, char **argv, int *index, const char *option, const char **value, struct zc_diag *diag);
static int parse_standard(struct ccd_options *options, const char *value, struct zc_diag *diag);
static int parse_optimize(struct ccd_options *options, const char *value, struct zc_diag *diag);
static void set_optimize(struct ccd_options *options, int level, int size);
static int parse_zcc_pass(const char *option, const char *name, uint32_t *wanted, uint32_t *unwanted, struct zc_diag *diag);
static int parse_opt_range(struct ccd_options *options, const char *value, struct zc_diag *diag);
static int parse_frame_limit(struct ccd_options *options, const char *option_name, const char *value, struct zc_diag *diag);
static int read_function_number(const char **cursor, uint32_t *number);
static int parse_language(struct ccd_options *options, const char *value, enum ccd_language *language, struct zc_diag *diag);
static void split_list(struct ccd_options *options, const char *list, struct zc_vec *words);
static void split_linker_words(struct ccd_options *options, const char *list);
static void add_linker_word(struct ccd_options *options, const char *word);
static int apply_preprocessor_list(struct ccd_options *options, struct parse_state *state, const char *list, struct zc_diag *diag);
static int accepted_and_ignored(const char *word);
static void add_operand(struct ccd_options *options, enum ccd_operand_kind kind, const char *text, enum ccd_language language);

/*
 * Initializes options for utility with the defaults: link, dynamic, -O1, C17 for cc (C89 for c89), no sysroot given; c89 is pedantic by default; strict (__STRICT_ANSI__) for every utility but cc.
 */
void
ccd_options_init(
	struct ccd_options *options,
	enum ccd_utility utility,
	const char *program)
{
	/* Starts with every switch off and every string absent. */
	memset(options, 0, sizeof(*options));

	/* The defaults every utility shares: link a dynamic program, optimized, in C89 (cc and the later utilities change it below). */
	options->utility = utility;
	options->program = program;
	options->mode = CCD_MODE_LINK;
	options->link_kind = CCD_LINK_DYNAMIC;
	options->standard = PP_STD_C89;
	options->optimize = 1;
	options->optimize_level = 1;
	options->opt_first = 1;
	options->opt_last = IR_NONE;
	options->allow_bool = 1;
	options->warn_unknown_pragmas = -1;
	options->trigraphs = -1;
	options->default_flags = ccd_default_machine_flags();

	/* cc takes the place clang had, whose default is C17; c89 stays in C89. */
	if (utility == CCD_UTILITY_CC)
		options->standard = PP_STD_C17;

	/* The utilities of the later standards start in their own language. */
	if (utility == CCD_UTILITY_C99)
		options->standard = PP_STD_C99;
	if (utility == CCD_UTILITY_C11)
		options->standard = PP_STD_C11;
	if (utility == CCD_UTILITY_C17)
		options->standard = PP_STD_C17;
	if (utility == CCD_UTILITY_C23)
		options->standard = PP_STD_C23;

	/* Every utility but cc is ISO C as its name says; cc without -std= is not strict, as the cc of other compilers. */
	options->strict_ansi = 1;
	if (utility == CCD_UTILITY_CC)
		options->strict_ansi = 0;

	/* c89 warns about every extension of its own code by default. */
	if (utility == CCD_UTILITY_C89)
		options->pedantic = 1;

	/* The collections the command line fills. */
	zc_vec_init(&options->operands, sizeof(struct ccd_operand));
	zc_vec_init(&options->include_dirs, sizeof(const char *));
	zc_vec_init(&options->system_dirs, sizeof(const char *));
	zc_vec_init(&options->quote_dirs, sizeof(const char *));
	zc_vec_init(&options->after_dirs, sizeof(const char *));
	zc_vec_init(&options->forced_includes, sizeof(const char *));
	zc_vec_init(&options->macro_includes, sizeof(const char *));
	zc_vec_init(&options->library_dirs, sizeof(const char *));
	zc_vec_init(&options->runpath_dirs, sizeof(const char *));
	zc_vec_init(&options->assembler_words, sizeof(const char *));
	zc_vec_init(&options->assembler_include_dirs, sizeof(const char *));
	zc_vec_init(&options->defines, sizeof(struct pp_define));
	zc_arena_init(&options->arena, 0);
}

/*
 * Frees the vectors and the arena of options.
 */
void
ccd_options_free(
	struct ccd_options *options)
{
	/* Releases every collection; the strings they point at belong to argv or to the arena. */
	zc_vec_free(&options->operands);
	zc_vec_free(&options->include_dirs);
	zc_vec_free(&options->system_dirs);
	zc_vec_free(&options->quote_dirs);
	zc_vec_free(&options->after_dirs);
	zc_vec_free(&options->forced_includes);
	zc_vec_free(&options->macro_includes);
	zc_vec_free(&options->library_dirs);
	zc_vec_free(&options->runpath_dirs);
	zc_vec_free(&options->assembler_words);
	zc_vec_free(&options->assembler_include_dirs);
	zc_vec_free(&options->defines);
	zc_arena_free(&options->arena);
}

/*
 * Reads argv[1..] into options.
 *
 * The argv strings must live as long as options.  Every usage error is
 * diagnosed, and parsing goes on to report them all.  Returns 0, or -1
 * after usage errors.
 *
 * Values referenced: the option and operand syntax of the C compiler
 * utility in POSIX.1-2024 (c17: -c -D -E -g -I -L -l -O -o -s -U -B -G -R),
 * and the traditional cc options the tree's makefiles use.
 */
int
ccd_parse_options(
	struct ccd_options *options,
	int argc,
	char **argv,
	struct zc_diag *diag)
{
	struct parse_state state;
	unsigned long errors_before;
	int soft_float;
	int forbids_c;
	int index;

	/* Starts the parser: no -x yet, options still allowed. */
	errors_before = diag->error_count;
	memset(&state, 0, sizeof(state));
	state.language = CCD_LANG_BY_SUFFIX;
	zc_vec_init(&state.abis, sizeof(const char *));
	zc_vec_init(&state.machine, sizeof(struct machine_word));

	/* The platform's own options come first, so that the command line overrides them. */
	parse_default_flags(options, &state, diag);

	/* Reads the words in order; a bad word is reported (parse_word counts it in diag) and the next one is read. */
	for (index = 1; index < argc; index++)
		parse_word(options, &state, argc, argv, &index, diag);

	/*
	 * Code that may go into a shared object accesses thread-local storage
	 * by the general-dynamic model: -fPIC and -fpic (until a later
	 * -fno-pic or -fno-PIC), and every -shared or -G.
	 *
	 * Procedure referenced: [TLS] 4 (the access models of thread-local storage
	 * and where each may be used: local-exec and initial-exec only in an
	 * executable, general-dynamic anywhere).
	 */
	options->shared_code = 0;
	if (state.fpic != 0 || state.shared_output != 0)
		options->shared_code = 1;

	/* -fsyntax-only stops after the front end, in place of -c or -S; -E (and -M, -MM) still preprocess only, as other compilers do. */
	if (state.syntax_only != 0 && options->mode != CCD_MODE_PREPROCESS)
		options->mode = CCD_MODE_SYNTAX;

	/* -no-pie asks for a program at a fixed address, which only a static link makes; -static can come later on the line.  The object of -r and a command without a link make no program, so the word is no matter then. */
	if (state.no_pie != 0 && options->mode == CCD_MODE_LINK && options->relocatable == 0 && options->link_kind != CCD_LINK_STATIC)
		zc_error(diag, NULL, "-no-pie is not supported: a dynamic program is always position independent (use -static for a fixed address)");

	/* -mabi= names the ABI of the target, known once the whole line is read. */
	check_abis(options, &state, diag);

	/* -march= and -mcpu= are judged against the target of the whole line too. */
	check_cpu_options(options, &state, diag);

	/* The other -m words decide the features of the target of the whole line. */
	apply_machine_words(options, &state, diag);

	/* The soft-float ABI of riscv64 keeps the code out of the floating-point registers, as -mgeneral-regs-only does. */
	soft_float = uses_riscv64_soft_abi(options, &state);
	if (soft_float != 0)
		options->features |= ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY;

	/* A riscv64 -march= or -mcpu= without the compressed instructions keeps them out of the output and of the assembly text. */
	forbids_c = riscv64_forbids_c(options, &state, diag);
	if (forbids_c != 0)
		options->features |= ZC_FEAT_RISCV_NO_C;

	/* The CPU of -mtune= or -mcpu= chooses the order the instructions are put in. */
	options->tune = riscv64_tune(options, &state);

	/* The -f words that ask for another meaning are judged against the target too. */
	check_meaning_words(options, &state, diag);

	/* Link-time optimization, which changes no meaning, is not refused: the work says that there is none. */
	options->lto_word = NULL;
	if (state.meaning[MG_LTO] == 1)
		options->lto_word = state.meaning_word[MG_LTO];

	/* The passes of the level, then the -fzcc-pass words, which do not depend on where -O was given. */
	options->passes = ir_passes_for(options->optimize_level, options->optimize_size);
	options->passes |= options->passes_added;
	options->passes &= ~options->passes_removed;

	/* The kept words are judged. */
	zc_vec_free(&state.abis);
	zc_vec_free(&state.machine);

	/* The command line had a usage error. */
	if (diag->error_count != errors_before)
		return -1;

	/* Succeeded: every option and operand is read. */
	return 0;
}

/*
 * Applies the defaults that depend on other options and checks their combinations: 0, or -1 after a usage error.
 */
int
ccd_finish_options(
	struct ccd_options *options,
	struct zc_diag *diag)
{
	const struct ccd_operand *operand;
	unsigned long errors_before;
	enum ccd_language language;
	size_t file_count;
	size_t source_count;
	size_t index;
	int has_dynamic;
	int makes_dynamic;
	int status;

	/* Counts the errors of this call, so that earlier ones do not decide it. */
	errors_before = diag->error_count;

	/* The CPU: the one the command line named, or the one this tool runs on. */
	if (options->target == NULL)
		options->target = zc_target_default();
	if (options->target == NULL)
		zc_error(diag, NULL, "no code can be made for this CPU: give --target");

	/* The target's link: one without a dynamic link yet is static unless the command line chose, and none can be dynamic without a run-time loader. */
	if (options->target != NULL) {
		has_dynamic = ccd_target_has_dynamic_link(options->target);
		if (has_dynamic == 0 && options->link_kind_given == 0 && options->link_kind == CCD_LINK_DYNAMIC)
			options->link_kind = CCD_LINK_STATIC;
	}

	/* Tells whether the link makes a dynamic output: the object of -r is none, whatever the kind of link. */
	makes_dynamic = 0;
	if (options->mode == CCD_MODE_LINK && options->link_kind != CCD_LINK_STATIC && options->relocatable == 0)
		makes_dynamic = 1;

	/* A target without a run-time loader has no dynamic output. */
	if (options->target != NULL && options->target->dynamic_linker == NULL && makes_dynamic != 0)
		zc_error(diag, NULL, "the %s target has no dynamic link: link with -static", options->target->name);

	/* Position independent code: asked for by -fPIC and its kin, and needed by an output that is dynamic. */
	options->pic = 0;
	if (options->link_kind != CCD_LINK_STATIC)
		options->pic = 1;
	if (options->pic_option > 0)
		options->pic = 1;
	if (options->pic_option < 0)
		options->pic = 0;

	/* A const object that holds pointers is read-only data only when the position was stated to be fixed and the command makes no output that the dynamic linker would write it in. */
	options->fixed_address = 0;
	if (options->pic_option < 0 && makes_dynamic == 0)
		options->fixed_address = 1;

	/* The code of i386 and ppc32 is only position independent when asked for, so a dynamic link cannot take code made without. */
	if (options->target != NULL && makes_dynamic != 0 && options->pic == 0) {
		if (options->target->arch == ZC_ARCH_I386 || options->target->arch == ZC_ARCH_PPC32)
			zc_error(diag, NULL, "a dynamic link needs position independent code: do not give -fno-pic or -fno-pie, or link with -static");
	}

#if defined(__ZEDBSD__)
	/* The running system's files are the target's only when the target is the CPU it runs on. */
	if (options->sysroot == NULL && options->target == zc_target_default())
		options->sysroot = "";
#endif

	/* A cross compiler must be told where the target's files are when it needs them. */
	if (options->sysroot == NULL && uses_target_files(options) != 0) {
#if defined(__ZEDBSD__)
		zc_error(diag, NULL, "--sysroot is required: the target is not the CPU this system runs on, so its headers and libraries are not the target's");
#else
		zc_error(diag, NULL, "--sysroot is required: the headers and libraries of this system are not the target's");
#endif
	}

	/* Counts the file operands, and among them the sources, each of which has an output of its own without a link.  The libraries and the linker's words are no matter when the link is not done: builds give the same options to every command. */
	file_count = 0;
	source_count = 0;
	for (index = 0; index < options->operands.count; index++) {
		operand = zc_vec_at(&options->operands, index);
		if (operand->kind != CCD_OPERAND_FILE)
			continue;
		file_count++;
		language = ccd_operand_language(operand);
		if (language != CCD_LANG_LINKER_INPUT)
			source_count++;

		/* The standard input has no suffix to tell its language: only -E (which reads it as C) or -x can. */
		if (strcmp(operand->text, "-") == 0 && operand->language == CCD_LANG_BY_SUFFIX && options->mode != CCD_MODE_PREPROCESS)
			zc_error(diag, NULL, "-E or -x is required when the input is the standard input");
	}

	/* A command with nothing to process is a usage error; -v alone only prints the version. */
	if (file_count == 0) {
		if (options->verbose == 0 || options->operands.count != 0)
			zc_error(diag, NULL, "no input files");
	}

	/* One output name cannot stand for several outputs, and the old file would be overwritten; -fsyntax-only writes none, and neither does a file for the linker. */
	if (options->mode != CCD_MODE_LINK && options->mode != CCD_MODE_SYNTAX && options->output != NULL && source_count > 1)
		zc_error(diag, NULL, "-o cannot be used with -c, -S or -E and more than one source file");

	/* One link makes one kind of output: an object or a shared object. */
	if (options->mode == CCD_MODE_LINK && options->link_kind == CCD_LINK_SHARED && options->relocatable != 0)
		zc_error(diag, NULL, "-r cannot be used with -shared: the output is an object or a shared object");

	/* A shared object has no default name. */
	if (options->mode == CCD_MODE_LINK && options->link_kind == CCD_LINK_SHARED && options->relocatable == 0 && options->output == NULL)
		zc_error(diag, NULL, "a shared object needs a name: give -o");

	/* The translation date the build asks for. */
	status = read_source_epoch(options);
	if (status != 0)
		zc_warning(diag, NULL, "SOURCE_DATE_EPOCH is not a number of seconds: ignored");

	/* The usage errors of this call. */
	if (diag->error_count != errors_before)
		return -1;

	/* Succeeded: the options are consistent. */
	return 0;
}

/*
 * Returns how an operand is treated: its -x, or its suffix.
 */
enum ccd_language
ccd_operand_language(
	const struct ccd_operand *operand)
{
	const char *suffix;

	/* A language chosen with -x wins over the name. */
	if (operand->language != CCD_LANG_BY_SUFFIX)
		return operand->language;

	/* The standard input without -x comes only with -E, which reads it as C. */
	if (strcmp(operand->text, "-") == 0)
		return CCD_LANG_C;

	/* The suffixes of the sources; every other file goes to the linker. */
	suffix = zc_path_suffix(operand->text);
	if (strcmp(suffix, ".c") == 0)
		return CCD_LANG_C;
	if (strcmp(suffix, ".i") == 0)
		return CCD_LANG_PREPROCESSED;
	if (strcmp(suffix, ".h") == 0)
		return CCD_LANG_HEADER;
	if (strcmp(suffix, ".s") == 0)
		return CCD_LANG_ASM;
	if (strcmp(suffix, ".S") == 0 || strcmp(suffix, ".sx") == 0)
		return CCD_LANG_ASM_CPP;

	/* An object, an archive, a shared object, or any other name. */
	return CCD_LANG_LINKER_INPUT;
}

/* Reads the argument of an option: attached (-Idir) or the next word (-I dir). */
static int
option_argument(
	int argc,
	char **argv,
	int *index,
	const char *option,
	const char **value,
	struct zc_diag *diag)
{
	const char *word;
	size_t length;

	/* The rest of the word after the option's spelling is the argument. */
	word = argv[*index];
	length = strlen(option);
	if (word[length] != '\0') {
		*value = word + length;
		return 0;
	}

	/* The option stands alone: its argument is the next word. */
	if (*index + 1 >= argc) {
		zc_error(diag, NULL, "option %s needs an argument", option);
		return -1;
	}
	*index = *index + 1;
	*value = argv[*index];

	/* Succeeded: *value is the argument. */
	return 0;
}

/* Reads the value of -std=. */
static int
parse_standard(
	struct ccd_options *options,
	const char *value,
	struct zc_diag *diag)
{
	static const struct {
		const char *name;
		enum pp_standard standard;
		int strict;
	} names[] = {
		{ "c89", PP_STD_C89, 1 },
		{ "c90", PP_STD_C89, 1 },
		{ "iso9899:1990", PP_STD_C89, 1 },
		{ "c99", PP_STD_C99, 1 },
		{ "iso9899:1999", PP_STD_C99, 1 },
		{ "c11", PP_STD_C11, 1 },
		{ "c1x", PP_STD_C11, 1 },
		{ "iso9899:2011", PP_STD_C11, 1 },
		{ "c17", PP_STD_C17, 1 },
		{ "c18", PP_STD_C17, 1 },
		{ "iso9899:2017", PP_STD_C17, 1 },
		{ "iso9899:2018", PP_STD_C17, 1 },
		{ "c23", PP_STD_C23, 1 },
		{ "c2x", PP_STD_C23, 1 },
		{ "iso9899:2024", PP_STD_C23, 1 },
		{ "gnu89", PP_STD_C89, 0 },
		{ "gnu90", PP_STD_C89, 0 },
		{ "gnu99", PP_STD_C99, 0 },
		{ "gnu11", PP_STD_C11, 0 },
		{ "gnu1x", PP_STD_C11, 0 },
		{ "gnu17", PP_STD_C17, 0 },
		{ "gnu18", PP_STD_C17, 0 },
		{ "gnu23", PP_STD_C23, 0 },
		{ "gnu2x", PP_STD_C23, 0 }
	};
	size_t index;
	int comparison;

	/* Looks the name up in the table. */
	for (index = 0; index < ZC_COUNTOF(names); index++) {
		comparison = strcmp(value, names[index].name);
		if (comparison != 0)
			continue;

		/* The GNU dialects are names of cc only: the other utilities are ISO C and do not know them. */
		if (names[index].strict == 0 && options->utility != CCD_UTILITY_CC)
			break;

		/* The POSIX utilities accept the one standard they are named for and nothing else. */
		if (options->utility == CCD_UTILITY_C89 && names[index].standard != PP_STD_C89) {
			zc_error(diag, NULL, "-std=%s is not accepted by c89: only c89, c90 and iso9899:1990 are", value);
			return -1;
		}
		if (options->utility == CCD_UTILITY_C99 && names[index].standard != PP_STD_C99) {
			zc_error(diag, NULL, "-std=%s is not accepted by c99: only c99 and iso9899:1999 are", value);
			return -1;
		}
		if (options->utility == CCD_UTILITY_C11 && names[index].standard != PP_STD_C11) {
			zc_error(diag, NULL, "-std=%s is not accepted by c11: only c11, c1x and iso9899:2011 are", value);
			return -1;
		}
		if (options->utility == CCD_UTILITY_C17 && names[index].standard != PP_STD_C17) {
			zc_error(diag, NULL, "-std=%s is not accepted by c17: only c17, c18, iso9899:2017 and iso9899:2018 are", value);
			return -1;
		}
		if (options->utility == CCD_UTILITY_C23 && names[index].standard != PP_STD_C23) {
			zc_error(diag, NULL, "-std=%s is not accepted by c23: only c23, c2x and iso9899:2024 are", value);
			return -1;
		}
		options->standard = names[index].standard;
		options->strict_ansi = names[index].strict;

		/* As in gcc and clang, a later -std= takes back an earlier -trigraphs, -ftrigraphs or -fno-trigraphs. */
		options->trigraphs = -1;
		return 0;
	}

	/* A name of no standard, or a GNU dialect given to a utility other than cc. */
	zc_error(diag, NULL, "unknown language standard `%s'", value);
	return -1;
}

/* Reads the value of -fvisibility=, the visibility of the definitions that name none; the last one wins. */
static int
parse_visibility(
	struct ccd_options *options,
	const char *value,
	struct zc_diag *diag)
{
	static const struct {
		const char *name;
		unsigned visibility;
	} names[] = {
		{ "default", ZC_STV_DEFAULT },
		{ "hidden", ZC_STV_HIDDEN },
		{ "protected", ZC_STV_PROTECTED },
		{ "internal", ZC_STV_INTERNAL }
	};
	size_t index;

	/* The four ELF visibilities are the values. */
	for (index = 0; index < ZC_COUNTOF(names); index++) {
		if (strcmp(value, names[index].name) == 0) {
			options->default_visibility = names[index].visibility;
			return 0;
		}
	}

	/* Any other value is not a visibility. */
	zc_error(diag, NULL, "unknown visibility `%s' for -fvisibility=", value);
	return -1;
}

/* Reads the level of -O; the last one wins. */
static int
parse_optimize(
	struct ccd_options *options,
	const char *value,
	struct zc_diag *diag)
{
	int level;
	int size;

	ZC_UNUSED_PARAMETER(diag);

	/* The empty level, 1, g and any unknown word are -O1. */
	level = 1;
	size = 0;

	/* 0 turns the optimizer off; 2, 3 and fast are -O2; s and z are -O2 for size. */
	if (strcmp(value, "0") == 0) {
		level = 0;
	} else if (strcmp(value, "2") == 0) {
		level = 2;
	} else if (strcmp(value, "3") == 0) {
		level = 2;
	} else if (strcmp(value, "fast") == 0) {
		level = 2;
	} else if (strcmp(value, "s") == 0) {
		level = 2;
		size = 1;
	} else if (strcmp(value, "z") == 0) {
		level = 2;
		size = 1;
	}

	set_optimize(options, level, size);

	/* Succeeded: every level is understood. */
	return 0;
}

/* Records the level of the last -O and whether it asked for size. */
static void
set_optimize(
	struct ccd_options *options,
	int level,
	int size)
{
	/* Every level above 0 runs the -O1 passes. */
	options->optimize = 0;
	if (level > 0)
		options->optimize = 1;

	options->optimize_level = level;
	options->optimize_size = size;
}

/*
 * Reads the pass name of -fzcc-pass= or -fno-zcc-pass= and moves its bit to
 * the set wanted and out of the set unwanted, so that the last word for a
 * pass wins; 0, or -1 after a usage error.
 */
static int
parse_zcc_pass(
	const char *option,
	const char *name,
	uint32_t *wanted,
	uint32_t *unwanted,
	struct zc_diag *diag)
{
	uint32_t pass;

	/* A name of no pass is an error, so that a misspelt one is not silently nothing. */
	pass = ir_pass_by_name(name);
	if (pass == 0) {
		zc_error(diag, NULL, "unknown pass `%s' for %s", name, option);
		return -1;
	}

	*wanted |= pass;
	*unwanted &= ~pass;

	/* Succeeded: the pass is recorded. */
	return 0;
}

/* Reads the value of -fzcc-opt-range=, "A-B" in decimal; 0, or -1 after a usage error. */
static int
parse_opt_range(
	struct ccd_options *options,
	const char *value,
	struct zc_diag *diag)
{
	const char *cursor;
	uint32_t first;
	uint32_t last;
	int status;
	int good;

	/* Reads the first number, the dash and the last number, with nothing after it. */
	cursor = value;
	good = 0;
	status = read_function_number(&cursor, &first);
	if (status == 0 && *cursor == '-') {
		cursor++;
		status = read_function_number(&cursor, &last);
		if (status == 0 && *cursor == '\0')
			good = 1;
	}

	/* Any other text is not a range. */
	if (good == 0) {
		zc_error(diag, NULL, "bad range `%s' for -fzcc-opt-range= (it is A-B)", value);
		return -1;
	}

	/* A first number above the last is an empty range, which the bisection uses. */
	options->opt_first = first;
	options->opt_last = last;

	/* Succeeded: the range is recorded. */
	return 0;
}

/* Reads decimal digits, at least one, into *number and moves *cursor past them; 0, or -1 without a digit or past 32 bits. */
static int
read_function_number(
	const char **cursor,
	uint32_t *number)
{
	const char *text;
	unsigned long value;
	unsigned long digit;

	/* The number starts with a digit. */
	text = *cursor;
	if (*text < '0' || *text > '9')
		return -1;

	/* Gathers the digits, refusing a value that does not fit in 32 bits. */
	value = 0;
	while (*text >= '0' && *text <= '9') {
		digit = (unsigned long)(*text - '0');
		if (value > (0xffffffffUL - digit) / 10)
			return -1;

		value = value * 10 + digit;
		text++;
	}

	*cursor = text;
	*number = (uint32_t)value;

	/* Succeeded: the number is read. */
	return 0;
}

/* Reads the value of -Wframe-larger-than= or -Werror=frame-larger-than=, a decimal number of bytes that fits in 64 bits; 0, or -1 after a usage error. */
static int
parse_frame_limit(
	struct ccd_options *options,
	const char *option_name,
	const char *value,
	struct zc_diag *diag)
{
	const char *cursor;
	uint64_t limit;
	uint64_t digit;
	uint64_t largest;

	/* Gathers the digits, refusing anything else and a number that does not fit. */
	largest = ~(uint64_t)0;
	limit = 0;
	for (cursor = value; *cursor >= '0' && *cursor <= '9'; cursor++) {
		digit = (uint64_t)(*cursor - '0');
		if (limit > (largest - digit) / 10)
			break;

		limit = limit * 10 + digit;
	}

	/* The whole value has to be digits, at least one of them. */
	if (cursor == value || *cursor != '\0') {
		zc_error(diag, NULL, "bad value `%s' for %s (a number of bytes is needed)", value, option_name);
		return -1;
	}

	options->frame_limit = limit;
	options->has_frame_limit = 1;

	/* Succeeded: the limit is set. */
	return 0;
}

/* Reads the value of -x. */
static int
parse_language(
	struct ccd_options *options,
	const char *value,
	enum ccd_language *language,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);

	/* The languages the driver knows how to treat. */
	if (strcmp(value, "c") == 0) {
		*language = CCD_LANG_C;
		return 0;
	}
	if (strcmp(value, "assembler") == 0) {
		*language = CCD_LANG_ASM;
		return 0;
	}
	if (strcmp(value, "assembler-with-cpp") == 0) {
		*language = CCD_LANG_ASM_CPP;
		return 0;
	}
	/* cpp-output is the name gcc and clang use; c-cpp-output is still taken. */
	if (strcmp(value, "cpp-output") == 0 || strcmp(value, "c-cpp-output") == 0) {
		*language = CCD_LANG_PREPROCESSED;
		return 0;
	}
	if (strcmp(value, "c-header") == 0) {
		*language = CCD_LANG_HEADER;
		return 0;
	}
	if (strcmp(value, "none") == 0) {
		*language = CCD_LANG_BY_SUFFIX;
		return 0;
	}

	/* Any other language (c++, objective-c, ...) is not made. */
	zc_error(diag, NULL, "unknown language `%s' for -x", value);
	return -1;
}

/* Cuts the list of -Wa,a,b,c, -Wl,a,b,c or -Wp,a,b,c at its commas and adds the words to words (const char *); they live in the options' arena. */
static void
split_list(
	struct ccd_options *options,
	const char *list,
	struct zc_vec *words)
{
	const char **slot;
	const char *start;
	const char *end;

	/* Cuts the list at every comma; an empty word between two commas is dropped. */
	start = list;
	for (;;) {
		end = strchr(start, ',');
		if (end == NULL)
			end = start + strlen(start);
		if (end != start) {
			slot = zc_vec_push(words);
			*slot = zc_arena_strndup(&options->arena, start, (size_t)(end - start));
		}
		if (*end == '\0')
			break;
		start = end + 1;
	}
}

/* Adds the words of -Wl,a,b,c to the operands, where the linker's words keep their place among the files. */
static void
split_linker_words(
	struct ccd_options *options,
	const char *list)
{
	struct zc_vec words;
	const char *word;
	size_t index;

	/* Each word is one for the linker. */
	zc_vec_init(&words, sizeof(const char *));
	split_list(options, list, &words);
	for (index = 0; index < words.count; index++) {
		word = *(const char *const *)zc_vec_at(&words, index);
		add_linker_word(options, word);
	}
	zc_vec_free(&words);
}

/*
 * Adds one word of -Wl or -Xlinker to the operands.
 *
 * A -l (its name attached, or in the next word) is a library operand like the
 * driver's own -l, and a -L is a directory like the driver's own, so that the
 * same search finds the library.  -static is -Bstatic to a linker, about the
 * libraries after it; it is passed on in that spelling, since the ld program
 * takes -static for the kind of its output.
 */
static void
add_linker_word(
	struct ccd_options *options,
	const char *word)
{
	struct ccd_operand *last;
	const char **directory;
	int differs;

	/* Gives the word to a -l or -L, or their long names, that stood alone just before, as its name or directory. */
	if (options->operands.count > 0) {
		last = zc_vec_at(&options->operands, options->operands.count - 1);
		differs = strcmp(last->text, "-l");
		if (differs != 0)
			differs = strcmp(last->text, "--library");
		if (last->kind == CCD_OPERAND_LINKER_ARGUMENT && differs == 0) {
			last->kind = CCD_OPERAND_LIBRARY;
			last->text = word;
			return;
		}

		/* A directory has no place among the operands, so the waiting -L leaves them. */
		differs = strcmp(last->text, "-L");
		if (differs != 0)
			differs = strcmp(last->text, "--library-path");
		if (last->kind == CCD_OPERAND_LINKER_ARGUMENT && differs == 0) {
			options->operands.count--;
			directory = zc_vec_push(&options->library_dirs);
			*directory = word;
			return;
		}
	}

	/* Takes a -l with its name as a library. */
	differs = strncmp(word, "-l", 2);
	if (differs == 0 && word[2] != '\0') {
		add_operand(options, CCD_OPERAND_LIBRARY, word + 2, CCD_LANG_BY_SUFFIX);
		return;
	}
	differs = strncmp(word, "--library=", 10);
	if (differs == 0) {
		add_operand(options, CCD_OPERAND_LIBRARY, word + 10, CCD_LANG_BY_SUFFIX);
		return;
	}

	/* Takes a -L with its directory as one to search. */
	differs = strncmp(word, "-L", 2);
	if (differs == 0 && word[2] != '\0') {
		directory = zc_vec_push(&options->library_dirs);
		*directory = word + 2;
		return;
	}
	differs = strncmp(word, "--library-path=", 15);
	if (differs == 0) {
		directory = zc_vec_push(&options->library_dirs);
		*directory = word + 15;
		return;
	}

	/* Spells the choice of archives in the way that has no other meaning. */
	differs = strcmp(word, "-static");
	if (differs != 0)
		differs = strcmp(word, "--static");
	if (differs == 0)
		word = "-Bstatic";

	/* Any other word is for the linker's own reader. */
	add_operand(options, CCD_OPERAND_LINKER_ARGUMENT, word, CCD_LANG_BY_SUFFIX);
}

/*
 * Reads the words of -Wp,a,b,c as options of the preprocessor.
 *
 * Only the options the driver reads itself are taken: -MD and -MMD (a word
 * after them that is not an option names the dependency file, as -MF does),
 * -MF, -MT, -MQ and -MP, -undef, -C, -CC, -v and -d, -D, -U and -I with the
 * argument attached or in the next word, and -imacros with the argument in the
 * next word.  Any other word is a usage error.  Returns 0, or -1 after a usage
 * error.
 */
static int
apply_preprocessor_list(
	struct ccd_options *options,
	struct parse_state *state,
	const char *list,
	struct zc_diag *diag)
{
	static const struct {
		const char *text;
		enum value_action action;
	} with_argument[] = {
		{ "-MF", VALUE_DEPENDENCY_FILE },
		{ "-MT", VALUE_DEPENDENCY_TARGET },
		{ "-MQ", VALUE_DEPENDENCY_QUOTED_TARGET },
		{ "-D", VALUE_DEFINE },
		{ "-U", VALUE_UNDEFINE },
		{ "-I", VALUE_INCLUDE_DIR }
	};
	static const struct flag_entry alone[] = {
		{ "-MP", FLAG_DEPENDENCIES_PHONY },
		{ "-undef", FLAG_NO_SYSTEM_PREDEFINES },
		{ "-C", FLAG_KEEP_COMMENTS },
		{ "-CC", FLAG_KEEP_ALL_COMMENTS },
		{ "-traditional", FLAG_TRADITIONAL },
		{ "-traditional-cpp", FLAG_TRADITIONAL },
		{ "-v", FLAG_SHOW_INCLUDE_DIRS }
	};
	struct zc_vec words;
	const char *word;
	const char *argument;
	size_t index;
	size_t entry;
	size_t length;
	int comparison;
	int taken;
	int status;
	int result;

	/* Cuts the list at its commas into words (an empty word is dropped). */
	zc_vec_init(&words, sizeof(const char *));
	split_list(options, list, &words);

	/* Reads the words in order. */
	result = 0;
	for (index = 0; index < words.count; index++) {
		word = *(const char *const *)zc_vec_at(&words, index);

		/* -MD and -MMD, with an optional dependency file. */
		comparison = strcmp(word, "-MD");
		if (comparison == 0 || strcmp(word, "-MMD") == 0) {
			if (comparison == 0)
				options->dependencies = CCD_DEPS_ALL;
			else
				options->dependencies = CCD_DEPS_USER;
			if (index + 1 < words.count) {
				argument = *(const char *const *)zc_vec_at(&words, index + 1);
				if (argument[0] != '-') {
					options->dependency_file = argument;
					index++;
				}
			}
			continue;
		}

		/* The options that stand alone. */
		taken = 0;
		for (entry = 0; entry < ZC_COUNTOF(alone); entry++) {
			if (strcmp(word, alone[entry].text) != 0)
				continue;
			status = apply_flag(options, state, alone[entry].action, diag);
			if (status != 0)
				result = -1;
			taken = 1;
			break;
		}
		if (taken != 0)
			continue;

		/* -d and its letters. */
		if (word[0] == '-' && word[1] == 'd') {
			status = apply_dump_letters(options, word, diag);
			if (status != 0)
				result = -1;
			continue;
		}

		/* -imacros, with its file in the next word. */
		if (strcmp(word, "-imacros") == 0) {
			if (index + 1 < words.count) {
				index++;
				argument = *(const char *const *)zc_vec_at(&words, index);
				status = apply_value(options, state, VALUE_MACRO_INCLUDE, argument, diag);
				if (status != 0)
					result = -1;
			} else {
				zc_error(diag, NULL, "option -imacros of -Wp needs an argument");
				result = -1;
			}
			continue;
		}

		/* The options with an argument, attached or in the next word. */
		taken = 0;
		for (entry = 0; entry < ZC_COUNTOF(with_argument); entry++) {
			length = strlen(with_argument[entry].text);
			if (strncmp(word, with_argument[entry].text, length) != 0)
				continue;
			if (word[length] != '\0') {
				argument = word + length;
			} else if (index + 1 < words.count) {
				index++;
				argument = *(const char *const *)zc_vec_at(&words, index);
			} else {
				zc_error(diag, NULL, "option %s of -Wp needs an argument", with_argument[entry].text);
				result = -1;
				taken = 1;
				break;
			}
			status = apply_value(options, state, with_argument[entry].action, argument, diag);
			if (status != 0)
				result = -1;
			taken = 1;
			break;
		}
		if (taken != 0)
			continue;

		/* Anything else is not a preprocessor option the driver reads. */
		zc_error(diag, NULL, "unsupported -Wp option `%s'", word);
		result = -1;
	}

	/* The words are in the arena; the list is not needed. */
	zc_vec_free(&words);
	return result;
}

/*
 * Tells whether the command needs the target's own files under the sysroot:
 * the headers unless -nostdinc or -nostdlibinc, and at a link the start
 * files, the default libraries and the directories -l searches; 1 or 0.
 */
static int
uses_target_files(
	const struct ccd_options *options)
{
	const struct ccd_operand *operand;
	size_t index;

	/* The headers of the library; the freestanding ones that -nostdlibinc leaves are only read when a source names one. */
	if (options->no_standard_includes == 0 && options->no_library_includes == 0)
		return 1;

	/* Nothing else before the link. */
	if (options->mode != CCD_MODE_LINK)
		return 0;

	/* The start files, the default libraries and the libraries named by -l. */
	if (options->no_start_files == 0 || options->no_default_libraries == 0)
		return 1;
	for (index = 0; index < options->operands.count; index++) {
		operand = zc_vec_at(&options->operands, index);
		if (operand->kind == CCD_OPERAND_LIBRARY)
			return 1;
	}

	/* The command names every file it reads. */
	return 0;
}

/*
 * Tells whether word is a -f or -W option that the driver takes and does
 * nothing for: 1 or 0. The -f options that change the meaning are seen first
 * by parse_meaning_word.
 */
static int
accepted_and_ignored(
	const char *word)
{
	static const char *const prefixes[] = {
		"-f", "-W"
	};
	size_t index;
	int matched;

	/* The families: every -f and -W option. */
	for (index = 0; index < ZC_COUNTOF(prefixes); index++) {
		matched = has_prefix(word, prefixes[index]);
		if (matched != 0)
			return 1;
	}

	/* Any other word is not one that is accepted silently. */
	return 0;
}

/* One spelling of a -f option that changes the meaning, the group it belongs to and the value it sets. */
struct meaning_entry {
	const char *text;
	int prefix;			/* 1 when text is the start of the word (it ends with "="), 0 when it is the whole word */
	enum meaning_group group;
	int value;			/* 1 or 2; what each means is in check_meaning_words */
};

/* Every -f spelling that is judged against the target; the last word of a group wins. */
static const struct meaning_entry meaning_table[] = {
	{ "-fsigned-char", 0, MG_CHAR, 1 },
	{ "-fno-unsigned-char", 0, MG_CHAR, 1 },
	{ "-funsigned-char", 0, MG_CHAR, 2 },
	{ "-fno-signed-char", 0, MG_CHAR, 2 },
	{ "-fshort-wchar", 0, MG_SHORT_WCHAR, 1 },
	{ "-fno-short-wchar", 0, MG_SHORT_WCHAR, 2 },
	{ "-fshort-enums", 0, MG_SHORT_ENUMS, 1 },
	{ "-fno-short-enums", 0, MG_SHORT_ENUMS, 2 },
	{ "-fpack-struct", 0, MG_PACK_STRUCT, 1 },
	{ "-fpack-struct=", 1, MG_PACK_STRUCT, 1 },
	{ "-fno-pack-struct", 0, MG_PACK_STRUCT, 2 },
	{ "-funsigned-bitfields", 0, MG_UNSIGNED_BITFIELDS, 1 },
	{ "-fno-signed-bitfields", 0, MG_UNSIGNED_BITFIELDS, 1 },
	{ "-fsigned-bitfields", 0, MG_UNSIGNED_BITFIELDS, 2 },
	{ "-fno-unsigned-bitfields", 0, MG_UNSIGNED_BITFIELDS, 2 },
	{ "-fleading-underscore", 0, MG_LEADING_UNDERSCORE, 1 },
	{ "-fno-leading-underscore", 0, MG_LEADING_UNDERSCORE, 2 },
	{ "-fpcc-struct-return", 0, MG_STRUCT_RETURN, 1 },
	{ "-freg-struct-return", 0, MG_STRUCT_RETURN, 2 },
	{ "-fsingle-precision-constant", 0, MG_SINGLE_PRECISION_CONSTANT, 1 },
	{ "-fno-single-precision-constant", 0, MG_SINGLE_PRECISION_CONSTANT, 2 },
	{ "-ftrapv", 0, MG_TRAPV, 1 },
	{ "-fno-trapv", 0, MG_TRAPV, 2 },
	{ "-fwrapv", 0, MG_TRAPV, 2 },
	{ "-fsanitize=", 1, MG_SANITIZE, 1 },
	{ "-finstrument-functions", 0, MG_INSTRUMENT, 1 },
	{ "-finstrument-functions-after-inlining", 0, MG_INSTRUMENT, 1 },
	{ "-fno-instrument-functions", 0, MG_INSTRUMENT, 2 },
	{ "-fprofile-arcs", 0, MG_PROFILE_ARCS, 1 },
	{ "-fno-profile-arcs", 0, MG_PROFILE_ARCS, 2 },
	{ "-ftest-coverage", 0, MG_TEST_COVERAGE, 1 },
	{ "-fno-test-coverage", 0, MG_TEST_COVERAGE, 2 },
	{ "-fprofile-generate", 0, MG_PROFILE_GENERATE, 1 },
	{ "-fprofile-generate=", 1, MG_PROFILE_GENERATE, 1 },
	{ "-fno-profile-generate", 0, MG_PROFILE_GENERATE, 2 },
	{ "-fprofile-instr-generate", 0, MG_PROFILE_INSTR_GENERATE, 1 },
	{ "-fprofile-instr-generate=", 1, MG_PROFILE_INSTR_GENERATE, 1 },
	{ "-fno-profile-instr-generate", 0, MG_PROFILE_INSTR_GENERATE, 2 },
	{ "-fexec-charset=", 1, MG_EXEC_CHARSET, 1 },
	{ "-fwide-exec-charset=", 1, MG_WIDE_EXEC_CHARSET, 1 },
	{ "-finput-charset=", 1, MG_INPUT_CHARSET, 1 },
	{ "-flto", 0, MG_LTO, 1 },
	{ "-flto=", 1, MG_LTO, 1 },
	{ "-fno-lto", 0, MG_LTO, 2 }
};

/* Records word when it is one of the -f options of meaning_table: 1, or 0 when it is not one. */
static int
parse_meaning_word(
	struct parse_state *state,
	const char *word)
{
	const struct meaning_entry *entry;
	size_t index;
	int comparison;
	int matched;

	/* The first row that fits wins; an exact row needs the whole word, a prefix row only its start. */
	for (index = 0; index < ZC_COUNTOF(meaning_table); index++) {
		entry = &meaning_table[index];
		if (entry->prefix != 0) {
			matched = has_prefix(word, entry->text);
		} else {
			comparison = strcmp(word, entry->text);
			matched = comparison == 0;
		}
		if (matched == 0)
			continue;
		state->meaning[entry->group] = entry->value;
		state->meaning_word[entry->group] = word;
		return 1;
	}

	/* Any other word is not one of them. */
	return 0;
}

/* Compares two names without regard to the case of letters: 1 when equal, 0 when not. */
static int
same_name_ignoring_case(
	const char *left,
	const char *right)
{
	while (*left != '\0' && *right != '\0') {
		if (tolower((unsigned char)*left) != tolower((unsigned char)*right))
			return 0;
		left++;
		right++;
	}
	return *left == *right;
}

/* Tells whether the value after the "=" of word is one of names, in any case: 1 or 0. */
static int
charset_is_one_of(
	const char *word,
	const char *const *names,
	size_t count)
{
	const char *value;
	size_t index;
	int same;

	value = strchr(word, '=');
	if (value == NULL)
		return 0;
	value++;
	for (index = 0; index < count; index++) {
		same = same_name_ignoring_case(value, names[index]);
		if (same != 0)
			return 1;
	}
	return 0;
}

/*
 * Refuses the -f words (the last of each group) that ask for something other
 * than what the target of the command line does.
 */
static void
check_meaning_words(
	const struct ccd_options *options,
	const struct parse_state *state,
	struct zc_diag *diag)
{
	static const char *const utf8_names[] = { "UTF-8", "UTF8" };
	static const char *const utf32_names[] = { "UTF-32", "UTF32", "UCS-4", "UCS4" };
	const struct zc_target *target;
	const char *word;
	const char *wide_name;
	int value;
	int ok;

	/* The target of the command line, or the one this tool runs on; with none, finish_options reports it. */
	target = options->target;
	if (target == NULL)
		target = zc_target_default();
	if (target == NULL)
		return;

	/* Plain char: 1 asks for signed, 2 for unsigned. */
	word = state->meaning_word[MG_CHAR];
	value = state->meaning[MG_CHAR];
	if (value == 1 && target->char_is_signed == 0)
		zc_error(diag, NULL, "`%s' is not supported: plain char is unsigned on %s", word, target->name);
	if (value == 2 && target->char_is_signed != 0)
		zc_error(diag, NULL, "`%s' is not supported: plain char is signed on %s", word, target->name);

	/* The sizes and layouts the target fixes. */
	if (state->meaning[MG_SHORT_WCHAR] == 1)
		zc_error(diag, NULL, "`%s' is not supported: wchar_t is 4 bytes", state->meaning_word[MG_SHORT_WCHAR]);
	if (state->meaning[MG_SHORT_ENUMS] == 1)
		zc_error(diag, NULL, "`%s' is not supported: an enumeration has the size of int", state->meaning_word[MG_SHORT_ENUMS]);
	if (state->meaning[MG_PACK_STRUCT] == 1)
		zc_error(diag, NULL, "`%s' is not supported: members keep their alignment (use __attribute__((packed)))", state->meaning_word[MG_PACK_STRUCT]);
	if (state->meaning[MG_UNSIGNED_BITFIELDS] == 1)
		zc_error(diag, NULL, "`%s' is not supported: a plain int bit-field is signed", state->meaning_word[MG_UNSIGNED_BITFIELDS]);
	if (state->meaning[MG_LEADING_UNDERSCORE] == 1)
		zc_error(diag, NULL, "`%s' is not supported: symbols have no leading underscore", state->meaning_word[MG_LEADING_UNDERSCORE]);

	/* Structure return: only -fpcc-struct-return on i386 is what the target does. */
	value = state->meaning[MG_STRUCT_RETURN];
	if (value != 0) {
		ok = 0;
		if (target->arch == ZC_ARCH_I386 && value == 1)
			ok = 1;
		if (ok == 0)
			zc_error(diag, NULL, "`%s' is not supported: structures are returned as the %s ABI says", state->meaning_word[MG_STRUCT_RETURN], target->name);
	}
	if (state->meaning[MG_SINGLE_PRECISION_CONSTANT] == 1)
		zc_error(diag, NULL, "`%s' is not supported: floating constants have type double", state->meaning_word[MG_SINGLE_PRECISION_CONSTANT]);

	/* The options that ask for instrumented code. */
	if (state->meaning[MG_TRAPV] == 1)
		zc_error(diag, NULL, "`%s' is not supported: the code is not instrumented", state->meaning_word[MG_TRAPV]);
	if (state->meaning[MG_SANITIZE] == 1)
		zc_error(diag, NULL, "`%s' is not supported: the code is not instrumented", state->meaning_word[MG_SANITIZE]);
	if (state->meaning[MG_INSTRUMENT] == 1)
		zc_error(diag, NULL, "`%s' is not supported: the code is not instrumented", state->meaning_word[MG_INSTRUMENT]);
	if (state->meaning[MG_PROFILE_ARCS] == 1)
		zc_error(diag, NULL, "`%s' is not supported: the code is not instrumented", state->meaning_word[MG_PROFILE_ARCS]);
	if (state->meaning[MG_TEST_COVERAGE] == 1)
		zc_error(diag, NULL, "`%s' is not supported: the code is not instrumented", state->meaning_word[MG_TEST_COVERAGE]);
	if (state->meaning[MG_PROFILE_GENERATE] == 1)
		zc_error(diag, NULL, "`%s' is not supported: the code is not instrumented", state->meaning_word[MG_PROFILE_GENERATE]);
	if (state->meaning[MG_PROFILE_INSTR_GENERATE] == 1)
		zc_error(diag, NULL, "`%s' is not supported: the code is not instrumented", state->meaning_word[MG_PROFILE_INSTR_GENERATE]);

	/* The character sets: the source and the execution set are UTF-8, wide strings are UTF-32 of the byte order of the target. */
	word = state->meaning_word[MG_EXEC_CHARSET];
	if (word != NULL) {
		ok = charset_is_one_of(word, utf8_names, ZC_COUNTOF(utf8_names));
		if (ok == 0)
			zc_error(diag, NULL, "`%s' is not supported: the source and execution character sets are UTF-8", word);
	}
	word = state->meaning_word[MG_INPUT_CHARSET];
	if (word != NULL) {
		ok = charset_is_one_of(word, utf8_names, ZC_COUNTOF(utf8_names));
		if (ok == 0)
			zc_error(diag, NULL, "`%s' is not supported: the source and execution character sets are UTF-8", word);
	}
	word = state->meaning_word[MG_WIDE_EXEC_CHARSET];
	if (word != NULL) {
		wide_name = "UTF-32LE";
		if (target->big_endian != 0)
			wide_name = "UTF-32BE";
		ok = charset_is_one_of(word, utf32_names, ZC_COUNTOF(utf32_names));
		if (ok == 0)
			ok = same_name_ignoring_case(strchr(word, '=') + 1, wide_name);
		if (ok == 0)
			zc_error(diag, NULL, "`%s' is not supported: wide strings are UTF-32", word);
	}
}

/* Appends one operand in command-line order. */
static void
add_operand(
	struct ccd_options *options,
	enum ccd_operand_kind kind,
	const char *text,
	enum ccd_language language)
{
	struct ccd_operand *operand;

	/* The operands keep the order of the command line, which decides where a library is searched. */
	operand = zc_vec_push(&options->operands);
	operand->kind = kind;
	operand->text = text;
	operand->language = language;
}

/* Reads the word at argv[*index] (and the next one if it is the option's argument); 0, or -1 after a usage error. */
static int
parse_word(
	struct ccd_options *options,
	struct parse_state *state,
	int argc,
	char **argv,
	int *index,
	struct zc_diag *diag)
{
	const char *word;
	const char *value;
	size_t entry_index;
	size_t length;
	int status;
	int comparison;
	int matched;

	word = argv[*index];

	/* A word that does not start an option, or that follows "--", is a file operand. */
	if (state->only_operands != 0 || word[0] != '-') {
		add_operand(options, CCD_OPERAND_FILE, word, state->language);
		return 0;
	}

	/* "--" ends the options (the utility syntax rule of POSIX). */
	if (strcmp(word, "--") == 0) {
		state->only_operands = 1;
		return 0;
	}

	/* A lone "-" is the standard input: cc reads it as other compilers do, the POSIX utilities do not take it. */
	if (word[1] == '\0') {
		if (options->utility == CCD_UTILITY_CC) {
			add_operand(options, CCD_OPERAND_FILE, word, state->language);
			return 0;
		}
		zc_error(diag, NULL, "the standard input is not accepted as an input file");
		return -1;
	}

	/* The options that stand alone are matched by their whole spelling. */
	for (entry_index = 0; entry_index < ZC_COUNTOF(flag_table); entry_index++) {
		comparison = strcmp(word, flag_table[entry_index].text);
		if (comparison == 0) {
			status = apply_flag(options, state, flag_table[entry_index].action, diag);
			return status;
		}
	}

	/* -d: what -E writes of the macros and the includes, in letters. */
	if (word[1] == 'd') {
		status = apply_dump_letters(options, word, diag);
		return status;
	}

	/* -O: the level is the rest of the word, or the next word when it is one level letter. */
	if (word[1] == 'O') {
		status = parse_optimize_word(options, argc, argv, index, diag);
		return status;
	}

	/* -B names the kind of link; -Bsymbolic-functions and the like belong to the linker. */
	if (word[1] == 'B') {
		status = parse_link_kind_word(options, argc, argv, index, diag);
		return status;
	}

	/* The options with an argument. */
	for (entry_index = 0; entry_index < ZC_COUNTOF(value_table); entry_index++) {
		length = strlen(value_table[entry_index].text);

		/* The argument is the next word of an exact spelling. */
		if (value_table[entry_index].form == FORM_NEXT) {
			comparison = strcmp(word, value_table[entry_index].text);
			if (comparison != 0)
				continue;
			status = option_argument(argc, argv, index, value_table[entry_index].text, &value, diag);
			if (status != 0)
				return -1;
			status = apply_value(options, state, value_table[entry_index].action, value, diag);
			return status;
		}

		/* The others are prefixes. */
		matched = has_prefix(word, value_table[entry_index].text);
		if (matched == 0)
			continue;

		/* The argument is the rest of the word (after "=" or ","), possibly empty. */
		if (value_table[entry_index].form == FORM_ATTACHED) {
			status = apply_value(options, state, value_table[entry_index].action, word + length, diag);
			return status;
		}

		/* The argument is the rest of the word, or the next word. */
		status = option_argument(argc, argv, index, value_table[entry_index].text, &value, diag);
		if (status != 0)
			return -1;
		status = apply_value(options, state, value_table[entry_index].action, value, diag);
		return status;
	}

	/* The -m options: the ABI is checked at the end, the unsupported ones are refused, the others change nothing. */
	if (word[1] == 'm') {
		status = parse_machine_word(state, word);
		return status;
	}

	/* The -f options that change the meaning are kept, judged against the target at the end. */
	matched = parse_meaning_word(state, word);
	if (matched != 0)
		return 0;

	/* The options that are accepted and do nothing: -f... and -W.... */
	matched = accepted_and_ignored(word);
	if (matched != 0)
		return 0;

	/* Anything else is not an option of this utility. */
	zc_error(diag, NULL, "unknown option `%s'", word);
	return -1;
}

/*
 * Reads the letters of -d, as cpp(1) does; 0, or -1 after a usage error.
 *
 * M, D, N and U choose what -E writes of the macros, the last of them
 * counting; I adds the #include lines.  They may be given in one word
 * (-dDI) or in several.
 */
static int
apply_dump_letters(
	struct ccd_options *options,
	const char *word,
	struct zc_diag *diag)
{
	const char *cursor;

	/* -d alone names nothing to write. */
	if (word[2] == '\0') {
		zc_error(diag, NULL, "unknown option `%s'", word);
		return -1;
	}

	/* Takes each letter in turn. */
	for (cursor = word + 2; *cursor != '\0'; cursor++) {
		switch (*cursor) {
		case 'M':
			options->dump_macros = 1;
			options->dump_directives = PP_DUMP_NONE;
			break;
		case 'D':
			options->dump_macros = 0;
			options->dump_directives = PP_DUMP_DEFINES;
			break;
		case 'N':
			options->dump_macros = 0;
			options->dump_directives = PP_DUMP_NAMES;
			break;
		case 'U':
			options->dump_macros = 0;
			options->dump_directives = PP_DUMP_USED;
			break;
		case 'I':
			options->dump_includes = 1;
			break;
		default:
			zc_error(diag, NULL, "unknown option `%s'", word);
			return -1;
		}
	}

	/* Succeeded: the letters are recorded. */
	return 0;
}

/* Carries out an option that stands alone; 0, or -1 after a usage error. */
static int
apply_flag(
	struct ccd_options *options,
	struct parse_state *state,
	enum flag_action action,
	struct zc_diag *diag)
{
	/* Each option sets the field the design gives it. */
	switch (action) {
	case FLAG_COMPILE_ONLY:
		set_mode(options, CCD_MODE_COMPILE);
		break;
	case FLAG_ASSEMBLY_ONLY:
		set_mode(options, CCD_MODE_ASSEMBLY);
		break;
	case FLAG_PREPROCESS_ONLY:
		set_mode(options, CCD_MODE_PREPROCESS);
		break;
	case FLAG_DEBUG:
		options->debug = 1;
		break;
	case FLAG_NO_DEBUG:
		options->debug = 0;
		break;
	case FLAG_ACCEPTED:
		break;
	case FLAG_STRIP:
		options->strip = 1;
		break;
	case FLAG_STATIC:
		options->link_kind = CCD_LINK_STATIC;
		options->link_kind_given = 1;
		break;
	case FLAG_SHARED:
		options->link_kind = CCD_LINK_SHARED;
		options->link_kind_given = 1;
		state->shared_output = 1;
		break;
	case FLAG_PIE:
		options->link_kind = CCD_LINK_DYNAMIC;
		options->link_kind_given = 1;
		break;
	case FLAG_RELOCATABLE:
		/* The object is an input of a later link, which adds the start file and the libraries. */
		options->relocatable = 1;
		options->no_start_files = 1;
		options->no_default_libraries = 1;
		break;
	case FLAG_NO_PIE:
		state->no_pie = 1;
		break;
	case FLAG_PIC:
		options->pic_option = 1;
		break;
	case FLAG_NO_PIC:
		options->pic_option = -1;
		break;
	case FLAG_PIC_SHARED:
		options->pic_option = 1;
		state->fpic = 1;
		break;
	case FLAG_NO_PIC_SHARED:
		options->pic_option = -1;
		state->fpic = 0;
		break;
	case FLAG_NO_STANDARD_INCLUDES:
		options->no_standard_includes = 1;
		break;
	case FLAG_NO_LIBRARY_INCLUDES:
		options->no_library_includes = 1;
		break;
	case FLAG_NO_STANDARD_LIBRARIES:
		options->no_start_files = 1;
		options->no_default_libraries = 1;
		break;
	case FLAG_NO_START_FILES:
		options->no_start_files = 1;
		break;
	case FLAG_NO_DEFAULT_LIBRARIES:
		options->no_default_libraries = 1;
		break;
	case FLAG_ANSI:
		/* -ansi names C90, which c99, c11, c17 and c23 do not translate (the same reason -std=c89 is refused there). */
		if (options->utility == CCD_UTILITY_C99) {
			zc_error(diag, NULL, "-ansi is not accepted by c99: it selects C90");
			return -1;
		}

		if (options->utility == CCD_UTILITY_C11) {
			zc_error(diag, NULL, "-ansi is not accepted by c11: it selects C90");
			return -1;
		}

		if (options->utility == CCD_UTILITY_C17) {
			zc_error(diag, NULL, "-ansi is not accepted by c17: it selects C90");
			return -1;
		}

		if (options->utility == CCD_UTILITY_C23) {
			zc_error(diag, NULL, "-ansi is not accepted by c23: it selects C90");
			return -1;
		}

		options->standard = PP_STD_C89;
		options->strict_ansi = 1;

		/* -ansi is -std=c89, and takes back an earlier -trigraphs, -ftrigraphs or -fno-trigraphs as it does. */
		options->trigraphs = -1;
		break;
	case FLAG_PEDANTIC:
		options->pedantic = 1;
		break;
	case FLAG_PEDANTIC_ERRORS:
		options->pedantic = 1;
		options->pedantic_errors = 1;
		break;
	case FLAG_NO_PEDANTIC:
		options->pedantic = 0;
		options->pedantic_errors = 0;
		break;
	case FLAG_NO_WARNINGS:
		options->no_warnings = 1;
		break;
	case FLAG_WARN_ALL:
		options->warn_all = 1;
		break;
	case FLAG_WARNINGS_ARE_ERRORS:
		options->warnings_are_errors = 1;
		break;
	case FLAG_WARNINGS_ARE_NOT_ERRORS:
		/* The last of -Werror and -Wno-error wins; the errors of -pedantic-errors and of -Werror=newline-eof stay. */
		options->warnings_are_errors = 0;
		break;
	case FLAG_VERBOSE:
		options->verbose = 1;
		break;
	case FLAG_SHOW_INCLUDE_DIRS:
		options->show_include_dirs = 1;
		break;
	case FLAG_PRINT_MACHINE:
		/* The first of the printing options counts, as with other compilers. */
		if (options->print == CCD_PRINT_NONE)
			options->print = CCD_PRINT_MACHINE;
		break;
	case FLAG_PRINT_VERSION:
		if (options->print == CCD_PRINT_NONE)
			options->print = CCD_PRINT_VERSION;
		break;
	case FLAG_PRINT_IDENTITY:
		if (options->print == CCD_PRINT_NONE)
			options->print = CCD_PRINT_IDENTITY;
		break;
	case FLAG_DEPENDENCIES_ALL:
		options->dependencies = CCD_DEPS_ALL;
		break;
	case FLAG_DEPENDENCIES_USER:
		options->dependencies = CCD_DEPS_USER;
		break;
	case FLAG_DEPENDENCIES_PHONY:
		options->dependency_phony = 1;
		break;
	case FLAG_DEPENDENCY_RULE_ALL:
	case FLAG_DEPENDENCY_RULE_USER:
		/* -M and -MM preprocess only, and write the rule in place of the text. */
		set_mode(options, CCD_MODE_PREPROCESS);
		options->dependencies = CCD_DEPS_ALL;
		if (action == FLAG_DEPENDENCY_RULE_USER)
			options->dependencies = CCD_DEPS_USER;
		options->dependency_only = 1;
		break;
	case FLAG_NO_LINE_MARKERS:
		options->no_line_markers = 1;
		break;
	case FLAG_NO_SYSTEM_PREDEFINES:
		options->no_system_predefines = 1;
		break;
	case FLAG_KEEP_COMMENTS:
		if (options->keep_comments == 0)
			options->keep_comments = 1;
		break;
	case FLAG_KEEP_ALL_COMMENTS:
		options->keep_comments = 2;
		break;
	case FLAG_TRADITIONAL:
		options->traditional = 1;
		break;
	case FLAG_EXPORT_DYNAMIC:
		add_operand(options, CCD_OPERAND_LINKER_ARGUMENT, "--export-dynamic", CCD_LANG_BY_SUFFIX);
		break;
	case FLAG_OPENMP:
		options->openmp = 1;
		break;
	case FLAG_NO_OPENMP:
		options->openmp = 0;
		break;
	case FLAG_INLINE:
		options->no_inline = 0;
		break;
	case FLAG_NO_INLINE:
		options->no_inline = 1;
		break;
	case FLAG_FUNCTION_SECTIONS:
		options->function_sections = 1;
		break;
	case FLAG_NO_FUNCTION_SECTIONS:
		options->function_sections = 0;
		break;
	case FLAG_DATA_SECTIONS:
		options->data_sections = 1;
		break;
	case FLAG_NO_DATA_SECTIONS:
		options->data_sections = 0;
		break;
	case FLAG_FRAME_LIMIT_NO_VALUE:
		zc_error(diag, NULL, "-Wframe-larger-than needs a number of bytes, as -Wframe-larger-than=N");
		return -1;
	case FLAG_NO_FRAME_LIMIT:
		options->has_frame_limit = 0;
		options->frame_limit_is_error = 0;
		break;
	case FLAG_NO_FRAME_LIMIT_ERROR:
		options->frame_limit_is_error = 0;
		break;
	case FLAG_FREESTANDING:
		options->freestanding = 1;
		break;
	case FLAG_HOSTED:
		options->freestanding = 0;
		break;
	case FLAG_TRIGRAPHS:
		options->trigraphs = 1;
		break;
	case FLAG_NO_TRIGRAPHS:
		options->trigraphs = 0;
		break;
	case FLAG_WARN_NEWLINE_EOF:
		/* The warning that -Werror=newline-eof made an error stays one. */
		if (options->warn_newline_eof != 2)
			options->warn_newline_eof = 1;
		break;
	case FLAG_NO_WARN_NEWLINE_EOF:
		options->warn_newline_eof = -1;
		break;
	case FLAG_NEWLINE_EOF_IS_ERROR:
		options->warn_newline_eof = 2;
		break;
	case FLAG_NEWLINE_EOF_IS_NO_ERROR:
		/* It takes back -Werror=newline-eof and asks for no warning itself. */
		if (options->warn_newline_eof == 2)
			options->warn_newline_eof = 1;
		break;
	case FLAG_WARN_UNKNOWN_PRAGMAS:
		options->warn_unknown_pragmas = 1;
		break;
	case FLAG_NO_WARN_UNKNOWN_PRAGMAS:
		options->warn_unknown_pragmas = 0;
		break;
	case FLAG_WARN_PRAGMAS:
		options->no_warn_pragmas = 0;
		break;
	case FLAG_NO_WARN_PRAGMAS:
		options->no_warn_pragmas = 1;
		break;
	case FLAG_SYNTAX_ONLY:
		state->syntax_only = 1;
		break;
	case FLAG_ZCC_OPT_LIST:
		options->opt_list = 1;
		break;
	}

	/* Succeeded: the option is applied. */
	return 0;
}

/* Carries out an option with its argument; 0, or -1 after a usage error. */
static int
apply_value(
	struct ccd_options *options,
	struct parse_state *state,
	enum value_action action,
	const char *value,
	struct zc_diag *diag)
{
	struct pp_define *define;
	const char **directory;
	const char **word;
	const char *colon;
	const char *dollar;
	int status;

	/* Each option puts its argument where the design says. */
	switch (action) {
	case VALUE_DEFINE:
		define = zc_vec_push(&options->defines);
		define->undefine = 0;
		define->text = value;
		break;
	case VALUE_UNDEFINE:
		define = zc_vec_push(&options->defines);
		define->undefine = 1;
		define->text = value;
		break;
	case VALUE_INCLUDE_DIR:
		directory = zc_vec_push(&options->include_dirs);
		*directory = value;
		break;
	case VALUE_SYSTEM_DIR:
		directory = zc_vec_push(&options->system_dirs);
		*directory = value;
		break;
	case VALUE_QUOTE_DIR:
		directory = zc_vec_push(&options->quote_dirs);
		*directory = value;
		break;
	case VALUE_AFTER_DIR:
		directory = zc_vec_push(&options->after_dirs);
		*directory = value;
		break;
	case VALUE_FORCED_INCLUDE:
		directory = zc_vec_push(&options->forced_includes);
		*directory = value;
		break;
	case VALUE_MACRO_INCLUDE:
		directory = zc_vec_push(&options->macro_includes);
		*directory = value;
		break;
	case VALUE_PREPROCESSOR_LIST:
		status = apply_preprocessor_list(options, state, value, diag);
		return status;
	case VALUE_LIBRARY_DIR:
		directory = zc_vec_push(&options->library_dirs);
		*directory = value;
		break;
	case VALUE_LIBRARY:
		if (value[0] == '\0') {
			zc_error(diag, NULL, "option -l needs a library name");
			return -1;
		}
		add_operand(options, CCD_OPERAND_LIBRARY, value, CCD_LANG_BY_SUFFIX);
		break;
	case VALUE_OUTPUT:
		options->output = value;
		break;
	case VALUE_RUNPATH:
		colon = strchr(value, ':');
		dollar = strchr(value, '$');
		if (colon != NULL || dollar != NULL) {
			zc_error(diag, NULL, "the directory `%s' of -R must not contain ':' or '$'", value);
			return -1;
		}
		directory = zc_vec_push(&options->runpath_dirs);
		*directory = value;
		break;
	case VALUE_LANGUAGE:
		status = parse_language(options, value, &state->language, diag);
		return status;
	case VALUE_DEPENDENCY_FILE:
		options->dependency_file = value;
		break;
	case VALUE_DEPENDENCY_TARGET:
	case VALUE_DEPENDENCY_QUOTED_TARGET:
		add_dependency_target(options, value, action == VALUE_DEPENDENCY_QUOTED_TARGET);
		break;
	case VALUE_ASSEMBLER_WORD:
		word = zc_vec_push(&options->assembler_words);
		*word = value;
		break;
	case VALUE_ASSEMBLER_LIST:
		split_list(options, value, &options->assembler_words);
		break;
	case VALUE_LINKER_WORD:
		add_linker_word(options, value);
		break;
	case VALUE_LINKER_LIST:
		split_linker_words(options, value);
		break;
	case VALUE_LINKER_UNDEF:
		add_linker_word(options, "-u");
		add_linker_word(options, value);
		break;
	case VALUE_LINKER_ENTRY:
		add_linker_word(options, "-e");
		add_linker_word(options, value);
		break;
	case VALUE_SYSROOT:
		options->sysroot = value;
		break;
	case VALUE_TARGET:
		status = parse_target(options, value, diag);
		return status;
	case VALUE_STANDARD:
		status = parse_standard(options, value, diag);
		return status;
	case VALUE_VISIBILITY:
		status = parse_visibility(options, value, diag);
		return status;
	case VALUE_ZCC_PASS:
		status = parse_zcc_pass("-fzcc-pass=", value, &options->passes_added, &options->passes_removed, diag);
		return status;
	case VALUE_ZCC_NO_PASS:
		status = parse_zcc_pass("-fno-zcc-pass=", value, &options->passes_removed, &options->passes_added, diag);
		return status;
	case VALUE_ZCC_OPT_RANGE:
		status = parse_opt_range(options, value, diag);
		return status;
	case VALUE_FRAME_LIMIT:
		status = parse_frame_limit(options, "-Wframe-larger-than=", value, diag);
		return status;
	case VALUE_FRAME_LIMIT_ERROR:
		/* The limit's warning is an error from here on, whatever -Werror says of the others. */
		status = parse_frame_limit(options, "-Werror=frame-larger-than=", value, diag);
		if (status == 0)
			options->frame_limit_is_error = 1;
		return status;
	case VALUE_NO_FRAME_LIMIT:
		/* -Wno-frame-larger-than= takes no value; any trailing characters are an error. */
		if (value[0] != '\0') {
			zc_error(diag, NULL, "-Wno-frame-larger-than= does not take a value (got `%s')", value);
			return -1;
		}
		options->has_frame_limit = 0;
		options->frame_limit_is_error = 0;
		return 0;
	}

	/* Succeeded: the argument is applied. */
	return 0;
}

/* Records -c, -S or -E: of several the one that stops at the earliest stage counts, in any order, as other compilers do. */
static void
set_mode(
	struct ccd_options *options,
	enum ccd_mode mode)
{
	/* -E stops before the compiling that -S and -c ask for. */
	if (options->mode == CCD_MODE_PREPROCESS)
		return;

	/* -S stops before the assembling that -c asks for. */
	if (options->mode == CCD_MODE_ASSEMBLY && mode == CCD_MODE_COMPILE)
		return;

	/* The option stops no later than the ones before it. */
	options->mode = mode;
}

/* Adds a target of the dependency rule: -MT as written, -MQ quoted for make; the targets build up in order. */
static void
add_dependency_target(
	struct ccd_options *options,
	const char *value,
	int quoted)
{
	struct zc_buf text;

	/* The targets so far, a space, and the new one. */
	zc_buf_init(&text);
	if (options->dependency_target != NULL) {
		zc_buf_puts(&text, options->dependency_target);
		zc_buf_puts(&text, " ");
	}
	if (quoted != 0)
		pp_append_make_name(&text, value);
	else
		zc_buf_puts(&text, value);

	/* The arena keeps the string for the life of the options (the end byte makes the buffer hold data even for an empty target). */
	zc_buf_putc(&text, '\0');
	options->dependency_target = zc_arena_strndup(&options->arena, (const char *)text.data, text.length - 1U);
	zc_buf_free(&text);
}

/* Reads the value of --target: a CPU name, or a triple whose first part is the CPU. */
static int
parse_target(
	struct ccd_options *options,
	const char *value,
	struct zc_diag *diag)
{
	const struct zc_target *target;

	/* Looks the CPU up. */
	target = zc_target_find_triple(value);
	if (target == NULL) {
		zc_error(diag, NULL, "unknown target `%s'", value);
		return -1;
	}
	options->target = target;

	/* Succeeded: the target is chosen. */
	return 0;
}

/* Reads a word that starts with -O: the level follows in the word, or in the next word when that is one level letter; a lone -O is -O1. */
static int
parse_optimize_word(
	struct ccd_options *options,
	int argc,
	char **argv,
	int *index,
	struct zc_diag *diag)
{
	const char *word;
	const char *next;
	const char *known;
	size_t next_length;
	int status;

	/* The level written after the letter, as in -O2. */
	word = argv[*index];
	if (word[2] != '\0') {
		status = parse_optimize(options, word + 2, diag);
		return status;
	}

	/* A lone -O may be followed by its level as a separate word, but only a one-letter level: any other word is an operand. */
	if (*index + 1 < argc) {
		next = argv[*index + 1];
		next_length = strlen(next);
		if (next_length == 1) {
			known = strchr("0123sz", next[0]);
			if (known != NULL) {
				*index = *index + 1;
				status = parse_optimize(options, next, diag);
				return status;
			}
		}
	}

	/* A lone -O is -O1. */
	set_optimize(options, 1, 0);

	/* Succeeded: the level is set. */
	return 0;
}

/* Reads a word that starts with -B: -B dynamic and -B static choose the link, the others (-Bsymbolic) belong to the linker. */
static int
parse_link_kind_word(
	struct ccd_options *options,
	int argc,
	char **argv,
	int *index,
	struct zc_diag *diag)
{
	const char *word;
	const char *value;
	int separate;
	int is_dynamic;
	int is_static;

	/* The words -Bdynamic, -Bstatic and the separate form -B dynamic. */
	word = argv[*index];
	value = word + 2;
	separate = 0;
	if (value[0] == '\0') {
		if (*index + 1 >= argc) {
			zc_error(diag, NULL, "option -B needs an argument");
			return -1;
		}
		*index = *index + 1;
		value = argv[*index];
		separate = 1;
	}
	is_dynamic = strcmp(value, "dynamic");
	is_static = strcmp(value, "static");
	if (separate != 0 && is_dynamic != 0 && is_static != 0) {
		zc_error(diag, NULL, "-B takes dynamic or static, not `%s'", value);
		return -1;
	}
	if (is_dynamic == 0) {
		options->link_kind = CCD_LINK_DYNAMIC;
		options->link_kind_given = 1;
		return 0;
	}
	if (is_static == 0) {
		options->link_kind = CCD_LINK_STATIC;
		options->link_kind_given = 1;
		return 0;
	}

	/* Any other -B word is one of the linker's own (-Bsymbolic-functions). */
	add_operand(options, CCD_OPERAND_LINKER_ARGUMENT, word, CCD_LANG_BY_SUFFIX);

	/* Succeeded: passed on to the linker. */
	return 0;
}

/* Reads a word that starts with -m: -mabi= and every other word are kept for the check at the end, when the target is known. */
static int
parse_machine_word(
	struct parse_state *state,
	const char *word)
{
	struct machine_word *entry;
	const char **abi;
	int matched;

	/* The ABI is compared with the target's once the target is known. */
	matched = has_prefix(word, "-mabi=");
	if (matched != 0) {
		abi = zc_vec_push(&state->abis);
		*abi = word + 6;
		return 0;
	}

	/* Every other word means what the target says: the architecture level, the CPU, the floating point, the width. */
	entry = zc_vec_push(&state->machine);
	entry->text = word;
	entry->from_default = state->in_default;

	/* Succeeded: the word is kept. */
	return 0;
}

/* Reads the platform's default flags (the words of options->default_flags) before the command line. */
static void
parse_default_flags(
	struct ccd_options *options,
	struct parse_state *state,
	struct zc_diag *diag)
{
	char *copy;
	char **words;
	size_t length;
	size_t cursor;
	int count;
	int index;

	/* No default flags is the common case. */
	if (options->default_flags == NULL)
		return;
	if (options->default_flags[0] == '\0')
		return;

	/* Cuts a copy at the spaces; at most half the characters plus one are words, and the first slot is the program name. */
	length = strlen(options->default_flags);
	copy = zc_arena_alloc(&options->arena, length + 1U, 1U);
	memcpy(copy, options->default_flags, length + 1U);
	words = zc_arena_alloc(&options->arena, (length / 2U + 2U) * sizeof(char *), sizeof(char *));
	words[0] = (char *)"cc";
	count = 1;
	cursor = 0;
	while (copy[cursor] != '\0') {
		if (copy[cursor] == ' ') {
			copy[cursor] = '\0';
			cursor++;
			continue;
		}
		words[count] = copy + cursor;
		count++;
		while (copy[cursor] != '\0' && copy[cursor] != ' ')
			cursor++;
	}

	/* Reads them as a command line, marking the -m words as the platform's. */
	state->in_default = 1;
	for (index = 1; index < count; index++)
		parse_word(options, state, count, words, &index, diag);
	state->in_default = 0;

	/* The target they chose: a command line that names another target drops their -m words. */
	state->default_target = options->target;
}

/* Tells whether a -m word counts for target: the platform's words count only for the target they chose. */
static int
machine_word_applies(
	const struct parse_state *state,
	const struct machine_word *word,
	const struct zc_target *target)
{
	/* A word of the command line always counts. */
	if (word->from_default == 0)
		return 1;

	/* The platform's words count when they chose no target, or the one in force. */
	if (state->default_target == NULL)
		return 1;
	if (state->default_target == target)
		return 1;

	/* The command line chose another target. */
	return 0;
}

/*
 * Works out the features of the target from the -m words in order (a later
 * word wins), closes the implications and checks the target accepts them.
 */
static void
apply_machine_words(
	struct ccd_options *options,
	const struct parse_state *state,
	struct zc_diag *diag)
{
	const struct machine_word *word;
	const struct zc_target *target;
	unsigned features;
	size_t index;
	int applies;

	/* The target of the command line, or the one this tool runs on; with none, finish_options reports it. */
	target = options->target;
	if (target == NULL)
		target = zc_target_default();
	if (target == NULL)
		return;

	/* Starts from what the target does when no option says otherwise. */
	features = target->default_features;

	/* Applies each word that counts for this target, in the order of the command line. */
	for (index = 0; index < state->machine.count; index++) {
		word = zc_vec_at(&state->machine, index);
		applies = machine_word_applies(state, word, target);
		if (applies == 0)
			continue;
		apply_machine_word(target, word->text, &features, diag);
	}

	/* A level implies the lower ones, and the m68k coprocessor follows the CPU and the floating point. */
	features = ccd_close_features(target, features);

	/* A bit the target does not take is a usage error (the words above refuse each such option by name). */
	if ((features & ~target->allowed_features) != 0)
		zc_error(diag, NULL, "the options choose a CPU feature the %s target does not have", target->name);
	options->features = features;
}

/* Applies one -m word to the features of target; 0, or -1 after a usage error. */
static int
apply_machine_word(
	const struct zc_target *target,
	const char *word,
	unsigned *features,
	struct zc_diag *diag)
{
	static const char *const harmless[] = {
		"-mno-red-zone", "-mno-outline-atomics", "-mno-relax"
	};
	int found;
	int status;

	/* The words that change nothing on any target. */
	found = name_in_list(word, harmless, ZC_COUNTOF(harmless));
	if (found != 0)
		return 0;

	/* The rest depends on the CPU. */
	switch (target->arch) {
	case ZC_ARCH_I386:
		status = apply_i386_word(word, features, diag);
		return status;
	case ZC_ARCH_PPC32:
		status = apply_ppc32_word(word, diag);
		return status;
	case ZC_ARCH_PPC64:
		status = apply_ppc64_word(word, diag);
		return status;
	case ZC_ARCH_M68K:
		status = apply_m68k_word(word, features, diag);
		return status;
	case ZC_ARCH_X86_64:
	case ZC_ARCH_ARM64:
	case ZC_ARCH_RISCV64:
		break;
	}

	/* x86_64, arm64 and riscv64. */
	status = apply_lp64_word(target, word, features, diag);
	return status;
}

/* Applies one -m word of x86_64, arm64 or riscv64: -march=, -mcpu= and -mtune= are judged elsewhere, -mcmodel= takes the models the code satisfies, -m32 and -msoft-float are refused. */
static int
apply_lp64_word(
	const struct zc_target *target,
	const char *word,
	unsigned *features,
	struct zc_diag *diag)
{
	static const char *const x86_64_no_vector[] = {
		"-mno-sse", "-mno-sse2"
	};
	static const char *const x86_64_present[] = {
		"-msse", "-mmmx", "-mfxsr", "-mfpmath=sse"
	};
	static const char *const x86_64_models[] = {
		"-mcmodel=small", "-mcmodel=kernel"
	};
	static const char *const arm64_models[] = {
		"-mcmodel=small"
	};
	static const char *const riscv64_models[] = {
		"-mcmodel=medium", "-mcmodel=medany"
	};
	const char *const *models;
	const char *model_names;
	size_t model_count;
	int found;
	int matched;
	int different;

	/* x86_64 code without SSE or SSE2 keeps out of the vector registers, as -mgeneral-regs-only does. */
	found = name_in_list(word, x86_64_no_vector, ZC_COUNTOF(x86_64_no_vector));
	if (found != 0 && target->arch == ZC_ARCH_X86_64) {
		*features |= ZC_FEAT_GENERAL_REGS_ONLY;
		return 0;
	}

	/* -msse2 names what every x86_64 has and the code uses: it only takes back an earlier word that keeps out of the vector registers. */
	different = strcmp(word, "-msse2");
	if (different == 0 && target->arch == ZC_ARCH_X86_64) {
		*features &= ~ZC_FEAT_GENERAL_REGS_ONLY;
		return 0;
	}

	/* The words for what every x86_64 has besides change nothing: the floating point is SSE's already, and -msse does not turn SSE2 back on after -mno-sse2. */
	found = name_in_list(word, x86_64_present, ZC_COUNTOF(x86_64_present));
	if (found != 0 && target->arch == ZC_ARCH_X86_64)
		return 0;

	/* Turning off x86_64 units that the code never uses changes nothing. */
	found = name_in_list(word, x86_unused_off, ZC_COUNTOF(x86_unused_off));
	if (found != 0 && target->arch == ZC_ARCH_X86_64)
		return 0;

	/* The CPU selection of these targets is checked by check_cpu_options; -mtune= takes any value. */
	matched = has_prefix(word, "-march=");
	if (matched != 0)
		return 0;
	matched = has_prefix(word, "-mcpu=");
	if (matched != 0)
		return 0;
	matched = has_prefix(word, "-mtune=");
	if (matched != 0)
		return 0;

	/* The target's own width. */
	different = strcmp(word, "-m64");
	if (different == 0)
		return 0;

	/* 32 bit code is another target. */
	different = strcmp(word, "-m32");
	if (different == 0) {
		if (target->arch == ZC_ARCH_X86_64)
			zc_error(diag, NULL, "`%s' is not supported: the target is 64 bit (use --target i386 for 32-bit code)", word);
		else
			zc_error(diag, NULL, "`%s' is not supported: the target is 64 bit with hardware floating point", word);
		return -1;
	}

	/* Code that keeps out of the floating-point and vector registers. */
	different = strcmp(word, "-mgeneral-regs-only");
	if (different == 0) {
		*features |= ZC_FEAT_GENERAL_REGS_ONLY;
		return 0;
	}

	/* The x86_64 long double is the x87 80-bit format, or binary64 as double is; the later word wins. */
	different = strcmp(word, "-mlong-double-64");
	if (different == 0 && target->arch == ZC_ARCH_X86_64) {
		*features |= ZC_FEAT_LONG_DOUBLE_64;
		return 0;
	}
	different = strcmp(word, "-mlong-double-80");
	if (different == 0 && target->arch == ZC_ARCH_X86_64) {
		*features &= ~ZC_FEAT_LONG_DOUBLE_64;
		return 0;
	}
	different = strcmp(word, "-mlong-double-128");
	if (different == 0 && target->arch == ZC_ARCH_X86_64) {
		zc_error(diag, NULL, "`%s' is not supported: long double is binary64 or the x87 80-bit format", word);
		return -1;
	}

	/*
	 * The code model.  The code reaches every symbol relative to the pc or
	 * through the GOT (within 2 GiB on x86_64 and riscv64, 4 GiB on arm64)
	 * and makes no absolute 32-bit address, so it is already what these
	 * models ask for; medium is the newer name of riscv64 medany.
	 */
	matched = has_prefix(word, "-mcmodel=");
	if (matched != 0) {
		/* The models the target's code satisfies, and their names for the message. */
		models = x86_64_models;
		model_count = ZC_COUNTOF(x86_64_models);
		model_names = "small or kernel";
		if (target->arch == ZC_ARCH_ARM64) {
			models = arm64_models;
			model_count = ZC_COUNTOF(arm64_models);
			model_names = "small";
		}
		if (target->arch == ZC_ARCH_RISCV64) {
			models = riscv64_models;
			model_count = ZC_COUNTOF(riscv64_models);
			model_names = "medany";
		}

		/* Looks the word up among the models of the target. */
		found = name_in_list(word, models, model_count);
		if (found != 0)
			return 0;

		/* Any other model needs code this cc does not make. */
		zc_error(diag, NULL, "`%s' is not supported: the code reaches its symbols relative to the pc (-mcmodel=%s)", word, model_names);
		return -1;
	}

	/* riscv64 code reaches thread-local storage only by the traditional sequences, which is what -mtls-dialect=trad asks for. */
	different = strcmp(word, "-mtls-dialect=trad");
	if (different == 0 && target->arch == ZC_ARCH_RISCV64)
		return 0;

	/* The 64-bit targets have hardware floating point only. */
	different = strcmp(word, "-msoft-float");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: the target is 64 bit with hardware floating point", word);
		return -1;
	}

	/* Any other -m option is unknown. */
	zc_error(diag, NULL, "unknown option `%s'", word);
	return -1;
}

/* Applies one -m word of i386: the level, the floating point, the width and the refused SSE family; 0, or -1 after a usage error. */
static int
apply_i386_word(
	const char *word,
	unsigned *features,
	struct zc_diag *diag)
{
	static const char *const ignored[] = {
		"-m32", "-mlong-double-64"
	};
	static const char *const refused_sse[] = {
		"-msse", "-mmmx", "-m3dnow", "-mavx"
	};
	static const char *const sse_off[] = {
		"-mno-sse", "-mno-sse2"
	};
	const char *value;
	unsigned level;
	size_t index;
	int found;
	int matched;
	int status;
	int different;
	int is_march;

	/* Words that change nothing. */
	found = name_in_list(word, ignored, ZC_COUNTOF(ignored));
	if (found != 0)
		return 0;

	/* The level of -march= and -mcpu= (a CPU name is a level name here), and the same names for -mtune=, which only has to be right. */
	is_march = has_prefix(word, "-march=");
	matched = has_prefix(word, "-mcpu=");
	if (is_march != 0 || matched != 0) {
		value = word + 7;
		if (matched != 0)
			value = word + 6;
		status = i386_level(value, &level);
		if (status != 0) {
			zc_error(diag, NULL, "`%s' is not an i386 level: the levels are i386, i486, i586 and i686", word);
			return -1;
		}
		*features &= ~(ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686);
		*features |= level;
		return 0;
	}
	matched = has_prefix(word, "-mtune=");
	if (matched != 0) {
		status = i386_level(word + 7, &level);
		if (status != 0) {
			zc_error(diag, NULL, "`%s' is not an i386 level: the levels are i386, i486, i586 and i686", word);
			return -1;
		}
		return 0;
	}

	/* The floating point: x87 hardware, or soft float. */
	different = strcmp(word, "-msoft-float");
	if (different == 0) {
		*features |= ZC_FEAT_SOFT_FLOAT;
		return 0;
	}
	different = strcmp(word, "-mno-80387");
	if (different == 0) {
		*features |= ZC_FEAT_SOFT_FLOAT;
		return 0;
	}
	different = strcmp(word, "-mhard-float");
	if (different == 0) {
		*features &= ~ZC_FEAT_SOFT_FLOAT;
		return 0;
	}
	different = strcmp(word, "-m80387");
	if (different == 0) {
		*features &= ~ZC_FEAT_SOFT_FLOAT;
		return 0;
	}

	/* Code that keeps out of the floating-point registers. */
	different = strcmp(word, "-mgeneral-regs-only");
	if (different == 0) {
		*features |= ZC_FEAT_GENERAL_REGS_ONLY;
		return 0;
	}

	/* GCC's return-value convention switch is not something this cc makes. */
	different = strcmp(word, "-mno-fp-ret-in-387");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported", word);
		return -1;
	}

	/* long double is binary64. */
	different = strcmp(word, "-mlong-double-80");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: long double is binary64", word);
		return -1;
	}
	different = strcmp(word, "-mlong-double-128");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: long double is binary64", word);
		return -1;
	}

	/* 64 bit code is another target. */
	different = strcmp(word, "-m64");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: the target is 32 bit", word);
		return -1;
	}

	/* Turning the vector units off changes nothing here. */
	found = name_in_list(word, sse_off, ZC_COUNTOF(sse_off));
	if (found != 0)
		return 0;
	found = name_in_list(word, x86_unused_off, ZC_COUNTOF(x86_unused_off));
	if (found != 0)
		return 0;

	/* Turning them on is refused. */
	for (index = 0; index < ZC_COUNTOF(refused_sse); index++) {
		matched = has_prefix(word, refused_sse[index]);
		if (matched != 0) {
			zc_error(diag, NULL, "`%s' is not supported: this cc does not emit SSE or MMX instructions", word);
			return -1;
		}
	}

	/* Any other -m option is unknown. */
	zc_error(diag, NULL, "unknown option `%s'", word);
	return -1;
}

/*
 * Applies one -m word of ppc32; 0, or -1 after a usage error.
 *
 * Values referenced: the 32-bit PowerPC CPU names of the GCC and clang
 * PowerPC options (601 to 750, the G3 and G4 names, 7400 and 7450); the
 * 64-bit names (970, G5, POWER4 and later) are refused for this target.
 */
static int
apply_ppc32_word(
	const char *word,
	struct zc_diag *diag)
{
	static const char *const cpus[] = {
		"ppc", "powerpc", "common", "601", "603", "603e", "604", "604e",
		"750", "g3", "7400", "7450", "g4"
	};
	static const char *const cpus_64[] = {
		"ppc64", "powerpc64", "620", "970", "g5", "power4", "power5",
		"power6", "power7", "power8", "power9", "power10", "rs64", "cell"
	};
	static const char *const ignored[] = {
		"-m32", "-mno-altivec", "-mhard-float", "-msecure-plt", "-msdata=none"
	};
	int found;
	int matched;
	int different;

	/* Words that change nothing. */
	found = name_in_list(word, ignored, ZC_COUNTOF(ignored));
	if (found != 0)
		return 0;

	/* -mtune= takes any value; -mcpu= takes a 32-bit PowerPC name, and every name gives the same code. */
	matched = has_prefix(word, "-mtune=");
	if (matched != 0)
		return 0;
	matched = has_prefix(word, "-mcpu=");
	if (matched != 0) {
		found = name_in_list(word + 6, cpus, ZC_COUNTOF(cpus));
		if (found != 0)
			return 0;
		found = name_in_list(word + 6, cpus_64, ZC_COUNTOF(cpus_64));
		if (found != 0) {
			zc_error(diag, NULL, "`%s' is a 64-bit CPU: the ppc32 target takes only 32-bit PowerPC CPUs", word);
			return -1;
		}
		zc_error(diag, NULL, "`%s' is not a known PowerPC CPU", word);
		return -1;
	}

	/* The refusals. */
	different = strcmp(word, "-maltivec");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: this cc does not emit AltiVec instructions", word);
		return -1;
	}
	different = strcmp(word, "-msoft-float");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: the ppc32 target uses hardware floating point", word);
		return -1;
	}
	different = strcmp(word, "-mbss-plt");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: the ppc32 target uses the secure PLT", word);
		return -1;
	}
	different = strcmp(word, "-m64");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: the target is 32 bit (use --target ppc64 for 64-bit code)", word);
		return -1;
	}
	matched = has_prefix(word, "-msdata=");
	if (matched != 0) {
		zc_error(diag, NULL, "`%s' is not supported: the ppc32 code uses no small data area", word);
		return -1;
	}
	matched = has_prefix(word, "-march=");
	if (matched != 0) {
		zc_error(diag, NULL, "`%s' is not supported on PowerPC: choose the CPU with -mcpu=", word);
		return -1;
	}

	/* Any other -m option is unknown. */
	zc_error(diag, NULL, "unknown option `%s'", word);
	return -1;
}

/*
 * Applies one -m word of ppc64; 0, or -1 after a usage error.
 *
 * Values referenced: the 64-bit PowerPC CPU names of the GCC PowerPC
 * options.  The code is the 970 (PowerPC G5) instruction set whatever the
 * CPU, so a newer CPU only warns.
 */
static int
apply_ppc64_word(
	const char *word,
	struct zc_diag *diag)
{
	static const char *const cpus[] = {
		"ppc64", "powerpc64", "970", "g5", "power4"
	};
	static const char *const newer_cpus[] = {
		"power5", "power6", "power7", "power8", "power9", "power10"
	};
	static const char *const ignored[] = {
		"-m64", "-mno-altivec", "-mno-vsx", "-mhard-float", "-mcmodel=medium"
	};
	int found;
	int matched;
	int different;

	/* Words that change nothing. */
	found = name_in_list(word, ignored, ZC_COUNTOF(ignored));
	if (found != 0)
		return 0;

	/* -mtune= takes any value; -mcpu= takes a 64-bit PowerPC name. */
	matched = has_prefix(word, "-mtune=");
	if (matched != 0)
		return 0;
	matched = has_prefix(word, "-mcpu=");
	if (matched != 0) {
		found = name_in_list(word + 6, cpus, ZC_COUNTOF(cpus));
		if (found != 0)
			return 0;
		found = name_in_list(word + 6, newer_cpus, ZC_COUNTOF(newer_cpus));
		if (found != 0) {
			zc_warning(diag, NULL, "`%s': this cc emits only the 970 instruction set", word);
			return 0;
		}
		zc_error(diag, NULL, "`%s' is not a known 64-bit PowerPC CPU", word);
		return -1;
	}

	/* The refusals. */
	different = strcmp(word, "-maltivec");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: this cc does not emit AltiVec instructions", word);
		return -1;
	}
	different = strcmp(word, "-mvsx");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: this cc does not emit VSX instructions", word);
		return -1;
	}
	different = strcmp(word, "-msoft-float");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: the ppc64 target uses hardware floating point", word);
		return -1;
	}
	different = strcmp(word, "-m32");
	if (different == 0) {
		zc_error(diag, NULL, "`%s' is not supported: the target is 64 bit (use --target ppc32 for 32-bit code)", word);
		return -1;
	}
	matched = has_prefix(word, "-mcmodel=");
	if (matched != 0) {
		zc_error(diag, NULL, "`%s' is not supported: the ppc64 target uses the medium code model", word);
		return -1;
	}
	matched = has_prefix(word, "-march=");
	if (matched != 0) {
		zc_error(diag, NULL, "`%s' is not supported on PowerPC: choose the CPU with -mcpu=", word);
		return -1;
	}

	/* Any other -m option is unknown. */
	zc_error(diag, NULL, "unknown option `%s'", word);
	return -1;
}

/*
 * Applies one -m word of m68k: the 68030 or 68040, and the floating point;
 * 0, or -1 after a usage error.
 *
 * Values referenced: the GCC M680x0 options (-m68030, -m68040, -mcpu=,
 * -march=, -msoft-float, -mhard-float, -m68881, -mno-68881).
 */
static int
apply_m68k_word(
	const char *word,
	unsigned *features,
	struct zc_diag *diag)
{
	const char *value;
	int matched;
	int different;
	int is_030;
	int is_040;

	/* -mtune= takes any value. */
	matched = has_prefix(word, "-mtune=");
	if (matched != 0)
		return 0;

	/* The CPU: -m680xx, or the same names after -mcpu= and -march=. */
	value = NULL;
	matched = has_prefix(word, "-m680");
	if (matched != 0)
		value = word + 2;
	matched = has_prefix(word, "-mcpu=");
	if (matched != 0)
		value = word + 6;
	matched = has_prefix(word, "-march=");
	if (matched != 0)
		value = word + 7;
	if (value != NULL) {
		is_030 = strcmp(value, "68030");
		is_040 = strcmp(value, "68040");
		if (is_030 == 0) {
			*features &= ~ZC_FEAT_M68K_040;
			return 0;
		}
		if (is_040 == 0) {
			*features |= ZC_FEAT_M68K_040;
			return 0;
		}
		zc_error(diag, NULL, "`%s' is not supported: the m68k target takes the 68030 and the 68040", word);
		return -1;
	}

	/* The floating point. */
	different = strcmp(word, "-msoft-float");
	if (different == 0) {
		*features |= ZC_FEAT_SOFT_FLOAT;
		return 0;
	}
	different = strcmp(word, "-mno-68881");
	if (different == 0) {
		*features |= ZC_FEAT_SOFT_FLOAT;
		return 0;
	}
	different = strcmp(word, "-mhard-float");
	if (different == 0) {
		*features &= ~ZC_FEAT_SOFT_FLOAT;
		return 0;
	}
	different = strcmp(word, "-m68881");
	if (different == 0) {
		*features &= ~ZC_FEAT_SOFT_FLOAT;
		return 0;
	}

	/* Any other -m option is unknown. */
	zc_error(diag, NULL, "unknown option `%s'", word);
	return -1;
}

/*
 * Gives the feature bits of an i386 CPU level name: 0, or -1 when the name
 * is not one.
 *
 * Values referenced: GCC's i386 -march= names (i386, i486, i586 or pentium
 * or pentium-mmx, i686 or pentiumpro, pentium2 and pentium3 as 686 CPUs).
 * The code is the same for every CPU of a level.
 */
static int
i386_level(
	const char *name,
	unsigned *level)
{
	static const char *const level_386[] = { "i386" };
	static const char *const level_486[] = { "i486" };
	static const char *const level_586[] = { "i586", "pentium", "pentium-mmx" };
	static const char *const level_686[] = { "i686", "pentiumpro", "pentium2", "pentium3" };
	int found;

	/* Each level in turn, the lowest first. */
	found = name_in_list(name, level_386, ZC_COUNTOF(level_386));
	if (found != 0) {
		*level = 0;
		return 0;
	}
	found = name_in_list(name, level_486, ZC_COUNTOF(level_486));
	if (found != 0) {
		*level = ZC_FEAT_X86_486;
		return 0;
	}
	found = name_in_list(name, level_586, ZC_COUNTOF(level_586));
	if (found != 0) {
		*level = ZC_FEAT_X86_486 | ZC_FEAT_X86_586;
		return 0;
	}
	found = name_in_list(name, level_686, ZC_COUNTOF(level_686));
	if (found != 0) {
		*level = ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686;
		return 0;
	}

	/* Not a level of the i386 target. */
	return -1;
}

/* Tells whether name is one of the strings of list: 1 or 0. */
static int
name_in_list(
	const char *name,
	const char *const *list,
	size_t count)
{
	size_t index;
	int comparison;

	/* Compares with each string. */
	for (index = 0; index < count; index++) {
		comparison = strcmp(name, list[index]);
		if (comparison == 0)
			return 1;
	}

	/* Not in the list. */
	return 0;
}

/* Checks the -mabi= values against the target's ABI: lp64d or lp64 on riscv64, lp64 on arm64, elfv2 on ppc64, none on the others. */
static void
check_abis(
	const struct ccd_options *options,
	const struct parse_state *state,
	struct zc_diag *diag)
{
	const struct zc_target *target;
	const char *abi;
	const char *expected;
	size_t index;

	/* The target of the command line, or the one this tool runs on. */
	target = options->target;
	if (target == NULL)
		target = zc_target_default();

	/* The ABI the target has, if the option exists for it. */
	expected = NULL;
	if (target != NULL && target->arch == ZC_ARCH_ARM64)
		expected = "lp64";
	if (target != NULL && target->arch == ZC_ARCH_RISCV64)
		expected = "lp64d";
	if (target != NULL && target->arch == ZC_ARCH_PPC64)
		expected = "elfv2";

	/* Each -mabi= must name that ABI; riscv64 has the soft-float lp64 besides. */
	for (index = 0; index < state->abis.count; index++) {
		abi = *(const char *const *)zc_vec_at(&state->abis, index);
		if (expected != NULL && strcmp(abi, expected) == 0)
			continue;
		if (target != NULL && target->arch == ZC_ARCH_RISCV64 && strcmp(abi, "lp64") == 0)
			continue;
		zc_error(diag, NULL, "-mabi=%s is not the ABI of the target", abi);
	}
}

/* Tells whether the target is riscv64 and the last -mabi= asks for its soft-float ABI, lp64: 1 or 0. */
static int
uses_riscv64_soft_abi(
	const struct ccd_options *options,
	const struct parse_state *state)
{
	const struct zc_target *target;
	const char *abi;
	int different;

	/* The target of the command line, or the one this tool runs on. */
	target = options->target;
	if (target == NULL)
		target = zc_target_default();
	if (target == NULL || target->arch != ZC_ARCH_RISCV64)
		return 0;

	/* Without -mabi= the ABI is lp64d. */
	if (state->abis.count == 0)
		return 0;

	/* The last word wins. */
	abi = *(const char *const *)zc_vec_at(&state->abis, state->abis.count - 1);
	different = strcmp(abi, "lp64");
	if (different != 0)
		return 0;

	/* Succeeded: the soft-float ABI. */
	return 1;
}

/*
 * Checks the -march= and -mcpu= values against the target: arm64 and
 * riscv64 take only what the code they make runs on; x86_64 takes any
 * value and does nothing with it, and the 32-bit targets and ppc64 judge
 * theirs with the other -m words.
 */
static void
check_cpu_options(
	const struct ccd_options *options,
	const struct parse_state *state,
	struct zc_diag *diag)
{
	const struct machine_word *word;
	const struct zc_target *target;
	const char *value;
	size_t index;
	int applies;
	int matched;
	int soft_float;

	/* The target of the command line, or the one this tool runs on. */
	target = options->target;
	if (target == NULL)
		target = zc_target_default();

	/* Only arm64 and riscv64 judge the values here; the other targets judge every -m word in apply_machine_words. */
	if (target == NULL)
		return;
	if (target->arch != ZC_ARCH_ARM64 && target->arch != ZC_ARCH_RISCV64)
		return;

	/* The soft-float ABI of riscv64 needs no floating-point extension. */
	soft_float = uses_riscv64_soft_abi(options, state);

	/* Each -march= must be an architecture of the target that includes what the code needs. */
	for (index = 0; index < state->machine.count; index++) {
		word = zc_vec_at(&state->machine, index);
		applies = machine_word_applies(state, word, target);
		matched = has_prefix(word->text, "-march=");
		if (applies == 0 || matched == 0)
			continue;
		value = word->text + 7;
		if (target->arch == ZC_ARCH_ARM64)
			check_arm64_march(value, diag);
		else
			check_riscv64_march(value, soft_float, diag);
	}

	/* Each -mcpu= must name a CPU of the target. */
	for (index = 0; index < state->machine.count; index++) {
		word = zc_vec_at(&state->machine, index);
		applies = machine_word_applies(state, word, target);
		matched = has_prefix(word->text, "-mcpu=");
		if (applies == 0 || matched == 0)
			continue;
		value = word->text + 6;
		if (target->arch == ZC_ARCH_ARM64)
			check_arm64_mcpu(value, diag);
		else
			check_riscv64_mcpu(value, diag);
	}
}

/*
 * Checks the "+extension" words that follow an arm64 name: text is "" or
 * starts with "+".  Each extension is a non-empty word of lower-case
 * letters, digits and "-"; "nofp" and "nosimd" are refused because the
 * ABI passes floating point in the FP/SIMD registers, and *unsupported then
 * names the one found.
 */
static enum arm64_extension_status
check_arm64_extensions(
	const char *text,
	const char **unsupported)
{
	const char *start;
	size_t length;

	/* Each "+word" in turn. */
	while (text[0] == '+') {
		text++;
		start = text;
		while ((text[0] >= 'a' && text[0] <= 'z') || (text[0] >= '0' && text[0] <= '9') || text[0] == '-')
			text++;
		length = (size_t)(text - start);

		/* An empty word or a character that is not part of a word. */
		if (length == 0)
			return ARM64_EXTENSION_MALFORMED;
		if (text[0] != '+' && text[0] != '\0')
			return ARM64_EXTENSION_MALFORMED;

		/* The extensions that remove the floating-point registers the ABI uses. */
		if (length == 4 && strncmp(start, "nofp", 4) == 0) {
			*unsupported = "nofp";
			return ARM64_EXTENSION_UNSUPPORTED;
		}
		if (length == 6 && strncmp(start, "nosimd", 6) == 0) {
			*unsupported = "nosimd";
			return ARM64_EXTENSION_UNSUPPORTED;
		}
	}

	/* Every extension is one the code can ignore. */
	return ARM64_EXTENSION_OK;
}

/* Checks an arm64 -march= value: an Armv8-A or Armv9-A name and extensions that keep the FP/SIMD registers. */
static void
check_arm64_march(
	const char *value,
	struct zc_diag *diag)
{
	enum arm64_extension_status status;
	const char *unsupported;
	size_t base_length;
	size_t index;
	int comparison;

	/* The name before the first "+" must be an architecture of the table. */
	base_length = strcspn(value, "+");
	for (index = 0; index < ZC_COUNTOF(arm64_architectures); index++) {
		if (strlen(arm64_architectures[index]) != base_length)
			continue;
		comparison = strncmp(value, arm64_architectures[index], base_length);
		if (comparison == 0)
			break;
	}
	if (index == ZC_COUNTOF(arm64_architectures)) {
		zc_error(diag, NULL, "-march=%s is not an arm64 architecture", value);
		return;
	}

	/* The extensions after it. */
	unsupported = "";
	status = check_arm64_extensions(value + base_length, &unsupported);
	if (status == ARM64_EXTENSION_MALFORMED)
		zc_error(diag, NULL, "-march=%s is not an arm64 architecture: an extension after `+' is empty or malformed", value);
	if (status == ARM64_EXTENSION_UNSUPPORTED)
		zc_error(diag, NULL, "-march=%s: +%s is not supported: the arm64 ABI passes floating point in FP/SIMD registers", value, unsupported);
}

/* Checks an arm64 -mcpu= value: a CPU of the table and extensions that keep the FP/SIMD registers. */
static void
check_arm64_mcpu(
	const char *value,
	struct zc_diag *diag)
{
	enum arm64_extension_status status;
	const char *unsupported;
	size_t base_length;
	size_t index;
	int comparison;

	/* The name before the first "+" must be a CPU of the table. */
	base_length = strcspn(value, "+");
	for (index = 0; index < ZC_COUNTOF(arm64_cpus); index++) {
		if (strlen(arm64_cpus[index]) != base_length)
			continue;
		comparison = strncmp(value, arm64_cpus[index], base_length);
		if (comparison == 0)
			break;
	}
	if (index == ZC_COUNTOF(arm64_cpus)) {
		zc_error(diag, NULL, "-mcpu=%s is not a known arm64 CPU", value);
		return;
	}

	/* The extensions after it. */
	unsupported = "";
	status = check_arm64_extensions(value + base_length, &unsupported);
	if (status == ARM64_EXTENSION_MALFORMED)
		zc_error(diag, NULL, "-mcpu=%s is not a known arm64 CPU: an extension after `+' is empty or malformed", value);
	if (status == ARM64_EXTENSION_UNSUPPORTED)
		zc_error(diag, NULL, "-mcpu=%s: +%s is not supported: the arm64 ABI passes floating point in FP/SIMD registers", value, unsupported);
}

/*
 * Skips the version of a RISC-V ISA extension: digits, and "p" with more
 * digits when a digit follows the "p"; returns the text after it.
 */
static const char *
skip_isa_version(
	const char *text)
{
	/* The major version; without one there is no version at all. */
	if (text[0] < '0' || text[0] > '9')
		return text;
	while (text[0] >= '0' && text[0] <= '9')
		text++;

	/* The minor version, which "p" introduces only when a digit follows it. */
	if (text[0] == 'p' && text[1] >= '0' && text[1] <= '9') {
		text++;
		while (text[0] >= '0' && text[0] <= '9')
			text++;
	}

	/* The text after the version. */
	return text;
}

/*
 * Checks a riscv64 -march= value: the ISA string of the RISC-V ISA manual
 * that starts with rv64i or rv64g, whose extensions include M and A, and F
 * and D unless soft_float is set.
 *
 * Values referenced: the ISA string naming conventions chapter of the
 * RISC-V Instruction Set Manual (the rv64 prefix, the base letter i, e or
 * g, single-letter extensions with optional versions, and "_" separated
 * multi-letter extensions that start with z, s or x; g is imafd with Zicsr
 * and Zifencei).  The code the back end makes needs M (multiply and
 * divide), A (atomics, which the libc objects use), and F and D (floating
 * point, which the lp64d ABI passes in registers; the soft-float lp64 code
 * uses no floating-point register).
 */
static void
check_riscv64_march(
	const char *value,
	int soft_float,
	struct zc_diag *diag)
{
	const char *text;
	int has_m;
	int has_a;
	int has_f;
	int has_d;
	int comparison;

	/* The architecture is 64 bit, with the I base or the G shorthand; E and every other base is a different architecture. */
	comparison = strncmp(value, "rv64", 4);
	if (comparison != 0 || (value[4] != 'i' && value[4] != 'g')) {
		zc_error(diag, NULL, "-march=%s is not a riscv64 architecture", value);
		return;
	}
	text = value + 4;

	/* G means IMAFD. */
	has_m = 0;
	has_a = 0;
	has_f = 0;
	has_d = 0;
	if (text[0] == 'g') {
		has_m = 1;
		has_a = 1;
		has_f = 1;
		has_d = 1;
	}

	/* The base letter and its version, then the single-letter extensions, each with an optional version. */
	text++;
	text = skip_isa_version(text);
	while (text[0] >= 'a' && text[0] <= 'z') {
		if (text[0] == 'm')
			has_m = 1;
		if (text[0] == 'a')
			has_a = 1;
		if (text[0] == 'f')
			has_f = 1;
		if (text[0] == 'd')
			has_d = 1;
		text++;
		text = skip_isa_version(text);
	}

	/* The multi-letter extensions, each after a "_" and starting with z, s or x. */
	while (text[0] == '_') {
		text++;
		if (text[0] != 'z' && text[0] != 's' && text[0] != 'x') {
			zc_error(diag, NULL, "-march=%s is not a riscv64 architecture: an extension after `_' is empty or does not start with z, s or x", value);
			return;
		}
		while ((text[0] >= 'a' && text[0] <= 'z') || (text[0] >= '0' && text[0] <= '9'))
			text++;
	}

	/* Anything else is not part of an ISA string. */
	if (text[0] != '\0') {
		zc_error(diag, NULL, "-march=%s is not a riscv64 architecture", value);
		return;
	}

	/* The code of the soft-float ABI needs M and A alone. */
	if (soft_float != 0) {
		if (has_m == 0 || has_a == 0)
			zc_error(diag, NULL, "-march=%s lacks the M and A extensions the riscv64 code needs", value);
		return;
	}

	/* The code of lp64d needs all four. */
	if (has_m == 0 || has_a == 0 || has_f == 0 || has_d == 0)
		zc_error(diag, NULL, "-march=%s lacks the M, A, F and D extensions the riscv64 code needs", value);
}

/* Checks a riscv64 -mcpu= value: a CPU of the table. */
static void
check_riscv64_mcpu(
	const char *value,
	struct zc_diag *diag)
{
	size_t index;
	int comparison;

	/* The whole value is the name. */
	for (index = 0; index < ZC_COUNTOF(riscv64_cpus); index++) {
		comparison = strcmp(value, riscv64_cpus[index].name);
		if (comparison == 0)
			return;
	}
	zc_error(diag, NULL, "-mcpu=%s is not a known riscv64 CPU", value);
}

/*
 * Tells whether a riscv64 -march= value, already judged good, includes
 * compressed instructions: the single-letter extension c, or a multi-letter
 * extension that starts with zc (zca, zcb, zcd, zce and the like): 1 or 0.
 *
 * Values referenced: the ISA string naming conventions chapter of the
 * RISC-V Instruction Set Manual (single-letter extensions with optional
 * versions, then "_" separated multi-letter extensions, the first of which
 * may follow the letters without "_"; z, s and x begin a multi-letter
 * name).
 */
static int
riscv64_march_has_c(
	const char *value)
{
	const char *text;
	int comparison;

	/* The value starts with rv64 and a base letter. */
	comparison = strncmp(value, "rv64", 4);
	if (comparison != 0 || value[4] == '\0')
		return 0;

	/* The base letter and its version. */
	text = value + 5;
	text = skip_isa_version(text);

	/* The single-letter extensions, which end where a multi-letter name begins. */
	while (text[0] >= 'a' &&
	       text[0] <= 'z' &&
	       text[0] != 'z' &&
	       text[0] != 's' &&
	       text[0] != 'x') {
		if (text[0] == 'c')
			return 1;
		text++;
		text = skip_isa_version(text);
	}

	/* The multi-letter names: every one that starts with zc adds compressed instructions. */
	while (text[0] != '\0') {
		if (text[0] == 'z' && text[1] == 'c')
			return 1;
		while (text[0] != '\0' && text[0] != '_')
			text++;
		if (text[0] == '_')
			text++;
	}

	/* No compressed instruction is named. */
	return 0;
}

/*
 * Decides from the whole command line whether the riscv64 code must do
 * without compressed instructions: 1 or 0.  The last -march= decides when
 * there is one, else the last -mcpu=, else they are allowed.  A -mcpu= that
 * does not run them refuses a -march= that has them.
 */
static int
riscv64_forbids_c(
	const struct ccd_options *options,
	const struct parse_state *state,
	struct zc_diag *diag)
{
	const struct machine_word *word;
	const struct zc_target *target;
	const char *march;
	const char *mcpu;
	size_t index;
	size_t cpu;
	int applies;
	int matched;
	int comparison;
	int march_has_c;
	int cpu_has_c;

	/* The target of the command line, or the one this tool runs on; only riscv64 has the rule. */
	target = options->target;
	if (target == NULL)
		target = zc_target_default();
	if (target == NULL || target->arch != ZC_ARCH_RISCV64)
		return 0;

	/* A line already refused is not judged further. */
	if (diag->error_count != 0)
		return 0;

	/* Takes the last -march= and the last -mcpu= that count for the target. */
	march = NULL;
	mcpu = NULL;
	for (index = 0; index < state->machine.count; index++) {
		word = zc_vec_at(&state->machine, index);
		applies = machine_word_applies(state, word, target);
		if (applies == 0)
			continue;
		matched = has_prefix(word->text, "-march=");
		if (matched != 0)
			march = word->text + 7;
		matched = has_prefix(word->text, "-mcpu=");
		if (matched != 0)
			mcpu = word->text + 6;
	}

	/* Whether the CPU of -mcpu= runs compressed instructions; without -mcpu= it does. */
	cpu_has_c = 1;
	for (cpu = 0; mcpu != NULL && cpu < ZC_COUNTOF(riscv64_cpus); cpu++) {
		comparison = strcmp(mcpu, riscv64_cpus[cpu].name);
		if (comparison == 0)
			cpu_has_c = riscv64_cpus[cpu].has_c;
	}

	/* Without -march= the CPU decides. */
	if (march == NULL) {
		if (cpu_has_c != 0)
			return 0;
		return 1;
	}

	/* -march= decides, and may not ask for instructions the CPU lacks. */
	march_has_c = riscv64_march_has_c(march);
	if (march_has_c != 0 && cpu_has_c == 0) {
		zc_error(diag, NULL, "-march=%s has the compressed instructions, which -mcpu=%s does not run", march, mcpu);
		return 0;
	}
	if (march_has_c != 0)
		return 0;

	/* Succeeded: the architecture has no compressed instructions. */
	return 1;
}

/*
 * Decides from the whole command line the CPU the riscv64 instructions are
 * ordered for.  The last -mtune= decides when there is one, else the last
 * -mcpu=.  A -mtune= value that names no CPU of the table is accepted and
 * chooses no CPU, and so does every CPU but the one with issue rules.
 */
static enum zc_tune
riscv64_tune(
	const struct ccd_options *options,
	const struct parse_state *state)
{
	const struct machine_word *word;
	const struct zc_target *target;
	const char *mcpu;
	const char *mtune;
	const char *name;
	size_t index;
	size_t cpu;
	int applies;
	int matched;
	int comparison;

	/* The target of the command line, or the one this tool runs on; only riscv64 has CPUs to order for. */
	target = options->target;
	if (target == NULL)
		target = zc_target_default();
	if (target == NULL || target->arch != ZC_ARCH_RISCV64)
		return ZC_TUNE_NONE;

	/* Takes the last -mtune= and the last -mcpu= that count for the target. */
	mcpu = NULL;
	mtune = NULL;
	for (index = 0; index < state->machine.count; index++) {
		word = zc_vec_at(&state->machine, index);
		applies = machine_word_applies(state, word, target);
		if (applies == 0)
			continue;

		matched = has_prefix(word->text, "-mcpu=");
		if (matched != 0)
			mcpu = word->text + 6;

		matched = has_prefix(word->text, "-mtune=");
		if (matched != 0)
			mtune = word->text + 7;
	}

	/* -mtune= names the CPU when it is given, and -mcpu= otherwise. */
	name = mtune;
	if (name == NULL)
		name = mcpu;
	if (name == NULL)
		return ZC_TUNE_NONE;

	/* Finds the CPU of that name; its entry holds the issue rules to use. */
	for (cpu = 0; cpu < ZC_COUNTOF(riscv64_cpus); cpu++) {
		comparison = strcmp(name, riscv64_cpus[cpu].name);
		if (comparison == 0)
			return riscv64_cpus[cpu].tune;
	}

	/* Succeeded: the name is of no CPU, so no order is chosen. */
	return ZC_TUNE_NONE;
}

/* Reads SOURCE_DATE_EPOCH into the options; 0 when it is unset or good, -1 when it is not a number of seconds. */
static int
read_source_epoch(
	struct ccd_options *options)
{
	const char *text;
	long value;
	long digit;
	size_t index;

	/* An unset variable asks for nothing; an empty one is not a number. */
	text = getenv("SOURCE_DATE_EPOCH");
	if (text == NULL)
		return 0;
	if (text[0] == '\0')
		return -1;

	/* Only decimal digits, and a value that fits a long. */
	value = 0;
	for (index = 0; text[index] != '\0'; index++) {
		if (text[index] < '0' || text[index] > '9')
			return -1;
		digit = text[index] - '0';
		if (value > (LONG_MAX - digit) / 10)
			return -1;
		value = value * 10 + digit;
	}
	options->has_source_epoch = 1;
	options->source_epoch = value;

	/* Succeeded: the epoch is taken. */
	return 0;
}

/* Tells whether word starts with prefix: 1 or 0. */
static int
has_prefix(
	const char *word,
	const char *prefix)
{
	size_t length;
	int comparison;

	/* Compares the first length bytes. */
	length = strlen(prefix);
	comparison = strncmp(word, prefix, length);
	if (comparison == 0)
		return 1;

	/* A different start. */
	return 0;
}
