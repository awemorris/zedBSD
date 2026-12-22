/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Historical Architecture Library
 *
 * This header defines a kernel porting HAL. A HAL is implemented fo a
 * combination of a CPU architecture and a machine/board type. A HAL
 * doesn't implement basic kernel features such as scheduling
 * algorithm, and only implements low level operations required fo
 * contemporary 32-bit and 64-bit POSIX-compatible kernels.
 */

#ifndef HAL_HAL_H
#define HAL_HAL_H

#include <hal/types.h>
#include <hal/arch.h>
#include <hal/atomic.h>

/*
 * HAL error code.
 */
enum hal_error {
	HAL_OK = 0,
	HAL_ERR_INVALID,
	HAL_ERR_UNSUPPORTED,
	HAL_ERR_BUSY,
	HAL_ERR_NOMEM,
	HAL_ERR_TIMEOUT,
	HAL_ERR_STATE,
	HAL_ERR_IO
};

/*
 * HAL C runtime
 *
 * - Must be used only in HAL and early init phase of the kernel.
 */

#define HAL_ASSERT(e)	((e) ? (void)0 : hal_assert(__FILE__, __LINE__, #e))
#define HAL_FATAL(msg)	hal_fatal(__FILE__, __LINE__, msg)

int
hal_strlen(
	const char *s);

void *
hal_memset(
	void *s,
	int c,
	size_t n);

void *
hal_memset16(
	uint16_t *s,
	uint16_t c,
	size_t n);

void *
hal_memset32(
	uint32_t *s,
	uint32_t c,
	size_t n);

void *
hal_memcpy(
	void *dest,
	const void *src,
	size_t n);

int
hal_putchar(
	int c);

/*
 * Put one character on the early console.
 *
 * Before the kernel console exists this writes to the HAL's own early
 * console. Once the kernel publishes kernel_putc, every character is
 * delegated there instead and the HAL stops touching the display.
 */
void
hal_putc(
	int c);

int
hal_puts(
	const char *s);

int
hal_printf(
	const char *format,
	...);

void
hal_assert(
	const char *file,
	int line,
	const char *exp);

void
hal_fatal(
	const char *file,
	int line,
	const char *s);


/*
 * SMP
 *
 * Only the boot processor runs when kernel_main() is called.  The kernel
 * starts the secondary processors with hal_cpu_start_others(); each one
 * is brought up inside HAL and then enters kernel_secondary_entry().
 */

#define HAL_CPU_MAX	512U
#define HAL_CPU_MASK_WORDS	((HAL_CPU_MAX + 63U) / 64U)

typedef uint32_t hal_cpu_id_t;

struct hal_cpu_mask {
	uint64_t bits[HAL_CPU_MASK_WORDS];
};

/*
 * Start every CPU other than the boot CPU and wait until each is up.
 *
 * The kernel calls this once, on the boot CPU, after it has prepared its
 * scheduler for the other CPUs.  The CPUs are started one at a time.
 * Each sets up its own HAL state, wraps its context as its initial task
 * with hal_task_create_for_init_context(), starts its periodic tick,
 * appears in hal_cpu_ready_mask(), and then enters
 * kernel_secondary_entry(), which does not return.
 *
 * Returns HAL_OK when every CPU counted by hal_cpu_count() is up, or the
 * error of the first CPU that could not be started; the CPUs after it
 * are not started.  On a uniprocessor HAL it does nothing and returns
 * HAL_OK.
 */
int
hal_cpu_start_others(void);

/*
 * Get the numbers of the CPUs.
 */
unsigned
hal_cpu_count(void);

/*
 * Get the ID of the current CPU of the caller context.
 */
hal_cpu_id_t
hal_cpu_current(void);

/*
 * Copy the mask of the CPUs that are up into *result.
 *
 * The boot CPU is always in the mask.  A secondary CPU enters it once
 * its HAL bring-up is complete, just before it enters
 * kernel_secondary_entry(), and never leaves it; a CPU stopped by
 * hal_cpu_park() stays in it.  A NULL result is ignored.
 */
void
hal_cpu_ready_mask(
	struct hal_cpu_mask *result);

/*
 * Interrupt another CPU so that it looks for work: the kernel's
 * kernel_cpu_notify_handler() runs on it.
 *
 * A notification that returns HAL_OK reaches an online CPU whatever it
 * is doing: it ends the wait of hal_cpu_idle() and of
 * hal_cpu_idle_suspend(), whichever state the latter entered, and it is
 * delivered while hal_irq_suspend() holds the other sources masked.  It
 * is how the kernel brings every CPU back from a system sleep, so no
 * other HAL operation masks it.
 *
 * Returns HAL_OK, HAL_ERR_INVALID for a CPU that does not exist,
 * HAL_ERR_STATE for one that is not online, or HAL_ERR_UNSUPPORTED on a
 * machine without a way to interrupt another CPU.
 */
int
hal_cpu_notify(
	hal_cpu_id_t cpu);

/*
 * Notify every CPU of a mask, as hal_cpu_notify() does one.  Every CPU
 * is checked before any is notified: on an error none was.
 */
int
hal_cpu_notify_mask(
	const struct hal_cpu_mask *targets);

/*
 * Stop the calling CPU for good.
 *
 * Interrupts are disabled and the CPU halts in a loop that never
 * returns; nothing brings it back into the kernel.  On x86_64 and i386
 * the CPU's local APIC timer is stopped first.  A CPU that receives the
 * stop request of hal_cpu_panic_all() parks itself this way.
 */
_Noreturn void
hal_cpu_park(void);

/*
 * Stop every CPU after a panic, or to halt the machine.
 *
 * Every other CPU that is up is sent a stop request and parks itself as
 * hal_cpu_park() does; the calling CPU then halts with interrupts
 * disabled, without waiting for the others.  On x86_64 the request is
 * an NMI, which a CPU takes even with interrupts disabled, but it is
 * sent only once hal_cpu_start_others() has succeeded; before that only
 * the calling CPU stops.  On arm64 and riscv64 the request is an
 * ordinary interrupt, so a CPU that runs with interrupts disabled runs
 * on until it enables them.  On a uniprocessor HAL it is
 * hal_cpu_park().
 */
_Noreturn void
hal_cpu_panic_all(void);

/*
 * Atomically enable interrupts and halt, then return with IRQs disabled.
 */
void
hal_cpu_idle(void);

