/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The linker: static executables, position-independent executables and
 * shared objects from relocatable objects, archives and shared objects.
 *
 * A link reads the inputs, resolves symbols (pulling archive members as
 * needed), assigns input sections to output sections, scans relocations
 * for GOT, PLT, TLS and dynamic needs through the target's scan, lays out
 * segments the kernel and the run-time loader accept, copies the bytes,
 * applies relocations through the target's apply, fills the GOT and the
 * dynamic sections, and writes the file.  The first part is the interface
 * the driver and the ld program use; the part after "Internal to the
 * linker" is shared by the ld_*.c files and the CPUs' relocation parts.
 */

#ifndef ZCC_LD_LD_H
#define ZCC_LD_LD_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"

struct lk_ctx;
struct lk_symbol;
struct lk_input_section;
struct lk_script;

/*
 * One relocation as the target's scan and apply see it.
 */
struct lk_reloc_site {
	struct lk_input_section *section;
	const struct zc_obj_reloc *reloc;
	struct lk_symbol *symbol;	/* the relocation's symbol (locals get a private lk_symbol); NULL only when the symbol index is 0 */
	uint32_t reloc_index;		/* index of reloc in its section's relocs (for paired relocations) */
	uint64_t place;			/* P: output address of the place */
	uint64_t value;			/* S: symbol address (0 when undefined weak) */
	unsigned char *bytes;		/* scan: the input section's bytes at the place, read only (NULL for NOBITS); apply: the place in the output image */
};

/*
 * The interface each CPU's relocation part implements, with the dynamic
 * relocation numbers and the PLT form of the target.
 */
struct lk_target_ops {
	const struct zc_target *target;
	/* First pass: records the GOT, PLT, TLS and dynamic needs one relocation creates. 0, or -1 after a diagnostic. */
	int (*scan)(struct lk_ctx *ctx, struct lk_reloc_site *site);
	/* Second pass: computes and writes the field, or emits a dynamic relocation. 0, or -1 after a diagnostic. */
	int (*apply)(struct lk_ctx *ctx, struct lk_reloc_site *site);
	unsigned plt_entry_size;
	void (*write_plt_entry)(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);
	uint32_t dyn_relative;		/* R_*_RELATIVE */
	uint32_t dyn_glob_dat;		/* R_*_GLOB_DAT */
	uint32_t dyn_jump_slot;		/* R_*_JUMP_SLOT */
	uint32_t dyn_abs64;		/* the absolute address of a pointer's size: R_*_64 / ABS64, and R_386_32 / R_PPC_ADDR32 on the 32-bit targets */
	uint32_t dyn_tpoff64;		/* initial-exec TLS offset (a pointer's size) */
	uint32_t dyn_dtpmod64;		/* a pointer's size */
	uint32_t dyn_dtpoff64;		/* a pointer's size */
	int64_t tls_dtv_bias;		/* subtracted from DTPOFF constants (stored = offset - bias): 0 on x86_64 and arm64, 0x800 on riscv64 */
	unsigned char text_fill;	/* byte that pads executable sections (0xcc on x86_64, 0x00 on arm64 and riscv64) */
	unsigned stub_size;		/* 0: every PLT entry is plt_entry_size bytes written by write_plt_entry.  Else every PLT entry is a call stub of this many bytes (the slot it jumps through is data in .got) written by write_call_stub, and this size replaces plt_entry_size */
	void (*write_call_stub)(const struct lk_ctx *ctx, unsigned char *stub, uint64_t stub_address, uint64_t got_slot_address);	/* NULL when stub_size is 0.  ctx lets the stub name addresses besides its slot, such as lk_got_address */
	uint32_t dyn_tlsdesc;		/* R_*_TLSDESC; 0 when the target has none */
};


/*
 * Returns the relocation part of arch, or NULL when the tools have none.
 */
const struct lk_target_ops *lk_target_ops_for(enum zc_arch arch);

/*
 * What the link produces.
 */
enum lk_output_kind {
	LK_OUTPUT_EXEC,		/* static ET_EXEC at the target's static_base */
	LK_OUTPUT_PIE,		/* ET_DYN executable with PT_INTERP */
	LK_OUTPUT_SHARED,	/* ET_DYN shared object */
	LK_OUTPUT_RELOCATABLE	/* ET_REL: the inputs joined into one relocatable object (-r) */
};

/*
 * One link input in command order.
 */
struct lk_input {
	const char *path;		/* a file operand (.o, .a, .so), or NULL */
	struct zc_obj *object;		/* an object already in memory (borrowed: the caller frees it after lk_link), or NULL */
	const char *name;		/* name for diagnostics of an in-memory object ("a.c") */
	int group_start;		/* 1: begins a --start-group run (accepted; every archive is in one group anyway) */
	int group_end;			/* 1: ends it */
	int whole_archive;		/* the archive was named between --whole-archive and --no-whole-archive: every member is read, wanted or not */
	int whole_archive_start;	/* 1: a marker; the archives after it are read whole (--whole-archive) */
	int whole_archive_end;		/* 1: a marker; the archives after it are read as needed again (--no-whole-archive) */
	int as_needed_start;		/* 1: a marker; the shared objects after it are recorded only when a name of theirs is used (--as-needed) */
	int as_needed_end;		/* 1: a marker; the shared objects after it are recorded in any case again (--no-as-needed) */
	int archives_only_start;	/* 1: a marker; no shared object may stand after it (-Bstatic) */
	int archives_only_end;		/* 1: a marker; shared objects may stand after it again (-Bdynamic) */
	int state_push;			/* 1: a marker; keeps the three choices above for a later state_pop (--push-state) */
	int state_pop;			/* 1: a marker; brings back the choices the last state_push kept (--pop-state) */
};

/*
 * How to link; lk_options_init fills the defaults.
 */
