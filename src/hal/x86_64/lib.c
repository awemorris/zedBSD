/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The self-contained C runtime subset used by the amd64 HAL.
 *
 * The HAL owns no heap: hal_malloc uses an allocator supplied by the
 * embedding kernel. Console output passes through the BSP console.
 * hal_printf implements the conversions used by the HAL sources.
 */

#include <hal/hal.h>
#include "asm.h"
#include "bsp.h"
#include "smp.h"
#include "../fatal-guard.h"
#include "debug-log.h"
#include <kern/klog.h>

/* The most return addresses a fatal's line names (BUG-202). */
#define FATAL_TRACE_MAX		12U

/*
 * The chipset's reset control register and the bits that request a hard
 * reset, the keyboard controller's command port, its input-buffer-full bit
 * and the command that pulses the CPU's reset line.
 */
#define HAL_RESET_CONTROL_PORT		0xcf9U
#define HAL_RESET_CONTROL_SYS_RST	0x02U
#define HAL_RESET_CONTROL_RST_CPU	0x04U
#define HAL_RESET_CONTROL_FULL_RST	0x08U
#define HAL_RESET_KBC_PORT		0x64U
#define HAL_RESET_KBC_INPUT_FULL	0x02U
#define HAL_RESET_KBC_PULSE		0xfeU

/*
 * How many reads of the status bound the wait for the keyboard
 * controller, and how many reads of an unused port (about a microsecond
 * each) separate the two register writes and give a reset time to take
 * effect.
 */
#define HAL_RESET_KBC_SPINS		1000000U
#define HAL_RESET_WAIT_READS		200000U
#define HAL_RESET_EDGE_READS		50U

/* The kernel's text (vmunix.ld): a word on the stack inside it may be a return address. */
extern char __kernel_text_virt_start[];
extern char __kernel_text_virt_end[];

/*
 * The guard of the fatal stop: the first CPU to stop owns it.
 *
 * It lives as long as the kernel; zero is an untaken guard before
 * kernel_entry().  amd64_fatal_kernel_entered() marks the point from which
 * a stop is handed to the kernel.
 */
static struct hal_fatal_guard fatal_guard;

struct format_out;
static void put_unsigned(struct format_out *out, uint64_t value, unsigned base, int upper, int width, int zero);
static void format_run(struct format_out *out, const char *format, __builtin_va_list arguments);
static void out_console(struct format_out *out, int character);
static void out_buffer(struct format_out *out, int character);
static void fatal_trace(uintptr_t caller) __attribute__((noinline));
static void fatal_halt_abandoned(void) __attribute__((noreturn));
static void fatal_hand_over(const char *file, int line, const char *message) __attribute__((noreturn));

/*
 * Measures a terminated byte string.
 */
int
hal_strlen(
	const char *string)
{
	int length;

	/* Counts every byte before the terminator. */
	length = 0;
	while (string[length] != '\0')
		length++;

	/* Returns the measured byte count. */
	return length;
}

/*
 * Fills a byte range with one value.
 */
void *
hal_memset(
	void *destination,
	int value,
	size_t size)
{
	void *cursor;
	size_t remaining;

	/*
	 * Fills with the string store, which the processor runs as a fast
	 * block operation: a page table or a page is cleared in a few hundred
	 * cycles where a byte loop took a few thousand.
	 */
	cursor = destination;
	remaining = size;
	__asm__ volatile("cld; rep stosb"
	    : "+D"(cursor), "+c"(remaining)
	    : "a"((uint8_t)value)
	    : "memory", "cc");

	/* Returns the original destination. */
	return destination;
}

/*
 * Fills a 16-bit range with one value.
 */
void *
hal_memset16(
	uint16_t *destination,
	uint16_t value,
	size_t count)
{
	uint16_t *cursor;
	size_t remaining;

	/* Fills with the word store in ascending address order. */
	cursor = destination;
	remaining = count;
	__asm__ volatile("cld; rep stosw"
	    : "+D"(cursor), "+c"(remaining)
	    : "a"(value)
	    : "memory", "cc");

	/* Returns the original destination. */
	return destination;
}

/*
 * Fills a 32-bit range with one value.
 */
void *
hal_memset32(
	uint32_t *destination,
	uint32_t value,
	size_t count)
{
	uint32_t *cursor;
	size_t remaining;

	/* Fills with the doubleword store in ascending address order. */
	cursor = destination;
	remaining = count;
	__asm__ volatile("cld; rep stosl"
	    : "+D"(cursor), "+c"(remaining)
	    : "a"(value)
	    : "memory", "cc");

	/* Returns the original destination. */
	return destination;
}

