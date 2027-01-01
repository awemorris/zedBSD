/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The system services of the operating-system layer that are neither
 * files, sockets nor clocks: aligned memory, reserved address space, memory
 * for machine code, the system's random bytes, thread names, loading a shared
 * library at run time, the names the engine gives the system to web pages,
 * and where the bundled data lives.
 *
 * os-system-posix.c and os-system-win32.c implement it; the conventions are
 * those of os.h.
 */

#ifndef KEILAND_BROWSER_OS_SYSTEM_H
#define KEILAND_BROWSER_OS_SYSTEM_H

#include "base/os.h"

#include <stddef.h>
#include <stdint.h>

/*
 * A shared library the layer loaded (a POSIX dlopen handle or a Windows
 * HMODULE behind an opaque type).  wb_os_library_open creates it and
 * wb_os_library_close destroys it; it is not shared between opens.
 */
struct wb_os_library;

/*
 * A function looked up in a library.  The caller casts it to the function's
 * real type before calling; the layer never calls it.  It is a function
 * pointer type, not void *, because ISO C does not convert between the two.
 */
typedef void (*wb_os_function)(void);

/*
 * Allocates memory whose address is a multiple of alignment.
 *
 * alignment: a power of two, at least sizeof(void *), at most 65536.
 * size:      bytes; more than 0.
 * memory:    receives the block, or NULL on failure.  Its contents are
 *            unspecified.  It is freed only with wb_os_aligned_free (never
 *            free(): Windows' _aligned_malloc block is not a malloc block).
 * Returns 0, EINVAL (memory NULL, size 0, alignment out of range or not a
 * power of two), ENOMEM.
 * POSIX: posix_memalign.  Windows: _aligned_malloc.
 */
int wb_os_aligned_alloc(size_t alignment, size_t size, void **memory);

/*
 * Frees a block from wb_os_aligned_alloc.  NULL does nothing.
 * POSIX: free.  Windows: _aligned_free.
 */
void wb_os_aligned_free(void *memory);

/*
 * Reserves address space that holds nothing yet: no access, no commit
 * charge.  wb_os_commit makes its first bytes usable and wb_os_release
 * gives it all back.  The block never moves.
 *
 * size:   bytes; more than 0 (rounded up to whole pages).
 * memory: receives the block (page aligned), or NULL on failure.
 * Returns 0, EINVAL (memory NULL, size 0), ENOMEM.
 * POSIX: mmap PROT_NONE, private and anonymous.  Windows: VirtualAlloc
 * MEM_RESERVE.
 */
int wb_os_reserve(size_t size, void **memory);

/*
 * Commits bytes of a reserved block: they become readable and writable and
 * read as zero until written.  Bytes already committed stay as they are.
 *
 * memory: a block from wb_os_reserve or wb_os_code_reserve.
 * offset: where the bytes start in the block (rounded down to a page).
 * size:   bytes; more than 0 (the end is rounded up to a page); offset and
 *         size stay within the reserved size.
 * Returns 0, EINVAL (memory NULL, size 0), ENOMEM (the system would not
 * commit them; nothing changed).
 * POSIX: mprotect PROT_READ | PROT_WRITE.  Windows: VirtualAlloc MEM_COMMIT.
 */
int wb_os_commit(void *memory, size_t offset, size_t size);

/*
 * Releases a block from wb_os_reserve or wb_os_code_reserve, committed bytes
 * and all.  NULL does nothing.  The caller is done with the block even when
 * the system does not take it back now: the layer tries again at the next
 * releases (POSIX).
 *
 * size: the size given to wb_os_reserve or wb_os_code_reserve.
 * POSIX: munmap.  Windows: VirtualFree MEM_RELEASE.
 */
void wb_os_release(void *memory, size_t size);

/*
 * Memory for machine code the program writes and then runs (a just-in-time
 * compiler's).  A page is never writable and executable at once.  The
 * memory is one reserved block that never moves: wb_os_code_reserve gives
 * address space with no access and no commit charge; wb_os_commit makes
 * pages of it readable and writable (zero-filled); wb_os_code_seal makes
 * written pages readable and executable, not writable, and makes what was
 * written visible to instruction fetch on every processor; there is no way
 * back to writable but wb_os_code_decommit, which gives pages back to the
 * reserved state, contents and commit charge and all; wb_os_release gives
 * the whole block back.  wb_os_commit is never called on sealed pages (on
 * POSIX it would make them writable again).
 */