struct lk_options {
	const struct zc_target *target;
	enum lk_output_kind kind;	/* default LK_OUTPUT_PIE */
	const char *output;		/* default "a.out" */
	const char *interpreter;	/* PIE only; default target->dynamic_linker ("/lib/ld.so") */
	const char *soname;		/* SHARED only, or NULL (then no DT_SONAME) */
	const char *runpath;		/* DT_RUNPATH, or NULL */
	char *joined_runpath;		/* the string runpath points at when lk_options_parse_word made it of several directories, else NULL; freed by lk_options_free */
	const char *entry;		/* default "_start"; a shared or a relocatable output looks for it only when entry_given is set */
	int entry_given;		/* -e, --entry: entry was named on the command line */
	struct zc_vec undefined_names;	/* const char *, each a -u name, referenced as an undefined symbol; freed by lk_options_free */
	struct zc_vec wrap_names;	/* const char *, each a --wrap symbol; freed by lk_options_free */
	uint64_t stack_size;		/* PT_GNU_STACK p_memsz; default 0x100000 */
	int strip;			/* -s: no .symtab / .strtab; in a relocatable output, no debugging sections and no local symbols it does not need */
	int export_dynamic;		/* -E: every defined global of an executable goes into .dynsym */
	int symbolic_functions;		/* -Bsymbolic-functions: a shared object's functions bind to themselves */
	int symbolic;			/* -Bsymbolic: every symbol of a shared object binds to itself */
	int no_relax;			/* --no-relax: keep every GOT load */
	int no_undefined;		/* --no-undefined, -z defs: a shared object may not leave a name to the run-time loader that no input defines */
	int no_undefined_version;	/* --no-undefined-version: an explicit global name in --version-script must be defined; --undefined-version clears it */
	int fatal_warnings;		/* --fatal-warnings: a warning of the link is an error */
	int verbose;			/* -v: the caller writes the version line */
	const char *version_script;	/* --version-script FILE, or NULL */
	const char *map_file;		/* -Map FILE, or NULL */
	struct zc_vec export_dynamic_lists;	/* const char *, each a --export-dynamic-symbol-list FILE; freed by lk_options_free */
	const struct lk_target_ops *ops;	/* a relocation part to use in place of the target's own (the tests' target without one), or NULL */
	const char *script_file;	/* a linker script that lays a static executable out, or NULL */
	int no_standard_directories;	/* -nostdlib: libraries are looked for in the -L directories only */
	int gc_sections;		/* --gc-sections: input sections nothing reaches are left out */
	int print_gc_sections;		/* --print-gc-sections: each section --gc-sections leaves out is written to stderr */
};


/*
 * Sets every option to its default for target (not NULL).
 */
void lk_options_init(struct lk_options *options, const struct zc_target *target);

/*
 * Frees what lk_options_parse_word allocated for the options: the list of --export-dynamic-symbol-list files, the
 * list of -u names, the list of --wrap names and the joined runpath, which runpath may point at.
 */
void lk_options_free(struct lk_options *options);

/*
 * Reads one linker option at words[*index], with its argument word, and
 * advances *index past what it read.
 *
 * --start-group (-() and --end-group (-)) append marker inputs.  A second -rpath is
 * joined to the first with ':' in a new string that lk_options_free frees.
 * --version-script FILE is kept in version_script (a second one is
 * an error); --icf=none, --icf=safe and --icf=all are accepted and change
 * nothing.  -r and --relocatable make the output a relocatable object.
 * --whole-archive and --no-whole-archive append markers that make the
 * archives after them be read whole or as needed.  --as-needed,
 * --no-as-needed, --push-state and --pop-state append markers too, and so do
 * -Bstatic (-dn, -non_shared) and -Bdynamic (-dy, -call_shared), after which a
 * caller that looks for libraries asks lk_inputs_archives_only.
 * --no-export-dynamic clears export_dynamic; switches that would not change
 * the output are accepted, and so is --hash-style with sysv, gnu or both.
 * --no-undefined and -z defs set no_undefined, -z undefs clears it;
 * --no-undefined-version sets no_undefined_version, --undefined-version clears
 * it; -O with a
 * number is accepted and changes nothing.  --gc-sections and
 * --no-gc-sections set gc_sections (the last one wins), and
 * --print-gc-sections sets print_gc_sections.  --export-dynamic-symbol-list
 * FILE adds a file of names to export.  -Map FILE is kept in map_file.
 * -v is kept in verbose.  -e and --entry set entry and entry_given; -u and
 * --undefined add a name to undefined_names (-uNAME too, except a word that
 * holds '=' or begins with the name of another long option).  --wrap adds a
 * symbol name to wrap_names.  -z
 * max-page-size=N is accepted when N is the target's page size and an error
 * otherwise.  -T FILE, -TFILE and --script FILE are kept in script_file (a
 * second one is an error), and the words such as -Ttext that set one section's
 * address are refused; -nostdlib sets no_standard_directories.  Other unknown
 * words are "unknown linker option".  Returns 0, or -1 with *index unchanged.
 */
int lk_options_parse_word(struct lk_options *options, struct zc_vec *inputs, char **words, size_t count, size_t *index, struct zc_diag *diag);

/*
 * Links the inputs and writes options->output with mode 0755.
 *
 * In-memory objects are only read.  Errors of one stage are collected
 * before the link stops; no output file is made after an error.  Returns
 * 0, or -1 when the error count grew.
 */
int lk_link(const struct lk_options *options, const struct lk_input *inputs, size_t count, struct zc_diag *diag);

/*
 * Internal to the linker.
 */

#define LK_NONE 0xffffffffU

/* The prefixes of the names that mark the two ends of a section whose name is a C identifier. */
#define LK_START_PREFIX		"__start_"
#define LK_STOP_PREFIX		"__stop_"

