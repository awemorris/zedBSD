/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the C++ runtime of tests/rtld-throw-host-test.sh takes from a C library.
 *
 * LLVM's libunwind and libc++abi are linked with this file to one library,
 * which the loader under test loads.  The host's C library cannot serve them:
 * it knows nothing of the thread pointer the loader sets.  Only what throwing
 * and catching an exception needs works; the rest, which only reports a
 * failure, ends the process with the status 134.
 *
 * throw_iterate is the dl_iterate_phdr() of the loader under test, set before
 * the first exception.
 */

/* The host's system calls. */
#define HOST_SYS_WRITE		1
#define HOST_SYS_SCHED_YIELD	24
#define HOST_SYS_EXIT_GROUP	231

/* The blocks that hold the exceptions: more than are ever alive at once. */
#define THROW_BLOCKS		32
#define THROW_BLOCK_SIZE	1024UL

/* The state of a lock that a writer holds; a reader adds one. */
#define THROW_WRITER		0x40000000

int (*throw_iterate)(int (*callback)(void *, unsigned long, void *), void *argument);

/* The libraries' sources read the stream, but only hand it on. */
void *stderr;

/* The exceptions thrown and those that reached their handler, of all threads. */
unsigned throw_thrown;
unsigned throw_caught;

static unsigned char throw_blocks[THROW_BLOCKS][THROW_BLOCK_SIZE] __attribute__((aligned(64)));
static unsigned throw_block_used[THROW_BLOCKS];

void throw_count_thrown(void);
void throw_count_caught(void);
int dl_iterate_phdr(int (*callback)(void *, unsigned long, void *), void *argument);
void *malloc(unsigned long size);
void *calloc(unsigned long count, unsigned long size);
void *aligned_alloc(unsigned long alignment, unsigned long size);
void free(void *pointer);
void _ZdlPvm(void *pointer, unsigned long size);
void *memcpy(void *to, const void *from, unsigned long size);
void *memset(void *to, int value, unsigned long size);
int strcmp(const char *left, const char *right);
int pthread_rwlock_rdlock(int *lock);
int pthread_rwlock_wrlock(int *lock);
int pthread_rwlock_unlock(int *lock);
int pthread_mutex_lock(int *lock);
int pthread_mutex_unlock(int *lock);
void *dlsym(void *handle, const char *name);
int dladdr(const void *address, void *information);
char *__cxa_demangle(const char *name, char *buffer, unsigned long *size, int *status);
int fprintf(void *stream, const char *format, ...);
int vfprintf(void *stream, const char *format, void *arguments);
int snprintf(char *buffer, unsigned long size, const char *format, ...);
int fputc(int character, void *stream);
unsigned long fwrite(const void *data, unsigned long size, unsigned long count, void *stream);
int fflush(void *stream);
void abort(void);
static long throw_call(long number, long a0, long a1, long a2);

/* Counts an exception about to be thrown. */
void
throw_count_thrown(
	void)
{
	__atomic_fetch_add(&throw_thrown, 1U, __ATOMIC_SEQ_CST);
}

/* Counts an exception that reached its handler. */
void
throw_count_caught(
	void)
{
	__atomic_fetch_add(&throw_caught, 1U, __ATOMIC_SEQ_CST);
}

/* Hands the unwinder's question to the loader under test. */
int
dl_iterate_phdr(
	int (*callback)(void *, unsigned long, void *),
	void *argument)
{
	int answer;

	answer = throw_iterate(callback, argument);

	/* What the last callback returned. */
	return answer;
}

/* Takes a free block for an exception, or NULL without one. */
void *
malloc(
	unsigned long size)
{
	unsigned used;
	int i;

	/* No exception of the test is as large as a block. */
	if (size > THROW_BLOCK_SIZE)
		return 0;

	/* The first block whose mark this thread sets. */
	for (i = 0; i < THROW_BLOCKS; i++) {
		used = __atomic_exchange_n(&throw_block_used[i], 1U, __ATOMIC_ACQ_REL);
		if (used == 0)
			return throw_blocks[i];
	}

	/* All are in use. */
	return 0;
}

/* The same, zeroed. */
void *
calloc(
	unsigned long count,
	unsigned long size)
{
	void *block;

	block = malloc(count * size);
	if (block != 0)
		memset(block, 0, count * size);

	/* NULL when no block was free. */
	return block;
}

/* The same: every block has the alignment of the largest request. */
void *
aligned_alloc(
	unsigned long alignment,
	unsigned long size)
{
	void *block;

	(void)alignment;
	block = malloc(size);

	/* NULL when no block was free. */
	return block;
}

/* Gives a block back. */
void
free(
	void *pointer)
{
	unsigned long index;

	/* NULL is no block. */
	if (pointer == 0)
		return;

	index = (unsigned long)((unsigned char *)pointer - throw_blocks[0]) / THROW_BLOCK_SIZE;
	__atomic_store_n(&throw_block_used[index], 0U, __ATOMIC_RELEASE);
}

/* The sized delete of C++. */
void
_ZdlPvm(
	void *pointer,
	unsigned long size)
{
	(void)size;
	free(pointer);
}

/* Copies bytes. */
void *
memcpy(
	void *to,
	const void *from,
	unsigned long size)
{
	const unsigned char *source;
	unsigned char *target;
	unsigned long i;

	source = from;
	target = to;
	for (i = 0; i < size; i++)
		target[i] = source[i];

	/* Where the bytes are now. */
	return to;
}