/*
 * 1 when the layer can give such memory on this system, 0 when it has no
 * way (other POSIX systems).
 */
int wb_os_code_supported(void);

/*
 * The granule of wb_os_commit, wb_os_code_seal and wb_os_code_decommit, in
 * bytes (a power of two).
 */
size_t wb_os_code_page_size(void);

/*
 * Reserves size bytes of address space for code: no access, no commit
 * charge.
 *
 * size:   bytes; a multiple of the page size, more than 0.
 * anchor: an address the block is to be near, or NULL for anywhere.
 * reach:  how far a call of the code reaches, 0 for anywhere: the whole block
 *         is to lie within reach less WB_OS_CODE_NEAR_MARGIN of anchor.
 * memory: receives the block (page aligned), or NULL on failure.
 * Returns 0, EINVAL (memory NULL, size 0 or not a multiple of the page
 * size), ENOMEM (no address space), ENOTSUP (wb_os_code_supported is 0).
 *
 * The addresses anchor + n * step and anchor - n * step (n from 1 to
 * WB_OS_CODE_NEAR_TRIES, step the larger of size and reach / 16) are tried,
 * without MAP_FIXED, which would break a mapping that is there; when none
 * gives a block near enough, any address is taken.
 * zedBSD: mmap PROT_NONE, MAP_ANON | MAP_PRIVATE.
 * Linux: mmap PROT_NONE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE.
 * Windows: VirtualAlloc MEM_RESERVE, PAGE_NOACCESS.
 * The block is committed with wb_os_commit and released with wb_os_release.
 */
int wb_os_code_reserve(size_t size, const void *anchor, uint64_t reach, void **memory);

/*
 * Tells whether a block of code memory lies near enough to anchor for a call
 * that reaches reach: every byte within reach less WB_OS_CODE_NEAR_MARGIN of
 * anchor, rounded down to the granule the addresses are tried at, the test
 * wb_os_code_reserve takes a block near anchor by.  0 also for no anchor and
 * for a reach the margin takes.
 */
int wb_os_code_near(const void *block, size_t size, const void *anchor, uint64_t reach);

/* How much less than a call's reach the block near an address lies, and the tries each side. */
#define WB_OS_CODE_NEAR_MARGIN	(32U * 1024U * 1024U)
#define WB_OS_CODE_NEAR_TRIES	7U

/*
 * Makes [start, start + size) of a reserved block, committed and written,
 * readable and executable, not writable, and synchronizes instruction fetch
 * with its contents.
 *
 * start, size: multiples of the page size; size more than 0.
 * Returns 0, EINVAL, ENOMEM (the system could not split its records, or
 * held the range for a moment: try again later), EACCES (the system's
 * policy refuses executable memory).
 * POSIX: mprotect PROT_READ | PROT_EXEC, then PORTABLE_CLEAR_CACHE.
 * Windows: VirtualProtect PAGE_EXECUTE_READ, then FlushInstructionCache.
 */
int wb_os_code_seal(void *start, size_t size);

/*
 * Gives [start, start + size) of a reserved block back to the reserved
 * state: its contents and its commit charge go; the addresses stay reserved
 * for the block.
 *
 * start, size: multiples of the page size; size more than 0.
 * Returns 0, EINVAL, ENOMEM (nothing changed: no memory, or the system held
 * the range for a moment; try again later).
 * zedBSD: mmap PROT_NONE, MAP_FIXED | MAP_ANON | MAP_PRIVATE over the range
 * (mprotect to PROT_NONE would keep the commit charge).
 * Linux: the same with MAP_NORESERVE added.
 * Windows: VirtualFree MEM_DECOMMIT.
 */
int wb_os_code_decommit(void *start, size_t size);

/*
 * The address of sealed code as a function to call.  The caller casts it to
 * its real type; ISO C has no conversion from an object pointer.
 */