/*
 * Copies a byte range without overlap handling.
 */
void *
hal_memcpy(
	void *destination,
	const void *source,
	size_t size)
{
	void *to;
	const void *from;
	size_t remaining;

	/* Copies with the string move, a fast block operation on this CPU. */
	to = destination;
	from = source;
	remaining = size;
	__asm__ volatile("cld; rep movsb"
	    : "+D"(to), "+S"(from), "+c"(remaining)
	    :
	    : "memory", "cc");

	/* Returns the original destination. */
	return destination;
}

/*
 * Where formatted text goes: one character at a time to the HAL console, or
 * into a bounded buffer.
 */
struct format_out {
	void (*put)(struct format_out *out, int character);
	char *buffer;
	size_t capacity;
	size_t used;
};

/* Sends one character of a formatted record to the HAL console. */
static void
out_console(
	struct format_out *out,
	int character)
{
	/* The console takes every character. */
	(void)out;
	hal_putc(character);
}

/* Keeps one character of a formatted record in its buffer; what does not fit is dropped. */
static void
out_buffer(
	struct format_out *out,
	int character)
{
	/* Keeps room for the terminator. */
	if (out->used + 1U >= out->capacity)
		return;
	out->buffer[out->used++] = (char)character;
}

/*
 * Writes a terminated string through the character path of the output.
 */
static void
cons_puts(
	struct format_out *out,
	const char *string)
{
	/* Ignores a missing input string. */
	if (string == NULL)
		return;

	/* Emits every byte in order. */
	while (*string != '\0')
		out->put(out, (unsigned char)*string++);
}

/*
 * Writes one character to the HAL console.
 */
int
hal_putchar(
	int character)
{
	/* Writes the character through the console backend. */
	hal_putc(character);

	/* Returns the written character. */
	return character;
}

/*
 * Writes one terminated string to the HAL console.
 */
int
hal_puts(
	const char *string)
{
	struct format_out out;

	/* Writes the string without adding a terminator or newline. */
	out.put = out_console;
	out.buffer = NULL;
	out.capacity = 0;
	out.used = 0;
	cons_puts(&out, string);

	/* Reports successful output. */
	return 0;
}

/*
 * Formats the HAL-supported conversions into an output.
 */
static void
format_run(
	struct format_out *out,
	const char *format,
	__builtin_va_list arguments)
{
	const char *position;
	const char *string;
	uint64_t unsigned_value;
	int64_t signed_value;
	int character;
	int longs;
	int zero;
	int width;

	/* Emits every literal byte or conversion in format order. */
	for (position = format; *position != '\0'; position++) {
		longs = 0;
		zero = 0;
		width = 0;

		/* Emits literal bytes without conversion processing. */
		if (*position != '%') {
			out->put(out, *position);
			continue;
		}

		/* Consumes the conversion marker and optional zero flag. */
		position++;
		if (*position == '0') {
			zero = 1;
			position++;
		}

		/* Decodes the optional decimal field width. */
		while (*position >= '0' && *position <= '9') {
			width = width * 10 + (*position - '0');
			position++;
		}

		/* Counts the optional l and ll length modifiers. */
		while (*position == 'l' && longs < 2) {
			longs++;
			position++;
		}

		/* Emits the selected supported conversion. */
		switch (*position) {
		case 'c':
			character = __builtin_va_arg(arguments, int);
			out->put(out, character);
			break;
		case 's':
			string = __builtin_va_arg(arguments, const char *);

			/* Substitutes a readable value for a null string. */
			if (string == NULL)
				string = "(null)";
			cons_puts(out, string);
			break;
		case 'd':
			/* Consumes the argument at its promoted width. */
			if (longs == 0)
				signed_value = __builtin_va_arg(arguments, int);
			else if (longs == 1)
				signed_value = __builtin_va_arg(arguments, long);
			else
				signed_value = __builtin_va_arg(arguments,
				    long long);

			/* Emits the sign before formatting the magnitude. */
			unsigned_value = (uint64_t)signed_value;
			if (signed_value < 0) {
				out->put(out, '-');
				unsigned_value = 0U - unsigned_value;
			}
			put_unsigned(out, unsigned_value, 10, 0, width, zero);
			break;
		case 'u':
		case 'x':
		case 'X':
			/* Consumes the argument at its promoted width. */
			if (longs == 0)
				unsigned_value = __builtin_va_arg(arguments,
				    uint32_t);
			else if (longs == 1)
				unsigned_value = __builtin_va_arg(arguments,
				    unsigned long);
			else
				unsigned_value = __builtin_va_arg(arguments,
				    unsigned long long);
			put_unsigned(
				out,
				unsigned_value,
				*position == 'u' ? 10 : 16,
				*position == 'X',
				width,
				zero);
			break;
		case '%':
			out->put(out, '%');
			break;
		default:
			out->put(out, '%');

			/* Restores any consumed length modifiers verbatim. */
			while (longs-- > 0)
				out->put(out, 'l');

			/* Preserves an unknown conversion or trailing marker. */
			if (*position != '\0')
				out->put(out, *position);
			else
				position--;
			break;
		}
	}
}

