# HAL and BSP Architecture

Status: current

zedBSD enforces a clean separation between machine-independent kernel services,
architecture-dependent execution mechanisms, and board-specific peripheral/boot
bindings. This document describes the structure of the Hardware Abstraction
Layer (HAL), the two-tier Board Support Package (BSP) model, and the procedures
for porting zedBSD to new CPU architectures and new boards.

For higher-level layer boundaries and memory ownership, see
[Kernel, HAL and driver boundaries](kernel-and-hal.md).

---

## 1. Architectural Overview and Boundaries

```
+--------------------------------------------------------------------------+
|                     Userland Applications & Services                     |
+--------------------------------------------------------------------------+
                                    | System Calls (syscall / ecall / svc)
+--------------------------------------------------------------------------+
|                        Generic Kernel (src/kern/)                        |
|   VFS, Process/Thread Lifecycle, Scheduler, POSIX Semantics, Networking   |
+--------------------------------------------------------------------------+
            |                                           |
            | kern_platform_*                           | hal_*
            v                                           v
+-------------------------------+   +--------------------------------------+
|  Kernel Platform Unit         |   |  Hardware Abstraction Layer (HAL)   |
|  src/kern/platform/<board>.c  |   |  src/hal/<arch>/                     |
|  - Boot disk discovery        |   |  - MMU & Page tables (space.c)       |
|  - Bus probing (PCI, ACPI, DT)|   |  - Context switch & Tasks (task.c)   |
|  - Console input & devfs hook |   |  - Traps & Interrupt dispatch (int.c)|
|  - Board power & reset hooks  |   |  - SMP & IPI routing (smp.c)         |
+-------------------------------+   |  - Early C runtime & console (cons.c)|
            |                       +--------------------------------------+
            |                                           |
            +--------------------+                      | Low-level HW
                                 v                      v
                    +--------------------------------------+
                    |  HAL Board Support Package (BSP)     |
                    |  src/hal/<arch>/bsp-<board>/         |
                    |  - Early UART / GOP text console     |
                    |  - PIC / LAPIC / GIC / PLIC setup    |
                    |  - Firmware handoff (FDT / ACPI)     |
                    +--------------------------------------+
```

The system organizes hardware support across three decoupled layers:

1. **CPU Architecture Layer (`src/hal/<arch>/`)**:
   Implements the ISA-level hardware mechanisms: processor execution modes, MMU
   page table formats, context switching, CPU register save/restore, interrupt/trap
   trampolines, atomic operations, cache control, and memory barriers.
   Public interfaces are declared in [`include/hal/hal.h`](../../include/hal/hal.h) and
   [`include/hal/arch.h`](../../include/hal/arch.h).

2. **HAL Board Support Package (`src/hal/<arch>/bsp-<board>/`)**:
   Implements pre-kernel board bring-up under the CPU architecture directory:
   locating and parsing firmware tables (ACPI, Flattened Device Tree), bringing up
   the early UART or GOP framebuffer console, initializing the primary interrupt
   controller (x86 APIC, ARM GIC, RISC-V PLIC), and calibrating the system timer.

3. **Kernel Platform Unit (`src/kern/platform/<board>.c`)**:
   Implements the kernel's platform contract declared in
   [`include/kern/platform.h`](../../include/kern/platform.h). Each supported
   board has exactly one translation unit in `src/kern/platform/`. It bridges the
   generic kernel to board devices: locating the boot storage medium, probing
   platform buses, wiring up console input devices, and orchestrating system halt,
   poweroff, and reboot.

---

## 2. HAL Architecture & Subsystems

The HAL interface in [`include/hal/hal.h`](../../include/hal/hal.h) exposes
primitive mechanisms to the generic kernel without imposing kernel policy.

### 2.1 Early Runtime & Logging

- **HAL C Runtime**: Low-dependency string and memory routines (`hal_strlen`,
  `hal_memset`, `hal_memcpy`). Used only in the HAL and early kernel setup.
- **Early Console**: `hal_putchar()`, `hal_putc()`, `hal_puts()`, and `hal_printf()`.
  Before the kernel console is ready, writes go to the early hardware UART or
  firmware framebuffer. Once the kernel's console publishes its drawing routine
  (`kern_log_console_publish()`), `kernel_putc` is the kernel log's entry for the
  HAL's characters: every character goes into a line of its CPU (no lock is
  waited for, so it works from a fault or a non-maskable interrupt), and the
  complete line reaches the log buffer, whether the log is quiet or not. The
  screen shows the character unless the log is quiet, drawn by a second routine
  of the console that the console publishes for the HAL's characters (a console
  without one draws them with its first routine): it never waits for a lock this
  CPU holds, waits for another CPU's for a bounded time only (tens of
  milliseconds), and wakes no observer, so the character is not drawn when this CPU
  was inside the console when the fault or NMI came in, or when another CPU kept the
  console for the whole wait. The ring always has the character; on the PC/AT the
  serial line has it too.
  The kernel's own records
  and text that is not the HAL's (a fatal stop's text, a terminal's output with
  no screen) draw through the same routine without being recorded again.
  On arm64 and riscv64 the early console keeps a grid of text cells and, once a
  board has given it a framebuffer, draws it with the same layout, characters and
  colours as the loader's text screen and the kernel's console
  ([text-draw](../../src/drivers/generic/text-draw.h)): the screen turns white
  with the lines so far, and the grid moves up eight rows at a time. The
  kernel's console takes the screen over from
  `hal_get_arch_handoff("early.text")`, a copy of the cells, the cursor and the
  grid's place ([early-text](../../src/drivers/generic/early-text.h)); when the
  copy describes the grid it would lay, it goes on from it without painting the
  screen again. A quiet boot (`kmsg=quiet`) keeps the early console off the
  framebuffer from the moment it has one: the screen stays black while the
  serial line and the grid go on, there is no copy, and a HAL stop before the
  kernel's console is published paints the screen white with the whole grid
  first, so that the stop and the lines before it can be read.
  On the PC/AT, what the early console printed before the handover is kept in a
  copy that the kernel adds to the log once (`hal_get_arch_handoff("pcat.console-log")`).
  On the PC/AT, `hal_get_arch_handoff("uefi.runtime-status")` is a 64-bit word that says why the kernel has no UEFI runtime services, and is returned whether or not it has them: the loader's status in the low 32 bits, why the HAL dropped runtime services the loader had moved in bits 32 to 39, and the top bit set when the boot carried a runtime part at all. The kernel turns it into a sentence in its log.
  The early console draws as the loader's text screen looks: up to 80x34 cells of the Gallant 12x22 characters (at twice their size on a screen of 1920x1320 or more) in the middle of a white screen, or 8x16 characters where 80 columns of Gallant do not fit, and 80x25 in VGA text memory without a framebuffer ([text-draw](../../src/drivers/generic/text-draw.h), shared with the kernel's console). Its grid (its cells, cursor, the place of the grid and the framebuffer it draws on) is handed over as `pcat.early-screen`, a record that keeps changing while the early console prints and is read through its sequence; the kernel's text console lays the same grid and goes on from it without clearing the screen. A fatal report before the handover paints the whole screen once before it prints.
  On a UEFI boot the early console takes the loader's text screen over when the loader's bootstrap block holds its record at offset 0xa200 (`struct zbl6_text_screen` in [amd64-handoff.h](../../bootloader/include/amd64-handoff.h): the grid, the cursor, the framebuffer and the characters, with a checksum). The HAL copies it before it switches page tables and uses it only when every field and character matches the framebuffer and the grid it would draw ([handoff validation](../../src/hal/x86_64/bsp-pcat/handoff-validation.c)): it then keeps the loader's pixels, painting over only the progress marks at the top right, and goes on from the loader's cursor. The UEFI loader writes it when it keeps its text screen for the kernel ([its boot screen](../../bootloader/uefi/README.md)). A loader that writes no record leaves the place zero; with no record, or one that does not match, the screen is painted white and the console starts at the top. The record never stops the boot, and it changes no handoff version, size or flag.