/*
 * Report whether hal_cpu_idle_suspend() works on this machine.
 *
 * Returns HAL_OK when every CPU has a suspend-safe idle state and the
 * counter of hal_rtc_read_counter() runs through it, or
 * HAL_ERR_UNSUPPORTED when it has not, in which case
 * hal_cpu_idle_suspend() does nothing but return the same.  The answer
 * is fixed once hal_cpu_start_others() has returned.  The kernel asks
 * before it prepares a system sleep, so that an unsupported machine is
 * refused before any device is touched.
 */
int
hal_cpu_idle_suspend_supported(void);

/*
 * Idle the current CPU in its deepest suspend-safe state until one
 * interrupt arrives, for a system suspend-to-idle (S0ix).  As with
 * hal_cpu_idle(), interrupts are enabled for the wait and disabled again
 * on return, and the interrupt that ends the wait has been dispatched
 * when the call returns.
 *
 * The HAL chooses the state from what the CPU and the firmware report;
 * the kernel names no state.  Around the wait the HAL stops this CPU's
 * periodic tick and quiets the CPU-local interrupt sources it owns that
 * are not wake sources, and puts both back before returning.  No
 * kernel_timer_handler() runs on this CPU meanwhile; the kernel brings
 * its time forward from hal_rtc_read_counter(), which keeps counting.
 * hal_cpu_notify() always ends the wait.
 *
 * Returns HAL_OK after the wait, or HAL_ERR_UNSUPPORTED without waiting
 * when hal_cpu_idle_suspend_supported() says so.
 */
int
hal_cpu_idle_suspend(void);

/*
 * XXX: Rename to hal_cpu_halt().
 * XXX: Is this same to hal_cpu_idle()??
 *
 * Halt until a next interrupt.
 *
 * Unlike hal_cpu_idle(), it leaves the interrupt enable state as it is
 * and dispatches nothing itself.  On x86_64 and i386 it is one hlt: with
 * interrupts enabled the interrupt that ends it is taken on the way
 * out, and with them disabled a maskable interrupt does not end it.  On
 * arm64 and riscv64 it is one wfi, which ends at the latest once an
 * interrupt is pending, even with interrupts disabled, and does not take
 * it.  The kernel calls it in a loop with interrupts disabled to stop a
 * CPU.
 */
void
hal_halt(void);

/*
 * Utility to clear all CPU mask bits.
 */
static inline void
hal_cpu_mask_zero(
	struct hal_cpu_mask *mask)
{
	unsigned i;

	for (i = 0; i < HAL_CPU_MASK_WORDS; i++)
		mask->bits[i] = 0;
}

/*
 * Utility to set all CPU mask bits.
 */
static inline void
hal_cpu_mask_fill(
	struct hal_cpu_mask *mask)
{
	unsigned i;

	for (i = 0; i < HAL_CPU_MASK_WORDS; i++)
		mask->bits[i] = ~(uint64_t)0;
}

/*
 * Utility to set a CPU mask bit.
 */
static inline void
hal_cpu_mask_set(
	struct hal_cpu_mask *mask,
	hal_cpu_id_t cpu)
{
	if (cpu < HAL_CPU_MAX)
		mask->bits[cpu / 64U] |= (uint64_t)1 << (cpu % 64U);
}

/*
 * Utility to clear a CPU mask bit.
 */
static inline void
hal_cpu_mask_clear(
	struct hal_cpu_mask *mask,
	hal_cpu_id_t cpu)
{
	if (cpu < HAL_CPU_MAX)
		mask->bits[cpu / 64U] &= ~((uint64_t)1 << (cpu % 64U));
}

/*
 * Utility to check a CPU mask bit.
 */
static inline int
hal_cpu_mask_test(
	const struct hal_cpu_mask *mask,
	hal_cpu_id_t cpu)
{
	return cpu < HAL_CPU_MAX &&
	       (mask->bits[cpu / 64U] & ((uint64_t)1 << (cpu % 64U))) != 0;
}


/*
 * IRQ
 */

#define HAL_IRQ_ACK_NONE	((hal_irq_ack_t)0)

/* IRQ trigger mode. */
#define HAL_IRQ_TRIGGER_EDGE	0
#define HAL_IRQ_TRIGGER_LEVEL	1

/* IRQ polarity. */
#define HAL_IRQ_POLARITY_HIGH	0
#define HAL_IRQ_POLARITY_LOW	1

/*
 * IRQ acknowledge number.
 */
typedef uintptr_t hal_irq_ack_t;

/*
 * IRQ handler.
 */
typedef void (*hal_irq_handler_t)(int irq, hal_irq_ack_t acknowledge, void *argument);

/*
 * Disable IRQ interrupts. Returns true if currently enabled.
 */
bool
hal_irq_disable(void);

/*
 * Enable IRQ interrupts.
 */
void
hal_irq_enable(void);

/*
 * Set IRQ affinity.
 */
int
hal_irq_set_affinity(
	int irq,
	const struct hal_cpu_mask *requested);

/*
 * Get IRQ affinity.
 */
int
hal_irq_get_affinity(
	int irq,
	struct hal_cpu_mask *requested,
	struct hal_cpu_mask *effective);

/*
 * Set the trigger mode and polarity of a numbered IRQ.
 *
 * The IRQ must be masked while its configuration is changed.
 *
 *  irq      ... IRQ number.
 *  trigger  ... HAL_IRQ_TRIGGER_EDGE or HAL_IRQ_TRIGGER_LEVEL.
 *  polarity ... HAL_IRQ_POLARITY_HIGH or HAL_IRQ_POLARITY_LOW.
 *
 * Returns HAL_ERR_UNSUPPORTED if the interrupt controller cannot
 * represent the requested configuration, HAL_ERR_INVALID if the IRQ
 * number is out of range or a value is not valid, and HAL_ERR_BUSY if
 * the line is not masked or an interrupt is being delivered.
 */
int
hal_irq_set_mode(
	int irq,
	int trigger,
	int polarity);

/*
 * Arm or disarm a numbered IRQ as a wake source of a system sleep.
 *
 * An armed IRQ stays delivered while hal_irq_suspend() holds the others
 * masked.  The setting is kept until it is changed and outlives any
 * number of suspensions; it changes nothing at runtime.  The kernel arms
 * the IRQs whose devices may wake the system (the ACPI SCI, a wake
 * device's line) and no other.  The IRQ's own mask (hal_irq_mask) is
 * separate: an armed IRQ that the kernel keeps masked does not wake.
 *
 *  irq    ... a numbered or message-signalled IRQ.
 *  enable ... true arms it, false disarms it.
 *
 * Returns HAL_OK, HAL_ERR_INVALID for an IRQ that does not exist,
 * HAL_ERR_STATE while hal_irq_suspend() is in effect, or
 * HAL_ERR_UNSUPPORTED when the controller cannot keep one IRQ delivered
 * while the others are masked.
 */