/*
 * Formats the HAL-supported conversions on the BSP console.
 */
int
hal_printf(
	const char *format,
	...)
{
	__builtin_va_list arguments;
	struct format_out out;
	uint64_t output_token;

	/* Serializes this complete formatted console record. */
	output_token = pcat_cons_output_begin();
	__builtin_va_start(arguments, format);

	/* Emits every literal byte or conversion in format order. */
	out.put = out_console;
	out.buffer = NULL;
	out.capacity = 0;
	out.used = 0;
	format_run(&out, format, arguments);

	/* Releases the argument list and serialized output record. */
	__builtin_va_end(arguments);
	pcat_cons_output_end(output_token);

	/* Reports successful formatting. */
	return 0;
}

/*
 * Logs one line of the HAL's own diagnostics.
 *
 * The line goes to the log and the debug port always, and to the screen
 * only when the boot parameter kmsg.debug= names the class hal.  Once the
 * kernel's log is running the line is a diagnostic record of that class;
 * before that the early console keeps it in its copy and draws it only when
 * the class is named.  The text is cut at 255 bytes.
 */
void
amd64_hal_debugf(
	const char *format,
	...)
{
	__builtin_va_list arguments;
	struct format_out out;
	char text[256];
	void (*kernel_output)(int c);

	/* Renders the line into a buffer. */
	out.put = out_buffer;
	out.buffer = text;
	out.capacity = sizeof(text);
	out.used = 0;
	__builtin_va_start(arguments, format);
	format_run(&out, format, arguments);
	__builtin_va_end(arguments);
	text[out.used] = '\0';

	/* The kernel's log decides by class once it is running. */
	kernel_output = __atomic_load_n(&kernel_putc, __ATOMIC_ACQUIRE);
	if (kernel_output != NULL) {
		kern_logf_debug(KERN_LOG_CLASS_HAL, "%s", text);
		return;
	}

	/* Before that the early console keeps the line and draws it by the boot parameters. */
	pcat_cons_early_debug(text, (unsigned)out.used);
}

/*
 * Reports an assertion failure and stops the CPU.
 */
void
hal_assert(
	const char *file,
	int line,
	const char *expression)
{
	enum hal_fatal_entry entry;
	uint32_t cpu;
	int hands_over;

	/* Keeps the CPU value this stop names from changing under it. */
	asm_cli();

	/* Reads once whether the kernel takes the stop, and names this CPU. */
	hands_over = hal_fatal_guard_hands_over(&fatal_guard);
	cpu = 0;
	if (hands_over)
		cpu = amd64_fatal_cpu_value();

	/* Takes the guard. */
	entry = hal_fatal_guard_enter(&fatal_guard, cpu);

	/* Another CPU owns the stop, or this one came back too often: halts silently. */
	if (entry == HAL_FATAL_ENTRY_OTHER || entry == HAL_FATAL_ENTRY_HALT)
		fatal_halt_abandoned();

	/* The owner stops again: nothing more is printed. */
	if (entry == HAL_FATAL_ENTRY_AGAIN) {
		/* Hands the stop over again once the kernel has taken the first. */
		if (hands_over)
			fatal_hand_over(file, line, expression);

		/* Before the kernel's entry the stop halts as it did. */
		fatal_halt_abandoned();
	}

	/* Bounds the console waits of the report that follows. */
	pcat_cons_output_fatal();

	/* Reports the assertion through the serialized console path. */
	hal_printf("\nassert: %s:%d: %s\n", file, line, expression);

	/* Hands the stop to the kernel when this CPU can be named. */
	if (hands_over && cpu != HAL_FATAL_GUARD_CPU_UNKNOWN)
		fatal_hand_over(file, line, expression);

	/* A CPU that cannot be named asks the others to stop and halts. */
	if (hands_over) {
		amd64_smp_stop_others();
		fatal_halt_abandoned();
	}

	/* Stops other CPUs only after SMP panic broadcast becomes safe. */
	if (amd64_smp_panic_available())
		hal_cpu_panic_all();

	/* Halts the panic owner permanently with interrupts disabled. */
	asm_cli();
	for (;;)
		asm_hlt();
}

