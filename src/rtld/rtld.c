/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * zedBSD ELF runtime linker
 */

#include "src/rtld/rtld.h"

#include <link.h>
#include <uapi/auxv.h>
#include <rtld-abi.h>
#include <uapi/syscall.h>
#include <uapi/thread.h>
#include <uapi/usync.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

#if defined(HAL_ARCH_I386)
#define RTLD_MACHINE EM_386
#define RTLD_DATA ELFDATA2LSB
#define RTLD_RELATIVE R_386_RELATIVE
#define RTLD_PLATFORM "i386"
#elif defined(HAL_ARCH_X86_64)
#define RTLD_MACHINE EM_X86_64
#define RTLD_DATA ELFDATA2LSB
#define RTLD_RELATIVE R_X86_64_RELATIVE
#define RTLD_PLATFORM "x86_64"
#elif defined(HAL_ARCH_ARM64)
#define RTLD_MACHINE EM_AARCH64
#define RTLD_DATA ELFDATA2LSB
#define RTLD_RELATIVE R_AARCH64_RELATIVE
#define RTLD_PLATFORM "aarch64"
#elif defined(HAL_ARCH_SPARCV9)
#define RTLD_MACHINE EM_SPARCV9
#define RTLD_DATA ELFDATA2MSB
#define RTLD_RELATIVE R_SPARC_RELATIVE
#define RTLD_PLATFORM "sparcv9"
#elif defined(HAL_ARCH_RISCV64)
#define RTLD_MACHINE EM_RISCV
#define RTLD_DATA ELFDATA2LSB
#define RTLD_RELATIVE R_RISCV_RELATIVE
#define RTLD_PLATFORM "riscv64"
#elif defined(HAL_ARCH_ARMV7)
#define RTLD_MACHINE EM_ARM
#define RTLD_DATA ELFDATA2LSB
#define RTLD_RELATIVE R_ARM_RELATIVE
#define RTLD_PLATFORM "armv7"
#elif defined(HAL_ARCH_PPC32)
#define RTLD_MACHINE EM_PPC
#define RTLD_DATA ELFDATA2MSB
#define RTLD_RELATIVE R_PPC_RELATIVE
#define RTLD_PLATFORM "powerpc"
#elif defined(HAL_ARCH_PPC64)
#define RTLD_MACHINE EM_PPC64
#define RTLD_DATA ELFDATA2MSB
#define RTLD_RELATIVE R_PPC64_RELATIVE
#define RTLD_PLATFORM "powerpc64"
#else
#error unsupported runtime-linker architecture
#endif

/*
 * How far a dynamic TLS offset is biased.  On RISC-V the offsets a module
 * carries (the TLS_DTPREL64 values the linker writes and the loader
 * computes) are 0x800 below the variable's place in its block, so that a
 * 12-bit signed immediate reaches twice as far; __tls_get_addr adds the
 * bias back.  On PowerPC they are 0x8000 below it, for a 16-bit signed
 * immediate, on both the 32-bit and the 64-bit one.  The other processors
 * have none.
 *
 * Values referenced: LLVM 23.1 ld.lld, the value it writes into the GOT
 * entry of a TLS_DTPREL64 it resolves itself (the variable's offset less
 * 0x800), and the DTPREL32 value of a PowerPC one (less 0x8000, the
 * DTP_OFFSET of the 32-bit PowerPC ELF ABI's TLS section).
 */
#if defined(HAL_ARCH_RISCV64)
#define RTLD_DTV_OFFSET		((uintptr_t)0x800U)
#elif defined(HAL_ARCH_PPC32) || defined(HAL_ARCH_PPC64)
#define RTLD_DTV_OFFSET		((uintptr_t)0x8000U)
#else
#define RTLD_DTV_OFFSET		((uintptr_t)0)
#endif

/*
 * Whether the static TLS area lies above the thread pointer (variant I),
 * with the control block below it.
 *
 * On AArch64 and 64-bit RISC-V a linker turns an executable's own TLS
 * accesses into fixed offsets above the thread pointer (past a gap of two
 * words on AArch64), and an initial-exec access of a library into a
 * TLS_TPREL64 offset from the same pointer.  The loader therefore places
 * the static TLS area right after the control block's reserve and makes
 * the end of the reserve the thread pointer: the value the kernel puts
 * into TPIDR_EL0 or tp (uapi/tls.h, KERN_TLS_POINTER_OFFSET).  The runtime_tcb the C library keeps for a
 * thread is that same value, which the library only passes back to this
 * loader and to thread_create.  Elsewhere the area lies below the control
 * block (x86) or every module stays dynamic.
 *
 * Values referenced: ELF for the Arm 64-bit Architecture (AArch64),
 * the thread-local storage section (variant I, the 16-byte TCB at the
 * thread pointer), and the RISC-V ELF psABI, the thread-local storage
 * section (variant I, the TLS blocks from tp up).
 */
#if defined(HAL_ARCH_ARM64) || defined(HAL_ARCH_RISCV64)
#define RTLD_TLS_VARIANT_I	1
#endif

/*
 * A page of TLSDESC arguments an object needed beyond the ones it holds
 * itself (WS140): each argument's address is written into a descriptor,
 * so a page is never moved, only linked after the last.  The pages go
 * with the object.
 */

#define RTLD_TLSDESC_CHUNK	((RTLD_PAGE_SIZE - 2U * sizeof(void *)) / sizeof(struct __tls_index))

struct rtld_tlsdesc_chunk {
	struct rtld_tlsdesc_chunk *next;
	uintptr_t used;
	struct __tls_index index[RTLD_TLSDESC_CHUNK];
};

/*
 * One loaded object.
 *
 * Its program headers, and the mappings its segments were given (two a
 * load segment at most: the file and its zero fill), are kept in the
 * object when there are at most RTLD_PROGRAM_INLINE headers, and in a
 * program table otherwise (program_table).
 * Its dependencies likewise: RTLD_NEEDED_INLINE inside, else a mapping
 * (needed_mapping).  Its TLSDESC arguments: RTLD_TLSDESC_INLINE inside,
 * then pages linked from tlsdesc_chunks.  init_prev and init_next place it
 * in the list of initialized objects.  lookup_mark records the last walk over
 * objects that took it, and lookup_next the object that walk takes after it.
 * The loader lock guards all of these.
 */
struct rtld_object {
	char path[RTLD_PATH_MAX];
	uintptr_t base;
	int type;
	Elf_Phdr phdr_inline[RTLD_PROGRAM_INLINE];
	Elf_Phdr *phdr;
	unsigned phnum;
	struct rtld_program_table *program_table;
	Elf_Dyn *dynamic;
	size_t dynamic_count;
	const char *strtab;
	size_t strsz;
	Elf_Sym *symtab;
	uint32_t *hash;
	Elf_Addr *gnu_bloom;
	uint32_t *gnu_bucket;
	uint32_t *gnu_chain;
	uint32_t gnu_bucket_count;
	uint32_t gnu_symbol_offset;
	uint32_t gnu_bloom_count;
	uint32_t gnu_bloom_shift;
	uint32_t symbol_count;
	Elf_Versym *versym;
	Elf_Addr verdef_value;
	Elf_Addr verneed_value;
	uint32_t verdef_count;
	uint32_t verneed_count;
	Elf_Rel *rel;
	size_t rel_count;
	Elf_Rela *rela;
	size_t rela_count;
	void *jmprel;
	size_t jmprel_size;
	int pltrel;
	uintptr_t init;
	uintptr_t fini;
	uintptr_t *init_array;
	size_t init_count;
	uintptr_t *fini_array;
	size_t fini_count;
	uintptr_t *preinit_array;
	size_t preinit_count;
	uint32_t needed_offset_inline[RTLD_NEEDED_INLINE];
	struct rtld_object *needed_inline[RTLD_NEEDED_INLINE];
	uint32_t *needed_offset;
	struct rtld_object **needed;
	void *needed_mapping;
	size_t needed_mapping_size;
	unsigned needed_count;

	/* Set once load_dependencies() has filled in needed. */
	unsigned needed_loaded;
	const char *rpath;
	const char *runpath;
	struct rtld_object *loader_parent;
	unsigned relative_done;

	/* Set for an object that LD_PRELOAD named. */
	unsigned preloaded;

	/* The writable load segment the last relocation target fell in. */
	uintptr_t relocation_window_start;
	uintptr_t relocation_window_end;
	unsigned relocating;
	unsigned relocated;

	/*
	 * initialized is set once the object's constructors have started, and
	 * initializer is the number of the thread that runs them, 0 when none
	 * does: they have ended when initialized is set and initializer is 0.
	 * initialization_mark records the last walk that went into what the
	 * object needs (initialize_object).  The loader lock guards all three.
	 */
	uintptr_t initializer;
	uint32_t initialization_mark;
	unsigned initialized;
	dev_t device;
	ino_t inode;
	unsigned has_identity;

	/* This object's place in the list a debugger reads. */
	struct link_map map;
	uintptr_t mapping_start_inline[2U * RTLD_PROGRAM_INLINE];
	size_t mapping_size_inline[2U * RTLD_PROGRAM_INLINE];
	uintptr_t *mapping_start;
	size_t *mapping_size;
	unsigned mapping_capacity;
	unsigned mapping_count;
	uintptr_t tls_module_id;
	unsigned active;
	unsigned unloading;

	/*
	 * Set while the dlopen() that maps the object has not succeeded;
	 * dl_iterate_phdr, which takes no lock, passes the object over.
	 */
	unsigned loading;

	/*
	 * Keeps the object mapped until the process ends: one loaded at
	 * startup, one whose DT_FLAGS_1 holds DF_1_NODELETE, or one opened
	 * with RTLD_NODELETE.  dlclose() leaves it, so what it reaches stays
	 * too, and its destructors run only at process exit.
	 */
	unsigned permanent;

	/*
	 * Set while the object is in the global scope; global_next is then the
	 * object after it there.
	 */
	unsigned global;
	struct rtld_object *global_next;

	/*
	 * The object dlopen() named when it first loaded this one, NULL for one
	 * loaded at startup: RTLD_DEFAULT from the code of this object searches
	 * that object's group after the global scope.
	 */
	struct rtld_object *group;

	/*
	 * direct_refs counts the handles of the object and the holds that keep it
	 * while its constructors run, or until a destructor of one of its
	 * thread-local objects has run at a thread's end.  bindings lists the
	 * objects its references are bound to beyond what it needs, and
	 * bound_last the object the last reference recorded was bound to.  An
	 * object stays mapped while one that is held or never unloaded reaches it
	 * through what each needs and binds.
	 */
	unsigned direct_refs;
	struct rtld_binding *bindings;
	struct rtld_object *bound_last;
	uint32_t generation;
	struct __tls_index tlsdesc_inline[RTLD_TLSDESC_INLINE];
	struct rtld_tlsdesc_chunk *tlsdesc_chunks;
	struct rtld_tlsdesc_chunk *tlsdesc_last;
	unsigned tlsdesc_count;
	struct rtld_object *init_prev;
	struct rtld_object *init_next;
	uint32_t lookup_mark;
	struct rtld_object *lookup_next;
};

/*
 * A thread that sleeps until an object's constructors end.  It lives on that
 * thread's stack and is on initialization_waiters while the thread sleeps, so
 * that another thread can tell whether waiting for it would close a ring.
 */
struct rtld_initialization_waiter {
	uintptr_t thread;
	struct rtld_object *object;
	struct rtld_initialization_waiter *next;
};

/*
 * One object that another object's references are bound to and that it does
 * not name.  The records are carved from pages that are never returned, and a
 * record lives on the list of the object that holds the reference until that
 * object is unloaded, then on bindings_free.
 */
struct rtld_binding {
	struct rtld_binding *next;
	struct rtld_object *target;
};

/* The C library's __cxa_finalize(), which runs one object's exit handlers. */
typedef void (*rtld_exit_finalizer)(void *);

/*
 * A chunk of the object table (WS140): the first is static, the others
 * are mapped when the objects before them are all in use.  A chunk is
 * never released before the process ends, so an object's address never
 * changes, and the readers that take no lock (dl_iterate_phdr) may walk
 * the chain while it grows.
 */
struct rtld_object_chunk {
	struct rtld_object_chunk *next;
	struct rtld_object slots[RTLD_OBJECT_CHUNK];
};

/*
 * What an object holds outside itself, taken before its slot is cleared
 * and released afterwards (release_object): its dependency table,
 * its program table and its TLSDESC pages.
 */
struct rtld_object_tables {
	void *needed_mapping;
	size_t needed_mapping_size;
	struct rtld_program_table *program_table;
	struct rtld_tlsdesc_chunk *tlsdesc_chunks;
};

/*
 * The head of an object's program table (object_set_programs), before its
 * headers and mapping records.  dl_iterate_phdr reads the headers without
 * the loader lock, so a table is never unmapped: once its object goes it
 * is kept on a list for a later object to use again.
 */
struct rtld_program_table {
	struct rtld_program_table *next;
	size_t size;
};

struct rtld_tlsdesc {
	uintptr_t resolver;
	uintptr_t argument;
};

/*
 * A name being looked up, with its two hashes computed once rather than
 * once for every object the search visits.  A search for a version leaves
 * in unversioned the first definition without a version it passed over.
 */
struct rtld_symbol_name {
	const char *name;
	uint32_t gnu_hash;
	uint32_t elf_hash;
	unsigned hashed;
	Elf_Sym *unversioned;
};

#define RTLD_HANDLE_CHUNK	64U
#define RTLD_HANDLE_MAGIC	0x5a444c48U

struct rtld_handle {
	uint32_t magic;
	uint32_t generation;
	struct rtld_object *object;
	unsigned references;
	unsigned active;
	unsigned main_scope;
};

/*
 * A chunk of the handle table (WS140): the first is static, the others are
 * mapped when every handle before them is in use.  A chunk is never
 * released, so a closed handle stays readable for validate_handle to
 * refuse.  Handles are used under the loader lock only.
 */
struct rtld_handle_chunk {
	struct rtld_handle_chunk *next;
	struct rtld_handle slots[RTLD_HANDLE_CHUNK];
};

/* The TLS modules of a chunk; the first chunk's slot 0 is never used (id 0). */
#define RTLD_TLS_CHUNK 33U

/* The entries a thread's first TLS vector has room for. */
#define RTLD_DTV_INITIAL RTLD_TLS_CHUNK

struct rtld_tls_module {
	uintptr_t id;
	const void *init_image;
	size_t file_size;
	size_t memory_size;
	size_t alignment;
	struct rtld_object *owner;
	unsigned active;
	/*
	 * The segment's p_vaddr modulo its alignment.  The linker placed the
	 * variables for a block that starts there modulo the alignment, so
	 * every block of the module is placed the same way.
	 */
	size_t address_offset;
	/*
	 * Where a static module's block lies from the thread pointer: the
	 * distance below it to the block's start on x86 and above it on a
	 * variant I processor.  Zero for a dynamic module.
	 */
	size_t static_offset;
	unsigned is_static;
};

/*
 * A chunk of the TLS module table (WS140): module id N is slot N % 33 of
 * chunk N / 33.  The first is static, the others are mapped as ids grow,
 * and none is released, so __tls_get_addr, which takes no lock, may walk
 * the chain while it grows.
 */
struct rtld_tls_chunk {
	struct rtld_tls_chunk *next;
	struct rtld_tls_module slots[RTLD_TLS_CHUNK];
};

/*
 * The object table: the static first chunk and the last one linked.
 * object_count is how many slots have ever been used.  The chain and the
 * count grow at startup or under the loader lock; the count is published
 * with release order after its chunk is linked, and a reader without the
 * lock reads it with acquire order before it walks the chain.
 */
static struct rtld_object_chunk object_chunk_first;
static struct rtld_object_chunk *object_chunk_last = &object_chunk_first;
static unsigned object_count;

/* How many objects have been added and removed over the process's life. */
static unsigned long long rtld_object_generation;
static unsigned long long rtld_object_removals;

static struct rtld_object *main_object;
static struct rtld_object *interpreter_object;

/*
 * The initialized objects, oldest first: the order their finalizers run
 * in backwards.  Changed under the loader lock only.
 */
static struct rtld_object *initialization_head;
static struct rtld_object *initialization_tail;

/*
 * The number of the last walk over an object and what it needs (lookup_mark);
 * under the loader lock only.
 */
static uint32_t lookup_generation;

/*
 * The global scope, which a reference and a lookup in it search in this order:
 * the program, the objects loaded with it, then those opened with RTLD_GLOBAL
 * and what they need, in the order they joined.  An object joins at the end and
 * leaves only when it is unloaded, so joining never changes what an earlier
 * search found.  The loader itself is not in it.  Both are NULL until
 * rtld_main() fills them; after that under the loader lock only.
 */
static struct rtld_object *global_first;
static struct rtld_object *global_last;

/*
 * The object dlopen() named, while it binds the references of what that call
 * loaded: lookup_group() has linked the group from it through lookup_next, and
 * no other walk may start before it is NULL again.  It is NULL at startup and
 * at every other time.  Under the loader lock only.
 */
static struct rtld_object *relocation_group;

/* Program tables of objects gone, for reuse; under the loader lock only. */
static struct rtld_program_table *program_tables_free;

static unsigned startup_initialized;
static unsigned process_finalized;

/* The handle table: the static first chunk and the last one linked. */
static struct rtld_handle_chunk handle_chunk_first;
static struct rtld_handle_chunk *handle_chunk_last = &handle_chunk_first;

static uint32_t next_handle_generation = 1;
static volatile uint32_t loader_lock_word;
static uintptr_t loader_lock_owner;
static unsigned loader_lock_depth;

/*
 * The threads that sleep until a constructor ends, newest first; empty when
 * none does.  Under the loader lock only.
 */
static struct rtld_initialization_waiter *initialization_waiters;

/*
 * The word those threads sleep on.  It moves on when constructors end while a
 * thread waits, and in the child of a fork; a waiter reads it under the loader
 * lock, so a change after that reaches its wait.
 */
static volatile uint32_t initialization_sequence;

/*
 * The number of the last walk that started constructors (initialization_mark);
 * under the loader lock only.
 */
static uint32_t initialization_walk;

/*
 * The number of the thread that starts the program, while it runs the
 * constructors of the objects loaded with it, and 0 at every other time.
 * Under the loader lock only.
 */
static uintptr_t startup_thread;

/*
 * The records of struct rtld_binding that no object holds; empty until the
 * first binding is recorded.  Under the loader lock only, or before any other
 * thread exists.
 */
static struct rtld_binding *bindings_free;

/*
 * The number of the thread that unloads objects, and 0 when none does: one
 * thread at a time runs the destructors of the objects nothing uses and unmaps
 * them.  Under the loader lock only.
 */
static uintptr_t unload_thread;

/*
 * Nonzero only while dlopen() loads, when a failure is recorded for dlerror()
 * instead of ending the process.  Under the loader lock.
 */
static int load_recoverable;

/*
 * Set once the load has failed; load_failure and load_failure_length then hold
 * what the first failure said.  Under the loader lock.
 */
static int load_failure_pending;
static char load_failure[KERN_RTLD_DLERROR_SIZE];
static size_t load_failure_length;

static char loader_error[KERN_RTLD_DLERROR_SIZE];
static unsigned loader_error_pending;

/*
 * The TLS module table: the static first chunk and the last one linked.
 * tls_module_count is the highest id ever given; it grows under the loader
 * lock, with release order after the module is written, and
 * __tls_get_addr reads it with acquire order.
 */
static struct rtld_tls_chunk tls_chunk_first;
static struct rtld_tls_chunk *tls_chunk_last = &tls_chunk_first;
static uintptr_t tls_module_count;
static uint64_t tls_generation;

/*
 * The static TLS area.
 *
 * A linker turns a main executable's access to its own thread-local storage
 * into a fixed displacement from the thread pointer (below it on x86, above
 * it on a variant I processor), and it does so whatever model the compiler
 * asked for, because an executable is never loaded at a second address.
 * Nothing relocates such an access, so the program only works if its TLS
 * block really is there.  The executable and the objects loaded alongside
 * it are therefore given one contiguous area next to the thread pointer,
 * laid out once before any relocation is processed.  An object that
 * arrives later through dlopen() cannot join that area and keeps a
 * separately allocated block reached through __tls_get_addr.
 *
 * static_tls_distance is the area's size: on x86 from the start of the
 * lowest block up to the thread pointer, on a variant I processor from
 * the thread pointer to the end of the highest block, the ABI's gap and
 * the padding between blocks included.  The template holds the area's
 * initial bytes in the same order, once relocation has filled them in.
 */

static uintptr_t static_tls_distance;
static void *static_tls_template;
static size_t static_tls_template_size;
static size_t static_tls_alignment = 1;

#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_I386) || defined(RTLD_TLS_VARIANT_I)
static unsigned static_tls_sealed;
#endif

static struct __rtld_tcb *rtld_threads;
static uint32_t next_object_generation = 1;

/*
 * What a debugger reads to find the loaded objects.
 *
 * A debugger stops a program it did not load, so it has no list of its
 * own.  It finds this structure through the DT_DEBUG entry of the
 * executable, which is filled in below, and walks the objects from it.
 *
 * The list is published only while r_state says it is consistent, and the
 * loader calls the function r_brk names before and after it changes
 * anything.  A debugger plants a breakpoint there to be told.
 */
__attribute__((visibility("default")))
struct r_debug _r_debug = { 1, NULL, 0, RT_CONSISTENT, 0 };

static struct link_map *debug_map_tail;

/* The object table's helpers (WS140), used from the debugger interface on. */
static struct rtld_object *object_at(unsigned index);
static int object_chunk_grow(void);
static struct rtld_program_table *program_table_take(size_t size);
static int object_set_programs(struct rtld_object *object, const Elf_Phdr *phdr, unsigned phnum);
static Elf_Phdr *read_program_headers(int fd, const Elf_Ehdr *header, Elf_Phdr *room, unsigned room_count, size_t *mapping_size);
#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_ARM64)
static struct __tls_index *tlsdesc_slot(struct rtld_object *object);
#endif
static void object_tables_take(const struct rtld_object *object, struct rtld_object_tables *tables);
static void object_tables_release(const struct rtld_object_tables *tables);
static int object_reserve_needed(struct rtld_object *object);
static void object_clear(struct rtld_object *object);

#if defined(HAL_ARCH_I386) && !defined(__GCC_HAVE_SYNC_COMPARE_AND_SWAP_4)
/*
 * The loader's own atomic runtime, for a loader built for the i386 itself.
 *
 * The i386 has no CMPXCHG, so the compiler calls the __atomic_* functions
 * for the loader's atomic loads, stores and exchanges.  The C library's
 * runtime is not mapped while the loader relocates itself, so the loader
 * carries the three it uses.  An aligned 4-byte MOV and an XCHG are atomic on
 * every x86, and the loader's atomic objects are the loader's own, so no lock
 * is needed.  The functions are hidden: a program's calls still reach the C
 * library's runtime.
 */
uint32_t rtld_atomic_load_4(const volatile void *object, int order) __asm__("__atomic_load_4") __attribute__((visibility("hidden")));
void rtld_atomic_store_4(volatile void *object, uint32_t value, int order) __asm__("__atomic_store_4") __attribute__((visibility("hidden")));
uint32_t rtld_atomic_exchange_4(volatile void *object, uint32_t value, int order) __asm__("__atomic_exchange_4") __attribute__((visibility("hidden")));
#endif

/*
 * The function a debugger stops on.  It does nothing: being called is the
 * whole of what it says.  It is kept from being optimised away or folded
 * with another empty function, because its address is the interface.
 */
__attribute__((visibility("default"), noinline))
void
_rtld_debug_state(void)
{
	__asm__ volatile("" ::: "memory");
}

#if defined(HAL_ARCH_I386) && !defined(__GCC_HAVE_SYNC_COMPARE_AND_SWAP_4)
/*
 * Loads a 4-byte atomic object of the loader.
 */
uint32_t
rtld_atomic_load_4(
	const volatile void *object,
	int order)
{
	const volatile uint32_t *word;
	uint32_t value;

	(void)order;

	word = object;

	/* Reads the word, keeping later accesses after the read. */
	value = *word;
	__asm__ volatile("" ::: "memory");

	/* Reports the value the object held. */
	return value;
}

/*
 * Stores a 4-byte atomic object of the loader.
 */
void
rtld_atomic_store_4(
	volatile void *object,
	uint32_t value,
	int order)
{
	volatile uint32_t *word;

	(void)order;

	word = object;

	/* Writes the word with XCHG, which orders every access around it. */
	__asm__ volatile("xchgl %0, %1"
	    : "+r"(value), "+m"(*word)
	    :
	    : "memory");
}

/*
 * Exchanges a 4-byte atomic object of the loader with a value.
 */
uint32_t
rtld_atomic_exchange_4(
	volatile void *object,
	uint32_t value,
	int order)
{
	volatile uint32_t *word;

	(void)order;

	word = object;

	/* Swaps the word and the value; XCHG locks the bus by itself. */
	__asm__ volatile("xchgl %0, %1"
	    : "+r"(value), "+m"(*word)
	    :
	    : "memory");

	/* Reports the value the object held before. */
	return value;
}
#endif

/* Announces that the list is about to change, and then that it has. */
static void
debug_state_change(
	int state)
{
	_r_debug.r_state = state;
	_rtld_debug_state();
}

/* Adds one object to the end of the list a debugger walks. */
static void
debug_map_add(
	struct rtld_object *object)
{
	struct link_map *map;

	map = &object->map;
	map->l_addr = (ElfW_Addr)object->base;
	map->l_name = object->path;
	map->l_ld = (ElfW_Dyn *)object->dynamic;
	map->l_next = NULL;
	map->l_prev = debug_map_tail;

	/* Handles the first object, which the structure itself names. */
	if (debug_map_tail == NULL)
		_r_debug.r_map = map;
	else
		debug_map_tail->l_next = map;
	debug_map_tail = map;
}

/*
 * Adds every object a load brought in that is not in the list yet.  One
 * dlopen() may bring in a whole closure of dependencies, and a debugger
 * is told about all of them at once rather than one at a time.
 */
static void
debug_map_publish(
	void)
{
	struct rtld_object *object;
	unsigned index;
	int added;

	added = 0;

	/* Process each remaining element. */
	for (index = 0; index < object_count; index++) {
		/* Only an object in the process now that is not published yet. */
		object = object_at(index);
		if (!object->active || object->unloading || object->map.l_name != NULL)
			continue;

		/* Announces the change once, before the first addition. */
		if (!added) {
			debug_state_change(RT_ADD);
			added = 1;
		}
		debug_map_add(object);
	}

	/* Handles the addition condition. */
	if (added)
		debug_state_change(RT_CONSISTENT);
}

/* Removes one object from the list a debugger walks. */
static void
debug_map_remove(
	struct rtld_object *object)
{
	struct link_map *map;

	map = &object->map;

	/* Handles an object that was never published. */
	if (map->l_prev == NULL && _r_debug.r_map != map)
		return;
	if (map->l_prev != NULL)
		map->l_prev->l_next = map->l_next;
	else
		_r_debug.r_map = map->l_next;
	if (map->l_next != NULL)
		map->l_next->l_prev = map->l_prev;
	else
		debug_map_tail = map->l_prev;
	map->l_next = NULL;
	map->l_prev = NULL;
}

static void *rtld_dlsym_common(void *value, const char *name, const char *version, const void *caller);
static void *rtld_object_hold(const void *address);
static void rtld_object_drop(void *held);

__attribute__((visibility("default")))
const struct __rtld_exports __rtld_exports = {
    .abi_version = KERN_RTLD_ABI_VERSION,
    .struct_size = sizeof(struct __rtld_exports),
    .startup_init = __rtld_startup_init,
    .process_fini = __rtld_process_fini,
    .dlopen = __rtld_dlopen,
    .dlsym = __rtld_dlsym,
    .dlvsym = __rtld_dlvsym,
    .dlclose = __rtld_dlclose,
    .dlerror = __rtld_dlerror,
    .thread_alloc = __rtld_thread_alloc,
    .thread_free = __rtld_thread_free,
    .thread_attach = __rtld_thread_attach,
    .pthread_private = __rtld_pthread_private,
    .fork_prepare = __rtld_fork_prepare,
    .fork_parent = __rtld_fork_parent,
    .fork_child = __rtld_fork_child,
    .tls_get_addr = __tls_get_addr,
    .dladdr = __rtld_dladdr,
    .dl_iterate_phdr = __rtld_dl_iterate_phdr,
    .dlsym_from = rtld_dlsym_common,
    .object_hold = rtld_object_hold,
    .object_drop = rtld_object_drop,
};


static intptr_t syscall6(uint32_t number, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5);
static void *tls_map(size_t size);
static uintptr_t page_ceil(uintptr_t value);
static intptr_t map_call(uintptr_t address, size_t size, int prot, int flags, int fd, uintptr_t offset);
static int raw_error(intptr_t value);
static void tls_unmap(void *address, size_t size);
static void loader_lock(void);
static uintptr_t current_tid(void);
static void loader_unlock(void);
static void *allocate_tls_block(const struct rtld_tls_module *module);
static void free_tls_block(const struct rtld_tls_module *module, void *block);
static uintptr_t thread_pointer(void);
static struct __rtld_tcb *thread_control(void);
static struct __rtld_tcb *control_of_value(intptr_t value);
static void layout_static_tls(void);
static void populate_static_tls_template(void);
#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_I386)
static uintptr_t static_tls_place(struct rtld_tls_module *module, uintptr_t offset);
#endif
#if defined(RTLD_TLS_VARIANT_I)
static uintptr_t static_tls_place_above(struct rtld_tls_module *module, uintptr_t offset);
#endif
static struct rtld_tls_module *tls_module_at(uintptr_t id);
static uintptr_t tls_module_new_id(void);
static void dtv_grow(struct __rtld_tcb *tcb, uintptr_t module);
#if defined(HAL_ARCH_X86_64) || defined(RTLD_TLS_VARIANT_I)
static uintptr_t static_tls_displacement(const struct rtld_object *owner);
#endif
static uint32_t initialization_walk_next(void);
static void initialize_group(struct rtld_object *object);
static int initialize_object(struct rtld_object *object, uint32_t walk);
static int wait_for_initialization(struct rtld_object *object);
static int initialization_may_wait(const struct rtld_object *object);
static void clear_loader_error(void);
static void set_loader_error(const char *message);
static struct rtld_handle *allocate_handle(struct rtld_object *object, int main_scope);
static struct rtld_handle *handle_of_object(const struct rtld_object *object, int main_scope);
static struct rtld_handle *handle_free_slot(void);
static const char *dlopen_bare_name(const char *path);
static int dlopen_names_file(const char *path);
static const char *object_basename(const char *path);
static int preflight_dlopen_file(int fd);
static int valid_elf_header(const Elf_Ehdr *header, int expected_type);
static int validate_file_programs(const Elf_Ehdr *header, const Elf_Phdr *phdr, off_t file_size);
static int temporary_writable_plt(const Elf_Phdr *program);
static uintptr_t page_floor(uintptr_t value);
static struct rtld_object *load_object(const char *name, struct rtld_object *requester);
static struct rtld_object *load_object_path(const char *file_path);
static void load_preload_objects(void);
static void preload_ignored(const char *name, size_t length, const char *reason);
static struct rtld_object *load_object_file(intptr_t fd, const char path[RTLD_PATH_MAX], struct rtld_object *requester);
static intptr_t open_dependency(const char *name, size_t name_length, const struct rtld_object *requester, char path[RTLD_PATH_MAX]);
static intptr_t open_search_list(const char *list, const struct rtld_object *owner, const char *name, size_t name_length, char path[RTLD_PATH_MAX]);
static intptr_t open_search_candidate(const char *directory, size_t directory_length, const char *name, size_t name_length, char path[RTLD_PATH_MAX]);
static struct rtld_object *find_identity(const struct stat *status);
static struct rtld_object *find_open_file(intptr_t fd);
static struct rtld_object *new_object(const char *path);
static void copy_path(char destination[RTLD_PATH_MAX], const char *source);
static int absolute_path(char out[RTLD_PATH_MAX], const char *path);
static size_t path_directory(const char *path, char directory[RTLD_PATH_MAX]);
static int resolve_main_path(const char *execfn);
static struct rtld_object *new_object_absolute(const char *path);
static void load_failure_begin(void);
static void load_failure_add(const char *text);
static int load_failure_end(void);
static int load_failed(const char *message);
static int load_failed_dependency(const char *message, const char *name, const struct rtld_object *requester);
static int load_failed_symbol(const char *name, const char *version, const struct rtld_object *requester);
static struct rtld_object *load_new_object(const char *name, const char *full_path, int names_file, int *present);
static int map_one_segment(struct rtld_object *object, int fd, const Elf_Phdr *program);
static int object_reserve_span(struct rtld_object *object, uintptr_t low);
static int segment_prot(uint32_t flags);
static void remember_mapping(struct rtld_object *object, uintptr_t start, size_t size);
static int parse_dynamic(struct rtld_object *object);
static uintptr_t object_pointer(const struct rtld_object *object, Elf_Addr value, size_t size, uint32_t required);
static int object_contains(const struct rtld_object *object, uintptr_t address, size_t size, uint32_t required);
static size_t object_readable_bytes(const struct rtld_object *object, Elf_Addr value);
static int validate_verdef(struct rtld_object *object);
static Elf_Addr version_offset(Elf_Addr value, uint32_t offset);
static const char *dynamic_string(struct rtld_object *object, uint32_t offset);
static int bounded_string(const char *string, size_t capacity, size_t *length_out);
static int validate_verneed(struct rtld_object *object);
static int register_tls_module(struct rtld_object *object);
static int load_dependencies(void);

/*
 * Supports the environment lookup operation.
 *
 * Returns the value of one variable, or NULL when it is absent or empty.
 * The loader runs before the C library, so it reads the vector itself.
 */
static const char *
find_environment(
	char **environment,
	const char *name)
{
	size_t length;
	char **entry;

	/* Handles the environment availability. */
	if (environment == NULL)
		return NULL;
	length = rtld_strlen(name);

	/* Process each remaining element. */
	for (entry = environment; *entry != NULL; entry++) {
		const char *text = *entry;
		size_t index;

		/* Compares the name up to its separator. */
		for (index = 0; index < length; index++) {
			if (text[index] != name[index])
				break;
		}
		if (index != length || text[length] != '=')
			continue;

		/* An empty value is the same as an absent one. */
		if (text[length + 1U] == '\0')
			return NULL;

		/* Returns the computed result. */
		return &text[length + 1U];
	}

	/* Reports that no result is available. */
	return NULL;
}