int
hal_irq_set_wake(
	int irq,
	bool enable);

/*
 * Mask every interrupt source the HAL routes system-wide, except the IRQs
 * armed by hal_irq_set_wake(), for a system sleep, until hal_irq_resume().
 *
 * It covers the numbered and the message-signalled IRQs, registered or
 * not.  It leaves alone the CPU-local sources (each CPU's periodic tick
 * and private sources, which hal_cpu_idle_suspend() quiets on its own
 * CPU) and the notifications between CPUs (hal_cpu_notify() and the HAL's
 * own cross-CPU operations), which stay delivered.
 *
 * An armed IRQ that arrives meanwhile is dispatched to its handler as at
 * runtime, on the CPU it is routed to; nothing is held back for later,
 * so its handler must be one that can run while its device is suspended
 * (the ACPI SCI's is).  A masked IRQ that arrives anyway (a message a
 * device still sends) is acknowledged and dropped, not held.  While the
 * suspension lasts, hal_irq_mask() and hal_irq_unmask() of a masked IRQ
 * change only what hal_irq_resume() puts back; of an armed IRQ they act
 * at once.  Only one suspension is held at a time.
 *
 * Returns HAL_OK, HAL_ERR_STATE when the sources are already suspended,
 * or HAL_ERR_UNSUPPORTED when the platform cannot do it; on an error
 * nothing was changed.
 */
int
hal_irq_suspend(void);

/*
 * Put back the state of every source hal_irq_suspend() changed: each IRQ
 * is delivered or masked as the kernel last asked.
 *
 * Returns HAL_OK, or HAL_ERR_STATE when the sources were not suspended.
 */
int
hal_irq_resume(void);

/*
 * Set an IRQ mask.
 */
void
hal_irq_mask(
	int irq_num);

/*
 * Clear an IRQ mask.
 */
void
hal_irq_unmask(
	int irq_num);

/*
 * Register a handler for a numbered IRQ.
 */
int
hal_irq_register(
	int irq_num,
	hal_irq_handler_t func,
	void *arg);

/*
 * Unregister a handler for a numberd IRQ.
 */
int
hal_irq_unregister(
	int irq_num,
	hal_irq_handler_t func,
	void *arg);

/*
 * Register a handler for a message-signalled logical IRQ.
 *
 * "source" is a canonical bus identity (initially "PCI SSSS:BB:DD.F").
 */
int
hal_irq_register_msi(
	const char *source,
	hal_irq_handler_t handler,
	void *handler_arg,
	int *mapped_irq,
	paddr_t *mapped_addr,
	uint32_t *mapped_event);

/*
 * Unregister a handler for a message-signalled logical IRQ.
 */
int
hal_irq_unregister_msi(
	int mapped_irq);

/*
 * Allocate the vector, architecture routing, and message for a message-signalled
 * IRQ WITHOUT attaching a driver handler.  Does NOT touch the PCI capability's MSI
 * Enable.  Until it returns HAL_OK it publishes no usable resource to the caller.
 * The allocated vector reaches a valid IRQ descriptor: an arrival while no handler
 * is attached is masked and acknowledged (irqchip ack/EOI), never dispatched
 * through a NULL handler.  mapped_addr is the MSI message DESTINATION address (not
 * a RAM CPU-physical address, nor a DMA address for a GPU page table).
 */
int
hal_irq_alloc_msi(
	const char *source,
	int *mapped_irq,
	paddr_t *mapped_addr,
	uint32_t *mapped_event);

/*
 * Attach a driver handler to a vector previously allocated by hal_irq_alloc_msi.
 * The handler and its argument must be fully initialised before this call.
 */
int
hal_irq_attach_msi(
	int mapped_irq,
	hal_irq_handler_t handler,
	void *handler_arg);

/*
 * Detach the driver handler from an hal_irq_alloc_msi vector.  On HAL_OK the
 * handler will not be called again and any invocation already started on any CPU
 * has finished, so the caller may free handler state.  It waits for the handler
 * EXECUTION only, not for work/timers the handler itself queued.  Call from a
 * sleepable context; never from IRQ context or from the handler being detached.
 */
int
hal_irq_detach_msi_sync(
	int mapped_irq,
	hal_irq_handler_t handler,
	void *handler_arg);

/*
 * Free a vector allocated by hal_irq_alloc_msi.  Its handler must be detached and
 * the caller must already have STOPPED THE SOURCE (a detached handler does not stop
 * the device from sending MSIs).  Synchronises with remaining vector/routing/pending
 * processing before the vector may be reused.
 */
int
hal_irq_free_msi(
	int mapped_irq);

/*
 * Send EOI to the IRQ controller.
 */
void
hal_irq_send_eoi(
	hal_irq_ack_t acknowledge);


/*
 * RTC
 *
 * Do not consider timers other than local scheduling ticks.
 */

/*
 * Get the local scheduling tick resolution.
 */
uint32_t
hal_rtc_get_tick_hz(void);

/*
 * Set the scheduling tick resolution of the local CPU.  A port that can
 * change the rate re-arms the tick at once, so that the next tick comes
 * no later than one new period from now (at the next multiple of the new
 * period on ports that keep a common grid), rather than whatever the old
 * period left over.
 * A port that cannot change the rate keeps its current one.  The tick
 * is not guaranteed to be delivered at exactly that rate, only at
 * around it.  The returned value is the actual tick rate that the HAL
 * will try to deliver.
 */
uint32_t
hal_rtc_set_tick_hz(
	uint32_t hz);

/*
 * Read wall-clock time as whole seconds since the Unix epoch.
 */
bool
hal_rtc_read_epoch_time(
	uint64_t *unix_seconds);

/*
 * Read a fixed-frequency monotonic counter.
 *
 * Its epoch is unspecified and only differences between samples are
 * meaningful.  On false, neither output is changed.  On true, the
 * frequency is nonzero and stable for the boot, and successful
 * operations are linearizable: a later operation never returns a
 * counter below an earlier successful operation, including across
 * CPUs.  The counter runs at that frequency through every idle state
 * the HAL enters on any CPU, hal_cpu_idle() and hal_cpu_idle_suspend()
 * included: a HAL that cannot promise this for a state does not enter
 * it (hal_cpu_idle_suspend_supported() then says HAL_ERR_UNSUPPORTED).
 * The kernel brings its tick count forward from this counter after a
 * system sleep.
 */
