/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The self-contained i386 HAL C runtime implementation.
 *
 * The HAL owns no heap.  Its allocator is supplied by the kernel, console
 * output is supplied by the BSP, and formatted output implements only the
 * conversions used within the HAL.
 */

#include <hal/hal.h>

#include "../fatal-guard.h"
#include "asm.h"
#include "atomic-guard.h"
#include "bsp.h"
#include "i386.h"
#include "smp.h"

static struct hal_fatal_guard fatal_guard;
static void *(*allocator_alloc)(size_t size);
static void (*allocator_free)(void *p);

static void put_unsigned(uint64_t value, unsigned base, int upper, int width, int zero);

/*
 * Counts bytes in a terminated string.
 */
int
hal_strlen(
	const char *s)
{
	int n;

	/* Scans through the first terminating byte. */
	n = 0;
	while (s[n] != '\0')
		n++;

	/* Returns the number of non-terminating bytes. */
	return n;
}

/*
 * Fills a byte-oriented memory range.
 *
 * The range is stored four bytes a string step and its last bytes one at a
 * time: on a 386 without a cache, a string store costs a fraction of a
 * loop of separate stores, and page tables are cleared a page at a time.
 */
void *
hal_memset(
	void *s,
	int c,
	size_t n)
{
	uint32_t pattern;
	size_t words;
	size_t bytes;
	void *p;

	/* Repeats the byte value across a 32-bit word. */
	pattern = (uint8_t)c;
	pattern |= pattern << 8;
	pattern |= pattern << 16;

	/* Stores the whole words, then the bytes left over. */
	p = s;
	words = n / 4U;
	bytes = n % 4U;
	__asm__ volatile("cld\n\trep stosl"
			 : "+D"(p), "+c"(words)
			 : "a"(pattern)
			 : "memory");
	__asm__ volatile("rep stosb"
			 : "+D"(p), "+c"(bytes)
			 : "a"(pattern)
			 : "memory");

	/* Returns the original destination pointer. */
	return s;
}

/*
 * Fills a 16-bit memory range.
 */
void *
hal_memset16(
	uint16_t *s,
	uint16_t c,
	size_t n)
{
	uint16_t *p;

	/* Fills every requested 16-bit element with one string store. */
	p = s;
	__asm__ volatile("cld\n\trep stosw"
			 : "+D"(p), "+c"(n)
			 : "a"(c)
			 : "memory");

	/* Returns the original destination pointer. */
	return s;
}

/*
 * Fills a 32-bit memory range.
 */
void *
hal_memset32(
	uint32_t *s,
	uint32_t c,
	size_t n)
{
	uint32_t *p;

	/* Fills every requested 32-bit element with one string store. */
	p = s;
	__asm__ volatile("cld\n\trep stosl"
			 : "+D"(p), "+c"(n)
			 : "a"(c)
			 : "memory");

	/* Returns the original destination pointer. */
	return s;
}

/*
 * Copies a non-overlapping byte range.
 *
 * The range is moved four bytes a string step and its last bytes one at a
 * time, for the same reason as hal_memset().
 */
void *
hal_memcpy(
	void *dest,
	const void *src,
	size_t n)
{
	void *destination;
	const void *source;
	size_t words;
	size_t bytes;

	/* Moves the whole words, then the bytes left over, in increasing address order. */
	destination = dest;
	source = src;
	words = n / 4U;
	bytes = n % 4U;
	__asm__ volatile("cld\n\trep movsl"
			 : "+D"(destination), "+S"(source), "+c"(words)
			 :
			 : "memory");
	__asm__ volatile("rep movsb"
			 : "+D"(destination), "+S"(source), "+c"(bytes)
			 :
			 : "memory");

	/* Returns the original destination pointer. */
	return dest;
}

/*
 * Installs the kernel allocator used by the HAL.
 */