/*
 * Reports a fatal HAL condition and stops the CPU.
 */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	enum hal_fatal_entry entry;
	uint64_t output_token;
	uint32_t cpu;
	int hands_over;

	/* Keeps the CPU value this stop names from changing under it. */
	asm_cli();

	/* Reads once whether the kernel takes the stop, and names this CPU. */
	hands_over = hal_fatal_guard_hands_over(&fatal_guard);
	cpu = 0;
	if (hands_over)
		cpu = amd64_fatal_cpu_value();

	/* Takes the guard. */
	entry = hal_fatal_guard_enter(&fatal_guard, cpu);

	/* Another CPU owns the stop, or this one came back too often: halts silently. */
	if (entry == HAL_FATAL_ENTRY_OTHER || entry == HAL_FATAL_ENTRY_HALT)
		fatal_halt_abandoned();

	/* The owner stops again: nothing more is printed. */
	if (entry == HAL_FATAL_ENTRY_AGAIN) {
		/* Hands the stop over again once the kernel has taken the first. */
		if (hands_over)
			fatal_hand_over(file, line, message);

		/* Before the kernel's entry the stop halts as it did. */
		fatal_halt_abandoned();
	}

	/* Bounds the console waits of the report that follows. */
	pcat_cons_output_fatal();

	/*
	 * Reports the fatal condition and, on one line, the caller and the
	 * words on the stack that point into the kernel's text (BUG-202).  The
	 * console stays this CPU's for the whole report, so no other CPU's
	 * output lands inside it (BUG-321).
	 */
	output_token = pcat_cons_output_begin();
	hal_printf("\nfatal: %s:%d: %s\n", file, line, message);
	fatal_trace((uintptr_t)__builtin_return_address(0));
	pcat_cons_output_end(output_token);

	/* Hands the stop to the kernel when this CPU can be named. */
	if (hands_over && cpu != HAL_FATAL_GUARD_CPU_UNKNOWN)
		fatal_hand_over(file, line, message);

	/* A CPU that cannot be named asks the others to stop and halts. */
	if (hands_over) {
		amd64_smp_stop_others();
		fatal_halt_abandoned();
	}

	/* Stops other CPUs only after SMP panic broadcast becomes safe. */
	if (amd64_smp_panic_available())
		hal_cpu_panic_all();

	/* Halts the panic owner permanently with interrupts disabled. */
	asm_cli();
	for (;;)
		asm_hlt();
}

/*
 * Marks that kernel_entry() is about to be called, so that a stop from now
 * on is handed to the kernel.
 */
void
amd64_fatal_kernel_entered(
	void)
{
	/* Publishes the mark. */
	hal_fatal_guard_kernel_entered(&fatal_guard);
}

/*
 * Fills a buffer from the processor random-number instruction.
 */