bool
hal_rtc_read_counter(
	uint64_t *counter,
	uint64_t *freq_hz);


/*
 * Physical RAM Allocation
 *
 *  - In some architectures such as x86, the physical RAM is divided
 *    into some regions, for example, <640KB, <1MB, 15-16MB hole, and
 *    above 16MB.
 *  - HAL manages the RAM regions. hal_pmem_alloc() just allocates a
 *    block, and it doesn't map the region to a virtual address.
 */

/*
 * Get the total RAM size.
 */
size_t
hal_pmem_get_total_size(void);

/*
 * Allocate a physical memory block.
 */
int
hal_pmem_alloc(
	size_t req_size,
	size_t req_align,
	hal_physaddr_t *block);

/*
 * Translate a physical RAM address to its kernel address.
 *
 * RAM is direct-mapped into the kernel half of the address space, so
 * this is a pure address translation and never fails for managed RAM.
 * Device memory is not direct-mapped; map it with hal_space_map_device().
 * Returns NULL for an address outside managed RAM.
 */
void *
hal_pmem_to_kernel(
	hal_physaddr_t paddr);

/*
 * Allocate a physical memory block a device can reach.
 *
 * max_paddr is the highest physical address the device can address.
 * boundary, when not zero, is a power-of-two block size the returned
 * range must not cross, for engines whose transfer counter does not
 * carry into the upper address bits.
 */
int
hal_pmem_alloc_limited(
	size_t req_size,
	size_t req_align,
	hal_physaddr_t max_paddr,
	size_t boundary,
	hal_physaddr_t *block);

/*
 * Free a physical memory block. size must be the requested size of the
 * matching allocation; a smaller size splits the block.
 */
int
hal_pmem_free(
	hal_physaddr_t *block,
	size_t size);

/*
 * Map managed RAM into kernel space a second time, without caching.
 *
 * This is for memory that a device which does not snoop the CPU caches
 * reads and writes.  The range must be page-aligned managed RAM that the
 * caller owns.  Before returning the new address the HAL writes back and
 * discards every cached line of the range, so no dirty line of the direct
 * map can later overwrite what the device or the uncached mapping stored.
 * While the uncached mapping exists the caller must not touch the range
 * through its direct-map address.  A port whose devices snoop the caches
 * need not provide it; the kernel calls it only where such devices exist.
 */
int
hal_pmem_map_uncached(
	hal_physaddr_t paddr,
	size_t size,
	void **vaddr);

/*
 * Remove a mapping made by hal_pmem_map_uncached().
 *
 * The range is afterwards reachable through the direct map only, and the
 * HAL discards its cached lines so the direct map reads what is in RAM.
 */
int
hal_pmem_unmap_uncached(
	void *vaddr,
	size_t size);


/*
 * Space
 *
 *  - In our design, kernels cannot access to page tables directly.
 *  - "Space" abstracts physical to virtual memory mapping.
 *  - A space is for a user process memory space.
 *  - There is the sole kernel space. (address where the MSB is set)
 */

/*
 * Shared system-address selector.  Every user space created by the HAL
 * contains the same architecture-defined system half; this value names that
 * common mapping for system-space operations and is not a detachable task
 * address space.
 */
#define HAL_SPACE_SYS	(NULL)

/*
 * Address space handle.
 */
typedef void *hal_space_t;

/*
 * Page attributes.
 */
#define HAL_SPACE_NONE			(0)
#define HAL_SPACE_READ			(1)
#define HAL_SPACE_WRITE			(2)
#define HAL_SPACE_EXEC			(4)
#define HAL_SPACE_NOCACHE		(8)
#define HAL_SPACE_WRITETHRU		(16)
#define HAL_SPACE_DEVICE		(32)
/*
 * Request a write-combining mapping.  Unsupported or conflicting requests must not
 * be silently accepted; any compatibility fallback is selected explicitly by the
 * caller (e.g. the Linux-parity ioremap layer), not by the HAL.
 */
#define HAL_SPACE_WC			(64)
/*
 * Hint for an executable mapping: the instruction stream of these frames is
 * already in step with their contents.
 *
 * The caller sets it only when, for every frame of the range, the contents
 * have not changed since some earlier hal_space_map() or hal_space_prot()
 * made the frame executable in any space.  Contents change through a store
 * by any CPU through any mapping, including the direct map, or through
 * device DMA.
 *
 * A port whose synchronization of a frame holds for every address the frame
 * is later fetched through (instruction caches indexed and tagged by
 * physical address, or a synchronization that invalidates every instruction
 * cache whole), or that synchronizes instruction fetch with every such
 * change, may then skip the instruction stream synchronization it would do
 * for the new translation.
 * Any other port ignores it and synchronizes as without the hint.
 *
 * It is a hint only: it never adds a permission and is not stored with the
 * mapping.  It means nothing without HAL_SPACE_EXEC, and the port ignores it
 * with HAL_SPACE_DEVICE.
 */
#define HAL_SPACE_ISYNCED		(128)

#define HAL_SPACE_PAGE_PRESENT		0x01U
#define HAL_SPACE_PAGE_ACCESSED		0x02U
#define HAL_SPACE_PAGE_DIRTY		0x04U

/*
 * Create a user space containing the shared system mapping.
 */
hal_space_t
hal_space_create(void);

/*
 * Destroy a user space.  The generic kernel must first retire every owning
 * task and ensure that no CPU selects the space.  HAL implementations close
 * hardware translation windows, but never change task ownership implicitly.
 */
void
hal_space_destroy(
	hal_space_t space);

/*
 * Select a user space on the current CPU; HAL_SPACE_SYS selects only system.
 */
void
hal_space_switch(
	hal_space_t space);

/*
 * Map an address and complete any required TLB synchronization.
 *
 * A mapping with HAL_SPACE_EXEC is coherent with instruction fetch when the
 * call returns: the port synchronizes the instruction stream for the frames,
 * unless HAL_SPACE_ISYNCED lets it skip that.  hal_space_prot() does the
 * same when it adds HAL_SPACE_EXEC.
 *
 * Ordinary user mappings require managed RAM. HAL_SPACE_DEVICE explicitly
 * requests caller-authorized device pages: the caller retains the backing
 * through unmap, and the port must reject execution and cached RAM aliases.
 * Protection changes preserve this device classification and cache policy.
 * A port may report HAL_ERR_UNSUPPORTED when device user mappings are absent.
 */