/* The most one output section or the whole image may span: the limit of a 32-bit PC-relative field. */
#define LK_EXTENT_MAX		0x7fffffffU

/* The highest address a 32-bit output may reach: every address must fit the 32-bit fields of an ELF32 file. */
#define LK_ADDRESS32_MAX	0xffffffffU

/*
 * What a symbol table entry stands for after resolution.
 */
enum lk_symbol_state {
	LK_SYM_UNDEFINED,	/* referenced, no definition yet */
	LK_SYM_DEFINED,		/* defined in an input section, or absolute */
	LK_SYM_COMMON,		/* tentative definition (SHN_COMMON) not yet allocated */
	LK_SYM_SHARED,		/* defined by a shared object input */
	LK_SYM_SYNTHETIC	/* defined by the linker (section-relative to an output section) */
};

/* Bits of lk_symbol.needs, set by the targets' scan. */
#define LK_NEED_GOT		1U
#define LK_NEED_PLT		2U
#define LK_NEED_TLS_GD		4U
#define LK_NEED_TLS_IE		8U
#define LK_NEED_DYNSYM		16U	/* must appear in .dynsym (import or export) */
#define LK_NEED_TLS_DESC	32U	/* informational, like GD and IE */

/*
 * One symbol of the link: a global name shared by every input, or one
 * input's local symbol (never in the name table).
 */
/*
 * One symbol of the link: a global name shared by every input, or one input's
 * local symbol (never in the name table).
 */
struct lk_symbol {
	const char *name;			/* ctx arena */
	enum lk_symbol_state state;
	unsigned char binding;			/* ZC_STB_GLOBAL or ZC_STB_WEAK of the winning definition; WEAK while only weak references exist */
	unsigned char type;			/* ZC_STT_* of the definition (or of the first reference) */
	unsigned char visibility;		/* most constraining seen: HIDDEN > PROTECTED > DEFAULT; INTERNAL is treated as HIDDEN */
	int is_local;				/* STB_LOCAL of one input */
	int version_local;			/* a global made local by the version script's local: patterns */
	uint16_t version;			/* the index of the version the script gives a global, 0 for none */
	int referenced_strongly;		/* some input has a non-weak undefined reference */
	int script_defined;			/* SYNTHETIC: assigned by the linker script */
	unsigned long script_line;		/* the line of the script's assignment the layout last made to it */
	int dropped_strongly;			/* a COMDAT group that was dropped had a non-weak definition */
	int referenced_by_shared;		/* the name is in some shared input's .dynsym, defined or undefined (PIE export rule) */
	int wanted_by_shared;			/* some shared input has a non-weak reference to it that asks for no version and does not define it: an archive member may give it */
	uint32_t live_references;		/* relocations to it that scan passed to ops->scan (not consumed) */
	struct lk_file *file;			/* defining file, or the first referencing file for UNDEFINED */
	uint32_t object_symbol;			/* index in file->object->symbols */
	struct lk_input_section *section;	/* DEFINED in a section; NULL for absolute / SHARED / SYNTHETIC */
	struct lk_output_section *synthetic_section;	/* SYNTHETIC: relative to this output section, NULL = absolute */
	uint64_t value;				/* offset in section, absolute value, or offset in synthetic_section */
	uint64_t size;
	uint64_t common_align;			/* COMMON */
	unsigned needs;				/* LK_NEED_* */
	uint32_t got_index;			/* LK_NONE */
	uint32_t plt_index;			/* LK_NONE */
	uint32_t tls_gd_index;			/* LK_NONE; first of two slots */
	uint32_t tls_ie_index;			/* LK_NONE */
	uint32_t tls_desc_index;		/* LK_NONE; first of two slots */
	int tls_undefined_reported;		/* the target has said once that the thread-local name is not defined */
	uint32_t dynsym_index;			/* 0 = not in .dynsym */
	uint64_t address;			/* final address (set by lk_layout); 0 for SHARED and undefined */
};

/*
 * One input section and where it went.
 */
struct lk_input_section {
	struct lk_file *file;
	uint32_t index;				/* section index in file->object */
	struct zc_obj_section *section;
	struct lk_output_section *output;	/* NULL when discarded or not allocated */
	uint64_t offset;			/* within output */
	int discarded;				/* COMDAT loser, a discarded kind, or left out by --gc-sections */
	int live;				/* --gc-sections: reached from a root; for a group section, its members have been */
	struct lk_input_section *group_next;	/* --gc-sections: the next member of the same section group (the group section holds the first) */
	struct lk_input_section *order_first;	/* --gc-sections: the first SHF_LINK_ORDER section that describes this one */
	struct lk_input_section *order_next;	/* --gc-sections: the next SHF_LINK_ORDER section that describes the same one */
	struct lk_input_section *name_next;	/* --gc-sections: the next input section with the same name */
	unsigned char *consumed;		/* one byte  relocation, ctx arena; NULL until the first lk_reloc_consume */
};

/*
 * Whether a file of the link is an object or a shared object.
 */
enum lk_file_kind {
	LK_FILE_OBJECT,
	LK_FILE_SHARED
};

/*
 * One object or shared object taking part in the link, in link order.
 */
struct lk_file {
	enum lk_file_kind kind;
	const char *name;			/* "a.o", "libc.a(stdio.o)", "/usr/lib/libc.so" */
	struct zc_obj *object;
	int owned;				/* the link frees object (files it read); 0 for the driver's in-memory objects */
	uint32_t order;				/* position in ctx->files */
	struct lk_input_section *sections;	/* object->sections.count entries (OBJECT only) */
	struct lk_symbol **symbols;		/* object->symbols.count entries; [0] NULL */
	const char *soname;			/* SHARED: DT_SONAME, else the basename of the path */
	int needed;				/* SHARED: 1 when the output names it as a needed object */
};