wb_os_function wb_os_code_entry(void *address);

/*
 * The table that tells the system how to unwind the functions of a block of
 * code memory: where each begins and ends and where its unwind data is, in the
 * block after its code.  Windows walks a stack through a function, and
 * delivers an exception past it, by such a table; the other systems need none.
 *
 * A table belongs to one block and is used by one thread at a time.  An entry
 * is added once the function is written and before it runs.  Each function
 * takes at least 64 bytes of the block with its unwind data.
 */
struct wb_os_code_unwind;

/*
 * Makes the table of the block at base, a reservation of size bytes.
 *
 * Returns 0 with the table in *table, or with NULL there where the system
 * needs none (the other functions take the NULL and do nothing); ENOTSUP when
 * the system cannot take one (no code may run from the block); ENOMEM; or
 * EINVAL (no block, a size of 0 or past 32 bits, table NULL).
 */
int wb_os_code_unwind_open(void *base, size_t size, struct wb_os_code_unwind **table);

/*
 * Adds a function's entry: the offsets from the block's base where it begins
 * and ends and where its unwind data is.
 *
 * begin: not below the last entry's end.
 * info:  a multiple of 4.
 * Returns 0; ENOMEM (nothing added); EINVAL (offsets out of order, out of the
 * block or not aligned); or ENOTSUP (the table is closed to adds).
 */
int wb_os_code_unwind_add(struct wb_os_code_unwind *table, size_t begin, size_t end, size_t info);

/*
 * Forgets every entry: the block's code is gone.  A failure leaves the table
 * closed to adds.
 */
void wb_os_code_unwind_reset(struct wb_os_code_unwind *table);

/* Gives the table back; before the block is released. */
void wb_os_code_unwind_close(struct wb_os_code_unwind *table);

/*
 * Fills bytes with random bytes from the system's cryptographically secure
 * generator (for crypto.getRandomValues and randomUUID).
 *
 * bytes:  length bytes to fill; may be NULL only when length is 0.
 * length: any size, including 0 (which does nothing and succeeds).
 * Returns 0, EINVAL (bytes NULL with length above 0), EIO (the generator
 * failed; bytes may then hold anything).  Never fills with a predictable
 * fallback.
 * POSIX: reads /dev/urandom (as the engine does today), retrying short
 * reads and EINTR.  Windows: BCryptGenRandom with
 * BCRYPT_USE_SYSTEM_PREFERRED_RNG, in pieces of at most ULONG_MAX bytes.
 */
int wb_os_random(void *bytes, size_t length);

/*
 * Loads the first library of a list that the system can load.
 *
 * names:   NULL-terminated array of file names (no directory), tried in
 *          order; not NULL and not empty.
 * library: receives the library, or NULL on failure.
 * Returns 0, EINVAL (names or library NULL, names empty or a name empty),
 * ENOENT (no name could be loaded), ENOMEM.
 * POSIX: dlopen(name, RTLD_NOW | RTLD_LOCAL) (a library's own dependencies
 * are loaded by the system through its DT_NEEDED entries, so local is
 * enough for libssl over libcrypto).  Windows: LoadLibraryExW with
 * LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32 only
 * (never the current directory or PATH), so a planted DLL is not loaded.
 */
int wb_os_library_open(const char *const *names, struct wb_os_library **library);

/*
 * Looks up a function in a loaded library.
 *
 * library: from wb_os_library_open; not NULL.
 * name:    the exported name; not NULL.
 * Returns the function, or NULL when the library does not export it (or an
 * argument is NULL).
 */
wb_os_function wb_os_library_symbol(struct wb_os_library *library, const char *name);

/*
 * Unloads a library and frees it.  NULL does nothing.  Functions looked up
 * in it must not be called afterwards.
 */
void wb_os_library_close(struct wb_os_library *library);

/*
 * The value of navigator.platform: POSIX gives "Linux" and the processor
 * ("Linux x86_64", from the compiler's target, what browsers on Linux
 * report); Windows gives "Win32" on every processor (what browsers on
 * Windows report).
 * Returns a static string; never NULL.
 */
const char *wb_os_platform_name(void);