int
hal_space_map(
	hal_space_t space,
	void *vaddr,
	hal_physaddr_t paddr,
	size_t size,
	uint32_t attr);

/*
 * Unmap an address and complete any required TLB synchronization.
 *
 * Page-table pages of a user space are bounded by what it maps: when
 * hal_space_unmap() returns, and when hal_space_map() returns, whether it
 * succeeded or failed, every non-root page-table page of the space maps at
 * least one present page through its subtree.  A table emptied by the call
 * is released before the call returns (after its stale translations are
 * gone).  The kernel reserves page-table memory from this bound; a port
 * that keeps empty tables, or the records that describe them, breaks the
 * kernel's memory commitment.
 */
int
hal_space_unmap(
	hal_space_t space,
	void *vaddr,
	size_t size);

/*
 * Map a device physical range into kernel space.
 *
 * RAM is direct-mapped and needs no call; device memory is not. The
 * HAL owns the kernel window used for device mappings, so the caller
 * receives the address the HAL chose. attr is the OR of HAL_SPACE_*.
 */
int
hal_space_map_device(
	hal_physaddr_t paddr,
	size_t size,
	uint32_t attr,
	void **vaddr);

/*
 * Remove a mapping made by hal_space_map_device().
 */
int
hal_space_unmap_device(
	void *vaddr,
	size_t size);

/*
 * Change protection and complete any required TLB synchronization.
 */
int
hal_space_prot(
	hal_space_t space,
	void *vaddr,
	size_t size,
	uint32_t attr);

/*
 * XXX: Should be renamed to  hal_space_prot_with_query_flags() ??
 *
 * Change the protection of a mapped user range, as hal_space_prot() does,
 * and report whether its pages were accessed or written.
 *
 * Atomically publish a protection change, complete every required remote TLB
 * invalidation, and then report the access/dirty state accumulated by the old
 * translations.  flags is the OR of HAL_SPACE_PAGE_* for the complete range.
 * In particular, removing HAL_SPACE_WRITE observes stores made through stale
 * TLB entries before the shootdown acknowledgement.  Callers may therefore use
 * this operation as the write-revoke boundary before page writeback.
 *
 * space is a user space, never HAL_SPACE_SYS, and every page of the range
 * must be mapped.  attr is the OR of HAL_SPACE_* and names at least one of
 * HAL_SPACE_READ, HAL_SPACE_WRITE and HAL_SPACE_EXEC.  HAL_SPACE_WRITE
 * together with HAL_SPACE_EXEC is accepted on managed RAM, as by
 * hal_space_map(): which user memory may be writable and executable at
 * once is the kernel's decision.  flags may be NULL when the caller wants
 * no report.  The accessed and dirty state is not cleared;
 * hal_space_clear_flags() clears it.  x86_64 reports the hardware
 * accessed and dirty bits.  arm64 and riscv64 do not read them: a mapped
 * page counts as accessed, and a page counts as dirty while it is, or has
 * been since it was last cleaned, writable.
 *
 * Returns HAL_OK; HAL_ERR_INVALID for HAL_SPACE_SYS, a range outside user
 * space, or a range with a page unmapped; HAL_ERR_INVALID or
 * HAL_ERR_UNSUPPORTED for attr the port cannot give those pages; or
 * HAL_ERR_STATE for a space that is not live or is being destroyed.  These
 * errors are found before any page of the range is changed.
 */
int
hal_space_prot_query(
	hal_space_t space,
	void *vaddr,
	size_t size,
	uint32_t attr,
	uint32_t *flags);

/*
 * XXX: Should be renamed to  hal_space_query_flags() ??
 *
 * Report whether one user page is mapped, accessed and dirty.
 *
 * *flags receives the OR of HAL_SPACE_PAGE_* for the page at vaddr; an
 * unmapped page reports 0.  Nothing is changed and no TLB is invalidated.
 * As with hal_space_prot_query(), x86_64 reports the hardware accessed
 * and dirty bits, while arm64 and riscv64 report a mapped page as
 * accessed and report the software dirty state.
 *
 * Returns HAL_OK; HAL_ERR_INVALID for HAL_SPACE_SYS, a NULL flags or an
 * address outside user space; or HAL_ERR_STATE for a space that is not
 * live or is being destroyed.
 */
int
hal_space_query(
	hal_space_t space,
	void *vaddr,
	uint32_t *flags);

/*
 * XXX: Should be renamed??
 *
 * Clear the accessed or dirty state of one mapped user page.
 *
 * flags is the OR of HAL_SPACE_PAGE_ACCESSED and HAL_SPACE_PAGE_DIRTY to
 * clear; the TLB entries for the page are then invalidated on the CPUs
 * that may hold them.  x86_64 clears the hardware bits as asked.  arm64
 * and riscv64 track no access, so clearing HAL_SPACE_PAGE_ACCESSED does
 * nothing there, and they clear HAL_SPACE_PAGE_DIRTY only when the page
 * is no longer writable, since a writable page may be written at any
 * moment; otherwise the page stays dirty and HAL_OK is still returned.
 *
 * Returns HAL_OK; HAL_ERR_INVALID for HAL_SPACE_SYS, an address outside
 * user space, flags other than those two, or an unmapped page; or
 * HAL_ERR_STATE for a space that is not live or is being destroyed.
 */
int
hal_space_clear_flags(
	hal_space_t space,
	void *vaddr,
	uint32_t flags);

/*
 * Flush TLBs.
 *
 * - If the kernel space is specified by space == NULL, do TLB
 *   shootdown and flush corresponding TLBs on all processors.
 * - If a user space is specified, do TLB shootdown and user space
 *   TLBs will be flushed on all processors where currently selecting
 *   the specified user space.
 */
void
hal_space_flush_tlb(
	hal_space_t space);

/*
 * Flush TLBs only for the spcified range.
 */
void
hal_space_flush_tlb_range(
	hal_space_t space,
	void *vaddr,
	size_t size);

/*
 * Get the page size.
 *
 *  - level > 1 means a large page size.
 */
size_t
hal_space_get_page_size(
	int level);

/*
 * Get the rage of user space virtual address.
 */