/*
 * One member of an archive.
 */
struct lk_archive_member {
	const char *name;			/* "libc.a(stdio.o)" */
	struct zc_obj *object;			/* parsed when the archive is opened; NULL for a non-ELF member */
	int loaded;				/* already a file of the link */
};

/*
 * One archive and its index of defining members.
 */
struct lk_archive {
	const char *path;
	struct lk_archive_member *members;	/* ctx arena */
	size_t member_count;
	struct zc_hash index;			/* global defined name -> (member index + 1), the first member that defines it */
};

/*
 * Classes of output sections, in layout order.
 */
enum lk_section_rank {
	LK_RANK_INTERP, LK_RANK_DYNSYM, LK_RANK_DYNSTR, LK_RANK_HASH, LK_RANK_VERSYM, LK_RANK_VERDEF,
	LK_RANK_RELA_DYN, LK_RANK_RELA_PLT,
	LK_RANK_RODATA, LK_RANK_OTHER_R,
	LK_RANK_PLT, LK_RANK_TEXT, LK_RANK_OTHER_RX,
	LK_RANK_TDATA, LK_RANK_TBSS, LK_RANK_PREINIT_ARRAY, LK_RANK_INIT_ARRAY, LK_RANK_FINI_ARRAY,
	LK_RANK_DATA_REL_RO, LK_RANK_DYNAMIC, LK_RANK_GOT,
	LK_RANK_DATA, LK_RANK_OTHER_RW, LK_RANK_BSS,
	LK_RANK_COUNT
};

/*
 * One output section.
 */
struct lk_output_section {
	const char *name;
	uint32_t type;				/* ZC_SHT_* */
	uint64_t flags;				/* ZC_SHF_* */
	uint64_t align;
	uint64_t entry_size;
	enum lk_section_rank rank;
	int relro;				/* inside PT_GNU_RELRO */
	int synthetic;				/* contents built by the linker in `contents` */
	struct zc_vec members;			/* struct lk_input_section *, input order */
	struct zc_buf contents;			/* synthetic contents (sized by lk_dynamic_prepare, filled later) */
	uint64_t size;
	uint64_t address;
	uint64_t offset;			/* in the file; NOBITS: where it would be */
	uint32_t header_index;			/* section header index in the output; 0 until lk_write_output numbers them */
	uint32_t link;				/* header index of the linked section (computed at output) */
	uint32_t info;
};

/*
 * One program header.
 */
struct lk_segment {
	uint32_t type, flags;
	uint64_t offset, vaddr, paddr, file_size, memory_size, align;
};

/*
 * What one GOT slot holds.
 */
enum lk_got_kind {
	LK_GOT_ADDRESS,		/* the symbol's address */
	LK_GOT_PLT,		/* the target of a PLT entry */
	LK_GOT_TLS_MODULE,	/* module id of the symbol's module (GD) */
	LK_GOT_TLS_DTPOFF,	/* offset in that module's block (GD) */
	LK_GOT_TLS_TPOFF,	/* offset from the thread pointer (IE) */
	LK_GOT_TLS_LD_MODULE,	/* this module's id (LD) */
	LK_GOT_TLS_DESC,	/* first word of a descriptor; the second is LK_GOT_ZERO */
	LK_GOT_ZERO		/* second word of the LD pair */
};

/*
 * One GOT slot.
 */
struct lk_got_entry {
	enum lk_got_kind kind;
	struct lk_symbol *symbol;	/* NULL for the LD pair */
	int64_t addend;			/* non-zero for a TLS slot with an addend */
};

/*
 * One PLT entry and its GOT slot.
 */
struct lk_plt_entry {
	struct lk_symbol *symbol;
	uint32_t got_index;		/* its LK_GOT_PLT slot */
};

/*
 * One dynamic relocation to write.
 */
struct lk_dyn_reloc {
	uint64_t address;
	uint32_t type;
	struct lk_symbol *symbol;	/* NULL: symbol index 0 */
	int64_t addend;
};

/*
 * The whole link: inputs, symbols, output sections, segments, GOT, PLT,
 * dynamic tables and the output image. It lives for one lk_link call.
 */
struct lk_ctx {
	const struct lk_options *options;
	const struct zc_target *target;
	uint32_t elf_flags;			/* e_flags of the output: the target's, with the floating ABI of the inputs on riscv64 */
	const struct lk_target_ops *ops;
	struct zc_diag *diag;
	unsigned long errors_at_start;		/* diag->error_count when lk_link began */
	struct zc_arena arena;
	struct zc_vec files;			/* struct lk_file *, link order */
	struct zc_vec archives;			/* struct lk_archive *, command order */
	struct zc_hash symbol_table;		/* name -> struct lk_symbol * (globals only) */
	struct zc_hash wrapped_names;		/* name -> non-NULL sentinel for each --wrap symbol */
	struct zc_vec globals;			/* struct lk_symbol *, creation order */
	struct zc_hash comdat;			/* group signature -> struct lk_file * that kept it */
	struct zc_obj common_object;		/* synthetic file "<common>" holding one NOBITS .bss for COMMON symbols */
	struct zc_vec outputs;			/* struct lk_output_section *, layout order after lk_layout */
	struct zc_hash output_names;		/* name -> struct lk_output_section *, the same sections */
	struct zc_vec segments;			/* struct lk_segment */
	struct zc_vec got;			/* struct lk_got_entry */
	struct zc_vec plt;			/* struct lk_plt_entry */
	struct zc_vec dyn_relocs;		/* struct lk_dyn_reloc for .rela.dyn (site relocations only) */
	size_t dyn_reserved;			/* site relocations reserved by scan */
	struct zc_vec dynsyms;			/* struct lk_symbol *; [0] NULL */
	struct zc_vec needed;			/* const char * sonames, input order, unique */
	struct zc_vec export_patterns;		/* const char *, ctx arena: the names (globs) of the export lists */
	const struct lk_version_script *versions;	/* the version script when it has named nodes and the output is shared, else NULL */
	uint32_t tls_ld_index;			/* LK_NONE */
	int archives_searched;			/* 1: no object and no archive was added since the archives were last searched */
	int has_shared;				/* a shared object is among the inputs, needed or not */
	int got_referenced;			/* _GLOBAL_OFFSET_TABLE_ or a GOT-relative relocation seen */
	struct lk_output_section *s_interp, *s_dynsym, *s_dynstr, *s_hash, *s_rela_dyn, *s_rela_plt;
	struct lk_output_section *s_versym, *s_verdef;
	struct lk_output_section *s_plt, *s_got, *s_dynamic, *s_tdata, *s_tbss;
	int has_tls;
	uint64_t tls_address, tls_file_size, tls_memory_size, tls_align;
	uint64_t base;				/* target->static_base for EXEC, 0 otherwise */
	uint64_t header_size;			/* ELF header + program headers */
	unsigned phdr_count;
	uint64_t entry;
	unsigned dt_flags;			/* ZC_DF_BIND_NOW | ZC_DF_STATIC_TLS */
	struct zc_buf image;			/* the output file */
	struct lk_script *script;		/* the linker script, or NULL: the layout is the linker's own */
	struct lk_input_section *script_got;	/* with a script: the .got of the "<common>" file, which the script places */
};