/* Sets bytes. */
void *
memset(
	void *to,
	int value,
	unsigned long size)
{
	unsigned char *target;
	unsigned long i;

	target = to;
	for (i = 0; i < size; i++)
		target[i] = (unsigned char)value;

	/* Where the bytes are. */
	return to;
}

/* Compares two names, as the match of an exception's type does. */
int
strcmp(
	const char *left,
	const char *right)
{
	/* The first character in which they differ, or the end of both. */
	while (*left != '\0' && *left == *right) {
		left++;
		right++;
	}

	/* Negative, zero or positive as the left one is before, equal or after. */
	return (int)(unsigned char)*left - (int)(unsigned char)*right;
}

/* Takes a lock that others may read with. */
int
pthread_rwlock_rdlock(
	int *lock)
{
	int before;

	/* Takes the count back and lets another run while a writer has it. */
	for (;;) {
		before = __atomic_fetch_add(lock, 1, __ATOMIC_ACQUIRE);
		if (before < THROW_WRITER)
			break;
		__atomic_fetch_sub(lock, 1, __ATOMIC_RELAXED);
		(void)throw_call(HOST_SYS_SCHED_YIELD, 0, 0, 0);
	}

	/* Succeeded: no writer has it. */
	return 0;
}

/* Takes a lock alone. */
int
pthread_rwlock_wrlock(
	int *lock)
{
	int free_lock;
	int taken;

	/* Lets another run while anyone has it. */
	for (;;) {
		free_lock = 0;
		taken = __atomic_compare_exchange_n(lock, &free_lock, THROW_WRITER, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
		if (taken)
			break;
		(void)throw_call(HOST_SYS_SCHED_YIELD, 0, 0, 0);
	}

	/* Succeeded: nobody else has it. */
	return 0;
}

/* Releases a lock, whichever way it was taken. */
int
pthread_rwlock_unlock(
	int *lock)
{
	int value;

	/* The writer is alone, whatever readers try meanwhile. */
	value = __atomic_load_n(lock, __ATOMIC_RELAXED);
	if (value >= THROW_WRITER)
		__atomic_fetch_sub(lock, THROW_WRITER, __ATOMIC_RELEASE);
	else
		__atomic_fetch_sub(lock, 1, __ATOMIC_RELEASE);

	/* Succeeded: another may take it. */
	return 0;
}

/* A mutex is a lock nobody reads with. */
int
pthread_mutex_lock(
	int *lock)
{
	int error;

	error = pthread_rwlock_wrlock(lock);

	/* Always 0. */
	return error;
}

/* Releases a mutex. */
int
pthread_mutex_unlock(
	int *lock)
{
	int error;

	error = pthread_rwlock_unlock(lock);

	/* Always 0. */
	return error;
}

/*
 * Finds nothing: on a glibc host the unwinder asks for _dl_find_object(), and
 * without one it uses dl_iterate_phdr(), as on a system that has none.
 */
void *
dlsym(
	void *handle,
	const char *name)
{
	(void)handle;
	(void)name;

	/* No such function. */
	return 0;
}

/* Names no function: only a report of a failure would show it. */
int
dladdr(
	const void *address,
	void *information)
{
	(void)address;
	(void)information;

	/* No object. */
	return 0;
}

/* Leaves a name as it is. */
char *
__cxa_demangle(
	const char *name,
	char *buffer,
	unsigned long *size,
	int *status)
{
	(void)name;
	(void)buffer;
	(void)size;

	/* The name is not one of C++, which the callers allow for. */
	if (status != 0)
		*status = -2;
	return 0;
}

/* The start of a report: nothing else is printed by the libraries. */
int
fprintf(
	void *stream,
	const char *format,
	...)
{
	(void)stream;
	(void)format;
	abort();

	/* Not reached. */
	return 0;
}

/* The same. */
int
vfprintf(
	void *stream,
	const char *format,
	void *arguments)
{
	(void)stream;
	(void)format;
	(void)arguments;
	abort();

	/* Not reached. */
	return 0;
}

/* The same. */
int
snprintf(
	char *buffer,
	unsigned long size,
	const char *format,
	...)
{
	(void)buffer;
	(void)size;
	(void)format;
	abort();

	/* Not reached. */
	return 0;
}

/* The same. */
int
fputc(
	int character,
	void *stream)
{
	(void)character;
	(void)stream;
	abort();

	/* Not reached. */
	return 0;
}

/* The same. */
unsigned long
fwrite(
	const void *data,
	unsigned long size,
	unsigned long count,
	void *stream)
{
	(void)data;
	(void)size;
	(void)count;
	(void)stream;
	abort();

	/* Not reached. */
	return 0;
}

/* The same. */
int
fflush(
	void *stream)
{
	(void)stream;
	abort();

	/* Not reached. */
	return 0;
}

/*
 * Ends the process: an exception found no handler, or the runtime found itself
 * broken.
 */
void
abort(
	void)
{
	static const char message[] = "terminated";

	(void)throw_call(HOST_SYS_WRITE, 1, (long)message, (long)sizeof(message) - 1);
	for (;;)
		(void)throw_call(HOST_SYS_EXIT_GROUP, 134, 0, 0);
}

/* Makes one system call of the host's kernel. */
static long
throw_call(
	long number,
	long a0,
	long a1,
	long a2)
{
	long answer;

	__asm__ volatile("syscall"
	    : "=a"(answer)
	    : "a"(number), "D"(a0), "S"(a1), "d"(a2)
	    : "rcx", "r11", "memory");

	/* A failure is the negated error number. */
	return answer;
}