void
hal_set_allocator(
	void *(*alloc)(size_t size),
	void (*free_fn)(void *p))
{
	/* Requires one complete allocator installation exactly once. */
	if (alloc == NULL || free_fn == NULL || allocator_alloc != NULL ||
	    allocator_free != NULL) {
		HAL_FATAL("hal_set_allocator must be called exactly once");
	}

	/* Publishes both allocator callbacks as one interface. */
	allocator_alloc = alloc;
	allocator_free = free_fn;
}

/*
 * Allocates memory through the kernel allocator.
 */
void *
hal_malloc(
	size_t size)
{
	void *memory;

	/* Rejects allocation before the kernel installs its allocator. */
	if (allocator_alloc == NULL)
		HAL_FATAL("hal_malloc before hal_set_allocator");

	/* Allocates the requested storage through the installed callback. */
	memory = allocator_alloc(size);

	/* Returns the allocator result unchanged. */
	return memory;
}

/*
 * Releases memory through the kernel allocator.
 */
void
hal_free(
	void *ptr)
{
	/* Rejects release before the kernel installs its allocator. */
	if (allocator_free == NULL)
		HAL_FATAL("hal_free before hal_set_allocator");

	/* Releases the caller-owned storage through the installed callback. */
	allocator_free(ptr);
}

/*
 * Halts the current CPU until its next interrupt.
 */
void
hal_halt(
	void)
{
	/* Executes one processor halt instruction. */
	asm_hlt();
}

/*
 * Writes one character to the HAL console.
 */
int
hal_putchar(
	int c)
{
	/* Writes the character through the board console. */
	hal_putc(c);

	/* Returns the written character. */
	return c;
}

/*
 * Writes one terminated string through the early console.
 */
static void
cons_puts(
	const char *string)
{
	/* Ignores a missing input string. */
	if (string == NULL)
		return;

	/* Emits every byte in order. */
	while (*string != '\0')
		hal_putc((unsigned char)*string++);
}

/*
 * Writes one terminated string to the HAL console.
 */
int
hal_puts(
	const char *s)
{
	/* Writes the complete string through the board console. */
	cons_puts(s);

	/* Reports a successful write. */
	return 0;
}

/*
 * Writes a restricted formatted string to the HAL console.
 */
int
hal_printf(
	const char *format,
	...)
{
	__builtin_va_list ap;
	const char *p;
	const char *string;
	uint64_t magnitude;
	int64_t value;
	int longs;
	int width;
	int zero;

	/* Traverses the format string and consumes arguments in format order. */
	__builtin_va_start(ap, format);
	for (p = format; *p != '\0'; p++) {
		/* Emits ordinary characters without parsing a conversion. */
		if (*p != '%') {
			hal_putc(*p);
			continue;
		}

		/* Parses the supported zero-fill flag and decimal field width. */
		longs = 0;
		zero = 0;
		width = 0;
		p++;

		/* Consumes the supported zero-fill flag. */
		if (*p == '0') {
			zero = 1;
			p++;
		}

		/* Accumulates every decimal width digit. */
		while (*p >= '0' && *p <= '9') {
			width = width * 10 + (*p - '0');
			p++;
		}

		/* Counts the optional l and ll length modifiers. */
		while (*p == 'l' && longs < 2) {
			longs++;
			p++;
		}

		/* Emits the selected restricted conversion. */
		switch (*p) {
		case 'c':
			hal_putc(__builtin_va_arg(ap, int));
			break;
		case 's':
			string = __builtin_va_arg(ap, const char *);

			/* Emits the supplied string or its null-pointer marker. */
			if (string != NULL) {
				cons_puts(string);
			} else {
				cons_puts("(null)");
			}
			break;
		case 'd':
			/* Consumes the argument at its promoted width. */
			if (longs == 0) {
				value = __builtin_va_arg(ap, int);
			} else if (longs == 1) {
				value = __builtin_va_arg(ap, long);
			} else {
				value = __builtin_va_arg(ap, long long);
			}

			/* Emits a sign before converting a negative magnitude. */
			magnitude = (uint64_t)value;
			if (value < 0) {
				hal_putc('-');
				magnitude = 0U - magnitude;
			}
			put_unsigned(magnitude, 10, 0, width, zero);
			break;
		case 'u':
		case 'x':
		case 'X':
			/* Consumes the argument at its promoted width. */
			if (longs == 0) {
				magnitude = __builtin_va_arg(ap, uint32_t);
			} else if (longs == 1) {
				magnitude = __builtin_va_arg(ap, unsigned long);
			} else {
				magnitude = __builtin_va_arg(ap,
				    unsigned long long);
			}
			put_unsigned(
				magnitude,
				*p == 'u' ? 10 : 16,
				*p == 'X',
				width,
				zero);
			break;
		case '%':
			hal_putc('%');
			break;
		default:
			hal_putc('%');

			/* Restores any consumed length modifiers verbatim. */
			while (longs-- > 0)
				hal_putc('l');

			/* Emits the unknown conversion or reprocesses the terminator. */
			if (*p != '\0') {
				hal_putc(*p);
			} else {
				p--;
			}
			break;
		}
	}
	__builtin_va_end(ap);

	/* Reports a successful formatted write. */
	return 0;
}