/*
 * Services the CPUs' relocation parts may call.
 */

/* Output shape */
/*
 * PIE or shared: absolute addresses need RELATIVE.
 */
int lk_output_is_pic(const struct lk_ctx *ctx);

/*
 * LK_OUTPUT_SHARED.
 */
int lk_output_is_shared(const struct lk_ctx *ctx);

/* Symbols */
/*
 * Shared output and default visibility and not -Bsymbolic.
 */
int lk_symbol_is_preemptible(const struct lk_ctx *ctx, const struct lk_symbol *symbol);

/*
 * Resolved at run time: shared definition, preemptible, or an undefined name
 * the output leaves to the loader (every strongly referenced one; of a shared
 * object the visible weakly referenced ones too, and of a PIE, when a shared
 * object is among the inputs, those of them that are not thread-local).
 */
int lk_symbol_is_dynamic(const struct lk_ctx *ctx, const struct lk_symbol *symbol);

/*
 * Defined in this output and bound here.
 */
int lk_symbol_is_local_definition(const struct lk_ctx *ctx, const struct lk_symbol *symbol);

/*
 * STT_FUNC.
 */
int lk_symbol_is_function(const struct lk_symbol *symbol);

/*
 * Tells whether a symbol is undefined with only weak references (it resolves to 0).
 */
int lk_symbol_is_undefined_weak(const struct lk_symbol *symbol);

/*
 * For diagnostics; "" for none.
 */
const char *lk_symbol_name(const struct lk_symbol *symbol);

/* GOT, PLT and TLS slots (scan reserves, apply reads addresses) */
/*
 * The symbol's address slot; creates once; returns its index.
 */
uint32_t lk_got_slot(struct lk_ctx *ctx, struct lk_symbol *symbol);

/*
 * Creates once (with its own GOT slot and JUMP_SLOT); returns its index.
 */
uint32_t lk_plt_entry(struct lk_ctx *ctx, struct lk_symbol *symbol);

/*
 * Module + offset pair; first index.
 */
uint32_t lk_tls_gd_slots(struct lk_ctx *ctx, struct lk_symbol *symbol);

/*
 * Two-word descriptor; first index.
 */
uint32_t lk_tls_desc_slots(struct lk_ctx *ctx, struct lk_symbol *symbol);

/*
 * Two-word descriptor for symbol + addend; first index.
 */
uint32_t lk_tls_desc_slots_addend(struct lk_ctx *ctx, struct lk_symbol *symbol, int64_t addend);

/*
 * Thread-pointer offset slot.
 */
uint32_t lk_tls_ie_slot(struct lk_ctx *ctx, struct lk_symbol *symbol);

/*
 * Thread-pointer offset slot for symbol + addend.
 */
uint32_t lk_tls_ie_slot_addend(struct lk_ctx *ctx, struct lk_symbol *symbol, int64_t addend);

/*
 * The module's own pair (module, 0); first index.
 */
uint32_t lk_tls_ld_slots(struct lk_ctx *ctx);

/*
 * Tells whether a symbol has a PLT entry: 1 or 0.
 */
int lk_has_plt_entry(const struct lk_symbol *symbol);

/*
 * The size of one GOT slot: the target's pointer size.
 */
uint64_t lk_got_slot_size(const struct lk_ctx *ctx);

/*
 * After layout.
 */
uint64_t lk_got_slot_address(const struct lk_ctx *ctx, uint32_t index);

/*
 * After layout.
 */
uint64_t lk_plt_entry_address(const struct lk_ctx *ctx, uint32_t index);

/*
 * The size of one PLT entry: the target's stub_size when it has call stubs, else plt_entry_size.
 */
uint64_t lk_plt_entry_size(const struct lk_ctx *ctx);

/*
 * After layout.  The address a call to symbol is directed to: its call stub, which is its PLT entry.  The symbol must have one (lk_has_plt_entry).
 */
uint64_t lk_call_stub_address(const struct lk_ctx *ctx, const struct lk_symbol *symbol);

/*
 * LK_NONE when none.
 */
uint32_t lk_symbol_got_index(const struct lk_symbol *symbol);

/*
 * Returns a symbol's PLT entry index, or LK_NONE.
 */
uint32_t lk_symbol_plt_index(const struct lk_symbol *symbol);