- **Boot messages**: the HAL's lines start with `hal: ` and read as short
  lower case English sentences, as the kernel's do (`hal: starting the HAL`,
  `hal: 32443 MiB of RAM is usable`, `hal: 16 CPUs started, timestamps agree
  (cpuid15, 2496 MHz)`, `hal: starting the kernel`). The first and the last
  line mark the start of the HAL and the hand-over to the kernel; every
  architecture prints both. Numbers are in the units a person reads (MiB, MHz);
  the exact values and the detail of each step (ACPI tables, RAM probes, timer
  windows, one result per CPU) are diagnostic records of the class `hal`: on the
  x86_64 HAL they are logged through `amd64_hal_debugf()` (declared in
  `src/hal/x86_64/debug-log.h`, not a part of the HAL interface), which keeps
  them in the log and draws them only when
  `kmsg.debug=hal` (or `all`, or `kmsg=console`) names the class. A CPU that
  fails and a step that fails are printed individually and always shown. The
  other architectures print their lines as they always did, without a class.
- **Diagnostics**: `HAL_ASSERT(expr)` and `HAL_FATAL(msg)` stop the machine with
  file and line diagnostics: the HAL prints its report, stops the other CPUs and,
  once the kernel is entered, hands the stop to the kernel
  ([Fatal stops](#28-fatal-stops-and-kernel_fatal_handler)).

### 2.2 CPU and SMP Management

- **Topology & ID**: `hal_cpu_count()` reports online CPUs; `hal_cpu_id()` returns
  the caller's logical CPU ID (`0` to `HAL_CPU_MAX - 1`).
- **Inter-Processor Interrupts (IPI)**: `hal_cpu_notify(cpu)` and `hal_cpu_notify_mask(mask)`
  send an IPI to target cores to process rescheduled threads or TLB shootdowns.
  Target cores invoke `kernel_ipi_entry()`.
- **Power Management & Idle**: `hal_cpu_idle_suspend()` enters the deepest safe
  low-power sleep state until an interrupt arrives.
- **Secondary CPU Bootstrapping**: Secondary cores are initialized by the HAL and
  wait in an architectural park/trampoline until kicked by the primary core. When
  released, secondary cores enter `kernel_secondary_entry(cpu_id)`.

### 2.3 Interrupts and Exception Routing

- **State Flags**: `hal_irq_disable()` and `hal_irq_enable()` control interrupt
  delivery on the calling core.
- **Vector Registration**:
  - `hal_irq_register(irq, handler, ctx)`: Registers a line-based interrupt. A line
    holds one handler; on every port but i386, registering a second one returns
    `HAL_ERR_BUSY` until the first is unregistered. i386 replaces the handler.
  - `hal_irq_mask(irq)` / `hal_irq_unmask(irq)`: Masks/unmasks line interrupts at
    the controller.
  - `hal_irq_set_trigger(irq, trigger, polarity)`: Configures level/edge and
    active-high/low polarity.
  - `hal_irq_eoi(ack)`: Sends End of Interrupt acknowledgment to the hardware.
- **Message-Signaled Interrupts (MSI / MSI-X)**:
  `hal_irq_alloc_msi()`, `hal_irq_attach_msi()`, and `hal_irq_free_msi()` allocate
  interrupt vectors, target addresses, and data payloads for PCI MSI devices.
- **System Traps**: Hardware exceptions (page faults, division by zero, invalid
  opcodes) and system calls enter through assembly entrypoints (`trap.S`) and
  dispatch to `kernel_syscall()`, `kernel_user_fault()`, or `kernel_system_fault()`.
- **Non-maskable interrupts (x86_64 and i386)**: An NMI is a report about the machine, not
  an exception of the code it interrupted, so it never reaches the kernel's fault
  callbacks and a process never receives a signal for it, whether it interrupted
  ring 3 or ring 0. It has its own path (`nmi.c`, with the decisions in
  `nmi-policy.c`) on a per-CPU stack, with further NMIs blocked until it returns by
  `iretq`, and that path does not enable interrupts, take a lock, sleep or switch
  threads, except that the text of a fatal NMI is printed through the HAL's console
  (see "Early Console" in section 2.1): the characters reach the screen
  by the console's try form, which is skipped when this CPU is inside the console,
  while the log's ring always keeps the text (and on the PC/AT the serial line). A stop request from a panicking CPU parks the CPU that takes it, unless
  that CPU is the one that sent it (see
  [Fatal stops](#28-fatal-stops-and-kernel_fatal_handler)). A system-error or
  I/O-channel-check latch in system control port B is fatal, because memory or a bus
  may already hold bad data. Any other NMI (a hypervisor or management controller
  request, a firmware-routed source) is only counted and noted in a per-CPU slot and
  the interrupted code resumes; the next ordinary interrupt on that CPU prints the
  note as `amd64: NMI cpu=... count=...`, the first 16 times and then once in 256.
  A kernel built with the test option `CONFIG_AMD64_NMI_TEST=y` and booted with
  `amd64.nmi-test=SECONDS,ROUNDS` sends such NMIs to itself on a schedule, to check
  this path on real hardware. The NMI path only counts the NMIs it receives, with
  atomic additions; the test hook writes its lines to the kernel log directly from the
  scheduler tick (an exception to the layering, present in test builds only).
  The i386 HAL has the same path (`i386/nmi.c`, with the same `nmi-policy.c`), minus
  the stop request, which i386 sends as an ordinary vector, and the test hook; its
  report reads `i386: NMI cpu=... count=...`.
  On i386 and the PC-98, whose atomic operations run in regions that one guard word
  serializes across CPUs, the word holds the token of the CPU in the region, so an NMI,
  machine check or fault that enters a region of its own CPU goes on without waiting for
  itself, and a path that stops the CPU for good gives the guard up first. The PC/AT
  board reads port B as above;
  the PC-98 has no status to read, so there every NMI is fatal. The other
  architectures have no NMI that the kernel uses.
- **Machine checks (x86_64 and i386)**: A machine check (vector 18) is, like the NMI,
  a report about the machine and not an exception of the code it interrupted, so a
  process never receives a signal for it and no fault callback of the kernel sees it.
  It is enabled by CR4.MCE. With the bit clear an uncorrectable machine check shuts the
  CPU down and the machine resets without leaving anything on the screen or in the log.
  On x86_64 every CPU adds the bit (`amd64_cpu_enable_mce()`) when CPUID reports the
  exception (CPUID.1:EDX bit 7), right after its interrupt table, which holds the
  machine-check gate and its stack, is loaded; the first CR4 step, the allow-list,
  never lets a firmware's own setting through, so every CPU ends with the same CR4.
  On i386 the machine-check architecture (bit 14) is needed as well, so that a Pentium
  or a K6, whose one bus-check pin boards often wire wrongly, runs as it always has.
  On x86_64 the machine check has its own path (`mce.c`, with the decisions in
  `src/hal/x86/mce-policy.c`) on a per-CPU stack, IST3, since it can arrive right
  after `SYSCALL` while the stack pointer is still the user's; the i386 HAL runs the
  same code on the kernel stack, as it has no such window. The path prints the
  faulting `cs:rip`, `MCG_STATUS`, and every bank whose `MCi_STATUS` has VAL set (with
  `MCi_ADDR` and `MCi_MISC` when the status says they hold something), and then stops
  through the HAL's fatal path, so the stop is handed to `kernel_fatal_handler()` and
  follows `panic.action` (by default a reboot after the countdown), on the screen and
  in the log like any other fatal stop. When a machine check is broadcast to every CPU
  on x86_64, a CPU that finds no error in its own banks waits a bounded time before
  it stops, so that a CPU that holds the error can take the stop and print it first;
  the console output of the CPUs is serialized. On i386 the lines of the CPUs of an
  SMP machine can be mixed, since the console output is not serialized there. It
  always stops, and never tries to continue. The bank registers are not cleared, so
  the record survives a warm reset; a status left from before the reset is shown
  beside a new one in a later report, and the boot log tells which banks hold one:
  its one line (`hal: MCE ...`) has the number of banks, which
  banks the firmware enabled (`ctl_mask`) and which hold an error already
  (`val_mask`); on x86_64 it also has the CR4 the CPU runs with. This is read only.
  Writing `MCG_CTL` and `MCi_CTL`, and reporting corrected errors, are not done.
  The other architectures have no machine check that the kernel uses.

### 2.4 Virtual Memory and Address Spaces (`hal_space_*`)

The HAL manages page tables and hardware address translations:
- **Address Space Lifecycle**:
  - `hal_space_create()`: Creates a new user address space sharing the global
    kernel mappings.
  - `hal_space_destroy()`: Releases page table structures.
  - `hal_space_switch(space)`: Loads the page directory root (e.g. CR3 on x86_64,
    TTBR0 on ARM64, satp on RISC-V) and performs necessary TLB sync.
- **Page Operations**:
  - `hal_space_map(space, va, pa, size, attr)`: Maps virtual to physical pages
    with attributes (`HAL_PAGE_ATTR_READ`, `HAL_PAGE_ATTR_WRITE`,
    `HAL_PAGE_ATTR_EXEC`, `HAL_PAGE_ATTR_USER`).
  - `hal_space_unmap(space, va, size)`: Unmaps a virtual range.
  - **Page-table bound (port requirement).** The page-table pages of a user
    space never outlive the mappings beneath them. When `hal_space_unmap()`
    returns, and when `hal_space_map()` returns (successfully or not), every
    page-table page of the space other than its root maps at least one
    present page through its subtree. A table the call empties is released
    before the call returns, once no CPU can still walk it; the per-table
    records a port keeps (for example a `kernel_alloc()` record per table)
    go with it. The kernel's strict commit reserves page-table memory per
    address space from the union of the regions that may be mapped
    (`src/kern/vm/vm-commit-logic.c`, BUG-819), so a port that keeps empty
    tables for later reuse lets page tables grow past the reservation. A
    port may still cache tables of the kernel's own windows (kernel stacks,
    device mappings); those are charged separately by the kernel.
  - **Instruction stream (port requirement).** An executable mapping made by
    `hal_space_map()`, or made executable by `hal_space_prot()`, is coherent
    with instruction fetch when the call returns; the port synchronizes the
    frames' instruction stream through the direct map. On arm64 an
    instruction cache that is not PIPT may keep lines of the frame under
    the user address, so unless every CPU's is PIPT (or has DIC) the port
    invalidates every instruction cache whole (`IC IALLUIS`) instead of by
    the direct map's address. On riscv64 the hart orders its stores
    (`fence rw, rw`) before its own and the remote `fence.i`. `HAL_SPACE_ISYNCED`
    is a hint the kernel adds when the frames' bytes have not changed since
    an earlier executable mapping of them in any space: arm64 and riscv64
    skip the synchronization, since theirs holds for every address the
    frame is later fetched through (arm64 invalidates by address only where
    every CPU's instruction cache is PIPT, otherwise whole or not at all
    with DIC; riscv64 runs fence.i on every hart), and other ports ignore
    it. The kernel keeps the knowledge
    per page-cache page (`VM_OBJECT_PAGE_ISYNCED` in
    `include/kern/vm-object.h`): every change of the bytes drops it first,
    an executable mapping that synchronized sets it, and no hint is given
    for a page of an object that a shared writable mapping maps. Private
    pages (zero-filled, copies on write) never carry it.
  - `hal_space_map_device(pa, size, attr)`: Creates an unmanaged kernel MMIO mapping.
  - `hal_space_protect(space, va, size, attr)`: Updates page protections.
  - `hal_space_flush_tlb()` and `hal_space_flush_tlb_range()`: Invalidates TLB entries.

### 2.5 Physical Memory Management (`hal_pmem_*`)

- **Size and Allocator** (declared in `include/hal/hal.h`):
  - `hal_pmem_get_total_size()`: Reports total detected physical memory in bytes.
  - `hal_pmem_alloc(req_size, req_align, block)`: Allocates a contiguous physical
    memory block and returns its address in `*block`.
  - `hal_pmem_alloc_limited(req_size, req_align, max_paddr, boundary, block)`:
    Allocates a block a device can reach: nothing above `max_paddr`, and, when
    `boundary` is not zero, not crossing a block of that power-of-two size.
  - `hal_pmem_free(block, size)`: Frees a block; `size` is the size the matching
    allocation asked for, and a smaller size splits the block.
  - `hal_pmem_to_kernel(paddr)`: Translates a physical RAM address to its
    address in the direct-mapped kernel window.

- **Placement on arm64** (`src/hal/arm64/page.c`): the two allocators differ in
  where they look, not only in their limits.
  - `hal_pmem_alloc_limited()` (device memory, a limit and a boundary) always
    searches from the bottom of RAM up to the caller's limit.
  - `hal_pmem_alloc()` (memory only the CPUs touch) searches RAM above the first
    GiB first. On the Raspberry Pi 4 and 5 the V3D, the display and the
    firmware mailbox reach only the first GiB (their drivers ask for
    `0x3fffffff`), so kernel, user and page-cache pages are kept out of it
    while other RAM lasts.
  - When no run above the first GiB fits, `hal_pmem_alloc()` searches the first
    GiB from its top end down, away from the devices' runs that grow from the
    bottom. Device and CPU pages would otherwise share the same end, and a
    frame buffer that is freed and allocated again would find its place cut up
    by single pages. The two still meet when RAM runs out, so this makes a
    long device run likely, not certain. Once the final tables are live, on a
    machine with 1 GiB of RAM or less, all CPU pages come from the top. A run
    that fits only across the end of the first GiB is looked for last, and
    only in the pages around that end.
  - These searches run with the page lock held and interrupts off. The
    allocator remembers how far down the first GiB is full and passes occupied
    stretches a bitmap word (32 pages) at a time, so a nearly full machine
    does not read the first GiB page by page. A request for several pages
    where free pages are scattered still has to look at each of them.
  - Until `arm64_space_init()` has switched to the final tables, every
    allocation comes from the bottom: locore.S's boot tables map only the first
    GiB (`ARM64_BOOT_RAM_LIMIT`), and a board's early code writes the
    page-table pages it allocates then (the Pi 5 maps its peripherals above
    64 GiB before the switch) through that map. The space code calls
    `arm64_page_tables_live()` right after the switch, before the secondary
    CPUs start. An allocation before the switch that does not lie inside the
    boot map stops the kernel with `HAL_FATAL` instead of a silent translation
    fault before the exception vectors exist.
  - The VideoCore GPU driver sets one run of the first GiB aside once its
    engine is up (128, 256 or 384 MiB by the machine's RAM, smaller when no
    run that long is free; `buffer-pool.c`). It asks the allocator first and
    takes a buffer from the run only when that has none, so that a long-running
    desktop can still place large buffers. `hw.gpu.v3d.pool` reports the run.

### 2.6 Tasks and Context Switching (`hal_task_*`)

- **Task Lifecycle**:
  - `hal_task_create(space, entry, arg, stack, stack_size)`: Initializes a task
    context and sets up the execution frame.
  - `hal_task_destroy(task)`: Frees task-specific HAL state.
  - `hal_task_switch(prev, next)`: Saves current CPU registers and switches to the
    next task context.
- **Thread Local Storage (TLS)**:
  - `hal_task_set_tls(task, tls_ptr)` and `hal_task_get_tls(task)`.
  - The HAL writes the value into the thread-pointer register unchanged on
    x86_64, arm64 and riscv64 (`hal_task(9)`); the PowerPC layers add the
    ABI's bias. On arm64 and riscv64 the value userland installs is the ABI's
    thread pointer, and the loader and the C library keep the thread's control block
    `KERN_TLS_TCB_RESERVE` bytes below it. That conversion lives in userland
    (`kern_tls_control_from_pointer()` in `include/uapi/tls.h`), so the HAL
    and the kernel only carry the value. The placement is in
    [executable TLS](../specs/executable-tls.md).
- **Registers & Debugging**:
  - `hal_task_get_user_gpregs()` and `hal_task_set_user_gpregs()`: Access the
    user-mode register state of a task stopped after a trap or system call.
  - `hal_task_set_single_step()`: Enables single-step execution.
  - `hal_task_set_debug_points()`: Programs hardware breakpoints/watchpoints.
- **x86_64 Extended Processor State**:
  - *Enabling*: when the processor has XSAVE, every CPU runs with the same
    CR4.OSXSAVE and the same XCR0: x87, SSE and AVX, plus the three AVX-512
    components (opmask, ZMM_Hi256, Hi16_ZMM) when the processor has them.
    AMX, protection keys and the supervisor components are not used. The boot
    CPU decides the value and the save-area size from CPUID alone, programs
    XCR0 and checks it by reading XCR0 and the processor's own area size back.
    Each secondary CPU only checks that its CPUID values fit the boot CPU's
    decision; a CPU that does not fit stops itself, the boot CPU reports a
    failed start, and the kernel stops. A processor without XSAVE, or one whose
    reported layout is not usable, keeps FXSAVE with CR4.OSXSAVE clear. The
    boot log line `hal: XSTATE` states the mode, XCR0, sizes and the reasons any
    component was dropped.
  - *Saving*: the state is saved eagerly at every context switch; CR0.TS is
    never set and no device-not-available fault is taken. The switch saves with
    XSAVEOPT when the processor has it. Every other save (fork, signal entry,
    ptrace) uses XSAVE, and restores use XRSTOR, always in the standard
    (non-compacted) 64-bit form. XSAVEOPT is safe because an area that a CPU
    last restored is written by software only between a save and a restore on
    that CPU, with interrupts off; exec first restores the initial image so
    that the area it then overwrites is not the one the CPU last restored.
  - *Save areas*: the area size depends on the CPU, so each task allocates its
    area at creation, aligned to 64 bytes, and a user task allocates its
    signal-nesting areas with it. Allocation failure makes `hal_task_create()`
    return NULL. Kernel code is built without vector registers and never
    touches this state; its only users are the self-tests and the UEFI
    runtime call path.
  - *Signals*: the vector state at signal entry stays in the kernel, in the
    task's own signal area. It is not copied to the user stack, so the signal
    frame, `ucontext` and the stack-size constants do not grow with the state.
  - *UEFI runtime*: a firmware call may destroy the upper halves of the vector
    registers, so the driver saves the full enabled state before the call and
    restores it afterward, with interrupts off.
  - *ptrace*: the debugger interface shows only the x87 state, MXCSR and the XMM
    registers. Reading and writing them leaves the upper register halves, and
    the other components, as they were.

### 2.7 Hardware Timers and Clocks

- **Wall Clock (RTC)**: `hal_rtc_read(seconds)` reads Unix epoch time.
- **Monotonic Timecounter**: `hal_timecounter_read()` returns a continuous,
  high-resolution tick count for the kernel scheduler and high-precision timers.

### 2.8 Fatal stops and `kernel_fatal_handler()`

A fatal stop is the HAL finding a condition it cannot continue from:
`hal_fatal()` and `hal_assert()` (the macros `HAL_FATAL()` and `HAL_ASSERT()`),
and every stop of the HAL that ends in them (a kernel stack that ran into its
guard, a double fault, an NMI that reports a chipset error, a kernel fault that
nothing resolved, a broken invariant). The kernel's own code calls `HAL_FATAL()`
in a few places as well; it is the same stop. What the machine does afterwards
(wait and reset, or stay stopped) is the kernel's panic policy
([boot parameters](../specs/kernel-boot-parameters.md#13-panic)), so the HAL
hands the stop to the kernel through one function that the kernel defines,
`kernel_fatal_handler(file, line, message)`
([`include/hal/hal.h`](../../include/hal/hal.h)).

#### The order of a stop

On the CPU that stops:

1. It disables interrupts, so that the value that names the CPU stays its own.
2. It takes the HAL's guard (below). Only the first CPU to stop goes on to 3 and
   4.
3. It prints its report with `hal_putc()` (`fatal: FILE:LINE: MESSAGE`, or
   `assert:` for `hal_assert()`; the x86_64 HAL adds the address it was called
   from and the words on the stack that point into the kernel text; the arm64 HAL
   draws the text on the screen as well).
4. It asks every other CPU that is up to stop, and then calls
   `kernel_fatal_handler()`, which does not return.

The request to stop the others is the one `hal_cpu_panic_all()` sends:

| Port | How the others are stopped | Reaches a CPU with interrupts disabled |
| --- | --- | --- |
| x86_64 (PC) | an NMI to every other CPU, sent once every secondary CPU is up | yes |
| i386 (PC, PC-98) | a fixed vector through the local APIC to every CPU that is ready; nothing on a machine that does not use the APIC or has one CPU (`HAL_CPU_UP`) | no |
| arm64 | a software-generated interrupt (`ARM64_SGI_STOP`) | no |
| riscv64 | an interprocessor interrupt through SBI (`RISCV64_IPI_STOP`) | no |

On the ports whose request is an ordinary interrupt, a CPU that runs with
interrupts disabled goes on running until it enables them. The kernel does not
rely on the others having stopped: it marks the stop so that a CPU that starts
or opens its interrupts later parks, and the reset does not need the others
stopped. On x86_64 a secondary CPU that failed to start leaves the broadcast
unavailable (the NMI is not sent) and the started CPUs run on until the reset.

The stop NMI of x86_64 names the CPU that sent it, and that CPU does not take a
later NMI for a stop: the CPU that runs `kernel_fatal_handler()` must still be
able to read the reason of a chipset-error NMI and to stop through the same
path. The stop of `hal_cpu_panic_all()`, which halts the machine instead of
handing a stop over, names no CPU, so every CPU including the caller takes a
later NMI as a stop and halts.

#### The guard

Each HAL keeps one guard (`struct hal_fatal_guard` in `src/hal/fatal-guard.h`, a
header of inline functions that a host test builds) that decides what a CPU that
stops does. A CPU is named by a value that is unique to it and that is read with
no check that can itself stop; the port says which value:

| Port | The CPU's value |
| --- | --- |
| x86_64 | the APIC ID from CPUID (it needs no per-CPU state) |
| i386 | the index of the local APIC ID in the CPU table (0 before the other CPUs start) |
| arm64, riscv64 | the logical CPU ID in the per-CPU record that `TPIDR_EL1` or `tp` points at, after the address is checked to be a record of the table and the record to point at itself |

The guard answers one of four things:

- **First**: no CPU has stopped yet, and this one now owns the stop. It prints,
  stops the others and calls the kernel.
- **Again**: this CPU owns the stop and stops once more while the kernel works on
  it (a fault or an assertion inside the handler). It prints nothing, asks the
  others to stop once more and calls the kernel again. The kernel bounds how
  deep this goes with its own stages; the guard also bounds it, since the
  kernel cannot count a stop that comes before it has taken the panic. The first
  four returns are handed over; the next one halts the CPU without printing and
  without calling the kernel.
- **Other**: another CPU owns the stop. This CPU halts without printing and
  without calling the kernel (on arm64 and riscv64 it parks with `hal_cpu_park()`
  when its value is known, so that the stall watch is told the silence is meant).
- **Unknown CPU**: a CPU whose value cannot be read (an arm64 or riscv64 CPU that
  has not set up its per-CPU record yet, an i386 CPU with an APIC ID that is not
  in the table) can own the stop. It prints and asks the others to stop, and then
  halts instead of calling the kernel, because the kernel cannot name it and
  the kernel's panic path reads the CPU's number first. Such a stop is a broken
  start, and it does not reach the policy: the machine does not reset by itself.
  Two unknown CPUs cannot be told apart, so one is never taken for the owner
  again.

Before `kernel_entry()` is called (the guard is marked just before) the kernel
does not exist, and a stop prints and halts as it always did. The same holds when
the kernel has not yet read the panic policy: the handler parks at once
and touches nothing.

#### What the callback may rely on

`kernel_fatal_handler()` is entered on the CPU that owns the stop, with
interrupts disabled, after the report is printed and the other CPUs are asked to
stop. It can run on the stack of the stop: on x86_64 a double fault is taken on
IST1, an NMI on IST2, a machine check on IST3 and a debug exception on IST4,
four stacks of 16384 bytes per CPU kept in a static
array of per-CPU state, with no guard page, so an overflow overwrites the CPU's
TSS and GDT without a fault. The kernel therefore does as little as it can there:
it prints, keeps the stop in the log ring, counts down on the counter and resets;
it allocates nothing, takes no lock that it waits for without a bound and does
not sleep.

How deep the callback goes on x86_64 was measured on the build with the
compiler's per-function stack usage, adding the frames of the deepest path that
passes through no function twice: the entry frame of the trap (184 bytes), plus
the larger of two chains. One is the deepest of the HAL's print path, in the
middle of which a page fault starts the kernel's panic path, and a stop nested in
that. The other is the HAL's frame of the stop, the request to stop the others,
the kernel's handler and a stop nested in it. Counted with every diagnostic
branch of the print path taken (a lock timeout report, a damaged queue report),
the total is 10944 bytes, which leaves 5440 of 16384; left out, the total is 5136
and the margin 11248. The design keeps at least 4096 bytes spare. A change that
makes the print path or the panic path deeper is measured again with the same
steps, and if the margin falls below 4096 bytes the two stacks are enlarged to
32 KiB (`src/hal/x86_64/descriptor.c`, three constants) before the change goes in.
The machine-check path on IST3 was measured the same way, with the compiler's
per-function stack usage on the same build: its handler's frame is 72 bytes where the
NMI handler's is 56, the trap entry and `int_handler` (136) are the same, and it
prints from the handler itself, so its deepest print chain does not pass through the
frames of `hal_fatal` and `fatal_trace` that the NMI figure above counts. The first
chain stays at 10760 bytes and the second grows from 7792 to 7808, so the total stays
10944 and the margin 5440 of 16384 (5136 and 11248 with the diagnostic branches left
out). The IST3 stack follows the IST2 one in the per-CPU state, so an overflow of it
would write over the top of the NMI stack.
The IST4 stack follows the IST3 one, so an overflow of it would write over the top of
the machine-check stack. A debug exception taken in the kernel is dropped on that
stack without calling the kernel.
The depth on the other ports has not been measured.

#### Printing

The HAL prints with `hal_putc()`. Before the kernel publishes its console
(`kern_log_console_publish()`) that is the early console only. After it, each
character goes into a line of its CPU in the log (`kernel_putc` is
`kern_log_hal_putc`), a complete line is moved to the ring when the ring's lock is
free, and the screen draws it unless the log is quiet (`kmsg=quiet`), in which
case it goes to the ring (and the platform debug output where there is one)
only, or held off the console after `init` started
(`kern_log_hold_console()`), in which case it goes to the ring only. The hold
applies only to a HAL that hands its stops to `kernel_fatal_handler()`, which
draws the ring's last lines again. The kernel prints with
`kern_text_putc_fatal()`, which tries the console's lock for a bounded time and
draws without it when it cannot have it.

**Limit while the console is loud.** The HAL's print on a console that is not
quiet draws through the text console, whose locks it waits for without a bound,
and it does so before it asks the other CPUs to stop. If a CPU that holds one of
those locks is itself stuck (for example on a run queue lock that a stopped CPU
holds), the report does not finish and neither the countdown nor the reset is
reached, whatever the policy. On i386, arm64 and riscv64 a CPU that holds the
console's lock and stops on its own while another CPU owns the stop halts with
the lock held, with the same result. A quiet or a held console is not affected,
because the HAL's report then reaches only the ring (and the platform debug output where
there is one). An armed watchdog
still resets the machine.

The kernel keeps a stop in the ring once, so that a debugger or `dmesg` shows it
once:

- When no console was published, the HAL's text reached only the early console,
  so the kernel records `fatal: FILE:LINE: MESSAGE` in the ring.
- When one was, the HAL's characters have already gone through the log, and the
  kernel does not record the line again.
- If the ring's lock was not free when the HAL's line was complete (the CPU that
  held it was stopped), the line waits in the fixed pool of HAL lines
  (`klog_hal_pool`, in `src/kern/klog.c`) and is in no ring. The screen has the
  kernel's own line of the stop. A debugger that reads the machine after it
  halted finds the pool's line there. `kern_log_record_fatal()`, when it can take
  the ring's lock, first moves the lines that wait in the pool, so that the ring
  keeps the order they were printed in.

#### Stops that do not end as the policy says

- A CPU whose per-CPU state is damaged (x86_64): the HAL's print through the log
  reads the CPU's number through that state, so once the console is published the
  first character of the report stops again, and so does the kernel's panic path
  when it reads the CPU's number. The guard sees the same CPU come back, and
  after the fourth return it halts without printing and without calling the
  kernel. The machine halts with no report.
- A stop in a secondary CPU that is starting, before its per-CPU state is selected
  (x86_64): the print path reads that state as well, with a GS base of 0 and no
  IDT loaded, and the CPU can triple-fault. The processor then resets the
  machine, whatever the policy says.
- A page fault in the kernel's own code while a CPU that took over for a stopped
  owner draws its report (x86_64, [the panic reset](#the-panic-reset)): the kernel's
  panic path sees a second CPU entry and parks the CPU, so under the reboot policy
  the machine halts there. The window is small. A stop of the HAL in the same
  window resets.

#### Ports

x86_64 (the PC platforms), i386 (PC, PC-98), arm64 (Raspberry Pi 4 and 5) and
riscv64 (VisionFive 2) hand the stop over as above. The ports
that have not been given the contract (PowerPC and 68k Macintosh; armv7, MIPS,
riscv32 and SPARC V9, which have no build) stop as before: the HAL prints and
halts the CPU, whatever the policy says.

A new port follows the same shape in its `lib.c`: one guard, marked with
`hal_fatal_guard_kernel_entered()` just before `kernel_entry()`, a CPU value
read without a check that can stop, and the four answers above.

---

## 3. BSP Architecture and the Kernel Contract

zedBSD divides board support into two decoupled tiers:

### Tier 1: HAL-Level Machine Bring-up (`src/hal/<arch>/bsp-<board>/`)

Provides low-level initialization routines invoked directly by `src/hal/<arch>/cmain.c`:
- **Early Console**: Serial UART driver (`cons.c`) that outputs bytes before the
  kernel console or memory management is up.
- **Interrupt Controller**: Setup for hardware interrupt distributors and local
  interrupt controllers (e.g., IOAPIC + LAPIC, GICv2/v3, PLIC).
- **Firmware Envelope**: Ingestion and validation of firmware-provided boot
  structures (ACPI tables, FDT blob, or UEFI GOP framebuffer metadata).

### Tier 2: Kernel Platform Unit (`src/kern/platform/<board>.c`)

Each platform defines a single translation unit in `src/kern/platform/` implementing
the hooks in [`include/kern/platform.h`](../../include/kern/platform.h):

```c
size_t
kern_platform_init(
    const struct kern_boot_handoff *handoff,
    struct kern_boot_device *devices,
    size_t capacity);

struct disk *
kern_platform_block_device(
    const struct kern_boot_device *device);

int
kern_platform_input_init(void);

void
kern_platform_debug_write(
    const char *text);

void
kern_platform_halt(void) __attribute__((noreturn));

void
kern_platform_reboot(void) __attribute__((noreturn));

void
kern_platform_panic_reset(void) __attribute__((weak, noreturn));

int
kern_platform_poweroff(void);

void *
kern_boot_handoff(
    const char *name);
```

#### Responsibilities of the Platform Unit:
1. **Boot Device Registration**: Discovers and populates `devices[]` with the
   available storage devices (e.g., NVMe, SD card, RAM disk, USB drive) so the
   generic kernel can locate the root filesystem.
2. **Device Bridge**: Resolves `kern_platform_block_device()` to an instantiated
   `struct disk *` corresponding to the chosen boot device.
3. **Subsystem Probing**: Triggers discovery on board buses (probes PCI host
   controllers, scans ACPI namespaces, or parses FDT device nodes) and registers
   platform-specific drivers.
4. **Input Initialization**: Calls `kern_platform_input_init()` to bind PS/2,
   serial, or HID keyboard drivers to the kernel console.
5. **System Reset / Power**: Handles ACPI sleep transitions, PMIC cutoffs, PSCI
   calls, or watchdog resets for halt, reboot, and poweroff. A platform may
   also supply `kern_platform_panic_reset()`, the reset taken after a kernel
   panic (see [The panic reset](#the-panic-reset)).

#### The panic reset

After a kernel panic the machine resets by default, so that an unattended
machine comes back by itself ([boot parameters](../specs/kernel-boot-parameters.md#13-panic)
describe what a person sees and how to turn it off). The decision and the wait
belong to the generic kernel (`src/kern/panic.c`); the platform supplies only the
last step, the hook `kern_platform_panic_reset()`.

The end of an init that ran for a minute or more resets the machine the same
way, once the volumes are written out
([kernel-and-hal](kernel-and-hal.md#when-init-ends)).

How the generic kernel gets there:

1. The first CPU into the panic path (through `kern_fatal()`, through the
   kernel's fault handler for an unresolved supervisor fault, or through
   `kernel_fatal_handler()` for a stop that the HAL reports) owns the panic.
   It records the stop in the log ring and prints the report on the console. A
   CPU that panics while another owns the panic records one line and parks, or
   takes over (below).
2. The owner asks every other CPU that is up to stop, with `hal_cpu_notify()`
   one CPU at a time. The kernel's timer and notification interrupt handlers
   check for the request right after their end-of-interrupt and call
   `hal_cpu_park()`. The owner waits up to a second, by the monotonic counter
   (`hal_rtc_read_counter()`), and prints how many stopped. This is done
   also when the machine will only halt, so that a damaged kernel stops
   writing to its disks on every architecture. A stop that the HAL reports
   skips this step: the HAL has asked the others already, and since it does
   not mark them in the kernel's count, the line `panic: N of M other CPUs
   stopped` is not printed for it.
3. The owner waits the number of seconds the policy gives, with interrupts
   off, printing a countdown. It counts the counter and uses no timer, sleep or
   lock.
4. It calls `kern_platform_panic_reset()`.

The contract of the hook, which is stricter than that of `kern_platform_reboot()`:

- It is called with interrupts disabled, on the panicking CPU, while the other
  CPUs are stopped or still running and any lock may be held by a CPU that
  has stopped. It takes no lock, allocates nothing, never sleeps, writes no
  log and prints nothing.
- It tries the platform's ways to reset in turn and, if none takes effect,
  halts the CPU with interrupts off. It never returns.
- It is optional: a weak symbol. A platform that does not define it halts after
  a panic whatever the policy says, and logs that at the start (`panic: a panic
  halts the machine: this platform has no reset for it`). The HAL's interface
  (`include/hal/hal.h`) does not change for it; the hook uses `hal_reset()` and
  the other existing calls.

| Platform | `kern_platform_panic_reset()` |
| --- | --- |
| amd64 and i386 PC (`pcat.c`) | The same steps as `kern_platform_reboot()` (the FADT's reset register, the chipset's reset control register, the keyboard controller, then a halt) without the log lines. |
| Raspberry Pi 5 (`rpi5.c`) | `hal_reset()` (PSCI system reset), then halt. |
| VisionFive 2 (`visionfive2.c`) | Arms the SoC's watchdog as a fallback, then `hal_reset()` (SBI system reset), then halt; the watchdog resets the SoC if the call returns. |
| Moonphaser SoC v1 (`mp1.c`) | `hal_reset()` (SBI system reset), then halt. |
| every other platform | Not defined: a panic halts. |

To give a new platform the panic reset, define `kern_platform_panic_reset()` in
its platform unit with the contract above; a platform that already has a safe
`kern_platform_reboot()` usually needs the same code without its log lines and
locks. An armed Intel TCO watchdog (`watchdog=`) is a second way to reset on a
PC, and it also resets a machine that halts after a panic; a panic wait longer
than its timeout therefore ends in the watchdog's reset, which does no harm.

A stop that the HAL reports itself (`HAL_FATAL()` and `HAL_ASSERT()`, a stack that
ran into its guard, a double fault, the NMI that reports a chipset error) enters
the same path, as the last thing the HAL does ([Fatal
stops](#28-fatal-stops-and-kernel_fatal_handler)). The HAL has printed its own
report and stopped the other CPUs, so `kernel_fatal_handler()` skips the stop
step: it takes the panic's entry, keeps the stop in the ring when the HAL's
text did not reach it, shows the console again (and, when the boot was quiet,
draws the stop's `fatal:` line, which the quiet console did not show), marks the
stop request so that a CPU that starts or opens its interrupts later parks, and
then counts down and resets, or parks when the policy or the platform halts. A
stop that happens before `kernel_entry()` or before the kernel has read the
policy halts as it always did. The kernel code that calls `HAL_FATAL()`
directly takes this path too.

When `kern_fatal()` or the fault handler leaves the stop to the HAL (the halt
policy), the HAL's report is printed and the stop reaches `kernel_fatal_handler()`
as a second entry of the CPU that owns the panic; the stage says that the
machine is halting, so the handler halts the CPU and records nothing more.

A CPU that the HAL stops while another CPU owns the panic is not the owner and
cannot print the owner's report. On x86_64 the HAL's NMI stops the owner, which
then never resets. When the policy resets, the new CPU therefore waits the
policy's wait and five seconds more by the counter, and if the machine is still
up, takes the stop over: it shows the console, draws its own `fatal:` line and a
line that it is taking over, waits two seconds and calls
`kern_platform_panic_reset()`. If the owner's report had gone wrong (the owner
printed nothing more after a nested panic) it draws nothing and resets after the
wait, and a stop of the HAL on that CPU while it draws resets at once. On arm64
and riscv64 the owner is not stopped by the request, finishes its own wait and
resets first. A CPU that waits in this way is not counted among the stopped CPUs,
so the owner's `N of M other CPUs stopped` line shows one fewer on those ports.
With the halt policy, with a platform that has no reset, or with no counter, the
CPU just parks.

#### The Moonphaser SoC v1 (mp1)

The addresses and interrupts of the SoC come from the device tree; the BSP
(`src/hal/riscv64/bsp-mp1/`) names only the two the tree does not describe to
it, the system controller's capability register and the uncached window of the
DDR (below). The boot loader and the SBI
firmware are moonphaser-soc's, which the build takes from a fixed commit of it
(`mk/platform-mp1/firmware.mk`). The boot ROM starts stage 1 of the loader
(moonphaser-soc's `fw/mp1-bootloader/`) from the SD card; stage 2 loads the SBI
firmware (moonphaser-soc's `fw/mp1-sbi/`), the device tree, the kernel and the
initial ramdisk from the card's FAT32 partition and enters the firmware, which
enters the kernel in supervisor mode. The card has a GPT or an MBR, and the
loader lies between the GPT's entries and block 2048 (moonphaser-soc's
`fw/mp1-bootloader/README.md` gives the layout).

The SoC is built with more than one CPU clock, and its time counter runs at
that clock. Stage 2 therefore writes the CPU and peripheral clock rates that the
system controller reports over the frequencies in the device tree, so the
firmware and the kernel take the time base of the running SoC from the tree.

Stage 2 also gives the Ethernet MAC an address. When the `local-mac-address` of
the MAC's node is all zeros, as in the tree of the build, it writes `02:4d` and
the CRC-32 of the SD card's identification register (CID), so boards that start
from cards of the same image do not share an address. The tree's own address, if
it has one, stays. The kernel only reads the property, and the driver makes a
random address when there is none.

| Address | Contents | Limit |
| --- | --- | --- |
| 0x80000000 | SBI firmware | 1 MiB, its stack and bss included |
| 0x80100000 | device tree | 520192 bytes |
| 0x80200000 | kernel | 16 MiB in memory |
| 0x88000000 | initial ramdisk | 880 MiB |
| 0xBF000000 | stage 1 of the loader, then its bss and stack | 64 KiB |
| 0xBF010000 | the record stage 1 passes to stage 2 | 4 KiB |
| 0xBF020000 | stage 2, up to 0xBF100000; its stack below 0xBF110000 | |

The firmware lies in the first MiB of the memory, which the device tree reserves
and marks `no-map`: the SoC has no protection that keeps supervisor mode out of
it. The loader's addresses are ordinary memory once the kernel runs.

The first-level data cache writes through to a second-level cache of 256 KiB
(64-byte lines) that writes back, and the devices that read and write memory
themselves do not go through it, so the tree says `dma-noncoherent`. When every
hart the kernel runs on names Zicbom in the tree, the BSP writes lines back and
discards them with `cbo.clean`, `cbo.inval` and `cbo.flush`, which the firmware
allows supervisor mode to use (it makes `cbo.inval` behave as a flush); with a
tree that does not name it, the BSP only orders the accesses with a fence.

A SoC whose system controller's capability register (0x10010040) has bit 4 set
also has an uncached alias of the 1 GiB of DDR at physical address 0x840000000
(the DDR's 0x80000000 plus 0x7C0000000). The BSP offers it as the board's
uncached alias only when it also uses the cache-block operations, which keep the
alias coherent. Atomics and LR/SC fault in the window, and so do instruction
fetches, page-table reads and the cache-block operations, which are made on the
ordinary addresses. Without the alias the BSP reports none, so an allocation of
memory shared with such a device fails and its driver does not start.

---

## 4. How to Add a New CPU Architecture

Porting zedBSD to a new CPU architecture (e.g. `riscv32`, `mips64`, `loongarch64`)
requires implementing the HAL interface and architecture headers.

### Step 1: Create Architecture Headers

1. Create `include/hal/arch/<newarch>.h`:
   - Define architectural register structures: `struct hal_user_regs`,
     `struct hal_trap_frame`, `struct hal_fpu_state`.
   - Define stack layout and alignment rules (`HAL_STACK_ALIGN`).
   - Define trap numbers and fault codes.
2. Update [`include/hal/arch.h`](../../include/hal/arch.h) to conditionally include
   `<hal/arch/<newarch>.h>` based on `__<newarch>__` or compiler macros.
3. Provide atomic primitives in `include/hal/arch/atomic/<newarch>.h` or map them to
   compiler built-in atomics (`__atomic_*`).

### Step 2: Implement the Architecture HAL (`src/hal/<newarch>/`)

Create the directory `src/hal/<newarch>/` and implement the core HAL modules:

| Source File | Function & Responsibility |
| --- | --- |
| `locore.S` | Assembly entry point. Sets up the initial bootstrap stack, switches CPU to supervisor privilege mode, invalidates caches, and jumps to `hal_cmain()`. |
| `cmain.c` | First C function executed. Validates boot handoff parameters, initializes early console, calls `hal_space_init()`, `hal_pmem_init()`, and transfers control to `kernel_entry(0)`. |
| `space.c` & `page.c` | Implements `hal_space_*`: MMU page table creation, hardware page directory traversal, TLB flushing, and direct physical mapping. |
| `task.c` & `dispatch.S` | Implements `hal_task_*`: task context structures, `hal_task_switch()` assembly context switch, kernel/user stack pointers, and TLS registers. |
| `trap.S` & `int.c` | Low-level exception vector table. Saves scratch registers onto the trap frame, calls `kernel_syscall()`, `kernel_user_fault()`, or interrupt handlers, and restores registers on return. |
| `smp.c` & `percpu.c` | Secondary core trampoline (`ap-trampoline.S`), IPI send/receive handling, and per-CPU state structures. |
| `lib.c` | `hal_fatal()` and `hal_assert()`: the HAL's own stop. Keeps one fatal guard and follows [Fatal stops](#28-fatal-stops-and-kernel_fatal_handler): print, stop the others, hand the stop to `kernel_fatal_handler()`. |
| `asm.c` & `asm.h` | Low-level inline assembly helpers: memory barriers (`hal_mb`), cache invalidation (`hal_cache_flush`), and CPU control register access. |

### Step 3: Implement Early Platform Support

Implement early console output (`cons.c`) and clock counter (`clock.c`) so that
`hal_printf()` works before the memory allocator is active.

### Step 4: Linker Scripts and Toolchain Integration

1. Create `mk/platform-<target>/vmunix.ld`:
   - Set virtual load address (e.g. `0xFFFFFFFF80000000` or `0x80000000`).
   - Lay out text, rodata, data, and BSS sections with required page alignment.
2. Create userland linker script `mk/platform-<target>/user.ld`.
3. Add libc system call stubs and setjmp/longjmp in `src/libc/arch/<newarch>/`.

---

## 5. How to Add a New BSP / Platform

Adding support for a new board using an existing architecture (e.g., adding an
Allwinner, Rockchip, or NXP board on `arm64`, or a new RISC-V SoC) requires three
main components: the HAL-level board bring-up, the kernel platform translation unit,
and the build system configuration.

### Step 1: Create the HAL BSP Module (If hardware initialization differs)

If the new board requires unique early hardware bring-up (e.g. a different early
UART address or custom interrupt controller routing):

1. Create `src/hal/<arch>/bsp-<board>/`.
2. Implement:
   - `cons.c`: Early UART output driver matching the board's MMIO UART base address
     and register stride.
   - `boot.c`: Parsing device tree (FDT) or ACPI handoff tables passed by the
     bootloader.
   - `clock.c` / `int.c`: Board-specific interrupt controller or timer hooks.

*(Note: If the board uses a standard firmware interface like UEFI + ACPI on x86_64,
the existing `bsp-pcat` can be reused directly.)*

### Step 2: Implement the Kernel Platform Unit (`src/kern/platform/<board>.c`)

Create a single self-contained C translation unit in `src/kern/platform/<board>.c`:

```c
#include <hal/hal.h>
#include <kern/boot.h>
#include <kern/disk.h>
#include <kern/platform.h>

/* Track discovered boot device */
static struct disk *board_boot_disk = NULL;

size_t
kern_platform_init(
    const struct kern_boot_handoff *handoff,
    struct kern_boot_device *devices,
    size_t capacity)
{
    /* 1. Parse bootloader handoff (framebuffer, ramdisk, boot arguments) */
    /* 2. Probe platform buses (PCI host controllers, SoC buses, ACPI/DT) */
    /* 3. Initialize storage devices and populate devices[0..count-1] */
    /* 4. Return number of devices populated */
    return count;
}

struct disk *
kern_platform_block_device(const struct kern_boot_device *device)
{
    return board_boot_disk;
}

int
kern_platform_input_init(void)
{
    /* Attach keyboard/input drivers to console */
    return 0;
}

void
kern_platform_debug_write(const char *text)
{
    while (*text) {
        hal_putc((unsigned char)*text);
        text++;
    }
}

void
kern_platform_halt(void)
{
    (void)hal_irq_disable();
    for (;;)
        hal_halt();
}

void
kern_platform_reboot(void)
{
    /* Trigger SoC watchdog, PSCI, or ACPI reboot */
    hal_reset();
    for (;;)
        hal_halt();
}

int
kern_platform_poweroff(void)
{
    /* Trigger PMIC power off or ACPI S5 */
    hal_poweroff();
    return 0;
}

void *
kern_boot_handoff(const char *name)
{
    /* Expose named handoff properties (e.g. "fdt.blob", "framebuffer") */
    return NULL;
}
```

Register the new platform in [`src/kern/platform/README.md`](../../src/kern/platform/README.md).

### Step 3: Create Platform Build Configuration (`mk/platform-<board>/`)

Create the directory `mk/platform-<board>/` containing the platform build rules:

1. **`defaults.mk`**:
   Sets target architecture, board name, and default configuration options:
   ```makefile
   override ARCHITECTURE := arm64
   override BOARD        := myboard

   CONFIG_ROOTFS_DEVELOPMENT := y
   CONFIG_BOOT_SPLASH        := n
   CONFIG_DRIVER_PCI         := y
   CONFIG_DRIVER_USB         := y
   CONFIG_DRIVER_FS_UFS      := y
   CONFIG_DRIVER_FS_FAT      := y
   ```
2. **`vmunix.mk`**:
   Configures compiler flags, include paths, and platform sources:
   ```makefile
   include mk/kernel.mk

   # Define KERN_CPPFLAGS and KERN_CFLAGS with := as in a similar platform,
   # for example mk/platform-rpi4/vmunix.mk.

   # HAL sources
   KERN_SOURCES += \
       src/hal/arm64/cmain.c \
       src/hal/arm64/space.c \
       src/hal/arm64/task.c \
       src/hal/arm64/bsp-myboard/cons.c
   KERN_ASM += \
       src/hal/arm64/locore.S

   # Platform unit
   KERN_SOURCES += src/kern/platform/myboard.c
   ```

   The same file holds the object list, the link rule that names
   `mk/platform-<board>/vmunix.ld`, and the `vmunix-platform` target.
3. **`vmunix.ld`**:
   Linker script specifying entry point (`hal_start` or `_start`), memory sections,
   and page alignment.
4. **`bootloader.mk` & `image.mk`**:
   Targets for creating the boot files (e.g. the UEFI loader `BOOTX64.EFI`, or
   the Raspberry Pi's `config.txt`, `cmdline.txt` and device tree) and
   constructing the bootable disk image `hdd-image.img` (FAT boot partition +
   UFS root partition).
5. **`Makefile`**:
   The entry point the top-level `Makefile` calls. It includes `mk/config.mk`,
   `defaults.mk`, `$(ZEDBSD_CONFIGMK)`, the toolchain, one file for each stage
   (`libc.mk`, `sysroot.mk`, `vmunix.mk`, `firmware.mk`, `bootloader.mk`,
   `programs.mk`, `rootfs.mk`, `image.mk`) and `mk/tracking.mk`, in that order.
   See the [build system guide](../../mk/README.md).

### Step 4: Verification Checklist

1. **Kernel Compilation**:
   ```bash
   make PLATFORM=<board> vmunix -j16
   ```
   Ensure linking succeeds with no undefined `hal_*` or `kern_platform_*` symbols.
2. **Early UART Console**:
   Boot under an emulator (e.g. QEMU) or physical board and verify that `hal_printf`
   banner messages appear on the serial console.
3. **Memory Translation**:
   Verify that `hal_space_create()` and initial page directory switching succeed
   without faults.
4. **Platform Hand-off**:
   Confirm that `kern_platform_init()` detects storage devices and that the root
   filesystem is mounted.
5. **Disk Image Build**:
   ```bash
   make PLATFORM=<board> disk -j16
   ```
   Ensure the disk image formats cleanly and contains both boot configuration and
   rootfs.

---

## 6. Execution Flow: From Firmware to Userland

```
[Firmware / Bootloader] (UEFI / U-Boot / Raspberry Pi VideoCore)
        |
        v
[src/hal/<arch>/locore.S]
        - Setup bootstrap stack
        - CPU mode setup (Supervisor / EL1)
        - Basic MMU/cache invalidation
        |
        v
[src/hal/<arch>/cmain.c]
        - Initialize early console (cons.c)
        - Validate boot handoff parameters
        - Setup early physical memory allocator (hal_pmem)
        - Initialize kernel page tables (hal_space)
        |
        v
[src/kern/main.c: kernel_entry()]
        - Core subsystem initialization (VM, scheduler, vfs, klog)
        - Initialize interrupts (hal_irq)
        |
        v
[src/kern/platform/<board>.c: kern_platform_init()]
        - Probe platform buses (PCI, ACPI, FDT)
        - Initialize storage controllers (NVMe, AHCI, SDHCI)
        - Register boot block devices
        |
        v
[Root Filesystem Mount & Init Process Spawning]
        - Mount root disk (UFS)
        - Create user address space (hal_space_create)
        - Load ELF binary (/sbin/init)
        - Dispatch to user mode (hal_task_switch)
```