/*
 * Marks that kernel_entry() is about to be called.
 */
void
i386_fatal_kernel_entered(
	void)
{
	/* Lets a stop from now on be handed to the kernel. */
	hal_fatal_guard_kernel_entered(&fatal_guard);
}

/*
 * Halts the current CPU permanently without printing.
 */
static _Noreturn void
fatal_halt(
	void)
{
	/* Disables interrupts before entering the permanent halt loop. */
	asm_cli();

	/* Gives up the console lock this CPU may hold, so that nobody waits for it. */
	i386_bsp_cons_abandon();

	/* Halts permanently. */
	for (;;)
		asm_hlt();
}

/*
 * Takes a fatal stop of the HAL: prints it when this CPU owns it for the
 * first time, asks the other CPUs to stop and hands it to the kernel.
 */
static _Noreturn void
fatal_stop(
	const char *kind,
	const char *file,
	int line,
	const char *message)
{
	enum hal_fatal_entry entry;
	unsigned cpu;
	int hands_over;

	/* Disables interrupts first, so that the CPU's value stays its own. */
	(void)hal_irq_disable();

	/* Gives up the atomic guard this CPU may hold, so that no other CPU waits for a CPU that stops. */
	i386_atomic_guard_abandon();

	/* Reads once whether the kernel takes a stop, and names this CPU. */
	hands_over = hal_fatal_guard_hands_over(&fatal_guard);
	cpu = 0;
	if (hands_over)
		cpu = i386_smp_fatal_cpu_value();

	/* Takes the guard. */
	entry = hal_fatal_guard_enter(&fatal_guard, cpu);

	/* Halts without printing when another CPU owns the stop or this one came back too often. */
	if (entry == HAL_FATAL_ENTRY_OTHER || entry == HAL_FATAL_ENTRY_HALT)
		fatal_halt();

	/* Asks the others to stop again and hands the stop over again. */
	if (entry == HAL_FATAL_ENTRY_AGAIN) {
		/* Halts as it did when the kernel has not taken a stop yet. */
		if (!hands_over)
			fatal_halt();

		i386_smp_stop_others();
		kernel_fatal_handler(
			file != NULL ? file : "?",
			line,
			message != NULL ? message : "unknown");
	}

	/* Reports the fatal source location. */
	if (entry == HAL_FATAL_ENTRY_FIRST) {
		/* Bounds the console waits of the report. */
		i386_bsp_cons_fatal();
		hal_printf("\n%s: %s:%d: %s\n", kind, file, line, message);

		/* Halts as it did when the kernel has not taken a stop yet. */
		if (!hands_over)
			fatal_halt();

		i386_smp_stop_others();

		/* Halts a CPU that cannot be named, which the kernel could not name either. */
		if (cpu == HAL_FATAL_GUARD_CPU_UNKNOWN)
			fatal_halt();

		kernel_fatal_handler(
			file != NULL ? file : "?",
			line,
			message != NULL ? message : "unknown");
	}

	/* Halts when the kernel handler returned. */
	fatal_halt();
}