/*
 * Returns the first of a symbol's two general-dynamic GOT slots, or LK_NONE.
 */
uint32_t lk_symbol_tls_gd_index(const struct lk_symbol *symbol);

/*
 * Returns the first of a symbol's two descriptor GOT slots, or LK_NONE.
 */
uint32_t lk_symbol_tls_desc_index(const struct lk_symbol *symbol);

/*
 * Returns the first of the two descriptor GOT slots for symbol + addend, or LK_NONE.
 */
uint32_t lk_symbol_tls_desc_index_addend(const struct lk_ctx *ctx, const struct lk_symbol *symbol, int64_t addend);

/*
 * Returns a symbol's initial-exec GOT slot, or LK_NONE.
 */
uint32_t lk_symbol_tls_ie_index(const struct lk_symbol *symbol);

/*
 * Returns the initial-exec GOT slot for symbol + addend, or LK_NONE.
 */
uint32_t lk_symbol_tls_ie_index_addend(const struct lk_ctx *ctx, const struct lk_symbol *symbol, int64_t addend);

/*
 * _GLOBAL_OFFSET_TABLE_: start of .got; reserves .got in scan.
 */
uint64_t lk_got_address(const struct lk_ctx *ctx);

/* Dynamic relocations made by one site (data words such as R_X86_64_64) */
/*
 * Scan.
 */
void lk_reserve_dynamic(struct lk_ctx *ctx, size_t count);

/*
 * Apply; symbol NULL for none.
 */
int lk_emit_dynamic(struct lk_ctx *ctx, uint64_t address, uint32_t type, struct lk_symbol *symbol, int64_t addend);

/* TLS offsets (after layout) */
/*
 * Local-exec: address - thread pointer.
 */
int64_t lk_tls_tp_offset(const struct lk_ctx *ctx, uint64_t address);

/*
 * Address - start of the TLS segment (no target bias).
 */
uint64_t lk_tls_dtp_offset(const struct lk_ctx *ctx, uint64_t address);

/*
 * Executable output and symbol defined in it.
 */
int lk_tls_relaxable(const struct lk_ctx *ctx, const struct lk_symbol *symbol);

/*
 * Shared output used initial-exec: DF_STATIC_TLS.
 */
void lk_mark_static_tls(struct lk_ctx *ctx);

/* Instruction-sequence rewrites that cover a second relocation */
/*
 * The relocation at offset, or NULL.
 */
const struct zc_obj_reloc *lk_reloc_at(const struct lk_input_section *section, uint64_t offset, uint32_t *index);

/*
 * The core skips it in both passes.
 */
void lk_reloc_consume(struct lk_ctx *ctx, struct lk_input_section *section, uint32_t index);

/*
 * SHF_WRITE of the input section.
 */
int lk_section_is_writable(const struct lk_input_section *section);

/*
 * Returns the size of an input section.
 */
uint64_t lk_section_size(const struct lk_input_section *section);

/* Range checks and errors (each prints "file(section+0xoffset): message" and returns -1) */
int lk_reloc_error(struct lk_ctx *ctx, const struct lk_reloc_site *site, const char *format, ...);

/*
 * 0, or -1 after "relocation out of range".
 */
int lk_check_signed(struct lk_ctx *ctx, const struct lk_reloc_site *site, int64_t value, unsigned bits);

/*
 * Checks that value fits bits unsigned bits: 0, or -1 after "relocation out of range".
 */
int lk_check_unsigned(struct lk_ctx *ctx, const struct lk_reloc_site *site, uint64_t value, unsigned bits);

/*
 * The link's stages, internal to the linker (lk_link calls them in this
 * order).  Each returns 0, or -1 after diagnostics, unless it says
 * otherwise.
 */

/*
 * Initializes a link: tables, the target's relocation part, the base
 * address (the target's static base for EXEC, else 0), and the synthetic
 * "<common>" file with one NOBITS .bss for COMMON symbols.
 */
int lk_ctx_init(struct lk_ctx *ctx, const struct lk_options *options, struct zc_diag *diag);

/*
 * Frees a link: the objects it owns (read from files, archive members not
 * loaded included), its tables, arena and image.  Called on success and
 * failure.
 */
void lk_ctx_free(struct lk_ctx *ctx);

/*
 * Reads the inputs in command order: in-memory objects (borrowed), object
 * files, archives (indexed, members loaded later) and shared objects, and
 * adds each object and shared object's symbols to the table.  The archives
 * read before a shared object are searched before its symbols are added.
 */
int lk_load_inputs(struct lk_ctx *ctx, const struct lk_input *inputs, size_t count);

/*
 * Returns the target of the first input that names a CPU: an in-memory
 * object, an ELF file, or the first ELF member of an archive.  NULL when no
 * input does; a file that cannot be read is passed over (the link reports
 * it).
 */
const struct zc_target *lk_inputs_target(const struct lk_input *inputs, size_t count);

/*
 * Tells whether the markers among the inputs read so far (struct lk_input)
 * leave only archives for a library that comes next: 1 after -Bstatic, or 0.
 */
int lk_inputs_archives_only(const struct zc_vec *inputs);

/*
 * Makes one archive member a file of the link and adds its symbols.
 */
int lk_load_archive_member(struct lk_ctx *ctx, struct lk_archive *archive, size_t member);

/*
 * Adds one file's symbols to the table by the resolution rules: strong over
 * weak over common, the first of equals kept, duplicates of strong
 * definitions an error; COMDAT groups already kept are discarded.
 */
int lk_symbols_add_file(struct lk_ctx *ctx, struct lk_file *file);

/*
 * Loads archive members that define a strongly referenced undefined
 * symbol, again and again until none is loaded (every archive is one
 * group), after every input has been read.  A reference of a shared input
 * that does not define the name takes a member as well, when it is not weak
 * and asks for no version.  A name whose strong definition went with a
 * dropped COMDAT group, and that still has no definition then, counts as
 * strongly referenced.
 */
