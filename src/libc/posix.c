/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD C library posix support.
 */

#include "syscall.h"
#include "account-internal.h"
#include "environment-internal.h"
#include "timezone-internal.h"
#include "sysconf-internal.h"
#include "src/libc/heap.h"
#include "src/libc/stdio-internal.h"
#include "include/libc/sandbox.h"

#include <uapi/auxv.h>
#include <uapi/dirent.h>
#include <uapi/fcntl.h>
#include <uapi/syscall.h>
#include <uapi/thread.h>
#include <sys/file.h>
#include <sys/random.h>
#include <uapi/system.h>
#include <uapi/mountinfo.h>
#include <sys/sysctl.h>
#include <uapi/process.h>
#include <uapi/netif.h>
#include <uapi/route.h>
#include <rtld-abi.h>
#include <dirent.h>
#include <devctl.h>
#include <aio.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <limits.h>
#include <mntent.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdio_ext.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/cachectl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/quota.h>
#include <sys/snapshot.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <netinet/in.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

char *optarg;
int opterr = 1;
int optind = 1;
int optopt;
int optreset;

/*
 * The two addresses of the second family that every implementation
 * publishes by name.  Nothing carries the protocol, but a program that
 * names them is compiled and linked here as it is anywhere else.
 */
const struct in6_addr in6addr_any = IN6ADDR_ANY_INIT;
const struct in6_addr in6addr_loopback = IN6ADDR_LOOPBACK_INIT;

/* The file uname reads the release from (ws129-p003), and the most of it read. */
#define UNAME_OS_RELEASE	"/etc/os-release"
#define UNAME_OS_RELEASE_SIZE	2048U

/*
 * The most entries (null included) of an exec argument vector that exec_varargs
 * and exec_with_shell build on the stack.  A longer vector is built in an
 * anonymous mapping instead, so the stack of a caller never has to hold a
 * vector as large as the kernel accepts.
 */
#define EXEC_VECTOR_STACK_ITEMS 64U

static unsigned secure_execution;

/*
 * How many threads of the program have not ended, the main thread included and
 * the one that joins detached threads not (pthread.c).  The last one stays
 * counted while it runs exit(), so the count never falls below one.
 */
volatile uint32_t __libc_program_threads __attribute__((visibility("hidden"))) = 1U;
extern void __pthread_cancel_point(void) __attribute__((weak));
extern int __pthread_wait_cancelable(void) __attribute__((weak));
extern void __pthread_fork_prepare(void) __attribute__((weak));
extern void __pthread_fork_parent(void) __attribute__((weak));
extern void __pthread_fork_child(void) __attribute__((weak));
extern void __pthread_run_thread_objects(void) __attribute__((weak));
extern void __libc_sigev_fork_child(void) __attribute__((weak));
extern void __stdlib_fork_prepare(void) __attribute__((weak));
extern void __stdlib_fork_parent(void) __attribute__((weak));
extern void __stdlib_fork_child(void) __attribute__((weak));
extern unsigned __libc_threads_created(void) __attribute__((weak));

void __random_fork_lock(void);
void __random_fork_unlock(void);
void __random48_fork_lock(void);
void __random48_fork_unlock(void);
void __locale_fork_lock(void);
void __locale_fork_unlock(void);
void __locale_db_fork_lock(void);
void __locale_db_fork_unlock(void);
void __resolver_fork_lock(void);
void __resolver_fork_unlock(void);
void __resolver_fork_child(void);
void __syslog_fork_child(void);

/*
 * Defaults for the fork hooks of the objects that own a lock or a state of
 * their own.  A static program that does not use such an object does not
 * link it, and then there is nothing to hold.  An object that is linked
 * replaces the default with its own function.
 */