/*
 * Reports an assertion failure and stops permanently.
 */
void
hal_assert(
	const char *file,
	int line,
	const char *exp)
{
	/* Stops with the failed source expression as the message. */
	fatal_stop("assert", file, line, exp);
}

/*
 * Reports a fatal HAL error and stops permanently.
 */
void
hal_fatal(
	const char *file,
	int line,
	const char *s)
{
	/* Stops with the fatal message. */
	fatal_stop("fatal", file, line, s);
}

/*
 * Fills a buffer with processor random-number output.
 */
bool
hal_entropy_fill(
	void *buffer,
	size_t size)
{
	uint8_t *bytes;
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;
	uint32_t value;
	unsigned char ready;
	unsigned attempt;
	size_t chunk;

	/* A 386 or an early 486 has no CPUID, and so no RDRAND either. */
	bytes = buffer;
	if (!i386_cpuid_supported())
		return false;

	/* Queries whether this processor implements RDRAND. */
	eax = 1;
	__asm__ volatile("cpuid"
	    : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
	(void)ebx;
	(void)edx;

	/* Rejects processors without the RDRAND feature bit. */
	if ((ecx & (1U << 30)) == 0U)
		return false;

	/* Generates and copies random words until the buffer is full. */
	while (size != 0U) {
		value = 0;
		ready = 0;

		/* Retries a temporarily unavailable random-number instruction. */
		for (attempt = 0; attempt < 10U && ready == 0U; attempt++) {
			__asm__ volatile("rdrand %0; setc %1"
			    : "=r"(value), "=qm"(ready));
		}

		/* Reports failure when no retry produced a random word. */
		if (ready == 0U)
			return false;

		/* Copies the usable portion of this random word. */
		chunk = size < sizeof(value) ? size : sizeof(value);
		hal_memcpy(bytes, &value, chunk);
		bytes += chunk;
		size -= chunk;
	}

	/* Reports a completely filled entropy buffer. */
	return true;
}

/*
 * Tests whether the processor implements CPUID.
 *
 * Software can toggle EFLAGS.ID (bit 21) only on a processor that has
 * CPUID; on a 386 and on early 486s the bit stays as it was.  EFLAGS is
 * restored before returning.
 */
bool
i386_cpuid_supported(
	void)
{
	uint32_t original;
	uint32_t toggled;

	/* Flips the ID bit and reads back what the processor kept. */
	__asm__ volatile(
	    "pushfl\n\t"
	    "popl %0\n\t"
	    "movl %0, %1\n\t"
	    "xorl $0x00200000, %1\n\t"
	    "pushl %1\n\t"
	    "popfl\n\t"
	    "pushfl\n\t"
	    "popl %1\n\t"
	    "pushl %0\n\t"
	    "popfl"
	    : "=&r"(original), "=&r"(toggled)
	    :
	    : "cc", "memory");

	/* Reports CPUID when the bit changed. */
	return ((original ^ toggled) & 0x00200000U) != 0U;
}

/*
 * Issues a full memory barrier.
 */
void
hal_mb(
	void)
{
	unsigned value;

	/* Serializes memory through a locked operation. */
	value = 0;
	__asm__ volatile("lock; addl $0,%0" : "+m"(value) : : "memory");
}

/*
 * Issues a compiler read barrier on i386.
 */
void
hal_rmb(
	void)
{
	/* Prevents compiler movement across the read barrier. */
	__asm__ volatile("" : : : "memory");
}

/*
 * Issues a compiler write barrier on i386.
 */
void
hal_wmb(
	void)
{
	/* Prevents compiler movement across the write barrier. */
	__asm__ volatile("" : : : "memory");
}

/*
 * Issues a full I/O barrier on i386.
 */
void
hal_io_mb(
	void)
{
	/* Reuses the processor's full memory barrier. */
	hal_mb();
}

/*
 * Issues an I/O read barrier on i386.
 */
void
hal_io_rmb(
	void)
{
	/* Reuses the processor's read barrier. */
	hal_rmb();
}

/*
 * Issues an I/O write barrier on i386.
 */
void
hal_io_wmb(
	void)
{
	/* Reuses the processor's write barrier. */
	hal_wmb();
}

/*
 * Reads one 8-bit device register with the HAL I/O ordering guarantee.
 */
uint8_t
hal_mmio_read8(
	const volatile void *address)
{
	uint8_t contents;

	/* Samples the mapped register exactly once before later device reads. */
	contents = *(const volatile uint8_t *)address;
	hal_io_rmb();

	/* Succeeded: reports the register contents observed by this access. */
	return contents;
}

/*
 * Writes one 8-bit device register with the HAL I/O ordering guarantee.
 */
void
hal_mmio_write8(
	volatile void *address,
	uint8_t contents)
{
	/* Publishes the register update before a later device write can pass it. */
	*(volatile uint8_t *)address = contents;
	hal_io_wmb();

	/* Succeeded: the mapped register has received this write. */
	return;
}

/*
 * Reads one 16-bit device register with the HAL I/O ordering guarantee.
 */
uint16_t
hal_mmio_read16(
	const volatile void *address)
{
	uint16_t contents;

	contents = *(const volatile uint16_t *)address;
	hal_io_rmb();
	return contents;
}

/*
 * Reads one 32-bit device register with the HAL I/O ordering guarantee.
 */
uint32_t
hal_mmio_read32(
	const volatile void *address)
{
	uint32_t contents;

	contents = *(const volatile uint32_t *)address;
	hal_io_rmb();
	return contents;
}

/*
 * Reads one 64-bit device register with the HAL I/O ordering guarantee.
 */
uint64_t
hal_mmio_read64(
	const volatile void *address)
{
	uint64_t contents;

	contents = *(const volatile uint64_t *)address;
	hal_io_rmb();
	return contents;
}

/*
 * Writes one 16-bit device register with the HAL I/O ordering guarantee.
 */
void
hal_mmio_write16(
	volatile void *address,
	uint16_t contents)
{
	*(volatile uint16_t *)address = contents;
	hal_io_wmb();
}

/*
 * Writes one 32-bit device register with the HAL I/O ordering guarantee.
 */
void
hal_mmio_write32(
	volatile void *address,
	uint32_t contents)
{
	*(volatile uint32_t *)address = contents;
	hal_io_wmb();
}

/*
 * Writes one 64-bit device register with the HAL I/O ordering guarantee.
 */
void
hal_mmio_write64(
	volatile void *address,
	uint64_t contents)
{
	*(volatile uint64_t *)address = contents;
	hal_io_wmb();
}

/*
 * Uncached pmem mapping is unsupported on coherent x86.
 */
int
hal_pmem_map_uncached(
	hal_physaddr_t paddr,
	size_t size,
	void **vaddr)
{
	(void)paddr;
	(void)size;
	(void)vaddr;
	return HAL_ERR_UNSUPPORTED;
}

int
hal_pmem_unmap_uncached(
	void *vaddr,
	size_t size)
{
	(void)vaddr;
	(void)size;
	return HAL_ERR_UNSUPPORTED;
}

/* Writes one unsigned value in the requested base and field width. */
static void
put_unsigned(
	uint64_t value,
	unsigned base,
	int upper,
	int width,
	int zero)
{
	char digits[24];
	unsigned digit;
	int n;

	/* Converts digits in reverse order into the local buffer. */
	n = 0;
	do {
		digit = (unsigned)(value % base);
		digits[n] = (char)(digit < 10 ?
		    '0' + digit : (upper ? 'A' : 'a') + digit - 10);
		n++;
		value /= base;
	} while (value != 0);

	/* Emits enough leading fill characters for the requested width. */
	while (width > n) {
		hal_putc(zero ? '0' : ' ');
		width--;
	}

	/* Emits the converted digits in normal order. */
	while (n > 0) {
		n--;
		hal_putc(digits[n]);
	}
}