int lk_resolve_archives(struct lk_ctx *ctx);

/*
 * Loads, from the archives read so far, the members that define a strongly
 * referenced undefined symbol, or one that a shared input refers to with a
 * reference that is not weak and asks for no version and does not define,
 * until none is wanted.  Returns 0, or -1 after an error.
 */
int lk_search_archives(struct lk_ctx *ctx);

/*
 * Allocates COMMON symbols, defines the linker's symbols that are referenced,
 * and checks the entry symbol.
 */
int lk_symbols_finish(struct lk_ctx *ctx);

/*
 * Decides which shared objects the output needs: each one that was not named
 * under --as-needed, and each other one that defines a name an object refers
 * to with a reference that is not weak.  An import then has the binding of the
 * references to it: weak when every one is (so each name of a shared object that
 * is not needed), and global otherwise.
 */
void lk_symbols_settle_needed(struct lk_ctx *ctx);

/*
 * Reports undefined symbols that are strongly referenced by a relocation
 * the scan kept, and decides which symbols the dynamic symbol table needs.
 */
int lk_symbols_check_undefined(struct lk_ctx *ctx);

/*
 * What a pattern of a version script is, which decides when it is tried.
 */
enum lk_pattern_kind {
	LK_PATTERN_NAME,		/* a name written out in full */
	LK_PATTERN_WILDCARD,		/* a shell pattern, of fnmatch */
	LK_PATTERN_STAR			/* only "*" */
};

/*
 * One pattern of a version script.
 */
struct lk_version_pattern {
	const char *text;		/* ended by a NUL, in the script's text */
	size_t node;			/* the node it is in: an index of the script's nodes */
	int local;			/* 1 after "local:", 0 for a name to export */
	enum lk_pattern_kind kind;	/* a pattern in double quotes is a name, whatever characters it has */
	int cplusplus;			/* written in an extern "C++" block */
};

/*
 * One node a version node inherits from.
 */
struct lk_version_parent {
	size_t node;			/* the node that names it */
	size_t parent;			/* the node named, an earlier one */
};

/*
 * One version script: its one anonymous node, or its named ones.
 */
struct lk_version_script {
	struct zc_vec nodes;		/* const char *: each node's name, in the order of the file; NULL for the anonymous one */
	struct zc_vec parents;		/* struct lk_version_parent, in the order of the file */
	struct zc_vec patterns;		/* struct lk_version_pattern, in the order of the file */
	char *text;			/* the names of the script, each ended by a NUL; patterns point into it */
};

/*
 * Reads the version script at path: 0, or -1 after a diagnostic (unreadable, syntax error, a node defined twice or inherited before it is defined).
 * The script is freed with lk_version_free even after a failure.
 */
int lk_version_load(const char *path, struct lk_version_script *script, struct zc_diag *diag);

/*
 * Sets version_local or version on each defined global or weak symbol of default or protected visibility that a pattern of the script matches, and ctx->versions when the script has named nodes: 0, or -1 after a diagnostic (an exact name is both global and local, an extern "C++" pattern meets a mangled name, or --no-undefined-version finds an undefined explicit global name).  The script must live as long as the link.
 */
int lk_version_apply(struct lk_ctx *ctx, const struct lk_version_script *script);

/*
 * Makes .gnu.version and .gnu.version_d from ctx->versions, which is set, and adds the versions' names to .dynstr; .dynsym's symbols are chosen before.
 */
void lk_version_make_tables(struct lk_ctx *ctx);

/*
 * Returns the number of versions .gnu.version_d defines, the object's own included.
 */
uint32_t lk_version_count(const struct lk_ctx *ctx);

/*
 * Frees what lk_version_load made.
 */
void lk_version_free(struct lk_version_script *script);

/*
 * Reads each --export-dynamic-symbol-list file of the options into ctx->export_patterns: one name (a glob) a line, an empty line and a `#' comment skipped.  0, or -1 after a diagnostic (a file that cannot be read).
 */
int lk_export_lists_load(struct lk_ctx *ctx);

/*
 * Writes the relocatable output (-r): the inputs' sections joined by name, the symbols merged, the relocations rewritten.  0, or -1 after a diagnostic.
 */
int lk_write_relocatable(struct lk_ctx *ctx);

/*
 * Writes the map file the options name, after the link: 0, or -1 after a diagnostic.
 */
int lk_write_map(struct lk_ctx *ctx);

/*
 * Returns the global symbol named name, or NULL.
 */
struct lk_symbol *lk_symbol_lookup(const struct lk_ctx *ctx, const char *name);

/*
 * Returns the name of the entry symbol: the -e name, else the linker
 * script's ENTRY, else the default of the options (which may be NULL).
 */
const char *lk_entry_name(const struct lk_ctx *ctx);

/*
 * Records a non-weak reference to name that no file makes, so that the
 * archives give a member that defines it.
 */
void lk_symbol_reference(struct lk_ctx *ctx, const char *name);

/*
 * Makes name a symbol the linker script assigns: it wins over any
 * definition of the inputs, and it is hidden when hidden is set.
 */
void lk_symbol_set_script(struct lk_ctx *ctx, const char *name, int hidden);

/*
 * Tells whether an input section is one a layout takes: 1, or 0 for one that
 * is left out without a word (not allocated, excluded, a note or unwind
 * tables).
 */
int lk_input_is_taken(const struct lk_input_section *input);

/*
 * Refuses a section the linker does not take, among those a layout takes:
 * 0, or -1 after a diagnostic.
 */
int lk_input_check(struct lk_ctx *ctx, const struct lk_input_section *input);