void
hal_space_get_user_range(
	uintptr_t *minimum,
	uintptr_t *limit);


/*
 * Task
 *
 * In our HAL design, kernels cannot access to CPU contexts
 * directly. HAL provides abstracted operations on CPU contexts as
 * "tasks". Kernels have to implement processes, threads, and
 * scheduling using "tasks" and "spaces".
 */

/*
 * Task handle.
 */
typedef void *hal_task_t;

/*
 * Wrap the calling CPU's current context as that CPU's initial task.
 * Returns the new task, or NULL when the task record cannot be
 * allocated.  Every CPU calls this once, the boot CPU from the kernel
 * and each secondary CPU from its own HAL bring-up.
 */
hal_task_t
hal_task_create_for_init_context(void);

/*
 * Create a task.
 */
hal_task_t
hal_task_create(
	hal_space_t space,
	void (*start)(void *p),
	void *arg,
	void *user_stack_pointer);

/*
 * Destroy a task.
 */
void
hal_task_destroy(
	hal_task_t t);

/*
 * Switch to a task.
 */
void
hal_task_context_switch(
	hal_task_t t);

/*
 * Create a child task that returns to user where the current task will,
 * for fork().
 *
 * Duplicate/replace the active return-to-user context.  These
 * operations are valid only while the current task is handling a user
 * system call.
 *
 * The child runs in child_space, which must be a user space.  It gets a
 * copy of the current task's user registers with child_syscall_result in
 * the system call return register, a copy of its floating-point state,
 * and the same TLS base.  The child does not run until the kernel
 * switches to it with hal_task_context_switch(); the current task is not
 * changed.
 *
 * Returns the child, or NULL when there is no current task or user
 * frame, when child_space is HAL_SPACE_SYS, or when the task cannot be
 * created.
 */
hal_task_t
hal_task_fork_current(
	hal_space_t child_space,
	intptr_t child_syscall_result);

/*
 * Replace the current task's user program, for execve().
 *
 * Valid only while the current task is handling a user system call.  The
 * return to user enters entry with user_stack_pointer as its stack and
 * every other user register cleared, in new_space, which becomes the
 * task's space and is selected on this CPU.  The TLS base is reset to 0,
 * the floating-point state to its initial value, and the saved signal
 * contexts of hal_task_signal_enter() are dropped.  The old space is
 * neither changed nor destroyed; that is left to the caller.
 *
 * Returns 0, or -1 without changing anything when
 * hal_task_exec_validate() refuses the same arguments.
 */
int
hal_task_exec_current(
	hal_space_t new_space,
	uintptr_t entry,
	uintptr_t user_stack_pointer);

/*
 * Check, without changing anything, that hal_task_exec_current() would
 * accept these arguments.
 *
 * The kernel calls it before the point after which an exec cannot be
 * undone, so that hal_task_exec_current() cannot fail afterwards.  It
 * requires a current task with a user frame, a new_space other than
 * HAL_SPACE_SYS, and a nonzero entry and user_stack_pointer.
 *
 * Returns 0 when they are accepted, or -1.
 */
int
hal_task_exec_validate(
	hal_space_t new_space,
	uintptr_t entry,
	uintptr_t user_stack_pointer);

/*
 * Return the active return-to-user stack pointer.
 */
uintptr_t
hal_task_get_user_stack(void);

/*
 * Read the active return-to-user program counter, stack pointer and
 * return value.
 */
int
hal_task_get_user_context(
	uintptr_t *pc,
	uintptr_t *stack_pointer,
	intptr_t *return_value);

/*
 * Make the current task's return to user enter a signal handler.
 *
 * Valid only while the current task has an active return-to-user frame
 * (a system call, fault or interrupt from user mode).  The interrupted
 * user registers and floating-point state are saved in the task under
 * token, up to HAL_SIGNAL_NEST_MAX nested handlers, and the frame is
 * rewritten to call handler(signo, siginfo, ucontext) on stack, where the
 * kernel has already written the signal frame.  On arm64 and riscv64
 * restorer becomes the handler's return address register; on x86_64 and
 * i386 the handler returns through the restorer address the kernel
 * stored at stack, and restorer is not used.
 *
 * Returns 0, or -1 without changing anything when there is no user
 * frame, the nesting is full, or handler, stack or token is 0.
 */
int
hal_task_signal_enter(
	uintptr_t handler,
	uintptr_t stack,
	int signo,
	uintptr_t siginfo,
	uintptr_t ucontext,
	uintptr_t restorer,
	uint32_t token);

/*
 * Restore the user context that the innermost signal handler interrupted.
 *
 * Valid only while the current task handles the system call by which a
 * handler returns.  token must be the one given to the innermost
 * hal_task_signal_enter().  The saved user registers and floating-point
 * state replace the active frame, so the return to user resumes the
 * interrupted code, and *return_value receives the restored system call
 * return register, so that the system call can return that value and
 * leave the register as it was.
 *
 * Returns 0, or -1 without changing anything when there is no user
 * frame, return_value is NULL, no handler is active, or token is 0 or
 * not the innermost handler's.
 */
int
hal_task_signal_return(
	uint32_t token,
	intptr_t *return_value);

/*
 * Forget the user context that the innermost signal handler interrupted,
 * without restoring it.
 *
 * For a handler that the program left by longjmp() instead of returning:
 * nothing it saved is ever resumed.  token must be the one given to the
 * innermost hal_task_signal_enter().  The saved user registers and
 * floating-point state of that handler are dropped, and the one below it
 * becomes the innermost; the active frame and the live floating-point
 * state are not changed.  Valid only for the current task, while it has
 * an active return-to-user frame.
 *
 * Returns 0, or -1 without changing anything when there is no user
 * frame, no handler is active, or token is 0 or not the innermost
 * handler's.
 */
int
hal_task_signal_discard(
	uint32_t token);

/*
 * Get the current task.
 */
hal_task_t
hal_task_get_current(void);

/*
 * Set user TLS.
 */
void
hal_task_set_tls(
	hal_task_t t,
	uintptr_t value);

/*
 * Get user TLS.
 */
uintptr_t
hal_task_get_tls(
	hal_task_t t);

/*
 * Opaque kernel ownership link.  HAL stores but never dereferences it.
 */
void
hal_task_set_private(
	hal_task_t t,
	void *private_data);

void *
hal_task_get_private(
	hal_task_t t);

hal_space_t
hal_task_get_space(
	hal_task_t t);