/*
 * The system part of the User-Agent (the text between the first
 * parentheses): POSIX gives "X11; Linux" and the processor ("X11; Linux
 * x86_64", the same processor navigator.platform names); Windows gives
 * "Windows NT 10.0; Win64; x64" on every processor (what browsers on
 * Windows send, arm64 included).
 * Returns a static string; never NULL.
 */
const char *wb_os_user_agent_system(void);

/*
 * Writes the operating system's release number as "major.minor.patch" into
 * buffer.
 *
 * buffer: size bytes; receives NUL-terminated ASCII, or an empty string on
 *         failure.
 * size:   capacity of buffer in bytes, at least 1.
 * Returns 0 on Linux when the release was read, ENOTSUP when the system
 * is not Linux (buffer holds an empty string), EINVAL (buffer NULL or
 * size 0), ERANGE (the release does not fit; buffer holds an empty string),
 * or EIO (reading or parsing the Linux release failed; buffer holds an
 * empty string).
 */
int wb_os_system_release(char *buffer, size_t size);

/*
 * Writes the language the user's system names into buffer, as the system
 * spells it (a POSIX locale name such as "ja_JP.UTF-8", or a Windows locale
 * name such as "ja-JP"), for the engine to normalize.
 *
 * POSIX: the first of LC_ALL, LC_MESSAGES and LANG that is not empty; the
 * locale "C", "POSIX" or one starting with "C." names no language.
 * Windows: GetUserDefaultLocaleName.
 * buffer: receives the NUL-terminated name.
 * size:   its capacity in bytes, at least 1.
 * Returns 0, EINVAL (buffer NULL or size 0), ENOENT (the system names no
 * language) or ERANGE (the name does not fit).
 */
int wb_os_language(char *buffer, size_t size);

/*
 * Writes the directory of the bundled read-only data (fonts, pages) into
 * buffer, without a trailing separator.
 *
 * buffer: size bytes; receives NUL-terminated UTF-8.
 * size:   bytes at buffer; must be more than 0.
 * Returns 0, EINVAL (buffer NULL or size 0), ERANGE (the path and its NUL
 * do not fit; buffer then holds an empty string), EILSEQ, EIO.
 * POSIX: KEILAND_DATADIR of userland/desktop/paths.h, unchanged.
 * Windows: the directory of the running .exe (GetModuleFileNameW of NULL)
 * followed by "\\share".
 */
int wb_os_data_directory(char *buffer, size_t size);

/*
 * Reports the bytes the process's C library allocator has handed out and
 * not taken back (*bytes), and those it has from the system (*mapped), which
 * the free ones it keeps make more.  Returns 0, or ENOTSUP when the system's
 * C library does not tell it (both are then 0).
 * POSIX: mallinfo2 of the GNU C library (2.33 or later); ENOTSUP elsewhere.
 * Windows: ENOTSUP.
 */
int wb_os_heap_in_use(size_t *bytes, size_t *mapped);

/*
 * Reports the bytes of physical memory the machine has (*bytes).  Returns 0,
 * or ENOTSUP when the system does not tell it (*bytes is then 0).
 * POSIX: sysconf's _SC_PHYS_PAGES and _SC_PAGESIZE, where defined.
 * Windows: GlobalMemoryStatusEx.
 */
int wb_os_physical_memory(uint64_t *bytes);

/*
 * Reports the processors the system has online (*count).  Returns 0, or
 * ENOTSUP when the system does not tell it (*count is then 0).
 * POSIX: sysconf's _SC_NPROCESSORS_ONLN, where defined.
 * Windows: GetSystemInfo's dwNumberOfProcessors.
 */
int wb_os_processor_count(unsigned *count);

/*
 * Reports the processors this process may run on (*count): the processors of its affinity, else the processors online.
 * Returns 0, or what wb_os_processor_count returns.
 * Linux: sched_getaffinity.  Windows: the process's affinity mask.  Other systems: wb_os_processor_count.
 */
int wb_os_processor_usable(unsigned *count);

/*
 * The number the system knows this process by, as the tools that watch it
 * show it.
 * POSIX: getpid.  Windows: GetCurrentProcessId.
 */
unsigned long wb_os_process_id(void);

#endif