/*
 * Discards every input section of the output that nothing reaches from the
 * roots (--gc-sections), after the symbols are resolved and, with a linker
 * script, after its input descriptions have taken their sections.  Returns 0.
 */
int lk_gc_sections(struct lk_ctx *ctx);

/*
 * Tells whether a definition goes into the output's dynamic symbol table: 1
 * or 0.
 */
int lk_symbol_is_exported(const struct lk_ctx *ctx, const struct lk_symbol *symbol);

/*
 * Puts every input section into an output section, or discards it.
 */
int lk_assign_sections(struct lk_ctx *ctx);

/*
 * Lays the output out: section order, segments with page-congruent
 * addresses, file offsets, the TLS segment, and every symbol's address.
 */
int lk_layout(struct lk_ctx *ctx);

/*
 * Returns the output section named name, creating it with type, flags and
 * rank; an existing one gets the flags or'ed in, and another type is an
 * internal error.
 */
struct lk_output_section *lk_output_section_get(struct lk_ctx *ctx, const char *name, uint32_t type, uint64_t flags, enum lk_section_rank rank);

/*
 * Returns a symbol's final address (after layout): 0 for shared and
 * undefined symbols.
 */
uint64_t lk_symbol_address(const struct lk_ctx *ctx, const struct lk_symbol *symbol);

/*
 * Computes a symbol's address from where it is defined: a section's place
 * in its output section, the output section a linker's own symbol is
 * relative to, or the absolute value; 0 for shared and undefined symbols.
 */
uint64_t lk_symbol_compute_address(const struct lk_symbol *symbol);

/*
 * Sets every symbol's final address after the layout: the linker's own
 * symbols are placed first, then every symbol's address is computed.  The
 * symbols a linker script assigns keep the place the layout gave them.
 */
void lk_assign_symbol_addresses(struct lk_ctx *ctx);

/*
 * Passes every live relocation to the target's scan, counting each
 * symbol's live references.
 */
int lk_scan_relocations(struct lk_ctx *ctx);

/*
 * Passes every live relocation, with its place and value, to the target's
 * apply over the output image.
 */
int lk_apply_relocations(struct lk_ctx *ctx);

/*
 * Returns the site of the relocation numbered reloc_index of a section,
 * with addresses, for a relocation that pairs with another (riscv64
 * %pcrel_lo); NULL when out of range.
 */
struct lk_reloc_site *lk_reloc_site_at(struct lk_ctx *ctx, struct lk_input_section *section, uint32_t reloc_index);

/*
 * Returns the e_flags of the object an input section came from.
 */
uint32_t lk_input_elf_flags(const struct lk_input_section *section);

/*
 * riscv64: gives the output the floating ABI of the first input object, which
 * every input object must have; 0, or -1 after a diagnostic.
 */
int lk_riscv_settle_float_abi(struct lk_ctx *ctx);

/*
 * Sizes .got (a pointer's size per reserved slot) and .plt (one entry size per
 * entry), for every kind of output.
 */
void lk_got_prepare(struct lk_ctx *ctx);

/*
 * Writes every GOT slot of a static executable from its final value (no
 * relocations).
 */
void lk_got_fill_static(struct lk_ctx *ctx);

/*
 * Sizes the dynamic sections of a PIE or shared object: .interp, .dynsym,
 * .dynstr, .hash, .rela.dyn, .rela.plt and .dynamic.
 */
int lk_dynamic_prepare(struct lk_ctx *ctx);

/*
 * Fills the dynamic sections, the GOT and the PLT of a PIE or shared
 * object, with their dynamic relocations.
 */
int lk_dynamic_finish(struct lk_ctx *ctx);

/*
 * Appends a name to the contents of .dynstr and returns its offset.
 */
uint32_t lk_dynstr_add(struct zc_buf *table, const char *text);

/*
 * Returns the System V ELF hash of a symbol name (gABI "Hash Table").
 */
uint32_t lk_sysv_hash(const char *name);

/*
 * Decides the TLS segment from .tdata and .tbss and checks it against the
 * kernel's limits (one PT_TLS, at most 1 MiB, alignment at most 4096).
 */
int lk_tls_layout(struct lk_ctx *ctx);

/*
 * Allocates the output image to the end of the last segment's file part
 * and copies the input sections' bytes into it.
 */
int lk_image_prepare(struct lk_ctx *ctx);

/*
 * Returns the image byte of an address inside an allocated, non-NOBITS
 * output section; anything else is an internal error.
 */
unsigned char *lk_image_at(struct lk_ctx *ctx, uint64_t address);

/*
 * Adds the ELF header, program headers, .symtab, .strtab, .shstrtab and
 * section headers to the image and writes the output file.
 */
int lk_write_output(struct lk_ctx *ctx);

/*
 * The archive reader (ld_archive.c), written from the archive format of
 * the System V ABI with the long-name forms the tree's archives use.
 */

/*
 * One member of an archive as read: its name and its bytes inside the
 * archive (borrowed from the bytes given to lk_ar_read).
 */
struct lk_ar_member {
	const char *name;		/* arena; the member's file name without the trailing '/' */
	const unsigned char *data;	/* inside the archive bytes */
	size_t size;
};

/*
 * Reads the members of an archive from its bytes.
 *
 * The bytes are untrusted: every header and size is checked against the
 * archive's size.  The bookkeeping members (named exactly "/", "//",
 * "/SYM64/", "__.SYMDEF" or "__.SYMDEF SORTED") are skipped; long names in
 * the "//" table ("/offset") and in the BSD form ("#1/length") are
 * resolved.  members gets one struct lk_ar_member per member, in archive
 * order; names go into arena.  path is used in messages.  Returns 0, or -1
 * after one diagnostic.
 */
int lk_ar_read(const unsigned char *bytes, size_t size, const char *path, struct zc_arena *arena, struct zc_vec *members, struct zc_diag *diag);

#endif