int
hal_task_transfer(
	hal_task_t task,
	hal_cpu_id_t target_cpu);


/*
 * The register sets belong to the architecture, which defines them in its
 * own header.  The tags are named here so that an architecture which has
 * not defined them yet still agrees with these declarations.
 */
struct hal_gpregs;
struct hal_fpregs;
struct hal_vregs;

/*
 * Debugging a task
 *
 * The registers of a task that is not running are read and written through
 * these.  The layout of each set belongs to the architecture, which is why
 * the structures are declared in its own header; a caller that has to name
 * a register copies the set into a form of its own rather than passing this
 * one outward.
 */
int
hal_task_get_user_gpregs(
	hal_task_t task,
	struct hal_gpregs *registers);

int
hal_task_set_user_gpregs(
	hal_task_t task,
	const struct hal_gpregs *registers);

int
hal_task_get_user_fpregs(
	hal_task_t task,
	struct hal_fpregs *registers);

int
hal_task_set_user_fpregs(
	hal_task_t task,
	const struct hal_fpregs *registers);

int
hal_task_get_user_vregs(
	hal_task_t task,
	struct hal_vregs *registers);

int
hal_task_set_user_vregs(
	hal_task_t task,
	const struct hal_vregs *registers);

/*
 * Ask that a task execute one instruction and then trap, reported as
 * HAL_TRAP_CAUSE_SINGLE_STEP.  This is a property of the task rather than
 * of the call that resumes it, because a debugger steps one thread while
 * the others run.  An architecture with no step facility of its own
 * arranges the same observable behaviour by other means: where the next
 * instruction ends is something only the architecture knows.
 */
int
hal_task_set_single_step(
	hal_task_t task,
	int enable);

int
hal_task_get_single_step(
	hal_task_t task,
	int *enable);

/*
 * What a hardware debug point is watching for.
 */
enum hal_debug_kind {
	HAL_DEBUG_KIND_EXECUTE,	/* the instruction at the address */
	HAL_DEBUG_KIND_WRITE,	/* a store into the range */
	HAL_DEBUG_KIND_READ,	/* a load from the range */
	HAL_DEBUG_KIND_ACCESS	/* either a load or a store */
};

/*
 * One hardware debug point.  A length of one is what an execute point
 * uses; a data point covers length bytes from the address.
 */
struct hal_debug_point {
	uintptr_t address;
	unsigned length;
	unsigned kind;
};

/*
 * The complete set of hardware debug points the task is to run with.
 *
 * The whole set is given at once, and replaces whatever the task had,
 * because architectures divide their debug registers differently: one
 * shares four registers between instruction and data points, another
 * keeps separate banks for the two.  Expressing that in the interface
 * would make the interface wrong for the other; instead the architecture
 * is handed the set and answers whether it holds.
 *
 * What a caller may ask for at all is settled before the call, by the
 * HAL_DEBUG_ macros the architecture publishes: how many points there
 * can be, how long a data point may be, and which kinds exist.  A
 * failure here therefore means the particular combination does not fit,
 * which is the one thing those macros cannot say in advance.
 */
int
hal_task_set_debug_points(
	hal_task_t task,
	const struct hal_debug_point *points,
	unsigned count);

int
hal_task_get_debug_points(
	hal_task_t task,
	struct hal_debug_point *points,
	unsigned capacity,
	unsigned *count);


/*
 * Synchronization
 */

#define hal_compiler_barrier()	__asm__ volatile("" ::: "memory")

/*
 * Memory barrier.
 */
void
hal_mb(void);

void
hal_rmb(void);

void
hal_wmb(void);

void
hal_io_mb(void);

void
hal_io_rmb(void);

void
hal_io_wmb(void);

/*
 * Cache flush
 */
void
hal_icache_invalidate_range(
	uintptr_t addr,
	size_t size);

void
hal_dcache_clean_range(
	uintptr_t addr,
	size_t size);

void
hal_dcache_invalidate_range(
	uintptr_t addr,
	size_t size);

void
hal_dcache_clean_invalidate_range(
	uintptr_t addr,
	size_t size);

void
hal_sync_instruction_stream(
	void *addr,
	size_t size);


/*
 * I/O
 */

uint8_t
hal_io_inp8(
	uint16_t port);

uint16_t
hal_io_inp16(
	uint16_t port);

uint32_t
hal_io_inp32(
	uint16_t port);

void
hal_io_outp8(
	uint16_t port,
	uint8_t value);

void
hal_io_outp16(
	uint16_t port,
	uint16_t value);

void
hal_io_outp32(
	uint16_t port,
	uint32_t value);

uint8_t
hal_mmio_read8(
	const volatile void *addr);

uint16_t
hal_mmio_read16(
	const volatile void *addr);

uint32_t
hal_mmio_read32(
	const volatile void *addr);

uint64_t
hal_mmio_read64(
	const volatile void *addr);

void
hal_mmio_write8(
	volatile void *addr,
	uint8_t value);

void
hal_mmio_write16(
	volatile void *addr,
	uint16_t value);

void
hal_mmio_write32(
	volatile void *addr,
	uint32_t value);

void
hal_mmio_write64(
	volatile void *addr,
	uint64_t value);


/*
 * Misc
 */

/*
 * Return an architecture-specific boot handoff object by name.  The
 * returned object remains owned by HAL.  Unknown or unavailable
 * handoffs return NULL.
 */
void *
hal_get_arch_handoff(
	const char *name);

/*
 * Do system reset for a reboot.
 */
void
hal_reset(void);

/*
 * Do system power off.
 */
void
hal_poweroff(void);

/*
 * Halt for a kernel panic.
 */
void
hal_panic(void);


/*
 * Fill a buffer from a platform cryptographic entropy source. Ports which
 * have no such source return false. Buffer contents are unspecified when the
 * function returns false.
 */
bool
hal_entropy_fill(
	void *buffer,
	size_t size);


/*
 * Memory Usage 
 */

struct hal_memstat {
	size_t physical_total;
	size_t physical_reserved;
	size_t physical_allocated;
	size_t physical_free;

	size_t task_stack_bytes;
	uint32_t task_count;

	uint32_t space_count;
	uint32_t page_table_count;

	/* Optional boot-range observations. Zero validity means unavailable. */
	uint32_t boot_ranges_valid;
	uint32_t boot_range_count;
	uint64_t boot_usable_bytes;
	uint64_t boot_highest_end;
	uint64_t boot_usable_highest_end;
	uint64_t boot_reclaim_bytes;
	uint32_t boot_memory_source;