bool
hal_entropy_fill(
	void *buffer,
	size_t size)
{
	uint8_t *bytes;
	uint64_t value;
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;
	unsigned attempt;
	unsigned char ready;
	size_t chunk;

	/* An empty request needs no source, so it succeeds on every processor. */
	if (size == 0U)
		return true;

	/* A missing buffer cannot be filled. */
	if (buffer == NULL)
		return false;

	/* Queries processor support for the RDRAND instruction. */
	bytes = buffer;
	eax = 1;
	__asm__ volatile("cpuid"
	    : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
	(void)ebx;
	(void)edx;

	/* Rejects processors without an architectural random source. */
	if ((ecx & (1U << 30)) == 0U)
		return false;

	/* Fills the buffer from bounded successful RDRAND samples. */
	while (size != 0U) {
		value = 0;
		ready = 0;

		/* Retries a temporarily unavailable hardware sample. */
		for (attempt = 0; attempt < 10U && ready == 0U; attempt++) {
			__asm__ volatile("rdrand %0; setc %1"
			    : "=r"(value), "=qm"(ready));
		}

		/* Reports failure after the bounded retry window. */
		if (ready == 0U)
			return false;

		/* Copies the available part of this machine-word sample. */
		if (size < sizeof(value))
			chunk = size;
		else
			chunk = sizeof(value);
		hal_memcpy(bytes, &value, chunk);
		bytes += chunk;
		size -= chunk;
	}

	/* Reports a completely filled buffer. */
	return true;
}

/*
 * Writes the line that names where a fatal came from: the address
 * hal_fatal() was called from, then the words of the stack from here to
 * the end of its page that fall in the kernel's text, at most
 * FATAL_TRACE_MAX (most of them return addresses of the callers, some
 * stale).  The kernel is built without frame pointers, so the stack is not
 * walked by frames; the page holding the stack pointer is the only memory
 * known to be mapped.  The addresses name functions with the unstripped
 * vmunix (addr2line -f -e vmunix).
 */
static void
fatal_trace(
	uintptr_t caller)
{
	const uintptr_t *word;
	const uintptr_t *end;
	uintptr_t value;
	uintptr_t stack;
	unsigned count;

	/* The caller first. */
	hal_printf("fatal: caller %lx stack", (unsigned long)caller);

	/* From the stack pointer to the end of its page. */
	__asm__ volatile("movq %%rsp, %0" : "=r"(stack));
	word = (const uintptr_t *)(stack & ~(uintptr_t)(sizeof(uintptr_t) - 1U));
	end = (const uintptr_t *)((stack | 0xfffU) + 1U);
	count = 0U;
	while (word < end && count < FATAL_TRACE_MAX) {
		value = *word;
		word++;

		/* A word outside the text is data. */
		if (value < (uintptr_t)__kernel_text_virt_start)
			continue;
		if (value >= (uintptr_t)__kernel_text_virt_end)
			continue;

		/* One more address on the line. */
		hal_printf(" %lx", (unsigned long)value);
		count++;
	}

	/* The line's end. */
	hal_printf("\n");
}

/*
 * Halts this CPU for good without a report, as a CPU that lost the stop
 * does.
 */
static void
fatal_halt_abandoned(
	void)
{
	/* Disables interrupts so that nothing runs on this CPU again. */
	asm_cli();

	/* Gives up the console ownership it may hold. */
	pcat_cons_output_abandon();

	/* Halts this CPU permanently. */
	for (;;)
		asm_hlt();
}

/*
 * Asks every other CPU to stop and hands the stop to the kernel.
 *
 * The kernel does not return; the halt after the call is the guard against
 * a handler that does.
 */
static void
fatal_hand_over(
	const char *file,
	int line,
	const char *message)
{
	/* Asks every other CPU that is up to stop. */
	amd64_smp_stop_others();

	/* Names a missing file or message with the words the kernel uses. */
	if (file == NULL)
		file = "?";
	if (message == NULL)
		message = "unknown";

	/* Hands the stop to the kernel. */
	kernel_fatal_handler(file, line, message);

	/* Halts if the kernel's handler returned. */
	asm_cli();
	for (;;)
		asm_hlt();
}

/* Emits an unsigned value with the requested base and padding. */
static void
put_unsigned(
	struct format_out *out,
	uint64_t value,
	unsigned base,
	int upper,
	int width,
	int zero)
{
	char digits[24];
	unsigned digit;
	int length;

	/* Builds the value in reverse order. */
	length = 0;
	do {
		digit = (unsigned)(value % base);

		/* Selects the requested alphabet for this digit. */
		if (digit < 10)
			digits[length++] = (char)('0' + digit);
		else if (upper)
			digits[length++] = (char)('A' + digit - 10);
		else
			digits[length++] = (char)('a' + digit - 10);
		value /= base;
	} while (value != 0);

	/* Pads the output to the requested field width. */
	while (width > length) {
		/* Selects zero or space padding for this output position. */
		if (zero)
			out->put(out, '0');
		else
			out->put(out, ' ');
		width--;
	}

	/* Emits the accumulated digits in display order. */
	while (length > 0)
		out->put(out, digits[--length]);
}

/*
 * Makes a range of memory visible to instruction fetch.
 *
 * This processor keeps its instruction cache coherent with stores on its
 * own, so what a debugger wrote into the text it is stopping is already
 * what will be fetched.  The call exists because the machines that need
 * to be told are the reason the caller asks at all.
 */
void
hal_icache_invalidate_range(
	uintptr_t address,
	size_t size)
{
	(void)address;
	(void)size;
}

/*
 * Writes dirty data cache lines of a range back to memory.
 *
 * Devices on this machine snoop the processor caches, so a device always
 * sees what the processor wrote and there is nothing to write back.
 */
void
hal_dcache_clean_range(
	uintptr_t address,
	size_t size)
{
	(void)address;
	(void)size;
}

/*
 * Discards the data cache lines of a range.
 *
 * Devices on this machine snoop the processor caches, so the processor
 * never reads a line a device has made stale.
 */
void
hal_dcache_invalidate_range(
	uintptr_t address,
	size_t size)
{
	(void)address;
	(void)size;
}

/*
 * Writes back and discards the data cache lines of a range.
 *
 * Devices on this machine snoop the processor caches, so there is
 * nothing to write back or to discard.
 */
void
hal_dcache_clean_invalidate_range(
	uintptr_t address,
	size_t size)
{
	(void)address;
	(void)size;
}

/*
 * Makes code written through the data side visible to instruction fetch.
 *
 * This processor keeps its instruction fetch coherent with its own stores,
 * so a range the kernel wrote on this CPU is what the CPU fetches next.
 * Nothing is done here to make that true on another CPU.
 */
void
hal_sync_instruction_stream(
	void *address,
	size_t size)
{
	(void)address;
	(void)size;
}

/*
 * Halts the calling CPU for good after a kernel panic.
 *
 * The panic was already reported; parking stops the local tick as well, so
 * nothing runs on this CPU again.
 */
void
hal_panic(
	void)
{
	/* Parks the CPU. */
	hal_cpu_park();
}

/*
 * Turns the machine off as far as the HAL can.
 *
 * Soft-off needs the platform's power management tables, which the kernel
 * owns on this machine, so the HAL has no way to cut the power and stops
 * the CPU instead.
 */
void
hal_poweroff(
	void)
{
	/* Parks the CPU: the power stays on. */
	hal_cpu_park();
}

/*
 * Resets the machine by the two ways every PC chipset provides.
 *
 * The chipset's reset control register is written first, then the keyboard
 * controller's reset line.  The firmware's own reset register is the
 * kernel's to use, since only it has read the platform tables.  The CPU is
 * parked when neither takes effect.
 */
void
hal_reset(
	void)
{
	unsigned spin;
	uint8_t status;
	uint8_t control;

	/* No interrupt may run between the steps of a reset. */
	hal_irq_disable();

	/* The register's other bits are kept; the reset's own bits start clear. */
	control = asm_inb(HAL_RESET_CONTROL_PORT);
	control &= (uint8_t)~(HAL_RESET_CONTROL_SYS_RST | HAL_RESET_CONTROL_RST_CPU | HAL_RESET_CONTROL_FULL_RST);

	/* Chooses a system reset with the power cycled, then starts it by the CPU reset bit's rising edge. */
	asm_outb(HAL_RESET_CONTROL_PORT, (uint8_t)(control | HAL_RESET_CONTROL_SYS_RST | HAL_RESET_CONTROL_FULL_RST));
	for (spin = 0U; spin < HAL_RESET_EDGE_READS; spin++)
		(void)asm_inb(0x80U);
	asm_outb(HAL_RESET_CONTROL_PORT, (uint8_t)(control | HAL_RESET_CONTROL_SYS_RST | HAL_RESET_CONTROL_RST_CPU | HAL_RESET_CONTROL_FULL_RST));

	/* Gives a reset that works time to take effect, by reads of an unused port. */
	for (spin = 0U; spin < HAL_RESET_WAIT_READS; spin++)
		(void)asm_inb(0x80U);

	/* Waits a bounded time for the keyboard controller's input buffer to drain. */
	for (spin = 0U; spin < HAL_RESET_KBC_SPINS; spin++) {
		status = asm_inb(HAL_RESET_KBC_PORT);
		if ((status & HAL_RESET_KBC_INPUT_FULL) == 0U)
			break;
	}

	/* Pulses the CPU's reset line through the keyboard controller. */
	asm_outb(HAL_RESET_KBC_PORT, HAL_RESET_KBC_PULSE);

	/* Gives that reset time to take effect too. */
	for (spin = 0U; spin < HAL_RESET_WAIT_READS; spin++)
		(void)asm_inb(0x80U);

	/* Parks the CPU: neither way reset the machine. */
	hal_cpu_park();
}