/*
 * The directories LD_LIBRARY_PATH named, or NULL when the variable was
 * absent, empty, or withheld because the program is running with privileges
 * its invoker does not have.
 */
static const char *library_path;

/*
 * The shared objects LD_PRELOAD named, or NULL when the variable was
 * absent, empty, or withheld for the same reason as library_path.
 */
static const char *preload_list;

/*
 * Whether the program runs with privileges its invoker does not have (the
 * kernel's AT_SECURE: a setuid or setgid program).
 *
 * It is set once, before any object is searched for, and never changes.  A
 * search entry that names $ORIGIN or a directory relative to the current
 * one is left out while it is set, because the caller chooses the program's
 * path and its current directory, and so would choose the code that runs
 * with the privileges.
 */
static int secure_mode;

/*
 * The path of the main program as an absolute path with its last symbolic
 * link followed: the directory $ORIGIN means for the program.
 *
 * It is written once by resolve_main_path() in rtld_main and is the name of
 * the main object when it is set.  It is empty when the path could not be
 * made absolute, and then the main object keeps the name the kernel gave.
 */
static char main_path[RTLD_PATH_MAX];

static int relocate_object(struct rtld_object *object);
static int apply_value(struct rtld_object *object, uintptr_t offset, uint32_t type, uint32_t symbol_index, uintptr_t addend, int is_rela);
static uintptr_t resolve_relocation_symbol(struct rtld_object *object, uint32_t index);
static uintptr_t symbol_value(struct rtld_object *object, const Elf_Sym *symbol);
static uintptr_t requested_address(struct rtld_object *object, const Elf_Sym *symbol);
static uintptr_t lookup_symbol_version(struct rtld_object *requester, const char *name, const char *required_version, int weak);
static int reserved_loader_symbol(const char *name);
static Elf_Sym *lookup_in_object_hashed(struct rtld_object *object, struct rtld_symbol_name *symbol_name, const char *required_version);
static Elf_Sym *lookup_gnu_hash(struct rtld_object *object, struct rtld_symbol_name *symbol_name, const char *required_version);
static Elf_Sym *lookup_for_reference(struct rtld_object *object, struct rtld_symbol_name *symbol_name, const char *required_version);
static Elf_Sym *lookup_for_request(struct rtld_object *object, struct rtld_symbol_name *symbol_name, const char *required_version);
static int relocation_target_writable(struct rtld_object *object, uintptr_t address, size_t size);
static void hash_symbol_name(struct rtld_symbol_name *symbol_name);
static Elf_Sym *match_symbol(struct rtld_object *object, uint32_t index, struct rtld_symbol_name *wanted, const char *required_version);
static int symbol_version_matches(struct rtld_object *object, uint32_t symbol_index, const char *required_version);
static const char *defined_version_name(struct rtld_object *object, uint16_t version_index);
static const char *relocation_version_name(struct rtld_object *object, uint32_t symbol_index);
static const char *required_version_name(struct rtld_object *object, uint16_t version_index);
static Elf_Sym *resolve_tls_symbol(struct rtld_object *object, uint32_t index, struct rtld_object **owner);
static int remember_binding(struct rtld_object *object, struct rtld_object *owner);
static void unload_unused_objects(void);
static void mark_used_objects(void);
static struct rtld_object *mark_add(struct rtld_object *object, struct rtld_object *last);
static void finalize_unused_object(struct rtld_object *object);
static void forget_group(struct rtld_object *object);
static void release_object(struct rtld_object *object);
static void remove_initialization_record(struct rtld_object *object);
static void finalize_object_unlocked(struct rtld_object *object);
static uintptr_t object_header_address(const struct rtld_object *object);
static rtld_exit_finalizer exit_handler_finalizer(void);
static void lookup_generation_next(void);
static void lookup_group(struct rtld_object *object);
static struct rtld_object *lookup_walk_extend(struct rtld_object *current, struct rtld_object *last);
static void global_scope_add(struct rtld_object *object);
static void global_scope_add_group(struct rtld_object *object);
static void global_scope_remove(struct rtld_object *object);
static Elf_Sym *find_definition(struct rtld_symbol_name *symbol_name, const char *version, struct rtld_object **owner);
static struct rtld_handle *validate_handle(void *value);
static struct rtld_object *caller_group(const void *caller);
static uintptr_t lookup_global_optional(const char *name, const char *version, int *found);
static uintptr_t lookup_handle_graph(struct rtld_object *object, const char *name, const char *version, int *found);
static int bootstrap_relative(uintptr_t base, const Elf_Phdr *phdr, unsigned phnum);
static void setup_premapped_object(struct rtld_object *object, uintptr_t base, const Elf_Phdr *phdr, unsigned phnum, int type);
#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_ARM64)
static int install_tlsdesc(struct rtld_object *object, uintptr_t address, uint32_t symbol_index, uintptr_t addend);
#endif
#if defined(HAL_ARCH_SPARCV9)
static void sparcv9_patch_jmp_slot(uint32_t *where, uintptr_t value);
#endif

/*
 * Implements the rtld debug operation.
 */
void
rtld_debug(
	const char *message)
{
	/* Handles the message availability. */
	if (message != NULL) {
		(void)syscall6(KERN_SYS_write, 2, (uintptr_t)message,
			       rtld_strlen(message), 0, 0, 0);
	}
}

/*
 * Implements the rtld fatal operation.
 */
void
rtld_fatal(
	const char *message)
{
	rtld_debug("ld.so: ");
	rtld_debug(message != NULL ? message : "runtime linker failure");
	rtld_debug("\n");
	(void)syscall6(KERN_SYS_exit, 127, 0, 0, 0, 0, 0);

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
	}
}

/*
 * Implements the rtld abi version operation.
 */
__attribute__((visibility("default"))) unsigned
__rtld_abi_version(
	void)
{
	/* Returns the computed result. */
	return KERN_RTLD_ABI_VERSION;
}

/*
 * Allocates a thread's control block, static TLS area and TLS vector.
 *
 * What it reports in out is the thread's TLS value, the one thread_create
 * and thread_self take: the control block's address on x86 and the
 * thread pointer past the control block's reserve on a variant I
 * processor (uapi/tls.h).  The C library keeps it as the thread's
 * runtime_tcb and only hands it back.
 */
__attribute__((visibility("default"))) int
__rtld_thread_alloc(
	void *pthread_private,
	struct __rtld_tcb **out)
{
	struct __rtld_tcb *tcb;
	unsigned char *mapping;
	unsigned char *area;
	void **dtv;
	size_t dtv_count;
	size_t payload;
	size_t size;

	/* Handles the out availability. */
	if (out == NULL)
		return -1;
	*out = NULL;

	/*
	 * One mapping holds the static area and the control block, so that
	 * the thread pointer stays a page boundary and the whole thread is
	 * released in a single unmap.
	 */
	payload = (size_t)page_ceil(static_tls_distance);
	size = payload + KERN_TLS_TCB_RESERVE;
	mapping = tls_map(size);

	/* Handles the mapping availability. */
	if (mapping == NULL)
		return -1;

#if defined(RTLD_TLS_VARIANT_I)
	/* The control block first; the area starts at the thread pointer past its reserve. */
	tcb = (struct __rtld_tcb *)mapping;
	area = mapping + KERN_TLS_TCB_RESERVE;
#else
	/* The area first; the control block starts at the thread pointer where it ends. */
	tcb = (struct __rtld_tcb *)(mapping + payload);
	area = (unsigned char *)tcb - static_tls_distance;
#endif

	/*
	 * The TLS vector: room for every module there is now, at least
	 * RTLD_DTV_INITIAL, and two entries past the end for the chain of the
	 * vectors it replaces (WS140 D6), which starts empty.  A module
	 * registered after this is read makes __tls_get_addr grow it.
	 */
	dtv_count = __atomic_load_n(&tls_module_count, __ATOMIC_ACQUIRE) + 1U;
	if (dtv_count < RTLD_DTV_INITIAL)
		dtv_count = RTLD_DTV_INITIAL;

	/* Maps it (zeroed, so the chain's two entries start empty). */
	dtv = tls_map((dtv_count + 2U) * sizeof(*dtv));

	/* Handles the dtv availability. */
	if (dtv == NULL) {
		tls_unmap(mapping, size);

		/* Reports operation failure. */
		return -1;
	}

	/* Anonymous memory leaves .tbss zeroed; only the template is copied. */
	if (static_tls_template_size != 0) {
		rtld_memcpy(area,
			    static_tls_template, static_tls_template_size);
	}

	/* The control block: the static area, the TLS vector and the thread's record. */
	rtld_memset(tcb, 0, sizeof(*tcb));
	tcb->tls.self = (uintptr_t)tcb;
	tcb->tls.mapping_base = (uintptr_t)mapping;
	tcb->tls.mapping_size = size;
	tcb->tls.template_address = (uintptr_t)static_tls_template;
	tcb->tls.template_size = static_tls_template_size;
	tcb->tls.memory_size = static_tls_distance;
	tcb->tls.alignment = static_tls_alignment;
	tcb->tls.distance = static_tls_distance;
	rtld_memset(dtv, 0, (dtv_count + 2U) * sizeof(*dtv));
	tcb->dtv = dtv;
	tcb->dtv_count = dtv_count;
	tcb->dtv_generation = tls_generation;
	tcb->pthread_private = pthread_private;
	loader_lock();
	tcb->rtld_next = rtld_threads;
	rtld_threads = tcb;
	loader_unlock();

	/* Succeeded: the thread's TLS value. */
	*out = (struct __rtld_tcb *)kern_tls_pointer_from_control((uintptr_t)tcb);
	return 0;
}

/*
 * Frees a finished thread's control block, static TLS area, TLS vector
 * and dynamic TLS blocks.
 *
 * handle is the TLS value __rtld_thread_alloc reported for the thread.
 */
__attribute__((visibility("default"))) void
__rtld_thread_free(
	struct __rtld_tcb *handle)
{
	intptr_t current;
	uintptr_t id;
	uintptr_t count;
	struct __rtld_tcb *tcb;
	struct __rtld_tcb **link;
	struct rtld_tls_module *module;
	void **dtv;
	void **retired;
	size_t dtv_count;
	size_t retired_count;

	/* The control block below the thread's TLS value. */
	tcb = (struct __rtld_tcb *)kern_tls_control_from_pointer((uintptr_t)handle);
	if (tcb == NULL)
		return;

	/* Refuses to free the calling thread's own TLS. */
	current = syscall6(KERN_SYS_thread_self, KERN_THREAD_SELF_GET_TLS, 0, 0, 0, 0, 0);
	if (!raw_error(current) && (uintptr_t)current == (uintptr_t)handle)
		rtld_fatal("attempt to free current thread TLS");
	loader_lock();

	/* Process each element required by the operation. */
	for (link = &rtld_threads; *link != NULL; link = &(*link)->rtld_next) {
		/* Handles the link condition. */
		if (*link == tcb) {
			*link = tcb->rtld_next;
			break;
		}
	}

	/*
	 * Frees the thread's dynamic blocks, which its current vector holds.
	 * The lock stays held: off the list, the thread is passed over by a
	 * dlclose(), and the next dlopen() may give a block's module id to a
	 * module of another size.
	 */
	count = __atomic_load_n(&tls_module_count, __ATOMIC_ACQUIRE);
	if (tcb->dtv != NULL) {
		for (id = 1; id < tcb->dtv_count && id <= count; id++) {
			/* A block this thread allocated. */
			if (tcb->dtv[id] != NULL) {
				module = tls_module_at(id);
				free_tls_block(module, tcb->dtv[id]);
			}
		}
	}

	loader_unlock();

	/* Frees the vector, then each one it replaced, along their chain. */
	dtv = tcb->dtv;
	dtv_count = tcb->dtv_count;
	while (dtv != NULL) {
		/* The link to the one before, read before this one goes. */
		retired = (void **)dtv[dtv_count];
		retired_count = (size_t)(uintptr_t)dtv[dtv_count + 1U];
		tls_unmap(dtv, (dtv_count + 2U) * sizeof(*dtv));
		dtv = retired;
		dtv_count = retired_count;
	}
	tcb->dtv = NULL;

	/* The control block sits inside the mapping it records, not at it. */
	tls_unmap((void *)tcb->tls.mapping_base, tcb->tls.mapping_size);
}

/*
 * Implements the rtld thread attach operation.
 */