	uint64_t direct_mapped_bytes;

	uint64_t allocator_initial_bytes;
	uint64_t allocator_metadata_bytes;
	uint64_t allocator_scan_words;
	uint64_t allocator_max_extent_scan_words;
	uint64_t allocator_max_irqoff_cycles;
};

/*
 * Get the memory usage statistics.
 */
void
hal_get_memstat(
	struct hal_memstat *stat);


/*
 * Kernel-side Entrypoints
 */

/*
 * Syscall arguments.
 */
#define HAL_SYSCALL_ARGS		(6)

/*
 * Signal nest.
 */
#define HAL_SIGNAL_NEST_MAX		(8)

/*
 * Trap cause.
 */
enum hal_trap_cause {
	HAL_TRAP_CAUSE_PAGE_FAULT,
	HAL_TRAP_CAUSE_ILLEGAL_INSN,
	HAL_TRAP_CAUSE_BREAKPOINT,
	HAL_TRAP_CAUSE_ALIGNMENT,
	HAL_TRAP_CAUSE_MACHINE_CHECK,
	HAL_TRAP_CAUSE_ARITHMETIC,
	HAL_TRAP_CAUSE_PROTECTION,

	/*
	 * A task that was asked to take one instruction has taken it.
	 */
	HAL_TRAP_CAUSE_SINGLE_STEP,

	/*
	 * A hardware debug point matched.  The trap mode says whether it
	 * matched an instruction, a load or a store, and the address is the
	 * one that matched; which register held it is the architecture's
	 * own business and is not reported.
	 */
	HAL_TRAP_CAUSE_DEBUG_POINT,

	HAL_TRAP_CAUSE_OTHER
};

/*
 * Trap mode.
 */
enum hal_trap_mode {
	HAL_TRAP_MODE_READ,
	HAL_TRAP_MODE_WRITE,
	HAL_TRAP_MODE_EXEC,
	HAL_TRAP_MODE_NONE
};

/*
 * Trap return.
 */
enum hal_trap_ret {
	HAL_TRAP_RET_SUCCESS,
	HAL_TRAP_RET_FAILED
};

/*
 * Entrypoint for the primary CPU.
 */
void
kernel_entry(
	const void *handoff);

/*
 * Entrypoint for the secondary CPUs.
 */
void
kernel_secondary_entry(
	hal_cpu_id_t cpu);

/*
 * Yield the current task while keeping it runnable.
 *
 * - This function must not be called from the kernel.
 */
void
kernel_yield_task(void);

/*
 * Do "wait" behavior of the wait/notify protocol.
 *
 * - This function must not be called from the kernel.
 */
void
kernel_wait_task(void);

/*
 * Do "notify" behavior of the wait/notify protocol for other tasks.
 *
 * - This function must not be called from the kernel.
 */
void
kernel_notify_task(
	hal_task_t task);

/*
 * Scheduling timer callback.
 */
void
kernel_timer_handler(
	hal_cpu_id_t cpu,
	hal_irq_ack_t acknowledge);

/*
 * IPI handler callback.
 */
void
kernel_cpu_notify_handler(
	hal_cpu_id_t cpu,
	hal_irq_ack_t acknowledge);

/*
 * System call entry.
 *
 * The HAL installs the active return-to-user frame and calls this
 * with local IRQs masked.  The generic kernel owns any interruptible
 * syscall window and returns with local IRQs masked so the HAL can
 * commit the saved frame atomically.
 */
intptr_t
kernel_syscall_handler(
	uint32_t number,
	const uintptr_t args[HAL_SYSCALL_ARGS]);

/*
 * User fault entry.
 *
 * A user frame is active and local IRQs are masked on entry and
 * normal return.  The generic kernel owns fault accounting and any
 * interruptible fault-resolution window.
 */
int
kernel_user_fault_handler(
	enum hal_trap_cause cause,
	enum hal_trap_mode mode,
	uintptr_t pc,
	uintptr_t address,
	uintptr_t vector,
	uintptr_t error_code);

/*
 * System fault entry.
 *
 * Supervisor fault entry.  No user frame is published and the HAL
 * keeps its own saved frame.  SUCCESS resumes the interrupted kernel
 * code. FAILED leaves the register diagnostics and the stop to the
 * HAL.
 */
int
kernel_sys_fault_handler(
	enum hal_trap_cause cause,
	enum hal_trap_mode mode,
	uintptr_t pc,
	uintptr_t address,
	uintptr_t vector,
	uintptr_t error_code);

/*
 * Finish a fatal stop.
 *
 * hal_fatal(), hal_assert() and every other stop of the HAL for a
 * condition it cannot continue from call this as their last step once
 * kernel_entry() has been called: the HAL has printed its report and
 * disabled interrupts on the calling CPU, and has asked every other CPU
 * that is up to stop as hal_cpu_panic_all() asks (on x86_64 by NMI).
 * Only the first CPU to stop calls it; a CPU that stops while another is
 * stopping parks itself without calling it.  file, line and message are
 * those of the stop (message is never NULL).  The kernel decides whether
 * the machine stays stopped (it then calls hal_cpu_park()) or is reset;
 * it does not return.  Before kernel_entry() the HAL halts as it did.
 */
_Noreturn void
kernel_fatal_handler(
	const char *file,
	int line,
	const char *message);

/*
 * Called once on the way back to user mode, after a system call, a
 * fault or an interrupt has been handled.
 *
 * This is the kernel's last chance to act on the returning task, so it
 * applies pending signals, stop requests and exit here. The user frame
 * is still attached and may be changed. Local IRQs are masked on entry
 * and must be masked again on return, but the kernel may enable them
 * while it works. Any interrupt source has already been quiesced and
 * acknowledged by the HAL.
 */
void
kernel_user_return_handler(void);

/*
 * Kernel console output, or NULL until the kernel console exists.
 *
 * The kernel publishes this with a RELEASE store once its console can
 * draw. hal_putc() reads it with ACQUIRE and delegates when it is set.
 * It is called from interrupt context and from panic, so it must not
 * sleep and must take only IRQ-safe locks.
 */
extern void (*kernel_putc)(int c);

/*
 * Allocator. Called only after the invocation of kernel_entry().
 */
void *kernel_alloc(size_t size);

/*
 * Deallocator.
 */
void kernel_free(void *p);

#endif