__attribute__((weak)) void
__random_fork_lock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__random_fork_unlock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__random48_fork_lock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__random48_fork_unlock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__locale_fork_lock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__locale_fork_unlock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__locale_db_fork_lock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__locale_db_fork_unlock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__resolver_fork_lock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__resolver_fork_unlock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__resolver_fork_child(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__syslog_fork_child(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

/*
 * The atomic runtime's fork hooks (atomic-runtime.c).  They hold and give
 * back the lock words a port's runtime keeps in the process (i386), and do
 * nothing where the runtime keeps none.
 */
extern void __libc_atomic_fork_prepare(void);
extern void __libc_atomic_fork_parent(void);
extern void __libc_atomic_fork_child(void);
extern void __pthread_initialize_main(void) __attribute__((weak));
#if !defined(KERN_DYNAMIC_LIBC)
/*
 * The function tables of a static program (the ELF gABI's preinit, init
 * and fini arrays).  The link editor defines each pair as the two ends of
 * its output section, and as one address when the program has no such
 * section, so a program without these functions has empty tables.  In a
 * dynamic program the runtime loader runs them instead.
 */
typedef void (*static_table_function)(void);
extern static_table_function __preinit_array_start[];
extern static_table_function __preinit_array_end[];
extern static_table_function __init_array_start[];
extern static_table_function __init_array_end[];
extern static_table_function __fini_array_start[];
extern static_table_function __fini_array_end[];

/*
 * The entries of the fini table not yet run, counted from its start; 0
 * until start-up has finished.  It has no lock: it assumes the program
 * leaves through exit from one thread.
 */
static size_t static_fini_left;
#endif

static uintptr_t process_break;
static int process_break_known;

enum {
	SPAWN_ACTION_CLOSE = 1,
	SPAWN_ACTION_DUP2,
	SPAWN_ACTION_OPEN,
	SPAWN_ACTION_CHDIR,
	SPAWN_ACTION_FCHDIR,
	SPAWN_ACTION_CLOSEFROM,
	SPAWN_ACTION_TCSETPGRP,
};

/* The directory records a stream reads from the kernel in one call. */
#define DIR_BUFFER_RECORDS 16U

/* The directory records posix_getdents reads from the kernel in one call. */
#define GETDENTS_BUFFER_RECORDS 8U

/*
 * A position saved in a stream: the descriptor offset to seek to and the
 * entries to step over from there.  telldir hands out an even number for
 * an offset with nothing to step over, twice the offset, and an odd one
 * for a saved position, twice its number plus one.
 */
struct dir_position {
	off_t offset;
	size_t skip;
};

struct __dir_stream {
	int fd;
	struct dirent current;

	/* Records read from the kernel; those from index to count are unread. */
	size_t count;
	size_t index;

	/* The descriptor offset the buffer was read from, when known. */
	off_t buffer_offset;
	int buffer_known;

	/* The descriptor offset the next read starts from, when known. */
	off_t next_offset;
	int next_known;

	/*
	 * The offset the stream was last opened, rewound or sought at, and
	 * the entries handed out since.
	 */
	off_t anchor_offset;
	int anchor_known;
	size_t ordinal;

	/*
	 * Set once telldir is called: reads take one record a call, so
	 * that every position is an exact offset.
	 */
	int track;

	/*
	 * The positions telldir handed out that are more than an offset,
	 * which seekdir takes by number.
	 */
	struct dir_position *positions;
	size_t position_count;
	size_t position_capacity;

	struct dirent_record buffer[DIR_BUFFER_RECORDS];
};

static volatile uint32_t stream_registry_lock;
static FILE *stream_registry;

enum timezone_rule_kind { TZ_RULE_JULIAN, TZ_RULE_DAY, TZ_RULE_MONTH };
struct timezone_rule {
	enum timezone_rule_kind kind;
	int first, second, third, seconds;
};

/*
 * The lock of the time zone state below and of the public tzname, timezone
 * and daylight.  tzset writes them only under it, and the functions that
 * read them take a copy under it (struct timezone_snapshot) and work on the
 * copy.
 */
static volatile uint32_t timezone_lock;

/*
 * The file that names the system's time zone, which a process whose TZ is
 * not set follows.  It holds the zone's name on its first line.
 */
#ifndef LIBC_TIMEZONE_FILE
#define LIBC_TIMEZONE_FILE "/etc/timezone"
#endif

/* The longest zone name the file may hold, as Settings and account-admin write it. */
#define TIMEZONE_NAME_MAX 64

/*
 * How far from a local time the instants that can name it lie, with a
 * margin: no offset reaches 25 hours.
 */
#define TIMEZONE_PROBE_SPAN 93600

/* How many nanoseconds pass at least between two looks at the file. */
#define TIMEZONE_CHECK_NS 1000000000LL

/*
 * The longest key whose parse is remembered, and the key the state above is
 * the parse of.  The key tells where the text came from and what it was:
 * "E" and the text of TZ, "F" and the name the file holds, or "U" when
 * neither names a zone.  The state starts as the parse of "UTC0", which is
 * what "U" stands for.  A key that does not fit is empty and is never the
 * remembered one.  tzset parses again only when the key is not the
 * remembered one, so that a program whose zone does not change never
 * writes the state after the first call and the zone names that
 * localtime_r hands out stay as they were.
 */
#define TIMEZONE_CACHE_SIZE 128
static char timezone_cached[TIMEZONE_CACHE_SIZE] = "U";

/*
 * What was seen of the file that names the system's time zone, kept under
 * the lock of the state above.  known is 0 until the file was looked at
 * once.  present, dev, ino, size and mtim are what stat said of it at the
 * last look, so that a look that sees the same file does not read it
 * again, and name is the zone name the file held then (empty when it was
 * missing or held no valid name).  checked is the monotonic time of the
 * last look, which keeps a program that asks for the time often from
 * looking at the file more than once a second.
 */
struct timezone_file_state {
	int known;
	int present;
	dev_t dev;
	ino_t ino;
	off_t size;
	struct timespec mtim;
	struct timespec checked;
	char name[TIMEZONE_NAME_MAX + 1];
};
static struct timezone_file_state timezone_file;

/* The time zone state a TZ text parses into; a reader takes a copy of it under the lock. */
struct timezone_snapshot {
	long east;
	long daylight_east;
	int has_daylight;
	struct timezone_rule start;
	struct timezone_rule end;
	char standard[16];
	char daylight[16];

	/*
	 * The zone of the table that TZ or the file named, whose changes
	 * decide the offsets before its rule governs, or NULL when the zone
	 * is a POSIX TZ string of the user's.  The table is constant, so the
	 * pointer stays valid whatever another thread does.
	 */
	const struct zed_tz_zone *zone;
};

/* The program's time zone, and the public names of it (its zone member is not used: each reader sets its own copy's). */
static struct timezone_snapshot timezone_state = {.standard = "UTC", .daylight = "UTC"};
char *tzname[2] = {timezone_state.standard, timezone_state.daylight};
long timezone;
int daylight;

/*
 * How the user heap sizes its mappings and what it gives back.  A
 * 32-bit process has a small address space, so its figures are smaller:
 * a block of a quarter of a mebibyte or more (an eighth on 32 bits) has
 * a mapping of its own, small blocks past the break come from mappings
 * of 32 MiB (4 MiB), and a free end of the break of 1 MiB (256 KiB) or
 * more is given back down to 128 KiB (64 KiB).
 */
#if UINTPTR_MAX > 0xffffffffU
#define USER_HEAP_MAP_THRESHOLD ((size_t)256U * 1024U)
#define USER_HEAP_SEGMENT_SIZE ((size_t)32U * 1024U * 1024U)
#define USER_HEAP_TRIM_THRESHOLD ((size_t)1024U * 1024U)
#define USER_HEAP_TRIM_KEEP ((size_t)128U * 1024U)
#else
#define USER_HEAP_MAP_THRESHOLD ((size_t)128U * 1024U)
#define USER_HEAP_SEGMENT_SIZE ((size_t)4U * 1024U * 1024U)
#define USER_HEAP_TRIM_THRESHOLD ((size_t)256U * 1024U)
#define USER_HEAP_TRIM_KEEP ((size_t)64U * 1024U)
#endif

static struct heap_allocator user_heap;

/*
 * What the user heap may take beyond the end of the break.
 *
 * It is filled when the heap is set up, because the page size comes from the
 * system, and it lives as long as the process: the heap keeps a pointer to it.
 */
static struct heap_memory_ops user_heap_ops;

static intptr_t call(uint32_t number, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5);
static void cancel_point(void);
static unsigned wait_cancel_flag(void);
pid_t __waitpid_nocancel(pid_t pid, int *status, int options);
#if !defined(KERN_DYNAMIC_LIBC)
static void static_table_run(static_table_function *start, static_table_function *end);
static void static_startup_init(void);
static void static_process_fini(void);
#endif
static ssize_t positional_vector_io(int fd, const struct iovec *iov, int count, off_t offset, int writing);
static int ioctl_has_argument(unsigned long request);
static int ttyname_match(const char *path, const struct stat *wanted, char *buffer, size_t size);
static int ttyname_scan(const char *directory, const struct stat *wanted, char *buffer, size_t size);
static int ttyname_is_alias(const char *name);
static int uname_sysctl_string(int leaf, char *dst, size_t dst_size);
static void uname_release(struct utsname *name);
static void uname_field(const char *text, const char *key, char *value, size_t size);
static struct __spawn_action *spawn_action_add(posix_spawn_file_actions_t *actions);
static int posix_spawn_common(pid_t *result, const char *path, const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attr, char *const argv[], char *const envp[], int search);
static int posix_spawn_fork(pid_t *result, const char *path, const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attr, char *const argv[], char *const envp[], int search);
/*
 * The ports whose system call entry has __vfork_spawn: posix_spawn runs
 * its child in this address space until the exec, rather than copy the
 * address space with fork.  A fork waits out every thread that faults
 * meanwhile and holds the library's locks around the copy.
 */
#if defined(__x86_64__) || defined(__aarch64__) || defined(__i386__) || \
    defined(__arm__) || (defined(__riscv) && __riscv_xlen == 64) || \
    defined(__powerpc__)
#define SPAWN_VFORK 1
#endif

#if defined(SPAWN_VFORK)
/* The size of the stack a posix_spawn child runs on until it execs. */
#define SPAWN_CHILD_STACK 24576

/*
 * What a posix_spawn child reads, and where it leaves the error of an
 * exec that failed.  It lives on the parent's stack for one spawn: the
 * child runs in the parent's memory and ends or execs before the parent
 * goes on.
 */
struct spawn_request {
	const char *path;
	const posix_spawn_file_actions_t *actions;
	const posix_spawnattr_t *attr;
	char *const *argv;
	char *const *environment;
	int search;			/* look the program up on PATH (posix_spawnp) */
	sigset_t mask;			/* the caller's signal mask, for the new program */
	volatile int error;		/* set by the child when it could not exec */
};

long __vfork_spawn(void (*entry)(void *), void *argument, void *stack_top);
long __vfork_error(long raw);
extern sigset_t __libc_caught_signals;
static void spawn_child(void *argument);
#endif
extern int __libc_sigaction_nocatch(int, const struct sigaction *, struct sigaction *);
static int spawn_child_setup(const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attr);
static void spawn_close_from(int first);
static int spawn_terminal_group(int descriptor);
static int spawn_exec_search(const char *file, char *const argv[], char *const environment[]);
static const char *spawn_environment_path(char *const environment[]);
static int exec_search(const char *file, char *const argv[], char *const envp[]);
static int exec_with_shell(const char *path, char *const argv[], char *const envp[]);
static int exec_varargs(const char *path, const char *first, va_list arguments, int search, int explicit_environment);
static char **exec_vector_take(char **small, size_t small_items, size_t items, size_t *mapped_bytes);
static void exec_vector_give(char **vector, size_t mapped_bytes);
static void stream_register(FILE *stream);
static void stream_registry_acquire(void);
static void stream_registry_release(void);
static void stream_unregister_locked(FILE *stream);
static int stream_flush_locked(FILE *stream);
static int stream_write_direct(FILE *stream, const unsigned char *buffer, size_t length, size_t *written);
static int stream_fd(FILE *stream);
static void stream_enter(FILE *stream, int *cancel_state);
static void stream_leave(FILE *stream, int cancel_state);
static ssize_t stream_read_direct(FILE *stream, void *buffer, size_t length);
static int stream_ensure_buffer(FILE *stream);
static DIR *dir_stream_open(int fd, off_t offset, int known);
static void dir_stream_move(DIR *directory, off_t offset, int known);
static ssize_t dir_stream_fill(DIR *directory);
static const struct dirent_record *dir_stream_take(DIR *directory);
static int dir_stream_locate(DIR *directory, off_t *offset);
static long dir_stream_position_save(DIR *directory, off_t offset, size_t skip);
static int64_t floor_div(int64_t value, int64_t divisor);
static void civil_from_days(int64_t days, int *year, unsigned *month, unsigned *day, unsigned *year_day);
static int64_t days_from_civil(int64_t year, unsigned month, unsigned day);
static const char *timezone_name(const char *text, char *name, size_t capacity);
static const char *timezone_offset(const char *text, long *east);
static const char *timezone_rule_parse(const char *text, struct timezone_rule *rule);
static const char *timezone_number(const char *text, int *number);
static void timezone_acquire(void);
static void timezone_release(void);
static void timezone_parse(const char *text, struct timezone_snapshot *state);
static int timezone_posix_valid(const char *text);
static const char *timezone_resolve(const char *text, const struct zed_tz_zone **zone);
static const struct zed_tz_zone *timezone_find(const char *name);
static int timezone_name_valid(const char *name);
static void timezone_file_read(char *name);
static void timezone_file_check(int force, char *name);
static void timezone_prepare(int force, char *key, const char **text, const struct zed_tz_zone **zone);
static void timezone_update_locked(const char *key, const char *text);
static void timezone_capture(struct timezone_snapshot *snapshot);
static int timezone_is_daylight(const struct timezone_snapshot *snapshot, time_t value);
static void timezone_offset_at(const struct timezone_snapshot *snapshot, time_t value, long *east, int *isdst, const char **abbr);
static void timezone_kind_note(long *kind_east, int *kind_dst, int *count, long east, int isdst);
static time_t timezone_instant_of(const struct timezone_snapshot *snapshot, int64_t local, int hint);
static struct tm *timezone_localtime(const time_t *value, struct tm *result, const struct timezone_snapshot *snapshot);
static int timezone_rule_yday(int year, const struct timezone_rule *rule);
static int calendar_leap_year(int year);
static int strftime_append(char **output, size_t *remaining, const char *text);
static int strftime_number(char **output, size_t *remaining, int value, int width, char padding);
static void iso_week(const struct tm *value, int *year, int *week);
static int iso_weeks_in_year(int year);
static size_t user_heap_grow(void *context, void *end, size_t minimum);
static size_t user_heap_map(void *context, size_t minimum, void **start);
static size_t user_heap_map_at(void *context, void *address, size_t minimum);
static int user_heap_unmap(void *context, void *address, size_t size);
static size_t user_heap_shrink(void *context, void *end, size_t amount);
static int mount_table_write(int *result);
static size_t mount_table_line(const struct kern_mount_info *entry, char *line, size_t size);
static size_t mount_table_append(char *line, size_t size, size_t length, const char *word, int escape);
static void mount_table_unescape(char *word);
static int write_all_bytes(int fd, const char *buffer, size_t length);
static int fcntl_get_owner_ex(int fd, struct f_owner_ex *owner);
static int fcntl_set_owner_ex(int fd, const struct f_owner_ex *owner);

/*
 * Implements the getopt operation.
 */
int
getopt(
	int argc,
	char *const argv[],
	const char *options)
{
	static const char *next;
	const char *definition;
	int option;

	optarg = NULL;

	/*
	 * A caller starts a new scan either by asking for one or by setting
	 * the index back to where a scan begins; the run of single letters
	 * the last scan was in the middle of is forgotten either way.
	 */
	if (optreset != 0 || optind == 0) {
		optreset = 0;
		if (optind == 0)
			optind = 1;
		next = NULL;
	}

	/* Validates the command-line arguments. */
	if (argc < 0 || argv == NULL || options == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the next availability. */
	if (next == NULL || *next == '\0') {
		/* Validates the command-line arguments. */
		if (optind >= argc || argv[optind] == NULL ||
		    argv[optind][0] != '-' || argv[optind][1] == '\0')

			/* Reports operation failure. */
			return -1;

		/* Handles the selected command-line operation. */
		if (!strcmp(argv[optind], "--")) {
			optind++;

			/* Reports operation failure. */
			return -1;
		}
		next = argv[optind++] + 1;
	}
	option = (unsigned char)*next++;
	optopt = option;
	definition = strchr(options + (options[0] == ':'), option);

	/* Handles the definition availability. */
	if (option == ':' || definition == NULL) {
		/* Handles the next condition. */
		if (*next == '\0')
			next = NULL;

		/* Handles the opterr condition. */
		if (opterr && options[0] != ':') {
			fprintf(stderr, "%s: illegal option -- %c\n",
				argv[0] != NULL ? argv[0] : "", option);
		}

		/* Returns the computed result. */
		return '?';
	}

	/* Handles the definition condition. */
	if (definition[1] == ':') {
		/* Handles the next condition. */
		if (*next != '\0') {
			optarg = (char *)(uintptr_t)next;
			next = NULL;
		} else if (optind < argc) {
			optarg = argv[optind++];
			next = NULL;
		} else {
			next = NULL;

			/* Handles the opterr condition. */
			if (opterr && options[0] != ':') {
				fprintf(
				    stderr,
				    "%s: option requires an argument -- %c\n",
				    argv[0] != NULL ? argv[0] : "", option);
			}

			/* Returns the computed result. */
			return options[0] == ':' ? ':' : '?';
		}
	} else if (*next == '\0') {
		next = NULL;
	}

	/* Returns the computed result. */
	return option;
}

/*
 * Implements the secure getenv operation.
 */
char *
secure_getenv(
	const char *name)
{
	char *function_result;

	/* Computes the function result. */
	function_result = secure_execution ? NULL : getenv(name);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the syscall result operation.
 */
intptr_t
syscall_result(
	intptr_t result)
{
	/* Checks the operation result. */
	if (result < 0 && result >= -4095) {
		errno = (int)-result;

		/* Reports operation failure. */
		return -1;
	}

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the exit operation.
 */
void
_exit(
	int status)
{
	(void)__syscall6(KERN_SYS_exit, (uintptr_t)status, 0, 0, 0, 0, 0);

	/* Continue until the operation reaches a terminal state. */
	for (;;)
		;
}

/*
 * Implements the open operation.
 */
int
open(
	const char *path,
	int flags,
	...)
{
	int function_result;
	mode_t mode;

	mode = 0;

	/* Checks the active flags. */
	if (flags & O_CREAT) {
		va_list ap;
		va_start(ap, flags);
		mode = va_arg(ap, mode_t);
		va_end(ap);
	}

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_open, (uintptr_t)path, flags, mode, 0, 0,
			 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the openat operation.
 */
int
openat(
	int dirfd,
	const char *path,
	int flags,
	...)
{
	int function_result;
	mode_t mode;

	mode = 0;

	/* Checks the active flags. */
	if (flags & O_CREAT) {
		va_list ap;
		va_start(ap, flags);
		mode = va_arg(ap, mode_t);
		va_end(ap);
	}

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_openat, dirfd, (uintptr_t)path, flags, mode,
			 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the close operation.
 */
int
close(
	int fd)
{
	int result;

	result = (int)call(KERN_SYS_close, fd, 0, 0, 0, 0, 0);

	/* Handles the reported system error. */
	if (result < 0 && errno == EINTR)
		errno = EINPROGRESS;

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the posix close operation.
 */
int
posix_close(
	int fd,
	int flag)
{
	int result;

	result = close(fd);

	/* Handles the reported system error. */
	if (result < 0 && errno == EINTR)
		errno = EINPROGRESS;

	/* Checks the operation result. */
	if (result == 0 && flag != 0) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the dup operation.
 */
int
dup(
	int fd)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_dup, fd, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the dup2 operation.
 */
int
dup2(
	int oldfd,
	int newfd)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_dup2, oldfd, newfd, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the dup3 operation.
 */
int
dup3(
	int oldfd,
	int newfd,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_dup3, oldfd, newfd, flags, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fcntl operation.
 */
int
fcntl(
	int fd,
	int command,
	...)
{
	int result;

	va_list ap;
	intptr_t argument = 0;
	int owner_result = 0;
	struct flock *native = NULL;
	struct flock_record request;
	struct f_owner_ex *owner;
	int owner_status;

	/*
	 * F_GETOWN_EX and F_SETOWN_EX are F_GETOWN and F_SETOWN with the kind of
	 * owner spelled out; the kernel only knows the signed form.
	 */
	if (command == F_GETOWN_EX || command == F_SETOWN_EX) {
		va_start(ap, command);
		owner = va_arg(ap, struct f_owner_ex *);
		va_end(ap);

		/* Converts the owner record to or from the kernel's signed owner. */
		if (command == F_GETOWN_EX)
			owner_status = fcntl_get_owner_ex(fd, owner);
		else
			owner_status = fcntl_set_owner_ex(fd, owner);

		/* Reports the failure fcntl() has already left in errno. */
		if (owner_status != 0)
			return -1;

		/* Succeeded: the owner was read or set. */
		return 0;
	}

	/* Handles the command condition. */
	if (command == F_DUPFD || command == F_DUPFD_CLOEXEC ||
	    command == F_DUPFD_CLOFORK || command == F_SETFD ||
	    command == F_SETFL || command == F_SETOWN) {
		va_start(ap, command);
		argument = va_arg(ap, int);
		va_end(ap);
	} else if (command == F_GETOWN) {
		argument = (intptr_t)&owner_result;
	} else if (command == F_GETLK || command == F_SETLK ||
		   command == F_SETLKW || command == F_OFD_GETLK ||
		   command == F_OFD_SETLK || command == F_OFD_SETLKW) {
		va_start(ap, command);
		native = va_arg(ap, struct flock *);
		va_end(ap);

		/* Handles the native availability. */
		if (native == NULL) {
			errno = EFAULT;

			/* Reports operation failure. */
			return -1;
		}
		memset(&request, 0, sizeof(request));
		request.type = native->l_type;
		request.whence = native->l_whence;
		request.start = native->l_start;
		request.length = native->l_len;
		request.pid = native->l_pid;
		argument = (intptr_t)&request;
	}

	result = (int)call(KERN_SYS_fcntl, fd, command, argument, 0, 0, 0);

	/* Checks the operation result. */
	if (result == 0 &&
	    (command == F_GETLK || command == F_OFD_GETLK)) {
		native->l_type = request.type;
		native->l_whence = request.whence;
		native->l_start = (off_t)request.start;
		native->l_len = (off_t)request.length;
		native->l_pid = request.pid;
	}

	/* Checks the operation result. */
	if (result == 0 && command == F_GETOWN)
		return owner_result;

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the lockf operation.
 */
int
lockf(
	int fd,
	int command,
	off_t length)
{
	struct flock lock;
	int operation, result;

	memset(&lock, 0, sizeof(lock));
	lock.l_type = command == F_ULOCK ? F_UNLCK : F_WRLCK;
	lock.l_whence = SEEK_CUR;
	lock.l_len = length;

	/* Handles the command condition. */
	if (command == F_LOCK)
		operation = F_SETLKW;
	else if (command == F_ULOCK || command == F_TLOCK)
		operation = F_SETLK;
	else if (command == F_TEST) {
		operation = F_GETLK;
	} else {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	result = fcntl(fd, operation, &lock);

	/* Checks the operation result. */
	if (result == 0 && command == F_TEST && lock.l_type != F_UNLCK) {
		errno = EACCES;

		/* Reports operation failure. */
		return -1;
	}

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the pipe2 operation.
 */
int
pipe2(
	int result[2],
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_pipe2, (uintptr_t)result, flags, 0, 0, 0,
			 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pipe operation.
 */
int
pipe(
	int result[2])
{
	int function_result;

	/* Obtains the pipe2 result. */
	function_result = pipe2(result, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the read operation.
 */
ssize_t
read(
	int fd,
	void *p,
	size_t n)
{
	ssize_t r;

	cancel_point();
	r = (ssize_t)call(KERN_SYS_read, fd, (uintptr_t)p, n, 0, 0, 0);
	cancel_point();

	/* Returns the computed result. */
	return r;
}

/*
 * Implements the write operation.
 */
ssize_t
write(
	int fd,
	const void *p,
	size_t n)
{
	ssize_t r;

	cancel_point();
	r = (ssize_t)call(KERN_SYS_write, fd, (uintptr_t)p, n, 0, 0, 0);
	cancel_point();

	/* Returns the computed result. */
	return r;
}

/*
 * Implements the pread operation.
 */
ssize_t
pread(
	int fd,
	void *p,
	size_t n,
	off_t offset)
{
	ssize_t function_result;

	/* Computes the function result. */
	function_result = (ssize_t)call(KERN_SYS_pread, fd, (uintptr_t)p, n, offset, 0,
			     0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pwrite operation.
 */
ssize_t
pwrite(
	int fd,
	const void *p,
	size_t n,
	off_t offset)
{
	ssize_t function_result;

	/* Computes the function result. */
	function_result = (ssize_t)call(KERN_SYS_pwrite, fd, (uintptr_t)p, n, offset, 0,
			     0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the readv operation.
 */
ssize_t
readv(
	int fd,
	const struct iovec *iov,
	int count)
{
	ssize_t function_result;

	/* Computes the function result. */
	function_result = (ssize_t)call(KERN_SYS_readv, fd, (uintptr_t)iov, count, 0, 0,
			     0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the writev operation.
 */
ssize_t
writev(
	int fd,
	const struct iovec *iov,
	int count)
{
	ssize_t function_result;

	/* Computes the function result. */
	function_result = (ssize_t)call(KERN_SYS_writev, fd, (uintptr_t)iov, count, 0, 0,
			     0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the creat operation.
 */
int
creat(
	const char *path,
	mode_t mode)
{
	int function_result;

	/* Obtains the open result. */
	function_result = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the preadv operation.
 */
ssize_t
preadv(
	int fd,
	const struct iovec *iov,
	int count,
	off_t offset)
{
	ssize_t result;

	cancel_point();
	result = positional_vector_io(fd, iov, count, offset, 0);
	cancel_point();

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the pwritev operation.
 */
ssize_t
pwritev(
	int fd,
	const struct iovec *iov,
	int count,
	off_t offset)
{
	ssize_t result;

	cancel_point();
	result = positional_vector_io(fd, iov, count, offset, 1);
	cancel_point();

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the fsync operation.
 */
int
fsync(
	int fd)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fsync, fd, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the sync operation.
 */
void
sync(
	void)
{
	(void)call(KERN_SYS_sync, 0, 0, 0, 0, 0, 0);
}

/*
 * Implements the fdatasync operation.
 */
int
fdatasync(
	int fd)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fdatasync, fd, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the lseek operation.
 */
off_t
lseek(
	int fd,
	off_t off,
	int whence)
{
	off_t function_result;

	/* Computes the function result. */
	function_result = (off_t)call(KERN_SYS_lseek, fd, off, whence, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fstat operation.
 */
int
fstat(
	int fd,
	struct stat *st)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fstat, fd, (uintptr_t)st, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the chdir operation.
 */
int
chdir(
	const char *p)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_chdir, (uintptr_t)p, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fchdir operation.
 */
int
fchdir(
	int fd)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fchdir, fd, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getcwd operation.
 */
char *
getcwd(
	char *p,
	size_t n)
{
	char *buffer;
	char *shrunk;
	char *function_result;
	size_t size;
	intptr_t result;

	/* Rejects a caller's buffer of no bytes. */
	if (p != NULL && n == 0) {
		errno = EINVAL;
		return NULL;
	}

	/* Takes the caller's buffer, or allocates one when there is none. */
	buffer = p;
	size = n;
	if (p == NULL) {
		if (n == 0)
			size = PATH_MAX;
		buffer = malloc(size);
		if (buffer == NULL) {
			errno = ENOMEM;
			return NULL;
		}
	}

	/* Asks the kernel; call() has set errno when it returns -1. */
	result = call(KERN_SYS_getcwd, (uintptr_t)buffer, size, 0, 0, 0, 0);
	if (result == -1) {
		if (p == NULL)
			free(buffer);
		return NULL;
	}
	function_result = buffer;

	/* Trims a buffer allocated for the caller to the path's length. */
	if (p == NULL && n == 0) {
		shrunk = realloc(buffer, strlen(buffer) + 1U);
		if (shrunk != NULL)
			function_result = shrunk;
	}

	/* Returns the buffer the path was written to. */
	return function_result;
}

/*
 * Implements the ioctl operation.
 */
int
ioctl(
	int fd,
	unsigned long request,
	...)
{
	va_list ap;
	uintptr_t arg = 0;
	int function_result;

	/* Handles the ioctl has argument condition. */
	if (ioctl_has_argument(request)) {
		va_start(ap, request);
		arg = va_arg(ap, uintptr_t);
		va_end(ap);
	}

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_ioctl, fd, request, arg, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the posix devctl operation.
 */
int
posix_devctl(
	int descriptor,
	int command,
	void *restrict data,
	size_t size,
	int *restrict information)
{
	unsigned long request;
	size_t command_size;
	intptr_t result;

	request = (unsigned int)command;
	command_size = (request >> 16) & 0x1fffUL;

	/* Checks the current data size. */
	if (size > 0x1fffU || (command_size != 0 && size < command_size))
		return EINVAL;
	cancel_point();
	result = __syscall6(KERN_SYS_ioctl, (uintptr_t)descriptor, request,
			    (uintptr_t)data, 0, 0, 0);
	cancel_point();

	/* Checks the operation result. */
	if (result < 0 && result >= -4095)
		return result == -EOPNOTSUPP ? ENOTTY : (int)-result;

	/* Handles the information availability. */
	if (information != NULL)
		*information = (int)result;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the sysctl operation.
 */
int
sysctl(
	const int *name,
	unsigned int namelen,
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_sysctl, (uintptr_t)name, namelen,
			 (uintptr_t)oldp, (uintptr_t)oldlenp, (uintptr_t)newp,
			 newlen);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the sysctlbyname operation.
 */
int
sysctlbyname(
	const char *name,
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	int function_result;
	int query[2] = {CTL_SYSCTL, CTL_SYSCTL_NAME2OID};
	int oid[CTL_MAXNAME];
	size_t oidlen;

	oidlen = sizeof(oid);

	/* Handles the name availability. */
	if (name == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed sysctl operation. */
	if (sysctl(query, 2, oid, &oidlen, name, strlen(name) + 1U) != 0)
		return -1;

	/* Obtains the sysctl result. */
	function_result = sysctl(oid, (unsigned)(oidlen / sizeof(oid[0])), oldp, oldlenp,
		      newp, newlen);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mmap operation.
 */
void *
mmap(
	void *address,
	size_t length,
	int prot,
	int flags,
	int fd,
	off_t offset)
{
	intptr_t value;

	value = call(KERN_SYS_mmap, (uintptr_t)address, length, prot,
			      flags, fd, offset);

	/* Returns the computed result. */
	return value == -1 ? MAP_FAILED : (void *)value;
}

/*
 * Implements the munmap operation.
 */
int
munmap(
	void *p,
	size_t n)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_munmap, (uintptr_t)p, n, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mprotect operation.
 */
int
mprotect(
	void *p,
	size_t n,
	int prot)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_mprotect, (uintptr_t)p, n, prot, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the msync operation.
 */
int
msync(
	void *p,
	size_t n,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_msync, (uintptr_t)p, n, flags, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mlock operation.
 */
int
mlock(
	const void *address,
	size_t length)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_mlock, (uintptr_t)address, length,
	    0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the munlock operation.
 */
int
munlock(
	const void *address,
	size_t length)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_munlock, (uintptr_t)address,
	    length, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mincore operation.
 */
int
mincore(
	void *address,
	size_t length,
	unsigned char *vec)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_mincore, (uintptr_t)address,
	    length, (uintptr_t)vec, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

#if defined(__riscv)

/*
 * Makes the instructions written in [start, end) visible to instruction
 * fetch on every hart (Linux's function of the same name).
 */
int
__riscv_flush_icache(
	void *start,
	void *end,
	unsigned long flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_riscv_flush_icache,
	    (uintptr_t)start, (uintptr_t)end, (uintptr_t)flags, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

#endif

/*
 * Implements the brk operation.
 */
int
brk(
	void *address)
{
	intptr_t value;

	/* Handles the address availability. */
	if (address == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	value = call(KERN_SYS_brk, (uintptr_t)address, 0, 0, 0, 0, 0);

	/* Validates the current value. */
	if (value == -1)
		return -1;
	process_break = (uintptr_t)address;
	process_break_known = 1;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the sbrk operation.
 */
void *
sbrk(
	intptr_t increment)
{
	uintptr_t old_break, new_break;
	uintptr_t decrease;
	intptr_t value;

	decrease = 0;

	/* Handles the process break known condition. */
	if (!process_break_known) {
		value = call(KERN_SYS_brk, 0, 0, 0, 0, 0, 0);

		/* Validates the current value. */
		if (value == -1)
			return (void *)-1;
		process_break = (uintptr_t)value;
		process_break_known = 1;
	}
	old_break = process_break;

	/* Handles the increment condition. */
	if (increment < 0)
		decrease = (uintptr_t)(-(increment + 1)) + 1U;

	/* Handles the increment condition. */
	if ((increment > 0 && (uintptr_t)increment > UINTPTR_MAX - old_break) ||
	    (increment < 0 && decrease > old_break)) {
		errno = ENOMEM;

		/* Returns the computed result. */
		return (void *)-1;
	}
	new_break = increment < 0 ? old_break - decrease
				  : old_break + (uintptr_t)increment;
	value = call(KERN_SYS_brk, new_break, 0, 0, 0, 0, 0);

	/* Validates the current value. */
	if (value == -1)
		return (void *)-1;
	process_break = new_break;

	/* Returns the computed result. */
	return (void *)old_break;
}

/*
 * Implements the mkdir operation.
 */
int
mkdir(
	const char *path,
	mode_t mode)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_mkdir, (uintptr_t)path, mode, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mkdirat operation.
 */
int
mkdirat(
	int dirfd,
	const char *path,
	mode_t mode)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_mkdirat, dirfd, (uintptr_t)path, mode, 0, 0,
			 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mkfifoat operation.
 */
int
mkfifoat(
	int dirfd,
	const char *path,
	mode_t mode)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_mknodat, dirfd, (uintptr_t)path,
			 S_IFIFO | (mode & 07777U), 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mkfifo operation.
 */
int
mkfifo(
	const char *path,
	mode_t mode)
{
	int function_result;

	/* Obtains the mkfifoat result. */
	function_result = mkfifoat(AT_FDCWD, path, mode);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mknodat operation.
 */
int
mknodat(
	int dirfd,
	const char *path,
	mode_t mode,
	dev_t device)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_mknodat, dirfd, (uintptr_t)path, mode,
			 device, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mknod operation.
 */
int
mknod(
	const char *path,
	mode_t mode,
	dev_t device)
{
	int function_result;

	/* Obtains the mknodat result. */
	function_result = mknodat(AT_FDCWD, path, mode, device);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getpriority operation.
 */
int
getpriority(
	int which,
	id_t who)
{
	int value;

	/* Handles a failed call operation. */
	if (call(KERN_SYS_getpriority, which, who, (uintptr_t)&value, 0, 0,
		 0) < 0)

		/* Reports operation failure. */
		return -1;

	/* Returns the computed result. */
	return value;
}

/*
 * Implements the setpriority operation.
 */
int
setpriority(
	int which,
	id_t who,
	int value)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setpriority, which, who, value, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the nice operation.
 */
int
nice(
	int increment)
{
	int function_result;
	int value;

	errno = 0;
	value = getpriority(PRIO_PROCESS, 0);

	/* Handles the reported system error. */
	if (value == -1 && errno != 0)
		return -1;

	/* Handles the increment condition. */
	if (increment > 0 && value > 20 - increment)
		value = 20;
	else if (increment < 0 && value < -20 - increment)
		value = -20;
	else
		value += increment;

	/* Handles a failed setpriority operation. */
	if (setpriority(PRIO_PROCESS, 0, value) != 0)
		return -1;

	/* Obtains the getpriority result. */
	function_result = getpriority(PRIO_PROCESS, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getrusage operation.
 */
int
getrusage(
	int who,
	struct rusage *usage)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_getrusage, who, (uintptr_t)usage, 0, 0, 0,
			 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getitimer operation.
 */
int
getitimer(
	int which,
	struct itimerval *value)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_getitimer, which, (uintptr_t)value, 0, 0, 0,
			 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setitimer operation.
 */
int
setitimer(
	int which,
	const struct itimerval *value,
	struct itimerval *old)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setitimer, which, (uintptr_t)value,
			 (uintptr_t)old, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the unlink operation.
 */
int
unlink(
	const char *path)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_unlink, (uintptr_t)path, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the unlinkat operation.
 */
int
unlinkat(
	int dirfd,
	const char *path,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_unlinkat, dirfd, (uintptr_t)path, flags, 0,
			 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the rmdir operation.
 */
int
rmdir(
	const char *path)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_rmdir, (uintptr_t)path, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the rename operation.
 */
int
rename(
	const char *oldpath,
	const char *newpath)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_rename, (uintptr_t)oldpath,
			 (uintptr_t)newpath, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the renameat operation.
 */
int
renameat(
	int olddirfd,
	const char *oldpath,
	int newdirfd,
	const char *newpath)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_renameat, olddirfd, (uintptr_t)oldpath,
			 newdirfd, (uintptr_t)newpath, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/* Renames with an explicit atomic destination policy. */
int
renameat2(
	int olddirfd,
	const char *oldpath,
	int newdirfd,
	const char *newpath,
	unsigned flags)
{
	return (int)call(KERN_SYS_renameat2, olddirfd, (uintptr_t)oldpath,
	    newdirfd, (uintptr_t)newpath, flags, 0);
}

/*
 * Implements the linkat operation.
 */
int
linkat(
	int olddirfd,
	const char *oldpath,
	int newdirfd,
	const char *newpath,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_linkat, olddirfd, (uintptr_t)oldpath,
			 newdirfd, (uintptr_t)newpath, flags, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the link operation.
 */
int
link(
	const char *oldpath,
	const char *newpath)
{
	int function_result;

	/* Obtains the linkat result. */
	function_result = linkat(AT_FDCWD, oldpath, AT_FDCWD, newpath, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the symlinkat operation.
 */
int
symlinkat(
	const char *target,
	int dirfd,
	const char *path)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_symlinkat, (uintptr_t)target, dirfd,
			 (uintptr_t)path, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the symlink operation.
 */
int
symlink(
	const char *target,
	const char *path)
{
	int function_result;

	/* Obtains the symlinkat result. */
	function_result = symlinkat(target, AT_FDCWD, path);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the readlinkat operation.
 */
ssize_t
readlinkat(
	int dirfd,
	const char *path,
	char *buffer,
	size_t size)
{
	ssize_t function_result;

	/* Computes the function result. */
	function_result = (ssize_t)call(KERN_SYS_readlinkat, dirfd, (uintptr_t)path,
			     (uintptr_t)buffer, size, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the readlink operation.
 */
ssize_t
readlink(
	const char *path,
	char *buffer,
	size_t size)
{
	ssize_t function_result;

	/* Obtains the readlinkat result. */
	function_result = readlinkat(AT_FDCWD, path, buffer, size);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the truncate operation.
 */
int
truncate(
	const char *path,
	off_t length)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_truncate, (uintptr_t)path, length, 0, 0, 0,
			 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the ftruncate operation.
 */
int
ftruncate(
	int fd,
	off_t length)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_ftruncate, fd, length, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the umask operation.
 */
mode_t
umask(
	mode_t mask)
{
	mode_t function_result;

	/* Computes the function result. */
	function_result = (mode_t)call(KERN_SYS_umask, mask, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Gives the CPU-time clock of a process.
 *
 * A caller may read only its own process's clock; POSIX lets the system
 * refuse the others with EPERM.  errno is left as it was.
 */
int
clock_getcpuclockid(
	pid_t pid,
	clockid_t *clock_id)
{
	pid_t self;
	int saved;
	int error;
	int result;

	/* Refuses a number that names no process. */
	if (pid < 0)
		return ESRCH;

	/* The caller's own process, named by 0 or by its number. */
	self = getpid();
	if (pid == 0 || pid == self) {
		*clock_id = CLOCK_PROCESS_CPUTIME_ID;
		return 0;
	}

	/* Asks whether the other process exists, without sending a signal. */
	saved = errno;
	result = kill(pid, 0);
	error = errno;
	errno = saved;
	if (result != 0 && error == ESRCH)
		return ESRCH;

	/* The process is there, and its clock is not the caller's to read. */
	return EPERM;
}

/*
 * Implements the clock gettime operation.
 */
int
clock_gettime(
	clockid_t id,
	struct timespec *ts)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_clock_gettime, id, (uintptr_t)ts, 0, 0, 0,
			 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the clock getres operation.
 */
int
clock_getres(
	clockid_t id,
	struct timespec *ts)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_clock_getres, id, (uintptr_t)ts, 0, 0, 0,
			 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the clock settime operation.
 */
int
clock_settime(
	clockid_t id,
	const struct timespec *ts)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_clock_settime, id, (uintptr_t)ts, 0, 0, 0,
			 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mount operation.
 */
int
mount(
	const char *type,
	const char *dir,
	int flags,
	void *data)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_mount, (uintptr_t)type, (uintptr_t)dir,
			 flags, (uintptr_t)data, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the unmount operation.
 */
int
unmount(
	const char *dir,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_unmount, (uintptr_t)dir, flags, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the statvfs operation.
 */
int
statvfs(
	const char *path,
	struct statvfs *status)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_statvfs, (uintptr_t)path, (uintptr_t)status,
			 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fstatvfs operation.
 */
int
fstatvfs(
	int fd,
	struct statvfs *status)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fstatvfs, fd, (uintptr_t)status, 0, 0, 0,
			 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Opens the mount table as a stream of mtab lines.
 *
 * MOUNTED is not a file on zedBSD: the kernel answers KERN_SYSTEM_GET_MOUNTS.
 * The answer is written in mtab form to an unlinked temporary file, so the
 * caller holds a real stream that getmntent() parses and endmntent() or
 * fclose() closes.  Any other path is opened as the file it names.
 */
FILE *
setmntent(
	const char *path,
	const char *mode)
{
	FILE *stream;
	int is_table;
	int difference;
	int fd;
	int error;

	/* Refuses a missing path or mode. */
	if (path == NULL || mode == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Only the mount table itself comes from the kernel. */
	is_table = 0;
	difference = strcmp(path, MOUNTED);
	if (difference == 0)
		is_table = 1;
	difference = strcmp(path, "/proc/mounts");
	if (difference == 0)
		is_table = 1;

	/* An ordinary file (fstab) is the stream itself. */
	if (!is_table) {
		stream = fopen(path, mode);
		return stream;
	}

	/* Writes the kernel's list in mtab form to an unlinked file. */
	error = mount_table_write(&fd);
	if (error != 0) {
		errno = error;
		return NULL;
	}

	/* Hands the file back as a read stream positioned at its start. */
	stream = fdopen(fd, "r");
	if (stream == NULL) {
		error = errno;
		(void)close(fd);
		errno = error;
		return NULL;
	}

	/* Succeeded: the caller owns the stream. */
	return stream;
}

/*
 * Reads the next mount table entry from a stream.
 *
 * The entry and its strings live in static storage, as in glibc, and are
 * overwritten by the next call.
 */
struct mntent *
getmntent(
	FILE *stream)
{
	static struct mntent entry;
	static char line[KERN_MOUNT_INFO_PATH_MAX * 2U + 64U];
	char *fields[6];
	char *cursor;
	char *text;
	unsigned count;
	unsigned index;

	/* Refuses a missing stream. */
	if (stream == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Reads lines until one carries an entry. */
	for (;;) {
		text = fgets(line, (int)sizeof(line), stream);
		if (text == NULL)
			return NULL;

		/* Splits the line at blanks into its fields. */
		count = 0;
		cursor = line;
		while (count < 6U) {
			while (*cursor == ' ' || *cursor == '\t')
				cursor++;
			if (*cursor == '\0' || *cursor == '\n' || *cursor == '#')
				break;
			fields[count++] = cursor;
			while (*cursor != '\0' && *cursor != ' ' &&
			       *cursor != '\t' && *cursor != '\n')
				cursor++;
			if (*cursor != '\0')
				*cursor++ = '\0';
		}

		/* A blank or comment line carries nothing. */
		if (count == 0)
			continue;

		/* Fills the missing fields with their defaults. */
		for (index = count; index < 4U; index++)
			fields[index] = (char *)"";
		for (index = 4U; index < 6U; index++) {
			if (index >= count)
				fields[index] = (char *)"0";
		}

		/* The line carries an entry. */
		break;
	}

	/* Undoes the mtab escapes in the names and options read from the line. */
	for (index = 0; index < 4U && index < count; index++)
		mount_table_unescape(fields[index]);

	/* Publishes the entry. */
	entry.mnt_fsname = fields[0];
	entry.mnt_dir = fields[1];
	entry.mnt_type = fields[2];
	entry.mnt_opts = fields[3];
	entry.mnt_freq = atoi(fields[4]);
	entry.mnt_passno = atoi(fields[5]);

	/* Succeeded: the entry is valid until the next call. */
	return &entry;
}

/*
 * Appends an entry to a mount table stream.
 *
 * The mount table is the kernel's, so nothing can be added to it; a
 * failure is reported as glibc does, with a nonzero result.
 */
int
addmntent(
	FILE *stream,
	const struct mntent *entry)
{
	(void)stream;
	(void)entry;

	/* Reports that the table cannot be written. */
	errno = EROFS;
	return 1;
}

/*
 * Closes a mount table stream.
 *
 * The result is always 1, as in glibc.
 */
int
endmntent(
	FILE *stream)
{
	/* A missing stream is closed already. */
	if (stream != NULL)
		(void)fclose(stream);

	/* Reports the close. */
	return 1;
}

/*
 * Finds an option in an entry's option list.
 *
 * The option matches a whole comma-separated word, or the part of one
 * before its "=" value.
 */
char *
hasmntopt(
	const struct mntent *entry,
	const char *option)
{
	const char *cursor;
	const char *end;
	size_t length;
	size_t word_length;
	int difference;
	int same;

	/* Refuses a missing entry or option. */
	if (entry == NULL || entry->mnt_opts == NULL || option == NULL)
		return NULL;

	/* Compares each comma-separated word with the option. */
	length = strlen(option);
	cursor = entry->mnt_opts;
	while (*cursor != '\0') {
		end = cursor;
		while (*end != '\0' && *end != ',')
			end++;

		/* The word matches whole, or up to its "=" value. */
		same = 0;
		word_length = (size_t)(end - cursor);
		if (word_length >= length) {
			difference = memcmp(cursor, option, length);
			if (difference == 0 && word_length == length)
				same = 1;
			else if (difference == 0 && cursor[length] == '=')
				same = 1;
		}

		/* Reports the word that matched. */
		if (same)
			return (char *)cursor;
		cursor = end;
		if (*cursor == ',')
			cursor++;
	}

	/* The option is not in the list. */
	return NULL;
}

/*
 * Implements the quotactl operation.
 */
int
quotactl(
	const char *path,
	struct quota_control *request)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_quotactl, (uintptr_t)path,
			 (uintptr_t)request, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the snapshotctl operation.
 */
int
snapshotctl(
	const char *path,
	struct snapshot_control *request)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_snapshotctl, (uintptr_t)path,
			 (uintptr_t)request, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getxattr operation.
 */
ssize_t
getxattr(
	const char *path,
	const char *name,
	void *value,
	size_t size)
{
	ssize_t function_result;

	/* Computes the function result. */
	function_result = (ssize_t)call(KERN_SYS_getxattr, (uintptr_t)path,
			     (uintptr_t)name, (uintptr_t)value, size, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the lgetxattr operation.
 */
ssize_t
lgetxattr(
	const char *path,
	const char *name,
	void *value,
	size_t size)
{
	ssize_t function_result;

	/* Computes the function result. */
	function_result = (ssize_t)call(KERN_SYS_lgetxattr, (uintptr_t)path,
			     (uintptr_t)name, (uintptr_t)value, size, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fgetxattr operation.
 */
ssize_t
fgetxattr(
	int fd,
	const char *name,
	void *value,
	size_t size)
{
	ssize_t function_result;

	/* Computes the function result. */
	function_result = (ssize_t)call(KERN_SYS_fgetxattr, fd, (uintptr_t)name,
			     (uintptr_t)value, size, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setxattr operation.
 */
int
setxattr(
	const char *path,
	const char *name,
	const void *value,
	size_t size,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setxattr, (uintptr_t)path, (uintptr_t)name,
			 (uintptr_t)value, size, flags, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the lsetxattr operation.
 */
int
lsetxattr(
	const char *path,
	const char *name,
	const void *value,
	size_t size,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_lsetxattr, (uintptr_t)path, (uintptr_t)name,
			 (uintptr_t)value, size, flags, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fsetxattr operation.
 */
int
fsetxattr(
	int fd,
	const char *name,
	const void *value,
	size_t size,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fsetxattr, fd, (uintptr_t)name,
			 (uintptr_t)value, size, flags, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the listxattr operation.
 */
ssize_t
listxattr(
	const char *path,
	char *list,
	size_t size)
{
	ssize_t function_result;

	/* Computes the function result. */
	function_result = (ssize_t)call(KERN_SYS_listxattr, (uintptr_t)path,
			     (uintptr_t)list, size, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the llistxattr operation.
 */
ssize_t
llistxattr(
	const char *path,
	char *list,
	size_t size)
{
	ssize_t function_result;

	/* Computes the function result. */
	function_result = (ssize_t)call(KERN_SYS_llistxattr, (uintptr_t)path,
			     (uintptr_t)list, size, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the flistxattr operation.
 */
ssize_t
flistxattr(
	int fd,
	char *list,
	size_t size)
{
	ssize_t function_result;

	/* Computes the function result. */
	function_result = (ssize_t)call(KERN_SYS_flistxattr, fd, (uintptr_t)list, size,
			     0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the removexattr operation.
 */
int
removexattr(
	const char *path,
	const char *name)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_removexattr, (uintptr_t)path,
			 (uintptr_t)name, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the lremovexattr operation.
 */
int
lremovexattr(
	const char *path,
	const char *name)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_lremovexattr, (uintptr_t)path,
			 (uintptr_t)name, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fremovexattr operation.
 */
int
fremovexattr(
	int fd,
	const char *name)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fremovexattr, fd, (uintptr_t)name, 0, 0, 0,
			 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the nanosleep operation.
 */
int
nanosleep(
	const struct timespec *request,
	struct timespec *remain)
{
	int result;

	cancel_point();
	result = (int)call(KERN_SYS_nanosleep, (uintptr_t)request,
			   (uintptr_t)remain, 0, 0, 0, 0);
	cancel_point();

	/* Returns the computed result. */
	return result;
}

/*
 * Starts a child in a sandbox from its first instruction (ws168-p002;
 * <sandbox.h>).
 */
pid_t
sandbox_spawn(
	const struct sandbox_spawn *request)
{
	pid_t child;

	/* The kernel reads the request (its size first) and starts the child. */
	child = (pid_t)call(KERN_SYS_sandbox_spawn, (uintptr_t)request, 0, 0, 0, 0, 0);
	if (child < 0)
		return -1;

	/* Succeeded: the child's process ID. */
	return child;
}

/*
 * Implements the waitpid operation.
 *
 * It is a cancellation point also while it sleeps.  A child that was reaped is
 * never lost to a cancellation: the call returns its ID, and the cancellation
 * stays pending for the next cancellation point.
 */
pid_t
waitpid(
	pid_t pid,
	int *status,
	int options)
{
	pid_t result;
	unsigned flag;
	int error;

	cancel_point();

	/* Asks the kernel to end the sleep on a cancellation, if one may come. */
	flag = wait_cancel_flag();
	result = (pid_t)call(KERN_SYS_waitpid, (uintptr_t)pid,
			     (uintptr_t)status, (uintptr_t)options,
			     (uintptr_t)flag, 0, 0);

	/*
	 * A kernel which predates the flag refuses it with EINVAL before it
	 * looks at any child, so the call is made once more without it.
	 */
	if (result < 0 &&
	    errno == EINVAL &&
	    flag != 0U) {
		result = (pid_t)call(KERN_SYS_waitpid, (uintptr_t)pid,
				     (uintptr_t)status, (uintptr_t)options,
				     0, 0, 0);
	}

	/* Acts on a cancellation only when the wait ended without a child. */
	if (result < 0 && errno == EINTR) {
		error = errno;
		cancel_point();
		errno = error;
	}

	/* Returns the child, zero, or -1 with errno set. */
	return result;
}

/*
 * Waits for a child without being a cancellation point, for the waits the
 * library makes for a child of its own.
 *
 * A signal does not end it: a child left unwaited would stay a zombie.
 */
pid_t
__waitpid_nocancel(
	pid_t pid,
	int *status,
	int options)
{
	pid_t result;

	/* Waits again for as long as a signal interrupts the sleep. */
	do {
		result = (pid_t)call(KERN_SYS_waitpid, (uintptr_t)pid,
				     (uintptr_t)status, (uintptr_t)options,
				     0, 0, 0);
	} while (result < 0 && errno == EINTR);

	/* Returns the child, zero, or -1 with errno set. */
	return result;
}

/*
 * Implements the ptrace operation.
 *
 * What the address and the data mean depends on the request.  A request
 * that reports a word returns it, so a caller that cannot rule out the
 * word being -1 clears errno before the call and reads it after.
 */
int
ptrace(
	int request,
	pid_t pid,
	void *addr,
	int data)
{
	int result;

	result = (int)call(KERN_SYS_ptrace, (uintptr_t)request,
			   (uintptr_t)pid, (uintptr_t)addr,
			   (uintptr_t)data, 0, 0);

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the wait4 operation.
 *
 * Reaps a child as waitpid does, and reports what it spent while it ran.
 * The usage may be a null pointer, in which case only the reaping happens
 * and nothing is written.
 */
pid_t
wait4(
	pid_t pid,
	int *status,
	int options,
	struct rusage *usage)
{
	pid_t result;
	unsigned flag;
	int error;

	cancel_point();

	/* Asks the kernel to end the sleep on a cancellation, if one may come. */
	flag = wait_cancel_flag();
	result = (pid_t)call(KERN_SYS_wait4, (uintptr_t)pid,
			     (uintptr_t)status, (uintptr_t)options,
			     (uintptr_t)usage, (uintptr_t)flag, 0);

	/* A kernel which predates the flag refuses it: asks once without it. */
	if (result < 0 &&
	    errno == EINVAL &&
	    flag != 0U) {
		result = (pid_t)call(KERN_SYS_wait4, (uintptr_t)pid,
				     (uintptr_t)status, (uintptr_t)options,
				     (uintptr_t)usage, 0, 0);
	}

	/* Acts on a cancellation only when the wait ended without a child. */
	if (result < 0 && errno == EINTR) {
		error = errno;
		cancel_point();
		errno = error;
	}

	/* Returns the child, zero, or -1 with errno set. */
	return result;
}

/*
 * Implements the madvise operation.
 *
 * Every value is advice, and a system may act on it or ignore it as it
 * sees fit; zedBSD checks what it was given and does nothing with it.  The
 * checking is the part that matters: a program passing an address it does
 * not own, or advice that does not exist, is told so here rather than
 * carrying the mistake somewhere it is harder to see.
 */
int
madvise(
	void *address,
	size_t length,
	int advice)
{
	/* Rejects advice that names nothing. */
	switch (advice) {
	case MADV_NORMAL:
	case MADV_RANDOM:
	case MADV_SEQUENTIAL:
	case MADV_WILLNEED:
	case MADV_DONTNEED:
	case MADV_FREE:
		break;
	default:
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* A length of nothing advises about nothing, and is not a fault. */
	if (length == 0)
		return 0;

	/* The address must be one a mapping could begin at. */
	if (((uintptr_t)address & (uintptr_t)(getpagesize() - 1)) != 0) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix_madvise operation.
 *
 * The same advice under the name the standard gives it.  It differs in how
 * it fails: an error is returned rather than left in errno.
 */
int
posix_madvise(
	void *address,
	size_t length,
	int advice)
{
	int saved;
	int result;

	saved = errno;
	result = madvise(address, length, advice);

	/* Handles a failure, which this interface returns rather than sets. */
	if (result != 0) {
		result = errno;
		errno = saved;

		/* Returns the computed result. */
		return result;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the clock nanosleep operation.
 */
int
clock_nanosleep(
	clockid_t clock_id,
	int flags,
	const struct timespec *request,
	struct timespec *remain)
{
	struct timespec delay, now;
	int saved_errno;
	int result;

	saved_errno = errno;

	/* Handles the request availability. */
	if (request == NULL || request->tv_sec < 0 || request->tv_nsec < 0 ||
	    request->tv_nsec >= 1000000000L ||
	    (clock_id != CLOCK_MONOTONIC && clock_id != CLOCK_REALTIME) ||
	    (flags & ~TIMER_ABSTIME) != 0)

		/* Returns the computed result. */
		return EINVAL;

	/* Checks the active flags. */
	if ((flags & TIMER_ABSTIME) == 0) {
		result = nanosleep(request, remain);

		/* Checks the operation result. */
		if (result == 0) {
			errno = saved_errno;

			/* Reports successful completion. */
			return 0;
		}
		result = errno;
		errno = saved_errno;

		/* Returns the computed result. */
		return result;
	}

	/* Handles a failed clock gettime operation. */
	if (clock_gettime(clock_id, &now) != 0) {
		result = errno;
		errno = saved_errno;

		/* Returns the computed result. */
		return result;
	}
	delay.tv_sec = request->tv_sec - now.tv_sec;
	delay.tv_nsec = request->tv_nsec - now.tv_nsec;

	/* Handles the delay condition. */
	if (delay.tv_nsec < 0) {
		delay.tv_nsec += 1000000000L;
		delay.tv_sec--;
	}

	/* Handles the delay condition. */
	if (delay.tv_sec < 0) {
		errno = saved_errno;

		/* Reports successful completion. */
		return 0;
	}
	result = nanosleep(&delay, NULL);

	/* Checks the operation result. */
	if (result == 0) {
		errno = saved_errno;

		/* Reports successful completion. */
		return 0;
	}
	result = errno;
	errno = saved_errno;

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the sleep operation.
 */
unsigned
sleep(
	unsigned seconds)
{
	struct timespec request = {(time_t)seconds, 0}, remain = {0, 0};

	/* Handles a failed nanosleep operation. */
	if (nanosleep(&request, &remain) == 0)
		return 0;

	/* Returns the computed result. */
	return (unsigned)remain.tv_sec + (remain.tv_nsec != 0);
}

/*
 * The timer of alarm, kept in one 32-bit word so that it is published
 * atomically and lock-free on every port: the timer id plus one, so that zero
 * means that no timer has been made.  A process created by fork does not own
 * its parent's timer (kernel timers are not inherited), so the child puts the
 * word back to zero before it runs (alarm_fork_child).
 *
 * alarm is async-signal-safe (XSH 2.4.3), so it takes no lock: a signal
 * handler that calls it while the interrupted code is inside alarm would wait
 * for that code for ever.  Instead every caller that finds no timer makes one
 * of its own and tries to publish it with a compare-exchange; the callers that
 * lose delete their timer and use the published one.
 */
static volatile uint32_t alarm_slot;

/*
 * Forgets the timer of alarm in a forked child, which does not inherit it.
 *
 * It is a single atomic store, so the async-signal-safe _Fork may call it.
 */
static void
alarm_fork_child(
	void)
{
	__atomic_store_n(&alarm_slot, 0U, __ATOMIC_RELEASE);
}

/*
 * Implements the alarm operation.
 */
unsigned
alarm(
	unsigned seconds)
{
	struct sigevent event;
	struct itimerspec value, old_value;
	uint32_t slot, wanted;
	timer_t made, alarm_timer;

	/* Finds the timer of this process, or publishes one. */
	for (;;) {
		slot = __atomic_load_n(&alarm_slot, __ATOMIC_ACQUIRE);

		/* Uses the timer that this process has published. */
		if (slot != 0U) {
			alarm_timer = (timer_t)(slot - 1U);
			break;
		}
		memset(&event, 0, sizeof(event));
		event.sigev_notify = SIGEV_SIGNAL;
		event.sigev_signo = SIGALRM;

		/* Handles a failed timer create operation. */
		if (timer_create(CLOCK_MONOTONIC, &event, &made) != 0)
			return 0;
		wanted = (uint32_t)made + 1U;

		/* Handles an id that cannot be told from no timer. */
		if (wanted == 0U) {
			(void)timer_delete(made);
			return 0;
		}

		/* Publishes the new timer if no one has done it first. */
		if (__atomic_compare_exchange_n(&alarm_slot, &slot, wanted, 0,
						__ATOMIC_ACQ_REL,
						__ATOMIC_ACQUIRE)) {
			alarm_timer = made;
			break;
		}

		/* Gives up the new timer: another caller was first. */
		(void)timer_delete(made);
	}
	memset(&value, 0, sizeof(value));
	value.it_value.tv_sec = (time_t)seconds;

	/* Handles a failed timer settime operation. */
	if (timer_settime(alarm_timer, 0, &value, &old_value) != 0)
		return 0;

	/* Returns the computed result. */
	return (unsigned)old_value.it_value.tv_sec +
	       (old_value.it_value.tv_nsec != 0);
}

/*
 * Implements the usleep operation.
 */
int
usleep(
	useconds_t microseconds)
{
	int function_result;
	struct timespec request;

	/* Handles the microseconds condition. */
	if (microseconds >= 1000000U) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	request.tv_sec = 0;
	request.tv_nsec = (long)microseconds * 1000L;

	/* Obtains the nanosleep result. */
	function_result = nanosleep(&request, NULL);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pause operation.
 */
int
pause(
	void)
{
	int function_result;
	sigset_t mask;

	/* Handles a failed sigprocmask operation. */
	if (sigprocmask(SIG_SETMASK, NULL, &mask) != 0)
		return -1;

	/* Obtains the sigsuspend result. */
	function_result = sigsuspend(&mask);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the wait operation.
 */
pid_t
wait(
	int *status)
{
	pid_t function_result;

	/* Obtains the waitpid result. */
	function_result = waitpid(-1, status, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the waitid operation.
 */
int
waitid(
	idtype_t type,
	id_t id,
	siginfo_t *information,
	int options)
{
	int result;
	unsigned flag;
	int error;

	cancel_point();

	/* Asks the kernel to end the sleep on a cancellation, if one may come. */
	flag = wait_cancel_flag();
	result = (int)call(KERN_SYS_waitid, type, id, (uintptr_t)information,
			   options, (uintptr_t)flag, 0);

	/* A kernel which predates the flag refuses it: asks once without it. */
	if (result < 0 &&
	    errno == EINVAL &&
	    flag != 0U) {
		result = (int)call(KERN_SYS_waitid, type, id,
				   (uintptr_t)information, options, 0, 0);
	}

	/* Acts on a cancellation only when the wait ended without a report. */
	if (result < 0 && errno == EINTR) {
		error = errno;
		cancel_point();
		errno = error;
	}

	/* Returns zero, or -1 with errno set. */
	return result;
}

/*
 * Implements the getrlimit operation.
 */
int
getrlimit(
	int resource,
	struct rlimit *limit)
{
	struct rlimit_record wire;
	int result;

	/* Handles the limit availability. */
	if (limit == NULL) {
		errno = EFAULT;

		/* Reports operation failure. */
		return -1;
	}
	result = (int)call(KERN_SYS_getrlimit, resource, (uintptr_t)&wire, 0,
			   0, 0, 0);

	/* Checks the operation result. */
	if (result == 0) {
		limit->rlim_cur = wire.current;
		limit->rlim_max = wire.maximum;
	}

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the setrlimit operation.
 */
int
setrlimit(
	int resource,
	const struct rlimit *limit)
{
	int function_result;
	struct rlimit_record wire;

	/* Handles the limit availability. */
	if (limit == NULL) {
		errno = EFAULT;

		/* Reports operation failure. */
		return -1;
	}
	wire.current = limit->rlim_cur;
	wire.maximum = limit->rlim_max;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setrlimit, resource, (uintptr_t)&wire, 0, 0,
			 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the posix spawn file actions init operation.
 */
int
posix_spawn_file_actions_init(
	posix_spawn_file_actions_t *actions)
{
	/* Handles the actions availability. */
	if (actions == NULL)
		return EINVAL;
	memset(actions, 0, sizeof(*actions));

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawn file actions destroy operation.
 */
int
posix_spawn_file_actions_destroy(
	posix_spawn_file_actions_t *actions)
{
	/* Handles the actions availability. */
	if (actions == NULL)
		return EINVAL;
	memset(actions, 0, sizeof(*actions));

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawn file actions addclose operation.
 */
int
posix_spawn_file_actions_addclose(
	posix_spawn_file_actions_t *actions,
	int fd)
{
	struct __spawn_action *a;

	/* Checks the file descriptor. */
	if (fd < 0)
		return EBADF;
	a = spawn_action_add(actions);

	/* Handles the a availability. */
	if (a == NULL)
		return EINVAL;
	memset(a, 0, sizeof(*a));
	a->operation = SPAWN_ACTION_CLOSE;
	a->descriptor = fd;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawn file actions adddup2 operation.
 */
int
posix_spawn_file_actions_adddup2(
	posix_spawn_file_actions_t *actions,
	int fd,
	int newfd)
{
	struct __spawn_action *a;

	/* Checks the file descriptor. */
	if (fd < 0 || newfd < 0)
		return EBADF;
	a = spawn_action_add(actions);

	/* Handles the a availability. */
	if (a == NULL)
		return EINVAL;
	memset(a, 0, sizeof(*a));
	a->operation = SPAWN_ACTION_DUP2;
	a->descriptor = fd;
	a->new_descriptor = newfd;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawn file actions addopen operation.
 */
int
posix_spawn_file_actions_addopen(
	posix_spawn_file_actions_t *actions,
	int fd,
	const char *path,
	int flags,
	mode_t mode)
{
	struct __spawn_action *a;
	size_t n;

	/* Handles the path availability. */
	if (fd < 0 || path == NULL)
		return EINVAL;
	n = strlen(path);

	/* Checks the current item count. */
	if (n >= KERN_SPAWN_PATH_MAX)
		return ENAMETOOLONG;
	a = spawn_action_add(actions);

	/* Handles the a availability. */
	if (a == NULL)
		return EINVAL;
	memset(a, 0, sizeof(*a));
	a->operation = SPAWN_ACTION_OPEN;
	a->descriptor = fd;
	a->flags = flags;
	a->mode = mode;
	memcpy(a->path, path, n + 1U);

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawn file actions addchdir operation.
 */
int
posix_spawn_file_actions_addchdir(
	posix_spawn_file_actions_t *actions,
	const char *path)
{
	struct __spawn_action *action;
	size_t length;

	/* Handles the actions availability. */
	if (actions == NULL || path == NULL)
		return EINVAL;
	length = strlen(path);

	/* Checks the current data length. */
	if (length >= KERN_SPAWN_PATH_MAX)
		return ENAMETOOLONG;
	action = spawn_action_add(actions);

	/* Handles the action availability. */
	if (action == NULL)
		return EINVAL;
	memset(action, 0, sizeof(*action));
	action->operation = SPAWN_ACTION_CHDIR;
	memcpy(action->path, path, length + 1U);

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawn file actions addfchdir operation.
 */
int
posix_spawn_file_actions_addfchdir(
	posix_spawn_file_actions_t *actions,
	int descriptor)
{
	struct __spawn_action *action;

	/* Handles the actions availability. */
	if (actions == NULL)
		return EINVAL;

	/* Checks the file descriptor. */
	if (descriptor < 0)
		return EBADF;
	action = spawn_action_add(actions);

	/* Handles the action availability. */
	if (action == NULL)
		return EINVAL;
	memset(action, 0, sizeof(*action));
	action->operation = SPAWN_ACTION_FCHDIR;
	action->descriptor = descriptor;

	/* Reports successful completion. */
	return 0;
}

/*
 * Adds an action that closes every descriptor from one on in the child,
 * as glibc's and FreeBSD's function of the same name: a descriptor that is
 * not open is no failure.  Returns 0, EBADF for a negative descriptor, or
 * EINVAL when the actions are full.
 */
int
posix_spawn_file_actions_addclosefrom_np(
	posix_spawn_file_actions_t *actions,
	int from)
{
	struct __spawn_action *action;

	/* The actions, and a descriptor number. */
	if (actions == NULL)
		return EINVAL;
	if (from < 0)
		return EBADF;

	/* A place among the actions. */
	action = spawn_action_add(actions);
	if (action == NULL)
		return EINVAL;

	/* Succeeded: the action is recorded. */
	memset(action, 0, sizeof(*action));
	action->operation = SPAWN_ACTION_CLOSEFROM;
	action->descriptor = from;
	return 0;
}

/*
 * Adds an action that makes the child's process group the foreground group
 * of the terminal open on a descriptor, as glibc's function of the same
 * name: the child calls tcsetpgrp(descriptor, getpgrp()) when the actions
 * reach it, after POSIX_SPAWN_SETPGROUP has put it in its group.  SIGTTOU
 * is blocked meanwhile, so that a child still in the background group is
 * not stopped by it.  A job-control shell starts a foreground job this way
 * without copying itself.  Returns 0, EBADF for a negative descriptor, or
 * EINVAL when the actions are full.
 */
int
posix_spawn_file_actions_addtcsetpgrp_np(
	posix_spawn_file_actions_t *actions,
	int descriptor)
{
	struct __spawn_action *action;

	/* The actions, and a descriptor number. */
	if (actions == NULL)
		return EINVAL;
	if (descriptor < 0)
		return EBADF;

	/* A place among the actions. */
	action = spawn_action_add(actions);
	if (action == NULL)
		return EINVAL;

	/* Succeeded: the action is recorded. */
	memset(action, 0, sizeof(*action));
	action->operation = SPAWN_ACTION_TCSETPGRP;
	action->descriptor = descriptor;
	return 0;
}

/*
 * Adds a chdir action under the name glibc gives it.
 *
 * gnulib and programs written for glibc look for the _np names; they are
 * the standard functions.
 */
int
posix_spawn_file_actions_addchdir_np(
	posix_spawn_file_actions_t *actions,
	const char *path)
{
	int error;

	/* Records the action under its standard name. */
	error = posix_spawn_file_actions_addchdir(actions, path);
	if (error != 0)
		return error;

	/* Succeeded: the action is queued. */
	return 0;
}

/*
 * Adds an fchdir action under the name glibc gives it.
 */
int
posix_spawn_file_actions_addfchdir_np(
	posix_spawn_file_actions_t *actions,
	int fd)
{
	int error;

	/* Records the action under its standard name. */
	error = posix_spawn_file_actions_addfchdir(actions, fd);
	if (error != 0)
		return error;

	/* Succeeded: the action is queued. */
	return 0;
}

/*
 * Implements the posix spawnattr init operation.
 */
int
posix_spawnattr_init(
	posix_spawnattr_t *attr)
{
	/* Handles the attr availability. */
	if (attr == NULL)
		return EINVAL;
	memset(attr, 0, sizeof(*attr));

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawnattr destroy operation.
 */
int
posix_spawnattr_destroy(
	posix_spawnattr_t *attr)
{
	/* Handles the attr availability. */
	if (attr == NULL)
		return EINVAL;
	memset(attr, 0, sizeof(*attr));

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawnattr getflags operation.
 */
int
posix_spawnattr_getflags(
	const posix_spawnattr_t *attr,
	short *flags)
{
	/* Handles the attr availability. */
	if (attr == NULL || flags == NULL)
		return EINVAL;
	*flags = attr->flags;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawnattr setflags operation.
 */
int
posix_spawnattr_setflags(
	posix_spawnattr_t *attr,
	short flags)
{
	/* Handles the attr availability. */
	if (attr == NULL ||
	    (flags & ~(POSIX_SPAWN_RESETIDS | POSIX_SPAWN_SETPGROUP |
		       POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK |
		       POSIX_SPAWN_SETSID)) != 0)

		/* Returns the computed result. */
		return EINVAL;
	attr->flags = flags;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawnattr getpgroup operation.
 */
int
posix_spawnattr_getpgroup(
	const posix_spawnattr_t *attr,
	pid_t *pgroup)
{
	/* Handles the attr availability. */
	if (attr == NULL || pgroup == NULL)
		return EINVAL;
	*pgroup = attr->pgroup;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawnattr setpgroup operation.
 */
int
posix_spawnattr_setpgroup(
	posix_spawnattr_t *attr,
	pid_t pgroup)
{
	/* Handles the attr availability. */
	if (attr == NULL || pgroup < 0)
		return EINVAL;
	attr->pgroup = pgroup;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawnattr getsigmask operation.
 */
int
posix_spawnattr_getsigmask(
	const posix_spawnattr_t *attr,
	sigset_t *set)
{
	/* Handles the attr availability. */
	if (attr == NULL || set == NULL)
		return EINVAL;
	*set = attr->sigmask;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawnattr setsigmask operation.
 */
int
posix_spawnattr_setsigmask(
	posix_spawnattr_t *attr,
	const sigset_t *set)
{
	sigset_t public_mask;

	public_mask = ((sigset_t)1ULL << SIGRTMAX) - 1U;

	/* Handles the attr availability. */
	if (attr == NULL || set == NULL)
		return EINVAL;
	attr->sigmask = *set & public_mask;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawnattr getsigdefault operation.
 */
int
posix_spawnattr_getsigdefault(
	const posix_spawnattr_t *attr,
	sigset_t *set)
{
	/* Handles the attr availability. */
	if (attr == NULL || set == NULL)
		return EINVAL;
	*set = attr->sigdefault;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawnattr setsigdefault operation.
 */
int
posix_spawnattr_setsigdefault(
	posix_spawnattr_t *attr,
	const sigset_t *set)
{
	sigset_t public_mask;

	public_mask = ((sigset_t)1ULL << SIGRTMAX) - 1U;

	/* Handles the attr availability. */
	if (attr == NULL || set == NULL)
		return EINVAL;
	attr->sigdefault = *set & public_mask;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the posix spawn operation.
 */
int
posix_spawn(
	pid_t *result,
	const char *path,
	const posix_spawn_file_actions_t *actions,
	const posix_spawnattr_t *attr,
	char *const argv[],
	char *const envp[])
{
	int error;

	/* Spawns the program at the path. */
	error = posix_spawn_common(result, path, actions, attr, argv, envp, 0);

	/* Succeeded: 0, or the error number of the failure. */
	return error;
}

/*
 * Implements the posix spawnp operation.
 */
int
posix_spawnp(
	pid_t *result,
	const char *file,
	const posix_spawn_file_actions_t *actions,
	const posix_spawnattr_t *attr,
	char *const argv[],
	char *const envp[])
{
	int error;

	/* Spawns the program, looked up on PATH. */
	error = posix_spawn_common(result, file, actions, attr, argv, envp, 1);

	/* Succeeded: 0, or the error number of the failure. */
	return error;
}

#if defined(__x86_64__)
/*
 * Sets errno for a vfork that failed; the assembly entry jumps here with
 * the negative error, as the caller's own return.
 */
long
__vfork_error(
	long raw)
{
	/* Stores the error, as a failed call does. */
	errno = (int)-raw;

	/* Reports the failure to vfork's caller. */
	return -1;
}
#else
/*
 * Implements vfork where the vfork system call has no entry yet: a fork,
 * which gives every guarantee vfork gives.
 */
pid_t
vfork(
	void)
{
	pid_t child;

	/* Forks a copy of the address space. */
	child = fork();

	/* Succeeded: the child's pid, 0 in the child, or -1. */
	return child;
}
#endif

/*
 * Implements the fork operation.
 *
 * Lock acquisition order across fork() (released in exact reverse order in
 * both the child and the parent, including on failed fork):
 *   1. __pthread_fork_prepare(): atfork_lock -> user prepare handlers ->
 *      rtld -> system_lock -> [account_lock -> utmp_lock -> log_lock ->
 *      environment_lock -> heap_lock if threads exist; setenv/putenv
 *      allocate outside environment_lock]
 *   2. __stdlib_fork_prepare(): [handler_lock -> random_lock if threads exist]
 *   3. Leaf libc locks (only when __libc_threads_created() != 0):
 *      timezone_lock -> random state_lock -> random48 global_lock ->
 *      locale_lock_word -> locale_cache_lock -> resolver_counter_lock
 *   4. __libc_atomic_fork_prepare(): atomic_locks[]
 */
pid_t
fork(
	void)
{
	pid_t result;
	unsigned leaf_locks_held;

	/* Handles the pthread fork prepare availability. */
	if (__pthread_fork_prepare != NULL)
		__pthread_fork_prepare();

	/* Holds the stdlib spin locks after user atfork prepare handlers and before leaf locks. */
	if (__stdlib_fork_prepare != NULL)
		__stdlib_fork_prepare();

	/* Decides once after user prepare handlers whether leaf libc locks must be held. */
	leaf_locks_held = 0U;
	if (__libc_threads_created != NULL && __libc_threads_created() != 0U)
		leaf_locks_held = 1U;

	/* Acquires the leaf libc locks in fixed order when secondary threads exist. */
	if (leaf_locks_held != 0U) {
		timezone_acquire();
		__random_fork_lock();
		__random48_fork_lock();
		__locale_fork_lock();
		__locale_db_fork_lock();
		__resolver_fork_lock();
	}

	/* Holds the atomic runtime's lock words last, after the handlers that may still use them. */
	__libc_atomic_fork_prepare();

	/* Copies the process; the child sees 0. */
	result = (pid_t)call(KERN_SYS_fork, 0, 0, 0, 0, 0, 0);

	/* Gives the lock words back first, before the handlers that may use them (a failed fork is the parent's). */
	if (result == 0) {
		__libc_atomic_fork_child();
		if (leaf_locks_held != 0U) {
			__resolver_fork_unlock();
			__locale_db_fork_unlock();
			__locale_fork_unlock();
			__random48_fork_unlock();
			__random_fork_unlock();
			timezone_release();
		}
		__resolver_fork_child();
		__syslog_fork_child();
		if (__stdlib_fork_child != NULL)
			__stdlib_fork_child();
		alarm_fork_child();
		__atomic_store_n(&__libc_program_threads, 1U, __ATOMIC_RELEASE);
	} else {
		__libc_atomic_fork_parent();
		if (leaf_locks_held != 0U) {
			__resolver_fork_unlock();
			__locale_db_fork_unlock();
			__locale_fork_unlock();
			__random48_fork_unlock();
			__random_fork_unlock();
			timezone_release();
		}
		if (__stdlib_fork_parent != NULL)
			__stdlib_fork_parent();
	}

	/* Checks the operation result. */
	if (result == 0) {
		/*
 * Kernel timers are not inherited.  Reset libc's SIGEV_THREAD
		 * generation and reserved signal before user atfork handlers
		 * run. */
		if (__libc_sigev_fork_child != NULL)
			__libc_sigev_fork_child();

		/* Handles the pthread fork child availability. */
		if (__pthread_fork_child != NULL)
			__pthread_fork_child();
	} else if (__pthread_fork_parent != NULL) {
		__pthread_fork_parent();
	}

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the Fork operation.
 */
pid_t
_Fork(
	void)
{
	pid_t function_result;

	/*
	 * The kernel primitive already has fork semantics.  In contrast to
	 * fork(), this async-signal-safe entry deliberately runs neither user
	 * pthread_atfork handlers nor libc's pthread child recovery hooks.
	 */
	/* Computes the function result. */
	function_result = (pid_t)call(KERN_SYS_fork, 0, 0, 0, 0, 0, 0);

	/* The child does not inherit the timer of alarm, nor the other threads. */
	if (function_result == 0) {
		alarm_fork_child();
		__atomic_store_n(&__libc_program_threads, 1U, __ATOMIC_RELEASE);
	}

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the execve operation.
 */
int
execve(
	const char *path,
	char *const argv[],
	char *const envp[])
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_execve, (uintptr_t)path, (uintptr_t)argv,
			 (uintptr_t)envp, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the execv operation.
 */
int
execv(
	const char *path,
	char *const argv[])
{
	int function_result;

	/* Obtains the execve result. */
	function_result = execve(path, argv, environ);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the execvp operation.
 */
int
execvp(
	const char *file,
	char *const argv[])
{
	int function_result;

	/* Obtains the exec search result. */
	function_result = exec_search(file, argv, environ);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fexecve operation.
 */
int
fexecve(
	int descriptor,
	char *const argv[],
	char *const envp[])
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fexecve, descriptor, (uintptr_t)argv,
			 (uintptr_t)envp, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the execl operation.
 */
int
execl(
	const char *path,
	const char *first,
	...)
{
	va_list arguments;
	int result;
	va_start(arguments, first);
	result = exec_varargs(path, first, arguments, 0, 0);
	va_end(arguments);

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the execle operation.
 */
int
execle(
	const char *path,
	const char *first,
	...)
{
	va_list arguments;
	int result;
	va_start(arguments, first);
	result = exec_varargs(path, first, arguments, 0, 1);
	va_end(arguments);

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the execlp operation.
 */
int
execlp(
	const char *file,
	const char *first,
	...)
{
	va_list arguments;
	int result;
	va_start(arguments, first);
	result = exec_varargs(file, first, arguments, 1, 0);
	va_end(arguments);

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the getpid operation.
 */
pid_t
getpid(
	void)
{
	pid_t function_result;

	/* Computes the function result. */
	function_result = (pid_t)call(KERN_SYS_getpid, 0, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the sched yield operation.
 */
int
sched_yield(
	void)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_sched_yield, 0, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getppid operation.
 */
pid_t
getppid(
	void)
{
	pid_t function_result;

	/* Computes the function result. */
	function_result = (pid_t)call(KERN_SYS_getppid, 0, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getpgrp operation.
 */
pid_t
getpgrp(
	void)
{
	pid_t function_result;

	/* Computes the function result. */
	function_result = (pid_t)call(KERN_SYS_getpgrp, 0, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getpgid operation.
 */
pid_t
getpgid(
	pid_t pid)
{
	pid_t function_result;

	/* Computes the function result. */
	function_result = (pid_t)call(KERN_SYS_getpgid, pid, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setpgid operation.
 */
int
setpgid(
	pid_t pid,
	pid_t pgid)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setpgid, pid, pgid, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setsid operation.
 */
pid_t
setsid(
	void)
{
	pid_t function_result;

	/* Computes the function result. */
	function_result = (pid_t)call(KERN_SYS_setsid, 0, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getsid operation.
 */
pid_t
getsid(
	pid_t pid)
{
	pid_t function_result;

	/* Computes the function result. */
	function_result = (pid_t)call(KERN_SYS_getsid, pid, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getuid operation.
 */
uid_t
getuid(
	void)
{
	uid_t function_result;

	/* Computes the function result. */
	function_result = (uid_t)call(KERN_SYS_getuid, 0, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getresuid operation.
 */
int
getresuid(
	uid_t *real,
	uid_t *effective,
	uid_t *saved)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_getresuid, (uintptr_t)real,
			 (uintptr_t)effective, (uintptr_t)saved, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the geteuid operation.
 */
uid_t
geteuid(
	void)
{
	uid_t function_result;

	/* Computes the function result. */
	function_result = (uid_t)call(KERN_SYS_geteuid, 0, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getgid operation.
 */
gid_t
getgid(
	void)
{
	gid_t function_result;

	/* Computes the function result. */
	function_result = (gid_t)call(KERN_SYS_getgid, 0, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getresgid operation.
 */
int
getresgid(
	gid_t *real,
	gid_t *effective,
	gid_t *saved)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_getresgid, (uintptr_t)real,
			 (uintptr_t)effective, (uintptr_t)saved, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getegid operation.
 */
gid_t
getegid(
	void)
{
	gid_t function_result;

	/* Computes the function result. */
	function_result = (gid_t)call(KERN_SYS_getegid, 0, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getgroups operation.
 */
int
getgroups(
	int count,
	gid_t groups[])
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_getgroups, count, (uintptr_t)groups, 0, 0,
			 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setuid operation.
 */
int
setuid(
	uid_t id)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setuid, id, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the seteuid operation.
 */
int
seteuid(
	uid_t id)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_seteuid, id, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setgid operation.
 */
int
setgid(
	gid_t id)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setgid, id, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setegid operation.
 */
int
setegid(
	gid_t id)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setegid, id, 0, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setgroups operation.
 */
int
setgroups(
	size_t count,
	const gid_t groups[])
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setgroups, count, (uintptr_t)groups, 0, 0,
			 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setreuid operation.
 */
int
setreuid(
	uid_t real,
	uid_t effective)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setreuid, real, effective, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setresuid operation.
 */
int
setresuid(
	uid_t real,
	uid_t effective,
	uid_t saved)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setresuid, real, effective, saved, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setregid operation.
 */
int
setregid(
	gid_t real,
	gid_t effective)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setregid, real, effective, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the setresgid operation.
 */
int
setresgid(
	gid_t real,
	gid_t effective,
	gid_t saved)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_setresgid, real, effective, saved, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the stat operation.
 */
int
stat(
	const char *path,
	struct stat *status)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_stat, (uintptr_t)path, (uintptr_t)status, 0,
			 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the lstat operation.
 */
int
lstat(
	const char *path,
	struct stat *status)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_lstat, (uintptr_t)path, (uintptr_t)status,
			 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fstatat operation.
 */
int
fstatat(
	int dirfd,
	const char *path,
	struct stat *status,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fstatat, dirfd, (uintptr_t)path,
			 (uintptr_t)status, flags, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the access operation.
 */
int
access(
	const char *path,
	int mode)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_access, (uintptr_t)path, mode, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the faccessat operation.
 */
int
faccessat(
	int dirfd,
	const char *path,
	int mode,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_faccessat, dirfd, (uintptr_t)path, mode,
			 flags, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the chmod operation.
 */
int
chmod(
	const char *path,
	mode_t mode)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_chmod, (uintptr_t)path, mode, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fchmod operation.
 */
int
fchmod(
	int fd,
	mode_t mode)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fchmod, fd, mode, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fchmodat operation.
 */
int
fchmodat(
	int dirfd,
	const char *path,
	mode_t mode,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fchmodat, dirfd, (uintptr_t)path, mode,
			 flags, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the chown operation.
 */
int
chown(
	const char *path,
	uid_t uid,
	gid_t gid)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_chown, (uintptr_t)path, uid, gid, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fchown operation.
 */
int
fchown(
	int fd,
	uid_t uid,
	gid_t gid)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fchown, fd, uid, gid, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the lchown operation.
 */
int
lchown(
	const char *path,
	uid_t uid,
	gid_t gid)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_lchown, (uintptr_t)path, uid, gid, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fchownat operation.
 */
int
fchownat(
	int dirfd,
	const char *path,
	uid_t uid,
	gid_t gid,
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_fchownat, dirfd, (uintptr_t)path, uid, gid,
			 flags, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the utimensat operation.
 */
int
utimensat(
	int dirfd,
	const char *path,
	const struct timespec times[2],
	int flags)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_utimensat, dirfd, (uintptr_t)path,
			 (uintptr_t)times, flags, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Sets a file's access and modification times in whole seconds.
 *
 * A null times pointer sets both to now, as utimensat() does with a null
 * array.
 */
int
utime(
	const char *path,
	const struct utimbuf *times)
{
	struct timespec stamps[2];
	int error;

	/* Sets both times to now when no times are given. */
	if (times == NULL) {
		error = utimensat(AT_FDCWD, path, NULL, 0);
		if (error != 0)
			return -1;

		/* Succeeded: the file carries the current time. */
		return 0;
	}

	/* Spells the seconds as timespecs with no fraction. */
	stamps[0].tv_sec = times->actime;
	stamps[0].tv_nsec = 0;
	stamps[1].tv_sec = times->modtime;
	stamps[1].tv_nsec = 0;

	/* Sets the times through the modern call. */
	error = utimensat(AT_FDCWD, path, stamps, 0);
	if (error != 0)
		return -1;

	/* Succeeded: the file carries the given times. */
	return 0;
}

/*
 * Implements the futimens operation.
 */
int
futimens(
	int fd,
	const struct timespec times[2])
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_futimens, fd, (uintptr_t)times, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the isatty operation.
 */
int
isatty(
	int fd)
{
	struct termios attributes;

	/* Console, virtual terminals and PTYs share the termios contract. */
	if (tcgetattr(fd, &attributes) == 0)
		return 1;

	/* Handles the reported system error. */
	if (errno != EBADF)
		errno = ENOTTY;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the chroot operation.
 */
int
chroot(const char *path)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_chroot, (uintptr_t)path, 0, 0, 0,
			 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the gethostname operation.
 */
int
gethostname(
	char *buffer,
	size_t size)
{
	size_t length;

	length = size;

	/* Handles the buffer availability. */
	if (buffer == NULL) {
		errno = EFAULT;

		/* Reports operation failure. */
		return -1;
	}

	/* Checks the current data size. */
	if (size == 0) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed sysctlbyname operation. */
	if (sysctlbyname("kern.hostname", buffer, &length, NULL, 0) != 0)
		return -1;
	buffer[size - 1U] = '\0';

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the getentropy operation.
 */
int
getentropy(
	void *buffer,
	size_t length)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_getentropy, (uintptr_t)buffer, length, 0, 0,
			 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getrandom operation.
 *
 * The bytes come from the draw getentropy makes, taken in the largest pieces
 * one draw may be.  The kernel's generator makes a draw wait until it has
 * received its first seed, so a call made very early in the boot may sleep
 * until then; once it is seeded, nothing waits.  The caller is told how many
 * bytes it received, which is always all of them: a draw either fills its
 * piece or fails, so nothing is left over for a second call to finish.
 * GRND_NONBLOCK is accepted and changes nothing: a call made before the seed
 * still waits.
 */
ssize_t
getrandom(
	void *buffer,
	size_t length,
	unsigned int flags)
{
	unsigned char *bytes;
	size_t remaining;
	size_t chunk;

	/* Rejects a flag this system does not define, or a contradiction. */
	if ((flags & ~(unsigned int)(GRND_NONBLOCK | GRND_RANDOM |
				     GRND_INSECURE)) != 0U ||
	    (flags & (unsigned int)(GRND_RANDOM | GRND_INSECURE)) ==
	    (unsigned int)(GRND_RANDOM | GRND_INSECURE)) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Rejects a length whose count could not be reported. */
	if (length > (size_t)SSIZE_MAX) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Process each remaining element. */
	bytes = buffer;
	remaining = length;
	while (remaining != 0U) {
		chunk = remaining < (size_t)GETENTROPY_MAX ?
			remaining : (size_t)GETENTROPY_MAX;

		/* Handles a failed draw, keeping the reason it gave. */
		if (getentropy(bytes, chunk) != 0)
			return -1;
		bytes += chunk;
		remaining -= chunk;
	}

	/* Returns the computed result. */
	return (ssize_t)length;
}

/*
 * Implements the flock operation.
 */
int
flock(
	int fd,
	int operation)
{
	int function_result;

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_flock, (uintptr_t)fd,
				    (uintptr_t)operation, 0, 0, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the issetugid operation.
 */
int
issetugid(
	void)
{
	/* Returns the computed result. */
	return secure_execution != 0 ? 1 : 0;
}

/*
 * Implements the setproctitle operation.
 *
 * The title ps reports is the program's own name, a colon and a space, then
 * the caller's text; a null format asks for the title the program started
 * with.  A title that will not fit is dropped rather than shown cut in half,
 * because a half-written title says something the caller did not.
 */
void
setproctitle(
	const char *format,
	...)
{
	char title[KERN_SYSTEM_PROCESS_COMMAND_MAX];
	va_list arguments;
	int prefix;
	int used;

	/* Handles a request for the original title. */
	if (format == NULL) {
		(void)call(KERN_SYS_setproctitle, 0, 0, 0, 0, 0, 0);
		return;
	}

	/* Writes the program's name, which every title begins with. */
	prefix = snprintf(title, sizeof(title), "%s: ", getprogname());

	/* Handles a name that already fills the title. */
	if (prefix < 0 || (size_t)prefix >= sizeof(title))
		return;

	/* Appends the caller's text. */
	va_start(arguments, format);
	used = vsnprintf(title + prefix, sizeof(title) - (size_t)prefix,
			 format, arguments);
	va_end(arguments);

	/* Handles a title that does not fit. */
	if (used < 0 || (size_t)used >= sizeof(title) - (size_t)prefix)
		return;
	(void)call(KERN_SYS_setproctitle, (uintptr_t)title,
		   (uintptr_t)(prefix + used), 0, 0, 0, 0);
}

/*
 * Implements the sethostname operation.
 */
int
sethostname(
	const char *name,
	size_t length)
{
	int function_result;

	/* Handles the name availability. */
	if (name == NULL) {
		errno = EFAULT;

		/* Reports operation failure. */
		return -1;
	}

	/* Obtains the sysctlbyname result. */
	function_result = sysctlbyname("kern.hostname", NULL, NULL, name, length);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the ttyname operation.
 */
char *
ttyname(
	int fd)
{
	static char name[PATH_MAX];
	int error;

	error = ttyname_r(fd, name, sizeof(name));
	if (error != 0) {
		errno = error;
		return NULL;
	}
	return name;
}

/*
 * Implements the ttyname r operation.
 */
int
ttyname_r(
	int fd,
	char *buffer,
	size_t size)
{
	struct stat wanted;
	int first_error;
	int error;

	/* Handles the buffer availability. */
	if (buffer == NULL)
		return EINVAL;

	/* Handles a failed isatty operation. */
	if (!isatty(fd))
		return errno;
	if (fstat(fd, &wanted) != 0)
		return errno;
	if (!S_ISCHR(wanted.st_mode))
		return ENOTTY;

	/* Prefer the ordinary console name when it identifies this exact inode. */
	error = ttyname_match("/dev/console", &wanted, buffer, size);
	if (error != ENOENT)
		return error;

	/*
	 * PTY names are dynamic: discover them without depending on rdev
	 * encoding, before /dev, whose descriptor aliases (/dev/stdin and the
	 * like) are the same inode as the descriptor itself.
	 */
	first_error = ttyname_scan("/dev/pts", &wanted, buffer, size);
	if (first_error == 0 || first_error == ERANGE)
		return first_error;

	/* Then the other terminals in /dev, passing over the descriptor aliases. */
	error = ttyname_scan("/dev", &wanted, buffer, size);
	if (error == 0 || error == ERANGE)
		return error;
	if (error != ENODEV && error != ENOENT)
		return error;
	return first_error == ENOENT ? ENODEV : first_error;
}

/*
 * Tells whether name is one of /dev's names for a descriptor of the
 * process (stdin, stdout, stderr, or the fd directory), which name the
 * descriptor's file rather than a terminal of its own.
 */
static int
ttyname_is_alias(
	const char *name)
{
	/* The three standard streams. */
	if (strcmp(name, "stdin") == 0)
		return 1;
	if (strcmp(name, "stdout") == 0)
		return 1;
	if (strcmp(name, "stderr") == 0)
		return 1;

	/* The directory of every descriptor. */
	if (strcmp(name, "fd") == 0)
		return 1;

	/* Succeeded: the name is not an alias. */
	return 0;
}

/* Copies a name only when its character-device identity matches the open fd. */
static int
ttyname_match(
	const char *path,
	const struct stat *wanted,
	char *buffer,
	size_t size)
{
	struct stat found;
	size_t length;

	if (stat(path, &found) != 0)
		return ENOENT;
	if (!S_ISCHR(found.st_mode) || found.st_dev != wanted->st_dev ||
	    found.st_ino != wanted->st_ino || found.st_rdev != wanted->st_rdev)
		return ENOENT;
	length = strlen(path) + 1;
	if (length > size)
		return ERANGE;
	memcpy(buffer, path, length);
	return 0;
}

/* Searches one device directory, preserving errors and closing its descriptor. */
static int
ttyname_scan(
	const char *directory,
	const struct stat *wanted,
	char *buffer,
	size_t size)
{
	DIR *stream;
	struct dirent *entry;
	char path[PATH_MAX];
	int length;
	int error;
	int other_directory;
	int alias;

	/* Only /dev holds the descriptor aliases (other_directory is 0 for /dev). */
	other_directory = strcmp(directory, "/dev");

	stream = opendir(directory);
	if (stream == NULL)
		return errno;
	error = ENODEV;
	for (;;) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL) {
			if (errno != 0)
				error = errno;
			break;
		}
		if (entry->d_name[0] == '.')
			continue;
		alias = 0;
		if (other_directory == 0)
			alias = ttyname_is_alias(entry->d_name);
		if (alias)
			continue;
		length = snprintf(path, sizeof(path), "%s/%s", directory,
		    entry->d_name);
		if (length < 0 || (size_t)length >= sizeof(path))
			continue;
		error = ttyname_match(path, wanted, buffer, size);
		if (error != ENOENT)
			break;
		error = ENODEV;
	}
	if (closedir(stream) != 0 && error == 0)
		error = errno;
	return error;
}

/*
 * Implements the uname operation.
 */
int
uname(
	struct utsname *name)
{
#if defined(__x86_64__)
	static const char machine[] = "x86_64";
#elif defined(__i386__)
	static const char machine[] = "i386";
#elif defined(__aarch64__)
	static const char machine[] = "aarch64";
#elif defined(__sparc__)
	static const char machine[] = "sparcv9";
#elif defined(__riscv) && __riscv_xlen == 64
	static const char machine[] = "riscv64";
#elif defined(__arm__)
	static const char machine[] = "armv7";
#elif defined(__powerpc64__)
	static const char machine[] = "powerpc64";
#elif defined(__powerpc__)
	static const char machine[] = "powerpc";
#else
	static const char machine[] = "unknown";

#endif

	/* Handles the name availability. */
	if (name == NULL) {
		errno = EFAULT;

		/* Reports operation failure. */
		return -1;
	}
	memset(name, 0, sizeof(*name));
	strcpy(name->sysname, "zedBSD");

	/* Handles a failed gethostname operation. */
	if (gethostname(name->nodename, sizeof(name->nodename)) != 0)
		return -1;
	uname_release(name);
	strcpy(name->machine, machine);

	/* Reports successful completion. */
	return 0;
}

/*
 * Reads a string leaf of CTL_KERN into dst (truncated to dst_size - 1 and
 * NUL-terminated) with KERN_SYS_sysctl so errno stays untouched and uname
 * remains async-signal-safe.  Returns 1 on success, 0 otherwise.
 */
static int
uname_sysctl_string(
	int leaf,
	char *dst,
	size_t dst_size)
{
	char buffer[256];
	int oid[2];
	size_t length;
	size_t copy_len;
	intptr_t error;

	if (dst_size == 0U)
		return 0;
	oid[0] = CTL_KERN;
	oid[1] = leaf;
	length = sizeof(buffer);
	error = call(KERN_SYS_sysctl, (uintptr_t)oid, 2U, (uintptr_t)buffer, (uintptr_t)&length, 0U, 0U);
	if (error != 0 || length == 0U)
		return 0;
	if (length > sizeof(buffer))
		length = sizeof(buffer);
	buffer[length - 1U] = '\0';
	copy_len = strlen(buffer);
	if (copy_len >= dst_size)
		copy_len = dst_size - 1U;
	memcpy(dst, buffer, copy_len);
	dst[copy_len] = '\0';
	return 1;
}

/*
 * Fills uname's release and version from the running kernel via sysctl,
 * falling back to /etc/os-release (ZEDBSD_RELEASE and ZEDBSD_VERSION) on
 * an older kernel.  Uses direct system calls so uname stays safe in a
 * signal handler, is no cancellation point, and leaves errno as it was.
 */
static void
uname_release(
	struct utsname *name)
{
	char text[UNAME_OS_RELEASE_SIZE];
	intptr_t count;
	size_t used;
	int have_release;
	int have_version;
	int saved;
	int fd;

	/* The defaults, when neither sysctl nor os-release provides the values. */
	strcpy(name->release, "unknown");
	strcpy(name->version, "zedBSD");

	/* Reads release and version from the kernel first. */
	saved = errno;
	have_release = uname_sysctl_string(KERN_OSRELEASE, name->release, sizeof(name->release));
	have_version = uname_sysctl_string(KERN_OSVERSION, name->version, sizeof(name->version));
	if (have_release && have_version) {
		errno = saved;
		return;
	}

	/* Falls back to /etc/os-release if either field could not be read. */
	fd = (int)call(KERN_SYS_open, (uintptr_t)UNAME_OS_RELEASE, O_RDONLY | O_CLOEXEC, 0, 0, 0, 0);
	if (fd < 0) {
		errno = saved;
		return;
	}

	/* Its start, which holds the keys (a few short lines). */
	used = 0;
	while (used < sizeof(text) - 1U) {
		count = call(KERN_SYS_read, fd, (uintptr_t)(text + used), sizeof(text) - 1U - used, 0, 0, 0);
		if (count <= 0)
			break;
		used += (size_t)count;
	}

	/* The text ends there; the file closed, errno as it was. */
	text[used] = '\0';
	(void)call(KERN_SYS_close, fd, 0, 0, 0, 0, 0);
	errno = saved;

	/* Fills whichever field the kernel did not supply. */
	if (!have_release)
		uname_field(text, "ZEDBSD_RELEASE", name->release, sizeof(name->release));
	if (!have_version)
		uname_field(text, "ZEDBSD_VERSION", name->version, sizeof(name->version));
}

/*
 * Copies the value of a key of os-release text (KEY=value or KEY="value",
 * one a line) into a field, cut to its size; a missing key leaves the
 * field as it is.
 */
static void
uname_field(
	const char *text,
	const char *key,
	char *value,
	size_t size)
{
	const char *line;
	const char *start;
	const char *end;
	size_t key_length;
	size_t length;
	int differs;

	/* The key's line, looked for line by line. */
	key_length = strlen(key);
	line = text;
	for (;;) {
		/* No more lines: the key is missing. */
		if (*line == '\0')
			return;

		/* The line's end. */
		end = strchr(line, '\n');
		if (end == NULL)
			end = line + strlen(line);

		/* Found when it starts with the key and an equals sign. */
		differs = 1;
		if ((size_t)(end - line) > key_length && line[key_length] == '=')
			differs = strncmp(line, key, key_length);
		if (differs == 0)
			break;

		/* The next line, if there is one. */
		if (*end == '\0')
			return;
		line = end + 1;
	}

	/* Its value, without the quotes. */
	start = line + key_length + 1U;
	if (end - start >= 2 && start[0] == '"' && end[-1] == '"') {
		start++;
		end--;
	}

	/* Copied, cut to the field. */
	length = (size_t)(end - start);
	if (length >= size)
		length = size - 1U;
	memcpy(value, start, length);
	value[length] = '\0';
}

/*
 * Implements the fileno operation.
 */
int
fileno(
	FILE *stream)
{
	/* Rejects streams that are not backed by a descriptor. */
	if (stream == NULL || stream->context == NULL
	    || stream->cookie_read != NULL || stream->cookie_write != NULL
	    || stream->cookie_seek != NULL || stream->cookie_close != NULL) {
		errno = EBADF;

		/* Reports that no result is available. */
		return -1;
	}

	/* Returns the computed result. */
	return (int)(intptr_t)stream->context - 1;
}

/*
 * Implements the posix getdents operation.
 */
ssize_t
posix_getdents(
	int fd,
	void *buffer,
	size_t size,
	int flags)
{
	struct dirent_record source[GETDENTS_BUFFER_RECORDS];
	struct posix_dent *destination;
	size_t name_length;
	size_t record_length;
	intptr_t result;
	const size_t alignment = _Alignof(struct posix_dent);
	const size_t name_offset = offsetof(struct posix_dent, d_name);
	const size_t maximum_record =
	    (name_offset + NAME_MAX + 1U + alignment - 1U) & ~(alignment - 1U);
	unsigned char *next;
	size_t remaining;
	size_t written;
	size_t wanted;
	size_t received;
	size_t index;
	int single_probe;

	next = buffer;
	remaining = size;
	written = 0;
	single_probe = remaining < maximum_record;

	/* Checks the active flags. */
	if (flags != 0) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the buffer availability. */
	if ((buffer == NULL && size != 0U) ||
	    ((uintptr_t)buffer & (alignment - 1U)) != 0U) {
		errno = EFAULT;

		/* Reports operation failure. */
		return -1;
	}

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/*
		 * Asks for as many records as surely fit what is left, or for
		 * one when even one may not.
		 */
		wanted = remaining / maximum_record;
		if (wanted == 0U)
			wanted = 1U;
		if (wanted > GETDENTS_BUFFER_RECORDS)
			wanted = GETDENTS_BUFFER_RECORDS;
		result = call(KERN_SYS_getdents, fd, (uintptr_t)source,
			      wanted * sizeof(source[0]), 0, 0, 0);

		/* Checks the operation result. */
		if (result < 0)
			return written != 0U ? (ssize_t)written : -1;

		/* Checks the operation result. */
		if (result == 0)
			break;

		/* A reply that is not whole records of what was asked is broken. */
		if ((size_t)result % sizeof(source[0]) != 0U ||
		    (size_t)result > wanted * sizeof(source[0])) {
			errno = EIO;

			/* Returns the computed result. */
			return written != 0U ? (ssize_t)written : -1;
		}
		received = (size_t)result / sizeof(source[0]);

		/* Converts every record the kernel returned. */
		for (index = 0; index < received; index++) {
			name_length = strnlen(source[index].d_name, NAME_MAX);
			record_length =
			    (name_offset + name_length + 1U + alignment - 1U) &
			    ~(alignment - 1U);

			/* Handles the record length condition. */
			if (record_length > remaining) {
				errno = EINVAL;

				/* Returns the computed result. */
				return written != 0U ? (ssize_t)written : -1;
			}
			destination = (struct posix_dent *)(void *)next;
			destination->d_ino = source[index].d_ino;
			destination->d_reclen = (reclen_t)record_length;
			destination->d_type = (unsigned char)source[index].d_type;
			memcpy(destination->d_name, source[index].d_name,
			       name_length);
			destination->d_name[name_length] = '\0';

			/* Handles the record length condition. */
			if (record_length > name_offset + name_length + 1U) {
				memset(next + name_offset + name_length + 1U, 0,
				       record_length - name_offset - name_length - 1U);
			}

			next += record_length;
			remaining -= record_length;
			written += record_length;
		}

		/* Handles the single probe condition. */
		if (single_probe || remaining < maximum_record)
			break;
	}

	/* Returns the computed result. */
	return (ssize_t)written;
}

/*
 * Implements the opendir operation.
 */
DIR *
opendir(
	const char *path)
{
	DIR *directory;
	int fd;

	/* Opens the directory. */
	fd = open(path, O_RDONLY | O_DIRECTORY);
	if (fd < 0)
		return NULL;

	/* Wraps the descriptor, which reads from the start. */
	directory = dir_stream_open(fd, 0, 1);
	if (directory == NULL)
		(void)close(fd);

	/* Returns the computed result. */
	return directory;
}

/*
 * Implements the fdopendir operation.
 */
DIR *
fdopendir(
	int fd)
{
	DIR *directory;
	struct stat status;
	off_t offset;
	int flags;

	/* Handles a failed fstat operation. */
	if (fd < 0 || fstat(fd, &status) != 0)
		return NULL;

	/* Handles a failed S ISDIR operation. */
	if (!S_ISDIR(status.st_mode)) {
		errno = ENOTDIR;

		/* Reports that no result is available. */
		return NULL;
	}
	flags = fcntl(fd, F_GETFL);

	/* Checks the active flags. */
	if (flags < 0)
		return NULL;

	/* The stream reads from where the descriptor is now. */
	offset = lseek(fd, 0, SEEK_CUR);
	if (offset < 0)
		directory = dir_stream_open(fd, 0, 0);
	else
		directory = dir_stream_open(fd, offset, 1);

	/* Returns the computed result. */
	return directory;
}

/*
 * Implements the readdir operation.
 */
struct dirent *
readdir(
	DIR *directory)
{
	const struct dirent_record *entry;

	/* Handles the directory availability. */
	if (directory == NULL) {
		errno = EBADF;

		/* Reports that no result is available. */
		return NULL;
	}

	/* Takes the next record, reading more from the kernel when none is left. */
	entry = dir_stream_take(directory);
	if (entry == NULL)
		return NULL;
	directory->current.d_ino = entry->d_ino;
	directory->current.d_type = (uint8_t)entry->d_type;
	strncpy(directory->current.d_name, entry->d_name,
		sizeof(directory->current.d_name) - 1U);
	directory->current.d_name[sizeof(directory->current.d_name) - 1U] =
	    '\0';

	/* Returns the computed result. */
	return &directory->current;
}

/*
 * Implements the readdir r operation.
 */
int
readdir_r(
	DIR *directory,
	struct dirent *entry,
	struct dirent **result)
{
	struct dirent *current;
	int saved_errno;

	/* Handles the directory availability. */
	if (directory == NULL || entry == NULL || result == NULL)
		return EINVAL;
	errno = 0;
	current = readdir(directory);
	saved_errno = errno;

	/* Handles the current availability. */
	if (current == NULL) {
		*result = NULL;
		/* Returns the computed result. */
		return saved_errno;
	}
	*entry = *current;
	*result = entry;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the alphasort operation.
 */
int
alphasort(
	const struct dirent **left,
	const struct dirent **right)
{
	int function_result;

	/* Obtains the strcoll result. */
	function_result = strcoll((*left)->d_name, (*right)->d_name);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the scandir operation.
 */
int
scandir(
	const char *path,
	struct dirent ***result,
	int (*filter)(const struct dirent *),
	int (*compare)(const struct dirent **, const struct dirent **))
{
	size_t next;
	struct dirent *entry_local, *copy_local;
	struct dirent *entry_local1;
	struct dirent **grown;
	size_t position;
	size_t index;
	struct dirent **entries;
	DIR *directory;
	size_t count, capacity;
	int error;

	entries = NULL;
	count = 0;
	capacity = 0;
	error = 0;

	/* Handles the path availability. */
	if (path == NULL || result == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	directory = opendir(path);

	/* Handles the directory availability. */
	if (directory == NULL)
		return -1;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		errno = 0;
		entry_local = readdir(directory);

		/* Handles the entry local availability. */
		if (entry_local == NULL) {
			error = errno;
			break;
		}

		/* Handles a failed filter operation. */
		if (filter != NULL && !filter(entry_local))
			continue;
		copy_local = malloc(sizeof(*copy_local));

		/* Handles the copy local availability. */
		if (copy_local == NULL) {
			error = ENOMEM;
			break;
		}
		*copy_local = *entry_local;
		/* Checks the remaining item count. */
		if (count == capacity) {
			next = capacity != 0 ? capacity * 2U : 16U;

			/* Handles the next condition. */
			if (next < capacity ||
			    next > SIZE_MAX / sizeof(*entries)) {
				free(copy_local);
				error = EOVERFLOW;
				break;
			}
			grown = realloc(entries, next * sizeof(*entries));

			/* Handles the grown availability. */
			if (grown == NULL) {
				free(copy_local);
				error = ENOMEM;
				break;
			}
			entries = grown;
			capacity = next;
		}
		entries[count++] = copy_local;
	}

	/* Handles an operation failure. */
	if (closedir(directory) != 0 && error == 0)
		error = errno;

	/* Handles an operation failure. */
	if (error != 0) {
		/* Process each remaining element. */
		while (count != 0)
			free(entries[--count]);
		free(entries);
		errno = error;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the compare availability. */
	if (compare != NULL && count > 1) {
		/* Process each remaining element. */
		for (index = 1; index < count; index++) {
			/* Continue while the operation condition remains true. */
			entry_local1 = entries[index];
			position = index;
			while (
			    position != 0 &&
			    compare(
				(const struct dirent **)&entries[position - 1U],
				(const struct dirent **)&entry_local1) > 0) {
				entries[position] = entries[position - 1U];
				position--;
			}
			entries[position] = entry_local1;
		}
	}
	*result = entries;
	/* Returns the computed result. */
	return (int)count;
}

/*
 * Implements the closedir operation.
 */
int
closedir(
	DIR *directory)
{
	int result;

	/* Handles the directory availability. */
	if (directory == NULL) {
		errno = EBADF;

		/* Reports operation failure. */
		return -1;
	}
	result = close(directory->fd);
	free(directory->positions);
	free(directory);

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the rewinddir operation.
 */
void
rewinddir(
	DIR *directory)
{
	off_t offset;

	/* Handles the directory availability. */
	if (directory == NULL)
		return;

	/* Moves the descriptor to the start and forgets what was read. */
	offset = lseek(directory->fd, 0, SEEK_SET);
	dir_stream_move(directory, 0, offset == 0);

	/* The positions saved before are not valid after a rewind. */
	directory->position_count = 0;
}

/*
 * Implements the seekdir operation.
 *
 * The position names an offset and the entries to step over from it.
 */
void
seekdir(
	DIR *directory,
	long location)
{
	struct dir_position position;
	unsigned long number;
	off_t offset;
	size_t skipped;
	int saved_errno;

	/* Takes only a position telldir handed out for this stream. */
	if (directory == NULL || location < 0)
		return;
	if (location % 2 == 0) {
		/* An even position is an offset with nothing to step over. */
		position.offset = (off_t)(location / 2);
		position.skip = 0;
	} else {
		/* An odd one is a position saved in the stream. */
		number = (unsigned long)(location / 2);
		if (number >= directory->position_count)
			return;
		position = directory->positions[number];
	}

	/* Moves the descriptor and forgets what was read. */
	offset = lseek(directory->fd, position.offset, SEEK_SET);
	if (offset != position.offset)
		return;
	dir_stream_move(directory, position.offset, 1);

	/* Steps over the entries the position counts, keeping errno. */
	saved_errno = errno;
	for (skipped = 0; skipped < position.skip; skipped++) {
		if (dir_stream_take(directory) == NULL)
			break;
	}
	errno = saved_errno;
}

/*
 * Implements the telldir operation.
 *
 * Hands out the number of a position saved in the stream: an offset and
 * the entries to step over from it.
 */
long
telldir(
	DIR *directory)
{
	off_t offset;
	size_t skip;
	int known;
	int saved_errno;

	/* Handles the directory availability. */
	if (directory == NULL) {
		errno = EBADF;

		/* Reports operation failure. */
		return -1;
	}

	/* From now on every read takes one record, at an exact offset. */
	directory->track = 1;
	saved_errno = errno;

	if (directory->index < directory->count) {
		/*
		 * With records unread, the next entry is inside what was
		 * read.  Its exact offset is found by reading again, and
		 * failing that it is that many entries from the offset the
		 * buffer was read from.
		 */
		if (dir_stream_locate(directory, &offset) == 0) {
			errno = saved_errno;
			return dir_stream_position_save(directory, offset, 0);
		}
		offset = directory->buffer_offset;
		known = directory->buffer_known;
		skip = directory->index;
	} else {
		/* With none, the descriptor is at the next entry. */
		if (!directory->next_known) {
			offset = lseek(directory->fd, 0, SEEK_CUR);
			if (offset >= 0) {
				directory->next_offset = offset;
				directory->next_known = 1;
			}
		}
		offset = directory->next_offset;
		known = directory->next_known;
		skip = 0;
	}
	errno = saved_errno;

	/* An offset past the start names the entry. */
	if (known && offset != 0)
		return dir_stream_position_save(directory, offset, skip);

	/*
	 * Otherwise the entries are counted from where the stream was last
	 * moved to: a seek to the start lists the mount points again, which
	 * the count includes, and a descriptor that cannot tell its offset
	 * can still be moved there.
	 */
	if (directory->anchor_known)
		return dir_stream_position_save(directory,
		    directory->anchor_offset, directory->ordinal);
	if (known)
		return dir_stream_position_save(directory, offset, skip);

	errno = EBADF;
	return -1;
}

/*
 * Implements the dirfd operation.
 */
int
dirfd(
	DIR *directory)
{
	/* Handles the directory availability. */
	if (directory == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Returns the computed result. */
	return directory->fd;
}

/* Wraps a directory descriptor in a stream that reads from an offset. */
static DIR *
dir_stream_open(
	int fd,
	off_t offset,
	int known)
{
	DIR *directory;

	/* Allocates the stream. */
	directory = malloc(sizeof(*directory));
	if (directory == NULL) {
		errno = ENOMEM;

		/* Reports that no result is available. */
		return NULL;
	}

	/* Starts with nothing read and no position handed out. */
	directory->fd = fd;
	directory->track = 0;
	directory->positions = NULL;
	directory->position_count = 0;
	directory->position_capacity = 0;
	dir_stream_move(directory, offset, known);

	return directory;
}

/* Forgets what a stream read, after its descriptor moved to an offset. */
static void
dir_stream_move(
	DIR *directory,
	off_t offset,
	int known)
{
	/* Drops the unread records. */
	directory->count = 0;
	directory->index = 0;
	directory->buffer_offset = 0;
	directory->buffer_known = 0;

	/* The next read and the positions counted from here start at the offset. */
	directory->next_offset = offset;
	directory->next_known = known;
	directory->anchor_offset = offset;
	directory->anchor_known = known;
	directory->ordinal = 0;
}

/*
 * Reads the next records of a stream from the kernel.  Reports how many,
 * zero at the end, or -1 with errno.
 */
static ssize_t
dir_stream_fill(
	DIR *directory)
{
	size_t length;
	intptr_t result;

	directory->buffer_offset = directory->next_offset;
	directory->buffer_known = directory->next_known;
	directory->count = 0;
	directory->index = 0;

	/*
	 * Asks for a buffer of records, or for one once telldir was called.
	 * A kernel that reads one entry a call returns one.
	 */
	length = sizeof(directory->buffer);
	if (directory->track)
		length = sizeof(directory->buffer[0]);
	result = call(KERN_SYS_getdents, directory->fd,
		      (uintptr_t)directory->buffer, length, 0, 0, 0);
	if (result < 0)
		return -1;

	/* A reply that is not whole records of the buffer is broken. */
	if ((size_t)result % sizeof(directory->buffer[0]) != 0U ||
	    (size_t)result > length) {
		errno = EIO;
		return -1;
	}
	directory->count = (size_t)result / sizeof(directory->buffer[0]);

	/* The next read starts where this one ended, which is not known. */
	if (directory->count != 0U)
		directory->next_known = 0;

	return (ssize_t)directory->count;
}

/*
 * Takes the next record of a stream, reading more when none is left.
 * Reports NULL at the end, and on an error with errno.
 */
static const struct dirent_record *
dir_stream_take(
	DIR *directory)
{
	ssize_t count;

	/* Reads more records when every one read was taken. */
	if (directory->index >= directory->count) {
		count = dir_stream_fill(directory);
		if (count <= 0)
			return NULL;
	}

	/* Takes the record and counts it from the last move. */
	directory->ordinal++;
	return &directory->buffer[directory->index++];
}

/*
 * Finds the exact offset of the next unread record of a stream, by
 * reading again from the offset the buffer, or else the count, starts at
 * until the record comes, and drops the buffer to read from there.
 * Leaves the descriptor where it was and reports -1 when the record is
 * not found past the mount points.
 */
static int
dir_stream_locate(
	DIR *directory,
	off_t *offset)
{
	const struct dirent_record *target;
	struct dirent_record record;
	off_t after;
	off_t base;
	off_t here;
	size_t limit;
	size_t step;
	intptr_t result;

	/* Starts from the buffer's offset, or from where the count starts. */
	if (directory->buffer_known) {
		base = directory->buffer_offset;
		limit = directory->index + DIR_BUFFER_RECORDS;
	} else if (directory->anchor_known) {
		base = directory->anchor_offset;
		limit = directory->ordinal + DIR_BUFFER_RECORDS;
	} else {
		return -1;
	}

	/*
	 * A descriptor still at the start is among the mount points, which
	 * a seek there would list again: those are counted instead.
	 */
	after = lseek(directory->fd, 0, SEEK_CUR);
	if (after <= 0)
		return -1;
	if (lseek(directory->fd, base, SEEK_SET) != base)
		goto restore;

	/* Reads one record at a time, learning the offset of each. */
	target = &directory->buffer[directory->index];
	here = base;
	for (step = 0; step < limit; step++) {
		result = call(KERN_SYS_getdents, directory->fd,
			      (uintptr_t)&record, sizeof(record), 0, 0, 0);
		if (result != (intptr_t)sizeof(record))
			goto restore;

		/* The record found is read again from its offset. */
		if (record.d_ino == target->d_ino &&
		    strncmp(record.d_name, target->d_name,
			    sizeof(record.d_name)) == 0) {
			if (here == 0 ||
			    lseek(directory->fd, here, SEEK_SET) != here)
				goto restore;
			directory->count = 0;
			directory->index = 0;
			directory->buffer_known = 0;
			directory->next_offset = here;
			directory->next_known = 1;
			*offset = here;
			return 0;
		}

		here = lseek(directory->fd, 0, SEEK_CUR);
		if (here < 0)
			goto restore;
	}

restore:
	/* Puts the descriptor back after the records read. */
	(void)lseek(directory->fd, after, SEEK_SET);
	return -1;
}

/*
 * Saves a position in a stream and hands out its number, reusing the
 * last one when it is the same.  An offset with nothing to step over is
 * handed out as itself and not saved.  Reports -1 with errno without
 * memory.
 */
static long
dir_stream_position_save(
	DIR *directory,
	off_t offset,
	size_t skip)
{
	struct dir_position *grown;
	struct dir_position *last;
	size_t capacity;

	/* An offset with nothing to step over is an even number. */
	if (skip == 0U && offset >= 0 && offset <= (off_t)(LONG_MAX / 2))
		return (long)offset * 2;

	/* The last position saved may be this one. */
	if (directory->position_count != 0U) {
		last = &directory->positions[directory->position_count - 1U];
		if (last->offset == offset && last->skip == skip)
			return (long)(directory->position_count - 1U) * 2 + 1;
	}

	/* Refuses a number that long cannot hold. */
	if (directory->position_count >= (size_t)(LONG_MAX / 2)) {
		errno = EOVERFLOW;
		return -1;
	}

	/* Grows the table when it is full. */
	if (directory->position_count == directory->position_capacity) {
		capacity = directory->position_capacity * 2U;
		if (capacity == 0U)
			capacity = 8U;
		if (capacity > SIZE_MAX / sizeof(*grown)) {
			errno = ENOMEM;
			return -1;
		}
		grown = realloc(directory->positions, capacity * sizeof(*grown));
		if (grown == NULL) {
			errno = ENOMEM;
			return -1;
		}
		directory->positions = grown;
		directory->position_capacity = capacity;
	}

	/* Saves the position. */
	directory->positions[directory->position_count].offset = offset;
	directory->positions[directory->position_count].skip = skip;
	directory->position_count++;

	return (long)(directory->position_count - 1U) * 2 + 1;
}

/*
 * Implements the stdio console write operation.
 */
size_t
__stdio_console_write(
	const char *bytes,
	size_t length)
{
	ssize_t result;

	result = write(1, bytes, length);

	/* Returns the computed result. */
	return result < 0 ? 0U : (size_t)result;
}

/*
 * Implements the stdio fork child operation.
 */
void
__stdio_fork_child(
	void)
{
	FILE *stream;

	/* Process each element required by the operation. */
	stream_registry_lock = 0;
	for (stream = stream_registry; stream != NULL;
	     stream = stream->registry_next) {
		stream->lock = 0;
		stream->lock_owner = 0;
		stream->lock_depth = 0;
	}
}

/*
 * Implements the fopen operation.
 */
FILE *
fopen(
	const char *path,
	const char *mode)
{
	off_t position;
	FILE *stream;
	int flags, saved;

	/* Handles the mode availability. */
	if (mode == NULL || mode[0] == '\0') {
		errno = EINVAL;

		/* Reports that no result is available. */
		return NULL;
	}
	flags = mode[0] == 'r'	 ? O_RDONLY
		: mode[0] == 'w' ? O_WRONLY | O_CREAT | O_TRUNC
		: mode[0] == 'a' ? O_WRONLY | O_CREAT | O_APPEND
				 : -1;

	/* Checks the active flags. */
	if (flags < 0) {
		errno = EINVAL;

		/* Reports that no result is available. */
		return NULL;
	}

	/* Handles a failed strchr operation. */
	if (strchr(mode, '+') != NULL)
		flags = (flags & ~O_ACCMODE) | O_RDWR;

	/* An x refuses a file that is there already; it says nothing of a mode that creates none. */
	if ((flags & O_CREAT) != 0 && strchr(mode, 'x') != NULL)
		flags |= O_EXCL;

	/* An e keeps the descriptor from a program the process runs. */
	if (strchr(mode, 'e') != NULL)
		flags |= O_CLOEXEC;
	stream = calloc(1, sizeof(*stream));

	/* Handles the stream availability. */
	if (stream == NULL) {
		errno = ENOMEM;

		/* Reports that no result is available. */
		return NULL;
	}
	flags = open(path, flags, 0666);

	/* Checks the active flags. */
	if (flags < 0) {
		free(stream);

		/* Reports that no result is available. */
		return NULL;
	}
	stream->context = (void *)(intptr_t)(flags + 1);
	stream->mode = (unsigned)(mode[0] == 'r' ? 1U : 2U);

	/* Handles a failed strchr operation. */
	if (strchr(mode, '+') != NULL)
		stream->mode = 3U;
	stream->buffering_mode = _IOFBF;

	/* Makes a stream that writes to a terminal line buffered (ISO C 7.21.5.3). */
	if (stream->mode != 1U) {
		saved = errno;

		/* Handles an interactive device. */
		if (isatty(flags))
			stream->buffering_mode = _IOLBF;
		errno = saved;
	}
	stream->ungot_character = EOF;
	stream->heap_allocated = 1;

	/* A descriptor that cannot seek (a terminal) must not leave ESPIPE in errno. */
	saved = errno;
	position = lseek(flags, 0, SEEK_CUR);
	errno = saved;

	/* Handles the position condition. */
	if (position >= 0)
		stream->position = (uint64_t)position;
	stream_register(stream);

	/* Returns the computed result. */
	return stream;
}

/*
 * Implements the fdopen operation.
 */
FILE *
fdopen(
	int descriptor,
	const char *mode)
{
	FILE *stream;
	int saved;
	int marks;

	/* Handles the mode availability. */
	if (descriptor < 0 || mode == NULL ||
	    (mode[0] != 'r' && mode[0] != 'w' && mode[0] != 'a')) {
		errno = EINVAL;

		/* Reports that no result is available. */
		return NULL;
	}
	stream = calloc(1, sizeof(*stream));

	/* Handles the stream availability. */
	if (stream == NULL)
		return NULL;

	/* An e keeps the descriptor from a program the process runs. */
	if (strchr(mode, 'e') != NULL) {
		marks = fcntl(descriptor, F_GETFD);
		if (marks >= 0)
			marks = fcntl(descriptor, F_SETFD, marks | FD_CLOEXEC);
		if (marks < 0) {
			free(stream);
			return NULL;
		}
	}
	stream->context = (void *)(intptr_t)(descriptor + 1);
	stream->mode = mode[0] == 'r' ? 1U : 2U;

	/* Handles a failed strchr operation. */
	if (strchr(mode, '+') != NULL)
		stream->mode = 3U;
	stream->buffering_mode = _IOFBF;

	/* Makes a stream that writes to a terminal line buffered (ISO C 7.21.5.3). */
	if (stream->mode != 1U) {
		saved = errno;

		/* Handles an interactive device. */
		if (isatty(descriptor))
			stream->buffering_mode = _IOLBF;
		errno = saved;
	}
	stream->ungot_character = EOF;
	stream->heap_allocated = 1;
	stream_register(stream);

	/* Returns the computed result. */
	return stream;
}

/*
 * Runs a shell command with a pipe to its standard input (w) or from its
 * standard output (r), and makes a stream of the other end.
 *
 * The pipe is made with FD_CLOEXEC, not marked afterwards: a program that
 * another thread runs meanwhile would keep the end open, and the command
 * would then never see the end of its input.  Without an e the mark is taken
 * off once the stream says it is popen's, by which the child of another popen
 * knows to close it.
 */
FILE *
popen(
	const char *command,
	const char *mode)
{
	int descriptors[2];
	int standard;
	int child_end;
	int parent_end;
	int flags;
	int error;
	int saved;
	pid_t child;
	FILE *stream;
	FILE *earlier;
	const char *letters;

	/* Handles the command availability. */
	if (command == NULL || mode == NULL ||
	    (mode[0] != 'r' && mode[0] != 'w')) {
		errno = EINVAL;

		/* Reports that no result is available. */
		return NULL;
	}

	/* Only an e may follow the r or the w. */
	flags = 0;
	letters = mode + 1;
	if (*letters == 'e') {
		flags = O_CLOEXEC;
		letters++;
	}
	if (*letters != '\0') {
		errno = EINVAL;
		return NULL;
	}

	/* Makes the pipe. */
	error = pipe2(descriptors, O_CLOEXEC);
	if (error != 0)
		return NULL;

	/* The command writes to the pipe for an r, and reads from it for a w. */
	parent_end = descriptors[0];
	child_end = descriptors[1];
	standard = STDOUT_FILENO;
	if (mode[0] == 'w') {
		parent_end = descriptors[1];
		child_end = descriptors[0];
		standard = STDIN_FILENO;
	}

	/* The child becomes the shell that runs the command. */
	child = fork();
	if (child == 0) {
		(void)close(parent_end);

		/*
		 * Closes the streams of earlier calls, whose commands would
		 * otherwise not see the end of their input while this one
		 * runs.  No lock is needed: this process has one thread, and
		 * the list can be followed at any moment of a change.
		 */
		for (earlier = stream_registry; earlier != NULL; earlier = earlier->registry_next) {
			if (earlier->child_pid > 0)
				(void)close(stream_fd(earlier));
		}

		/*
		 * The pipe has the standard number already when the caller had
		 * that one closed; it is then only kept open over the exec.
		 */
		if (child_end == standard) {
			error = fcntl(standard, F_SETFD, 0);
			if (error < 0)
				_exit(127);
		} else {
			error = dup2(child_end, standard);
			if (error < 0)
				_exit(127);
			(void)close(child_end);
		}

		/* Runs the command. */
		execl("/bin/sh", "sh", "-c", command, (char *)NULL);
		_exit(127);
	}

	/* Without a child there is nothing to keep the pipe for. */
	if (child < 0) {
		(void)close(descriptors[0]);
		(void)close(descriptors[1]);
		return NULL;
	}

	/* Makes a stream of the end that stays here. */
	(void)close(child_end);
	stream = fdopen(parent_end, mode);
	if (stream == NULL) {
		saved = errno;
		(void)close(parent_end);

		/* The command was never handed out: SIGKILL, so the wait ends. */
		(void)kill(child, SIGKILL);
		(void)__waitpid_nocancel(child, NULL, 0);
		errno = saved;
		return NULL;
	}

	/* pclose waits for the child, and the child of a later popen closes the stream. */
	stream->child_pid = child;

	/* Only an e keeps the stream from the other programs the process runs. */
	if (flags == 0)
		(void)fcntl(parent_end, F_SETFD, 0);

	/* Succeeded: the stream reaches the command. */
	return stream;
}

/*
 * Implements the pclose operation.
 */
int
pclose(
	FILE *stream)
{
	pid_t child;
	pid_t waited;
	int status;
	int closed;
	int reason;
	int cancel_state;

	/* Handles the stream availability. */
	if (stream == NULL || stream->child_pid <= 0) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	child = stream->child_pid;

	/* A thread cancelled in here would leave the command with nobody to wait for it. */
	(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cancel_state);

	/*
	 * fclose takes the stream off the list before it closes it; the mark
	 * keeps it from the command another thread starts in between.
	 */
	(void)fcntl(stream_fd(stream), F_SETFD, FD_CLOEXEC);

	/* Closes the stream, which it is even when the last of its data cannot be written. */
	closed = fclose(stream);
	reason = errno;

	/* Waits for the command in any case, since nothing else will. */
	do {
		waited = waitpid(child, &status, 0);
	} while (waited < 0 && errno == EINTR);
	(void)pthread_setcancelstate(cancel_state, NULL);

	/* Reports data the command did not get. */
	if (closed == EOF) {
		errno = reason;
		return -1;
	}

	/* Reports a command that cannot be waited for. */
	if (waited < 0)
		return -1;

	/* Succeeded: tells how the command ended. */
	return status;
}

/*
 * Implements the fclose operation.
 */
int
fclose(
	FILE *stream)
{
	int result, flush_result, old;
	unsigned allocated;

	/* Handles the stream availability. */
	if (stream == NULL) {
		errno = EINVAL;

		/* Reports that no result is available. */
		return EOF;
	}
	(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
	stream_registry_acquire();
	stream_unregister_locked(stream);
	flockfile(stream);
	stream_registry_release();
	flush_result = stream_flush_locked(stream);
	result = stream->cookie_close != NULL
		     ? stream->cookie_close(stream->context)
		     : close(stream_fd(stream));
	allocated = stream->heap_allocated;

	/* Handles the stream condition. */
	if (stream->buffer_owned)
		free(stream->buffer);
	stream->buffer = NULL;
	stream->context = NULL;
	funlockfile(stream);

	/* Handles the allocated condition. */
	if (allocated)
		free(stream);
	(void)pthread_setcancelstate(old, NULL);

	/* Returns the computed result. */
	return result == 0 && flush_result == 0 ? 0 : EOF;
}

/*
 * Implements the fflush operation.
 */
int
fflush(
	FILE *stream)
{
	int old, result;

	result = 0;

	/* Handles the stream availability. */
	if (stream != NULL) {
		stream_enter(stream, &old);
		result = stream_flush_locked(stream);
		stream_leave(stream, old);

		/* Returns the computed result. */
		return result;
	}
	(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
	stream_registry_acquire();

	/* Process each element required by the operation. */
	for (stream = stream_registry; stream != NULL;
	     stream = stream->registry_next) {
		flockfile(stream);

		/* Handles the end-of-file condition. */
		if (stream_flush_locked(stream) == EOF)
			result = EOF;
		funlockfile(stream);
	}
	stream_registry_release();
	(void)pthread_setcancelstate(old, NULL);

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the fread operation, which every function that reads a stream
 * goes through.
 *
 * Once the end-of-file indicator is set the call gives nothing and reads
 * nothing, even when the file has more by then: a terminal needs one end of
 * file and not two.  clearerr, a seek that succeeds and ungetc clear the
 * indicator.  The error indicator does not stop a read.
 *
 * A read that a signal cuts short is an error like any other, with errno left
 * at EINTR.  The bytes read before it are returned.  A signal whose action has
 * SA_RESTART is not seen here, because the kernel restarts the read.
 */
size_t
fread(
	void *buffer,
	size_t size,
	size_t count,
	FILE *stream)
{
	size_t available;
	size_t take;
	ssize_t result;
	size_t total, done;
	int old;

	done = 0;

	/* Handles the stream availability. */
	if (stream == NULL || (buffer == NULL && size != 0 && count != 0)) {
		errno = EINVAL;

		/* Reports successful completion. */
		return 0;
	}

	/* Checks the current data size. */
	if (size != 0 && count > SIZE_MAX / size) {
		errno = EOVERFLOW;

		/* Reports successful completion. */
		return 0;
	}
	total = size * count;

	/* Handles the total condition. */
	if (total == 0)
		return 0;
	stream_enter(stream, &old);
	stream->io_started = 1;

	/* Handles the end-of-file condition. */
	if (stream->last_operation == 2 && stream_flush_locked(stream) == EOF)
		goto read_done;
	stream->last_operation = 1;

	/* The end that was reached stays the end until the indicator is cleared. */
	if (stream->eof)
		goto read_done;

	/* Handles the end-of-file condition. */
	if (stream->ungot_character != EOF) {
		((unsigned char *)buffer)[done++] =
		    (unsigned char)stream->ungot_character;
		stream->ungot_character = EOF;
	}
	while (done < total) {
		/* Handles the stream condition. */
		if (stream->buffer_start < stream->buffer_length) {
			available = stream->buffer_length - stream->buffer_start;
			take = available < total - done ? available : total - done;
			memcpy((unsigned char *)buffer + done,
			       stream->buffer + stream->buffer_start, take);
			stream->buffer_start += take;
			done += take;
			continue;
		}
		stream->buffer_start = stream->buffer_length = 0;

		/* Handles the stream condition. */
		if (stream->buffering_mode == _IONBF) {
			result = stream_read_direct(
			    stream, (unsigned char *)buffer + done,
			    total - done);

			/* Checks the operation result. */
			if (result > 0) {
				done += (size_t)result;
				continue;
			}
		} else {
			/* Handles a failed stream ensure buffer operation. */
			if (stream_ensure_buffer(stream) != 0)
				break;
			result = stream_read_direct(stream, stream->buffer,
						    stream->buffer_size);

			/* Checks the operation result. */
			if (result > 0) {
				stream->buffer_length = (size_t)result;
				continue;
			}
		}

		/* Checks the operation result. */
		if (result == 0) {
			stream->eof = 1;
			break;
		}

		/* A read that failed, cut by a signal or not, is an error of the stream. */
		stream->error = 1;
		break;
	}
read_done:
	stream->position += done;
	stream_leave(stream, old);

	/* Returns the computed result. */
	return done / size;
}

/*
 * Implements the fwrite operation.
 */
size_t
fwrite(
	const void *buffer,
	size_t size,
	size_t count,
	FILE *stream)
{
	size_t space;
	size_t put;
	const unsigned char *source;
	size_t total, done;
	int old;

	done = 0;

	/* Handles the stream availability. */
	if (stream == NULL || (buffer == NULL && size != 0 && count != 0)) {
		errno = EINVAL;

		/* Reports successful completion. */
		return 0;
	}

	/* Checks the current data size. */
	if (size != 0 && count > SIZE_MAX / size) {
		errno = EOVERFLOW;

		/* Reports successful completion. */
		return 0;
	}
	total = size * count;

	/* Handles the total condition. */
	if (total == 0)
		return 0;
	stream_enter(stream, &old);
	stream->io_started = 1;

	/* Handles the end-of-file condition. */
	if (stream->last_operation == 1) {
		if (stream_flush_locked(stream) == EOF)
			goto write_done;

		/* The flush keeps the unread bytes of a stream that cannot seek. */
		stream->buffer_start = stream->buffer_length = 0;
	}
	stream->last_operation = 2;

	/* Handles the stream condition. */
	if (stream->buffering_mode == _IONBF) {
		(void)stream_write_direct(stream, buffer, total, &done);
	} else if (stream_ensure_buffer(stream) == 0) {
		/* Continue while the operation condition remains true. */
		while (done < total) {
			space = stream->buffer_size - stream->buffer_length;
			put = space < total - done ? space : total - done;
			source = (const unsigned char *)buffer + done;
			memcpy(stream->buffer + stream->buffer_length, source,
			       put);
			stream->buffer_length += put;
			done += put;

			/* Handles a failed memchr operation. */
			if (stream->buffer_length == stream->buffer_size ||
			    (stream->buffering_mode == _IOLBF &&
			     memchr(source, '\n', put) != NULL)) {
				/* Handles the end-of-file condition. */
				if (stream_flush_locked(stream) == EOF)
					break;
			}
		}
	}
write_done:
	stream->position += done;
	stream_leave(stream, old);

	/* Returns the computed result. */
	return done / size;
}

/*
 * Implements the getc operation.
 */
int
getc(
	FILE *stream)
{
	int function_result;
	unsigned char byte;

	/* Computes the function result. */
	function_result = fread(&byte, 1, 1, stream) == 1 ? byte : EOF;

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the ungetc operation.
 */
int
ungetc(
	int character,
	FILE *stream)
{
	int old, result;

	result = EOF;

	/* Handles the end-of-file condition. */
	if (stream == NULL || character == EOF)
		return EOF;
	stream_enter(stream, &old);

	/* Handles the end-of-file condition. */
	if (stream->last_operation != 2 && stream->ungot_character == EOF) {
		stream->ungot_character = (unsigned char)character;
		stream->eof = 0;

		/* Handles the stream condition. */
		if (stream->position != 0)
			stream->position--;
		result = (unsigned char)character;
	}
	stream_leave(stream, old);

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the fgets operation.
 */
char *
fgets(
	char *buffer,
	int size,
	FILE *stream)
{
	int c, i, old;
	int ended;
	int cut;

	c = 0;
	i = 0;
	cut = 0;

	/* Handles the buffer availability. */
	if (buffer == NULL || stream == NULL || size <= 0)
		return NULL;

	/* Stores the empty string when the buffer holds no characters. */
	if (size == 1) {
		buffer[0] = '\0';

		/* Returns the buffer unchanged. */
		return buffer;
	}
	stream_enter(stream, &old);

	/* Process input until it is exhausted. */
	while (i + 1 < size && (c = getc(stream)) != EOF) {
		buffer[i++] = (char)c;

		/* Classifies the current input character. */
		if (c == '\n')
			break;
	}

	/*
	 * A read that failed cuts the line off, and what was read of it is not a
	 * whole line.  The end-of-file indicator tells that apart from the last
	 * line of the input; the error indicator may be left from before.
	 */
	if (c == EOF) {
		ended = feof(stream);
		if (ended == 0)
			cut = 1;
	}

	/* No line is given when nothing was read or the line was cut off. */
	if (i == 0 || cut != 0) {
		stream_leave(stream, old);

		/* Reports that no result is available. */
		return NULL;
	}
	buffer[i] = '\0';
	stream_leave(stream, old);

	/* Returns the computed result. */
	return buffer;
}

/*
 * Implements the fseek operation.
 *
 * POSIX sets the error indicator only when a read or write error occurs.  A
 * seek that cannot be done (ESPIPE on a pipe, a socket or a terminal, EINVAL
 * for a bad offset) returns -1 with errno set and leaves the stream, its
 * indicators and its buffers as they were.  Failing to write out the buffer
 * before the seek is a write error, and sets the indicator.  BUG-778: flex
 * calls fseek on a pipe and then skips fclose when ferror reports an error.
 * fseeko, fsetpos and rewind go through this function.
 */
int
fseek(
	FILE *stream,
	long offset,
	int whence)
{
	off_t at;
	int old;
	size_t adjust;

	/* Handles the stream availability. */
	if (stream == NULL ||
	    (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END)) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	stream_enter(stream, &old);

	/* Handles the end-of-file condition. */
	if (stream->last_operation == 2 && stream_flush_locked(stream) == EOF) {
		stream_leave(stream, old);

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the cookie seek availability. */
	if (stream->cookie_seek != NULL) {
		/*
		 * The cookie's position is ahead of the stream's by the bytes
		 * a read buffered and by a pushed-back character, so a seek
		 * relative to the current position takes them off.  It stays
		 * a relative seek rather than becoming an absolute one because
		 * the cookie of open_wmemstream counts wide characters, which
		 * is not the unit of the stream's own position.
		 */
		adjust = 0;
		if (whence == SEEK_CUR) {
			/* The bytes a read took into the buffer and has not given out. */
			if (stream->last_operation == 1)
				adjust = stream->buffer_length - stream->buffer_start;

			/* The pushed-back character. */
			if (stream->ungot_character != EOF)
				adjust++;
		}

		/* Refuses an offset that the adjustment would overflow. */
		if (offset < LONG_MIN + (long)adjust) {
			stream_leave(stream, old);
			errno = EINVAL;

			/* Reports operation failure. */
			return -1;
		}

		/* Moves the cookie relative to where the stream is. */
		at = stream->cookie_seek(stream->context, offset - (long)adjust,
					 whence);
	} else if (whence == SEEK_CUR) {
		/* Checks the current offset. */
		if ((offset < 0 &&
		     (uint64_t)(-(offset + 1L)) + 1U > stream->position) ||
		    (offset > 0 &&
		     (uint64_t)offset > UINT64_MAX - stream->position)) {
			stream_leave(stream, old);
			errno = EINVAL;

			/* Reports operation failure. */
			return -1;
		}
		at = lseek(stream_fd(stream),
			   (off_t)(offset < 0
				       ? stream->position -
					     ((uint64_t)(-(offset + 1L)) + 1U)
				       : stream->position + (uint64_t)offset),
			   SEEK_SET);
	} else {
		at = lseek(stream_fd(stream), offset, whence);
	}

	/* Handles the at condition. */
	if (at >= 0) {
		stream->position = (uint64_t)at;
		stream->eof = 0;
		stream->ungot_character = EOF;
		stream->buffer_start = stream->buffer_length = 0;
		stream->last_operation = 0;
	}
	stream_leave(stream, old);

	/* Returns the computed result. */
	return at < 0 ? -1 : 0;
}

/*
 * Implements the ftell operation.
 */
long
ftell(
	FILE *stream)
{
	uint64_t position;
	int old;

	/* Handles the stream availability. */
	if (stream == NULL) {
		errno = EINVAL;

		/* Returns the computed result. */
		return -1L;
	}
	stream_enter(stream, &old);
	position = stream->position;
	stream_leave(stream, old);

	/* Handles the position condition. */
	if (position > LONG_MAX) {
		errno = EOVERFLOW;

		/* Returns the computed result. */
		return -1L;
	}

	/* Returns the computed result. */
	return (long)position;
}

/*
 * Seeks with a file offset instead of a long.
 *
 * The stream's own arithmetic is in long; an offset a long cannot hold is
 * refused with EOVERFLOW rather than truncated.
 */
int
fseeko(
	FILE *stream,
	off_t offset,
	int whence)
{
	int error;

	/* Refuses an offset the long form cannot carry. */
	if (offset > (off_t)LONG_MAX || offset < (off_t)LONG_MIN) {
		errno = EOVERFLOW;
		return -1;
	}

	/* Seeks with the long form. */
	error = fseek(stream, (long)offset, whence);
	if (error != 0)
		return -1;

	/* Succeeded: the stream is at the new position. */
	return 0;
}

/*
 * Reports the stream position as a file offset.
 */
off_t
ftello(
	FILE *stream)
{
	uint64_t position;
	int old;

	/* Refuses a missing stream. */
	if (stream == NULL) {
		errno = EINVAL;
		return (off_t)-1;
	}

	/* Samples the position under the stream lock. */
	stream_enter(stream, &old);
	position = stream->position;
	stream_leave(stream, old);

	/* Refuses a position an off_t cannot hold. */
	if (position > (uint64_t)INT64_MAX) {
		errno = EOVERFLOW;
		return (off_t)-1;
	}

	/* Succeeded: reports the position. */
	return (off_t)position;
}

/*
 * Reports the size of the stream's buffer.
 */
size_t
__fbufsize(
	FILE *stream)
{
	size_t size;
	int old;

	/* An unbuffered or missing stream holds nothing. */
	if (stream == NULL)
		return 0;

	/* Samples the size under the stream lock. */
	stream_enter(stream, &old);
	size = stream->buffer_size;
	stream_leave(stream, old);

	/* Reports the size. */
	return size;
}

/*
 * Reports how many written bytes wait in the buffer.
 */
size_t
__fpending(
	FILE *stream)
{
	size_t pending;
	int old;

	/* A missing stream holds nothing. */
	if (stream == NULL)
		return 0;

	/* Only a stream last written to has output waiting. */
	stream_enter(stream, &old);
	pending = 0;
	if (stream->last_operation == 2)
		pending = stream->buffer_length;
	stream_leave(stream, old);

	/* Reports the count. */
	return pending;
}

/*
 * Reports how many read bytes wait in the buffer, counting a pushed-back
 * character.
 */
size_t
__freadahead(
	FILE *stream)
{
	size_t ahead;
	int old;

	/* A missing stream holds nothing. */
	if (stream == NULL)
		return 0;

	/* Only a stream last read from has input waiting. */
	stream_enter(stream, &old);
	ahead = 0;
	if (stream->last_operation == 1) {
		ahead = stream->buffer_length - stream->buffer_start;
		if (stream->ungot_character != EOF)
			ahead++;
	}

	/* Releases the stream. */
	stream_leave(stream, old);

	/* Reports the count. */
	return ahead;
}

/*
 * Reports whether the stream is line buffered.
 */
int
__flbf(
	FILE *stream)
{
	int line_buffered;
	int old;

	/* A missing stream is not. */
	if (stream == NULL)
		return 0;

	/* Samples the buffering mode under the stream lock. */
	stream_enter(stream, &old);
	line_buffered = 0;
	if (stream->buffering_mode == _IOLBF)
		line_buffered = 1;
	stream_leave(stream, old);

	/* Reports the mode. */
	return line_buffered;
}

/*
 * Reports whether the stream was opened for reading.
 */
int
__freadable(
	FILE *stream)
{
	int readable;

	/* A missing stream is not. */
	if (stream == NULL)
		return 0;

	/* The mode bits are fixed at open, so no lock is needed. */
	readable = 0;
	if ((stream->mode & 1U) != 0)
		readable = 1;

	/* Reports the mode. */
	return readable;
}

/*
 * Reports whether the stream was opened for writing.
 */
int
__fwritable(
	FILE *stream)
{
	int writable;

	/* A missing stream is not. */
	if (stream == NULL)
		return 0;

	/* The mode bits are fixed at open, so no lock is needed. */
	writable = 0;
	if ((stream->mode & 2U) != 0)
		writable = 1;

	/* Reports the mode. */
	return writable;
}

/*
 * Reports whether the stream is read-only or was last read from.
 */
int
__freading(
	FILE *stream)
{
	int reading;
	int old;

	/* A missing stream is not. */
	if (stream == NULL)
		return 0;

	/* A read-only stream always reads; otherwise the last operation tells. */
	stream_enter(stream, &old);
	reading = 0;
	if ((stream->mode & 2U) == 0)
		reading = 1;
	else if (stream->last_operation == 1)
		reading = 1;
	stream_leave(stream, old);

	/* Reports the direction. */
	return reading;
}

/*
 * Reports whether the stream is write-only or was last written to.
 */
int
__fwriting(
	FILE *stream)
{
	int writing;
	int old;

	/* A missing stream is not. */
	if (stream == NULL)
		return 0;

	/* A write-only stream always writes; otherwise the last operation tells. */
	stream_enter(stream, &old);
	writing = 0;
	if ((stream->mode & 1U) == 0)
		writing = 1;
	else if (stream->last_operation == 2)
		writing = 1;
	stream_leave(stream, old);

	/* Reports the direction. */
	return writing;
}

/*
 * Discards what the buffers hold, in both directions.
 *
 * Unlike fpurge(), the error and end-of-file flags are left as they are.
 */
void
__fpurge(
	FILE *stream)
{
	int old;

	/* A missing stream has nothing to discard. */
	if (stream == NULL)
		return;

	/* Empties the buffer and forgets a pushed-back character. */
	stream_enter(stream, &old);
	stream->buffer_start = stream->buffer_length = 0;
	stream->ungot_character = EOF;
	stream_leave(stream, old);
}

/*
 * Sets the stream's error flag.
 */
void
__fseterr(
	FILE *stream)
{
	int old;

	/* A missing stream has no flag. */
	if (stream == NULL)
		return;

	/* Marks the stream in error, as a failed operation would. */
	stream_enter(stream, &old);
	stream->error = 1;
	stream_leave(stream, old);
}

/*
 * Reports the stream's locking mode.
 *
 * Every stream locks itself; the caller cannot take that over, so the
 * request is answered with the mode in force.
 */
int
__fsetlocking(
	FILE *stream,
	int type)
{
	(void)stream;
	(void)type;

	/* The stream keeps locking internally. */
	return FSETLOCKING_INTERNAL;
}

/*
 * Implements the setvbuf operation.
 */
int
setvbuf(
	FILE *stream,
	char *buffer,
	int mode,
	size_t size)
{
	int old;

	/* Handles the stream availability. */
	if (stream == NULL ||
	    (mode != _IOFBF && mode != _IOLBF && mode != _IONBF) ||
	    (mode != _IONBF && size == 0 && buffer != NULL)) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* A buffer the library allocates with no size given has the default size, as elsewhere. */
	if (mode != _IONBF && buffer == NULL && size == 0)
		size = BUFSIZ;
	stream_enter(stream, &old);

	/* Handles the stream condition. */
	if (stream->io_started) {
		stream_leave(stream, old);
		errno = EBUSY;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the stream condition. */
	if (stream->buffer_owned)
		free(stream->buffer);
	stream->buffer = mode == _IONBF ? NULL : (unsigned char *)buffer;
	stream->buffer_size = mode == _IONBF ? 0 : size;
	stream->buffer_owned = 0;

	/* Handles the buffer availability. */
	if (mode != _IONBF && buffer == NULL) {
		stream->buffer = malloc(size);

		/* Handles the buffer availability. */
		if (stream->buffer == NULL) {
			stream->buffer_size = 0;
			stream->buffering_mode = _IONBF;
			stream_leave(stream, old);
			errno = ENOMEM;

			/* Reports operation failure. */
			return -1;
		}
		stream->buffer_owned = 1;
	}
	stream->buffering_mode = mode;
	stream_leave(stream, old);

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the setbuf operation.
 */
void
setbuf(
	FILE *stream,
	char *buffer)
{
	(void)setvbuf(stream, buffer, buffer != NULL ? _IOFBF : _IONBF,
		      buffer != NULL ? BUFSIZ : 0);
}

/*
 * Implements the fpurge operation.
 */
int
fpurge(
	FILE *stream)
{
	int old;

	/* Handles the stream availability. */
	if (stream == NULL) {
		errno = EINVAL;

		/* Reports that no result is available. */
		return EOF;
	}
	stream_enter(stream, &old);
	stream->buffer_start = stream->buffer_length = 0;
	stream->ungot_character = EOF;
	stream->eof = stream->error = 0;
	stream_leave(stream, old);

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the funopen operation.
 */
FILE *
funopen(
	const void *cookie,
	int (*readfn)(void *, char *, int),
	int (*writefn)(void *, const char *, int),
	fpos_t (*seekfn)(void *, fpos_t, int),
	int (*closefn)(void *))
{
	FILE *stream;

	/* Handles the readfn availability. */
	if (readfn == NULL && writefn == NULL) {
		errno = EINVAL;

		/* Reports that no result is available. */
		return NULL;
	}
	stream = calloc(1, sizeof(*stream));

	/* Handles the stream availability. */
	if (stream == NULL)
		return NULL;
	stream->context = (void *)(uintptr_t)cookie;
	stream->mode = (readfn != NULL ? 1U : 0U) | (writefn != NULL ? 2U : 0U);
	stream->buffering_mode = _IOFBF;
	stream->ungot_character = EOF;
	stream->heap_allocated = 1;
	stream->cookie_read = readfn;
	stream->cookie_write = writefn;
	stream->cookie_seek = seekfn;
	stream->cookie_close = closefn;
	stream_register(stream);

	/* Returns the computed result. */
	return stream;
}

/*
 * Implements the freopen operation.
 */
FILE *
freopen(
	const char *path,
	const char *mode,
	FILE *stream)
{
	FILE *replacement;
	unsigned allocated;
	int oldfd, newfd, flags, saved;

	/* Handles the stream availability. */
	if (stream == NULL) {
		errno = EINVAL;

		/* Reports that no result is available. */
		return NULL;
	}
	replacement = fopen(path, mode);

	/* Handles the replacement availability. */
	if (replacement == NULL) {
		(void)fclose(stream);

		/* Reports that no result is available. */
		return NULL;
	}
	(void)fflush(stream);

	/*
	 * Keeps the descriptor number of the stream, as POSIX asks: the new
	 * file is moved onto the old number, which replaces and closes the
	 * old file in one step, so that a freopen of stdin, stdout or stderr
	 * leaves 0, 1 and 2 in use and later descriptors do not take them.
	 */
	if (stream->cookie_close == NULL) {
		oldfd = stream_fd(stream);
		newfd = stream_fd(replacement);

		/* Handles a stream that has a descriptor. */
		if (oldfd >= 0 && newfd >= 0 && newfd != oldfd) {
			/* The mark an e asked for does not go with the file to another number. */
			flags = 0;
			if (strchr(mode, 'e') != NULL)
				flags = O_CLOEXEC;

			/* Handles a failed dup3 operation. */
			if (dup3(newfd, oldfd, flags) < 0) {
				saved = errno;
				(void)fclose(replacement);
				(void)fclose(stream);
				errno = saved;

				/* Reports that no result is available. */
				return NULL;
			}
			(void)close(newfd);
			replacement->context = (void *)(intptr_t)(oldfd + 1);
		}
	}
	allocated = stream->heap_allocated;
	stream_registry_acquire();
	stream_unregister_locked(stream);
	stream_unregister_locked(replacement);
	stream_registry_release();

	/* Handles the cookie close availability. */
	if (stream->cookie_close != NULL)
		(void)stream->cookie_close(stream->context);

	/* Handles the stream condition. */
	if (stream->buffer_owned)
		free(stream->buffer);
	*stream = *replacement;
	stream->heap_allocated = allocated;
	stream->lock = 0;
	stream->lock_owner = 0;
	stream->lock_depth = 0;
	free(replacement);
	stream_register(stream);

	/* Returns the computed result. */
	return stream;
}

/*
 * Implements the gmtime r operation.
 */
struct tm *
gmtime_r(
	const time_t *restrict value,
	struct tm *restrict result)
{
	int64_t days, seconds;
	int year;
	unsigned month, day, year_day;

	/* Handles the value availability. */
	if (value == NULL || result == NULL) {
		errno = EINVAL;

		/* Reports that no result is available. */
		return NULL;
	}
	days = floor_div(*value, 86400);
	seconds = *value - days * 86400;
	civil_from_days(days, &year, &month, &day, &year_day);
	result->tm_year = year - 1900;
	result->tm_mon = (int)month - 1;
	result->tm_mday = (int)day;
	result->tm_hour = (int)(seconds / 3600);
	result->tm_min = (int)(seconds / 60 % 60);
	result->tm_sec = (int)(seconds % 60);
	result->tm_wday = (int)((days + 4) % 7);

	/* Checks the operation result. */
	if (result->tm_wday < 0)
		result->tm_wday += 7;
	result->tm_yday = (int)year_day;
	result->tm_isdst = 0;

	/*
	 * This conversion is to Coordinated Universal Time, so the offset
	 * is none and the zone is that one.  A conversion to local time
	 * fills these in from the zone it used.
	 */
	result->tm_gmtoff = 0;
	result->tm_zone = "UTC";

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the gmtime operation.
 */
struct tm *
gmtime(
	const time_t *value)
{
	struct tm *function_result;
	static struct tm result;

	/* Obtains the gmtime r result. */
	function_result = gmtime_r(value, &result);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Parses a TZ text into a time zone state (all of it but the zone of the table).
 */
static void
timezone_parse(
	const char *text,
	struct timezone_snapshot *state)
{
	const char *next;
	const char *at;

	at = timezone_name(text, state->standard, sizeof(state->standard));

	/* Handles a failed timezone offset operation. */
	if (at == NULL || (at = timezone_offset(at, &state->east)) == NULL) {
		strcpy(state->standard, "UTC");
		strcpy(state->daylight, "UTC");
		state->east = state->daylight_east = 0;
		state->has_daylight = 0;

		/* Returns the computed result. */
		return;
	}
	strcpy(state->daylight, state->standard);
	state->daylight_east = state->east + 3600;
	state->has_daylight = 0;

	/* Handles the at condition. */
	if (*at == '\0')
		return;
	at = timezone_name(at, state->daylight, sizeof(state->daylight));

	/* Handles the at availability. */
	if (at == NULL)
		return;
	state->has_daylight = 1;

	/* Handles the at condition. */
	if (*at != ',' && *at != '\0') {
		next = timezone_offset(at, &state->daylight_east);

		/* Handles the next availability. */
		if (next == NULL) {
			state->has_daylight = 0;

			/* Returns the computed result. */
			return;
		}
		at = next;
	}
	state->start =
	    (struct timezone_rule){TZ_RULE_MONTH, 3, 2, 0, 2 * 3600};
	state->end =
	    (struct timezone_rule){TZ_RULE_MONTH, 11, 1, 0, 2 * 3600};

	/* Handles the at condition. */
	if (*at == ',') {
		at = timezone_rule_parse(at + 1, &state->start);

		/* Handles a failed timezone rule parse operation. */
		if (at == NULL || *at != ',' ||
		    (at = timezone_rule_parse(at + 1, &state->end)) == NULL ||
		    *at != '\0') {
			state->has_daylight = 0;
		}
	}
}

/*
 * Tells whether a text reads as a POSIX TZ string: a zone name followed by
 * an offset, which is what timezone_parse needs to take it.
 */
static int
timezone_posix_valid(
	const char *text)
{
	char scratch[16];
	const char *at;
	long east;

	at = timezone_name(text, scratch, sizeof(scratch));

	/* Handles a text that does not begin with a zone name. */
	if (at == NULL)
		return 0;

	/* Returns whether an offset follows the name. */
	return timezone_offset(at, &east) != NULL;
}

/*
 * Finds a zone of the generated table by its name: the zone, or NULL when
 * the name is not in the table.  The table is constant, so no lock is
 * needed.
 */
static const struct zed_tz_zone *
timezone_find(
	const char *name)
{
	unsigned int low;
	unsigned int high;
	unsigned int middle;
	int order;

	low = 0;
	high = __libc_tz_name_count;

	/* Bisects the names, which the table keeps in byte order. */
	while (low < high) {
		middle = low + (high - low) / 2U;
		order = strcmp(name, __libc_tz_text + __libc_tz_name[middle].name);

		/* The name is this one: its zone is the answer. */
		if (order == 0)
			return &__libc_tz_zone[__libc_tz_name[middle].zone];

		/* The name sorts before this one: looks in the lower half. */
		if (order < 0) {
			high = middle;
		} else {
			low = middle + 1U;
		}
	}

	/* The name is not in the table. */
	return NULL;
}

/*
 * Tells the POSIX TZ string that the value of TZ stands for, and the zone
 * of the table it names (NULL for a string of the user's).  A value that is
 * a POSIX string is used as it is.  Otherwise the value is a zone name (a
 * leading ':' is not part of it) that the generated table turns into the
 * rule the zone follows now.  An empty value and a name the table does not
 * know are UTC.
 */
static const char *
timezone_resolve(
	const char *text,
	const struct zed_tz_zone **zone)
{
	const struct zed_tz_zone *found;

	*zone = NULL;

	/* An empty value is UTC. */
	if (*text == '\0')
		return "UTC0";

	/* A value that begins with ':' is a zone name, whatever follows. */
	if (*text == ':') {
		found = timezone_find(text + 1);

		/* The table does not know the name: UTC. */
		if (found == NULL)
			return "UTC0";
		*zone = found;

		/* Returns the rule of the zone. */
		return __libc_tz_text + found->rule;
	}

	/* A POSIX TZ string is used as it is. */
	if (timezone_posix_valid(text))
		return text;

	/* Anything else is looked up as a zone name. */
	found = timezone_find(text);

	/* The table does not know the name: UTC. */
	if (found == NULL)
		return "UTC0";
	*zone = found;

	/* Returns the rule of the zone. */
	return __libc_tz_text + found->rule;
}

/*
 * Tells whether a name may be a zone name in the file: 1 to
 * TIMEZONE_NAME_MAX bytes of letters, digits, '/', '_', '+' and '-', not
 * beginning with '/' or '-', and with no ".." and no "//" in it.  This is
 * the rule of the programs that write the file.
 */
static int
timezone_name_valid(
	const char *name)
{
	size_t length;
	size_t i;
	char c;

	length = strlen(name);

	/* Handles a name that is empty or too long. */
	if (length == 0U || length > TIMEZONE_NAME_MAX)
		return 0;

	/* Handles a name that is a path or an option. */
	if (name[0] == '/' || name[0] == '-')
		return 0;

	/* Checks each byte of the name. */
	for (i = 0; i < length; i++) {
		c = name[i];

		/* Handles a byte the name may hold. */
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		    (c >= '0' && c <= '9') || c == '/' || c == '_' ||
		    c == '+' || c == '-')
			continue;

		/* A byte the name may not hold. */
		return 0;
	}

	/* Handles a parent directory step. */
	if (strstr(name, "..") != NULL)
		return 0;

	/* Handles an empty component. */
	if (strstr(name, "//") != NULL)
		return 0;

	/* Returns that the name is allowed. */
	return 1;
}

/*
 * Reads the zone name from the first line of the file into name (at least
 * TIMEZONE_NAME_MAX + 1 bytes).  The name is empty when the file is
 * missing, empty, or holds no valid name.  It takes no lock.
 */
static void
timezone_file_read(
	char *name)
{
	char buffer[TIMEZONE_NAME_MAX + 4];
	ssize_t got;
	size_t length;
	int fd;

	name[0] = '\0';
	fd = open(LIBC_TIMEZONE_FILE, O_RDONLY | O_CLOEXEC);

	/* Handles a file that cannot be opened. */
	if (fd < 0)
		return;

	/* The system call itself, because localtime is not a cancellation point and read is. */
	got = (ssize_t)call(KERN_SYS_read, (uintptr_t)fd, (uintptr_t)buffer,
	    sizeof(buffer) - 1U, 0, 0, 0);
	close(fd);

	/* Handles a file that is empty or cannot be read. */
	if (got <= 0)
		return;
	buffer[got] = '\0';

	/* The first line, without its end. */
	length = 0;

	/* Continue while the operation condition remains true. */
	while (buffer[length] != '\0' && buffer[length] != '\n' &&
	       buffer[length] != '\r')
		length++;
	buffer[length] = '\0';

	/* Handles a name the rule refuses. */
	if (!timezone_name_valid(buffer))
		return;
	memcpy(name, buffer, length + 1U);
}

/*
 * Tells the zone name the file holds into name (at least
 * TIMEZONE_NAME_MAX + 1 bytes), empty when there is none.  The file is
 * looked at when force is set, when it was never looked at, or when a
 * second has passed since the last look; and it is read again only when
 * its device, inode, size or modification time differ from the last look.
 * It does its input and output outside the lock, which is only a spinlock,
 * and leaves errno as it was.
 */
static void
timezone_file_check(
	int force,
	char *name)
{
	struct timezone_file_state before;
	struct timespec now;
	struct stat found;
	long long passed;
	int saved_errno;
	int clock_ok;
	int due;
	int present;
	int changed;

	saved_errno = errno;
	clock_ok = clock_gettime(CLOCK_MONOTONIC, &now) == 0;

	/* Decides under the lock whether this call looks at the file. */
	timezone_acquire();
	before = timezone_file;
	due = force || !before.known || !clock_ok;

	/* Handles a call that is not forced and has seen the file. */
	if (!due) {
		passed = ((long long)now.tv_sec - (long long)before.checked.tv_sec) *
		    1000000000LL + ((long long)now.tv_nsec -
		    (long long)before.checked.tv_nsec);

		/* A clock that went back is also a reason to look. */
		due = passed < 0 || passed >= TIMEZONE_CHECK_NS;
	}

	/* Handles a call that looks: the time of the look is taken now. */
	if (due && clock_ok)
		timezone_file.checked = now;
	timezone_release();

	/* Handles a call that is not due: the name of the last look stands. */
	if (!due) {
		memcpy(name, before.name, sizeof(before.name));
		errno = saved_errno;
		return;
	}
	present = stat(LIBC_TIMEZONE_FILE, &found) == 0;
	changed = !before.known || present != before.present;

	/* Handles a file that was there and is there: is it the same one. */
	if (!changed && present) {
		changed = found.st_dev != before.dev ||
		    found.st_ino != before.ino ||
		    found.st_size != before.size ||
		    found.st_mtim.tv_sec != before.mtim.tv_sec ||
		    found.st_mtim.tv_nsec != before.mtim.tv_nsec;
	}

	/* Handles the same file: the name of the last look stands. */
	if (!changed) {
		memcpy(name, before.name, sizeof(before.name));
		errno = saved_errno;
		return;
	}
	name[0] = '\0';

	/* Handles a file that is there: its name is read. */
	if (present)
		timezone_file_read(name);

	/* Remembers what was seen and read, under the lock. */
	timezone_acquire();
	timezone_file.known = 1;
	timezone_file.present = present;

	/* Handles a file that is there. */
	if (present) {
		timezone_file.dev = found.st_dev;
		timezone_file.ino = found.st_ino;
		timezone_file.size = found.st_size;
		timezone_file.mtim = found.st_mtim;
	}
	memcpy(timezone_file.name, name, TIMEZONE_NAME_MAX + 1U);
	timezone_release();
	errno = saved_errno;
}

/*
 * Works out, without the lock, where the zone comes from and what it is:
 * the key that tells the source (see timezone_cached, TIMEZONE_CACHE_SIZE
 * bytes), the POSIX TZ string to parse and the zone of the table that
 * names it (NULL for a string of the user's).  The zone is the one TZ names
 * when TZ is set (UTC when it is empty), and otherwise the one the file
 * names, or UTC when there is none or the table does not know it.  force
 * makes the call look at the file even within a second of the last look.
 */
static void
timezone_prepare(
	int force,
	char *key,
	const char **text,
	const struct zed_tz_zone **zone)
{
	char name[TIMEZONE_NAME_MAX + 1];
	const char *value;
	const struct zed_tz_zone *found;
	size_t length;

	value = getenv("TZ");
	*zone = NULL;

	/* Handles a TZ that is set: it decides, and the file is not looked at. */
	if (value != NULL) {
		*text = timezone_resolve(value, zone);
		length = strlen(value);

		/* Handles a value too long to be remembered. */
		if (length + 2U > TIMEZONE_CACHE_SIZE) {
			key[0] = '\0';
			return;
		}
		key[0] = 'E';
		memcpy(key + 1, value, length + 1U);
		return;
	}
	timezone_file_check(force, name);

	/* Handles a system that has no zone named: UTC. */
	if (name[0] == '\0') {
		key[0] = 'U';
		key[1] = '\0';
		*text = "UTC0";
		return;
	}
	key[0] = 'F';
	memcpy(key + 1, name, strlen(name) + 1U);
	found = timezone_find(name);

	/* Handles a name the table does not know: UTC. */
	if (found == NULL) {
		*text = "UTC0";
		return;
	}
	*zone = found;
	*text = __libc_tz_text + found->rule;
}

/*
 * Brings the time zone state up to date with the key and the text that
 * timezone_prepare worked out.  The caller holds the lock.
 */
static void
timezone_update_locked(
	const char *key,
	const char *text)
{
	/* A key that is the one already parsed leaves the state alone. */
	if (key[0] != '\0' && strcmp(key, timezone_cached) == 0)
		return;
	timezone_parse(text, &timezone_state);
	timezone = -timezone_state.east;
	daylight = timezone_state.has_daylight;

	/* Remembers the key, or forgets the old one when this is too long. */
	strcpy(timezone_cached, key);
}

/*
 * Implements the tzset operation.
 */
void
tzset(
	void)
{
	char key[TIMEZONE_CACHE_SIZE];
	const char *text;
	const struct zed_tz_zone *zone;

	timezone_prepare(1, key, &text, &zone);
	timezone_acquire();
	timezone_update_locked(key, text);
	timezone_release();
}

/*
 * Copies the time zone state under the lock, after bringing it up to date.
 * A reader works on the copy, so that a tzset of another thread cannot
 * change what it computes with half way.
 */
static void
timezone_capture(
	struct timezone_snapshot *snapshot)
{
	char key[TIMEZONE_CACHE_SIZE];
	const char *text;
	const struct zed_tz_zone *zone;

	timezone_prepare(0, key, &text, &zone);
	timezone_acquire();
	timezone_update_locked(key, text);
	*snapshot = timezone_state;
	snapshot->zone = zone;
	timezone_release();
}

/*
 * Tells the zone names of the current time zone: for strptime, which cannot
 * read tzname while another thread may be writing it.  Each buffer has the
 * size given and receives a terminated name.
 */
void
__libc_timezone_names(
	char *standard,
	char *daylight_name,
	size_t size)
{
	struct timezone_snapshot snapshot;

	timezone_capture(&snapshot);
	strncpy(standard, snapshot.standard, size);
	standard[size - 1U] = '\0';
	strncpy(daylight_name, snapshot.daylight, size);
	daylight_name[size - 1U] = '\0';
}

/*
 * Implements the localtime r operation.
 */
struct tm *
localtime_r(
	const time_t *restrict value,
	struct tm *restrict result)
{
	struct timezone_snapshot snapshot;

	/* Handles the value availability. */
	if (value == NULL || result == NULL) {
		errno = EINVAL;

		/* Reports that no result is available. */
		return NULL;
	}

	/* Takes the time zone under the lock, then computes outside it. */
	timezone_capture(&snapshot);

	/* Returns the computed result. */
	return timezone_localtime(value, result, &snapshot);
}

/*
 * Converts a time for a line of the system log: localtime_r, but in a
 * set-user-ID or set-group-ID program by the system's zone, whatever TZ is.
 * The program's own time zone state is not touched then.
 */
struct tm *
__libc_timezone_log_localtime(
	const time_t *value,
	struct tm *result)
{
	char name[TIMEZONE_NAME_MAX + 1];
	struct timezone_snapshot snapshot;

	/* Any other program logs in its own zone. */
	if (!secure_execution)
		return localtime_r(value, result);

	/* Finds the zone the system's file names; there is UTC without one. */
	timezone_file_check(0, name);
	snapshot.zone = timezone_find(name);
	if (snapshot.zone == NULL)
		return gmtime_r(value, result);

	/* Converts by a state of this call. */
	timezone_parse(__libc_tz_text + snapshot.zone->rule, &snapshot);
	return timezone_localtime(value, result, &snapshot);
}

/*
 * Converts a time to local time by a copy of the time zone state.
 */
static struct tm *
timezone_localtime(
	const time_t *value,
	struct tm *result,
	const struct timezone_snapshot *snapshot)
{
	time_t local;
	long offset;
	int isdst;
	const char *abbr;

	timezone_offset_at(snapshot, *value, &offset, &isdst, &abbr);

	/* Checks the current offset. */
	if ((offset > 0 && *value > INT64_MAX - offset) ||
	    (offset < 0 && *value < INT64_MIN - offset)) {
		errno = EOVERFLOW;

		/* Reports that no result is available. */
		return NULL;
	}
	local = *value + offset;

	/* Handles a failed gmtime r operation. */
	if (gmtime_r(&local, result) == NULL)
		return NULL;
	result->tm_isdst = isdst;

	/*
	 * The conversion above went through the universal one, which said
	 * no offset and named that zone; what this conversion actually
	 * used is recorded here instead.
	 */
	result->tm_gmtoff = offset;

	/*
	 * A zone of the table names its time by a constant string.  A string
	 * of the user's is named by the library's own storage, which tzset
	 * rewrites only when TZ changes.
	 */
	if (abbr != NULL) {
		result->tm_zone = abbr;
	} else {
		result->tm_zone = tzname[isdst ? 1 : 0];
	}

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the localtime operation.
 */
struct tm *
localtime(
	const time_t *value)
{
	struct tm *function_result;
	static struct tm result;

	/* Obtains the localtime r result. */
	function_result = localtime_r(value, &result);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mktime operation.
 */
time_t
mktime(
	struct tm *value)
{
	int64_t year, month, days, seconds;
	time_t result;
	struct tm normalized;
	struct timezone_snapshot snapshot;

	/* Handles the value availability. */
	if (value == NULL) {
		errno = EINVAL;

		/* Returns the computed result. */
		return (time_t)-1;
	}
	year = (int64_t)value->tm_year + 1900;
	month = value->tm_mon;
	year += floor_div(month, 12);
	month -= floor_div(month, 12) * 12;
	days = days_from_civil(year, (unsigned)month + 1U, 1U) +
	       (int64_t)value->tm_mday - 1;
	seconds = days * 86400 + (int64_t)value->tm_hour * 3600 +
		  (int64_t)value->tm_min * 60 + value->tm_sec;
	timezone_capture(&snapshot);

	/* Works out the instant the local time names. */
	result = timezone_instant_of(&snapshot, seconds, value->tm_isdst);

	/* Handles a failed localtime r operation. */
	if (timezone_localtime(&result, &normalized, &snapshot) == NULL)
		return (time_t)-1;
	*value = normalized;
	/* Returns the computed result. */
	return result;
}

/*
 * Implements the difftime operation.
 */
double
difftime(
	time_t end,
	time_t beginning)
{
	/* Returns the computed result. */
	return (double)end - (double)beginning;
}

/*
 * Implements the asctime r operation.
 */
char *
asctime_r(
	const struct tm *restrict value,
	char *restrict buffer)
{
	static const char *const weekdays[] = {"Sun", "Mon", "Tue", "Wed",
					       "Thu", "Fri", "Sat"};
	static const char *const months[] = {"Jan", "Feb", "Mar", "Apr",
					     "May", "Jun", "Jul", "Aug",
					     "Sep", "Oct", "Nov", "Dec"};

	/* Handles the value availability. */
	if (value == NULL || buffer == NULL || value->tm_wday < 0 ||
	    value->tm_wday > 6 || value->tm_mon < 0 || value->tm_mon > 11) {
		errno = EINVAL;

		/* Reports that no result is available. */
		return NULL;
	}

	/* Handles a failed snprintf operation. */
	if (snprintf(buffer, 26, "%.3s %.3s %2d %02d:%02d:%02d %04d\n",
		     weekdays[value->tm_wday], months[value->tm_mon],
		     value->tm_mday, value->tm_hour, value->tm_min,
		     value->tm_sec, value->tm_year + 1900) != 25) {
		errno = EOVERFLOW;

		/* Reports that no result is available. */
		return NULL;
	}

	/* Returns the computed result. */
	return buffer;
}

/*
 * Implements the asctime operation.
 */
char *
asctime(
	const struct tm *value)
{
	char *function_result;
	static char buffer[26];

	/* Obtains the asctime r result. */
	function_result = asctime_r(value, buffer);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the ctime r operation.
 */
char *
ctime_r(
	const time_t *restrict value,
	char *restrict buffer)
{
	char *function_result;
	struct tm local;

	/* Computes the function result. */
	function_result = localtime_r(value, &local) != NULL ? asctime_r(&local, buffer)
						  : NULL;

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the ctime operation.
 */
char *
ctime(
	const time_t *value)
{
	char *function_result;
	static char buffer[26];

	/* Obtains the ctime r result. */
	function_result = ctime_r(value, buffer);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the strftime l operation.
 */
size_t
strftime_l(
	char *restrict destination,
	size_t capacity,
	const char *restrict format,
	const struct tm *restrict value,
	locale_t locale)
{
	char b_local[8];
	char b_local1[16];
	char b_local2[16];
	int y_local, w_local;
	int y_local3, w_local4;
	char b_local5[8];
	char b_local6[12];
	char b_local7[16];
	char b_local8[32];
	int y_local9, w_local10;
	int hour;
	long z;
	const char *zone_name;
	int h;
	int wd;
	char conversion;
	static const char *const weekday_short[] = {"Sun", "Mon", "Tue", "Wed",
						    "Thu", "Fri", "Sat"};
	static const char *const weekday_long[] = {
	    "Sunday",	"Monday", "Tuesday", "Wednesday",
	    "Thursday", "Friday", "Saturday"};
	static const char *const month_short[] = {"Jan", "Feb", "Mar", "Apr",
						  "May", "Jun", "Jul", "Aug",
						  "Sep", "Oct", "Nov", "Dec"};
	static const char *const month_long[] = {
	    "January",	 "February", "March",	 "April",
	    "May",	 "June",     "July",	 "August",
	    "September", "October",  "November", "December"};
	char *output;
	size_t remaining;
	char literal[2];
	struct timezone_snapshot snapshot;

	output = destination;
	remaining = capacity;
	(void)locale;

	/* Handles the destination availability. */
	if (destination == NULL || format == NULL || value == NULL ||
	    capacity == 0)

		/* Reports successful completion. */
		return 0;
	timezone_capture(&snapshot);

	/* Continue while the operation condition remains true. */
	while (*format != '\0') {
		/* Handles the format condition. */
		if (*format != '%') {
			literal[0] = *format++;
			literal[1] = '\0';

			/* Handles a failed strftime append operation. */
			if (strftime_append(&output, &remaining, literal) != 0)
				return 0;
			continue;
		}
		format++;

		/* Handles the format condition. */
		if (*format == 'E' || *format == 'O')
			format++;
		conversion = *format++;

		/* Dispatch the selected operation case. */
		switch (conversion) {
		case '%':
			/* Handles the strftime append condition. */
			if (strftime_append(&output, &remaining, "%"))
				return 0;
			break;
		case 'a':
			/* Handles a failed strftime append operation. */
			if (value->tm_wday < 0 || value->tm_wday > 6 ||
			    strftime_append(&output, &remaining,
					    weekday_short[value->tm_wday]))

				/* Reports successful completion. */
				return 0;
			break;
		case 'A':
			/* Handles a failed strftime append operation. */
			if (value->tm_wday < 0 || value->tm_wday > 6 ||
			    strftime_append(&output, &remaining,
					    weekday_long[value->tm_wday]))

				/* Reports successful completion. */
				return 0;
			break;
		case 'b':
		case 'h':
			/* Handles a failed strftime append operation. */
			if (value->tm_mon < 0 || value->tm_mon > 11 ||
			    strftime_append(&output, &remaining,
					    month_short[value->tm_mon]))

				/* Reports successful completion. */
				return 0;
			break;
		case 'B':
			/* Handles a failed strftime append operation. */
			if (value->tm_mon < 0 || value->tm_mon > 11 ||
			    strftime_append(&output, &remaining,
					    month_long[value->tm_mon]))

				/* Reports successful completion. */
				return 0;
			break;
		case 'C':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining,
					    (value->tm_year + 1900) / 100, 2,
					    '0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 'd':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining, value->tm_mday,
					    2, '0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 'e':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining, value->tm_mday,
					    2, ' '))

				/* Reports successful completion. */
				return 0;
			break;
		case 'H':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining, value->tm_hour,
					    2, '0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 'I':

		hour = value->tm_hour % 12;

		/* Handles the hour condition. */
		if (!hour)
			hour = 12;

		/* Handles the strftime number condition. */
		if (strftime_number(&output, &remaining, hour, 2, '0'))
			return 0;
		break;
		case 'j':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining,
					    value->tm_yday + 1, 3, '0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 'm':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining,
					    value->tm_mon + 1, 2, '0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 'M':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining, value->tm_min,
					    2, '0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 'n':
			/* Handles the strftime append condition. */
			if (strftime_append(&output, &remaining, "\n"))
				return 0;
			break;
		case 'p':
			/* Handles a failed strftime append operation. */
			if (strftime_append(&output, &remaining,
					    value->tm_hour < 12 ? "AM" : "PM"))

				/* Reports successful completion. */
				return 0;
			break;
		case 'S':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining, value->tm_sec,
					    2, '0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 't':
			/* Handles the strftime append condition. */
			if (strftime_append(&output, &remaining, "\t"))
				return 0;
			break;
		case 'u':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining,
					    value->tm_wday ? value->tm_wday : 7,
					    1, '0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 'w':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining, value->tm_wday,
					    1, '0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 'y':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining,
					    (value->tm_year + 1900) % 100, 2,
					    '0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 'Y':
			/* Handles a failed strftime number operation. */
			if (strftime_number(&output, &remaining,
					    value->tm_year + 1900, 4, '0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 'z':

		/*
		 * A broken-down time that names its zone (one that localtime
		 * or gmtime made) says its own offset.  One a program built
		 * by hand has no zone name and is taken in the current zone.
		 */
		if (value->tm_zone != NULL) {
			z = value->tm_gmtoff;
		} else if (value->tm_isdst > 0) {
			z = snapshot.daylight_east;
		} else {
			z = snapshot.east;
		}
		snprintf(b_local, sizeof(b_local), "%c%02ld%02ld",
			 z < 0 ? '-' : '+', (z < 0 ? -z : z) / 3600,
			 ((z < 0 ? -z : z) % 3600) / 60);

		/* Handles the strftime append condition. */
		if (strftime_append(&output, &remaining, b_local))
			return 0;
		break;
		case 'Z':

		/* Names the zone the broken-down time says it is in, else the current one. */
		if (value->tm_zone != NULL) {
			zone_name = value->tm_zone;
		} else if (value->tm_isdst > 0) {
			zone_name = snapshot.daylight;
		} else {
			zone_name = snapshot.standard;
		}

		/* Handles a failed strftime append operation. */
		if (strftime_append(&output, &remaining, zone_name))
			return 0;
		break;
		case 'D':
		case 'x':

		snprintf(b_local1, sizeof(b_local1), "%02d/%02d/%02d",
			 value->tm_mon + 1, value->tm_mday,
			 (value->tm_year + 1900) % 100);

		/* Handles the strftime append condition. */
		if (strftime_append(&output, &remaining, b_local1))
			return 0;
		break;
		case 'F':

		snprintf(b_local2, sizeof(b_local2), "%04d-%02d-%02d",
			 value->tm_year + 1900, value->tm_mon + 1,
			 value->tm_mday);

		/* Handles the strftime append condition. */
		if (strftime_append(&output, &remaining, b_local2))
			return 0;
		break;
		case 'g':

		iso_week(value, &y_local, &w_local);
		(void)w_local;

		/* Handles the strftime number condition. */
		if (strftime_number(&output, &remaining, y_local % 100, 2,
				    '0'))

			/* Reports successful completion. */
			return 0;
		break;
		case 'G':

		iso_week(value, &y_local3, &w_local4);
		(void)w_local4;

		/* Handles the strftime number condition. */
		if (strftime_number(&output, &remaining, y_local3, 4, '0'))
			return 0;
		break;
		case 'R':

		snprintf(b_local5, sizeof(b_local5), "%02d:%02d", value->tm_hour,
			 value->tm_min);

		/* Handles the strftime append condition. */
		if (strftime_append(&output, &remaining, b_local5))
			return 0;
		break;
		case 'T':
		case 'X':

		snprintf(b_local6, sizeof(b_local6), "%02d:%02d:%02d", value->tm_hour,
			 value->tm_min, value->tm_sec);

		/* Handles the strftime append condition. */
		if (strftime_append(&output, &remaining, b_local6))
			return 0;
		break;
		case 'r':

		h = value->tm_hour % 12;

		/* Handles the h condition. */
		if (!h)
			h = 12;
		snprintf(b_local7, sizeof(b_local7), "%02d:%02d:%02d %s", h,
			 value->tm_min, value->tm_sec,
			 value->tm_hour < 12 ? "AM" : "PM");

		/* Handles the strftime append condition. */
		if (strftime_append(&output, &remaining, b_local7))
			return 0;
		break;
		case 'c':

		/* Handles a failed strftime l operation. */
		if (strftime_l(b_local8, sizeof(b_local8), "%a %b %e %T %Y", value,
			       locale) == 0 ||
		    strftime_append(&output, &remaining, b_local8))

			/* Reports successful completion. */
			return 0;
		break;
		case 'U':
			/* Handles a failed strftime number operation. */
			if (strftime_number(
				&output, &remaining,
				(value->tm_yday + 7 - value->tm_wday) / 7, 2,
				'0'))

				/* Reports successful completion. */
				return 0;
			break;
		case 'V':

		iso_week(value, &y_local9, &w_local10);
		(void)y_local9;

		/* Handles the strftime number condition. */
		if (strftime_number(&output, &remaining, w_local10, 2, '0'))
			return 0;
		break;
		case 'W':

		wd = value->tm_wday ? value->tm_wday - 1 : 6;

		/* Handles a failed strftime number operation. */
		if (strftime_number(&output, &remaining,
				    (value->tm_yday + 7 - wd) / 7, 2,
				    '0'))

			/* Reports successful completion. */
			return 0;
		break;
		default:
			/* Reports successful completion. */
			return 0;
		}
	}
	*output = '\0';
	/* Returns the computed result. */
	return (size_t)(output - destination);
}

/*
 * Implements the strftime operation.
 */
size_t
strftime(
	char *restrict destination,
	size_t capacity,
	const char *restrict format,
	const struct tm *restrict value)
{
	size_t function_result;

	/* Obtains the strftime l result. */
	function_result = strftime_l(destination, capacity, format, value,
			  LC_GLOBAL_LOCALE);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Reports the CPU time the process has used, in CLOCKS_PER_SEC units.
 *
 * The process's CPU-time clock gives it to the microsecond; on a machine
 * without that clock the ticks of times() do.
 */
clock_t
clock(
	void)
{
	struct process_times_record record;
	struct timespec used;
	uint64_t value;
	intptr_t status;
	int saved;
	int result;

	/* Reads the process's CPU-time clock, keeping errno for the other way. */
	saved = errno;
	result = clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &used);
	if (result == 0) {
		/* Refuses a time whose whole seconds alone do not fit a clock_t. */
		if ((uint64_t)used.tv_sec > (uint64_t)LONG_MAX / CLOCKS_PER_SEC) {
			errno = EOVERFLOW;
			return (clock_t)-1;
		}

		/* Refuses a time that the microseconds push past a clock_t. */
		value = (uint64_t)used.tv_sec * CLOCKS_PER_SEC + (uint64_t)used.tv_nsec / 1000U;
		if (value > (uint64_t)LONG_MAX) {
			errno = EOVERFLOW;
			return (clock_t)-1;
		}

		/* Succeeded: the CPU time. */
		return (clock_t)value;
	}

	/* A machine without the clock counts the CPU time in ticks. */
	errno = saved;
	status = call(KERN_SYS_times, (uintptr_t)&record, sizeof(record), 0, 0, 0, 0);
	if (status < 0)
		return (clock_t)-1;

	/* Refuses a count whose conversion would overflow. */
	if (record.self_ticks > UINT64_MAX / (CLOCKS_PER_SEC / (long)KERN_PROCESS_TIMES_HZ)) {
		errno = EOVERFLOW;
		return (clock_t)-1;
	}

	/* Refuses a time that does not fit a clock_t. */
	value = record.self_ticks * (CLOCKS_PER_SEC / (long)KERN_PROCESS_TIMES_HZ);
	if (value > (uint64_t)LONG_MAX) {
		errno = EOVERFLOW;
		return (clock_t)-1;
	}

	/* Succeeded: the CPU time. */
	return (clock_t)value;
}

/*
 * Implements the times operation.
 */
clock_t
times(
	struct tms *result)
{
	struct process_times_record record;

	/* Handles a failed call operation. */
	if (call(KERN_SYS_times, (uintptr_t)&record, sizeof(record), 0, 0, 0,
		 0) < 0)

		/* Returns the computed result. */
		return (clock_t)-1;

	/* Handles the record condition. */
	if (record.self_ticks > (uint64_t)LONG_MAX ||
	    record.child_ticks > (uint64_t)LONG_MAX ||
	    record.system_ticks > record.self_ticks ||
	    record.child_system_ticks > record.child_ticks ||
	    record.elapsed_ticks > (uint64_t)LONG_MAX) {
		errno = EOVERFLOW;

		/* Returns the computed result. */
		return (clock_t)-1;
	}

	/* Handles the result availability. */
	if (result != NULL) {
		result->tms_utime =
		    (clock_t)(record.self_ticks - record.system_ticks);
		result->tms_stime = (clock_t)record.system_ticks;
		result->tms_cutime =
		    (clock_t)(record.child_ticks - record.child_system_ticks);
		result->tms_cstime = (clock_t)record.child_system_ticks;
	}

	/* Returns the computed result. */
	return (clock_t)record.elapsed_ticks;
}

/*
 * Implements the time operation.
 */
time_t
time(
	time_t *result)
{
	struct timespec ts;
	time_t value =
	    clock_gettime(CLOCK_REALTIME, &ts) == 0 ? ts.tv_sec : (time_t)-1;

	/* Handles the result availability. */
	if (result != NULL)
		*result = value;
	/* Returns the computed result. */
	return value;
}

/*
 * Implements the gettimeofday operation.
 */
int
gettimeofday(
	struct timeval *result,
	void *timezone)
{
	struct timespec now;

	(void)timezone;

	/* Handles the result availability. */
	if (result == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed clock gettime operation. */
	if (clock_gettime(CLOCK_REALTIME, &now) != 0)
		return -1;
	result->tv_sec = now.tv_sec;
	result->tv_usec = now.tv_nsec / 1000L;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the exit operation.
 */
void
exit(
	int status)
{
	extern void __libc_exit_enter(void);
	extern void __libc_run_exit_handlers(void);

	/* Waits here while another thread is ending the process. */
	__libc_exit_enter();

	/* Destroys the caller's thread-local objects, which C++ puts before every static one. */
	if (__pthread_run_thread_objects != NULL)
		__pthread_run_thread_objects();

	/* Runs the atexit() functions and the destructors of static objects. */
	__libc_run_exit_handlers();
#if defined(KERN_DYNAMIC_LIBC)
	__rtld_exports.process_fini();
#else

	/* Runs the program's fini table, last to first. */
	static_process_fini();
#endif
	(void)fflush(NULL);
	_exit(status);
}

/*
 * Implements the libc panic operation.
 */
void
__libc_panic(
	const char *message)
{
	(void)write(2, message, strlen(message));
	(void)write(2, "\n", 1);
	_exit(127);
}

/*
 * Implements the libc init operation.
 */
/* The adaptive spin budget of libc's locks (pthread.c). */
extern unsigned __libc_lock_spin;

/*
 * Takes LIBC_LOCK_SPIN=N from one environment entry: the number of looks
 * a held lock gets before the thread sleeps on it.  Parsed by hand at
 * startup, before any lock or getenv() can run.
 */
static void
lock_spin_from_environment(
	const char *entry)
{
	static const char name[] = "LIBC_LOCK_SPIN=";
	unsigned value;
	size_t index;

	/* Ignores every other entry. */
	for (index = 0; index + 1U < sizeof(name); index++) {
		if (entry[index] != name[index])
			return;
	}

	/* Takes up to 1,000,000 in decimal; anything else is left alone. */
	value = 0;
	for (entry += sizeof(name) - 1U; *entry >= '0' && *entry <= '9'; entry++) {
		value = value * 10U + (unsigned)(*entry - '0');
		if (value > 1000000U)
			return;
	}
	if (*entry == '\0')
		__libc_lock_spin = value;
}

void
__libc_init(
	int argc,
	char **argv,
	char **envp)
{
#define USER_HEAP_INITIAL (64U * 1024U)
	uintptr_t *auxiliary;
	char **environment_end;
	void *arena;
	unsigned auxiliary_count;
	int terminal;
	sigset_t wake_signal;

	/*
	 * The reserved signal that wakes libc's SIGEV_THREAD worker is not the
	 * program's to see: it is blocked in the initial thread here, every
	 * thread the program creates inherits that, and only the worker
	 * unblocks it.  Otherwise the kernel may hand a timer's wake to a
	 * program thread, whose blocking call then returns EINTR.  The bit is
	 * built directly because the public helpers stop at SIGRTMAX.
	 */
	wake_signal = (sigset_t)1ULL << (__KERN_SIGEV_THREAD_SIGNAL - 1U);
	(void)__syscall6(KERN_SYS_sigprocmask, SIG_BLOCK, (uintptr_t)&wake_signal,
			 0, 0, 0, 0);

	/* Continue while the operation condition remains true. */
	environment_end = envp;
	while (environment_end != NULL && *environment_end != NULL) {
		lock_spin_from_environment(*environment_end);
		environment_end++;
	}
	auxiliary =
	    environment_end != NULL ? (uintptr_t *)(environment_end + 1) : NULL;

	/* Process each remaining element. */
	secure_execution = 0;
	for (auxiliary_count = 0; auxiliary != NULL && auxiliary_count < 64U;
	     auxiliary_count++, auxiliary += 2) {
		/* Handles the auxiliary condition. */
		if (auxiliary[0] == AT_NULL)
			break;

		/* Handles the auxiliary condition. */
		if (auxiliary[0] == AT_SECURE)
			secure_execution = auxiliary[1] != 0;
	}

	/* Validates the command-line arguments. */
	if (argc > 0 && argv != NULL)
		setprogname(argv[0]);

	/* The environment is the kernel's array until a variable is set. */
	environment_start(envp);
	stdin->context = (void *)(intptr_t)1;
	stdout->context = (void *)(intptr_t)2;
	stderr->context = (void *)(intptr_t)3;
	stdin->mode = 1U;
	stdout->mode = stderr->mode = 2U;
	stdin->buffering_mode = _IOFBF;
	stdout->buffering_mode = _IOLBF;
	stderr->buffering_mode = _IONBF;
	stdin->ungot_character = stdout->ungot_character =
	    stderr->ungot_character = EOF;
	stream_register(stdin);
	stream_register(stdout);
	stream_register(stderr);
	arena = sbrk((intptr_t)USER_HEAP_INITIAL);

	/* Handles the arena condition. */
	if (arena == (void *)-1)
		__libc_panic("unable to initialize user heap");
	heap_allocator_init(&user_heap, arena, USER_HEAP_INITIAL);
	heap_allocator_set_grow(&user_heap, user_heap_grow, NULL);

	/* Gives the heap the mappings it takes when the break cannot serve. */
	user_heap_ops.map = user_heap_map;
	user_heap_ops.map_at = user_heap_map_at;
	user_heap_ops.unmap = user_heap_unmap;
	user_heap_ops.shrink = user_heap_shrink;
	user_heap_ops.context = NULL;
	user_heap_ops.page_size = (size_t)getpagesize();
	user_heap_ops.map_threshold = USER_HEAP_MAP_THRESHOLD;
	user_heap_ops.segment_size = USER_HEAP_SEGMENT_SIZE;
	user_heap_ops.trim_threshold = USER_HEAP_TRIM_THRESHOLD;
	user_heap_ops.trim_keep = USER_HEAP_TRIM_KEEP;
	user_heap_ops.map_zeroed = 1;
	heap_allocator_set_memory_ops(&user_heap, &user_heap_ops);
	heap_active_set(&user_heap);

	/*
 * Constructors may use pthread state and errno.  Attach the initial
	 * thread before the runtime linker invokes any of them. */
	if (__pthread_initialize_main != NULL)
		__pthread_initialize_main();

	/*
	 * Standard output is line buffered on a terminal and fully buffered
	 * otherwise (C and POSIX).  isatty sets errno for anything else, and
	 * errno is zero again when main starts.
	 */
	terminal = isatty(STDOUT_FILENO);
	if (!terminal)
		stdout->buffering_mode = _IOFBF;
	errno = 0;
#if defined(KERN_DYNAMIC_LIBC)
	__rtld_exports.startup_init();
#else

	/* Runs the program's preinit and init tables. */
	static_startup_init();
#endif

	/* What a constructor left in errno is not the program's: main starts with zero. */
	errno = 0;
}

#if !defined(KERN_DYNAMIC_LIBC)
/* Calls each function of a table, first to last; an empty slot is skipped, as the loader does. */
static void
static_table_run(
	static_table_function *start,
	static_table_function *end)
{
	size_t count;
	size_t index;

	/* The ends are compared as numbers: they name two places in one section, or one address. */
	count = ((uintptr_t)end - (uintptr_t)start) / sizeof(*start);

	/* Visits the slots in the order the link editor laid them out. */
	for (index = 0; index < count; index++) {
		/* A slot the link editor left empty has nothing to call. */
		if (start[index] != NULL)
			start[index]();
	}
}

/*
 * Runs a static program's start-up functions: the preinit table, then the
 * init table, as the loader does for a program and its objects.  The fini
 * table is armed only afterwards, as the loader adds an object to its fini
 * order once its init functions have returned.
 */
static void
static_startup_init(
	void)
{
	/* Runs the functions that must precede every other initialization. */
	static_table_run(__preinit_array_start, __preinit_array_end);

	/* Runs the initialization functions of the program and its objects. */
	static_table_run(__init_array_start, __init_array_end);

	/* Counts the fini entries, which are due from now on. */
	static_fini_left = ((uintptr_t)__fini_array_end -
	    (uintptr_t)__fini_array_start) / sizeof(__fini_array_start[0]);
}

/* Runs the fini table last to first; each entry runs at most once, even if one of them calls exit. */
static void
static_process_fini(
	void)
{
	static_table_function function;
	size_t index;

	/* Takes the last entry not yet run, until none is left. */
	for (;;) {
		/* Reads the count once, so the index stays inside the table. */
		index = static_fini_left;
		if (index == 0)
			return;
		index--;

		/* Records the entry as taken before calling it, so a nested exit skips it. */
		static_fini_left = index;
		function = __fini_array_start[index];

		/* A slot the link editor left empty has nothing to call. */
		if (function != NULL)
			function();
	}
}
#endif

/* Supports the call operation. */
static intptr_t
call(
	uint32_t number,
	uintptr_t a0,
	uintptr_t a1,
	uintptr_t a2,
	uintptr_t a3,
	uintptr_t a4,
	uintptr_t a5)
{
	intptr_t function_result;

	/* Obtains the syscall result result. */
	function_result = syscall_result(__syscall6(number, a0, a1, a2, a3, a4, a5));

	/* Returns the computed result. */
	return function_result;
}

/* Supports the cancel point operation. */
static void
cancel_point(
	void)
{
	/* Handles the pthread cancel point availability. */
	if (__pthread_cancel_point != NULL)
		__pthread_cancel_point();
}

/* Reports the flag a wait syscall takes so that a cancellation may end it. */
static unsigned
wait_cancel_flag(
	void)
{
	int cancelable;

	/* A program without the thread library has nothing to be cancelled by. */
	if (__pthread_wait_cancelable == NULL)
		return 0U;

	/* Asks the thread library about the calling thread. */
	cancelable = __pthread_wait_cancelable();
	if (cancelable == 0)
		return 0U;

	/* Succeeded: the kernel may end the sleep on a cancellation. */
	return KERN_WAIT_CANCELABLE;
}

/* Supports the positional vector io operation. */
static ssize_t
positional_vector_io(
	int fd,
	const struct iovec *iov,
	int count,
	off_t offset,
	int writing)
{
	ssize_t result;
	ssize_t total;
	int index;

	total = 0;

	/* Handles the iov availability. */
	if (count < 0 || count > IOV_MAX || (count != 0 && iov == NULL) ||
	    offset < 0) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Process each remaining element. */
	for (index = 0; index < count; index++) {
		/* Handles the iov condition. */
		if (iov[index].iov_len > (size_t)(SSIZE_MAX - total)) {
			/* Handles the total condition. */
			if (total != 0)
				return total;
			errno = EINVAL;

			/* Reports operation failure. */
			return -1;
		}
		result = writing ? pwrite(fd, iov[index].iov_base,
					  iov[index].iov_len, offset)
				 : pread(fd, iov[index].iov_base,
					 iov[index].iov_len, offset);

		/* Checks the operation result. */
		if (result < 0)
			return total != 0 ? total : -1;
		total += result;
		offset += result;

		/* Checks the operation result. */
		if ((size_t)result != iov[index].iov_len)
			break;
	}

	/* Returns the computed result. */
	return total;
}

/* Supports the ioctl has argument operation. */
static int
ioctl_has_argument(
	unsigned long request)
{
	/* Handles the request condition. */
	if (((request >> 16) & 0x1fffUL) != 0)
		return 1;

	/* Handles the request condition. */
	if ((request >= SIOCGIFNAME && request <= SIOCGIFINDEX) ||
	    request == SIOCGIFSTATS)

		/* Reports operation failure. */
		return 1;

	/*
	 * IPv6's address, interface and route requests (ws130-p002,
	 * SIOCAIFADDR_IN6 to SIOCGRTENTRY_IN6) carry a structure too; without
	 * it the kernel is handed no argument and answers EFAULT.
	 */
	if (request >= SIOCAIFADDR_IN6 && request <= SIOCGRTENTRY_IN6)
		return 1;

	/* Returns the computed result. */
	return request == SIOCADDRT || request == SIOCDELRT ||
	       request == SIOCGRTENTRY;
}

/* Supports the spawn action add operation. */
static struct __spawn_action *
spawn_action_add(
	posix_spawn_file_actions_t *actions)
{
	/* Handles the actions availability. */
	if (actions == NULL || actions->count >= KERN_SPAWN_ACTION_MAX)
		return NULL;

	/* Returns the computed result. */
	return &actions->actions[actions->count++];
}

/* Supports the posix spawn common operation. */
static int
posix_spawn_fork(
	pid_t *result,
	const char *path,
	const posix_spawn_file_actions_t *actions,
	const posix_spawnattr_t *attr,
	char *const argv[],
	char *const envp[],
	int search)
{
	char *const *environment = envp != NULL ? envp : environ;
	int error_pipe[2], child_error;
	ssize_t count;
	pid_t child;

	child_error = 0;

	/* Validates the command-line arguments. */
	if (result == NULL || path == NULL || argv == NULL)
		return EINVAL;

	/* Handles an operation failure. */
	if (pipe2(error_pipe, O_CLOEXEC) != 0)
		return errno;
	child = fork();

	/* Checks the child process state. */
	if (child < 0) {
		child_error = errno;
		(void)close(error_pipe[0]);
		(void)close(error_pipe[1]);

		/* Returns the computed result. */
		return child_error;
	}

	/* Checks the child process state. */
	if (child == 0) {
		(void)close(error_pipe[0]);
		child_error = spawn_child_setup(actions, attr);

		/* Handles an operation failure. */
		if (child_error == 0) {
			/* Handles the search condition. */
			if (search) {
				(void)spawn_exec_search(
				    path, argv, (char *const *)environment);
			} else {
				(void)execve(path, argv,
					     (char *const *)environment);
			}
			child_error = errno;
		}
		(void)write(error_pipe[1], &child_error, sizeof(child_error));
		_exit(127);
	}
	(void)close(error_pipe[1]);
	do {
		count = read(error_pipe[0], &child_error, sizeof(child_error));
	} while (count < 0 && errno == EINTR);
	(void)close(error_pipe[0]);

	/* Checks the remaining item count. */
	if (count > 0) {
		(void)__waitpid_nocancel(child, NULL, 0);

		/* Returns the computed result. */
		return child_error != 0 ? child_error : EIO;
	}

	/* Checks the remaining item count. */
	if (count < 0) {
		child_error = errno;
		(void)__waitpid_nocancel(child, NULL, 0);

		/* Returns the computed result. */
		return child_error;
	}
	*result = child;
	/* Reports successful completion. */
	return 0;
}

#if defined(SPAWN_VFORK)
/*
 * Spawns a program the way the vfork system call allows: the child runs
 * in this process's memory, on a stack of its own, until it execs, and
 * the caller waits until then.  Nothing of the address space is copied,
 * and an exec that fails is reported here directly.  Every signal is
 * blocked around the child, which puts back the caller's mask (and the
 * default action of any signal this process handles) just before it
 * execs, so that no handler of this process runs in the child.
 */
static int
posix_spawn_common(
	pid_t *result,
	const char *path,
	const posix_spawn_file_actions_t *actions,
	const posix_spawnattr_t *attr,
	char *const argv[],
	char *const envp[],
	int search)
{
	struct spawn_request request;
	unsigned char stack[SPAWN_CHILD_STACK] __attribute__((aligned(16)));
	sigset_t every;
	intptr_t blocked;
	long child;
	int saved_errno;
	int error;

	/* Validates the command-line arguments. */
	if (result == NULL || path == NULL || argv == NULL)
		return EINVAL;

	/* Fills what the child reads. */
	request.path = path;
	request.actions = actions;
	request.attr = attr;
	request.argv = argv;
	request.environment = environ;
	if (envp != NULL)
		request.environment = envp;
	request.search = search;
	request.error = 0;

	/* Every signal, the library's own among them, waits until the child has execed. */
	saved_errno = errno;
	every = ~(sigset_t)0;
	blocked = call(KERN_SYS_sigprocmask,
		       SIG_BLOCK,
		       (uintptr_t)&every,
		       (uintptr_t)&request.mask,
		       0,
		       0,
		       0);
	if (blocked < 0)
		return errno;

	/* Runs the child, which has execed or ended when this returns. */
	child = __vfork_spawn(spawn_child, &request, stack + sizeof(stack));

	/* Puts the caller's mask back. */
	(void)call(KERN_SYS_sigprocmask,
		   SIG_SETMASK,
		   (uintptr_t)&request.mask,
		   0,
		   0,
		   0,
		   0);
	errno = saved_errno;

	/* A kernel without the vfork system call: a copy of the address space. */
	if (child == -ENOSYS) {
		error = posix_spawn_fork(result, path, actions, attr, argv, envp, search);
		return error;
	}

	/* The child could not be made. */
	if (child < 0)
		return (int)-child;

	/* The child could not exec: it has ended, and is reaped here. */
	if (request.error != 0) {
		(void)__waitpid_nocancel((pid_t)child, NULL, 0);
		errno = saved_errno;
		return request.error;
	}

	/* Succeeded: the child runs the program. */
	*result = (pid_t)child;
	return 0;
}

/*
 * Runs in a posix_spawn child, on its own stack in the parent's memory:
 * puts back the signal state, carries out the spawn attributes and file
 * actions, and execs.  An error is left in the request for the parent.
 */
static void
spawn_child(
	void *argument)
{
	struct spawn_request *request;
	struct sigaction action;
	int signo;
	int caught;
	int error;

	/* No handler of the parent may run here: those signals go back to their default. */
	request = argument;
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_DFL;
	for (signo = 1; signo <= SIGRTMAX; signo++) {
		caught = sigismember(&__libc_caught_signals, signo);
		if (caught == 1)
			(void)__libc_sigaction_nocatch(signo, &action, NULL);
	}

	/* The new program gets the caller's mask, unless the attributes set one. */
	(void)call(KERN_SYS_sigprocmask,
		   SIG_SETMASK,
		   (uintptr_t)&request->mask,
		   0,
		   0,
		   0,
		   0);

	/* Carries out the attributes and the file actions. */
	error = spawn_child_setup(request->actions, request->attr);

	/* Execs the program; returning means it could not. */
	if (error == 0) {
		if (request->search) {
			(void)spawn_exec_search(request->path,
						request->argv,
						request->environment);
		} else {
			(void)execve(request->path,
				     request->argv,
				     request->environment);
		}

		/* Keeps why; an exec that fails without saying is EIO. */
		error = errno;
		if (error == 0)
			error = EIO;
	}

	/* The parent reads why, and reaps this child. */
	request->error = error;
	_exit(127);
}
#else
static int
posix_spawn_common(
	pid_t *result,
	const char *path,
	const posix_spawn_file_actions_t *actions,
	const posix_spawnattr_t *attr,
	char *const argv[],
	char *const envp[],
	int search)
{
	int error;

	/* Spawns through a forked copy of the address space. */
	error = posix_spawn_fork(result, path, actions, attr, argv, envp, search);

	/* Succeeded: 0, or the error number of the failure. */
	return error;
}
#endif


/* Supports the spawn child setup operation. */
static int
spawn_child_setup(
	const posix_spawn_file_actions_t *actions,
	const posix_spawnattr_t *attr)
{
	struct sigaction action;
	int e;
	int fd;
	const struct __spawn_action *a;
	unsigned index;

	/* Handles the attr availability. */
	if (attr != NULL) {
		/* Handles a failed setegid operation. */
		if ((attr->flags & POSIX_SPAWN_RESETIDS) != 0 &&
		    (setegid(getgid()) != 0 || seteuid(getuid()) != 0))

			/* Returns the computed result. */
			return errno;

		/* Handles a failed setsid operation. */
		if ((attr->flags & POSIX_SPAWN_SETSID) != 0 && setsid() < 0)
			return errno;

		/* Handles a failed setpgid operation. */
		if ((attr->flags & POSIX_SPAWN_SETPGROUP) != 0 &&
		    setpgid(0, attr->pgroup) != 0)

			/* Returns the computed result. */
			return errno;

		/* Handles a failed sigprocmask operation. */
		if ((attr->flags & POSIX_SPAWN_SETSIGMASK) != 0 &&
		    sigprocmask(SIG_SETMASK, &attr->sigmask, NULL) != 0)

			/* Returns the computed result. */
			return errno;

		/* Handles the attr condition. */
		if ((attr->flags & POSIX_SPAWN_SETSIGDEF) != 0) {
			/* Process each remaining element. */
			for (index = 1; index <= SIGRTMAX; index++) {
				/*
				 * SIGKILL and SIGSTOP always have their
				 * default action and the kernel refuses to
				 * change it, so an attribute set that holds
				 * them (libuv passes a full set) is not an
				 * error.
				 */
				if (index == SIGKILL || index == SIGSTOP)
					continue;

				/* Handles a failed sigismember operation. */
				if (sigismember(&attr->sigdefault,
						(int)index) == 1) {
					memset(&action, 0, sizeof(action));
					action.sa_handler = SIG_DFL;

					/*
					 * Not through sigaction: a vfork
					 * child runs in the parent's memory,
					 * and the parent's handler is still
					 * noted there.
					 */
					if (__libc_sigaction_nocatch((int)index,
								     &action,
								     NULL) != 0)

						/* Returns the computed result. */
						return errno;
				}
			}
		}
	}

	/* Handles the actions availability. */
	if (actions == NULL)
		return 0;

	/* Process each remaining element. */
	for (index = 0; index < actions->count; index++) {
		a = &actions->actions[index];

		/* Handles the a condition. */
		if (a->operation == SPAWN_ACTION_CLOSE) {
			/* Handles the reported system error. */
			if (close(a->descriptor) != 0 && errno != EBADF)
				return errno;
		} else if (a->operation == SPAWN_ACTION_DUP2) {
			/* Handles a failed dup2 operation. */
			if (dup2(a->descriptor, a->new_descriptor) < 0)
				return errno;

			/* dup2 leaves a descriptor duplicated onto itself as it is, but the program is to have it. */
			if (a->descriptor == a->new_descriptor) {
				e = fcntl(a->new_descriptor, F_SETFD, 0);
				if (e < 0)
					return errno;
			}
		} else if (a->operation == SPAWN_ACTION_OPEN) {
			fd = open(a->path, a->flags, a->mode);

			/* Checks the file descriptor. */
			if (fd < 0)
				return errno;

			/* Handles a failed dup2 operation. */
			if (fd != a->descriptor &&
			    dup2(fd, a->descriptor) < 0) {
				e = errno;
				(void)close(fd);

				/* Returns the computed result. */
				return e;
			}

			/* Checks the file descriptor. */
			if (fd != a->descriptor)
				(void)close(fd);
		} else if (a->operation == SPAWN_ACTION_CHDIR) {
			/* Handles a failed chdir operation. */
			if (chdir(a->path) != 0)
				return errno;
		} else if (a->operation == SPAWN_ACTION_FCHDIR) {
			/* Handles a failed fchdir operation. */
			if (fchdir(a->descriptor) != 0)
				return errno;
		} else if (a->operation == SPAWN_ACTION_CLOSEFROM) {
			/* Every descriptor from the action's on is closed. */
			spawn_close_from(a->descriptor);
		} else if (a->operation == SPAWN_ACTION_TCSETPGRP) {
			/* The child's group becomes the terminal's foreground. */
			e = spawn_terminal_group(a->descriptor);
			if (e != 0)
				return e;
		} else {
			/* Returns the computed result. */
			return EINVAL;
		}
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Makes the calling child's process group the foreground group of the
 * terminal open on a descriptor (between its vfork and its exec).  SIGTTOU
 * is blocked meanwhile: a process outside the foreground group would be
 * stopped by it otherwise.  Returns 0 or the error number.
 */
static int
spawn_terminal_group(
	int descriptor)
{
	sigset_t stop;
	sigset_t saved;
	pid_t group;
	int changed;
	int error;

	/* SIGTTOU waits until the terminal is the group's. */
	sigemptyset(&stop);
	(void)sigaddset(&stop, SIGTTOU);
	changed = sigprocmask(SIG_BLOCK, &stop, &saved);
	if (changed != 0)
		return errno;

	/* The child's own group takes the terminal. */
	error = 0;
	group = getpgrp();
	changed = tcsetpgrp(descriptor, group);
	if (changed != 0)
		error = errno;

	/* The mask is put back; the blocked SIGTTOU was never sent. */
	(void)sigprocmask(SIG_SETMASK, &saved, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the group is in the foreground. */
	return 0;
}

/*
 * Closes every descriptor from first up to the process's descriptor limit
 * in the spawned child (between its vfork and its exec); one that is not
 * open is passed over.
 */
static void
spawn_close_from(
	int first)
{
	struct rlimit limit;
	long long last;
	long long descriptor;
	int error;

	/*
	 * Closes through the larger of the kernel descriptor limit and the soft
	 * RLIMIT_NOFILE limit so descriptors opened before lowering the limit
	 * are still closed.
	 */
	last = (long long)LIBC_KERN_OPEN_MAX;
	error = getrlimit(RLIMIT_NOFILE, &limit);
	if (error == 0 && limit.rlim_cur != RLIM_INFINITY &&
	    limit.rlim_cur > (rlim_t)last) {
		if (limit.rlim_cur > (rlim_t)INT_MAX)
			last = (long long)INT_MAX + 1LL;
		else
			last = (long long)limit.rlim_cur;
	}

	/* Each descriptor from the first (closing one that is not open fails harmlessly). */
	for (descriptor = first; descriptor < last; descriptor++)
		(void)close((int)descriptor);
}

/* Supports the spawn exec search operation. */
static int
spawn_exec_search(
	const char *file,
	char *const argv[],
	char *const environment[])
{
	int function_result;
	const char *colon;
	size_t file_length;
	const char *path, *at;
	char candidate[PATH_MAX];
	int saw_access_error;
	size_t directory_length;

	saw_access_error = 0;

	/* Handles the file availability. */
	if (file == NULL || *file == '\0') {
		errno = ENOENT;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed strchr operation. */
	if (strchr(file, '/') != NULL) {
		/* Obtains the execve result. */
		function_result = execve(file, argv, environment);

		/* Returns the computed result. */
		return function_result;
	}

	/* Process each element required by the operation. */
	path = spawn_environment_path(environment);
	for (at = path;;) {
		colon = strchr(at, ':');
		directory_length =
		    colon != NULL ? (size_t)(colon - at) : strlen(at);
		file_length = strlen(file);

		/* Handles the directory length condition. */
		if (directory_length + file_length + 2U <= sizeof(candidate)) {
			/* Handles the directory length condition. */
			if (directory_length != 0) {
				memcpy(candidate, at, directory_length);
			} else {
				candidate[0] = '.';
				directory_length = 1;
			}
			candidate[directory_length] = '/';
			memcpy(candidate + directory_length + 1U, file,
			       file_length + 1U);
			execve(candidate, argv, environment);

			/* Handles the reported system error. */
			if (errno == EACCES)
				saw_access_error = 1;
			else if (errno != ENOENT && errno != ENOTDIR)

				/* Reports operation failure. */
				return -1;
		}

		/* Handles the colon availability. */
		if (colon == NULL)
			break;
		at = colon + 1;
	}
	errno = saw_access_error ? EACCES : ENOENT;

	/* Reports operation failure. */
	return -1;
}

/* Supports the spawn environment path operation. */
static const char *
spawn_environment_path(
	char *const environment[])
{
	unsigned index;

	/* Handles the environment availability. */
	if (environment != NULL) {
		/* Process each remaining element. */
		for (index = 0; environment[index] != NULL; index++) {
			/* Selects the matching prefix. */
			if (strncmp(environment[index], "PATH=", 5) == 0)
				return environment[index] + 5;
		}
	}

	/* Returns the computed result. */
	return "/bin:/usr/bin";
}

/* Supports the exec search operation. */
static int
exec_search(
	const char *file,
	char *const argv[],
	char *const envp[])
{
	int function_result;
	const char *colon;
	size_t file_length;
	const char *path, *at;
	char candidate[PATH_MAX];
	int saw_access_error;
	size_t directory_length;

	saw_access_error = 0;

	/* Handles the file availability. */
	if (file == NULL || *file == '\0') {
		errno = ENOENT;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed strchr operation. */
	if (strchr(file, '/') != NULL) {
		execve(file, argv, envp);

		/* Computes the function result. */
		function_result = errno == ENOEXEC ? exec_with_shell(file, argv, envp)
					: -1;

		/* Returns the computed result. */
		return function_result;
	}

	/*
	 * Reads PATH without the environment lock: a child of vfork() shares the
	 * lock word with its parent, whose unlock would not wake it.
	 */
	path = spawn_environment_path(environ);

	/* Process each element required by the operation. */
	for (at = path;;) {
		colon = strchr(at, ':');
		directory_length =
		    colon != NULL ? (size_t)(colon - at) : strlen(at);
		file_length = strlen(file);

		/* Handles the directory length condition. */
		if (directory_length + file_length + 2U <= sizeof(candidate)) {
			/* Handles the directory length condition. */
			if (directory_length != 0) {
				memcpy(candidate, at, directory_length);
			} else {
				candidate[0] = '.';
				directory_length = 1;
			}
			candidate[directory_length] = '/';
			memcpy(candidate + directory_length + 1U, file,
			       file_length + 1U);
			execve(candidate, argv, envp);

			/* Handles the reported system error. */
			if (errno == ENOEXEC) {
				/* Obtains the exec with shell result. */
				function_result = exec_with_shell(candidate, argv, envp);

				/* Returns the computed result. */
				return function_result;
			}

			/* Handles the reported system error. */
			if (errno == EACCES)
				saw_access_error = 1;
			else if (errno != ENOENT && errno != ENOTDIR)

				/* Reports operation failure. */
				return -1;
		}

		/* Handles the colon availability. */
		if (colon == NULL)
			break;
		at = colon + 1;
	}
	errno = saw_access_error ? EACCES : ENOENT;

	/* Reports operation failure. */
	return -1;
}

/*
 * Runs a file that is not an executable image as a shell script.
 *
 * The shell's argument vector is the shell name, the script path, and the
 * operands the caller gave after its own program name.
 */
static int
exec_with_shell(
	const char *path,
	char *const argv[],
	char *const envp[])
{
	char *stack_vector[EXEC_VECTOR_STACK_ITEMS];
	char **shell_argv;
	size_t mapped_bytes;
	size_t operands;
	size_t count;
	size_t index;
	int result;

	/* Counts the operands after the program name, within the limit of one vector. */
	operands = 0;
	if (argv != NULL) {
		for (index = 1;
		     argv[index] != NULL;
		     index++) {
			if (index + 2U > KERN_EXEC_VECTOR_MAX) {
				errno = E2BIG;

				/* Reports an argument vector longer than the kernel takes. */
				return -1;
			}
			operands++;
		}
	}

	/* Takes room for the shell name, the path, the operands, and the null. */
	shell_argv = exec_vector_take(stack_vector,
				      EXEC_VECTOR_STACK_ITEMS,
				      operands + 3U,
				      &mapped_bytes);
	if (shell_argv == NULL) {
		/* Reports that no room could be had for the vector. */
		return -1;
	}

	/* Builds the shell's argument vector. */
	count = 0;
	shell_argv[count++] = (char *)"sh";
	shell_argv[count++] = (char *)(uintptr_t)path;
	for (index = 1;
	     index <= operands;
	     index++)
		shell_argv[count++] = argv[index];
	shell_argv[count] = NULL;

	/* Runs the shell; the call returns only when it fails. */
	result = execve("/bin/sh", shell_argv, envp);

	/* Gives back the room taken for the vector, keeping the error of the exec. */
	exec_vector_give(shell_argv, mapped_bytes);

	/* Reports the failure of the exec. */
	return result;
}

/*
 * Runs the program an execl-family call names, from its argument list.
 *
 * The list is counted first so the vector can be sized to it: a short list
 * is built on the stack, and a longer one in an anonymous mapping, so the
 * stack of the caller is never asked to hold a vector as large as the kernel
 * accepts.  An environment follows the list's null when the call takes one.
 */
static int
exec_varargs(
	const char *path,
	const char *first,
	va_list arguments,
	int search,
	int explicit_environment)
{
	char *stack_vector[EXEC_VECTOR_STACK_ITEMS];
	char **argv;
	char *const *envp;
	const char *argument;
	va_list counter;
	size_t mapped_bytes;
	size_t count;
	size_t index;
	int result;

	envp = environ;

	/* Counts the arguments, which end at the first null, on a copy of the list. */
	count = 0;
	argument = first;
	va_copy(counter, arguments);
	while (argument != NULL) {
		if (count >= KERN_EXEC_VECTOR_MAX) {
			va_end(counter);
			errno = E2BIG;

			/* Reports an argument list longer than the kernel takes. */
			return -1;
		}
		count++;
		argument = va_arg(counter, const char *);
	}
	va_end(counter);

	/* Takes room for the arguments and the null. */
	argv = exec_vector_take(stack_vector,
				EXEC_VECTOR_STACK_ITEMS,
				count + 1U,
				&mapped_bytes);
	if (argv == NULL) {
		/* Reports that no room could be had for the vector. */
		return -1;
	}

	/* Builds the argument vector from the list. */
	argument = first;
	for (index = 0;
	     index < count;
	     index++) {
		argv[index] = (char *)(uintptr_t)argument;
		argument = va_arg(arguments, const char *);
	}
	argv[count] = NULL;

	/* Takes the environment the call passes after the null. */
	if (explicit_environment)
		envp = va_arg(arguments, char *const *);

	/* Runs the program, searching the path when the call asks for it. */
	if (search)
		result = exec_search(path, argv, (char *const *)envp);
	else
		result = execve(path, argv, (char *const *)envp);

	/* Gives back the room taken for the vector, keeping the error of the exec. */
	exec_vector_give(argv, mapped_bytes);

	/* Reports the failure of the exec. */
	return result;
}

/*
 * Takes room for an argument vector of the given number of entries.
 *
 * A vector that fits the caller's small array uses it.  A larger one is an
 * anonymous mapping, which the caller gives back with exec_vector_give();
 * mapped_bytes is the size to give back, and zero when the small array was
 * used.  The mapping rather than the heap is used because an exec call must
 * be safe to make from a signal handler.
 */
static char **
exec_vector_take(
	char **small,
	size_t small_items,
	size_t items,
	size_t *mapped_bytes)
{
	void *block;
	size_t bytes;

	/* Uses the small array when the vector fits it. */
	*mapped_bytes = 0;
	if (items <= small_items)
		return small;

	/* Maps room for the vector. */
	bytes = items * sizeof(char *);
	block = mmap(NULL,
		     bytes,
		     PROT_READ | PROT_WRITE,
		     MAP_PRIVATE | MAP_ANON,
		     -1,
		     0);
	if (block == MAP_FAILED)
		return NULL;
	*mapped_bytes = bytes;

	/* Succeeded: the mapping holds the vector. */
	return (char **)block;
}

/*
 * Gives back the room exec_vector_take() mapped, keeping errno.
 *
 * The caller reports the error of the exec that failed, and unmapping must
 * not replace it.
 */
static void
exec_vector_give(
	char **vector,
	size_t mapped_bytes)
{
	int saved_errno;

	/* Nothing was mapped when the small array held the vector. */
	if (mapped_bytes == 0)
		return;

	/* Unmaps the room and restores the error of the failed exec. */
	saved_errno = errno;
	(void)munmap(vector, mapped_bytes);
	errno = saved_errno;
}

/* Supports the stream register operation. */
static void
stream_register(
	FILE *stream)
{
	stream_registry_acquire();
	stream->registry_next = stream_registry;
	stream_registry = stream;
	stream_registry_release();
}

/* Supports the stream registry acquire operation. */
static void
stream_registry_acquire(
	void)
{
	/* Continue while the operation condition remains true. */
	while (__atomic_exchange_n(&stream_registry_lock, 1U,
				   __ATOMIC_ACQUIRE) != 0)
		;
}

/* Supports the stream registry release operation. */
static void
stream_registry_release(
	void)
{
	__atomic_store_n(&stream_registry_lock, 0U, __ATOMIC_RELEASE);
}

/* Supports the timezone acquire operation. */
static void
timezone_acquire(
	void)
{
	/* Continue while the operation condition remains true. */
	while (__atomic_exchange_n(&timezone_lock, 1U, __ATOMIC_ACQUIRE) != 0)
		;
}

/* Supports the timezone release operation. */
static void
timezone_release(
	void)
{
	__atomic_store_n(&timezone_lock, 0U, __ATOMIC_RELEASE);
}

/* Supports the stream unregister locked operation. */
static void
stream_unregister_locked(
	FILE *stream)
{
	FILE **link;

	/* Process each element required by the operation. */
	for (link = &stream_registry; *link != NULL;
	     link = &(*link)->registry_next) {
		/* Handles the link condition. */
		if (*link == stream) {
			*link = stream->registry_next;
			stream->registry_next = NULL;

			/* Returns the computed result. */
			return;
		}
	}
}

/* Supports the stream flush locked operation. */
static int
stream_flush_locked(
	FILE *stream)
{
	size_t written;
	off_t unread;
	off_t result;

	/* Handles the stream condition. */
	if (stream->last_operation == 2 && stream->buffer_length != 0) {
		/* Handles the end-of-file condition. */
		if (stream_write_direct(stream, stream->buffer,
					stream->buffer_length,
					&written) == EOF) {
			/* Handles the written condition. */
			if (written != 0) {
				memmove(stream->buffer,
					stream->buffer + written,
					stream->buffer_length - written);
				stream->buffer_length -= written;
			}

			/* Reports that no result is available. */
			return EOF;
		}
		stream->buffer_length = 0;
	} else if (stream->last_operation == 1 &&
		   stream->buffer_length > stream->buffer_start) {
		unread = (off_t)(stream->buffer_length - stream->buffer_start);
		result = stream->cookie_seek != NULL
			? stream->cookie_seek(stream->context, -unread,
					      SEEK_CUR)
			: lseek(stream_fd(stream), -unread, SEEK_CUR);

		/*
		 * A stream that cannot seek (ESPIPE) has nowhere to give the
		 * unread bytes back to.  They stay in the buffer, so that the
		 * next read still returns them: fflush(NULL) and exit reach
		 * every stream, including a pipe that is being read.  Any other
		 * failure is an error.
		 */
		if (result < 0) {
			if (errno != ESPIPE) {
				stream->error = 1;

				/* Reports that no result is available. */
				return EOF;
			}

			/* Reports successful completion. */
			return 0;
		}
		stream->buffer_start = stream->buffer_length = 0;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the stream write direct operation. */
static int
stream_write_direct(
	FILE *stream,
	const unsigned char *buffer,
	size_t length,
	size_t *written)
{
	size_t request;
	ssize_t result;

	/* Process each remaining element. */
	*written = 0;
	while (*written < length) {
		request = length - *written;

		/* Handles the cookie write availability. */
		if (stream->cookie_write != NULL) {
			/* Handles the request condition. */
			if (request > (size_t)INT_MAX)
				request = INT_MAX;
			result = stream->cookie_write(
			    stream->context, (const char *)buffer + *written,
			    (int)request);
		} else {
			result = write(stream_fd(stream), buffer + *written,
				       request);
		}

		/* Checks the operation result. */
		if (result > 0) {
			*written += (size_t)result;
			continue;
		}

		/* Handles the reported system error. */
		if (result < 0 && errno == EINTR)
			continue;
		stream->error = 1;

		/* Reports that no result is available. */
		return EOF;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the stream fd operation. */
static int
stream_fd(
	FILE *stream)
{
	int function_result;

	/* Obtains the fileno result. */
	function_result = fileno(stream);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the stream enter operation. */
static void
stream_enter(
	FILE *stream,
	int *cancel_state)
{
	(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, cancel_state);
	flockfile(stream);
}

/* Supports the stream leave operation. */
static void
stream_leave(
	FILE *stream,
	int cancel_state)
{
	funlockfile(stream);
	(void)pthread_setcancelstate(cancel_state, NULL);
}

/* Supports the stream read direct operation. */
static ssize_t
stream_read_direct(
	FILE *stream,
	void *buffer,
	size_t length)
{
	ssize_t function_result;

	/* Handles the cookie read availability. */
	if (stream->cookie_read != NULL) {
		/* Checks the current data length. */
		if (length > (size_t)INT_MAX)
			length = INT_MAX;

		/* Computes the function result. */
		function_result = stream->cookie_read(stream->context, buffer,
					   (int)length);

		/* Returns the computed result. */
		return function_result;
	}

	/* Obtains the read result. */
	function_result = read(stream_fd(stream), buffer, length);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the stream ensure buffer operation. */
static int
stream_ensure_buffer(
	FILE *stream)
{
	/* Handles the buffer availability. */
	if (stream->buffering_mode == _IONBF || stream->buffer != NULL)
		return 0;
	stream->buffer = malloc(BUFSIZ);

	/* Handles the buffer availability. */
	if (stream->buffer == NULL) {
		stream->error = 1;
		errno = ENOMEM;

		/* Reports operation failure. */
		return -1;
	}
	stream->buffer_size = BUFSIZ;
	stream->buffer_owned = 1;

	/* Reports successful completion. */
	return 0;
}

/* Supports the floor div operation. */
static int64_t
floor_div(
	int64_t value,
	int64_t divisor)
{
	int64_t quotient;

	quotient = value / divisor;

	/* Validates the current value. */
	if (value % divisor < 0)
		quotient--;

	/* Returns the computed result. */
	return quotient;
}

/*
 * Supports the civil from days operation.
 *
 * Procedure referenced: Howard Hinnant, "chrono-Compatible Low-Level
 * Date Algorithms" (2021-09-01), civil_from_days,
 * https://howardhinnant.github.io/date_algorithms.html, donated to the
 * public domain by its author.
 * Unlike the source, it also gives the day of the year (0 for January 1),
 * as the difference of two day counts.
 */
static void
civil_from_days(
	int64_t days,
	int *year,
	unsigned *month,
	unsigned *day,
	unsigned *year_day)
{
	int64_t era, civil_year;
	unsigned day_of_era, year_of_era, day_of_year, month_prime;

	days += 719468;
	era = floor_div(days, 146097);
	day_of_era = (unsigned)(days - era * 146097);
	year_of_era = (day_of_era - day_of_era / 1460U + day_of_era / 36524U -
		       day_of_era / 146096U) /
		      365U;
	civil_year = (int64_t)year_of_era + era * 400;
	day_of_year = day_of_era - (365U * year_of_era + year_of_era / 4U -
				    year_of_era / 100U);
	month_prime = (5U * day_of_year + 2U) / 153U;
	*day = day_of_year - (153U * month_prime + 2U) / 5U + 1U;
	*month = month_prime + (month_prime < 10U ? 3U : (unsigned)-9);
	civil_year += *month <= 2U;
	*year = (int)civil_year;
	*year_day = (unsigned)(days_from_civil(civil_year, *month, *day) -
			       days_from_civil(civil_year, 1, 1));
}

/*
 * Gregorian calendar conversion, with day zero equal to 1970-01-01.
 *
 * Procedure referenced: Howard Hinnant, "chrono-Compatible Low-Level
 * Date Algorithms" (2021-09-01), days_from_civil,
 * https://howardhinnant.github.io/date_algorithms.html, donated to the
 * public domain by its author.
 */
static int64_t
days_from_civil(
	int64_t year,
	unsigned month,
	unsigned day)
{
	int64_t era;
	unsigned year_of_era, day_of_year, day_of_era;

	year -= month <= 2;
	era = floor_div(year, 400);
	year_of_era = (unsigned)(year - era * 400);
	day_of_year =
	    (153U * (month + (month > 2 ? (unsigned)-3 : 9U)) + 2U) / 5U + day -
	    1U;
	day_of_era = year_of_era * 365U + year_of_era / 4U -
		     year_of_era / 100U + day_of_year;

	/* Returns the computed result. */
	return era * 146097 + (int64_t)day_of_era - 719468;
}

/* Supports the timezone name operation. */
static const char *
timezone_name(
	const char *text,
	char *name,
	size_t capacity)
{
	size_t length;
	int quoted = *text == '<';

	length = 0;

	/* Handles the quoted condition. */
	if (quoted)
		text++;

	/* Continue while the operation condition remains true. */
	while (*text != '\0' && (quoted ? *text != '>'
					: ((*text >= 'A' && *text <= 'Z') ||
					   (*text >= 'a' && *text <= 'z')))) {
		/* Checks the current data length. */
		if (length + 1U < capacity)
			name[length++] = *text;
		text++;
	}

	/* Handles the quoted condition. */
	if (quoted && *text == '>')
		text++;

	/* Checks the current data length. */
	if (length < 3U)
		return NULL;
	name[length] = '\0';

	/* Returns the computed result. */
	return text;
}

/* Supports the timezone offset operation. */
static const char *
timezone_offset(
	const char *text,
	long *east)
{
	long sign, hours, minutes, seconds;

	sign = 1;
	hours = 0;
	minutes = 0;
	seconds = 0;

	/* Validates the current text. */
	if (*text == '+' || *text == '-') {
		/* Validates the current text. */
		if (*text++ == '-')
			sign = -1;
	}

	/* Validates the current text. */
	if (*text < '0' || *text > '9')
		return NULL;

	/* Continue while the operation condition remains true. */
	while (*text >= '0' && *text <= '9')
		hours = hours * 10 + (*text++ - '0');

	/* Validates the current text. */
	if (*text == ':') {
		text++;

		/* Validates the current text. */
		if (*text < '0' || *text > '9')
			return NULL;

		/* Continue while the operation condition remains true. */
		while (*text >= '0' && *text <= '9')
			minutes = minutes * 10 + (*text++ - '0');

		/* Validates the current text. */
		if (*text == ':') {
			text++;

			/* Validates the current text. */
			if (*text < '0' || *text > '9')
				return NULL;

			/* Continue while the operation condition remains true. */
			while (*text >= '0' && *text <= '9')
				seconds = seconds * 10 + (*text++ - '0');
		}
	}

	/* Handles the hours condition. */
	if (hours > 24 || minutes > 59 || seconds > 59)
		return NULL;
	*east = -sign * (hours * 3600 + minutes * 60 + seconds);
	/* Returns the computed result. */
	return text;
}

/* Supports the timezone rule parse operation. */
static const char *
timezone_rule_parse(
	const char *text,
	struct timezone_rule *rule)
{
	long east;

	/* Validates the current text. */
	if (*text == 'M') {
		rule->kind = TZ_RULE_MONTH;
		text++;

		/* Handles a failed timezone number operation. */
		if ((text = timezone_number(text, &rule->first)) == NULL ||
		    *text++ != '.' ||
		    (text = timezone_number(text, &rule->second)) == NULL ||
		    *text++ != '.' ||
		    (text = timezone_number(text, &rule->third)) == NULL ||
		    rule->first < 1 || rule->first > 12 || rule->second < 1 ||
		    rule->second > 5 || rule->third < 0 || rule->third > 6)

			/* Reports that no result is available. */
			return NULL;
	} else {
		rule->kind = *text == 'J' ? TZ_RULE_JULIAN : TZ_RULE_DAY;

		/* Validates the current text. */
		if (*text == 'J')
			text++;

		/* Handles a failed timezone number operation. */
		if ((text = timezone_number(text, &rule->first)) == NULL ||
		    (rule->kind == TZ_RULE_JULIAN &&
		     (rule->first < 1 || rule->first > 365)) ||
		    (rule->kind == TZ_RULE_DAY &&
		     (rule->first < 0 || rule->first > 365)))

			/* Reports that no result is available. */
			return NULL;
	}
	rule->seconds = 2 * 3600;

	/* Validates the current text. */
	if (*text == '/') {
		text++;

		/*
 * Offset parsing uses the opposite sign convention from rule
		 * times. */
		if ((text = timezone_offset(text, &east)) == NULL)
			return NULL;
		rule->seconds = (int)-east;
	}

	/* Returns the computed result. */
	return text;
}

/* Supports the timezone number operation. */
static const char *
timezone_number(
	const char *text,
	int *number)
{
	int value;

	value = 0;

	/* Validates the current text. */
	if (*text < '0' || *text > '9')
		return NULL;

	/* Continue while the operation condition remains true. */
	while (*text >= '0' && *text <= '9')
		value = value * 10 + (*text++ - '0');
	*number = value;
	/* Returns the computed result. */
	return text;
}

/* Supports the timezone is daylight operation. */
static int
timezone_is_daylight(
	const struct timezone_snapshot *snapshot,
	time_t value)
{
	struct tm standard;
	time_t local_standard;
	int year, start_yday, end_yday;
	int64_t year_start, start, end;

	local_standard = value + snapshot->east;

	/* Handles a failed gmtime r operation. */
	if (!snapshot->has_daylight ||
	    gmtime_r(&local_standard, &standard) == NULL)

		/* Reports successful completion. */
		return 0;
	year = standard.tm_year + 1900;
	year_start = days_from_civil(year, 1, 1) * 86400;
	start_yday = timezone_rule_yday(year, &snapshot->start);
	end_yday = timezone_rule_yday(year, &snapshot->end);
	start = year_start + (int64_t)start_yday * 86400 +
		snapshot->start.seconds - snapshot->east;
	end = year_start + (int64_t)end_yday * 86400 + snapshot->end.seconds -
	      snapshot->daylight_east;

	/* Returns the computed result. */
	return start < end ? value >= start && value < end
			   : value >= start || value < end;
}

/*
 * Tells the offset east of UTC, the daylight saving flag and the
 * abbreviation of the local time in force at an instant.  A zone of the
 * table is read from its changes until its rule governs, and from the rule
 * after that; the abbreviation is then a constant string.  For a zone of
 * the user's own TZ string the abbreviation is NULL, and the caller names it
 * from tzname.  The table is constant, so this takes no lock.
 */
static void
timezone_offset_at(
	const struct timezone_snapshot *snapshot,
	time_t value,
	long *east,
	int *isdst,
	const char **abbr)
{
	const struct zed_tz_zone *zone;
	const struct zed_tz_kind *kind;
	unsigned int low;
	unsigned int high;
	unsigned int middle;
	int daylight_now;

	zone = snapshot->zone;
	*abbr = NULL;

	/* Reads a zone of the table from its changes until its rule governs. */
	if (zone != NULL && (int64_t)value < (int64_t)zone->rule_from) {
		kind = &__libc_tz_kind[zone->first_kind];
		low = 0;
		high = zone->count;

		/* Counts the changes at or before the instant, by bisection. */
		while (low < high) {
			middle = low + (high - low) / 2U;
			if ((int64_t)__libc_tz_instant[zone->first + middle] <= (int64_t)value) {
				low = middle + 1U;
			} else {
				high = middle;
			}
		}

		/* The last change at or before the instant leads to the kind in force. */
		if (low > 0U)
			kind = &__libc_tz_kind[__libc_tz_change[zone->first + low - 1U]];
		*east = kind->east;
		*isdst = kind->isdst;
		*abbr = __libc_tz_text + kind->abbr;
		return;
	}

	/* Follows the rule of the zone. */
	daylight_now = timezone_is_daylight(snapshot, value);
	if (daylight_now) {
		*east = snapshot->daylight_east;
		*isdst = 1;
	} else {
		*east = snapshot->east;
		*isdst = 0;
	}

	/* A zone of the table names the kind by one of the abbreviations of its rule. */
	if (zone != NULL) {
		if (daylight_now) {
			*abbr = __libc_tz_text + zone->rule_dst;
		} else {
			*abbr = __libc_tz_text + zone->rule_std;
		}
	}
}

/*
 * Adds a kind of local time (an offset and a daylight saving flag) to a list
 * of at most five, unless the list holds it already.
 */
static void
timezone_kind_note(
	long *kind_east,
	int *kind_dst,
	int *count,
	long east,
	int isdst)
{
	int i;

	/* Looks for the kind in the list. */
	for (i = 0; i < *count; i++) {
		if (kind_east[i] == east && kind_dst[i] == isdst)
			return;
	}

	/* A kind the list does not hold yet is appended. */
	kind_east[*count] = east;
	kind_dst[*count] = isdst;
	(*count)++;
}

/*
 * Tells the instant a local time (seconds counted as if it were UTC) names.
 * Every offset the zone has near the time is tried, and an instant is a
 * candidate when the zone has that offset at it.  A local time that
 * happens twice (the clock was put back) takes the earlier instant unless
 * hint, which is tm_isdst, asks for the other.  A local time that never
 * happens (the clock was put forward) is read with the offset from before
 * the change, so that it falls after the change.  A hint that the instant
 * found does not meet is followed when the zone has a kind of local time
 * near that meets it, and ignored otherwise.
 */
static time_t
timezone_instant_of(
	const struct timezone_snapshot *snapshot,
	int64_t local,
	int hint)
{
	long kind_east[5];
	int kind_dst[5];
	int kind_count;
	time_t candidate[5];
	int candidate_dst[5];
	int candidate_count;
	time_t instant;
	time_t swap_instant;
	int swap_dst;
	long east;
	int isdst;
	const char *abbr;
	long before_east;
	int i;
	int j;

	kind_count = 0;
	candidate_count = 0;
	before_east = 0;

	/* Collects the kinds of local time in force a little before, at and after the time. */
	for (i = 0; i < 3; i++) {
		instant = (time_t)(local + (int64_t)(i - 1) * TIMEZONE_PROBE_SPAN);
		timezone_offset_at(snapshot, instant, &east, &isdst, &abbr);
		if (i == 0)
			before_east = east;
		timezone_kind_note(kind_east, kind_dst, &kind_count, east, isdst);
	}

	/* The rule of the zone adds its two kinds, which may be far from the time. */
	if (snapshot->has_daylight) {
		timezone_kind_note(kind_east, kind_dst, &kind_count, snapshot->east, 0);
		timezone_kind_note(kind_east, kind_dst, &kind_count, snapshot->daylight_east, 1);
	}

	/* Keeps each instant at which the zone has the offset it was computed with. */
	for (i = 0; i < kind_count; i++) {
		instant = (time_t)(local - kind_east[i]);
		timezone_offset_at(snapshot, instant, &east, &isdst, &abbr);
		if (east != kind_east[i])
			continue;

		/* An instant already kept (two kinds of one offset) is kept once. */
		for (j = 0; j < candidate_count; j++) {
			if (candidate[j] == instant)
				break;
		}
		if (j < candidate_count)
			continue;
		candidate[candidate_count] = instant;
		candidate_dst[candidate_count] = isdst;
		candidate_count++;
	}

	/* A local time the clock skipped is read with the offset from before the change. */
	if (candidate_count == 0)
		return (time_t)(local - before_east);

	/* Puts the candidates in time order. */
	for (i = 1; i < candidate_count; i++) {
		for (j = i; j > 0 && candidate[j - 1] > candidate[j]; j--) {
			swap_instant = candidate[j];
			candidate[j] = candidate[j - 1];
			candidate[j - 1] = swap_instant;
			swap_dst = candidate_dst[j];
			candidate_dst[j] = candidate_dst[j - 1];
			candidate_dst[j - 1] = swap_dst;
		}
	}

	/* Without a hint, or when the earliest instant meets it, that one is the answer. */
	if (hint < 0 || (candidate_dst[0] != 0) == (hint != 0))
		return candidate[0];

	/* A later instant of the time that meets the hint is preferred. */
	for (i = 1; i < candidate_count; i++) {
		if ((candidate_dst[i] != 0) == (hint != 0))
			return candidate[i];
	}

	/* No instant meets the hint: a kind of local time near that does is used instead. */
	for (i = 0; i < kind_count; i++) {
		if ((kind_dst[i] != 0) == (hint != 0))
			return (time_t)(local - kind_east[i]);
	}

	/* The zone has no such kind: the hint is ignored. */
	return candidate[0];
}

/* Supports the timezone rule yday operation. */
static int
timezone_rule_yday(
	int year,
	const struct timezone_rule *rule)
{
	int function_result;
	int next_month;
	int next_year;
	int month_days;
	int64_t first;
	int weekday;
	int day;

	/* Handles the rule condition. */
	if (rule->kind == TZ_RULE_DAY)
		return rule->first;

	/* Handles the rule condition. */
	if (rule->kind == TZ_RULE_JULIAN) {
		/* Computes the function result. */
		function_result = rule->first - 1 +
		       (calendar_leap_year(year) && rule->first >= 60);

		/* Returns the computed result. */
		return function_result;
	}

	first = days_from_civil(year, (unsigned)rule->first, 1);
	weekday = (int)((first + 4) % 7);

	/* Handles the weekday condition. */
	if (weekday < 0)
		weekday += 7;
	day = 1 + (rule->third - weekday + 7) % 7 +
	      7 * (rule->second - 1);

	/* Handles the rule condition. */
	if (rule->second == 5) {
		next_month = rule->first == 12 ? 1 : rule->first + 1;
		next_year = rule->first == 12 ? year + 1 : year;
		month_days = (int)(days_from_civil(next_year,
		  (unsigned)next_month, 1) -
	  first);

		/* The fifth is the last, which is the fourth when the month has no fifth. */
		while (day > month_days)
			day -= 7;
	}

	/* Computes the function result. */
	function_result = (int)(first - days_from_civil(year, 1, 1)) + day - 1;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the calendar leap year operation. */
static int
calendar_leap_year(
	int year)
{
	/* Returns the computed result. */
	return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

/* Supports the strftime append operation. */
static int
strftime_append(
	char **output,
	size_t *remaining,
	const char *text)
{
	size_t length;

	length = strlen(text);

	/* Checks the current data length. */
	if (length >= *remaining)
		return -1;
	memcpy(*output, text, length);
	*output += length;
	*remaining -= length;
	/* Reports successful completion. */
	return 0;
}

/* Supports the strftime number operation. */
static int
strftime_number(
	char **output,
	size_t *remaining,
	int value,
	int width,
	char padding)
{
	int function_result;
	char buffer[32];
	int length;

	length = snprintf(buffer, sizeof(buffer),
			      padding == '0' ? "%0*d" : "%*d", width, value);

	/* Computes the function result. */
	function_result = length < 0 ? -1 : strftime_append(output, remaining, buffer);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the iso week operation. */
static void
iso_week(
	const struct tm *value,
	int *year,
	int *week)
{
	int iso_weekday = value->tm_wday == 0 ? 7 : value->tm_wday;

	*year = value->tm_year + 1900;

	/* Week 1 has the first Thursday of the year; tm_yday counts from 0. */
	*week = (value->tm_yday + 11 - iso_weekday) / 7;

	/* The days at either end may be in a week of the year beside it. */
	if (*week < 1) {
		(*year)--;
		*week = iso_weeks_in_year(*year);
	} else if (*week > iso_weeks_in_year(*year)) {
		(*year)++;
		*week = 1;
	}
}

/* Supports the iso weeks in year operation. */
static int
iso_weeks_in_year(
	int year)
{
	int function_result;
	int64_t first_day;
	int weekday;

	first_day = days_from_civil(year, 1, 1);
	weekday = (int)((first_day + 4) % 7);

	/* Handles the weekday condition. */
	if (weekday < 0)
		weekday += 7;

	/* Computes the function result. */
	function_result = weekday == 4 || (weekday == 3 && calendar_leap_year(year)) ? 53
									  : 52;

	/* Returns the computed result. */
	return function_result;
}

/*
 * Grows the user heap at the end of the break.
 *
 * The break may have been moved by someone else, and then the memory taken is
 * not at the heap's end: it goes back, so that nothing is left committed that
 * the heap does not use.
 */
static size_t
user_heap_grow(
	void *context,
	void *end,
	size_t minimum)
{
	size_t amount;
	void *old;
	int saved_errno;

	(void)context;
	saved_errno = errno;

	/* Refuses a request whose rounding would overflow. */
	if (minimum > SIZE_MAX - 65535U)
		return 0;
	amount = (minimum + 65535U) & ~(size_t)65535U;

	/* Refuses an amount a break cannot move by. */
	if (amount > (size_t)INTPTR_MAX)
		return 0;

	/* Moves the break up. */
	old = sbrk((intptr_t)amount);
	if (old == (void *)-1) {
		errno = saved_errno;
		return 0;
	}

	/* Gives back what was taken when it is not where the heap's end is. */
	if (old != end) {
		(void)sbrk(-(intptr_t)amount);
		errno = saved_errno;
		return 0;
	}

	/* The heap grew by the amount. */
	errno = saved_errno;
	return amount;
}

/*
 * Takes new read-write memory of a size for the user heap, anywhere.
 *
 * The system commits all of it now, so a size the system cannot back fails
 * here.  errno is left as it was found, because the heap may go on to succeed.
 */
static size_t
user_heap_map(
	void *context,
	size_t minimum,
	void **start)
{
	size_t page;
	size_t length;
	void *address;
	int saved_errno;

	(void)context;
	saved_errno = errno;

	/* Rounds the size up to whole pages, refusing a size that overflows. */
	page = (size_t)getpagesize();
	if (minimum > SIZE_MAX - (page - 1U))
		return 0;
	length = (minimum + page - 1U) & ~(page - 1U);

	/* Takes the memory. */
	address = mmap(NULL, length, PROT_READ | PROT_WRITE,
		       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (address == MAP_FAILED) {
		errno = saved_errno;
		return 0;
	}

	/* The memory is the heap's. */
	*start = address;
	errno = saved_errno;
	return length;
}

/*
 * Takes new read-write memory exactly at an address for the user heap, when
 * nothing is mapped there.
 *
 * A system that does not know the no-replace flag may take the address as a
 * hint and give other memory; that is given back and refused.
 */
static size_t
user_heap_map_at(
	void *context,
	void *address,
	size_t minimum)
{
	size_t page;
	size_t length;
	void *result;
	int saved_errno;

	(void)context;
	saved_errno = errno;

	/* Rounds the size up to whole pages, refusing a size that overflows. */
	page = (size_t)getpagesize();
	if (minimum > SIZE_MAX - (page - 1U))
		return 0;
	length = (minimum + page - 1U) & ~(page - 1U);

	/* Takes the memory at the address only. */
	result = mmap(address, length, PROT_READ | PROT_WRITE,
		      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (result == MAP_FAILED) {
		errno = saved_errno;
		return 0;
	}

	/* Refuses memory that is somewhere else. */
	if (result != address) {
		(void)munmap(result, length);
		errno = saved_errno;
		return 0;
	}

	/* The memory is the heap's. */
	errno = saved_errno;
	return length;
}

/* Gives memory the user heap took back to the system.  It reports 0 when it is gone. */
static int
user_heap_unmap(
	void *context,
	void *address,
	size_t size)
{
	int error;
	int saved_errno;

	(void)context;
	saved_errno = errno;

	/* Unmaps the range. */
	error = munmap(address, size);
	errno = saved_errno;
	if (error != 0)
		return 1;
	return 0;
}

/*
 * Gives the end of the break back to the system.  It reports the amount, or 0
 * when the break did not move.
 */
static size_t
user_heap_shrink(
	void *context,
	void *end,
	size_t amount)
{
	void *current;
	void *old;
	int saved_errno;

	(void)context;
	saved_errno = errno;

	/* Refuses when the break is not at the heap's end, or the amount is not one it can move by. */
	current = sbrk(0);
	if (current != end) {
		errno = saved_errno;
		return 0;
	}
	if (amount > (size_t)INTPTR_MAX) {
		errno = saved_errno;
		return 0;
	}

	/* Moves the break down. */
	old = sbrk(-(intptr_t)amount);
	if (old == (void *)-1) {
		errno = saved_errno;
		return 0;
	}

	/* The end of the break is lower by the amount. */
	errno = saved_errno;
	return amount;
}

/* Writes the kernel's mount list in mtab form to an unlinked file. */
static int
mount_table_write(
	int *result)
{
	static unsigned sequence;
	struct kern_mount_query *query;
	const struct kern_mount_info *entry;
	char name[64];
	char line[KERN_MOUNT_INFO_PATH_MAX * 2U + 64U];
	size_t length;
	unsigned index;
	int system_fd;
	int fd;
	int error;
	off_t position;

	/* Asks the kernel for every mounted file system. */
	query = calloc(1, sizeof(*query) + KERN_MOUNT_INFO_MAX * sizeof(query->entries[0]));
	if (query == NULL)
		return ENOMEM;
	query->version = KERN_MOUNT_INFO_VERSION;
	query->struct_size = sizeof(*query);
	query->capacity = KERN_MOUNT_INFO_MAX;
	system_fd = open("/dev/system", O_RDONLY | O_CLOEXEC);
	if (system_fd < 0) {
		error = errno;
		free(query);
		return error;
	}

	/* The query fills in the entries and their count. */
	error = ioctl(system_fd, KERN_SYSTEM_GET_MOUNTS, query);
	if (error != 0)
		error = errno;
	(void)close(system_fd);
	if (error != 0) {
		free(query);
		return error;
	}

	/* Makes a private file that no name refers to. */
	(void)snprintf(name, sizeof(name), "/tmp/.mtab.%ld.%u", (long)getpid(),
		       __atomic_add_fetch(&sequence, 1U, __ATOMIC_RELAXED));
	fd = open(name, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0) {
		error = errno;
		free(query);
		return error;
	}

	/* The name goes away at once; the descriptor keeps the file. */
	(void)unlink(name);

	/* Writes one mtab line per mounted file system. */
	for (index = 0; index < query->count; index++) {
		entry = &query->entries[index];
		length = mount_table_line(entry, line, sizeof(line));
		error = write_all_bytes(fd, line, length);
		if (error != 0) {
			(void)close(fd);
			free(query);
			return error;
		}
	}

	/* The list is on the file now. */
	free(query);

	/* Leaves the file positioned at its start for the reader. */
	position = lseek(fd, 0, SEEK_SET);
	if (position != 0) {
		error = errno;
		(void)close(fd);
		return error;
	}

	/* Succeeded: the caller owns the descriptor. */
	*result = fd;
	return 0;
}

/* Formats one kernel mount record as an mtab line. */
static size_t
mount_table_line(
	const struct kern_mount_info *entry,
	char *line,
	size_t size)
{
	size_t length;
	int bind;

	/* A device mount names its device; a pseudo file system its type. */
	bind = (entry->kind & KERN_MOUNT_INFO_BIND) != 0;
	length = 0;
	if (entry->device != 0 && !bind)
		length = mount_table_append(line, size, length, "/dev/", 0);
	if (entry->source[0] != '\0')
		length = mount_table_append(line, size, length, entry->source, 1);
	else
		length = mount_table_append(line, size, length, entry->type, 1);

	/* The mount point and the file system type. */
	length = mount_table_append(line, size, length, " ", 0);
	length = mount_table_append(line, size, length, entry->target, 1);
	length = mount_table_append(line, size, length, " ", 0);
	length = mount_table_append(line, size, length, entry->type, 1);

	/* The options that the flags say. */
	length = mount_table_append(line, size, length, " ", 0);
	if ((entry->flags & MNT_RDONLY) != 0)
		length = mount_table_append(line, size, length, "ro", 0);
	else
		length = mount_table_append(line, size, length, "rw", 0);
	if ((entry->flags & MNT_NOSUID) != 0)
		length = mount_table_append(line, size, length, ",nosuid", 0);
	if (bind)
		length = mount_table_append(line, size, length, ",bind", 0);

	/* No dump frequency and no fsck pass, then the end of the line. */
	length = mount_table_append(line, size, length, " 0 0\n", 0);

	/* Reports the length of the line. */
	return length;
}

/* Appends a word to an mtab line, escaping the characters that split it. */
static size_t
mount_table_append(
	char *line,
	size_t size,
	size_t length,
	const char *word,
	int escape)
{
	static const char octal[] = "01234567";
	unsigned char c;
	int separator;

	/* Copies each character, spelling a blank or backslash in octal. */
	for (; *word != '\0'; word++) {
		c = (unsigned char)*word;

		/* A separator inside a name becomes \ooo as in glibc's mtab. */
		separator = 0;
		if (c == ' ' || c == '\t' || c == '\n' || c == '\\')
			separator = 1;
		if (escape && separator) {
			if (length + 4U >= size)
				break;
			line[length++] = '\\';
			line[length++] = octal[(c >> 6) & 7U];
			line[length++] = octal[(c >> 3) & 7U];
			line[length++] = octal[c & 7U];
			continue;
		}

		/* Anything else, and the line's own separators, is copied as it is. */
		if (length + 1U >= size)
			break;
		line[length++] = (char)c;
	}

	/* Terminates the line so far. */
	line[length] = '\0';

	/* Reports the new length. */
	return length;
}

/* Undoes the \ooo escapes of an mtab word in place. */
static void
mount_table_unescape(
	char *word)
{
	char *in;
	char *out;
	int value;
	int digit;
	int index;

	/* Copies the word onto itself, shortening each escape. */
	in = word;
	out = word;
	while (*in != '\0') {
		/* A backslash and three octal digits stand for one byte. */
		if (*in == '\\') {
			value = 0;
			for (index = 1; index <= 3; index++) {
				digit = in[index];
				if (digit < '0' || digit > '7')
					break;
				value = value * 8 + (digit - '0');
			}

			/* Three digits complete an escape. */
			if (index == 4) {
				*out++ = (char)value;
				in += 4;
				continue;
			}
		}

		/* Anything else is copied as it is. */
		*out++ = *in++;
	}

	/* Terminates the shortened word. */
	*out = '\0';
}

/* Writes a whole buffer to a descriptor, retrying short writes. */
static int
write_all_bytes(
	int fd,
	const char *buffer,
	size_t length)
{
	ssize_t written;

	/* Writes until the buffer is out. */
	while (length != 0) {
		written = write(fd, buffer, length);
		if (written < 0) {
			/* A signal only interrupts; anything else is the error. */
			if (errno == EINTR)
				continue;
			return errno;
		}

		/* Moves past what was written. */
		buffer += written;
		length -= (size_t)written;
	}

	/* Succeeded: everything is on the file. */
	return 0;
}

/* Reports the owner of a file's signals with its kind spelled out. */
static int
fcntl_get_owner_ex(
	int fd,
	struct f_owner_ex *owner)
{
	intptr_t status;
	int signal_owner;

	/* Refuses a missing owner record before asking the kernel. */
	if (owner == NULL) {
		errno = EFAULT;
		return -1;
	}

	/* Reads the owner, a process identifier or a negated process group identifier. */
	signal_owner = 0;
	status = call(KERN_SYS_fcntl, (uintptr_t)fd, F_GETOWN, (uintptr_t)&signal_owner, 0, 0, 0);
	if (status != 0)
		return -1;

	/* A negative owner is a process group; zero and a positive owner are a process. */
	if (signal_owner < 0) {
		owner->type = F_OWNER_PGRP;
		owner->pid = (pid_t)-signal_owner;
	} else {
		owner->type = F_OWNER_PID;
		owner->pid = (pid_t)signal_owner;
	}

	/* Succeeded: the record names the owner. */
	return 0;
}

/* Makes the process or process group a record names the owner of a file's signals. */
static int
fcntl_set_owner_ex(
	int fd,
	const struct f_owner_ex *owner)
{
	intptr_t status;
	int signal_owner;

	/* Refuses a missing owner record before asking the kernel. */
	if (owner == NULL) {
		errno = EFAULT;
		return -1;
	}

	/* A negative identifier names neither a process nor a process group. */
	if (owner->pid < 0) {
		errno = EINVAL;
		return -1;
	}

	/* Turns the kind and the identifier into the kernel's signed owner. */
	if (owner->type == F_OWNER_PID) {
		signal_owner = (int)owner->pid;
	} else if (owner->type == F_OWNER_PGRP) {
		signal_owner = -(int)owner->pid;
	} else {
		errno = EINVAL;
		return -1;
	}

	/* Hands the owner to the kernel, which checks that it is in the caller's session. */
	status = call(KERN_SYS_fcntl, (uintptr_t)fd, F_SETOWN, (uintptr_t)(intptr_t)signal_owner, 0, 0, 0);
	if (status != 0)
		return -1;

	/* Succeeded: the file's signals now go to that owner. */
	return 0;
}