__attribute__((visibility("default"))) int
__rtld_thread_attach(
	void *pthread_private)
{
	intptr_t value;
	struct __rtld_tcb *tcb;

	value = syscall6(KERN_SYS_thread_self,
				  KERN_THREAD_SELF_GET_TLS, 0, 0, 0, 0, 0);

	/* Handles an operation failure. */
	if (raw_error(value))
		return -1;

	/* A thread without TLS gets it now; tcb is then its TLS value. */
	if (value == 0) {
		/* Handles a failed rtld thread alloc operation. */
		if (__rtld_thread_alloc(pthread_private, &tcb) != 0)
			return -1;
		value =
		    syscall6(KERN_SYS_thread_self, KERN_THREAD_SELF_SET_TLS,
			     (uintptr_t)tcb, 0, 0, 0, 0);

		/* Handles an operation failure. */
		if (raw_error(value)) {
			__rtld_thread_free(tcb);

			/* Reports operation failure. */
			return -1;
		}

		/* Reports successful completion. */
		return 0;
	}

	/* The control block of the thread's TLS value. */
	tcb = control_of_value(value);
	if (tcb == NULL)
		return -1;

	/* Handles the dtv availability. */
	if (tcb->dtv == NULL || tcb->pthread_private != NULL)
		return -1;
	tcb->pthread_private = pthread_private;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the rtld pthread private operation.
 */
__attribute__((visibility("default"))) void *
__rtld_pthread_private(
	void)
{
	struct __rtld_tcb *tcb;

	/* The calling thread's control block; a thread without one has no pthread record. */
	tcb = thread_control();
	if (tcb == NULL)
		return NULL;

	/* Reports the thread's pthread record. */
	return tcb->pthread_private;
}

/*
 * Implements the tls get addr operation.
 */
__attribute__((visibility("default"))) void *
__tls_get_addr(
	const struct __tls_index *index)
{
	struct __rtld_tcb *tcb;
	struct rtld_tls_module *module;
	uintptr_t count;
	uintptr_t offset;
	unsigned active;
	void *block;

	/* Refuses an id no module was given; the count is read before the chain. */
	count = __atomic_load_n(&tls_module_count, __ATOMIC_ACQUIRE);
	if (index == NULL || index->module == 0 || index->module > count)
		rtld_fatal("invalid TLS index");

	/* The variable's place in its module's block, with the bias taken off. */
	offset = index->offset + RTLD_DTV_OFFSET;

	/* The calling thread's control block, read without a system call where the processor holds it. */
	tcb = thread_control();
	if (tcb == NULL)
		rtld_fatal("thread has no TLS control block");

	/*
	 * The module, written before it was marked active.  A zero offset
	 * asks for the local-dynamic model's anchor, to which the code adds
	 * each variable's own biased offset; on 32-bit PowerPC the anchor is
	 * 0x8000 past the block's start, beyond the end of a small block.
	 */
	module = tls_module_at(index->module);
	active = __atomic_load_n(&module->active, __ATOMIC_ACQUIRE);
	if (!active)
		rtld_fatal("invalid TLS module access");
	if (offset >= module->memory_size && index->offset != 0)
		rtld_fatal("invalid TLS module access");

	/* A module in the static area is already present in every thread. */
	if (module->is_static) {
#if defined(RTLD_TLS_VARIANT_I)
		/* Its block lies static_offset above the thread pointer. */
		return (unsigned char *)kern_tls_pointer_from_control((uintptr_t)tcb) +
		       module->static_offset + offset;
#else
		/* Its block lies static_offset below the thread pointer. */
		return (unsigned char *)tcb - module->static_offset +
		       offset;
#endif
	}

	/* A thread without a vector cannot reach a dynamic module. */
	if (tcb->dtv == NULL)
		rtld_fatal("invalid TLS module access");

	/* A module registered after the vector was sized: it grows (WS140 D6). */
	if (index->module >= tcb->dtv_count)
		dtv_grow(tcb, index->module);

	/* The thread's block of the module. */
	block = tcb->dtv[index->module];

	/* Handles the block availability. */
	if (block == NULL) {
		block = allocate_tls_block(module);

		/* Handles the block availability. */
		if (block == NULL)
			rtld_fatal("cannot allocate TLS block");
		tcb->dtv[index->module] = block;
	}
	tcb->dtv_generation = tls_generation;

	/* Returns the computed result. */
	return (unsigned char *)block + offset;
}

/*
 * Replaces the calling thread's TLS vector with one large enough for
 * module, at least twice the old size.  The old vector is not freed and
 * not changed: an access that a signal interrupted after reading it still
 * reads right values from it.  It is linked from the two entries past the
 * new one's end (its address, then its size) and freed with the thread
 * (__rtld_thread_free).  Only the thread itself grows its vector; the
 * loader lock orders it against release_object, which clears entries of
 * every thread's vector.
 */
static void
dtv_grow(
	struct __rtld_tcb *tcb,
	uintptr_t module)
{
	void **dtv;
	size_t count;
	size_t i;

	/* Copies the vector into a larger one and publishes it. */
	loader_lock();

	/* Grown already on another path: nothing to do. */
	if (module < tcb->dtv_count) {
		loader_unlock();
		return;
	}

	/* Twice as large, or large enough for the module. */
	count = tcb->dtv_count * 2U;
	if (count < module + 1U)
		count = module + 1U;

	/* A size whose bytes, with the chain's two entries, fit a size_t. */
	if (count > SIZE_MAX / sizeof(*dtv) - 2U)
		rtld_fatal("TLS vector is too large");

	/* The new vector; without memory the process cannot go on (WS140 U2). */
	dtv = tls_map((count + 2U) * sizeof(*dtv));
	if (dtv == NULL)
		rtld_fatal("cannot allocate TLS vector");

	/* The thread's blocks, then the link to the old vector. */
	for (i = 1; i < tcb->dtv_count; i++)
		dtv[i] = tcb->dtv[i];

	/* The link to the old vector, past the new one's entries. */
	dtv[count] = (void *)tcb->dtv;
	dtv[count + 1U] = (void *)(uintptr_t)tcb->dtv_count;

	/* The vector first, then its size, so the size never outgrows it. */
	__atomic_store_n(&tcb->dtv, dtv, __ATOMIC_RELEASE);
	__atomic_store_n(&tcb->dtv_count, count, __ATOMIC_RELEASE);

	loader_unlock();
}

#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_ARM64)
/*
 * Implements the d tlsdesc resolve operation.
 */
__attribute__((visibility("hidden"))) uintptr_t
d_tlsdesc_resolve(
	const struct rtld_tlsdesc *descriptor)
{
	const struct __tls_index *index;
	intptr_t base;
	void *address;

	/* Handles the descriptor availability. */
	if (descriptor == NULL || descriptor->argument == 0)
		rtld_fatal("invalid TLSDESC argument");
	index = (const struct __tls_index *)descriptor->argument;
	address = __tls_get_addr(index);

	/* The base the descriptor's offset is from: the calling thread's pointer. */
	base = (intptr_t)thread_pointer();
	if (base == 0)
		rtld_fatal("thread has no TLSDESC base");

	/* Returns the computed result. */
	return (uintptr_t)address - (uintptr_t)base;
}
#endif

#if defined(HAL_ARCH_I386)
/*
 * Implements the tls get addr operation.
 */
__attribute__((visibility("default"), regparm(1))) void *
___tls_get_addr(
	const struct __tls_index *index)
{
	void *function_result;

	/* Obtains the tls get addr result. */
	function_result = __tls_get_addr(index);

	/* Returns the computed result. */
	return function_result;
}
#endif

/*
 * Implements the rtld fork prepare operation.
 */
__attribute__((visibility("default"))) void
__rtld_fork_prepare(
	void)
{
	loader_lock();
}

/*
 * Implements the rtld fork parent operation.
 */
__attribute__((visibility("default"))) void
__rtld_fork_parent(
	void)
{
	loader_unlock();
}

/*
 * Implements the rtld fork child operation.
 */
__attribute__((visibility("default"))) void
__rtld_fork_child(
	void)
{
	struct rtld_object *object;
	uintptr_t parent;
	uintptr_t child;
	unsigned i;

	/* The forking thread, under the number it had and the one it has now. */
	parent = loader_lock_owner;
	child = current_tid();

	/*
	 * The constructors the forking thread runs go on in the child.  Those
	 * another thread ran never end here: their objects count as started,
	 * and their destructors do not run.  An object no thread runs is not
	 * written, so that its page stays shared.
	 */
	for (i = 0; i < object_count; i++) {
		/* Leaves an object whose constructors no thread runs. */
		object = object_at(i);
		if (object->initializer == 0)
			continue;

		/* Renames the forking thread's; gives up another thread's. */
		if (object->initializer == parent) {
			object->initializer = child;
		} else {
			remove_initialization_record(object);
			object->initializer = 0;
		}
	}

	/* The same holds for the thread that starts the program. */
	if (startup_thread != 0) {
		if (startup_thread == parent)
			startup_thread = child;
		else
			startup_thread = 0;
	}

	/*
	 * The thread that unloads objects goes on in the child when it is the
	 * forking one.  Another thread is gone, and the child's next dlclose()
	 * unloads what it left.
	 */
	if (unload_thread == parent)
		unload_thread = child;
	else
		unload_thread = 0;

	/* No thread of the child waits: the records were on other stacks. */
	initialization_waiters = NULL;
	initialization_sequence++;

	loader_lock_owner = child;
	loader_lock_depth = 1;
	loader_lock_word = 1;
	loader_unlock();
}

/*
 * Implements the rtld startup init operation.
 */
__attribute__((visibility("default"))) void
__rtld_startup_init(
	void)
{
	struct rtld_object *object;
	uint32_t walk;
	size_t i;

	/* Handles the startup initialized condition. */
	if (startup_initialized)
		return;

	/* Process each remaining element. */
	startup_initialized = 1;
	for (i = 0; i < main_object->preinit_count; i++) {
		/* Handles the main object condition. */
		if (main_object->preinit_array[i] != 0)
			((void (*)(void))main_object->preinit_array[i])();
	}

	/*
	 * Starts the constructors with the lock held, which each of them runs
	 * without, and names this thread as the one that starts the program
	 * (initialization_may_wait).
	 */
	loader_lock();

	startup_thread = loader_lock_owner;

	/*
	 * The preloaded objects start before the program, after the
	 * libraries they themselves need.  The program's dependencies do
	 * not include them, so they would never start otherwise.
	 */
	for (i = 0; i < object_count; i++) {
		/* A preloaded object is started with its dependencies. */
		object = object_at(i);
		if (object->active && object->preloaded) {
			walk = initialization_walk_next();
			(void)initialize_object(object, walk);
		}
	}

	/* Starts the program's libraries, then the program. */
	walk = initialization_walk_next();
	(void)initialize_object(main_object, walk);

	startup_thread = 0;

	loader_unlock();
}

/*
 * Implements the rtld process fini operation.
 */
__attribute__((visibility("default"))) void
__rtld_process_fini(
	void)
{
	struct rtld_object *object;

	/* Handles the process finalized condition. */
	if (process_finalized)
		return;

	/*
	 * Finalizes in the reverse order of initialization: the last object
	 * initialized is taken off the list under the lock, then its
	 * destructors run without it, since they may call the loader (WS140
	 * D4).
	 */
	process_finalized = 1;
	for (;;) {
		/*
		 * Takes the object initialized last off the list, if any is left.
		 * One whose constructors still run is left there: they may be what
		 * called exit().
		 */
		loader_lock();

		object = initialization_tail;
		while (object != NULL && object->initializer != 0)
			object = object->init_prev;
		if (object == NULL) {
			loader_unlock();
			return;
		}

		/* Off the list, so a destructor's dlclose does not find it there. */
		remove_initialization_record(object);

		loader_unlock();

		/* Runs its destructors, once. */
		finalize_object_unlocked(object);
	}
}

/*
 * Implements the rtld dlopen operation.
 */
__attribute__((visibility("default"))) void *
__rtld_dlopen(
	const char *path,
	int flags)
{
	struct rtld_object *object;
	struct rtld_handle *handle;
	const char *name;
	const char *loaded_name;
	char full_path[RTLD_PATH_MAX];
	intptr_t fd;
	size_t length;
	unsigned i;
	int same_path;
	int same_name;
	int names_file;
	int present;

	present = 0;
	clear_loader_error();

	/* Checks the active flags. */
	if ((flags & ~(RTLD_LAZY | RTLD_NOW | RTLD_GLOBAL |
		       RTLD_NODELETE | RTLD_NOLOAD)) != 0 ||
	    ((flags & (RTLD_LAZY | RTLD_NOW)) != RTLD_LAZY &&
	     (flags & (RTLD_LAZY | RTLD_NOW)) != RTLD_NOW)) {
		set_loader_error("invalid dlopen flags");

		/* Reports that no result is available. */
		return NULL;
	}
	loader_lock();

	/* Handles the path availability. */
	if (path == NULL) {
		handle = allocate_handle(main_object, 1);

		/* Handles the handle availability. */
		if (handle == NULL)
			set_loader_error("cannot allocate dynamic-loader handle");
		loader_unlock();

		/* Returns the computed result. */
		return handle;
	}
	/*
	 * A bare name (or /lib/ and a name) is looked for where a DT_NEEDED name
	 * is; any other path with a slash names its file, opened as it is, as
	 * POSIX has it (T1-495: Python loads its extension modules from
	 * /usr/lib/python3.14/lib-dynload by their whole paths).
	 */
	names_file = 0;
	name = dlopen_bare_name(path);
	if (name == NULL) {
		names_file = dlopen_names_file(path);
		if (names_file)
			name = path;
	}

	/* Refuses an empty path, or one too long to keep. */
	if (name == NULL || (length = rtld_strlen(name)) == 0 ||
	    length >= RTLD_PATH_MAX) {
		set_loader_error("invalid shared-object path");
		loader_unlock();

		/* Reports that no result is available. */
		return NULL;
	}

	/*
	 * An object already loaded under the path, or for a bare name under the
	 * name (from /lib or /usr/lib), is shared.  A path is not matched by its
	 * file name alone: two directories may hold different files of one name
	 * (the same file under another path is found by its identity on load).
	 */
	for (i = 0; i < object_count; i++) {
		object = object_at(i);
		loaded_name = object_basename(object->path);
		same_path = rtld_strcmp(object->path, path) == 0;
		same_name = 0;
		if (!names_file)
			same_name = rtld_strcmp(loaded_name, name) == 0;
		if (object->active && !object->unloading && (same_path || same_name)) {
			present = 1;
			goto loaded;
		}
	}

	/* The file: at its path, or found where a DT_NEEDED name is (/lib, then /usr/lib for packages; BUG-083). */
	if (names_file) {
		copy_path(full_path, path);
		fd = syscall6(KERN_SYS_open, (uintptr_t)full_path, O_RDONLY, 0, 0, 0, 0);
	} else {
		fd = open_dependency(name, length, NULL, full_path);
	}

	/*
	 * RTLD_NOLOAD asks only for an object already loaded.  The path may name
	 * one by another spelling or a link, so the file decides; it is not mapped.
	 */
	if ((flags & RTLD_NOLOAD) != 0) {
		object = find_open_file(fd);
		if (object == NULL) {
			set_loader_error("shared object not loaded");
			loader_unlock();

			/* Reports that no result is available. */
			return NULL;
		}
		present = 1;
		goto loaded;
	}

	/* Handles an operation failure. */
	if (raw_error(fd)) {
		set_loader_error("shared object not found");
		loader_unlock();

		/* Reports that no result is available. */
		return NULL;
	}

	/* Handles a failed preflight dlopen file operation. */
	if (preflight_dlopen_file((int)fd) != 0) {
		(void)syscall6(KERN_SYS_close, (uintptr_t)fd, 0, 0, 0, 0, 0);
		set_loader_error("invalid shared object");
		loader_unlock();

		/* Reports that no result is available. */
		return NULL;
	}
	(void)syscall6(KERN_SYS_close, (uintptr_t)fd, 0, 0, 0, 0, 0);

	/* Maps it and what it needs, and binds them; a failure leaves nothing. */
	object = load_new_object(name, full_path, names_file, &present);
	if (object == NULL) {
		loader_unlock();

		/* Reports that no result is available. */
		return NULL;
	}

	/* Tells a debugger about what was loaded. */
	debug_map_publish();

loaded:

	/*
	 * RTLD_GLOBAL puts the group, new or loaded before, in the global scope
	 * before a constructor looks a name up; what is there already keeps its
	 * place.
	 */
	if ((flags & RTLD_GLOBAL) != 0)
		global_scope_add_group(object);

	/*
	 * Runs the constructors that have not run and waits for those another
	 * thread runs.  Once exit has started, an object whose destructors ran
	 * counts as not started, so one loaded before is left as it is.
	 */
	if (!present || !process_finalized)
		initialize_group(object);

	/*
	 * RTLD_NODELETE keeps the object, new or already loaded, past its last
	 * dlclose() as DF_1_NODELETE does.
	 */
	if ((flags & RTLD_NODELETE) != 0)
		object->permanent = 1;

	/* Gives the caller a handle on the object. */
	handle = allocate_handle(object, 0);

	/* Handles the handle availability. */
	if (handle == NULL) {
		set_loader_error("cannot allocate dynamic-loader handle");
		unload_unused_objects();
	}
	loader_unlock();

	/* Returns the computed result. */
	return handle;
}

/*
 * Maps the file dlopen() found, or finds it loaded already, with what it needs,
 * and binds what this call loaded: first in the global scope, then in the group
 * of this call.  *present is set to 1 when the object was loaded before.  A
 * failure lets go of everything this call mapped, running none of its code,
 * leaves the message for dlerror() and returns NULL.  Under the loader lock.
 */
static struct rtld_object *
load_new_object(
	const char *name,
	const char *full_path,
	int names_file,
	int *present)
{
	struct rtld_object *object;
	struct rtld_object *member;
	unsigned i;
	int status;

	/* From here on a failure is recorded instead of ending the process. */
	load_failure_length = 0;
	load_failure[0] = '\0';
	load_failure_pending = 0;
	load_recoverable = 1;

	/* Maps the object: the file at the path, or the one the name finds. */
	if (names_file)
		object = load_object_path(full_path);
	else
		object = load_object(name, NULL);
	if (object == NULL || load_failure_pending)
		goto release;

	/* Maps what it needs. */
	status = load_dependencies();
	if (status != 0 || load_failure_pending)
		goto release;

	/* Binds the references of what was just loaded. */
	lookup_group(object);
	relocation_group = object;
	status = relocate_object(object);
	relocation_group = NULL;
	if (status != 0 || load_failure_pending)
		goto release;
	load_recoverable = 0;

	/* One loaded before is the file of an earlier load, under another name. */
	*present = !object->loading;

	/* What this call loaded searches its group, and is part of the process now. */
	for (member = object; member != NULL; member = member->lookup_next) {
		/* One loaded before keeps its group. */
		if (!member->loading)
			continue;
		member->group = object;
		__atomic_store_n(&member->loading, 0U, __ATOMIC_RELEASE);
		rtld_object_generation++;
	}

	/* Succeeded: the object, with what it needs, bound. */
	return object;

release:
	load_recoverable = 0;

	/* Lets go of everything this call mapped. */
	for (i = 0; i < object_count; i++) {
		member = object_at(i);
		if (member->active && member->loading)
			release_object(member);
	}

	/* Leaves the first failure's message for dlerror(). */
	set_loader_error(load_failure);
	load_failure_pending = 0;

	/* Reports that nothing was loaded. */
	return NULL;
}

/*
 * Implements the rtld dlsym operation.
 */
__attribute__((visibility("default"))) void *
__rtld_dlsym(
	void *value,
	const char *name)
{
	void *function_result;

	/* Obtains the rtld dlsym common result. */
	function_result = rtld_dlsym_common(value, name, NULL, NULL);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the rtld dlvsym operation.
 */
__attribute__((visibility("default"))) void *
__rtld_dlvsym(
	void *value,
	const char *name,
	const char *version)
{
	void *function_result;

	/* Handles the version availability. */
	if (version == NULL || version[0] == '\0') {
		clear_loader_error();
		set_loader_error("invalid symbol version");

		/* Reports that no result is available. */
		return NULL;
	}

	/* Obtains the rtld dlsym common result. */
	function_result = rtld_dlsym_common(value, name, version, NULL);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the dl iterate phdr operation.
 *
 * Reports every loaded object to the callback, oldest first, stopping at the
 * first non-zero return and passing it back.  An unwinder uses this to find
 * the exception tables of whichever object a frame belongs to.
 */
int
__rtld_dl_iterate_phdr(
	int (*callback)(struct dl_phdr_info *, size_t, void *),
	void *argument)
{
	struct dl_phdr_info information;
	struct rtld_object *object;
	const Elf_Phdr *phdr;
	unsigned index;
	unsigned count;
	unsigned active;
	unsigned loading;
	int result;

	/* Handles the callback availability. */
	if (callback == NULL)
		return 0;

	/* The objects counted now; their chunks are linked before the count is (WS140). */
	count = __atomic_load_n(&object_count, __ATOMIC_ACQUIRE);
	for (index = 0; index < count; index++) {
		object = object_at(index);

		/* Skips an object that is not part of the process now. */
		active = __atomic_load_n(&object->active, __ATOMIC_ACQUIRE);
		if (!active || object->unloading)
			continue;

		/* Skips one a dlopen() has not finished loading. */
		loading = __atomic_load_n(&object->loading, __ATOMIC_ACQUIRE);
		if (loading)
			continue;

		/* The headers' pointer, read once; NULL only while the slot clears. */
		phdr = __atomic_load_n(&object->phdr, __ATOMIC_RELAXED);
		if (phdr == NULL)
			continue;

		rtld_memset(&information, 0, sizeof(information));
		information.dlpi_addr = (ElfW_Addr)object->base;
		information.dlpi_name = object->path;
		information.dlpi_phdr = (const ElfW_Phdr *)(const void *)phdr;
		information.dlpi_phnum = (ElfW_Half)object->phnum;
		information.dlpi_adds = rtld_object_generation;
		information.dlpi_subs = rtld_object_removals;

		/* Stops at the first callback that asks to. */
		result = callback(&information, sizeof(information), argument);
		if (result != 0)
			return result;
	}

	/* Reports that every object was visited. */
	return 0;
}

/*
 * Implements the rtld dladdr operation.
 */
__attribute__((visibility("default"))) int
__rtld_dladdr(
	const void *value,
	Dl_info *information)
{
	Elf_Sym *symbol;
	uintptr_t symbol_address;
	unsigned type;
	struct rtld_object *object;
	struct rtld_object *candidate;
	int contains;
	uintptr_t address;
	uintptr_t best_address;
	const char *best_name;
	unsigned i;

	object = NULL;
	address = (uintptr_t)value;
	best_address = 0;
	best_name = NULL;

	/* Handles the information availability. */
	if (information == NULL)
		return 0;
	loader_lock();

	/* Process each remaining element. */
	for (i = 0; i < object_count; i++) {
		/* Skips an object that is not part of the process now. */
		candidate = object_at(i);
		if (!candidate->active || candidate->unloading)
			continue;

		/* Takes the object whose segments hold the address. */
		contains = object_contains(candidate, address, 1, 0);
		if (contains) {
			object = candidate;
			break;
		}
	}

	/* Handles the object availability. */
	if (object == NULL) {
		loader_unlock();

		/* Reports successful completion. */
		return 0;
	}

	/* Process each remaining element. */
	for (i = 1; i < object->symbol_count; i++) {
		symbol = &object->symtab[i];

		type = ELF_ST_TYPE(symbol->st_info);

		/* Handles the symbol condition. */
		if (symbol->st_shndx == SHN_UNDEF || symbol->st_name == 0 ||
		    symbol->st_name >= object->strsz ||
		    (type != STT_NOTYPE && type != STT_OBJECT &&
		     type != STT_FUNC))
			continue;

		/* Handles a failed bounded string operation. */
		if (!bounded_string(object->strtab + symbol->st_name,
				    object->strsz - symbol->st_name, NULL))
			continue;

		/* Handles the symbol condition. */
		if (symbol->st_shndx == SHN_ABS) {
			symbol_address = (uintptr_t)symbol->st_value;
		} else {
			/* Handles the uintptr t condition. */
			if ((uintptr_t)symbol->st_value >
			    UINTPTR_MAX - object->base)
				continue;
			symbol_address =
			    object->base + (uintptr_t)symbol->st_value;
		}

		/* Handles the best name availability. */
		if (symbol_address <= address &&
		    (best_name == NULL || symbol_address > best_address)) {
			best_address = symbol_address;
			best_name = object->strtab + symbol->st_name;
		}
	}
	information->dli_fname = object->path;
	information->dli_fbase = (void *)object_header_address(object);
	information->dli_sname = best_name;
	information->dli_saddr =
	    best_name != NULL ? (void *)best_address : NULL;
	loader_unlock();

	/* Reports operation failure. */
	return 1;
}

/*
 * Implements the rtld dlclose operation.
 */
__attribute__((visibility("default"))) int
__rtld_dlclose(
	void *value)
{
	struct rtld_handle *handle;
	struct rtld_object *object;
	unsigned main_scope;

	clear_loader_error();
	loader_lock();
	handle = validate_handle(value);

	/* Handles the handle availability. */
	if (handle == NULL) {
		set_loader_error("invalid dynamic-loader handle");
		loader_unlock();

		/* Reports operation failure. */
		return -1;
	}
	object = handle->object;
	main_scope = handle->main_scope;

	/* Handles the handle condition. */
	if (--handle->references == 0) {
		handle->active = 0;
		handle->object = NULL;
		handle->main_scope = 0;

		/* Handles the main scope condition. */
		if (!main_scope) {
			/* Checks the current object. */
			if (object->direct_refs == 0) {
				rtld_fatal(
				    "invalid shared-object direct reference");
			}
			object->direct_refs--;

			/* Unloads what nothing uses any more once no handle holds the object. */
			if (object->direct_refs == 0 && !object->permanent)
				unload_unused_objects();
		}
	}
	loader_unlock();

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the rtld dlerror operation.
 */
__attribute__((visibility("default"))) char *
__rtld_dlerror(
	void)
{
	intptr_t value;
	struct __rtld_tcb *tcb;

	value = syscall6(KERN_SYS_thread_self,
				  KERN_THREAD_SELF_GET_TLS, 0, 0, 0, 0, 0);
	tcb = control_of_value(value);

	/* Handles the tcb availability. */
	if (tcb != NULL) {
		/* Handles an operation failure. */
		if (!tcb->dlerror_pending)
			return NULL;
		tcb->dlerror_pending = 0;

		/* Returns the computed result. */
		return tcb->dlerror_buf;
	}

	/* Handles an operation failure. */
	if (!loader_error_pending)
		return NULL;
	loader_error_pending = 0;

	/* Returns the computed result. */
	return loader_error;
}

/*
 * Implements the rtld main operation.
 */
uintptr_t
rtld_main(
	uintptr_t *initial_stack)
{
	uintptr_t phdr_vaddr;
	Elf_Ehdr *main_header;
	uintptr_t *cursor, *auxv;
	char **environment;
	uintptr_t at_base, at_phdr, at_phnum, at_phent;
	uintptr_t at_entry;
	uintptr_t at_secure;
	uintptr_t at_execfn;
	const char *main_name;
	uintptr_t main_base;
	int main_type;
	Elf_Ehdr *self_header;
	Elf_Phdr *self_phdr;
	struct rtld_object *object;
	unsigned i;
	struct __rtld_tcb *initial_tcb;
	intptr_t tls_result;

	at_base = 0;
	at_phdr = 0;
	at_phnum = 0;
	at_phent = 0;
	at_entry = 0;
	at_secure = 0;
	at_execfn = 0;
	main_base = 0;
	main_type = ET_EXEC;

	/* Handles the initial stack availability. */
	if (initial_stack == NULL)
		rtld_fatal("missing initial stack");

	/* The environment follows the argument vector, ending with a zero. */
	environment = (char **)(void *)(initial_stack + 1U +
	    initial_stack[0] + 1U);
	cursor = initial_stack + 1U + initial_stack[0] + 1U;
	while (*cursor++ != 0) {
	}

	/* Process each element required by the operation. */
	auxv = cursor;
	for (i = 0; i < 64; i++, auxv += 2) {
		/* Handles the auxv condition. */
		if (auxv[0] == AT_NULL)
			break;

		/* Dispatch the selected operation case. */
		switch (auxv[0]) {
		case AT_BASE:
			at_base = auxv[1];
			break;
		case AT_PHDR:
			at_phdr = auxv[1];
			break;
		case AT_PHNUM:
			at_phnum = auxv[1];
			break;
		case AT_PHENT:
			at_phent = auxv[1];
			break;
		case AT_ENTRY:
			at_entry = auxv[1];
			break;
		case AT_SECURE:
			at_secure = auxv[1];
			break;
		case AT_EXECFN:
			at_execfn = auxv[1];
			break;
		default:
			break;
		}
	}

	/* Checks the current index. */
	if (i == 64 || at_base == 0 || at_phdr == 0 || at_phnum == 0 ||
	    at_phnum >= PN_XNUM || at_phent != sizeof(Elf_Phdr) || at_entry == 0)
		rtld_fatal("invalid ELF auxiliary vector");
	self_header = (Elf_Ehdr *)at_base;

	/* Handles a failed valid elf header operation. */
	if (!valid_elf_header(self_header, ET_DYN))
		rtld_fatal("invalid interpreter ELF header");
	self_phdr = (Elf_Phdr *)(at_base + (uintptr_t)self_header->e_phoff);

	/* Handles a failed bootstrap relative operation. */
	if (bootstrap_relative(at_base, self_phdr, self_header->e_phnum) != 0)
		rtld_fatal("interpreter bootstrap relocation failed");

	/*
	 * LD_LIBRARY_PATH lets a caller name directories to look in before
	 * the system ones.  It is ignored for a program that gained
	 * privileges through its mode bits, because the caller would
	 * otherwise choose the code that runs with them.  It is read only
	 * now: on 32-bit PowerPC even a string's address is a word of the
	 * loader's own that the bootstrap relocation fills in.
	 */
	secure_mode = at_secure != 0;
	if (at_secure == 0)
		library_path = find_environment(environment, "LD_LIBRARY_PATH");

	/*
	 * LD_PRELOAD names shared objects to load before the ones the
	 * program asks for, so that their symbols are found first.  It is
	 * withheld from a program running with privileges for the reason
	 * LD_LIBRARY_PATH is: all of it is ignored then.
	 */
	if (at_secure == 0)
		preload_list = find_environment(environment, "LD_PRELOAD");

	/* Process each element required by the operation. */
	for (i = 0; i < at_phnum; i++) {
		/* Handles the Elf Phdr condition. */
		if (((Elf_Phdr *)at_phdr)[i].p_type == PT_PHDR) {
			phdr_vaddr = (uintptr_t)((Elf_Phdr *)at_phdr)[i].p_vaddr;

			/* Handles the phdr vaddr condition. */
			if (phdr_vaddr > at_phdr) {
				rtld_fatal(
				    "invalid main program-header address");
			}
			main_base = at_phdr - phdr_vaddr;
			break;
		}
	}

	/* Handles the main base condition. */
	if (main_base != 0) {
		main_header = (Elf_Ehdr *)main_base;

		/* Handles a failed valid elf header operation. */
		if (!valid_elf_header(main_header, ET_DYN))
			rtld_fatal("invalid PIE executable header");
		main_type = ET_DYN;
	}

	/*
	 * dladdr() names the file an address came from, and a program asking
	 * where its own code lives wants its own path back rather than a
	 * placeholder.  The kernel passes that path in AT_EXECFN, as the
	 * program was started: it may be relative to the current directory and
	 * may be a symbolic link.  $ORIGIN needs the directory the program's
	 * file is in, so the path is made absolute and its last link is
	 * followed (resolve_main_path).  A program started without a path
	 * keeps the placeholder, which is a name no path search can return.
	 */
	main_name = "<main>";

	/* Handles the exec file name condition. */
	if (at_execfn != 0) {
		const char *execfn = (const char *)at_execfn;

		/* Handles the exec file name length condition. */
		if (execfn[0] != '\0' && rtld_strlen(execfn) < RTLD_PATH_MAX) {
			main_name = execfn;

			/* The absolute path, when it can be made. */
			if (resolve_main_path(execfn) == 0)
				main_name = main_path;
		}
	}
	main_object = new_object(main_name);
	interpreter_object = new_object(RTLD_INTERP_PATH);
	setup_premapped_object(main_object, main_base, (Elf_Phdr *)at_phdr,
			       (unsigned)at_phnum, main_type);
	setup_premapped_object(interpreter_object, at_base, self_phdr,
			       self_header->e_phnum, ET_DYN);
	interpreter_object->relative_done = 1;

	/*
	 * The preloaded objects come before the program's own dependencies,
	 * so that they take the slots after the program and the loader, and
	 * a symbol is found in them before it is found in a dependency.
	 */
	load_preload_objects();
	(void)load_dependencies();

	/* Handles the interpreter object condition. */
	if (interpreter_object->needed_count != 0)
		rtld_fatal("interpreter must not have dependencies");
	layout_static_tls();

	/*
	 * Publishes the loaded objects for a debugger, before anything is
	 * relocated.
	 *
	 * The executable's dynamic section carries a DT_DEBUG entry, empty
	 * as the linker wrote it; filling it in with the address of the
	 * structure is how a debugger that stopped this process finds the
	 * list at all.  That entry sits inside the range relocation then
	 * seals against writing, so it is written while it still can be.
	 * The executable comes first, which is the order a debugger
	 * expects to read.
	 */
	_r_debug.r_ldbase = (ElfW_Addr)at_base;
	_r_debug.r_brk = (ElfW_Addr)(uintptr_t)_rtld_debug_state;
	debug_state_change(RT_ADD);
	debug_map_add(main_object);

	/*
	 * Each object loaded at startup, the loader included, stays mapped until
	 * the process ends; only an object dlopen() brings in may be unloaded.
	 * They join the global scope in the order of their places: the program,
	 * the preloaded objects, then what they and the program need, breadth
	 * first.  All but the program join the debugger's list here too.
	 */
	for (i = 0; i < object_count; i++) {
		object = object_at(i);
		if (!object->active)
			continue;

		object->permanent = 1;
		global_scope_add(object);
		if (object != main_object)
			debug_map_add(object);
	}

	/* Process each element required by the operation. */
	for (i = 0; main_object->dynamic != NULL &&
	     i < main_object->dynamic_count; i++) {
		/* Handles the dynamic entry condition. */
		if (main_object->dynamic[i].d_tag == DT_DEBUG) {
			main_object->dynamic[i].d_un.d_ptr =
			    (Elf_Addr)(uintptr_t)&_r_debug;
			break;
		}
	}
	debug_state_change(RT_CONSISTENT);

	/* Process each remaining element. */
	for (i = 0; i < object_count; i++) {
		/* Relocates each object loaded at startup. */
		object = object_at(i);
		if (object->active)
			(void)relocate_object(object);
	}
	populate_static_tls_template();

	/* Handles a failed rtld thread alloc operation. */
	if (__rtld_thread_alloc(NULL, &initial_tcb) != 0)
		rtld_fatal("cannot allocate initial TLS");
	tls_result =
	    syscall6(KERN_SYS_thread_self, KERN_THREAD_SELF_SET_TLS,
		     (uintptr_t)initial_tcb, 0, 0, 0, 0);

	/* Handles an operation failure. */
	if (raw_error(tls_result))
		rtld_fatal("cannot install initial TLS");

	/* Returns the computed result. */
	return at_entry;
}

/* Supports the syscall6 operation. */
static intptr_t
syscall6(
	uint32_t number,
	uintptr_t a0,
	uintptr_t a1,
	uintptr_t a2,
	uintptr_t a3,
	uintptr_t a4,
	uintptr_t a5)
{
	intptr_t function_result;

	/* Obtains the rtld syscall6 result. */
	function_result = rtld_syscall6(number, a0, a1, a2, a3, a4, a5);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the tls map operation. */
static void *
tls_map(
	size_t size)
{
	void *function_result;
	intptr_t result;

	size = (size_t)page_ceil(size);
	result = map_call(0, size, PROT_READ | PROT_WRITE,
			  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	/* Computes the function result. */
	function_result = raw_error(result) ? NULL : (void *)(uintptr_t)result;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the page ceil operation. */
static uintptr_t
page_ceil(
	uintptr_t value)
{
	/* Validates the current value. */
	if (value > UINTPTR_MAX - (RTLD_PAGE_SIZE - 1U))
		rtld_fatal("address overflow");

	/* Returns the computed result. */
	return (value + RTLD_PAGE_SIZE - 1U) &
	       ~(uintptr_t)(RTLD_PAGE_SIZE - 1U);
}

/* Supports the map call operation. */
static intptr_t
map_call(
	uintptr_t address,
	size_t size,
	int prot,
	int flags,
	int fd,
	uintptr_t offset)
{
	intptr_t function_result;

	/* Obtains the syscall6 result. */
	function_result = syscall6(KERN_SYS_mmap, address, size, (uintptr_t)prot,
			(uintptr_t)flags, (uintptr_t)fd, offset);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the raw error operation. */
static int
raw_error(
	intptr_t value)
{
	/* Returns the computed result. */
	return value < 0 && value >= -4095;
}

/* Supports the tls unmap operation. */
static void
tls_unmap(
	void *address,
	size_t size)
{
	/* Handles the address availability. */
	if (address != NULL) {
		(void)syscall6(KERN_SYS_munmap, (uintptr_t)address,
			       page_ceil(size), 0, 0, 0, 0);
	}
}

/* Supports the loader lock operation. */
static void
loader_lock(
	void)
{
	uintptr_t tid;

	tid = current_tid();

	/* Handles the tid condition. */
	if (tid != 0 && loader_lock_owner == tid) {
		loader_lock_depth++;

		/* Returns the computed result. */
		return;
	}

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/* Handles a failed atomic exchange n operation. */
		if (__atomic_exchange_n(&loader_lock_word, 1,
					__ATOMIC_ACQUIRE) == 0)
			break;
		(void)syscall6(KERN_SYS_usync, (uintptr_t)&loader_lock_word,
			       KERN_USYNC_WAIT, 1, 0, 0,
			       KERN_USYNC_PRIVATE);
	}
	loader_lock_owner = tid;
	loader_lock_depth = 1;
}

/* Supports the current tid operation. */
static uintptr_t
current_tid(
	void)
{
	uintptr_t function_result;
	intptr_t value;

	value = syscall6(KERN_SYS_thread_self,
				  KERN_THREAD_SELF_TID, 0, 0, 0, 0, 0);

	/* Computes the function result. */
	function_result = raw_error(value) ? 0 : (uintptr_t)value;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the loader unlock operation. */
static void
loader_unlock(
	void)
{
	/* Handles a failed current tid operation. */
	if (loader_lock_depth == 0 || loader_lock_owner != current_tid())
		rtld_fatal("loader lock ownership failure");

	/* Handles the loader lock depth condition. */
	if (--loader_lock_depth != 0)
		return;
	loader_lock_owner = 0;
	__atomic_store_n(&loader_lock_word, 0, __ATOMIC_RELEASE);
	(void)syscall6(KERN_SYS_usync, (uintptr_t)&loader_lock_word,
		       KERN_USYNC_WAKE, 0, 0, 1, KERN_USYNC_PRIVATE);
}

/*
 * Allocates one thread's dynamic block of a module and fills it with the
 * module's initial image.
 *
 * The block starts address_offset bytes into a fresh mapping, which keeps
 * the segment's place modulo its alignment (the mapping is a page
 * boundary and the alignment at most a page).
 */
static void *
allocate_tls_block(
	const struct rtld_tls_module *module)
{
	unsigned char *mapping;
	void *block;

	/* Handles the module availability. */
	if (module == NULL || !module->active || module->memory_size == 0)
		return NULL;
	mapping = tls_map(module->address_offset + module->memory_size);

	/* Handles the block availability. */
	if (mapping == NULL)
		return NULL;
	block = mapping + module->address_offset;

	/* Handles the module condition. */
	if (module->file_size != 0)
		rtld_memcpy(block, module->init_image, module->file_size);

	/* Handles the module condition. */
	if (module->memory_size > module->file_size) {
		rtld_memset((unsigned char *)block + module->file_size, 0,
			    module->memory_size - module->file_size);
	}

	/* Returns the computed result. */
	return block;
}

/* Frees one thread's dynamic block of a module, with the mapping it starts in. */
static void
free_tls_block(
	const struct rtld_tls_module *module,
	void *block)
{
	unsigned char *mapping;

	/* The mapping starts address_offset bytes before the block. */
	mapping = (unsigned char *)block - module->address_offset;
	tls_unmap(mapping, module->address_offset + module->memory_size);
}

/*
 * Finds the module of an id (below or at tls_module_count): in the first
 * chunk directly, which is the fast path of __tls_get_addr, else along the
 * chain.
 */
static struct rtld_tls_module *
tls_module_at(
	uintptr_t id)
{
	struct rtld_tls_chunk *chunk;
	uintptr_t step;

	/* Most processes have no more modules than the first chunk holds. */
	if (id < RTLD_TLS_CHUNK)
		return &tls_chunk_first.slots[id];

	/* Along the chain to the id's chunk. */
	chunk = &tls_chunk_first;
	for (step = id / RTLD_TLS_CHUNK; step != 0; step--)
		chunk = __atomic_load_n(&chunk->next, __ATOMIC_ACQUIRE);

	/* Reports the module's slot within its chunk. */
	return &chunk->slots[id % RTLD_TLS_CHUNK];
}

/*
 * Gives a TLS module id: one a module gone left free, else the next one,
 * linking a chunk first when that id starts one.  The loader lock is held;
 * the caller writes the module and counts the id (register_tls_module).  0 when
 * there is no memory for the chunk.
 */
static uintptr_t
tls_module_new_id(
	void)
{
	struct rtld_tls_module *module;
	struct rtld_tls_chunk *chunk;
	uintptr_t id;

	/* A free id among those given before. */
	for (id = 1; id <= tls_module_count; id++) {
		/* The first whose module is gone. */
		module = tls_module_at(id);
		if (!module->active)
			return id;
	}

	/* The next id, in a new chunk when it starts one. */
	id = tls_module_count + 1U;
	if (id % RTLD_TLS_CHUNK == 0) {
		chunk = tls_map(sizeof(*chunk));
		if (chunk == NULL) {
			(void)load_failed("cannot allocate TLS module table");
			return 0;
		}

		/* Published after the last, before the id is counted. */
		__atomic_store_n(&tls_chunk_last->next, chunk, __ATOMIC_RELEASE);
		tls_chunk_last = chunk;
	}

	/* Succeeded: a new id. */
	return id;
}

#if defined(RTLD_TLS_VARIANT_I)
/*
 * Places the modules loaded at startup above the thread pointer.
 *
 * The main executable comes first, right after the ABI's gap and the
 * padding that keeps its segment's place modulo its alignment, which is
 * where the linker's local-exec offsets expect it; then every other
 * module loaded at startup, by id, each at the first place that keeps its
 * own segment's place modulo its alignment.  A module other than the
 * executable that no longer fits within KERN_TLS_MEMORY_MAX stays
 * dynamic: only an initial-exec access needs it in the area, and the
 * relocation of one refuses a dynamic module by name.
 *
 * Values referenced: LLVM 23.1 lld/ELF/InputSection.cpp (getTlsTpOffset:
 * the executable's block at the gap plus the padding that makes it
 * congruent to p_vaddr modulo p_align).
 */
static void
layout_static_tls(
	void)
{
	struct rtld_tls_module *module;
	struct rtld_tls_module *main_module;
	uintptr_t offset;
	uintptr_t end;
	uintptr_t id;

	/* Handles a second pass, which would move blocks already in use. */
	if (static_tls_sealed)
		return;

	/* The main program's module first, where the offsets its linker fixed expect it. */
	offset = KERN_TLS_STATIC_GAP;
	main_module = NULL;
	if (main_object != NULL && main_object->tls_module_id != 0) {
		main_module = tls_module_at(main_object->tls_module_id);
		end = static_tls_place_above(main_module, offset);
		if (end == 0)
			rtld_fatal("static TLS area is too large");
		offset = end;
	}

	/* Places every other module loaded at startup, by id. */
	for (id = 1; id <= tls_module_count; id++) {
		/* Skips a slot that holds no module, and the main one. */
		module = tls_module_at(id);
		if (!module->active || module == main_module)
			continue;

		/* Places it above the modules placed so far, or leaves it dynamic. */
		end = static_tls_place_above(module, offset);
		if (end != 0)
			offset = end;
	}

	/* No module is placed after this pass. */
	static_tls_sealed = 1;
	static_tls_distance = offset;
}

/*
 * Copies each static TLS module's initialized image after relocations run so
 * RELATIVE pointers inside .tdata are resolved in the template.
 *
 * The template starts at the thread pointer, so each module's image goes
 * static_offset bytes into it; the gap and the padding stay zero.
 */
static void
populate_static_tls_template(
	void)
{
	struct rtld_tls_module *module;
	unsigned char *image;
	uintptr_t id;

	/* An area of nothing but the gap needs no template. */
	if (static_tls_distance <= KERN_TLS_STATIC_GAP)
		return;

	/* The template is mapped once and never written again. */
	image = tls_map((size_t)static_tls_distance);
	if (image == NULL)
		rtld_fatal("cannot allocate static TLS template");

	/* Copies each placed module's image to its place; the order does not matter. */
	for (id = 1; id <= tls_module_count; id++) {
		/* Anonymous memory leaves .tbss and the padding zeroed. */
		module = tls_module_at(id);
		if (!module->active || !module->is_static || module->file_size == 0)
			continue;

		/* Copies its initialized data to its place in the template. */
		rtld_memcpy(image + module->static_offset,
			    module->init_image,
			    module->file_size);
	}

	/* Publishes the area every new thread gets. */
	static_tls_template = image;
	static_tls_template_size = (size_t)static_tls_distance;
}
#elif !defined(HAL_ARCH_X86_64) && !defined(HAL_ARCH_I386)
/*
 * Leaves every module dynamic.
 *
 * Neither the static area below the thread pointer nor the one above it
 * is built for this processor yet, so a linker's local-exec or
 * initial-exec offset finds nothing there.
 */
static void
layout_static_tls(
	void)
{
}

/* Has no static area to fill in. */
static void
populate_static_tls_template(
	void)
{
}
#else
/*
 * Supports the layout static tls operation.
 *
 * Places the main executable first, because its displacement below the
 * thread pointer is the one a linker has already committed to, and then
 * every other module loaded at startup.  The result is a template image of
 * the whole area, which each thread copies into place as it is created.
 */
static void
layout_static_tls(
	void)
{
	struct rtld_tls_module *module;
	struct rtld_tls_module *main_module;
	uintptr_t offset;
	uintptr_t id;

	/* Handles a second pass, which would move blocks already in use. */
	if (static_tls_sealed)
		return;

	/*
	 * The main program's module first, where the displacements its linker
	 * fixed expect it; then every other module loaded at startup, by id
	 * (WS140 D7: two passes instead of a list of the modules).
	 */
	offset = 0;
	main_module = NULL;
	if (main_object != NULL && main_object->tls_module_id != 0) {
		main_module = tls_module_at(main_object->tls_module_id);
		offset = static_tls_place(main_module, offset);
	}

	/* Places every other module loaded at startup, by id. */
	for (id = 1; id <= tls_module_count; id++) {
		/* Skips a slot that holds no module, and the main one. */
		module = tls_module_at(id);
		if (!module->active || module == main_module)
			continue;

		/* Places it below the modules placed so far. */
		offset = static_tls_place(module, offset);
	}

	/* No module is placed after this pass. */
	static_tls_sealed = 1;
	static_tls_distance = offset;
}

/*
 * Copies each static TLS module's initialized image after relocations run so
 * RELATIVE pointers inside .tdata are resolved in the template.
 */
static void
populate_static_tls_template(
	void)
{
	struct rtld_tls_module *module;
	unsigned char *image;
	uintptr_t offset;
	uintptr_t id;

	offset = static_tls_distance;
	if (offset == 0)
		return;

	/* The template is mapped once and never written again. */
	image = tls_map((size_t)offset);

	/* Handles the image availability. */
	if (image == NULL)
		rtld_fatal("cannot allocate static TLS template");

	/* Copies each placed module's image to its place; the order does not matter. */
	for (id = 1; id <= tls_module_count; id++) {
		/* Anonymous memory leaves .tbss and the padding zeroed. */
		module = tls_module_at(id);
		if (!module->active || !module->is_static || module->file_size == 0)
			continue;

		/* Copies its initialized data to its place in the template. */
		rtld_memcpy(image + (offset - module->static_offset),
			    module->init_image,
			    module->file_size);
	}

	/* Publishes the area every new thread gets. */
	static_tls_template = image;
	static_tls_template_size = (size_t)offset;
}
#endif

#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_I386)
/*
 * Places one module in the static TLS area below the modules placed
 * before it, whose blocks end offset bytes below the thread pointer, and
 * returns where the next one starts.
 */
static uintptr_t
static_tls_place(
	struct rtld_tls_module *module,
	uintptr_t offset)
{
	/* Refuses a total the thread pointer cannot reach. */
	if (module->memory_size > KERN_TLS_MEMORY_MAX - offset)
		rtld_fatal("static TLS area is too large");

	/*
	 * Variant II counts downwards from the thread pointer, so a
	 * block ends at its own offset and the padding belongs below,
	 * not above.  The padding puts the block's start at the
	 * segment's p_vaddr modulo its alignment, as the linker's
	 * initial-exec displacement does (-(memsz + ((-p_vaddr - memsz)
	 * & (align - 1)))); an aligned p_vaddr gives a plain round-up.
	 */
	offset += module->memory_size;
	offset += ((uintptr_t)0 - module->address_offset - offset) &
		  (uintptr_t)(module->alignment - 1U);
	if (offset > KERN_TLS_MEMORY_MAX)
		rtld_fatal("static TLS area is too large");
	module->static_offset = (size_t)offset;
	module->is_static = 1;

	/* The area is aligned for its most demanding module. */
	if (module->alignment > static_tls_alignment)
		static_tls_alignment = module->alignment;

	/* Where the next module is placed from. */
	return offset;
}
#endif

#if defined(RTLD_TLS_VARIANT_I)
/*
 * Places one module in the static TLS area above the thread pointer, at
 * or after offset, the end of the modules placed before it.
 *
 * The block starts at the first place that keeps the segment's place
 * modulo its alignment; the thread pointer is a page boundary, so the
 * block's variables keep their own alignment.  Reports where the block
 * ends, or 0 (leaving the module dynamic) when it would not end within
 * KERN_TLS_MEMORY_MAX.
 */
static uintptr_t
static_tls_place_above(
	struct rtld_tls_module *module,
	uintptr_t offset)
{
	uintptr_t start;

	/* The padding that puts the block at the segment's place modulo its alignment. */
	start = offset + ((module->address_offset - offset) &
			  (uintptr_t)(module->alignment - 1U));

	/* Refuses an end the area cannot reach. */
	if (start > KERN_TLS_MEMORY_MAX)
		return 0;
	if (module->memory_size > KERN_TLS_MEMORY_MAX - start)
		return 0;

	/* Records the block's place, which every thread shares. */
	module->static_offset = (size_t)start;
	module->is_static = 1;

	/* The area is aligned for its most demanding module. */
	if (module->alignment > static_tls_alignment)
		static_tls_alignment = module->alignment;

	/* Reports where the next module is placed from. */
	return start + module->memory_size;
}
#endif

#if defined(HAL_ARCH_X86_64) || defined(RTLD_TLS_VARIANT_I)

/*
 * Supports the static tls displacement operation.
 *
 * Reports where a module's block sits from the thread pointer: how far
 * below it on x86, as the two's complement, and how far above it on a
 * variant I processor.  Only a module present in every thread has such a
 * place, so an object that dlopen() added later cannot satisfy an
 * initial-exec access.
 */
static uintptr_t
static_tls_displacement(
	const struct rtld_object *owner)
{
	const struct rtld_tls_module *module;

	/* Handles the owner availability. */
	if (owner == NULL || owner->tls_module_id == 0) {
		(void)load_failed("TLS module is unavailable");
		return 0;
	}
	module = tls_module_at(owner->tls_module_id);

	/* Handles a module that is not part of the static area. */
	if (!module->is_static) {
		(void)load_failed("initial-exec TLS needs a startup-loaded module");
		return 0;
	}

#if defined(RTLD_TLS_VARIANT_I)
	/* Reports the distance above the thread pointer. */
	return (uintptr_t)module->static_offset;
#else
	/* Reports the distance below the thread pointer. */
	return (uintptr_t)0 - (uintptr_t)module->static_offset;
#endif
}

#endif

/*
 * Starts a walk that runs constructors: the marks left by the walks before no
 * longer equal it.  When the counter wraps, every mark is cleared so that a
 * mark left long ago cannot pass for the new walk.  The loader lock is held.
 */
static uint32_t
initialization_walk_next(
	void)
{
	unsigned i;

	/* Advances to the next walk's number. */
	initialization_walk++;

	/* Clears the old marks once the counter wraps to zero. */
	if (initialization_walk == 0) {
		for (i = 0; i < object_count; i++)
			object_at(i)->initialization_mark = 0;

		/* Starts again from the first number that marks. */
		initialization_walk = 1;
	}

	/* The number the caller marks with. */
	return initialization_walk;
}

/*
 * Runs the constructors of an object and of what it needs that have not run,
 * and waits for those another thread runs, so that dlopen() hands back an
 * object that is ready.  Entered and left with the loader lock held.
 */
static void
initialize_group(
	struct rtld_object *object)
{
	struct rtld_object *member;
	uint32_t walk;
	int released;

	/*
	 * The extra direct reference keeps the object, and everything it needs or
	 * binds, mapped while constructors run: one may open the object and close
	 * it again, or open a library that needs it and close that, as another
	 * thread may.
	 */
	object->direct_refs++;

	/*
	 * Takes each object of the group, those a walk down the dependencies
	 * does not reach past one that has started among them.  Once the lock
	 * was let go the walk may be stale, so it starts again.
	 */
	do {
		walk = initialization_walk_next();
		lookup_group(object);
		released = 0;
		for (member = object; member != NULL; member = member->lookup_next) {
			/* The program's constructors run at its start alone. */
			if (member == main_object)
				continue;

			/* Starts over once the lock was let go. */
			released = initialize_object(member, walk);
			if (released)
				break;
		}
	} while (released);

	/* Drops that reference; the caller's handle counts its own. */
	object->direct_refs--;
}

/*
 * Runs the constructors of an object, after those of what it needs, unless they
 * have started; one that another thread runs is waited for when that may be
 * (initialization_may_wait).  walk (initialization_walk_next) keeps one walk
 * from going into the same object twice, which ends a cycle.  Entered and left
 * with the loader lock held, which is let go for a constructor and a wait; the
 * answer is 1 when it was.
 */
static int
initialize_object(
	struct rtld_object *object,
	uint32_t walk)
{
	size_t i;
	int released;
	int released_below;

	/* Nobody starts the loader's own file. */
	if (object == NULL || object == interpreter_object)
		return 0;

	/* The lock is held so far. */
	released = 0;

	/* Starts what the object needs first, unless the object has started. */
	if (!object->initialized) {
		/* This walk came this way already: a cycle of dependencies. */
		if (object->initialization_mark == walk)
			return 0;

		/* Marks the object before what it needs, which may name it. */
		object->initialization_mark = walk;

		/* Takes each library it names, in the order it names them. */
		for (i = 0; i < object->needed_count; i++) {
			released_below = initialize_object(object->needed[i], walk);
			if (released_below)
				released = 1;
		}
	}

	/*
	 * Started before, or while the lock was let go above: only the end of
	 * its constructors is left to wait for.
	 */
	if (object->initialized) {
		released_below = wait_for_initialization(object);
		if (released_below)
			released = 1;

		/* Tells the caller whether its walk still holds. */
		return released;
	}

	/*
	 * Puts the object in the initialization order before its constructors
	 * run: what they open comes after it in the order, and so is finalized
	 * before it.
	 */
	object->initialized = 1;
	object->init_prev = initialization_tail;
	object->init_next = NULL;

	/* Links it after the old tail, or makes it the head of an empty list. */
	if (initialization_tail != NULL)
		initialization_tail->init_next = object;
	else
		initialization_head = object;

	/* Makes it the tail, which process_fini finalizes first. */
	initialization_tail = object;

	/* An object without constructors has ended already. */
	if (object->init == 0 && object->init_count == 0)
		return released;

	/* Runs them without the lock, which they may take again. */
	object->initializer = loader_lock_owner;

	loader_unlock();

	/* The init function comes first. */
	if (object->init != 0)
		((void (*)(void))object->init)();

	/* Then those of the array, in its order. */
	for (i = 0; i < object->init_count; i++) {
		/* An empty entry runs nothing. */
		if (object->init_array[i] != 0)
			((void (*)(void))object->init_array[i])();
	}

	loader_lock();

	object->initializer = 0;

	/* Wakes the threads that wait for a constructor to end. */
	if (initialization_waiters != NULL) {
		__atomic_store_n(&initialization_sequence, initialization_sequence + 1U, __ATOMIC_RELEASE);
		(void)syscall6(KERN_SYS_usync, (uintptr_t)&initialization_sequence,
			       KERN_USYNC_WAKE, 0, 0, UINT32_MAX,
			       KERN_USYNC_PRIVATE);
	}

	/* The lock was let go. */
	return 1;
}

/*
 * Waits until no thread runs an object's constructors, unless waiting may
 * not be.  Entered and left with the loader lock held, which it lets go to
 * sleep; the answer is 1 when it did.
 */
static int
wait_for_initialization(
	struct rtld_object *object)
{
	struct rtld_initialization_waiter waiter;
	struct rtld_initialization_waiter **link;
	uint32_t sequence;
	int may_wait;
	int waited;

	waited = 0;

	/* Sleeps until the constructors end. */
	while (object->initializer != 0) {
		/* Goes on without them when waiting would never end. */
		may_wait = initialization_may_wait(object);
		if (!may_wait)
			break;

		/* Records what this thread waits for, for the rings of others. */
		waiter.thread = loader_lock_owner;
		waiter.object = object;
		waiter.next = initialization_waiters;
		initialization_waiters = &waiter;

		/* Read under the lock: an end after this moves it on. */
		sequence = initialization_sequence;

		loader_unlock();

		(void)syscall6(KERN_SYS_usync, (uintptr_t)&initialization_sequence,
			       KERN_USYNC_WAIT, sequence, 0, 0,
			       KERN_USYNC_PRIVATE);

		loader_lock();

		/* Takes the record back; the child of a fork has none. */
		for (link = &initialization_waiters; *link != NULL; link = &(*link)->next) {
			/* Unlinks the record from the one that points to it. */
			if (*link == &waiter) {
				*link = waiter.next;
				break;
			}
		}
		waited = 1;
	}

	/* Tells the caller whether its walk still holds. */
	return waited;
}

/*
 * Whether this thread may sleep until the constructors another thread runs
 * end.  The loader lock is held, and object->initializer is not 0.
 */
static int
initialization_may_wait(
	const struct rtld_object *object)
{
	const struct rtld_initialization_waiter *waiter;
	uintptr_t owner;

	/* A lock held by an outer call, as in a fork handler, is not let go. */
	if (loader_lock_depth != 1)
		return 0;

	/*
	 * An object loaded with the program whose constructors the thread that
	 * starts it runs: a constructor may wait for a thread that opens what
	 * needs one, as it may elsewhere for an unrelated one.
	 */
	owner = object->initializer;
	if (object->group == NULL && owner == startup_thread)
		return 0;

	/* Follows what each waits for; a ring back to the caller never ends. */
	for (;;) {
		/* The caller's own constructor, or a ring through it. */
		if (owner == loader_lock_owner)
			return 0;

		/* Looks for what that thread waits for. */
		for (waiter = initialization_waiters; waiter != NULL; waiter = waiter->next) {
			if (waiter->thread == owner)
				break;
		}

		/* It runs on, so its constructor ends. */
		if (waiter == NULL)
			break;

		/* It waits too: goes on to the thread it waits for. */
		owner = waiter->object->initializer;
	}

	/* Nothing waited for leads back to the caller. */
	return 1;
}

/* Supports the clear loader error operation. */
static void
clear_loader_error(
	void)
{
	intptr_t value;
	struct __rtld_tcb *tcb;

	value = syscall6(KERN_SYS_thread_self,
				  KERN_THREAD_SELF_GET_TLS, 0, 0, 0, 0, 0);
	tcb = control_of_value(value);

	/* Handles the tcb availability. */
	if (tcb != NULL) {
		tcb->dlerror_pending = 0;
		tcb->dlerror_buf[0] = '\0';
	} else {
		loader_error_pending = 0;
		loader_error[0] = '\0';
	}
}

/* Supports the set loader error operation. */
static void
set_loader_error(
	const char *message)
{
	size_t length;
	intptr_t value;
	struct __rtld_tcb *tcb;
	char *buffer;
	size_t capacity;

	value = syscall6(KERN_SYS_thread_self,
				  KERN_THREAD_SELF_GET_TLS, 0, 0, 0, 0, 0);
	tcb = control_of_value(value);
	buffer = tcb != NULL ? tcb->dlerror_buf : loader_error;
	capacity = tcb != NULL
		? sizeof(tcb->dlerror_buf)
		: sizeof(loader_error);
	length = 0;

	/* Handles the message availability. */
	if (message == NULL)

	/* Process each remaining element. */
		message = "runtime linker error";
	while (message[length] != '\0' && length + 1U < capacity) {
		buffer[length] = message[length];
		length++;
	}
	buffer[length] = '\0';

	/* Handles the tcb availability. */
	if (tcb != NULL)
		tcb->dlerror_pending = 1;
	else
		loader_error_pending = 1;
}

/*
 * Gives a handle on an object: the one it has, with one more reference, or a
 * new one.  A program can tell by its handle whether two names are one object.
 */
static struct rtld_handle *
allocate_handle(
	struct rtld_object *object,
	int main_scope)
{
	struct rtld_handle_chunk *chunk;
	struct rtld_handle *handle;

	/* The handle the object has already stands for this opening too. */
	handle = handle_of_object(object, main_scope);
	if (handle != NULL) {
		handle->references++;
		if (handle->references == 0)
			rtld_fatal("too many references to a shared object");

		/* Succeeded: the handle is closed once for each opening. */
		return handle;
	}

	/* A slot no handle uses, in the chunks there are. */
	handle = handle_free_slot();

	/* None: one more chunk; without memory dlopen fails (WS140 D8). */
	if (handle == NULL) {
		chunk = tls_map(sizeof(*chunk));
		if (chunk == NULL)
			return NULL;

		/* Linked after the last; its first slot is the handle. */
		handle_chunk_last->next = chunk;
		handle_chunk_last = chunk;
		handle = &chunk->slots[0];
	}

	/* A generation that is never 0, which validate_handle refuses. */
	handle->magic = RTLD_HANDLE_MAGIC;
	handle->generation = next_handle_generation++;
	if (next_handle_generation == 0)
		next_handle_generation = 1;

	/* The handle's object and scope. */
	handle->object = object;
	handle->references = 1;
	handle->active = 1;
	handle->main_scope = (unsigned)main_scope;

	/* A handle of its own keeps the object loaded. */
	if (!main_scope)
		object->direct_refs++;

	/* Succeeded: the new handle. */
	return handle;
}

/*
 * Finds the handle an object has in one scope, or NULL when it has none.
 */
static struct rtld_handle *
handle_of_object(
	const struct rtld_object *object,
	int main_scope)
{
	struct rtld_handle_chunk *chunk;
	struct rtld_handle *handle;
	unsigned i;

	/* Searches every chunk in order for a handle in use on the object. */
	for (chunk = &handle_chunk_first; chunk != NULL; chunk = chunk->next) {
		for (i = 0; i < RTLD_HANDLE_CHUNK; i++) {
			handle = &chunk->slots[i];
			if (handle->active &&
			    handle->object == object &&
			    handle->main_scope == (unsigned)main_scope)
				return handle;
		}
	}

	/* Reports that nobody holds the object by a handle. */
	return NULL;
}

/*
 * Finds a handle slot no handle uses, or NULL when every chunk is full.
 */
static struct rtld_handle *
handle_free_slot(
	void)
{
	struct rtld_handle_chunk *chunk;
	unsigned i;

	/* Searches every chunk in order for an unused slot. */
	for (chunk = &handle_chunk_first; chunk != NULL; chunk = chunk->next) {
		for (i = 0; i < RTLD_HANDLE_CHUNK; i++) {
			/* Reports the first slot no handle holds. */
			if (!chunk->slots[i].active)
				return &chunk->slots[i];
		}
	}

	/* Reports that every slot is in use. */
	return NULL;
}

/* Supports the dlopen bare name operation. */
static const char *
dlopen_bare_name(
	const char *path)
{
	const char *cursor;

	/* Handles the path availability. */
	if (path == NULL || path[0] == '\0')
		return NULL;

	/* Handles the path condition. */
	if (path[0] == '/') {
		/* Handles the path condition. */
		if (path[1] != 'l' || path[2] != 'i' || path[3] != 'b' ||
		    path[4] != '/')

			/* Reports that no result is available. */
			return NULL;
		path += 5;
	}

	/* Process each element required by the operation. */
	for (cursor = path; *cursor != '\0'; cursor++) {
		/* Checks the current cursor position. */
		if (*cursor == '/')
			return NULL;
	}

	/* Returns the computed result. */
	return path;
}

/* Tells whether a dlopen path names its file: it is not empty and holds a slash (other than /lib/ and a bare name). */
static int
dlopen_names_file(
	const char *path)
{
	const char *cursor;

	/* No path. */
	if (path == NULL || path[0] == '\0')
		return 0;

	/* A slash anywhere makes it a path to open as it is. */
	for (cursor = path; *cursor != '\0'; cursor++) {
		if (*cursor == '/')
			return 1;
	}

	/* Succeeded: a bare name, looked for in the library directories. */
	return 0;
}

/* Returns the file name of an object's path: what follows its last slash, or the whole path. */
static const char *
object_basename(
	const char *path)
{
	const char *cursor;
	const char *name;

	/* The part after the last slash. */
	name = path;
	for (cursor = path; *cursor != '\0'; cursor++) {
		if (*cursor == '/')
			name = cursor + 1;
	}

	/* The name found. */
	return name;
}

/* Supports the preflight dlopen file operation. */
static int
preflight_dlopen_file(
	int fd)
{
	struct stat status;
	Elf_Ehdr header;
	Elf_Phdr room[RTLD_PROGRAM_INLINE];
	Elf_Phdr *phdr;
	intptr_t result;
	size_t phdr_mapping;
	int valid;

	result = syscall6(KERN_SYS_fstat, (uintptr_t)fd, (uintptr_t)&status,
			  0, 0, 0, 0);

	/* Handles an operation failure. */
	if (raw_error(result) || status.st_size < (off_t)sizeof(header))
		return -1;
	result = syscall6(KERN_SYS_pread, (uintptr_t)fd, (uintptr_t)&header,
			  sizeof(header), 0, 0, 0);

	/* Handles a failed valid elf header operation. */
	if (result != (intptr_t)sizeof(header) ||
	    !valid_elf_header(&header, ET_DYN) ||
	    header.e_phoff > (Elf_Off)status.st_size ||
	    header.e_phnum >
		((Elf_Off)status.st_size - header.e_phoff) / sizeof(Elf_Phdr))

		/* Reports operation failure. */
		return -1;

	/* The program headers, in a mapping of their own when they are many. */
	phdr = read_program_headers(fd,
				    &header,
				    room,
				    RTLD_PROGRAM_INLINE,
				    &phdr_mapping);
	if (phdr == NULL)
		return -1;

	/* Checks them, then lets a mapping of their own go. */
	valid = validate_file_programs(&header, phdr, status.st_size) == 0;
	if (phdr_mapping != 0)
		tls_unmap(phdr, phdr_mapping);

	/* Refuses a file whose program headers do not check. */
	if (!valid)
		return -1;

	/* Reports successful completion. */
	return 0;
}

/* Supports the valid elf header operation. */
static int
valid_elf_header(
	const Elf_Ehdr *header,
	int expected_type)
{
	/* Handles the header availability. */
	if (header == NULL || header->e_ident[EI_MAG0] != ELFMAG0 ||
	    header->e_ident[EI_MAG1] != ELFMAG1 ||
	    header->e_ident[EI_MAG2] != ELFMAG2 ||
	    header->e_ident[EI_MAG3] != ELFMAG3 ||
	    header->e_ident[EI_CLASS] != ELF_CLASS ||
	    header->e_ident[EI_DATA] != RTLD_DATA ||
	    header->e_ident[EI_VERSION] != EV_CURRENT ||
	    header->e_type != expected_type ||
	    header->e_machine != RTLD_MACHINE ||
	    header->e_version != EV_CURRENT ||
	    header->e_ehsize != sizeof(*header) ||
	    header->e_phentsize != sizeof(Elf_Phdr) || header->e_phnum == 0 ||
	    header->e_phnum >= PN_XNUM)

		/* Reports successful completion. */
		return 0;

	/* Reports operation failure. */
	return 1;
}

/* Supports the validate file programs operation. */
static int
validate_file_programs(
	const Elf_Ehdr *header,
	const Elf_Phdr *phdr,
	off_t file_size)
{
	uintptr_t other_start, other_end;
	uintptr_t start, end;
	unsigned i, j, loads, dynamics;

	/* Process each element required by the operation. */
	loads = 0;
	dynamics = 0;
	for (i = 0; i < header->e_phnum; i++) {
		/* Handles the phdr condition. */
		if (phdr[i].p_type == PT_DYNAMIC)
			dynamics++;

		/* Handles the phdr condition. */
		if (phdr[i].p_type != PT_LOAD)
			continue;

		/* Handles the phdr condition. */
		if (phdr[i].p_memsz == 0) {
			/* Handles the phdr condition. */
			if (phdr[i].p_filesz != 0)
				return -1;
			continue;
		}
		loads++;

		/* Handles a failed temporary writable plt operation. */
		if (phdr[i].p_filesz > phdr[i].p_memsz ||
		    phdr[i].p_offset > (Elf_Off)file_size ||
		    phdr[i].p_filesz > (Elf_Off)file_size - phdr[i].p_offset ||
		    ((phdr[i].p_offset ^ phdr[i].p_vaddr) &
		     (RTLD_PAGE_SIZE - 1U)) != 0 ||
		    phdr[i].p_vaddr > (Elf_Addr)UINTPTR_MAX - phdr[i].p_memsz ||
		    (((phdr[i].p_flags & (PF_W | PF_X)) == (PF_W | PF_X)) &&
		     !temporary_writable_plt(&phdr[i])))

			/* Reports operation failure. */
			return -1;
		start = page_floor((uintptr_t)phdr[i].p_vaddr);

		/* Handles the uintptr t condition. */
		if ((uintptr_t)(phdr[i].p_vaddr + phdr[i].p_memsz) >
		    UINTPTR_MAX - (RTLD_PAGE_SIZE - 1U))

			/* Reports operation failure. */
			return -1;

		/* Process each element required by the operation. */
		end = page_ceil((uintptr_t)(phdr[i].p_vaddr + phdr[i].p_memsz));
		for (j = 0; j < i; j++) {
			/* Handles the phdr condition. */
			if (phdr[j].p_type != PT_LOAD || phdr[j].p_memsz == 0)
				continue;
			other_start = page_floor((uintptr_t)phdr[j].p_vaddr);
			other_end = page_ceil(
			    (uintptr_t)(phdr[j].p_vaddr + phdr[j].p_memsz));

			/* Handles the start condition. */
			if (start < other_end && other_start < end)
				return -1;
		}
	}

	/* Handles the loads condition. */
	if (loads == 0 || dynamics != 1)
		return -1;

	/* Reports successful completion. */
	return 0;
}

/* Supports the temporary writable plt operation. */
static int
temporary_writable_plt(
	const Elf_Phdr *program)
{
#if defined(HAL_ARCH_SPARCV9)

	/* Returns the computed result. */
	return program->p_flags == (PF_R | PF_W | PF_X) &&
	       program->p_filesz == program->p_memsz && program->p_memsz != 0 &&
	       program->p_memsz <= RTLD_PAGE_SIZE &&
	       ((uintptr_t)program->p_vaddr & (RTLD_PAGE_SIZE - 1U)) == 0 &&
	       ((uintptr_t)program->p_offset & (RTLD_PAGE_SIZE - 1U)) == 0;
#else
	(void)program;

	/* Reports successful completion. */
	return 0;
#endif
}

/* Supports the page floor operation. */
static uintptr_t
page_floor(
	uintptr_t value)
{
	/* Returns the computed result. */
	return value & ~(uintptr_t)(RTLD_PAGE_SIZE - 1U);
}

/* Supports the load object operation. */
static struct rtld_object *
load_object(
	const char *name,
	struct rtld_object *requester)
{
	char path[RTLD_PATH_MAX];
	struct rtld_object *object;
	intptr_t fd;
	size_t length;
	unsigned i;

	/* Handles the name availability. */
	if (name == NULL || name[0] == '\0') {
		(void)load_failed("empty dependency name");
		return NULL;
	}
	length = rtld_strlen(name);

	/* Checks the current data length. */
	if (length >= RTLD_PATH_MAX) {
		(void)load_failed("dependency name too long");
		return NULL;
	}

	/* Process each remaining element. */
	for (i = 0; i < length; i++) {
		/* Validates the current name. */
		if (name[i] == '/') {
			(void)load_failed("dependency path must be a bare name");
			return NULL;
		}
	}
	fd = open_dependency(name, length, requester, path);

	/* Handles an operation failure. */
	if (raw_error(fd)) {
		(void)load_failed_dependency("cannot open dependency", name, requester);
		return NULL;
	}

	/* Maps the file found. */
	object = load_object_file(fd, path, requester);

	/* Succeeded: the object of the file. */
	return object;
}

/*
 * Loads the shared object at a path that names its file (dlopen of a path
 * with a slash, opened as it is rather than searched for, T1-495).
 */
static struct rtld_object *
load_object_path(
	const char *file_path)
{
	char path[RTLD_PATH_MAX];
	struct rtld_object *object;
	intptr_t fd;

	/* The path as the object's own, which the caller measured against RTLD_PATH_MAX. */
	copy_path(path, file_path);

	/* Opens the file itself. */
	fd = syscall6(KERN_SYS_open, (uintptr_t)path, O_RDONLY, 0, 0, 0, 0);
	if (raw_error(fd)) {
		(void)load_failed("cannot open shared object");
		return NULL;
	}

	/* Maps the file. */
	object = load_object_file(fd, path, NULL);

	/* Succeeded: the object of the file. */
	return object;
}

/*
 * Reports an LD_PRELOAD entry that is left out.  The entry is written as
 * it stands in the list, which may be longer than a path can be.
 */
static void
preload_ignored(
	const char *name,
	size_t length,
	const char *reason)
{
	/* The same words the GNU loader uses, so that tools reading them still do. */
	rtld_debug("ERROR: ld.so: object '");
	(void)syscall6(KERN_SYS_write, 2, (uintptr_t)name, length, 0, 0, 0);
	rtld_debug("' from LD_PRELOAD cannot be preloaded (");
	rtld_debug(reason);
	rtld_debug("): ignored.\n");
}

/*
 * Loads the objects LD_PRELOAD named, in the order it names them.
 *
 * An entry with a slash is the path of the file; any other entry is
 * searched for like a dependency.  An entry that cannot be opened, or is
 * not a shared object, is reported and left out, and the program runs
 * without it.  The libraries the objects need are loaded after the whole
 * list, and those are fatal when missing, as for any dependency.
 */
static void
load_preload_objects(void)
{
	char name[RTLD_PATH_MAX];
	char path[RTLD_PATH_MAX];
	const char *cursor;
	const char *entry;
	struct rtld_object *object;
	intptr_t fd;
	size_t length;
	size_t i;
	int has_slash;

	/* Nothing was named, or the program may not have it. */
	if (preload_list == NULL)
		return;
	cursor = preload_list;

	/* Process each entry of the list. */
	while ((entry = rtld_list_next(&cursor, &length)) != NULL) {
		/* A name too long for a path cannot exist. */
		if (length >= RTLD_PATH_MAX) {
			preload_ignored(entry, length,
					"cannot open shared object file");
			continue;
		}

		/* The entry as a string of its own. */
		has_slash = 0;
		for (i = 0; i < length; i++) {
			name[i] = entry[i];
			if (entry[i] == '/')
				has_slash = 1;
		}
		name[length] = '\0';

		/* A path is opened as it is, a bare name is searched for. */
		if (has_slash) {
			copy_path(path, name);
			fd = syscall6(KERN_SYS_open, (uintptr_t)path, O_RDONLY,
				      0, 0, 0, 0);
		} else {
			fd = open_dependency(name, length, NULL, path);
		}

		/* The file is not there, or not readable. */
		if (raw_error(fd)) {
			preload_ignored(entry, length,
					"cannot open shared object file");
			continue;
		}

		/* The file is there but is not a shared object. */
		if (preflight_dlopen_file((int)fd) != 0) {
			(void)syscall6(KERN_SYS_close, (uintptr_t)fd, 0, 0, 0,
				       0, 0);
			preload_ignored(entry, length, "invalid ELF file");
			continue;
		}

		/* Maps it, which closes the descriptor. */
		object = load_object_file(fd, path, NULL);
		object->preloaded = 1;
	}
}

/* Maps an opened shared object (closing its descriptor), or finds it loaded already; load_dependencies() brings in what it needs. */
static struct rtld_object *
load_object_file(
	intptr_t fd,
	const char path[RTLD_PATH_MAX],
	struct rtld_object *requester)
{
	struct stat status;
	Elf_Ehdr header;
	Elf_Phdr room[RTLD_PROGRAM_INLINE];
	Elf_Phdr *phdr;
	struct rtld_object *object, *existing;
	intptr_t result;
	size_t phdr_mapping;
	unsigned i;
	uintptr_t minimum;
	int failed;

	minimum = UINTPTR_MAX;

	/* The file's identity and size. */
	result = syscall6(KERN_SYS_fstat, (uintptr_t)fd, (uintptr_t)&status,
			  0, 0, 0, 0);

	/* Handles an operation failure. */
	if (raw_error(result) || status.st_size < (off_t)sizeof(header)) {
		(void)syscall6(KERN_SYS_close, (uintptr_t)fd, 0, 0, 0, 0, 0);
		(void)load_failed_dependency("cannot stat dependency", path, requester);
		return NULL;
	}
	existing = find_identity(&status);

	/* Handles the existing availability. */
	if (existing != NULL) {
		(void)syscall6(KERN_SYS_close, (uintptr_t)fd, 0, 0, 0, 0, 0);

		/* Returns the computed result. */
		return existing;
	}
	result = syscall6(KERN_SYS_pread, (uintptr_t)fd, (uintptr_t)&header,
			  sizeof(header), 0, 0, 0);

	/* Handles a failed valid elf header operation. */
	if (result != (intptr_t)sizeof(header) ||
	    !valid_elf_header(&header, ET_DYN) ||
	    header.e_phoff > (Elf_Off)status.st_size ||
	    header.e_phnum >
		((Elf_Off)status.st_size - header.e_phoff) / sizeof(Elf_Phdr)) {
		(void)syscall6(KERN_SYS_close, (uintptr_t)fd, 0, 0, 0, 0, 0);
		(void)load_failed_dependency("invalid dependency ELF header", path, requester);
		return NULL;
	}

	/* The program headers, in a mapping of their own when they are many. */
	phdr = read_program_headers((int)fd,
				    &header,
				    room,
				    RTLD_PROGRAM_INLINE,
				    &phdr_mapping);
	if (phdr == NULL) {
		(void)syscall6(KERN_SYS_close, (uintptr_t)fd, 0, 0, 0, 0, 0);
		(void)load_failed("cannot read dependency headers");
		return NULL;
	}

	/* Refuses headers that do not check. */
	failed = validate_file_programs(&header, phdr, status.st_size);
	if (failed != 0) {
		(void)load_failed("invalid shared object program headers");
		goto release_headers;
	}

	/* A slot for the object; one not yet loaded is let go with the load. */
	object = new_object_absolute(path);
	if (object == NULL)
		goto release_headers;
	object->loader_parent = requester;
	object->type = ET_DYN;
	object->device = status.st_dev;
	object->inode = status.st_ino;
	object->has_identity = 1;
	failed = object_set_programs(object, phdr, header.e_phnum);
	if (failed != 0)
		goto release_headers;
	if (phdr_mapping != 0)
		tls_unmap(phdr, phdr_mapping);

	/* Process each element required by the operation. */
	for (i = 0; i < object->phnum; i++) {
		/* Handles a failed page floor operation. */
		if (object->phdr[i].p_type == PT_LOAD &&
		    object->phdr[i].p_memsz != 0 &&
		    page_floor((uintptr_t)object->phdr[i].p_vaddr) < minimum) {
			minimum =
			    page_floor((uintptr_t)object->phdr[i].p_vaddr);
		}
	}
	/*
	 * The whole span of the load segments, reserved at once (WS140,
	 * T1-163): mapping the first segment alone let the kernel place it in
	 * a hole too small for the segments after it, which then could not be
	 * mapped.
	 */
	failed = object_reserve_span(object, minimum);
	if (failed != 0)
		goto close_file;

	/* Each load segment, into its place in the span. */
	for (i = 0; i < object->phnum; i++) {
		/* A load segment with memory. */
		if (object->phdr[i].p_type == PT_LOAD &&
		    object->phdr[i].p_memsz != 0) {
			failed = map_one_segment(object, (int)fd, &object->phdr[i]);
			if (failed != 0)
				goto close_file;
		}
	}
	(void)syscall6(KERN_SYS_close, (uintptr_t)fd, 0, 0, 0, 0, 0);
	failed = parse_dynamic(object);
	if (failed != 0)
		return NULL;

	/* Returns the computed result. */
	return object;

release_headers:
	if (phdr_mapping != 0)
		tls_unmap(phdr, phdr_mapping);
close_file:
	(void)syscall6(KERN_SYS_close, (uintptr_t)fd, 0, 0, 0, 0, 0);

	/* Reports that the file was not loaded; what was mapped goes with the load. */
	return NULL;
}

/* Supports the open dependency operation. */
static intptr_t
open_dependency(
	const char *name,
	size_t name_length,
	const struct rtld_object *requester,
	char path[RTLD_PATH_MAX])
{
	const struct rtld_object *owner;
	intptr_t fd;

	/* Handles the requester availability. */
	if (requester != NULL && requester->runpath != NULL) {
		fd = open_search_list(requester->runpath, requester, name,
				      name_length, path);

		/* Handles an operation failure. */
		if (!raw_error(fd))
			return fd;
	} else {
		/* Process each element required by the operation. */
		for (owner = requester; owner != NULL;
		     owner = owner->loader_parent) {
			/* Handles the rpath availability. */
			if (owner->rpath != NULL) {
				fd = open_search_list(owner->rpath, owner, name,
						      name_length, path);

				/* Handles an operation failure. */
				if (!raw_error(fd))
					return fd;
			}
		}
	}

	/* A caller's own list is consulted before the system directories. */
	if (library_path != NULL && *library_path != '\0') {
		fd = open_search_list(library_path, NULL, name, name_length,
				      path);

		/* Handles an operation failure. */
		if (!raw_error(fd))
			return fd;
	}

	/*
	 * The default search: /lib holds the libraries the base system itself
	 * needs, /usr/lib the ones that arrive with packages, and
	 * /usr/local/lib the ones built and installed locally (the ports, and
	 * what a user builds by hand).  A name is looked for in that order, so
	 * a base library is never shadowed.
	 */
	fd = open_search_candidate("/lib", 4U, name, name_length, path);
	if (!raw_error(fd))
		return fd;

	/* Looks among the packages' libraries next. */
	fd = open_search_candidate("/usr/lib", 8U, name, name_length, path);
	if (!raw_error(fd))
		return fd;

	/* Looks among the locally installed libraries last. */
	fd = open_search_candidate("/usr/local/lib", 14U, name, name_length,
				   path);

	/* Reports that no directory holds the name. */
	if (raw_error(fd))
		return fd;

	/* Succeeded: the library installed locally. */
	return fd;
}

/*
 * Opens a name in the directories of a search list.
 *
 * Each entry of the colon-separated list is expanded (rtld_expand_search_entry:
 * $ORIGIN, $LIB, $PLATFORM) and then opened as a directory, relative to the
 * current directory when it is relative.  The origin is the directory of the
 * owner of the list; a list that has no owner (LD_LIBRARY_PATH) has none.  An
 * entry that cannot be expanded is left out, never opened as it is written.
 */
static intptr_t
open_search_list(
	const char *list,
	const struct rtld_object *owner,
	const char *name,
	size_t name_length,
	char path[RTLD_PATH_MAX])
{
	const char *end;
	const char *component;
	const char *origin_text;
	char directory[RTLD_PATH_MAX];
	char origin[RTLD_PATH_MAX];
	size_t origin_length;
	int length;
	intptr_t fd;

	/* Handles the list availability. */
	if (list == NULL)
		return -1;

	/* The directory of the owner, when its path says where it is. */
	origin_text = NULL;
	origin_length = 0;
	if (owner != NULL && owner->path[0] == '/') {
		origin_length = path_directory(owner->path, origin);

		/* A path with a directory to name. */
		if (origin_length != 0)
			origin_text = origin;
	}

	/* Tries each entry in order. */
	component = list;
	for (;;) {
		end = component;
		fd = -1;

		/* Finds the end of the entry. */
		while (*end != '\0' && *end != ':')
			end++;

		/* Expands the entry; an entry that cannot be is left out. */
		length = rtld_expand_search_entry(directory, sizeof(directory),
						  component,
						  (size_t)(end - component),
						  origin_text, origin_length,
						  RTLD_PLATFORM, secure_mode);
		if (length > 0) {
			fd = open_search_candidate(directory, (size_t)length,
						   name, name_length, path);
		}

		/* Reports the file the entry holds. */
		if (!raw_error(fd))
			return fd;

		/* Stops after the last entry. */
		if (*end == '\0')
			break;
		component = end + 1;
	}

	/* Reports that no entry holds the name. */
	return -1;
}

/* Supports the open search candidate operation. */
static intptr_t
open_search_candidate(
	const char *directory,
	size_t directory_length,
	const char *name,
	size_t name_length,
	char path[RTLD_PATH_MAX])
{
	intptr_t function_result;

	/* Handles the directory length condition. */
	if (directory_length == 0 || directory_length >= RTLD_PATH_MAX ||
	    name_length == 0 || name_length > RTLD_PATH_MAX - 2U ||
	    directory_length > RTLD_PATH_MAX - name_length - 2U)

		/* Reports operation failure. */
		return -1;
	rtld_memcpy(path, directory, directory_length);

	/* Handles the path condition. */
	if (path[directory_length - 1U] != '/')
		path[directory_length++] = '/';
	rtld_memcpy(path + directory_length, name, name_length);
	path[directory_length + name_length] = '\0';

	/* Obtains the syscall6 result. */
	function_result = syscall6(KERN_SYS_open, (uintptr_t)path, O_RDONLY, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the find identity operation. */
static struct rtld_object *
find_identity(
	const struct stat *status)
{
	struct rtld_object *object;
	unsigned i;

	/* Process each remaining element. */
	for (i = 0; i < object_count; i++) {
		/* An object in the process now with the same file identity. */
		object = object_at(i);
		if (object->active && !object->unloading &&
		    object->has_identity &&
		    object->device == status->st_dev &&
		    object->inode == status->st_ino)

			/* Returns the computed result. */
			return object;
	}

	/* Reports that no result is available. */
	return NULL;
}

/*
 * Finds the loaded object of a file just opened and closes the descriptor.
 * Reports NULL when no object in the process is that file, or when fd is the
 * error of an open that failed.
 */
static struct rtld_object *
find_open_file(
	intptr_t fd)
{
	struct stat status;
	struct rtld_object *object;
	intptr_t result;

	/* No file was opened. */
	if (raw_error(fd))
		return NULL;

	/* The file's identity, after which the descriptor is of no more use. */
	result = syscall6(KERN_SYS_fstat, (uintptr_t)fd, (uintptr_t)&status, 0, 0, 0, 0);
	(void)syscall6(KERN_SYS_close, (uintptr_t)fd, 0, 0, 0, 0, 0);
	if (raw_error(result))
		return NULL;

	/* The object loaded from that file, if any. */
	object = find_identity(&status);

	return object;
}

/* Supports the new object operation. */
static struct rtld_object *
new_object(
	const char *path)
{
	struct rtld_object *object;
	unsigned i;
	int status;

	/* A slot no object uses now. */
	object = NULL;
	for (i = 0; i < object_count; i++) {
		/* Stops at the first slot that is free. */
		object = object_at(i);
		if (!object->active)
			break;
	}

	/* None: the next one, in a new chunk when the last is full (the first is static). */
	if (i == object_count) {
		/* Links a chunk when every slot of the last is counted. */
		if (object_count != 0 && object_count % RTLD_OBJECT_CHUNK == 0) {
			status = object_chunk_grow();
			if (status != 0)
				return NULL;
		}

		/* Counts the slot after its chunk is linked. */
		object = &object_chunk_last->slots[object_count % RTLD_OBJECT_CHUNK];
		__atomic_store_n(&object_count, object_count + 1U, __ATOMIC_RELEASE);
	}
	object_clear(object);

	/* Marked as not yet loaded before dl_iterate_phdr can see it. */
	object->loading = (unsigned)load_recoverable;
	__atomic_store_n(&object->active, 1U, __ATOMIC_RELEASE);
	object->generation = next_object_generation++;

	/*
	 * A walk of the loaded objects reports this as one more addition: at
	 * once at startup, and once dlopen() has succeeded.
	 */
	if (!load_recoverable)
		rtld_object_generation++;

	/* Handles the next object generation condition. */
	if (next_object_generation == 0)
		next_object_generation = 1;
	copy_path(object->path, path);

	/* Returns the computed result. */
	return object;
}

/*
 * Finds the slot of an object by its number (below object_count): its
 * chunk, along the chain, and its place there.
 */
static struct rtld_object *
object_at(
	unsigned index)
{
	struct rtld_object_chunk *chunk;
	unsigned step;

	/* Along the chain to the slot's chunk. */
	chunk = &object_chunk_first;
	for (step = index / RTLD_OBJECT_CHUNK; step != 0; step--)
		chunk = __atomic_load_n(&chunk->next, __ATOMIC_ACQUIRE);

	/* Reports the slot of the index within its chunk. */
	return &chunk->slots[index % RTLD_OBJECT_CHUNK];
}

/*
 * Links one more chunk to the object table: mapped zeroed and published
 * before any of its slots is counted.
 */
static int
object_chunk_grow(
	void)
{
	struct rtld_object_chunk *chunk;

	/* The chunk. */
	chunk = tls_map(sizeof(*chunk));
	if (chunk == NULL)
		return load_failed("cannot allocate shared-object table");

	/* Links it after the last chunk before any of its slots is counted. */
	__atomic_store_n(&object_chunk_last->next, chunk, __ATOMIC_RELEASE);
	object_chunk_last = chunk;

	/* Succeeded: a new chunk is linked. */
	return 0;
}

/*
 * Gives a program table of at least size bytes: one a gone object left
 * when it is large enough, otherwise a new mapping.
 */
static struct rtld_program_table *
program_table_take(
	size_t size)
{
	struct rtld_program_table **link;
	struct rtld_program_table *table;

	/* Reuses a table an unloaded object left, when it is large enough. */
	for (link = &program_tables_free; *link != NULL; link = &(*link)->next) {
		/* Takes the first that is large enough off the list. */
		table = *link;
		if (table->size >= size) {
			*link = table->next;
			table->next = NULL;

			/* Succeeded: a table used before. */
			return table;
		}
	}

	/* A new one. */
	table = tls_map(size);
	if (table == NULL) {
		(void)load_failed("cannot allocate program-header table");
		return NULL;
	}

	/* Records the size mapped, for reuse. */
	table->size = page_ceil(size);

	/* Succeeded: a new table. */
	return table;
}

/*
 * Gives an object its program headers: kept inside it when they fit,
 * otherwise in one mapping that also holds the records of the mappings
 * its segments get (two a header at most).
 */
static int
object_set_programs(
	struct rtld_object *object,
	const Elf_Phdr *phdr,
	unsigned phnum)
{
	struct rtld_program_table *table;
	unsigned char *data;
	size_t headers_size;
	size_t starts_size;
	size_t size;

	/* Few enough: the room inside the object, which object_clear set. */
	if (phnum > RTLD_PROGRAM_INLINE) {
		/* The head, the headers, then the mappings' starts and sizes. */
		headers_size = (size_t)phnum * sizeof(Elf_Phdr);
		starts_size = 2U * (size_t)phnum * sizeof(uintptr_t);
		size = sizeof(*table) + headers_size + starts_size +
		    2U * (size_t)phnum * sizeof(size_t);
		table = program_table_take(size);
		if (table == NULL)
			return -1;

		/* The object's tables are in the table from now on. */
		data = (unsigned char *)(void *)(table + 1);
		object->program_table = table;
		object->phdr = (Elf_Phdr *)(void *)data;
		object->mapping_start = (uintptr_t *)(void *)(data + headers_size);
		object->mapping_size =
		    (size_t *)(void *)(data + headers_size + starts_size);
		object->mapping_capacity = 2U * phnum;
	}

	/* Copies the headers into the object's room or its table. */
	object->phnum = phnum;
	rtld_memcpy(object->phdr, phdr, (size_t)phnum * sizeof(Elf_Phdr));

	/* Succeeded: the object has its headers. */
	return 0;
}

/*
 * Reads an ELF file's program headers (the header checked their place
 * against the file): into the caller's room when they fit, otherwise into
 * a mapping of their own, whose size is put in *mapping_size (0 for the
 * caller's room).  Returns the headers, or NULL when the file is short or there
 * is no memory for them.
 */
static Elf_Phdr *
read_program_headers(
	int fd,
	const Elf_Ehdr *header,
	Elf_Phdr *room,
	unsigned room_count,
	size_t *mapping_size)
{
	Elf_Phdr *headers;
	size_t size;
	intptr_t result;

	/* The caller's room, or a mapping. */
	size = (size_t)header->e_phnum * sizeof(Elf_Phdr);
	headers = room;
	*mapping_size = 0;
	if (header->e_phnum > room_count) {
		headers = tls_map(size);
		if (headers == NULL)
			return NULL;
		*mapping_size = size;
	}

	/* Reads the headers from the file. */
	result = syscall6(KERN_SYS_pread,
			  (uintptr_t)fd,
			  (uintptr_t)headers,
			  size,
			  (uintptr_t)header->e_phoff,
			  0,
			  0);
	if (result != (intptr_t)size) {
		/* A short file: lets a mapping of their own go. */
		if (*mapping_size != 0)
			tls_unmap(headers, *mapping_size);

		/* Nothing is left mapped for the caller to let go. */
		*mapping_size = 0;

		/* Reports the short file. */
		return NULL;
	}

	/* Succeeded: the headers. */
	return headers;
}

#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_ARM64)
/*
 * Gives an object room for one more TLSDESC argument: inside it, then in
 * the last page, then in a new page linked after it.
 */
static struct __tls_index *
tlsdesc_slot(
	struct rtld_object *object)
{
	struct rtld_tlsdesc_chunk *chunk;
	struct __tls_index *slot;

	/* Uses the room inside the object while it lasts. */
	if (object->tlsdesc_count < RTLD_TLSDESC_INLINE) {
		slot = &object->tlsdesc_inline[object->tlsdesc_count];
		object->tlsdesc_count++;

		/* Succeeded: room inside the object. */
		return slot;
	}

	/* A new page when there is none or the last is full. */
	chunk = object->tlsdesc_last;
	if (chunk == NULL || chunk->used == RTLD_TLSDESC_CHUNK) {
		chunk = tls_map(sizeof(*chunk));
		if (chunk == NULL) {
			(void)load_failed("cannot allocate TLSDESC arguments");
			return NULL;
		}

		/* Links it first, or after the last. */
		if (object->tlsdesc_last == NULL)
			object->tlsdesc_chunks = chunk;
		else
			object->tlsdesc_last->next = chunk;

		/* Makes it the page the next argument goes in. */
		object->tlsdesc_last = chunk;
	}

	/* The next argument of the page. */
	slot = &chunk->index[chunk->used];
	chunk->used++;
	object->tlsdesc_count++;

	/* Succeeded: room in a page. */
	return slot;
}
#endif

/*
 * Takes what an object holds outside itself, before its slot is cleared;
 * object_tables_release lets it go once nothing reads it.
 */
static void
object_tables_take(
	const struct rtld_object *object,
	struct rtld_object_tables *tables)
{
	/* The dependency table, the program table and the TLSDESC pages. */
	tables->needed_mapping = object->needed_mapping;
	tables->needed_mapping_size = object->needed_mapping_size;
	tables->program_table = object->program_table;
	tables->tlsdesc_chunks = object->tlsdesc_chunks;
}

/*
 * Lets go of what object_tables_take took.
 */
static void
object_tables_release(
	const struct rtld_object_tables *tables)
{
	struct rtld_tlsdesc_chunk *chunk;
	struct rtld_tlsdesc_chunk *next;

	/* The dependency table (nothing when the object held it inside). */
	tls_unmap(tables->needed_mapping, tables->needed_mapping_size);

	/* The program table is kept for reuse, never unmapped. */
	if (tables->program_table != NULL) {
		tables->program_table->next = program_tables_free;
		program_tables_free = tables->program_table;
	}

	/* Each TLSDESC page, its link read before it goes. */
	for (chunk = tables->tlsdesc_chunks; chunk != NULL; chunk = next) {
		next = chunk->next;
		tls_unmap(chunk, sizeof(*chunk));
	}
}

/*
 * Makes room for an object's dependencies: the inline room when they fit,
 * otherwise one mapping holding the objects' pointers, then their names'
 * offsets.  The entries are counted as parse_dynamic reads them, up to
 * the first DT_NULL.
 */
static int
object_reserve_needed(
	struct rtld_object *object)
{
	unsigned char *table;
	size_t count;
	size_t size;
	size_t i;

	/* Counts the DT_NEEDED entries. */
	count = 0;
	for (i = 0; i < object->dynamic_count; i++) {
		/* The end of the section, as parse_dynamic stops there. */
		if (object->dynamic[i].d_tag == DT_NULL)
			break;

		/* Counts a dependency. */
		if (object->dynamic[i].d_tag == DT_NEEDED)
			count++;
	}

	/* Few enough for the room inside the object. */
	if (count <= RTLD_NEEDED_INLINE)
		return 0;

	/* A table. */
	size = count * (sizeof(struct rtld_object *) + sizeof(uint32_t));
	table = tls_map(size);
	if (table == NULL)
		return load_failed("cannot allocate dependency table");

	/* The objects' pointers first, for their alignment, then the offsets. */
	object->needed_mapping = table;
	object->needed_mapping_size = size;
	object->needed = (struct rtld_object **)(void *)table;
	object->needed_offset = (uint32_t *)(void *)
	    (table + count * sizeof(struct rtld_object *));

	/* Succeeded: there is room for every dependency. */
	return 0;
}

/*
 * Clears an object's slot and points its tables at the room inside it.
 * The headers' pointer is never left NULL, since dl_iterate_phdr may read
 * the slot without the loader lock.
 */
static void
object_clear(
	struct rtld_object *object)
{
	/* Everything, then the inline tables. */
	rtld_memset(object, 0, sizeof(*object));
	object->phdr = object->phdr_inline;
	object->mapping_start = object->mapping_start_inline;
	object->mapping_size = object->mapping_size_inline;
	object->mapping_capacity = 2U * RTLD_PROGRAM_INLINE;
	object->needed = object->needed_inline;
	object->needed_offset = object->needed_offset_inline;
}

/* Supports the copy path operation. */
static void
copy_path(
	char destination[RTLD_PATH_MAX],
	const char *source)
{
	size_t length;

	length = rtld_strlen(source);

	/* Checks the current data length. */
	if (length == 0 || length >= RTLD_PATH_MAX)
		rtld_fatal("invalid object path");
	rtld_memcpy(destination, source, length + 1U);
}

/*
 * Makes a path absolute by putting the current directory in front of a
 * relative one.  Returns 0 with the path in out, or -1 when the current
 * directory cannot be told or the result does not fit.
 */
static int
absolute_path(
	char out[RTLD_PATH_MAX],
	const char *path)
{
	char directory[RTLD_PATH_MAX];
	intptr_t result;
	size_t length;

	/* Refuses a missing or empty path. */
	if (path == NULL || path[0] == '\0')
		return -1;

	/* An absolute path is the answer as it is. */
	if (path[0] == '/') {
		length = rtld_strlen(path);

		/* A path too long to keep. */
		if (length >= RTLD_PATH_MAX)
			return -1;
		rtld_memcpy(out, path, length + 1U);
		return 0;
	}

	/* Asks the kernel for the current directory. */
	result = syscall6(KERN_SYS_getcwd, (uintptr_t)directory,
			  sizeof(directory), 0, 0, 0, 0);
	if (raw_error(result))
		return -1;

	/* Puts the directory in front of the path. */
	if (rtld_path_join(out, RTLD_PATH_MAX, directory, path) == 0)
		return -1;
	return 0;
}

/*
 * Writes the directory part of an absolute path (what $ORIGIN means for the
 * file at the path): everything before the last slash, or "/" for a file in
 * the root.  Returns its length, or 0 when the path has no slash or is too
 * long.
 */
static size_t
path_directory(
	const char *path,
	char directory[RTLD_PATH_MAX])
{
	size_t length;
	size_t slash;
	size_t i;

	length = rtld_strlen(path);

	/* An empty path, or one too long to keep. */
	if (length == 0 || length >= RTLD_PATH_MAX)
		return 0;

	/* Finds the last slash. */
	slash = length;
	for (i = 0; i < length; i++) {
		/* Remembers the slash. */
		if (path[i] == '/')
			slash = i;
	}

	/* A path without a slash has no directory. */
	if (slash == length)
		return 0;

	/* A file in the root is in "/". */
	if (slash == 0) {
		directory[0] = '/';
		directory[1] = '\0';
		return 1;
	}

	/* Copies what is before the slash. */
	rtld_memcpy(directory, path, slash);
	directory[slash] = '\0';
	return slash;
}

/*
 * Works out the path the main program's $ORIGIN is taken from, into
 * main_path: the path the kernel gave, made absolute, with a symbolic link
 * at its end followed (up to eight in a row, as a loop is possible).  The
 * result is the path of the file the program was loaded from, which is what
 * the program's own directory means.  A link in a directory of the path
 * needs no step: the kernel resolves ".." physically.  Returns 0 with
 * main_path set, or -1 with it left empty when the path cannot be made
 * absolute.
 */
static int
resolve_main_path(
	const char *execfn)
{
	char target[RTLD_PATH_MAX];
	char directory[RTLD_PATH_MAX];
	char next[RTLD_PATH_MAX];
	intptr_t count;
	size_t length;
	unsigned depth;

	/* The absolute form of the path. */
	main_path[0] = '\0';

	/* A path that cannot be made absolute stays unresolved. */
	if (absolute_path(main_path, execfn) != 0) {
		main_path[0] = '\0';
		return -1;
	}

	/* Follows the links at the end of the path. */
	for (depth = 0; depth < 8U; depth++) {
		/* Reads the link; a file that is not one is where the path ends. */
		count = syscall6(KERN_SYS_readlinkat,
				 (uintptr_t)(intptr_t)AT_FDCWD,
				 (uintptr_t)main_path, (uintptr_t)target,
				 RTLD_PATH_MAX - 1U, 0, 0);
		if (raw_error(count) || count <= 0 ||
		    (size_t)count >= RTLD_PATH_MAX - 1U)
			break;
		target[count] = '\0';

		/* An absolute target replaces the path. */
		if (target[0] == '/') {
			rtld_memcpy(next, target, (size_t)count + 1U);
		} else {
			/* A relative target is relative to the link's directory. */
			length = path_directory(main_path, directory);

			/* A path with no directory, or a result too long to keep. */
			if (length == 0 ||
			    rtld_path_join(next, sizeof(next), directory,
					   target) == 0)
				break;
		}

		/* Takes the target as the path and looks at it in turn. */
		rtld_memcpy(main_path, next, rtld_strlen(next) + 1U);
	}

	/* Succeeded: the path of the file. */
	return 0;
}

/*
 * Makes an object for a path, with the path made absolute when it is
 * relative.  The object keeps its path to tell its own directory ($ORIGIN)
 * to the libraries it needs; a relative path would mean another directory
 * once the program changed its current one, or none at all, so the
 * directory is fixed when the file is found, as the GNU loader does.  A
 * path that cannot be made absolute is kept as it is.
 */
static struct rtld_object *
new_object_absolute(
	const char *path)
{
	char absolute[RTLD_PATH_MAX];

	/* An absolute path is the object's as it is. */
	if (path[0] == '/')
		return new_object(path);

	/* A relative path becomes the absolute one, when it can. */
	if (absolute_path(absolute, path) == 0)
		return new_object(absolute);
	return new_object(path);
}

/*
 * Starts the message of a failure.  One that ends the process is written as it
 * is built, after the loader's name.
 */
static void
load_failure_begin(
	void)
{
	/* A message for dlerror() carries no name of the loader. */
	if (!load_recoverable)
		rtld_debug("ld.so: ");
}

/* Adds text to the message of a failure; only the first failure of a load is kept. */
static void
load_failure_add(
	const char *text)
{
	/* A failure that ends the process writes as it goes. */
	if (!load_recoverable) {
		rtld_debug(text);
		return;
	}

	/* What failed first is what dlerror() reports. */
	if (load_failure_pending)
		return;

	/* Keeps as much as the message of dlerror() holds. */
	while (*text != '\0' && load_failure_length + 1U < sizeof(load_failure)) {
		load_failure[load_failure_length] = *text;
		load_failure_length++;
		text++;
	}
	load_failure[load_failure_length] = '\0';
}

/*
 * Ends the message of a failure.  While dlopen() loads, records it and returns
 * -1; else ends the process with status 127 and does not return.
 */
static int
load_failure_end(
	void)
{
	/* Nothing can go on without what failed. */
	if (!load_recoverable) {
		rtld_debug("\n");
		(void)syscall6(KERN_SYS_exit, 127, 0, 0, 0, 0, 0);

		/* Waits for the exit to take effect. */
		for (;;) {
		}
	}

	/* What is said from now on is left out. */
	load_failure_pending = 1;

	/* Reports the failure recorded. */
	return -1;
}

/* Fails the load, or the process, with a message.  Returns -1. */
static int
load_failed(
	const char *message)
{
	int status;

	load_failure_begin();
	load_failure_add(message);
	status = load_failure_end();

	/* Reports the failure. */
	return status;
}

/*
 * Fails for a dependency that cannot be loaded, naming the file and the object
 * that needed it (for a failure the user must act on, the name of the missing
 * library is what tells which one it is).  Returns -1.
 */
static int
load_failed_dependency(
	const char *message,
	const char *name,
	const struct rtld_object *requester)
{
	int status;

	load_failure_begin();
	load_failure_add(message);
	load_failure_add(" \"");
	load_failure_add(name);
	load_failure_add("\"");

	/* The object that needed it, when there is one. */
	if (requester != NULL) {
		load_failure_add(" needed by \"");
		load_failure_add(requester->path);
		load_failure_add("\"");
	}
	status = load_failure_end();

	/* Reports the failure. */
	return status;
}

/*
 * Fails for a reference that no object defines, naming the symbol, its version
 * and the object that refers to it.  Returns -1.
 */
static int
load_failed_symbol(
	const char *name,
	const char *version,
	const struct rtld_object *requester)
{
	int status;

	load_failure_begin();
	load_failure_add("undefined symbol: ");
	load_failure_add(name != NULL ? name : "(null)");

	/* The version the reference asks for, when it asks for one. */
	if (version != NULL) {
		load_failure_add("@");
		load_failure_add(version);
	}

	/* The object that refers to it. */
	if (requester != NULL) {
		load_failure_add(" needed by \"");
		load_failure_add(requester->path);
		load_failure_add("\"");
	}
	status = load_failure_end();

	/* Reports the failure. */
	return status;
}

/*
 * Reserves the address range of an object's load segments, from the page
 * of the lowest (low) to the end of the highest, as one inaccessible
 * mapping, which costs no commit, and sets the object's base from where it
 * landed.  The segments are then mapped over it; the reservation is the
 * one mapping the object records, so unloading it unmaps them all.
 */
static int
object_reserve_span(
	struct rtld_object *object,
	uintptr_t low)
{
	uintptr_t high;
	uintptr_t end;
	intptr_t mapped;
	unsigned i;
	int failed;

	/* The end of the highest load segment (validate_file_programs checked the sums). */
	high = low;
	for (i = 0; i < object->phnum; i++) {
		/* A load segment with memory. */
		if (object->phdr[i].p_type != PT_LOAD || object->phdr[i].p_memsz == 0)
			continue;

		/* Its end, rounded to a page. */
		end = page_ceil((uintptr_t)(object->phdr[i].p_vaddr + object->phdr[i].p_memsz));
		if (end > high)
			high = end;
	}

	/* The range, anywhere the kernel finds room. */
	mapped = map_call(0,
			  (size_t)(high - low),
			  PROT_NONE,
			  MAP_PRIVATE | MAP_ANONYMOUS,
			  -1,
			  0);
	failed = raw_error(mapped);
	if (failed)
		return load_failed("cannot reserve shared object address range");

	/* Refuses a place below the lowest segment's address, which no base reaches. */
	if ((uintptr_t)mapped < low) {
		/* The range is not recorded yet, so it goes here. */
		(void)syscall6(KERN_SYS_munmap, (uintptr_t)mapped, (size_t)(high - low), 0, 0, 0, 0);
		return load_failed("invalid shared object load bias");
	}

	/* The base, and the reservation as the object's one mapping. */
	object->base = (uintptr_t)mapped - low;
	remember_mapping(object, (uintptr_t)mapped, (size_t)(high - low));

	/* Succeeded: the range is reserved. */
	return 0;
}

/* Supports the map one segment operation. */
static int
map_one_segment(
	struct rtld_object *object,
	int fd,
	const Elf_Phdr *program)
{
	uintptr_t anonymous;
	size_t anonymous_size;
	uintptr_t zero_start;
	uintptr_t zero_end;
	uintptr_t file_page_end;
	intptr_t result;
	uintptr_t virtual_page;
	uintptr_t page_delta;
	uintptr_t file_bytes;
	uintptr_t memory_bytes;
	size_t file_map_size;
	size_t memory_map_size;
	uintptr_t file_offset;
	uintptr_t requested;
	int flags;
	int final_prot;
	int map_prot;
	int need_zero;
	intptr_t mapped;

	virtual_page = page_floor((uintptr_t)program->p_vaddr);
	page_delta = (uintptr_t)program->p_vaddr - virtual_page;
	file_bytes = page_delta + (uintptr_t)program->p_filesz;
	memory_bytes = page_delta + (uintptr_t)program->p_memsz;
	file_map_size =
		program->p_filesz != 0 ? (size_t)page_ceil(file_bytes) : 0;
	memory_map_size = (size_t)page_ceil(memory_bytes);
	file_offset = page_floor((uintptr_t)program->p_offset);
	requested = object->base + virtual_page;
	flags = MAP_PRIVATE | MAP_FIXED;
	final_prot = segment_prot(program->p_flags);
	map_prot = final_prot;
	need_zero = program->p_memsz > program->p_filesz;

	/* Handles the temporary writable plt condition. */
	if (temporary_writable_plt(program)) {
		final_prot = PROT_READ | PROT_WRITE;
		map_prot = final_prot;
	}

	/* Handles the zero condition. */
	if (need_zero && (map_prot & PROT_WRITE) == 0) {
		/* Handles the map prot condition. */
		if (map_prot & PROT_EXEC)
			return load_failed("executable BSS segment is unsupported");
		map_prot |= PROT_WRITE;
	}

	/* Handles the file map size condition. */
	if (file_map_size != 0) {
		mapped = map_call(requested, file_map_size, map_prot, flags, fd,
				  file_offset);

		/* Handles an operation failure. */
		if (raw_error(mapped))
			return load_failed("cannot map shared object segment");
	} else {
		mapped = map_call(requested, memory_map_size, map_prot,
				  flags | MAP_ANONYMOUS, -1, 0);

		/* Handles an operation failure. */
		if (raw_error(mapped))
			return load_failed("cannot map shared object BSS");
	}

	/* The segment lands where the span has room for it (MAP_FIXED within the reservation). */
	if ((uintptr_t)mapped != requested)
		return load_failed("cannot map shared object segment");

	/* File-backed segments may need additional anonymous BSS pages.
	 * A pure BSS segment was already mapped in full above. */
	if (file_map_size != 0 && file_map_size < memory_map_size) {
		anonymous = object->base + virtual_page + file_map_size;
		anonymous_size = memory_map_size - file_map_size;
		mapped = map_call(
		    anonymous, anonymous_size, map_prot,
		    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);

		/* Handles an operation failure. */
		if (raw_error(mapped) || (uintptr_t)mapped != anonymous)
			return load_failed("cannot map shared object zero fill");
	}

	/* Handles the zero condition. */
	if (need_zero && program->p_filesz != 0) {
		zero_start = object->base +
		       (uintptr_t)program->p_vaddr +
		       (uintptr_t)program->p_filesz;
		zero_end = object->base +
		     (uintptr_t)program->p_vaddr +
		     (uintptr_t)program->p_memsz;
		file_page_end = object->base + virtual_page + file_map_size;

		/* Handles the zero end condition. */
		if (zero_end > file_page_end)
			zero_end = file_page_end;

		/* Handles the zero end condition. */
		if (zero_end > zero_start) {
			rtld_memset((void *)zero_start, 0,
				    zero_end - zero_start);
		}
	}

	/* Handles the map prot condition. */
	if (map_prot != final_prot) {
		result = syscall6(KERN_SYS_mprotect, object->base + virtual_page,
	     memory_map_size, (uintptr_t)final_prot, 0, 0, 0);

		/* Handles an operation failure. */
		if (raw_error(result))
			return load_failed("cannot protect shared object segment");
	}

	/* Succeeded: the segment is mapped. */
	return 0;
}

/* Supports the segment prot operation. */
static int
segment_prot(
	uint32_t flags)
{
	int prot;

	prot = 0;
#if !defined(HAL_ARCH_SPARCV9)

	/* Checks the active flags. */
	if ((flags & (PF_W | PF_X)) == (PF_W | PF_X))
		rtld_fatal("writable executable segment");
#endif

	/* Checks the active flags. */
	if (flags & PF_R)
		prot |= PROT_READ;

	/* Checks the active flags. */
	if (flags & PF_W)
		prot |= PROT_WRITE;

	/* Checks the active flags. */
	if (flags & PF_X)
		prot |= PROT_EXEC;

	/* Returns the computed result. */
	return prot;
}

/* Supports the remember mapping operation. */
static void
remember_mapping(
	struct rtld_object *object,
	uintptr_t start,
	size_t size)
{
	/* Checks the current object. */
	if (object->mapping_count == object->mapping_capacity)
		rtld_fatal("too many object mappings");
	object->mapping_start[object->mapping_count] = start;
	object->mapping_size[object->mapping_count++] = size;
}

/* Supports the parse dynamic operation. */
static int
parse_dynamic(
	struct rtld_object *object)
{
	Elf_Dyn *dynamic;
	size_t hash_words;
	uint32_t symbol;
	size_t chain_index;
	uint32_t *header;
	size_t bloom_bytes, bucket_bytes, chain_capacity, chain_bytes;
	unsigned bucket_index;
	uint32_t gnu_symbol_count;
	size_t i;
	size_t relsz, relasz, relent;
	size_t relaent, syment;
	size_t init_array_size, fini_array_size;
	size_t preinit_array_size;
	uintptr_t strtab_value, symtab_value, hash_value;
	uintptr_t gnu_hash_value;
	uintptr_t versym_value, verdef_value, verneed_value;
	uintptr_t rpath_offset, runpath_offset;
	uintptr_t rel_value, rela_value, jmprel_value;
	uintptr_t offset;
	uintptr_t address;
	int status;

	relsz = 0;
	relasz = 0;
	relent = sizeof(Elf_Rel);
	relaent = sizeof(Elf_Rela);
	syment = sizeof(Elf_Sym);
	init_array_size = 0;
	fini_array_size = 0;
	preinit_array_size = 0;
	strtab_value = 0;
	symtab_value = 0;
	hash_value = 0;
	gnu_hash_value = 0;
	versym_value = 0;
	verdef_value = 0;
	verneed_value = 0;
	rpath_offset = UINTPTR_MAX;
	runpath_offset = UINTPTR_MAX;
	rel_value = 0;
	rela_value = 0;
	jmprel_value = 0;

	/* Process each element required by the operation. */
	for (i = 0; i < object->phnum; i++) {
		/* Checks the current object. */
		if (object->phdr[i].p_type == PT_DYNAMIC) {
			/* Handles the dynamic availability. */
			if (object->dynamic != NULL ||
			    object->phdr[i].p_memsz < sizeof(Elf_Dyn))
				return load_failed("invalid dynamic segment");
			object->dynamic = (Elf_Dyn *)object_pointer(
			    object, object->phdr[i].p_vaddr,
			    (size_t)object->phdr[i].p_memsz, PF_R);
			object->dynamic_count =
			    (size_t)object->phdr[i].p_memsz / sizeof(Elf_Dyn);
			if (object->dynamic == NULL)
				return -1;
		}
	}

	/* Handles the dynamic availability. */
	if (object->dynamic == NULL)
		return load_failed("missing dynamic segment");

	/* Room for every dependency, counted before the entries are read. */
	status = object_reserve_needed(object);
	if (status != 0)
		return -1;

	/* Process each remaining element. */
	for (i = 0; i < object->dynamic_count; i++) {
		dynamic = &object->dynamic[i];

		/* Handles the dynamic condition. */
		if (dynamic->d_tag == DT_NULL)
			break;

		/* Dispatch the selected operation case. */
		switch ((int)dynamic->d_tag) {
		case DT_NEEDED:
			/* object_reserve_needed made room for each. */
			object->needed_offset[object->needed_count++] =
			    (uint32_t)dynamic->d_un.d_val;
			break;
		case DT_HASH:
			hash_value = (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_GNU_HASH:
			gnu_hash_value = (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_STRTAB:
			strtab_value = (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_STRSZ:
			object->strsz = (size_t)dynamic->d_un.d_val;
			break;
		case DT_SYMTAB:
			symtab_value = (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_SYMENT:
			syment = (size_t)dynamic->d_un.d_val;
			break;
		case DT_VERSYM:
			versym_value = (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_VERDEF:
			verdef_value = (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_VERDEFNUM:
			/* Handles the dynamic condition. */
			if (dynamic->d_un.d_val > UINT32_MAX) {
				return load_failed("too many symbol version definitions");
			}
			object->verdef_count = (uint32_t)dynamic->d_un.d_val;
			break;
		case DT_VERNEED:
			verneed_value = (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_VERNEEDNUM:
			/* Handles the dynamic condition. */
			if (dynamic->d_un.d_val > UINT32_MAX) {
				return load_failed("too many symbol version requirements");
			}
			object->verneed_count = (uint32_t)dynamic->d_un.d_val;
			break;
		case DT_REL:
			rel_value = (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_RELSZ:
			relsz = (size_t)dynamic->d_un.d_val;
			break;
		case DT_RELENT:
			relent = (size_t)dynamic->d_un.d_val;
			break;
		case DT_RELA:
			rela_value = (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_RELASZ:
			relasz = (size_t)dynamic->d_un.d_val;
			break;
		case DT_RELAENT:
			relaent = (size_t)dynamic->d_un.d_val;
			break;
		case DT_JMPREL:
			jmprel_value = (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_PLTRELSZ:
			object->jmprel_size = (size_t)dynamic->d_un.d_val;
			break;
		case DT_PLTREL:
			object->pltrel = (int)dynamic->d_un.d_val;
			break;
		case DT_INIT:
			object->init =
			    object->base + (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_FINI:
			object->fini =
			    object->base + (uintptr_t)dynamic->d_un.d_ptr;
			break;
		case DT_INIT_ARRAY:
			object->init_array =
			    (uintptr_t *)(object->base +
					  (uintptr_t)dynamic->d_un.d_ptr);
			break;
		case DT_INIT_ARRAYSZ:
			init_array_size = (size_t)dynamic->d_un.d_val;
			break;
		case DT_FINI_ARRAY:
			object->fini_array =
			    (uintptr_t *)(object->base +
					  (uintptr_t)dynamic->d_un.d_ptr);
			break;
		case DT_FINI_ARRAYSZ:
			fini_array_size = (size_t)dynamic->d_un.d_val;
			break;
		case DT_PREINIT_ARRAY:
			object->preinit_array =
			    (uintptr_t *)(object->base +
					  (uintptr_t)dynamic->d_un.d_ptr);
			break;
		case DT_PREINIT_ARRAYSZ:
			preinit_array_size = (size_t)dynamic->d_un.d_val;
			break;
		case DT_RPATH:
			rpath_offset = (uintptr_t)dynamic->d_un.d_val;
			break;
		case DT_RUNPATH:
			runpath_offset = (uintptr_t)dynamic->d_un.d_val;
			break;
		case DT_FLAGS_1:
			/*
			 * An object linked with -z nodelete may leave code that
			 * runs after its last dlclose(): a destructor of a thread's
			 * data, or one registered with atexit().
			 */
			if (((uint32_t)dynamic->d_un.d_val & DF_1_NODELETE) != 0)
				object->permanent = 1;
			break;
		case DT_TEXTREL:
			return load_failed("unsupported dynamic feature");
		default:
			break;
		}
	}

	/* Checks the current index. */
	if (i == object->dynamic_count || object->strsz == 0 ||
	    strtab_value == 0 || symtab_value == 0 ||
	    (hash_value == 0 && gnu_hash_value == 0) ||
	    syment != sizeof(Elf_Sym) || relent != sizeof(Elf_Rel) ||
	    relaent != sizeof(Elf_Rela) || relsz % sizeof(Elf_Rel) != 0 ||
	    relasz % sizeof(Elf_Rela) != 0 ||
	    init_array_size % sizeof(uintptr_t) != 0 ||
	    fini_array_size % sizeof(uintptr_t) != 0 ||
	    preinit_array_size % sizeof(uintptr_t) != 0)
		return load_failed("malformed dynamic table");
	object->strtab = (const char *)object_pointer(
	    object, (Elf_Addr)strtab_value, object->strsz, PF_R);
	object->symtab = (Elf_Sym *)object_pointer(
	    object, (Elf_Addr)symtab_value, sizeof(Elf_Sym), PF_R);
	if (load_failure_pending)
		return -1;

	/* Handles the hash value condition. */
	if (hash_value != 0) {
		object->hash = (uint32_t *)object_pointer(
		    object, (Elf_Addr)hash_value, 2U * sizeof(uint32_t), PF_R);
		if (object->hash == NULL)
			return -1;

		/* Checks the current object. */
		if (object->hash[0] == 0 || object->hash[1] == 0)
			return load_failed("invalid SysV hash");
		hash_words = 2U;

		/* Checks the current object. */
		if ((size_t)object->hash[0] > SIZE_MAX - hash_words)
			return load_failed("invalid SysV hash size");
		hash_words += object->hash[0];

		/* Checks the current object. */
		if ((size_t)object->hash[1] > SIZE_MAX - hash_words ||
		    sizeof(uint32_t) >
			SIZE_MAX / (hash_words + object->hash[1]))
			return load_failed("invalid SysV hash size");
		hash_words += object->hash[1];
		object->symbol_count = object->hash[1];
		address = object_pointer(object, (Elf_Addr)hash_value,
					 hash_words * sizeof(uint32_t), PF_R);
		if (address == 0)
			return -1;
	}

	/* Handles the gnu hash value condition. */
	if (gnu_hash_value != 0) {
		header =
		    (uint32_t *)object_pointer(object, (Elf_Addr)gnu_hash_value,
					       4U * sizeof(uint32_t), PF_R);
		if (header == NULL)
			return -1;
		object->gnu_bucket_count = header[0];
		object->gnu_symbol_offset = header[1];
		object->gnu_bloom_count = header[2];
		object->gnu_bloom_shift = header[3];

		/* Checks the current object. */
		if (object->gnu_bucket_count == 0 ||
		    object->gnu_bloom_count == 0 ||
		    (object->gnu_bloom_count &
		     (object->gnu_bloom_count - 1U)) != 0 ||
		    object->gnu_bloom_shift >= sizeof(Elf_Addr) * 8U ||
		    sizeof(Elf_Addr) > SIZE_MAX / object->gnu_bloom_count ||
		    sizeof(uint32_t) > SIZE_MAX / object->gnu_bucket_count)
			return load_failed("invalid GNU hash header");
		bloom_bytes =
		    (size_t)object->gnu_bloom_count * sizeof(Elf_Addr);
		bucket_bytes =
		    (size_t)object->gnu_bucket_count * sizeof(uint32_t);

		/* Handles the gnu hash value condition. */
		if (gnu_hash_value > UINTPTR_MAX - 4U * sizeof(uint32_t))
			return load_failed("GNU hash address overflow");
		offset = gnu_hash_value + 4U * sizeof(uint32_t);
		object->gnu_bloom = (Elf_Addr *)object_pointer(
		    object, (Elf_Addr)offset, bloom_bytes, PF_R);
		if (object->gnu_bloom == NULL)
			return -1;

		/* Checks the current offset. */
		if (offset > UINTPTR_MAX - bloom_bytes)
			return load_failed("GNU hash address overflow");
		offset += bloom_bytes;
		object->gnu_bucket = (uint32_t *)object_pointer(
		    object, (Elf_Addr)offset, bucket_bytes, PF_R);
		if (object->gnu_bucket == NULL)
			return -1;

		/* Checks the current offset. */
		if (offset > UINTPTR_MAX - bucket_bytes)
			return load_failed("GNU hash address overflow");
		offset += bucket_bytes;
		chain_bytes = object_readable_bytes(object, (Elf_Addr)offset);
		chain_capacity = chain_bytes / sizeof(uint32_t);

		/* Handles the chain capacity condition. */
		if (chain_capacity != 0) {
			object->gnu_chain = (uint32_t *)object_pointer(
			    object, (Elf_Addr)offset, sizeof(uint32_t), PF_R);
			if (object->gnu_chain == NULL)
				return -1;
		}

		/* Process each remaining element. */
		gnu_symbol_count = object->gnu_symbol_offset;
		for (bucket_index = 0; bucket_index < object->gnu_bucket_count;
		     bucket_index++) {
			symbol = object->gnu_bucket[bucket_index];

			/* Handles the symbol condition. */
			if (symbol == 0)
				continue;

			/* Handles the symbol condition. */
			if (symbol < object->gnu_symbol_offset)
				return load_failed("invalid GNU hash bucket");
			chain_index =
			    (size_t)symbol - object->gnu_symbol_offset;

			/* Continue until the operation reaches a terminal state. */
			for (;;) {
				/* Handles the chain index condition. */
				if (chain_index >= chain_capacity) {
					return load_failed("unterminated GNU hash chain");
				}

				/* Checks the current object. */
				if ((object->gnu_chain[chain_index] & 1U) != 0)
					break;

				/* Handles the symbol condition. */
				if (symbol == UINT32_MAX) {
					return load_failed("unterminated GNU hash chain");
				}
				symbol++;
				chain_index++;
			}

			/* Handles the symbol condition. */
			if (symbol == UINT32_MAX)
				return load_failed("GNU hash symbol count overflow");

			/* Handles the symbol condition. */
			if (symbol + 1U > gnu_symbol_count)
				gnu_symbol_count = symbol + 1U;
		}

		/* Handles the hash availability. */
		if (object->hash != NULL) {
			/* Checks the current object. */
			if (object->gnu_symbol_offset > object->symbol_count ||
			    gnu_symbol_count > object->symbol_count)
				return load_failed("GNU and SysV hash disagree");
		} else {
			/* Handles the gnu symbol count condition. */
			if (gnu_symbol_count == 0)
				return load_failed("empty GNU symbol table");
			object->symbol_count = gnu_symbol_count;
		}
		chain_capacity =
		    (size_t)object->symbol_count - object->gnu_symbol_offset;

		/* Handles the chain capacity condition. */
		if (chain_capacity > SIZE_MAX / sizeof(uint32_t))
			return load_failed("invalid GNU hash chain size");

		/* Handles the chain capacity condition. */
		if (chain_capacity != 0) {
			address = object_pointer(object, (Elf_Addr)offset,
						 chain_capacity * sizeof(uint32_t),
						 PF_R);
			if (address == 0)
				return -1;
		}
	}

	/* Checks the current object. */
	if (object->symbol_count == 0 ||
	    sizeof(Elf_Sym) > SIZE_MAX / object->symbol_count)
		return load_failed("invalid dynamic symbol count");
	address = object_pointer(object, (Elf_Addr)symtab_value,
				 (size_t)object->symbol_count * sizeof(Elf_Sym),
				 PF_R);
	if (address == 0)
		return -1;

	/* Handles the verdef value condition. */
	if ((verdef_value == 0) != (object->verdef_count == 0) ||
	    (verneed_value == 0) != (object->verneed_count == 0) ||
	    ((verdef_value != 0 || verneed_value != 0) && versym_value == 0))
		return load_failed("incomplete symbol version tables");

	/* Handles the versym value condition. */
	if (versym_value != 0) {
		/* Handles the sizeof condition. */
		if (sizeof(Elf_Versym) > SIZE_MAX / object->symbol_count)
			return load_failed("invalid symbol version table size");
		object->versym = (Elf_Versym *)object_pointer(
		    object, (Elf_Addr)versym_value,
		    (size_t)object->symbol_count * sizeof(Elf_Versym), PF_R);
		if (object->versym == NULL)
			return -1;
	}

	/* Handles the verdef value condition. */
	if (verdef_value != 0) {
		object->verdef_value = (Elf_Addr)verdef_value;
		status = validate_verdef(object);
		if (status != 0)
			return -1;
	}

	/* Handles the verneed value condition. */
	if (verneed_value != 0) {
		object->verneed_value = (Elf_Addr)verneed_value;
		status = validate_verneed(object);
		if (status != 0)
			return -1;
	}

	/* Handles the rel value condition. */
	if (rel_value != 0) {
		object->rel = (Elf_Rel *)object_pointer(
		    object, (Elf_Addr)rel_value, relsz, PF_R);
		if (load_failure_pending)
			return -1;
		object->rel_count = relsz / sizeof(Elf_Rel);
	}

	/* Handles the rela value condition. */
	if (rela_value != 0) {
		object->rela = (Elf_Rela *)object_pointer(
		    object, (Elf_Addr)rela_value, relasz, PF_R);
		if (load_failure_pending)
			return -1;
		object->rela_count = relasz / sizeof(Elf_Rela);
	}

	/* Handles the jmprel value condition. */
	if (jmprel_value != 0) {
		object->jmprel = (void *)object_pointer(
		    object, (Elf_Addr)jmprel_value, object->jmprel_size, PF_R);
		if (object->jmprel == NULL)
			return -1;

		/* Checks the current object. */
		if ((object->pltrel == DT_REL &&
		     object->jmprel_size % sizeof(Elf_Rel) != 0) ||
		    (object->pltrel == DT_RELA &&
		     object->jmprel_size % sizeof(Elf_Rela) != 0) ||
		    (object->pltrel != DT_REL && object->pltrel != DT_RELA))
			return load_failed("invalid PLT relocations");
	}
	object->init_count = init_array_size / sizeof(uintptr_t);
	object->fini_count = fini_array_size / sizeof(uintptr_t);
	object->preinit_count = preinit_array_size / sizeof(uintptr_t);

	/* Handles the init array availability. */
	if (object->init_array != NULL) {
		address = object_pointer(
		    object,
		    (Elf_Addr)((uintptr_t)object->init_array - object->base),
		    init_array_size, PF_R);
		if (address == 0)
			return -1;
	}

	/* Handles the fini array availability. */
	if (object->fini_array != NULL) {
		address = object_pointer(
		    object,
		    (Elf_Addr)((uintptr_t)object->fini_array - object->base),
		    fini_array_size, PF_R);
		if (address == 0)
			return -1;
	}

	/* Handles the preinit array availability. */
	if (object->preinit_array != NULL) {
		address = object_pointer(
		    object,
		    (Elf_Addr)((uintptr_t)object->preinit_array - object->base),
		    preinit_array_size, PF_R);
		if (address == 0)
			return -1;
	}

	/* Process each remaining element. */
	for (i = 0; i < object->needed_count; i++) {
		offset = object->needed_offset[i];

		/* Handles a failed bounded string operation. */
		if (offset >= object->strsz ||
		    !bounded_string(object->strtab + offset,
				    object->strsz - offset, NULL))
			return load_failed("invalid dependency name");
	}

	/* Handles the rpath offset condition. */
	if (rpath_offset != UINTPTR_MAX) {
		/* Handles a failed bounded string operation. */
		if (rpath_offset >= object->strsz ||
		    !bounded_string(object->strtab + rpath_offset,
				    object->strsz - rpath_offset, NULL))
			return load_failed("invalid RPATH");
		object->rpath = object->strtab + rpath_offset;
	}

	/* Handles the runpath offset condition. */
	if (runpath_offset != UINTPTR_MAX) {
		/* Handles a failed bounded string operation. */
		if (runpath_offset >= object->strsz ||
		    !bounded_string(object->strtab + runpath_offset,
				    object->strsz - runpath_offset, NULL))
			return load_failed("invalid RUNPATH");
		object->runpath = object->strtab + runpath_offset;
	}
	status = register_tls_module(object);
	if (status != 0)
		return -1;

	/* Succeeded: the object's tables are found. */
	return 0;
}

/* Supports the object pointer operation. */
static uintptr_t
object_pointer(
	const struct rtld_object *object,
	Elf_Addr value,
	size_t size,
	uint32_t required)
{
	uintptr_t address;

	/* Handles the uintptr t condition. */
	if ((uintptr_t)value > UINTPTR_MAX - object->base) {
		(void)load_failed("dynamic pointer overflow");
		return 0;
	}
	address = object->base + (uintptr_t)value;

	/* Handles a failed object contains operation. */
	if (!object_contains(object, address, size, required)) {
		(void)load_failed("dynamic pointer outside object");
		return 0;
	}

	/* Returns the computed result. */
	return address;
}

/* Supports the object contains operation. */
static int
object_contains(
	const struct rtld_object *object,
	uintptr_t address,
	size_t size,
	uint32_t required)
{
	uintptr_t start, end;
	unsigned i;

	/* Handles the object availability. */
	if (object == NULL || size == 0 || address > UINTPTR_MAX - size)
		return 0;

	/* Process each element required by the operation. */
	for (i = 0; i < object->phnum; i++) {
		/* Checks the current object. */
		if (object->phdr[i].p_type != PT_LOAD ||
		    (object->phdr[i].p_flags & required) != required)
			continue;
		start = object->base + (uintptr_t)object->phdr[i].p_vaddr;

		/* Handles the uintptr t condition. */
		if ((uintptr_t)object->phdr[i].p_memsz > UINTPTR_MAX - start)
			continue;
		end = start + (uintptr_t)object->phdr[i].p_memsz;

		/* Handles the address condition. */
		if (address >= start && address + size <= end)
			return 1;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Reports whether a relocation may write the bytes at address.  Targets
 * come in address order, so the writable segment the last one fell in
 * answers nearly every check without the search over the headers.
 */
static int
relocation_target_writable(
	struct rtld_object *object,
	uintptr_t address,
	size_t size)
{
	uintptr_t start, end;
	unsigned i;

	/* Handles the address condition. */
	if (address > UINTPTR_MAX - size)
		return 0;

	/* Handles the address inside the last segment. */
	if (address >= object->relocation_window_start &&
	    address + size <= object->relocation_window_end)
		return 1;

	/* Process each element required by the operation. */
	for (i = 0; i < object->phnum; i++) {
		/* Checks the current object. */
		if (object->phdr[i].p_type != PT_LOAD ||
		    (object->phdr[i].p_flags & PF_W) == 0)
			continue;
		start = object->base + (uintptr_t)object->phdr[i].p_vaddr;

		/* Handles the uintptr t condition. */
		if ((uintptr_t)object->phdr[i].p_memsz > UINTPTR_MAX - start)
			continue;
		end = start + (uintptr_t)object->phdr[i].p_memsz;

		/* Handles the address condition. */
		if (address >= start && address + size <= end) {
			object->relocation_window_start = start;
			object->relocation_window_end = end;
			return 1;
		}
	}

	/* Reports that no result is available. */
	return 0;
}

/* Supports the object readable bytes operation. */
static size_t
object_readable_bytes(
	const struct rtld_object *object,
	Elf_Addr value)
{
	Elf_Addr start, end;
	unsigned i;

	/* Process each element required by the operation. */
	for (i = 0; i < object->phnum; i++) {
		/* Checks the current object. */
		if (object->phdr[i].p_type != PT_LOAD ||
		    (object->phdr[i].p_flags & PF_R) == 0)
			continue;
		start = object->phdr[i].p_vaddr;

		/* Handles the uint64 t condition. */
		if ((uint64_t)object->phdr[i].p_memsz >
		    (uint64_t)(~(Elf_Addr)0 - start))
			continue;
		end = start + (Elf_Addr)object->phdr[i].p_memsz;

		/* Validates the current value. */
		if (value >= start && value < end)
			return (size_t)(end - value);
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the validate verdef operation. */
static int
validate_verdef(
	struct rtld_object *object)
{
	Elf_Verdaux *name;
	Elf_Verdef *definition;
	Elf_Addr auxiliary;
	uint16_t item;
	Elf_Addr cursor;
	uint32_t record;
	const char *string;

	cursor = object->verdef_value;

	/* Process each remaining element. */
	for (record = 0; record < object->verdef_count; record++) {
		definition = (Elf_Verdef *)object_pointer(
		    object, cursor, sizeof(*definition), PF_R);
		if (definition == NULL)
			return -1;

		/* Handles the definition condition. */
		if (definition->vd_version != VER_DEF_CURRENT ||
		    definition->vd_ndx == VER_NDX_LOCAL ||
		    (definition->vd_ndx & VER_NDX_HIDDEN) != 0 ||
		    ((definition->vd_ndx == VER_NDX_GLOBAL) !=
		     ((definition->vd_flags & VER_FLG_BASE) != 0)) ||
		    definition->vd_cnt == 0 || definition->vd_aux == 0)
			return load_failed("invalid symbol version definition");

		/* Process each element required by the operation. */
		auxiliary = version_offset(cursor, definition->vd_aux);
		if (load_failure_pending)
			return -1;
		for (item = 0; item < definition->vd_cnt; item++) {
			name = (Elf_Verdaux *)object_pointer(
			    object, auxiliary, sizeof(*name), PF_R);
			if (name == NULL)
				return -1;
			string = dynamic_string(object, name->vda_name);
			if (string == NULL)
				return -1;

			/* Handles the item condition. */
			if (item + 1U < definition->vd_cnt) {
				/* Validates the current name. */
				if (name->vda_next == 0) {
					return load_failed("truncated symbol version "
						   "definition");
				}
				auxiliary =
				    version_offset(auxiliary, name->vda_next);
				if (load_failure_pending)
					return -1;
			}
		}

		/* Handles the record condition. */
		if (record + 1U < object->verdef_count) {
			/* Handles the definition condition. */
			if (definition->vd_next == 0) {
				return load_failed("truncated symbol version definitions");
			}
			cursor = version_offset(cursor, definition->vd_next);
			if (load_failure_pending)
				return -1;
		} else if (definition->vd_next != 0) {
			return load_failed("extra symbol version definitions");
		}
	}

	/* Succeeded: the definitions check. */
	return 0;
}

/* Supports the version offset operation. */
static Elf_Addr
version_offset(
	Elf_Addr value,
	uint32_t offset)
{
	/* Handles the Elf Addr condition. */
	if ((Elf_Addr)offset > (Elf_Addr) ~(Elf_Addr)0 - value) {
		(void)load_failed("symbol version table overflow");
		return 0;
	}

	/* Returns the computed result. */
	return value + (Elf_Addr)offset;
}

/* Supports the dynamic string operation. */
static const char *
dynamic_string(
	struct rtld_object *object,
	uint32_t offset)
{
	/* Handles a failed bounded string operation. */
	if (offset >= object->strsz ||
	    !bounded_string(object->strtab + offset, object->strsz - offset,
			    NULL)) {
		(void)load_failed("invalid version string");
		return NULL;
	}

	/* Returns the computed result. */
	return object->strtab + offset;
}

/* Supports the bounded string operation. */
static int
bounded_string(
	const char *string,
	size_t capacity,
	size_t *length_out)
{
	size_t length;

	/* Process each remaining element. */
	for (length = 0; length < capacity; length++) {
		/* Handles the string condition. */
		if (string[length] == '\0') {
			/* Handles the length out availability. */
			if (length_out != NULL)
				*length_out = length;
			/* Reports operation failure. */
			return 1;
		}
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the validate verneed operation. */
static int
validate_verneed(
	struct rtld_object *object)
{
	Elf_Vernaux *name;
	Elf_Verneed *need;
	Elf_Addr auxiliary;
	uint16_t item;
	Elf_Addr cursor;
	uint32_t record;
	const char *string;

	cursor = object->verneed_value;

	/* Process each remaining element. */
	for (record = 0; record < object->verneed_count; record++) {
		need = (Elf_Verneed *)object_pointer(
		    object, cursor, sizeof(*need), PF_R);
		if (need == NULL)
			return -1;

		/* Handles the need condition. */
		if (need->vn_version != VER_NEED_CURRENT || need->vn_cnt == 0 ||
		    need->vn_aux == 0)
			return load_failed("invalid symbol version requirement");
		string = dynamic_string(object, need->vn_file);
		if (string == NULL)
			return -1;

		/* Process each element required by the operation. */
		auxiliary = version_offset(cursor, need->vn_aux);
		if (load_failure_pending)
			return -1;
		for (item = 0; item < need->vn_cnt; item++) {
			name = (Elf_Vernaux *)object_pointer(
			    object, auxiliary, sizeof(*name), PF_R);
			if (name == NULL)
				return -1;

			/* Validates the current name. */
			if ((name->vna_other & VER_NDX_MASK) <= VER_NDX_GLOBAL) {
				return load_failed("invalid required symbol version index");
			}
			string = dynamic_string(object, name->vna_name);
			if (string == NULL)
				return -1;

			/* Handles the item condition. */
			if (item + 1U < need->vn_cnt) {
				/* Validates the current name. */
				if (name->vna_next == 0) {
					return load_failed("truncated symbol version "
						   "requirement");
				}
				auxiliary =
				    version_offset(auxiliary, name->vna_next);
				if (load_failure_pending)
					return -1;
			}
		}

		/* Handles the record condition. */
		if (record + 1U < object->verneed_count) {
			/* Handles the need condition. */
			if (need->vn_next == 0) {
				return load_failed("truncated symbol version requirements");
			}
			cursor = version_offset(cursor, need->vn_next);
			if (load_failure_pending)
				return -1;
		} else if (need->vn_next != 0) {
			return load_failed("extra symbol version requirements");
		}
	}

	/* Succeeded: the requirements check. */
	return 0;
}

/* Supports the register tls module operation. */
static int
register_tls_module(
	struct rtld_object *object)
{
	struct rtld_tls_module *module;
	size_t alignment;
	uintptr_t id;
	uintptr_t image;
	unsigned i;

	/* Process each element required by the operation. */
	for (i = 0; i < object->phnum; i++) {
		/* Checks the current object. */
		if (object->phdr[i].p_type == PT_TLS) {
			alignment = (size_t)object->phdr[i].p_align;

			/* Checks the current object. */
			if (object->tls_module_id != 0 ||
			    object->phdr[i].p_filesz >
				object->phdr[i].p_memsz ||
			    object->phdr[i].p_memsz == 0)
				return load_failed("invalid TLS segment");

			/* Handles the alignment condition. */
			if (alignment == 0)
				alignment = 1;

			/* Handles the alignment condition. */
			if ((alignment & (alignment - 1U)) != 0 ||
			    alignment > RTLD_PAGE_SIZE ||
			    object->phdr[i].p_memsz > KERN_TLS_MEMORY_MAX)
				return load_failed("unsupported TLS alignment or size");

			/* The initialized part of its block, when it has one. */
			image = 0;
			if (object->phdr[i].p_filesz != 0) {
				image = object_pointer(object, object->phdr[i].p_vaddr,
						       (size_t)object->phdr[i].p_filesz, PF_R);
				if (image == 0)
					return -1;
			}

			/* A free id, or the next one (WS140). */
			id = tls_module_new_id();
			if (id == 0)
				return -1;
			object->tls_module_id = id;
			module = tls_module_at(id);
			rtld_memset(module, 0, sizeof(*module));
			module->id = object->tls_module_id;
			module->file_size = (size_t)object->phdr[i].p_filesz;
			module->memory_size = (size_t)object->phdr[i].p_memsz;
			module->alignment = alignment;
			module->address_offset = (size_t)(object->phdr[i].p_vaddr &
							  (Elf_Addr)(alignment - 1U));
			module->owner = object;

			module->init_image = (const void *)image;

			/*
			 * Marks it active after it is written, then counts a
			 * new id, so that __tls_get_addr, which reads the
			 * count and then the flag, never sees half a module.
			 */
			__atomic_store_n(&module->active, 1U, __ATOMIC_RELEASE);
			if (id > tls_module_count)
				__atomic_store_n(&tls_module_count, id, __ATOMIC_RELEASE);

			tls_generation++;
		}
	}

	/* Succeeded: the module is registered, when there is one. */
	return 0;
}

/*
 * Loads the dependencies of every object that does not have them yet.
 *
 * The objects are taken in the order of their slots, and each one a load maps
 * takes a slot after those the load mapped before it, so one pass reaches the
 * dependencies it brings in as well.  A symbol is searched for in the same
 * order, for which the ELF gABI asks that the libraries an object names come
 * before the ones those name in turn (breadth first).
 */
static int
load_dependencies(
	void)
{
	struct rtld_object *object;
	unsigned index;
	unsigned i;

	/* Takes each object once, those added by the loop included. */
	for (index = 0; index < object_count; index++) {
		object = object_at(index);
		if (!object->active || object->needed_loaded)
			continue;

		/* Maps or finds each library it names, in the order it names them. */
		object->needed_loaded = 1;
		for (i = 0; i < object->needed_count; i++) {
			object->needed[i] = load_object(object->strtab + object->needed_offset[i], object);
			if (object->needed[i] == NULL)
				return -1;
		}
	}

	/* Succeeded: every object has what it names. */
	return 0;
}

/* Supports the relocate object operation. */
static int
relocate_object(
	struct rtld_object *object)
{
	Elf_Rel *rel;
	Elf_Rela *rela;
	size_t i;
	uint32_t type;
	uintptr_t start;
	uintptr_t end;
	uintptr_t address;
	intptr_t result;
	int status;

	/* Checks the current object. */
	if (object->relocated)
		return 0;

	/* Checks the current object. */
	if (object->relocating)
		return 0;

	/* Process each remaining element. */
	object->relocating = 1;
	for (i = 0; i < object->needed_count; i++) {
		status = relocate_object(object->needed[i]);
		if (status != 0)
			return -1;
	}

	/* Process each remaining element. */
	for (i = 0; i < object->rel_count; i++) {
		type = ELF_R_TYPE(object->rel[i].r_info);

		/* Checks the current object. */
		if (object->relative_done && type == RTLD_RELATIVE)
			continue;
		status = apply_value(object, (uintptr_t)object->rel[i].r_offset, type,
				     ELF_R_SYM(object->rel[i].r_info), 0, 0);
		if (status != 0)
			return -1;
	}

	/* Process each remaining element. */
	for (i = 0; i < object->rela_count; i++) {
		type = ELF_R_TYPE(object->rela[i].r_info);

		/* Checks the current object. */
		if (object->relative_done && type == RTLD_RELATIVE)
			continue;
		status = apply_value(object, (uintptr_t)object->rela[i].r_offset, type,
				     ELF_R_SYM(object->rela[i].r_info),
				     (uintptr_t)object->rela[i].r_addend, 1);
		if (status != 0)
			return -1;
	}

	/* Handles the jmprel availability. */
	if (object->jmprel != NULL && object->pltrel == DT_REL) {
		/* Process each remaining element. */
		rel = object->jmprel;
		for (i = 0; i < object->jmprel_size / sizeof(*rel); i++) {
			status = apply_value(object, (uintptr_t)rel[i].r_offset,
					     ELF_R_TYPE(rel[i].r_info),
					     ELF_R_SYM(rel[i].r_info), 0, 0);
			if (status != 0)
				return -1;
		}
	} else if (object->jmprel != NULL && object->pltrel == DT_RELA) {
		/* Process each remaining element. */
		rela = object->jmprel;
		for (i = 0; i < object->jmprel_size / sizeof(*rela); i++) {
			status = apply_value(object, (uintptr_t)rela[i].r_offset,
					     ELF_R_TYPE(rela[i].r_info),
					     ELF_R_SYM(rela[i].r_info),
					     (uintptr_t)rela[i].r_addend, 1);
			if (status != 0)
				return -1;
		}
	}
#if defined(HAL_ARCH_SPARCV9)

	/*
 * SPARC PLT instructions are writable only while JMP_SLOT is applied.
	 */
	/* Process each element required by the operation. */
	for (i = 0; i < object->phnum; i++) {
		/* Handles a failed temporary writable plt operation. */
		if (!temporary_writable_plt(&object->phdr[i]))
			continue;
		start = object->base + (uintptr_t)object->phdr[i].p_vaddr;
		result = syscall6(KERN_SYS_mprotect, start, RTLD_PAGE_SIZE,
				  PROT_READ | PROT_EXEC, 0, 0, 0);

		/* Handles an operation failure. */
		if (raw_error(result))
			return load_failed("cannot seal SPARC PLT");
	}
#endif

	/* Process each element required by the operation. */
	for (i = 0; i < object->phnum; i++) {
		/* Checks the current object. */
		if (object->phdr[i].p_type != PT_GNU_RELRO ||
		    object->phdr[i].p_memsz == 0)
			continue;

		/* Checks the current object. */
		if (object->phdr[i].p_vaddr >
		    (Elf_Addr)UINTPTR_MAX - object->phdr[i].p_memsz)
			return load_failed("invalid GNU_RELRO range");
		address = object_pointer(object, object->phdr[i].p_vaddr,
					 (size_t)object->phdr[i].p_memsz, PF_R);
		if (address == 0)
			return -1;
		start = page_floor(object->base +
				   (uintptr_t)object->phdr[i].p_vaddr);
		end = page_ceil(object->base +
				(uintptr_t)object->phdr[i].p_vaddr +
				(uintptr_t)object->phdr[i].p_memsz);
		result = syscall6(KERN_SYS_mprotect, start, end - start,
				  PROT_READ, 0, 0, 0);

		/* Handles an operation failure. */
		if (raw_error(result)) {
			load_failure_begin();
			load_failure_add("cannot protect GNU_RELRO of \"");
			load_failure_add(object->path);
			load_failure_add("\"");

			/* Says why, for the errors the call gives. */
			if (result == -3)
				load_failure_add(" (EINVAL)");
			else if (result == -4)
				load_failure_add(" (ENOMEM)");
			else if (result == -25)
				load_failure_add(" (EACCES)");
			status = load_failure_end();
			return status;
		}
	}
	object->relocating = 0;
	object->relocated = 1;

	/* Succeeded: the object is bound. */
	return 0;
}

/* Supports the apply value operation. */
static int
apply_value(
	struct rtld_object *object,
	uintptr_t offset,
	uint32_t type,
	uint32_t symbol_index,
	uintptr_t addend,
	int is_rela)
{
	uintptr_t address, symbol, value;
	uintptr_t *where;
	struct rtld_object *tls_owner;
	Elf_Sym *tls_symbol;
#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_ARM64)
	int status;
#endif

	symbol = 0;
	tls_owner = NULL;

	/* NONE relocations have neither a target nor a symbol to validate. */
#if defined(HAL_ARCH_I386)

	/* Handles the type condition. */
	if (type == R_386_NONE)
		return 0;
#elif defined(HAL_ARCH_X86_64)

	/* Handles the type condition. */
	if (type == R_X86_64_NONE)
		return 0;
#elif defined(HAL_ARCH_ARM64)

	/* Handles the type condition. */
	if (type == R_AARCH64_NONE)
		return 0;
#elif defined(HAL_ARCH_SPARCV9)

	/* Handles the type condition. */
	if (type == R_SPARC_NONE)
		return 0;
#elif defined(HAL_ARCH_RISCV64)

	/* A NONE relocation has nothing to do. */
	if (type == R_RISCV_NONE)
		return 0;
#elif defined(HAL_ARCH_ARMV7)

	/* A NONE relocation has nothing to do. */
	if (type == R_ARM_NONE)
		return 0;
#elif defined(HAL_ARCH_PPC32)

	/* A NONE relocation has nothing to do. */
	if (type == R_PPC_NONE)
		return 0;
#elif defined(HAL_ARCH_PPC64)

	/* A NONE relocation has nothing to do. */
	if (type == R_PPC64_NONE)
		return 0;
#endif

	/* Checks the current offset. */
	if (offset > UINTPTR_MAX - object->base)
		return load_failed("relocation target overflow");
	address = object->base + offset;

	/* Handles a failed relocation target writable operation. */
	if (!relocation_target_writable(object, address,
#if defined(HAL_ARCH_SPARCV9)
			     type == R_SPARC_JMP_SLOT ? 8U * sizeof(uint32_t) :
#endif
						      sizeof(uintptr_t)))
		return load_failed("relocation target is not writable");
	where = (uintptr_t *)address;

	/* Handles the rela condition. */
	if (!is_rela)
		addend = *where;

#if defined(HAL_ARCH_I386)

	/* Dispatch the selected syntax or record type. */
	switch (type) {
	case R_386_NONE:
		/* Returns the computed result. */
		return 0;
	case R_386_RELATIVE:
		/* Handles the symbol index condition. */
		if (symbol_index != 0)
			return load_failed("invalid relative relocation");
		value = object->base + addend;
		break;
	case R_386_32:
		symbol = resolve_relocation_symbol(object, symbol_index);
		value = symbol + addend;
		break;
	case R_386_PC32:
		symbol = resolve_relocation_symbol(object, symbol_index);
		value = symbol + addend - address;
		break;
	case R_386_GLOB_DAT:
	case R_386_JMP_SLOT:
		value = resolve_relocation_symbol(object, symbol_index);
		break;
	case R_386_TLS_DTPMOD32:
		/* Handles the symbol index condition. */
		if (symbol_index == 0)
			tls_owner = object;
		else
			tls_symbol = resolve_tls_symbol(object, symbol_index,
							&tls_owner);

		/* Handles the tls owner availability. */
		if (tls_owner == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS module is unavailable");
		value = tls_owner->tls_module_id;
		break;
	case R_386_TLS_DTPOFF32:
		tls_symbol =
		    resolve_tls_symbol(object, symbol_index, &tls_owner);

		/* Handles the tls symbol availability. */
		if (tls_symbol == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS symbol is unavailable");
		value = (uintptr_t)tls_symbol->st_value + addend;
		break;
	default:
		return load_failed("unsupported i386 relocation");
	}
#elif defined(HAL_ARCH_X86_64)

	/* Dispatch the selected syntax or record type. */
	switch (type) {
	case R_X86_64_NONE:
		/* Returns the computed result. */
		return 0;
	case R_X86_64_RELATIVE:
		/* Handles the symbol index condition. */
		if (symbol_index != 0)
			return load_failed("invalid relative relocation");
		value = object->base + addend;
		break;
	case R_X86_64_64:
		symbol = resolve_relocation_symbol(object, symbol_index);
		value = symbol + addend;
		break;
	case R_X86_64_GLOB_DAT:
	case R_X86_64_JUMP_SLOT:
		value = resolve_relocation_symbol(object, symbol_index);
		break;
	case R_X86_64_DTPMOD64:
		/* Handles the symbol index condition. */
		if (symbol_index == 0)
			tls_owner = object;
		else
			tls_symbol = resolve_tls_symbol(object, symbol_index,
							&tls_owner);

		/* Handles the tls owner availability. */
		if (tls_owner == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS module is unavailable");
		value = tls_owner->tls_module_id;
		break;
	case R_X86_64_DTPOFF64:
		tls_symbol =
		    resolve_tls_symbol(object, symbol_index, &tls_owner);

		/* Handles the tls symbol availability. */
		if (tls_symbol == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS symbol is unavailable");
		value = (uintptr_t)tls_symbol->st_value + addend;
		break;
	case R_X86_64_TPOFF64:
		/* Handles the symbol index condition. */
		if (symbol_index == 0) {
			tls_owner = object;
			value = 0;
		} else {
			tls_symbol = resolve_tls_symbol(object, symbol_index,
							&tls_owner);

			/* Handles the tls symbol availability. */
			if (tls_symbol == NULL)
				return load_failed("TLS symbol is unavailable");
			value = (uintptr_t)tls_symbol->st_value;
		}
		value += static_tls_displacement(tls_owner) + addend;
		break;
	case R_X86_64_TLSDESC:
		status = install_tlsdesc(object, address, symbol_index, addend);

		/* Returns the computed result. */
		return status;
	default:
		return load_failed("unsupported amd64 relocation");
	}
#elif defined(HAL_ARCH_ARM64)

	/* Dispatch the selected syntax or record type. */
	switch (type) {
	case R_AARCH64_NONE:
		/* Returns the computed result. */
		return 0;
	case R_AARCH64_RELATIVE:
		/* Handles the symbol index condition. */
		if (symbol_index != 0)
			return load_failed("invalid relative relocation");
		value = object->base + addend;
		break;
	case R_AARCH64_ABS64:
		symbol = resolve_relocation_symbol(object, symbol_index);
		value = symbol + addend;
		break;
	case R_AARCH64_GLOB_DAT:
	case R_AARCH64_JUMP_SLOT:
		value = resolve_relocation_symbol(object, symbol_index);
		break;
	case R_AARCH64_TLS_DTPMOD64:
		/* Handles the symbol index condition. */
		if (symbol_index == 0)
			tls_owner = object;
		else
			tls_symbol = resolve_tls_symbol(object, symbol_index,
							&tls_owner);

		/* Handles the tls owner availability. */
		if (tls_owner == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS module is unavailable");
		value = tls_owner->tls_module_id;
		break;
	case R_AARCH64_TLS_DTPREL64:
		tls_symbol =
		    resolve_tls_symbol(object, symbol_index, &tls_owner);

		/* Handles the tls symbol availability. */
		if (tls_symbol == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS symbol is unavailable");
		value = (uintptr_t)tls_symbol->st_value + addend;
		break;
	case R_AARCH64_TLS_TPREL64:
		/*
		 * An initial-exec access: the variable's fixed offset from the
		 * thread pointer, which only a module of the static area has.
		 */
		if (symbol_index == 0) {
			tls_owner = object;
			value = 0;
		} else {
			tls_symbol = resolve_tls_symbol(object, symbol_index,
							&tls_owner);

			/* Handles the tls symbol availability. */
			if (tls_symbol == NULL)
				return load_failed("TLS symbol is unavailable");
			value = (uintptr_t)tls_symbol->st_value;
		}
		value += static_tls_displacement(tls_owner) + addend;
		break;
	case R_AARCH64_TLSDESC:
		status = install_tlsdesc(object, address, symbol_index, addend);

		/* Returns the computed result. */
		return status;
	default:
		return load_failed("unsupported aarch64 relocation");
	}
#elif defined(HAL_ARCH_SPARCV9)

	/* Dispatch the selected syntax or record type. */
	switch (type) {
	case R_SPARC_NONE:
		/* Returns the computed result. */
		return 0;
	case R_SPARC_RELATIVE:
		/* Handles the symbol index condition. */
		if (symbol_index != 0)
			return load_failed("invalid relative relocation");
		value = object->base + addend;
		break;
	case R_SPARC_64:
		symbol = resolve_relocation_symbol(object, symbol_index);
		value = symbol + addend;
		break;
	case R_SPARC_GLOB_DAT:
		value = resolve_relocation_symbol(object, symbol_index);
		break;
	case R_SPARC_JMP_SLOT:
		value = resolve_relocation_symbol(object, symbol_index);
		if (load_failure_pending)
			return -1;
		sparcv9_patch_jmp_slot((uint32_t *)where, value);

		/* Returns the computed result. */
		return 0;
	case R_SPARC_TLS_DTPMOD64:
		/* Handles the symbol index condition. */
		if (symbol_index == 0)
			tls_owner = object;
		else
			tls_symbol = resolve_tls_symbol(object, symbol_index,
							&tls_owner);

		/* Handles the tls owner availability. */
		if (tls_owner == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS module is unavailable");
		value = tls_owner->tls_module_id;
		break;
	case R_SPARC_TLS_DTPOFF64:
		tls_symbol =
		    resolve_tls_symbol(object, symbol_index, &tls_owner);

		/* Handles the tls symbol availability. */
		if (tls_symbol == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS symbol is unavailable");
		value = (uintptr_t)tls_symbol->st_value + addend;
		break;
	default:
		return load_failed("unsupported sparcv9 relocation");
	}
#elif defined(HAL_ARCH_RISCV64)

	/*
	 * Applies one 64-bit RISC-V relocation.  A PLT slot and a GOT entry
	 * both take the symbol's address (the psABI has no GLOB_DAT: a GOT
	 * entry is an R_RISCV_64).  TLS takes the module and offset pair of
	 * the general-dynamic model, or the initial-exec TLS_TPREL64 offset
	 * of a module in the static area.
	 */
	switch (type) {
	case R_RISCV_NONE:
		/* Nothing to apply. */
		return 0;
	case R_RISCV_RELATIVE:
		/* A relative relocation names no symbol. */
		if (symbol_index != 0)
			return load_failed("invalid relative relocation");

		/* The object's load address plus the addend. */
		value = object->base + addend;
		break;
	case R_RISCV_64:
		/* The symbol's address plus the addend. */
		symbol = resolve_relocation_symbol(object, symbol_index);
		value = symbol + addend;
		break;
	case R_RISCV_JUMP_SLOT:
		/* The called function's address, bound now. */
		value = resolve_relocation_symbol(object, symbol_index);
		break;
	case R_RISCV_TLS_DTPMOD64:
		/* The module of the object itself, or of the symbol's owner. */
		if (symbol_index == 0) {
			tls_owner = object;
		} else {
			tls_symbol = resolve_tls_symbol(object, symbol_index, &tls_owner);
		}

		/* Refuses an owner without a TLS module. */
		if (tls_owner == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS module is unavailable");

		/* The owner's module number. */
		value = tls_owner->tls_module_id;
		break;
	case R_RISCV_TLS_DTPREL64:
		/* Finds the symbol and the module that owns it. */
		tls_symbol = resolve_tls_symbol(object, symbol_index, &tls_owner);

		/* Refuses a symbol without a TLS module. */
		if (tls_symbol == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS symbol is unavailable");

		/* The symbol's offset in its module's block, less the bias. */
		value = (uintptr_t)tls_symbol->st_value + addend - RTLD_DTV_OFFSET;
		break;
	case R_RISCV_TLS_TPREL64:
		/* The symbol's owner, or the object itself without a symbol. */
		if (symbol_index == 0) {
			tls_owner = object;
			value = 0;
		} else {
			tls_symbol = resolve_tls_symbol(object, symbol_index, &tls_owner);

			/* Refuses a symbol that did not resolve. */
			if (tls_symbol == NULL)
				return load_failed("TLS symbol is unavailable");
			value = (uintptr_t)tls_symbol->st_value;
		}

		/* The variable's fixed offset from the thread pointer, without the bias. */
		value += static_tls_displacement(tls_owner) + addend;
		break;
	default:
		return load_failed("unsupported riscv64 relocation");
	}
#elif defined(HAL_ARCH_ARMV7)

	/*
	 * Applies one 32-bit ARM relocation.  Every one is a REL relocation,
	 * so its addend is the word it relocates, read above.  A GOT entry
	 * and a PLT slot both take the symbol's address.  Every module's TLS
	 * is dynamic, so only the module and offset pair of the
	 * general-dynamic model is accepted; an initial-exec TLS_TPOFF32
	 * falls to the refusal below.
	 */
	switch (type) {
	case R_ARM_NONE:
		/* Nothing to apply. */
		return 0;
	case R_ARM_RELATIVE:
		/* A relative relocation names no symbol. */
		if (symbol_index != 0)
			return load_failed("invalid relative relocation");

		/* The object's load address plus the addend. */
		value = object->base + addend;
		break;
	case R_ARM_ABS32:
		/* The symbol's address plus the addend. */
		symbol = resolve_relocation_symbol(object, symbol_index);
		value = symbol + addend;
		break;
	case R_ARM_GLOB_DAT:
	case R_ARM_JUMP_SLOT:
		/* The symbol's address, bound now; the slot's own word is no addend. */
		value = resolve_relocation_symbol(object, symbol_index);
		break;
	case R_ARM_TLS_DTPMOD32:
		/* The module of the object itself, or of the symbol's owner. */
		if (symbol_index == 0) {
			tls_owner = object;
		} else {
			tls_symbol = resolve_tls_symbol(object, symbol_index, &tls_owner);
		}

		/* Refuses an owner without a TLS module. */
		if (tls_owner == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS module is unavailable");

		/* The owner's module number. */
		value = tls_owner->tls_module_id;
		break;
	case R_ARM_TLS_DTPOFF32:
		/* Finds the symbol and the module that owns it. */
		tls_symbol = resolve_tls_symbol(object, symbol_index, &tls_owner);

		/* Refuses a symbol without a TLS module. */
		if (tls_symbol == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS symbol is unavailable");

		/* The symbol's offset in its module's block plus the addend. */
		value = (uintptr_t)tls_symbol->st_value + addend;
		break;
	default:
		return load_failed("unsupported armv7 relocation");
	}
#elif defined(HAL_ARCH_PPC32)

	/*
	 * Applies one 32-bit PowerPC relocation.  Every one is a RELA
	 * relocation.  A GOT entry and a PLT slot both take the symbol's
	 * address: with the secure PLT a slot is a word the call stub loads,
	 * bound now.  Every module's TLS is dynamic, so only the module and
	 * offset pair of the general-dynamic model is accepted; an
	 * initial-exec TPREL32 falls to the refusal below.
	 */
	switch (type) {
	case R_PPC_NONE:
		/* Nothing to apply. */
		return 0;
	case R_PPC_RELATIVE:
		/* A relative relocation names no symbol. */
		if (symbol_index != 0)
			return load_failed("invalid relative relocation");

		/* The object's load address plus the addend. */
		value = object->base + addend;
		break;
	case R_PPC_ADDR32:
		/* The symbol's address plus the addend. */
		symbol = resolve_relocation_symbol(object, symbol_index);
		value = symbol + addend;
		break;
	case R_PPC_GLOB_DAT:
	case R_PPC_JMP_SLOT:
		/* The symbol's address plus the addend, bound now. */
		symbol = resolve_relocation_symbol(object, symbol_index);
		value = symbol + addend;
		break;
	case R_PPC_DTPMOD32:
		/* The module of the object itself, or of the symbol's owner. */
		if (symbol_index == 0) {
			tls_owner = object;
		} else {
			tls_symbol = resolve_tls_symbol(object, symbol_index, &tls_owner);
		}

		/* Refuses an owner without a TLS module. */
		if (tls_owner == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS module is unavailable");

		/* The owner's module number. */
		value = tls_owner->tls_module_id;
		break;
	case R_PPC_DTPREL32:
		/* Finds the symbol and the module that owns it. */
		tls_symbol = resolve_tls_symbol(object, symbol_index, &tls_owner);

		/* Refuses a symbol without a TLS module. */
		if (tls_symbol == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS symbol is unavailable");

		/* The symbol's offset in its module's block, less the bias. */
		value = (uintptr_t)tls_symbol->st_value + addend - RTLD_DTV_OFFSET;
		break;
	default:
		return load_failed("unsupported ppc32 relocation");
	}
#elif defined(HAL_ARCH_PPC64)

	/*
	 * Applies one 64-bit PowerPC relocation.  Every one is a RELA
	 * relocation.  A GOT entry and a PLT slot both take the symbol's
	 * address, its global entry point, which the call stub enters with
	 * the address in r12: bound now.  Every module's TLS is dynamic, so
	 * only the module and offset pair of the general-dynamic model is
	 * accepted; an initial-exec TPREL64 falls to the refusal below.
	 */
	switch (type) {
	case R_PPC64_NONE:
		/* Nothing to apply. */
		return 0;
	case R_PPC64_RELATIVE:
		/* A relative relocation names no symbol. */
		if (symbol_index != 0)
			return load_failed("invalid relative relocation");

		/* The object's load address plus the addend. */
		value = object->base + addend;
		break;
	case R_PPC64_ADDR64:
	case R_PPC64_UADDR64:
		/* The symbol's address plus the addend. */
		symbol = resolve_relocation_symbol(object, symbol_index);
		value = symbol + addend;
		break;
	case R_PPC64_GLOB_DAT:
	case R_PPC64_JMP_SLOT:
		/* The symbol's address plus the addend, bound now. */
		symbol = resolve_relocation_symbol(object, symbol_index);
		value = symbol + addend;
		break;
	case R_PPC64_DTPMOD64:
		/* The module of the object itself, or of the symbol's owner. */
		if (symbol_index == 0) {
			tls_owner = object;
		} else {
			tls_symbol = resolve_tls_symbol(object, symbol_index, &tls_owner);
		}

		/* Refuses an owner without a TLS module. */
		if (tls_owner == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS module is unavailable");

		/* The owner's module number. */
		value = tls_owner->tls_module_id;
		break;
	case R_PPC64_DTPREL64:
		/* Finds the symbol and the module that owns it. */
		tls_symbol = resolve_tls_symbol(object, symbol_index, &tls_owner);

		/* Refuses a symbol without a TLS module. */
		if (tls_symbol == NULL || tls_owner->tls_module_id == 0)
			return load_failed("TLS symbol is unavailable");

		/* The symbol's offset in its module's block, less the bias. */
		value = (uintptr_t)tls_symbol->st_value + addend - RTLD_DTV_OFFSET;
		break;
	default:
		return load_failed("unsupported ppc64 relocation");
	}
#endif

	/* A failed lookup, a weak reference's included, leaves the target unwritten. */
	if (load_failure_pending)
		return -1;
	*where = value;

	/* Succeeded: the reference is bound. */
	return 0;
}

/* Supports the resolve relocation symbol operation. */
static uintptr_t
resolve_relocation_symbol(
	struct rtld_object *object,
	uint32_t index)
{
	uintptr_t function_result;
	Elf_Sym *symbol;
	const char *name;
	const char *version;
	unsigned binding;

	/* Checks the current index. */
	if (index == 0)
		return 0;

	/* Checks the current index. */
	if (index >= object->symbol_count) {
		(void)load_failed("invalid relocation symbol");
		return 0;
	}
	symbol = &object->symtab[index];

	/* Handles the symbol condition. */
	if (symbol->st_name >= object->strsz) {
		(void)load_failed("invalid relocation symbol name");
		return 0;
	}
	binding = ELF_ST_BIND(symbol->st_info);

	/* Handles the symbol condition. */
	if (symbol->st_shndx != SHN_UNDEF && binding == STB_LOCAL) {
		/* Obtains the symbol value result. */
		function_result = symbol_value(object, symbol);

		/* Returns the computed result. */
		return function_result;
	}

	name = object->strtab + symbol->st_name;

	/* The version the reference asks for, when it asks for one. */
	version = relocation_version_name(object, index);
	if (load_failure_pending)
		return 0;

	/* Obtains the lookup symbol version result. */
	function_result = lookup_symbol_version(object, name, version, binding == STB_WEAK);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the symbol value operation. */
static uintptr_t
symbol_value(
	struct rtld_object *object,
	const Elf_Sym *symbol)
{
	/* Handles the symbol condition. */
	if (symbol->st_shndx == SHN_ABS)
		return (uintptr_t)symbol->st_value;

	/* Handles the uintptr t condition. */
	if ((uintptr_t)symbol->st_value > UINTPTR_MAX - object->base) {
		(void)load_failed("symbol address overflow");
		return 0;
	}

	/* Returns the computed result. */
	return object->base + (uintptr_t)symbol->st_value;
}

/*
 * Returns the address a program gets for a definition it asked for by name.
 *
 * The value of a thread-local variable is its place in its module's block, not
 * an address: the calling thread's copy is the answer, made now when the thread
 * has not used the module yet.  The caller holds the loader lock.
 */
static uintptr_t
requested_address(
	struct rtld_object *object,
	const Elf_Sym *symbol)
{
	struct __tls_index index;
	uintptr_t address;

	/* An ordinary definition lies in the object's segments. */
	if (ELF_ST_TYPE(symbol->st_info) != STT_TLS) {
		address = symbol_value(object, symbol);
		return address;
	}

	/* An object without a block has nothing the symbol could name. */
	if (object->tls_module_id == 0)
		return 0;

	/* Asks for the variable as compiled code does, with the bias it takes off. */
	index.module = object->tls_module_id;
	index.offset = (uintptr_t)symbol->st_value - RTLD_DTV_OFFSET;
	address = (uintptr_t)__tls_get_addr(&index);

	/* The calling thread's copy. */
	return address;
}

/* Supports the lookup symbol version operation. */
static uintptr_t
lookup_symbol_version(
	struct rtld_object *requester,
	const char *name,
	const char *required_version,
	int weak)
{
	uintptr_t function_result;
	struct rtld_symbol_name symbol_name;
	struct rtld_object *object;
	Elf_Sym *symbol;
	int status;

	symbol_name.name = name;
	symbol_name.hashed = 0;
	symbol_name.unversioned = NULL;

	/* Handles the reserved loader symbol condition. */
	if (reserved_loader_symbol(name)) {
		symbol = lookup_in_object_hashed(interpreter_object, &symbol_name,
						  required_version);

		/* Handles the symbol availability. */
		if (symbol != NULL) {
			/* Obtains the symbol value result. */
			function_result = symbol_value(interpreter_object, symbol);

			/* Returns the computed result. */
			return function_result;
		}

		/* Handles the weak condition. */
		if (weak)
			return 0;
		(void)load_failed("missing private loader symbol");
		return 0;
	}

	/* A definition in the global scope, or in the group dlopen() is binding. */
	symbol = find_definition(&symbol_name, required_version, &object);
	if (symbol != NULL) {
		/* Keeps the object of the definition while the reference is bound to it. */
		status = remember_binding(requester, object);
		if (status != 0)
			return 0;

		function_result = symbol_value(object, symbol);

		/* The address the reference binds to. */
		return function_result;
	}

	/* The loader's own definitions come after every scope. */
	symbol = lookup_in_object_hashed(interpreter_object, &symbol_name,
					  required_version);

	/* Handles the symbol availability. */
	if (symbol != NULL) {
		/* Obtains the symbol value result. */
		function_result = symbol_value(interpreter_object, symbol);

		/* Returns the computed result. */
		return function_result;
	}

	/* Handles the weak condition. */
	if (weak)
		return 0;
	/* No object defines it. */
	(void)load_failed_symbol(name, required_version, requester);

	/* Reports that nothing is bound. */
	return 0;
}

/* Supports the reserved loader symbol operation. */
static int
reserved_loader_symbol(
	const char *name)
{
	static const char *const names[] = {
	    "__tls_get_addr",	      "___tls_get_addr",
	    "__rtld_abi_version",     "__rtld_thread_alloc",
	    "__rtld_thread_free",     "__rtld_thread_attach",
	    "__rtld_pthread_private", "__rtld_startup_init",
	    "__rtld_fork_prepare",    "__rtld_fork_parent",
	    "__rtld_fork_child",      "__rtld_dlopen",
	    "__rtld_dlsym",	      "__rtld_dlvsym",
	    "__rtld_dlclose",	      "__rtld_dlerror",
	    "__rtld_process_fini"};
	size_t i;

	/* Every reserved name begins with two underscores. */
	if (name[0] != '_' || name[1] != '_')
		return 0;

	/* Process each remaining element. */
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		/* Handles a failed rtld strcmp operation. */
		if (rtld_strcmp(name, names[i]) == 0)
			return 1;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Looks a name up in one object for a reference that is being bound.
 *
 * The version a reference carries tells apart the definitions of an object
 * that has versions.  A definition without a version serves every reference,
 * so that a program, a preloaded object or a library opened with RTLD_GLOBAL
 * replaces a library's function; the definition of the version itself comes
 * first in the same object.  Which objects are searched is the caller's
 * choice: the names of an object dlopen() brought in without RTLD_GLOBAL are
 * not in the global scope, so they do not reach the libraries loaded after it.
 */
static Elf_Sym *
lookup_for_reference(
	struct rtld_object *object,
	struct rtld_symbol_name *symbol_name,
	const char *required_version)
{
	Elf_Sym *symbol;

	/* Looks for the version, noting a definition without one on the way. */
	symbol_name->unversioned = NULL;
	symbol = lookup_in_object_hashed(object, symbol_name, required_version);
	if (symbol != NULL)
		return symbol;

	/* Takes the definition without a version, if there was one. */
	return symbol_name->unversioned;
}

/*
 * Looks a name up in one object for dlsym() or dlvsym().
 *
 * A request for a version also finds the definition of an object that has no
 * table of versions at all, since none of its names has another version.  A
 * definition without a version in an object that has a table is not found.
 */
static Elf_Sym *
lookup_for_request(
	struct rtld_object *object,
	struct rtld_symbol_name *symbol_name,
	const char *required_version)
{
	Elf_Sym *symbol;

	/* Looks for the version, noting a definition without one on the way. */
	symbol_name->unversioned = NULL;
	symbol = lookup_in_object_hashed(object, symbol_name, required_version);
	if (symbol != NULL)
		return symbol;

	/* Leaves a definition without a version in an object that has versions. */
	if (object->versym != NULL)
		return NULL;

	/* The definition of an object without versions, if there was one. */
	return symbol_name->unversioned;
}

/*
 * Looks a name up in one object, computing each hash the first time an
 * object needs it and keeping it for the objects searched after.
 */
static Elf_Sym *
lookup_in_object_hashed(
	struct rtld_object *object,
	struct rtld_symbol_name *symbol_name,
	const char *required_version)
{
	Elf_Sym *symbol;
	uint32_t buckets, index, *bucket, *chain;
	unsigned traversed;

	traversed = 0;

	/* Handles the object availability. */
	if (object == NULL || !object->active || object->unloading ||
	    (object->hash == NULL && object->gnu_bloom == NULL))
		return NULL;

	/* Handles the gnu bloom availability. */
	if (object->gnu_bloom != NULL)
		return lookup_gnu_hash(object, symbol_name, required_version);

	/* Computes the hashes the first time an object needs one. */
	if (!symbol_name->hashed)
		hash_symbol_name(symbol_name);
	buckets = object->hash[0];
	bucket = object->hash + 2;
	chain = bucket + buckets;
	index = bucket[symbol_name->elf_hash % buckets];
	while (index != STN_UNDEF && traversed++ < object->symbol_count) {
		/* Checks the current index. */
		if (index >= object->symbol_count) {
			(void)load_failed("corrupt symbol hash chain");
			return NULL;
		}
		symbol = match_symbol(object, index, symbol_name, required_version);

		/* Handles the symbol availability. */
		if (symbol != NULL)
			return symbol;
		index = chain[index];
	}

	/* Handles the traversed condition. */
	if (traversed > object->symbol_count) {
		(void)load_failed("cyclic symbol hash chain");
		return NULL;
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the lookup gnu hash operation. */
static Elf_Sym *
lookup_gnu_hash(
	struct rtld_object *object,
	struct rtld_symbol_name *symbol_name,
	const char *required_version)
{
	uint32_t chain_hash;
	Elf_Sym *symbol;
	const unsigned word_bits = sizeof(Elf_Addr) * 8U;
	uint32_t hash;
	Elf_Addr mask, bloom;
	uint32_t index;

	/* Computes the hashes the first time an object needs one. */
	if (!symbol_name->hashed)
		hash_symbol_name(symbol_name);
	hash = symbol_name->gnu_hash;

	bloom = object->gnu_bloom[(hash / word_bits) &
				  (object->gnu_bloom_count - 1U)];
	mask =
	    ((Elf_Addr)1U << (hash % word_bits)) |
	    ((Elf_Addr)1U << ((hash >> object->gnu_bloom_shift) % word_bits));

	/* Handles the bloom condition. */
	if ((bloom & mask) != mask)
		return NULL;
	index = object->gnu_bucket[hash % object->gnu_bucket_count];

	/* Checks the current index. */
	if (index == 0)
		return NULL;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/* Checks the current index. */
		if (index < object->gnu_symbol_offset ||
		    index >= object->symbol_count) {
			(void)load_failed("corrupt GNU hash chain");
			return NULL;
		}
		chain_hash =
		    object->gnu_chain[index - object->gnu_symbol_offset];

		/* Handles the chain hash condition. */
		if ((chain_hash | 1U) == (hash | 1U)) {
			symbol = match_symbol(object, index, symbol_name, required_version);

			/* Handles the symbol availability. */
			if (symbol != NULL)
				return symbol;
		}

		/* Handles the chain hash condition. */
		if ((chain_hash & 1U) != 0)
			return NULL;
		index++;
	}
}

/*
 * Computes both hashes of a name in one pass: a search usually meets
 * objects with each kind of table, and the names are long.
 */
static void
hash_symbol_name(
	struct rtld_symbol_name *symbol_name)
{
	const unsigned char *cursor;
	uint32_t gnu, elf, high;

	gnu = 5381U;
	elf = 0;
	for (cursor = (const unsigned char *)symbol_name->name; *cursor != '\0';
	     cursor++) {
		gnu = gnu * 33U + *cursor;
		elf = (elf << 4) + *cursor;
		high = elf & 0xf0000000U;
		elf ^= high >> 24;
		elf &= ~high;
	}
	symbol_name->gnu_hash = gnu;
	symbol_name->elf_hash = elf;
	symbol_name->hashed = 1;
}

/* Supports the match symbol operation. */
static Elf_Sym *
match_symbol(
	struct rtld_object *object,
	uint32_t index,
	struct rtld_symbol_name *wanted,
	const char *required_version)
{
	Elf_Sym *symbol;
	const char *symbol_name;
	unsigned binding, visibility;

	/* Checks the current index. */
	if (index >= object->symbol_count) {
		(void)load_failed("symbol index outside table");
		return NULL;
	}
	symbol = &object->symtab[index];

	/* Handles the symbol condition. */
	if (symbol->st_name >= object->strsz) {
		(void)load_failed("invalid symbol name");
		return NULL;
	}
	symbol_name = object->strtab + symbol->st_name;
	binding = ELF_ST_BIND(symbol->st_info);
	visibility = ELF_ST_VISIBILITY(symbol->st_other);

	/* Passes over what is not a definition of the name for other objects. */
	if (symbol->st_shndx == SHN_UNDEF ||
	    (binding != STB_GLOBAL && binding != STB_WEAK) ||
	    visibility == STV_HIDDEN || rtld_strcmp(symbol_name, wanted->name) != 0)
		return NULL;

	/* The definition of the version, or the default one when none is asked for. */
	if (symbol_version_matches(object, index, required_version))
		return symbol;

	/* Notes the first definition without a version, for lookup_for_reference(). */
	if (required_version != NULL && wanted->unversioned == NULL &&
	    (object->versym == NULL || object->versym[index] <= VER_NDX_GLOBAL))
		wanted->unversioned = symbol;

	/* Not the definition asked for. */
	return NULL;
}

/* Supports the symbol version matches operation. */
static int
symbol_version_matches(
	struct rtld_object *object,
	uint32_t symbol_index,
	const char *required_version)
{
	int function_result;
	uint16_t raw, index;
	const char *provided;

	/* Handles the versym availability. */
	if (object->versym == NULL)
		return required_version == NULL;
	raw = object->versym[symbol_index];
	index = raw & VER_NDX_MASK;

	/* Checks the current index. */
	if (index <= VER_NDX_GLOBAL)
		return required_version == NULL;
	provided = defined_version_name(object, index);

	/* Handles the provided availability. */
	if (provided == NULL) {
		(void)load_failed("unknown defined symbol version");
		return 0;
	}

	/* Handles the required version availability. */
	if (required_version != NULL) {
		/* Computes the function result. */
		function_result = rtld_strcmp(provided, required_version) == 0;

		/* Returns the computed result. */
		return function_result;
	}

	/* Returns the computed result. */
	return (raw & VER_NDX_HIDDEN) == 0;
}

/* Supports the defined version name operation. */
static const char *
defined_version_name(
	struct rtld_object *object,
	uint16_t version_index)
{
	const char *function_result;
	Elf_Addr auxiliary;
	Elf_Verdaux *name;
	Elf_Verdef *definition;
	Elf_Addr cursor;
	uint32_t record;

	cursor = object->verdef_value;

	/* Process each remaining element. */
	for (record = 0; record < object->verdef_count; record++) {
		definition = (Elf_Verdef *)object_pointer(
		    object, cursor, sizeof(*definition), PF_R);
		if (definition == NULL)
			return NULL;

		/* Handles the definition condition. */
		if ((definition->vd_ndx & VER_NDX_MASK) == version_index) {
			auxiliary = version_offset(cursor, definition->vd_aux);
			if (load_failure_pending)
				return NULL;
			name = (Elf_Verdaux *)object_pointer(
			    object, auxiliary, sizeof(*name), PF_R);
			if (name == NULL)
				return NULL;

			/* Obtains the dynamic string result. */
			function_result = dynamic_string(object, name->vda_name);

			/* Returns the computed result. */
			return function_result;
		}

		/* Handles the definition condition. */
		if (definition->vd_next == 0)
			break;
		cursor = version_offset(cursor, definition->vd_next);
		if (load_failure_pending)
			return NULL;
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the relocation version name operation. */
static const char *
relocation_version_name(
	struct rtld_object *object,
	uint32_t symbol_index)
{
	Elf_Sym *symbol;
	uint16_t index;
	const char *name;

	/* Handles the versym availability. */
	if (object->versym == NULL)
		return NULL;
	index = object->versym[symbol_index] & VER_NDX_MASK;

	/* Checks the current index. */
	if (index <= VER_NDX_GLOBAL)
		return NULL;
	symbol = &object->symtab[symbol_index];
	name = symbol->st_shndx == SHN_UNDEF
		   ? required_version_name(object, index)
		   : defined_version_name(object, index);

	/* Handles the name availability. */
	if (name == NULL) {
		(void)load_failed("unknown relocation symbol version");
		return NULL;
	}

	/* Returns the computed result. */
	return name;
}

/* Supports the required version name operation. */
static const char *
required_version_name(
	struct rtld_object *object,
	uint16_t version_index)
{
	const char *function_result;
	Elf_Vernaux *name;
	Elf_Verneed *need;
	Elf_Addr auxiliary;
	uint16_t item;
	Elf_Addr cursor;
	uint32_t record;

	cursor = object->verneed_value;

	/* Process each remaining element. */
	for (record = 0; record < object->verneed_count; record++) {
		need = (Elf_Verneed *)object_pointer(
		    object, cursor, sizeof(*need), PF_R);
		if (need == NULL)
			return NULL;
		auxiliary = version_offset(cursor, need->vn_aux);
		if (load_failure_pending)
			return NULL;

		/* Process each element required by the operation. */
		for (item = 0; item < need->vn_cnt; item++) {
			name = (Elf_Vernaux *)object_pointer(
			    object, auxiliary, sizeof(*name), PF_R);
			if (name == NULL)
				return NULL;

			/* Validates the current name. */
			if ((name->vna_other & VER_NDX_MASK) == version_index) {
				/* Obtains the dynamic string result. */
				function_result = dynamic_string(object, name->vna_name);

				/* Returns the computed result. */
				return function_result;
			}

			/* Validates the current name. */
			if (name->vna_next == 0)
				break;
			auxiliary = version_offset(auxiliary, name->vna_next);
			if (load_failure_pending)
				return NULL;
		}

		/* Handles the need condition. */
		if (need->vn_next == 0)
			break;
		cursor = version_offset(cursor, need->vn_next);
		if (load_failure_pending)
			return NULL;
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the resolve tls symbol operation. */
static Elf_Sym *
resolve_tls_symbol(
	struct rtld_object *object,
	uint32_t index,
	struct rtld_object **owner)
{
	struct rtld_symbol_name symbol_name;
	Elf_Sym *symbol;
	const char *name, *version;
	unsigned binding;
	int status;

	/* Checks the current index. */
	if (index == 0 || index >= object->symbol_count) {
		(void)load_failed("invalid TLS relocation symbol");
		return NULL;
	}
	symbol = &object->symtab[index];

	/* Handles the symbol condition. */
	if (symbol->st_name >= object->strsz) {
		(void)load_failed("invalid TLS symbol name");
		return NULL;
	}
	binding = ELF_ST_BIND(symbol->st_info);

	/* Handles the symbol condition. */
	if (symbol->st_shndx != SHN_UNDEF && binding == STB_LOCAL) {
		*owner = object;
		/* Returns the computed result. */
		return symbol;
	}
	name = object->strtab + symbol->st_name;
	version = relocation_version_name(object, index);
	if (load_failure_pending)
		return NULL;
	symbol_name.name = name;
	symbol_name.hashed = 0;
	symbol_name.unversioned = NULL;

	/* A definition in the global scope, or in the group dlopen() is binding. */
	symbol = find_definition(&symbol_name, version, owner);
	if (symbol != NULL) {
		/* Keeps the object of the definition while the reference is bound to it. */
		status = remember_binding(object, *owner);
		if (status != 0)
			return NULL;

		return symbol;
	}

	/* Handles the binding condition. */
	if (binding == STB_WEAK)
		return NULL;
	(void)load_failed("undefined TLS symbol");

	/* Reports that nothing is found. */
	return NULL;
}

#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_ARM64)
extern uintptr_t d_tlsdesc_resolver(void);
#if defined(RTLD_TLS_VARIANT_I)
/*
 * The resolver of a descriptor whose variable lies in the static area: it
 * answers the descriptor's argument, the variable's fixed offset from the
 * thread pointer, without a call (tlsdesc-arm64.S).
 */
extern uintptr_t d_tlsdesc_static(void);
#endif

/* Supports the install tlsdesc operation. */
static int
install_tlsdesc(
	struct rtld_object *object,
	uintptr_t address,
	uint32_t symbol_index,
	uintptr_t addend)
{
	struct rtld_object *owner;
	struct rtld_tlsdesc *descriptor;
	struct rtld_tls_module *module;
	struct __tls_index *index;
	Elf_Sym *symbol;
	uintptr_t offset;

	owner = object;
	symbol = NULL;
	offset = addend;

	/* Handles a failed object contains operation. */
	if (!object_contains(object, address, sizeof(*descriptor), PF_W))
		return load_failed("TLSDESC target is not writable");

	/* Handles the symbol index condition. */
	if (symbol_index != 0) {
		symbol = resolve_tls_symbol(object, symbol_index, &owner);
		if (load_failure_pending)
			return -1;

		/* Handles the symbol availability. */
		if (symbol == NULL)
			return load_failed("weak TLSDESC symbol is unavailable");
		offset += (uintptr_t)symbol->st_value;
	}

	/* The owner must have a TLS module that holds the offset. */
	if (owner == NULL || owner->tls_module_id == 0)
		return load_failed("invalid TLSDESC module or offset");

	/* Refuses an offset past the module's block. */
	module = tls_module_at(owner->tls_module_id);
	if (offset >= module->memory_size)
		return load_failed("invalid TLSDESC module or offset");

	/* A failure leaves the descriptor unwritten. */
	if (load_failure_pending)
		return -1;

#if defined(RTLD_TLS_VARIANT_I)
	/* A variable of the static area lies at the same offset from every thread's pointer. */
	if (module->is_static) {
		descriptor = (struct rtld_tlsdesc *)address;
		descriptor->argument = (uintptr_t)module->static_offset + offset;
		descriptor->resolver = (uintptr_t)d_tlsdesc_static;
		return 0;
	}

#endif
	/* The argument, in room that grows as the object needs (WS140 U3). */
	index = tlsdesc_slot(object);
	if (index == NULL)
		return -1;
	index->module = owner->tls_module_id;
	index->offset = offset;
	descriptor = (struct rtld_tlsdesc *)address;
	descriptor->resolver = (uintptr_t)d_tlsdesc_resolver;
	descriptor->argument = (uintptr_t)index;

	/* Succeeded: the descriptor is filled in. */
	return 0;
}
#endif

#if defined(HAL_ARCH_SPARCV9)
/* Supports the sparcv9 patch jmp slot operation. */
static void
sparcv9_patch_jmp_slot(
	uint32_t *where,
	uintptr_t value)
{
	unsigned i;
	uint32_t instruction[8];

	/* GNU SPARC64 PLT entries are eight instructions (32 bytes). */
	instruction[0] = 0x03000000U | (uint32_t)((value >> 42) & 0x3fffffU);
	instruction[1] = 0x09000000U | (uint32_t)((value >> 10) & 0x3fffffU);
	instruction[2] = 0x82106000U | (uint32_t)((value >> 32) & 0x3ffU);
	instruction[3] = 0x83287020U;

	/* Match the canonical gas "setx value, %g4, %g1" expansion. */
	/* Process each element required by the operation. */
	instruction[4] = 0x82004004U;
	instruction[5] = 0x82106000U | (uint32_t)(value & 0x3ffU);
	instruction[6] = 0x81c04000U;
	instruction[7] = 0x01000000U;
	for (i = 0; i < 8; i++)
		where[i] = instruction[i];
	__asm__ volatile("membar #Sync" : : : "memory");

	/* Process each element required by the operation. */
	for (i = 0; i < 8; i++)
		__asm__ volatile("flush %0" : : "r"(&where[i]) : "memory");
	__asm__ volatile("membar #Sync" : : : "memory");
}
#endif

/*
 * Records that a reference of an object is bound to a definition of another,
 * unless something else keeps that one as long as this one stays: it is the
 * object itself, it is never unloaded, the object names it, or it is recorded
 * already.  Under the loader lock, or before any other thread exists.
 */
static int
remember_binding(
	struct rtld_object *object,
	struct rtld_object *owner)
{
	struct rtld_binding *binding;
	unsigned char *page;
	size_t i;

	/* The object itself and one never unloaded need no record. */
	if (owner == object || owner->permanent)
		return 0;

	/* The one recorded last answers most references without a search. */
	if (owner == object->bound_last)
		return 0;

	/* One the object names stays while the object does. */
	for (i = 0; i < object->needed_count; i++) {
		/* Found: the next reference to it needs no search. */
		if (object->needed[i] == owner) {
			object->bound_last = owner;
			return 0;
		}
	}

	/* One recorded before keeps its record. */
	for (binding = object->bindings; binding != NULL; binding = binding->next) {
		/* Found: the next reference to it needs no search. */
		if (binding->target == owner) {
			object->bound_last = owner;
			return 0;
		}
	}

	/* Carves a new page into records when none is free. */
	if (bindings_free == NULL) {
		page = tls_map(RTLD_PAGE_SIZE);
		if (page == NULL)
			return load_failed("cannot allocate symbol bindings");

		/* Puts every record of the page on the free list. */
		for (i = 0; i + sizeof(*binding) <= RTLD_PAGE_SIZE; i += sizeof(*binding)) {
			binding = (struct rtld_binding *)(void *)(page + i);
			binding->next = bindings_free;
			bindings_free = binding;
		}
	}

	/* Takes a record and puts it on the object's list. */
	binding = bindings_free;
	bindings_free = binding->next;
	binding->target = owner;
	binding->next = object->bindings;
	object->bindings = binding;
	object->bound_last = owner;

	/* Succeeded: the reference keeps the object of its definition. */
	return 0;
}

/*
 * Unloads every object that nothing uses any more: runs their destructors, the
 * one initialized last first, and then unmaps them.  A destructor runs without
 * the loader lock and may open and close objects, so what is used is found
 * again after each, and nothing is unmapped until all of them have ended.
 * While a thread does so already, this one or another, the objects are left to
 * it.  Once exit() runs the destructors, objects stay mapped.  Entered and left
 * with the loader lock held.
 */
static void
unload_unused_objects(
	void)
{
	struct rtld_object *object;
	unsigned i;

	/* Leaves the objects to the thread that unloads already. */
	if (unload_thread != 0)
		return;
	unload_thread = loader_lock_owner;

	/* Finalizes one unused object at a time, until only their mappings remain. */
	while (!process_finalized) {
		/* Finds what is used now, which a destructor may have changed. */
		mark_used_objects();

		/* Takes the unused object initialized last. */
		for (object = initialization_tail; object != NULL; object = object->init_prev) {
			/* One not marked is used by nothing. */
			if (object->lookup_mark != lookup_generation)
				break;
		}

		/* Runs its destructors, then looks again. */
		if (object != NULL) {
			finalize_unused_object(object);
			continue;
		}

		/*
		 * All destructors have ended.  A debugger is told before the
		 * unused objects go, while their names and mappings are still
		 * there to be read.
		 */
		debug_state_change(RT_DELETE);
		for (i = 0; i < object_count; i++) {
			/* Takes each object in use that nothing uses off the list. */
			object = object_at(i);
			if (object->active && object->lookup_mark != lookup_generation)
				debug_map_remove(object);
		}
		debug_state_change(RT_CONSISTENT);

		/* Unmaps them and frees their slots. */
		for (i = 0; i < object_count; i++) {
			/* The same objects as above; the marks are unchanged. */
			object = object_at(i);
			if (object->active && object->lookup_mark != lookup_generation)
				release_object(object);
		}

		break;
	}

	unload_thread = 0;
}

/*
 * Marks every object that something still uses (lookup_mark): the program, what
 * is held or never unloaded, and whatever those need or are bound to, objects
 * on their way out among them.  Under the loader lock.
 */
static void
mark_used_objects(
	void)
{
	struct rtld_object *object;
	struct rtld_object *last;
	struct rtld_binding *binding;
	unsigned i;

	/* The walk starts at the program, which is never unloaded. */
	lookup_generation_next();
	main_object->lookup_mark = lookup_generation;
	main_object->lookup_next = NULL;
	last = main_object;

	/* Adds every object a handle, a hold or a promise to stay keeps. */
	for (i = 0; i < object_count; i++) {
		/* A free slot holds nothing. */
		object = object_at(i);
		if (!object->active)
			continue;

		/* Held or never unloaded. */
		if (object->permanent || object->direct_refs != 0)
			last = mark_add(object, last);
	}

	/* Takes each object of the walk, those added by the loop included. */
	for (object = main_object; object != NULL; object = object->lookup_next) {
		/* Adds what it names. */
		for (i = 0; i < object->needed_count; i++)
			last = mark_add(object->needed[i], last);

		/* Adds what its references are bound to. */
		for (binding = object->bindings; binding != NULL; binding = binding->next)
			last = mark_add(binding->target, last);
	}
}

/*
 * Puts an object at the end of the walk of mark_used_objects(), once, and
 * returns the walk's new end.
 */
static struct rtld_object *
mark_add(
	struct rtld_object *object,
	struct rtld_object *last)
{
	/* A dependency not filled in yet names nothing. */
	if (object == NULL)
		return last;

	/* One marked already is in the walk. */
	if (object->lookup_mark == lookup_generation)
		return last;

	object->lookup_mark = lookup_generation;
	object->lookup_next = NULL;
	last->lookup_next = object;

	/* The new end of the walk. */
	return object;
}

/*
 * Runs the destructors of an object nothing uses, having taken it out of the
 * global scope and the initialization order; it stays mapped until the
 * destructors of every unused object have ended.  Entered and left with the
 * loader lock held, which is let go for the destructors.
 */
static void
finalize_unused_object(
	struct rtld_object *object)
{
	rtld_exit_finalizer finalizer;
	uintptr_t handle_address;

	/* No lookup finds it from now on, and exit() does not finalize it too. */
	object->unloading = 1;
	global_scope_remove(object);
	remove_initialization_record(object);

	/*
	 * The C library runs the object's exit handlers -- its atexit()
	 * functions and its C++ static objects' destructors -- before its
	 * own destructors, as exit() runs them before the loader's
	 * teardown; after the unmapping they would call nothing.
	 */
	finalizer = exit_handler_finalizer();
	handle_address = object_header_address(object);

	/* Application callbacks may recursively use the loader. */
	loader_unlock();

	if (finalizer != NULL)
		finalizer((void *)handle_address);
	finalize_object_unlocked(object);

	loader_lock();

	/* The objects of its group search it no more. */
	forget_group(object);
}

/*
 * Gives each object whose group is that of an object on its way out a group of
 * its own, itself and what it needs.  Under the loader lock.
 */
static void
forget_group(
	struct rtld_object *object)
{
	struct rtld_object *member;
	unsigned i;

	/* Looks at every object of the process. */
	for (i = 0; i < object_count; i++) {
		/* A free slot has no group. */
		member = object_at(i);
		if (!member->active)
			continue;

		/* One that searched the object's group. */
		if (member->group == object)
			member->group = member;
	}
}

/*
 * Unmaps an object nothing uses, frees its TLS blocks and its binding records,
 * and clears its slot.  Runs no code of the program.  Under the loader lock.
 */
static void
release_object(
	struct rtld_object *object)
{
	struct rtld_object_tables tables;
	struct rtld_tls_module *module;
	struct rtld_binding *binding;
	struct __rtld_tcb *tcb;
	intptr_t result;
	unsigned i;

	/* dl_iterate_phdr, which takes no lock, passes it over from now on. */
	__atomic_store_n(&object->active, 0U, __ATOMIC_RELEASE);

	/* Frees each thread's block of its TLS module, and the module. */
	if (object->tls_module_id != 0) {
		module = tls_module_at(object->tls_module_id);
		for (tcb = rtld_threads; tcb != NULL; tcb = tcb->rtld_next) {
			/* A thread that reached the module's block holds one. */
			if (tcb->dtv != NULL &&
			    object->tls_module_id < tcb->dtv_count &&
			    tcb->dtv[object->tls_module_id] != NULL) {
				free_tls_block(module, tcb->dtv[object->tls_module_id]);
				tcb->dtv[object->tls_module_id] = NULL;
				tcb->dtv_generation = tls_generation + 1U;
			}
		}
		module->active = 0;
		module->owner = NULL;
		module->init_image = NULL;
		tls_generation++;
	}

	/*
	 * Every removed object counts, with TLS or without, but one
	 * of a load that failed was never counted as added.
	 */
	if (!object->loading)
		rtld_object_removals++;

	/* Unmaps its segments, the last mapped first. */
	for (i = object->mapping_count; i != 0; i--) {
		result = syscall6(KERN_SYS_munmap, object->mapping_start[i - 1U],
		    object->mapping_size[i - 1U], 0, 0, 0, 0);
		if (raw_error(result))
			rtld_fatal("cannot unmap shared object");
	}

	/* An object still mapped keeps no group through this slot. */
	forget_group(object);

	/* Returns its binding records to the free list. */
	while (object->bindings != NULL) {
		binding = object->bindings;
		object->bindings = binding->next;
		binding->next = bindings_free;
		bindings_free = binding;
	}

	/* Clears the slot, keeping its tables to release after the clearing. */
	object_tables_take(object, &tables);
	object_clear(object);
	object_tables_release(&tables);
}

/* Supports the remove initialization record operation. */
static void
remove_initialization_record(
	struct rtld_object *object)
{
	/* An object not on the list has nothing to remove. */
	if (object != initialization_head && object->init_prev == NULL)
		return;

	/* Unlinks the object from the one before it, or from the head. */
	if (object->init_prev != NULL)
		object->init_prev->init_next = object->init_next;
	else
		initialization_head = object->init_next;

	/* Unlinks it from the one after it, or from the tail. */
	if (object->init_next != NULL)
		object->init_next->init_prev = object->init_prev;
	else
		initialization_tail = object->init_prev;

	/* Marks it off the list, so a second removal does nothing. */
	object->init_prev = NULL;
	object->init_next = NULL;
}

/* Supports the finalize object unlocked operation. */
static void
finalize_object_unlocked(
	struct rtld_object *object)
{
	size_t i;

	/* Checks the current object. */
	if (!object->initialized)
		return;

	/* Continue while the operation condition remains true. */
	object->initialized = 0;
	i = object->fini_count;
	while (i != 0) {
		i--;

		/* Checks the current object. */
		if (object->fini_array[i] != 0)
			((void (*)(void))object->fini_array[i])();
	}

	/* Checks the current object. */
	if (object->fini != 0)
		((void (*)(void))object->fini)();
}

/*
 * Finds the address of an object's ELF header in memory: the start of the
 * load segment that maps the file from its first byte.  It is what the
 * linker gives the object as its __dso_handle, the handle the C library
 * files the object's exit handlers under.
 */
static uintptr_t
object_header_address(
	const struct rtld_object *object)
{
	unsigned i;

	/* Finds the load segment that begins at the file's first byte. */
	for (i = 0; i < object->phnum; i++) {
		/* Skips a segment that does not map the header, an empty one included. */
		if (object->phdr[i].p_type != PT_LOAD ||
		    object->phdr[i].p_memsz == 0 ||
		    object->phdr[i].p_offset != 0)
			continue;

		/* The header lies at the segment's start. */
		return object->base + (uintptr_t)object->phdr[i].p_vaddr;
	}

	/* An object without one is named by its load base. */
	return object->base;
}

/*
 * Finds the C library's __cxa_finalize(), which runs the exit handlers of
 * one object, or NULL when no loaded object has one.  The loader lock is
 * held, and the object being unloaded is no longer searched.
 */
static rtld_exit_finalizer
exit_handler_finalizer(
	void)
{
	uintptr_t address;
	int found;

	/* Looks the function up in the process's objects. */
	address = lookup_global_optional("__cxa_finalize", NULL, &found);
	if (!found || address == 0)
		return NULL;

	/* The function to call with the object's handle. */
	return (rtld_exit_finalizer)address;
}

/*
 * Starts a new dlsym() walk: the marks left by the walks before no longer
 * equal the generation.  When the counter wraps, every mark is cleared so
 * that a mark left long ago cannot pass for the new walk.  The loader lock
 * is held.
 */
static void
lookup_generation_next(
	void)
{
	unsigned i;

	/* Advances to the next walk's number. */
	lookup_generation++;

	/* Clears the old marks once the counter wraps to zero. */
	if (lookup_generation == 0) {
		for (i = 0; i < object_count; i++)
			object_at(i)->lookup_mark = 0;
		lookup_generation = 1;
	}
}

/*
 * Keeps the object whose segments hold an address loaded until
 * rtld_object_drop() releases it, and answers it; NULL when no object holds
 * the address or the object that does is never unloaded.  An object on its
 * way out is held too: one of its destructors may register work in it.
 */
static void *
rtld_object_hold(
	const void *address)
{
	struct rtld_object *object;
	struct rtld_object *holder;
	int contains;
	unsigned i;

	holder = NULL;

	/* Finds the object and counts the hold in one critical section. */
	loader_lock();

	/* Takes the object whose segments hold the address. */
	for (i = 0; i < object_count; i++) {
		/* A free slot holds nothing. */
		object = object_at(i);
		if (!object->active)
			continue;

		/* Stops at the first object that holds the address. */
		contains = object_contains(object, (uintptr_t)address, 1, 0);
		if (contains) {
			holder = object;
			break;
		}
	}

	/* An object that is never unloaded needs no hold. */
	if (holder != NULL && holder->permanent)
		holder = NULL;

	/* The hold counts as a handle does, so the object stays mapped. */
	if (holder != NULL)
		holder->direct_refs++;

	loader_unlock();

	/* The held object, or NULL when nothing has to be released. */
	return holder;
}

/*
 * Releases a hold of rtld_object_hold().  It unloads nothing: the caller is a
 * thread that ends, and a library's destructors may wait for that very thread,
 * or exit() may be running them in another one.  What nothing uses any more
 * goes with the next dlclose() that leaves an object without a handle.
 */
static void
rtld_object_drop(
	void *held)
{
	struct rtld_object *object;

	/* Nothing was held. */
	if (held == NULL)
		return;
	object = held;

	/* Gives up the hold alone; the object stays mapped. */
	loader_lock();

	/* A hold that is not counted breaks the loader's bookkeeping. */
	if (object->direct_refs == 0)
		rtld_fatal("invalid shared-object direct reference");
	object->direct_refs--;

	loader_unlock();
}

/* Supports the rtld dlsym common operation. */
static void *
rtld_dlsym_common(
	void *value,
	const char *name,
	const char *version,
	const void *caller)
{
	struct rtld_handle *handle;
	struct rtld_object *group;
	uintptr_t result;
	int found;

	result = 0;
	found = 0;

	clear_loader_error();

	/* Handles a failed reserved loader symbol operation. */
	if (name == NULL || name[0] == '\0' || reserved_loader_symbol(name)) {
		set_loader_error("invalid symbol name");

		/* Reports that no result is available. */
		return NULL;
	}
	loader_lock();

	/* Searches the global symbol scope when RTLD_DEFAULT is given. */
	if (value == RTLD_DEFAULT) {
		result = lookup_global_optional(name, version, &found);

		/* Then the group of the calling code, for a plug-in's own names. */
		group = NULL;
		if (!found)
			group = caller_group(caller);
		if (group != NULL) {
			lookup_generation_next();
			result = lookup_handle_graph(group, name, version, &found);
		}

		if (!found)
			set_loader_error("symbol not found");
	} else {
		handle = validate_handle(value);

		/* Handles the handle availability. */
		if (handle == NULL) {
			set_loader_error("invalid dynamic-loader handle");
		} else if (handle->main_scope) {
			result = lookup_global_optional(name, version, &found);
		} else {
			lookup_generation_next();
			result = lookup_handle_graph(handle->object, name, version,
						     &found);
		}

		/* Handles the handle availability. */
		if (handle != NULL && !found)
			set_loader_error("symbol not found");
	}
	loader_unlock();

	/* Returns the computed result. */
	return found ? (void *)result : NULL;
}

/* Supports the validate handle operation. */
static struct rtld_handle *
validate_handle(
	void *value)
{
	struct rtld_handle_chunk *chunk;
	uintptr_t address;
	uintptr_t first;
	uintptr_t end;
	struct rtld_handle *handle;

	/* The chunk whose slots the address falls on, at a slot's start. */
	address = (uintptr_t)value;
	handle = NULL;
	for (chunk = &handle_chunk_first; chunk != NULL; chunk = chunk->next) {
		/* Takes the address when it is one of this chunk's slots. */
		first = (uintptr_t)&chunk->slots[0];
		end = (uintptr_t)&chunk->slots[RTLD_HANDLE_CHUNK];
		if (address >= first && address < end &&
		    (address - first) % sizeof(chunk->slots[0]) == 0) {
			handle = (struct rtld_handle *)value;
			break;
		}
	}

	/* Not a handle this loader gave. */
	if (handle == NULL)
		return NULL;


	/* Handles the object availability. */
	if (handle->magic != RTLD_HANDLE_MAGIC || !handle->active ||
	    handle->references == 0 || handle->generation == 0 ||
	    handle->object == NULL || !handle->object->active ||
	    handle->object->unloading)

		/* Reports that no result is available. */
		return NULL;

	/* Returns the computed result. */
	return handle;
}

/*
 * Finds the group of the code at an address: that of the object whose segments
 * hold it, or NULL.  An object being unloaded counts, so that its destructors
 * still reach what it needs.  The caller holds the loader lock.
 */
static struct rtld_object *
caller_group(
	const void *caller)
{
	struct rtld_object *object;
	unsigned i;
	int contains;

	/* A call that does not say where it came from has no group. */
	if (caller == NULL)
		return NULL;

	/* Looks for the object that holds the address. */
	for (i = 0; i < object_count; i++) {
		object = object_at(i);
		if (!object->active)
			continue;

		contains = object_contains(object, (uintptr_t)caller, 1, 0);
		if (contains)
			return object->group;
	}

	/* The address is in no object. */
	return NULL;
}

/* Supports the lookup global optional operation. */
static uintptr_t
lookup_global_optional(
	const char *name,
	const char *version,
	int *found)
{
	uintptr_t function_result;
	struct rtld_symbol_name symbol_name;
	struct rtld_object *object;
	Elf_Sym *symbol;

	*found = 0;
	symbol_name.name = name;
	symbol_name.hashed = 0;
	symbol_name.unversioned = NULL;

	/* Takes the first definition in the global scope, in its order. */
	for (object = global_first; object != NULL; object = object->global_next) {
		symbol = lookup_for_request(object, &symbol_name, version);
		if (symbol != NULL) {
			*found = 1;
			function_result = requested_address(object, symbol);

			/* The address of the definition. */
			return function_result;
		}
	}

	/* No object of the global scope defines the name. */
	return 0;
}

/*
 * Looks a name up in the object of a handle and in the objects it needs.
 *
 * POSIX asks dlsym() for dependency order, which is breadth first: the object,
 * the libraries it names, and then the ones those name in turn.  Each object is
 * searched when the walk reaches it and then puts what it names at the end, once
 * however many objects name it.  The caller holds the loader lock and has
 * started a new walk with lookup_generation_next().
 */
static uintptr_t
lookup_handle_graph(
	struct rtld_object *object,
	const char *name,
	const char *version,
	int *found)
{
	struct rtld_symbol_name symbol_name;
	struct rtld_object *current;
	struct rtld_object *last;
	uintptr_t address;
	Elf_Sym *symbol;

	symbol_name.name = name;
	symbol_name.hashed = 0;
	symbol_name.unversioned = NULL;

	/* The walk holds the object of the handle alone at first. */
	object->lookup_mark = lookup_generation;
	object->lookup_next = NULL;
	last = object;

	/* Takes each object of the walk, those added by the loop included. */
	for (current = object; current != NULL; current = current->lookup_next) {
		/* Stops at the first definition. */
		symbol = lookup_for_request(current, &symbol_name, version);
		if (symbol != NULL) {
			*found = 1;
			address = requested_address(current, symbol);
			return address;
		}

		/* Adds the libraries it names to the end of the walk. */
		last = lookup_walk_extend(current, last);
	}

	/* None of them defines the name. */
	return 0;
}

/*
 * Puts the libraries an object names at the end of a walk, in the order it
 * names them, once however many objects name one, and returns the walk's new
 * end.
 */
static struct rtld_object *
lookup_walk_extend(
	struct rtld_object *current,
	struct rtld_object *last)
{
	struct rtld_object *needed;
	unsigned i;

	/* Takes each library the object names. */
	for (i = 0; i < current->needed_count; i++) {
		/* Passes over one that is in the walk already, or on its way out. */
		needed = current->needed[i];
		if (!needed->active ||
		    needed->unloading ||
		    needed->lookup_mark == lookup_generation)
			continue;

		/* Puts it after the last one. */
		needed->lookup_mark = lookup_generation;
		needed->lookup_next = NULL;
		last->lookup_next = needed;
		last = needed;
	}

	/* The last object of the walk now. */
	return last;
}

/*
 * Links an object and everything it needs, breadth first, through lookup_next:
 * the group of a dlopen() of the object.  The list holds until the next walk
 * starts.  The caller holds the loader lock.
 */
static void
lookup_group(
	struct rtld_object *object)
{
	struct rtld_object *current;
	struct rtld_object *last;

	/* The walk holds the object alone at first. */
	lookup_generation_next();
	object->lookup_mark = lookup_generation;
	object->lookup_next = NULL;
	last = object;

	/* Takes each object of the walk, those added by the loop included. */
	for (current = object; current != NULL; current = current->lookup_next)
		last = lookup_walk_extend(current, last);
}

/*
 * Adds an object at the end of the global scope, unless it is there already.
 * The loader is searched after every scope, never at a place in one.
 */
static void
global_scope_add(
	struct rtld_object *object)
{
	/* Leaves the loader out, even when a program opens it by name. */
	if (object == interpreter_object)
		return;

	/* One already there keeps its place. */
	if (object->global)
		return;

	/* Links it after the last one, or makes it the first. */
	object->global = 1;
	object->global_next = NULL;
	if (global_last != NULL)
		global_last->global_next = object;
	else
		global_first = object;
	global_last = object;
}

/*
 * Adds an object and what it needs to the global scope, breadth first.  It
 * starts a walk, so it may not be called while relocation_group is set.
 */
static void
global_scope_add_group(
	struct rtld_object *object)
{
	struct rtld_object *member;

	/* Links the group, then takes each object of it in order. */
	lookup_group(object);
	for (member = object; member != NULL; member = member->lookup_next)
		global_scope_add(member);
}

/*
 * Takes an object out of the global scope, if it is there.
 */
static void
global_scope_remove(
	struct rtld_object *object)
{
	struct rtld_object *current;
	struct rtld_object *previous;

	/* One that never joined has no place to leave. */
	if (!object->global)
		return;

	/* Finds the object before it, none for the first. */
	previous = NULL;
	for (current = global_first; current != object; current = current->global_next)
		previous = current;

	/* Links the objects around it to each other. */
	if (previous != NULL)
		previous->global_next = object->global_next;
	else
		global_first = object->global_next;
	if (global_last == object)
		global_last = previous;

	object->global = 0;
	object->global_next = NULL;
}

/*
 * Finds the definition a reference binds to: the first in the global scope,
 * then, while dlopen() binds what it loaded, the first in its group.  The
 * loader's own definitions are left to the caller.  *owner is set to the object
 * of the definition when there is one.  The caller holds the loader lock, or no
 * other thread exists yet.
 */
static Elf_Sym *
find_definition(
	struct rtld_symbol_name *symbol_name,
	const char *version,
	struct rtld_object **owner)
{
	struct rtld_object *object;
	Elf_Sym *symbol;

	/* The global scope, in its order. */
	for (object = global_first; object != NULL; object = object->global_next) {
		symbol = lookup_for_reference(object, symbol_name, version);
		if (symbol != NULL) {
			*owner = object;
			return symbol;
		}
	}

	/* Then the group of the dlopen(), which is empty at any other time. */
	for (object = relocation_group; object != NULL; object = object->lookup_next) {
		/* The global scope was searched already, and the loader comes last. */
		if (object->global || object == interpreter_object)
			continue;

		symbol = lookup_for_reference(object, symbol_name, version);
		if (symbol != NULL) {
			*owner = object;
			return symbol;
		}
	}

	/* No object of the scopes defines it. */
	return NULL;
}

/* Supports the bootstrap relative operation. */
static int
bootstrap_relative(
	uintptr_t base,
	const Elf_Phdr *phdr,
	unsigned phnum)
{
	Elf_Dyn *dynamic;
	size_t dynamic_count, i;
	Elf_Rel *rel;
	size_t relsz, relent;
	Elf_Rela *rela;
	size_t relasz, relaent;
	uintptr_t *where;

	dynamic = NULL;
	dynamic_count = 0;
	rel = NULL;
	relsz = 0;
	relent = sizeof(Elf_Rel);
	rela = NULL;
	relasz = 0;
	relaent = sizeof(Elf_Rela);

	/* Process each element required by the operation. */
	for (i = 0; i < phnum; i++) {
		/* Handles the phdr condition. */
		if (phdr[i].p_type == PT_DYNAMIC) {
			/* Handles the dynamic availability. */
			if (dynamic != NULL ||
			    phdr[i].p_memsz < sizeof(Elf_Dyn))

				/* Reports operation failure. */
				return -1;
			dynamic =
			    (Elf_Dyn *)(base + (uintptr_t)phdr[i].p_vaddr);
			dynamic_count =
			    (size_t)phdr[i].p_memsz / sizeof(Elf_Dyn);
		}
	}

	/* Handles the dynamic availability. */
	if (dynamic == NULL)
		return -1;

	/* Process each remaining element. */
	for (i = 0; i < dynamic_count; i++) {
		/* Handles the dynamic condition. */
		if (dynamic[i].d_tag == DT_NULL)
			break;

		/* Dispatch the selected operation case. */
		switch ((int)dynamic[i].d_tag) {
		case DT_REL:
			rel = (Elf_Rel *)(base +
					  (uintptr_t)dynamic[i].d_un.d_ptr);
			break;
		case DT_RELSZ:
			relsz = (size_t)dynamic[i].d_un.d_val;
			break;
		case DT_RELENT:
			relent = (size_t)dynamic[i].d_un.d_val;
			break;
		case DT_RELA:
			rela = (Elf_Rela *)(base +
					    (uintptr_t)dynamic[i].d_un.d_ptr);
			break;
		case DT_RELASZ:
			relasz = (size_t)dynamic[i].d_un.d_val;
			break;
		case DT_RELAENT:
			relaent = (size_t)dynamic[i].d_un.d_val;
			break;
		default:
			break;
		}
	}

	/* Handles the rel availability. */
	if (i == dynamic_count || (rel != NULL && relent != sizeof(Elf_Rel)) ||
	    (rela != NULL && relaent != sizeof(Elf_Rela)) ||
	    relsz % sizeof(Elf_Rel) != 0 || relasz % sizeof(Elf_Rela) != 0)

		/* Reports operation failure. */
		return -1;

	/* Process each remaining element. */
	for (i = 0; i < relsz / sizeof(Elf_Rel); i++) {
		/* Handles a failed ELF R TYPE operation. */
		if (ELF_R_TYPE(rel[i].r_info) != RTLD_RELATIVE ||
		    ELF_R_SYM(rel[i].r_info) != 0)

			/* Reports operation failure. */
			return -1;
		where = (uintptr_t *)(base + (uintptr_t)rel[i].r_offset);
		*where += base;
	}

	/* Process each remaining element. */
	for (i = 0; i < relasz / sizeof(Elf_Rela); i++) {
		/* Handles a failed ELF R TYPE operation. */
		if (ELF_R_TYPE(rela[i].r_info) != RTLD_RELATIVE ||
		    ELF_R_SYM(rela[i].r_info) != 0)

			/* Reports operation failure. */
			return -1;
		where = (uintptr_t *)(base + (uintptr_t)rela[i].r_offset);
		*where = base + (uintptr_t)rela[i].r_addend;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the setup premapped object operation. */
static void
setup_premapped_object(
	struct rtld_object *object,
	uintptr_t base,
	const Elf_Phdr *phdr,
	unsigned phnum,
	int type)
{
	object->base = base;
	object->type = type;

	/* Handles the phnum condition. */
	if (phnum == 0 || phnum >= PN_XNUM)
		rtld_fatal("invalid pre-mapped program headers");

	/* The headers, then the dynamic section they name. */
	(void)object_set_programs(object, phdr, phnum);
	(void)parse_dynamic(object);
}

/*
 * Reads the calling thread's TLS value, or 0 when it has none (on amd64 a
 * thread without one faults instead, as FS then has no base to read at).
 *
 * The TLS value is what a thread installs (thread_self's SET_TLS, a new
 * thread's thread_create, exec's initial one); the kernel keeps it in the
 * register the processor gives user TLS and restores it at every switch,
 * in signal handlers too.  It is the ABI's thread pointer, from which
 * compiled code reaches the static TLS area: on amd64 FS's base, which
 * user code cannot read directly, but every control block begins with its
 * own address (kern_tls_prefix.self, set by exec, by this loader and by
 * the static C library) and there the pointer is the control block, so
 * %fs:0 is the value; on arm64 TPIDR_EL0, on riscv64 tp and on 32-bit ARM
 * TPIDRURO.  Elsewhere thread_self is asked.  Reading the register costs
 * nothing, where the system call cost every global-dynamic TLS access
 * about 200 ns.  The dynamic process always has a control block before
 * its first code runs: this loader installs one before the entry point,
 * and a new thread gets one at thread_create.  thread_control() finds the
 * control block from the value.
 */
static uintptr_t
thread_pointer(
	void)
{
#if defined(HAL_ARCH_X86_64)
	uintptr_t value;

	/* The control block's first word, its own address. */
	__asm__ volatile("movq %%fs:0, %0" : "=r"(value));

	/* Succeeded: the thread pointer. */
	return value;
#elif defined(HAL_ARCH_ARM64)
	uintptr_t value;

	/* The thread pointer register. */
	__asm__ volatile("mrs %0, tpidr_el0" : "=r"(value));

	/* Succeeded: the thread pointer. */
	return value;
#elif defined(HAL_ARCH_RISCV64)
	uintptr_t value;

	/* The thread pointer register, which the kernel sets for every thread. */
	__asm__ volatile("mv %0, tp" : "=r"(value));

	/* Succeeded: the thread pointer. */
	return value;
#elif defined(HAL_ARCH_ARMV7)
	uintptr_t value;

	/* TPIDRURO, which the kernel sets for every thread and user code only reads. */
	__asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(value));

	/* Succeeded: the thread pointer. */
	return value;
#else
	intptr_t value;

	/* The kernel's record of the thread pointer. */
	value = syscall6(KERN_SYS_thread_self, KERN_THREAD_SELF_GET_TLS, 0, 0, 0, 0, 0);
	if (raw_error(value))
		return 0;

	/* Succeeded: the thread pointer, 0 when the thread has none. */
	return (uintptr_t)value;
#endif
}

/*
 * Finds the calling thread's control block from its TLS value, or reports
 * NULL when the thread has none.
 */
static struct __rtld_tcb *
thread_control(
	void)
{
	uintptr_t control;

	/* The control block below the thread pointer, or at it on x86. */
	control = kern_tls_control_from_pointer(thread_pointer());

	/* Reports the control block, NULL for a thread without one. */
	return (struct __rtld_tcb *)control;
}

/*
 * Finds the control block of a TLS value that thread_self reported, or
 * reports NULL for a failed call and for a thread without one.
 */
static struct __rtld_tcb *
control_of_value(
	intptr_t value)
{
	uintptr_t control;

	/* A failed call reports no control block. */
	if (raw_error(value))
		return NULL;

	/* The control block below the thread pointer, or at it on x86. */
	control = kern_tls_control_from_pointer((uintptr_t)value);

	/* Reports the control block, NULL for a thread without one. */
	return (struct __rtld_tcb *)control;
}
