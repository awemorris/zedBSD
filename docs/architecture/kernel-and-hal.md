# Kernel, HAL, Driver Boundaries, and the Two-Tier OS Architecture

Status: current

zedBSD features an independent micro-modular architecture designed from scratch, with its own kernel, Hardware Abstraction Layer (HAL), device drivers, and userland ABI. Familiar Unix naming conventions are used to describe standard system concepts, rather than implying binary interchangeability with FreeBSD, NetBSD, or Linux. The [compatibility profile](../specs/c-compatibility-profile.md) separates actual implemented interfaces from standard Unix conformance profiles.

Beyond traditional Unix kernel design, zedBSD establishes a modern **Two-Tier OS Architecture**:
1. **Tier 1 (Core Kernel & POSIX ABI):** The HAL, kernel, device drivers, and standard C library ([libc](../../src/libc)), providing deterministic memory management, process execution, virtual file systems, networking primitives, and low-level descriptor lifetimes.
2. **Tier 2 (libkeiland as the Second OS API):** An application and system framework analogous to the role **OPENSTEP** pioneered. Rather than forcing application developers to write directly against raw POSIX sockets, evdev ioctls, or low-level kernel handles, `libkeiland` provides an integrated, cross-platform programming environment covering UI widgets, touch/pen/keyboard input, network status, wireless communications (WiFi, Bluetooth, cellular telephony, SMS/MMS), media assets (photos and video), and multi-display management.

---

## 1. Ownership and System Execution Hierarchy

The system enforces strict boundaries of responsibility across its layers.

| Layer | Responsibility and Implementation | Boundary Guarantee |
| --- | --- | --- |
| **Loader** | Boot protocol negotiation, hardware discovery passing, and initial kernel staging; [UEFI loader](../../bootloader/uefi/bootx64.c) and [boot parameters](../specs/kernel-boot-parameters.md) | Retains boot handoff parameters (ACPI tables, GOP framebuffer) and transfers execution to HAL. On amd64 UEFI the framebuffer is optional: without a GOP whose mode the kernel can use (a machine without a monitor), the loader boots on and hands over a version-eight handoff with the framebuffer flag clear, which the x86_64 HAL accepts ([handoff](../../bootloader/include/amd64-handoff.h)) |
| **HAL** | Architecture-dependent page tables, context switching, interrupt controllers, CPU topology, and firmware display handover; [HAL interface](../../include/hal/hal.h), [x86_64 address spaces](../../src/hal/x86_64/space.c) | Hides CPU/MMU quirks; does not manage process lifetime, reference counts, or VFS policy |
| **Kernel** | Process/thread scheduling, VM objects, file descriptors, VFS, socket layers, and synchronization; [process](../../src/kern/proc/process.c), [thread](../../src/kern/proc/thread.c), [VM](../../src/kern/vm/), [file descriptors](../../src/kern/vfs/filedesc.c) | Provides POSIX primitives and zedBSD syscall contracts (`include/uapi`) |
| **Drivers** | Bus discovery (PCI, USB, I2C), block storage, network MAC/PHY, GPU submission, and audio codecs; [generic](../../src/drivers/generic), [PCI](../../src/drivers/pci), [USB](../../src/drivers/usb), [filesystems](../../src/kern/fs) | Device teardown must retire DMA and inflight requests before resource reclamation |
| **Core Userland** | System initialization, device policy daemons, and C library; [init](../../userland/base/init), [networkd](../../userland/base/networkd), [audiod](../../userland/base/audiod), [sessiond](../../userland/base/sessiond), [libc](../../src/libc) | Sits on Tier 1 POSIX syscalls; manages system-wide state and policy |
| **Application Framework** | **libkeiland** (Tier 2 "Second OS API"); [libkeiland](../../include/libc/keiland/keiland.h) | Unified application API spanning UI, peripherals, communications, and media; abstracted from display backends and underlying OS |
| **Compositor & Protocols** | Keiland compositor, Wayland protocol engine, X11 compatibility server; [keiland](../../userland/desktop/keiland) | Multiplexes graphics, touch/input routing, and surface presentation; serves as the native display backend on zedBSD |

### Object Lifetimes and Descriptors
A file descriptor in zedBSD refers to an open file description object, not the hardware device's physical existence. `dup` calls and process inheritance can hold a description open beyond the lifetime of any single descriptor. Device drivers must decouple operational work from reference cleanup: physical teardown cancels pending hardware transactions, while the backing data structures persist until the last file description is closed.

Similarly, within the memory management subsystem:
- A virtual address mapping managed by the HAL,
- A pinned physical backing page, and
- Exclusive access to page contents
are three independent guarantees. Kernel subsystems must never infer one guarantee from the existence of another.

#### The main stack and the commit limit
The main thread's stack is one fixed anonymous mapping made at `exec`, with a one-page guard below it. Its size is the soft `RLIMIT_STACK` rounded up to a page and held between 128 KiB and 64 MiB, but never less than 8 MiB, so a program that raises its soft limit after `exec` (up to what the mapping holds) still has room. The 8 MiB minimum reserves address space only. What is charged to the commit limit at `exec` is the depth the soft limit allows (the soft limit rounded up to a page, held between 128 KiB and 64 MiB, and never more than the mapping), so a process with a small soft limit costs little; `fork` charges the same for the child, and the charge is returned when the address space is destroyed. A page deeper than the soft limit is refused when it is first used, so a stack fault never fails for lack of commit. When `setrlimit(RLIMIT_STACK)` raises the soft limit, the difference is charged then, and the call fails with `ENOMEM`, leaving the limit as it was, if the commit limit has no room. Lowering the soft limit returns nothing, because pages may already be in use.

Physical pages are not allocated up front. A stack page is allocated when it is first touched and is paged in and out like any other private anonymous page. The soft limit is enforced at that first touch: a page deeper than the soft limit allows is refused (the access fails with SIGSEGV), while a page that was already reached stays usable even if the limit is lowered afterwards. The part of the mapping between the soft limit and the end of the mapping is never used. `KERN_PROC_STACK` reports the stack the soft limit allows, with the one-page guard size, and `pthread_getattr_np` of the main thread follows it.

The commit limit (about the physical memory free at boot, less 256 KiB, plus the swap) is the promise that every committed page has a place in memory or in swap, so a fault inside committed memory waits for reclaim rather than failing. zedBSD assumes the swap is large enough for this; a shortage of commit is a swap-sizing matter, described in [Sizing swap](../howto/boot-and-storage.md#sizing-swap). An ordinary user stops short of the limit by the superuser's reserve, and, for anonymous memory and for a kernel allocation of more than 17 pages (64 KiB and the allocator's header) made on the user's behalf, by a further share of a sixty-fourth of the RAM (16 to 64 MiB, at most an eighth of the limit), so that a user who has taken all it can does not leave another user's system call without the few pages the kernel needs for it. The share is common to all users, and smaller kernel allocations draw on it.

No process is killed when physical memory or the kernel's commit runs short all the same: a page fault goes on waiting for memory, and a system call that cannot get it fails with `ENOMEM` once its waits for memory have slept 10 seconds all together (a `read` or `write` that has moved some bytes returns their count; the work between the waits is not counted). A kernel thread gives up 10 seconds after its first try. The kernel log reports such a wait in `VM STALL` lines, at most once a minute, with who waited and how much swap is left, and the administrator can end a process or add swap with `swapon`. While memory is short, entering a signal handler and returning from it (`sigreturn`) wait until the memory comes back; of the signals only `SIGKILL` ends the wait of the thread itself (the end of its process or an `exec` by another of its threads ends it too).

#### Exit, wait, and the commit of an exited child
When a blocking `wait` (or `waitpid`, `waitid`) reports an exited child, the commit of the child's address space is already back, so a parent that starts the next child at once is not refused for memory the last one still held. The address space of an exited process is destroyed by the process reaper, because destroying it may enter the file system; the process turns into a zombie when its last thread is retired, and the reaper may still be working on its space at that moment. The child carries a pending mark for that interval, set under the same lock that publishes the zombie, so a parent cannot see the zombie without the mark. The mark is cleared by a hook that the destruction of the space runs after every region's commit and the machine layer's space are given back, whichever context drops the last reference to the space (the reaper, the parent's `wait`, or a thread that releases it directly).

A blocking `wait` that finds the mark set does not sleep behind the reaper's queue. It takes its own child's space off the queue and destroys it in its own context, or, if the reaper already took it, sleeps on the child's own wait queue until the hook runs. Each time that sleep ends, and each time ten seconds pass, it asks for its own child's space again, because the space can reach the queue after the wait began (its last holder let go late) while the reaper is held up in another destruction. The queue is drained one space at a time, so a wait does not wait behind the spaces queued before its own. It does wait for the reaper's turn, and so possibly for the destruction of another process's space, when the child's space is not queued yet at the moment the wait looks, or when another holder still has a reference to it and the space is queued only after that holder lets go. The sleep can be ended by a fatal signal; the wait then reports the child as the status it already has, and the commit is given back when the last reference to the space is dropped. A wait that has been sleeping longer than ten seconds writes one line to the kernel log and goes on waiting; the line says where the reaper sleeps, how many spaces are queued, how many destructions are running and the last stage one of them reached (the close of a mapped file, the release of an object or a device), so that the holder that keeps the space alive can be named.

What the guarantee does not cover:
- A `wait` with `WNOHANG` never blocks, so it does not give the guarantee: it reaps the child and reports it at once, and neither sleeps for the child's space nor destroys it in the caller's context. The reaper destroys the space, and the commit comes back when it does. A program that serves other work from one loop and reaps its children with `WNOHANG` therefore cannot be stopped by a child whose space takes long to destroy (a child that mapped a device whose close is slow). A parent that needs its memory back before it goes on uses a blocking `wait`.
- A child whose exit is collected without a `wait` (`SIGCHLD` set to `SIG_IGN`, or `SA_NOCLDWAIT`) is freed when it exits; there is no wait to order against, so the commit comes back when the reaper gets to it.
- `waitid` with `WNOWAIT` reports the child without reaping it; the commit is only ordered against the report that reaps.
- A page that another process still holds, such as an anonymous object shared through `fork` or System V shared memory, stays committed until its last user lets go; only the exited process's own share is returned. The pages that the kernel pins for an I/O in flight (a transfer to or from a user buffer) are held the same way until the I/O ends.
- The old address space that `exec` replaces is released by `exec` itself, before the process runs the new image; a wait is not involved.
- A wait that a fatal signal ended while the destruction was running reports the child without the guarantee; the commit is returned shortly afterwards.
- While a `vfork` child still runs on its parent's address space (it has not yet called `exec` or ended), the lender's space gets no hook, because the last reference is then the child's, and the lender's `wait` does not wait for it. A child that has called `exec` or ended stops being counted before its parent is released, so a parent that waits for such a child afterwards has the guarantee for its own exit.

#### Job control and orphaned process groups
A process group is orphaned when no member has a parent in another group of the same session: no shell is left that could continue it. Each process carries the answer as a flag kept under the process tree lock, which is computed again when a process starts, ends or changes its group or session, for its own group and for those of its children. Two rules use it ([signal.c](../../src/kern/proc/signal.c), [tty.c](../../src/kern/tty/tty.c)):
- `SIGTSTP`, `SIGTTIN` and `SIGTTOU` do not stop a process of an orphaned group. The signal is sent and stays pending like any other, and the question is asked only when a thread is about to take its default action, so one that was blocked is judged when it is unblocked. The signal is then discarded, whoever sent it, and a call it interrupted goes on as it does after a stop; the parent is told nothing. `SIGSTOP` always stops, and a handler always runs. A traced process still stops for its tracer, which ends that stop.
- An access of a background process to its terminal that would stop the process fails with `EIO`.

The thread that takes a stop signal begins the stop under the process tree lock, which ranks before the lock of its process, so it lets that lock go first; it waits for the stop without the tree lock ([process.c](../../src/kern/proc/process.c)). What would forbid the stop is asked in the same hold. A `SIGCONT` sent after the signal was taken ends the stop before it begins: each process counts the `SIGCONT`s sent to it, and the thread compares the count it noted when it took the signal, or, for an access to its terminal, before it read the foreground group. The stop keeps that count, because the sender of a `SIGCONT` counts it first and ends the stop in a later step: a stop with the count of now came after every `SIGCONT`, and a late sender leaves it alone. The stop of a traced process goes through its tracer on every path (return to user mode, return from an interrupted system call, and background terminal access), so the tracer sees the signal's information and chooses whether to suppress, deliver, or replace it; a stop signal the tracer lets through is then judged by the same rule as any other. A group that is orphaned while the stop is on its way is seen either here or by the recheck that orphans it, which counts a stop that has only begun as a stopped member, so the group is sent `SIGHUP` and `SIGCONT`.

A caught signal sent to a process belongs to the thread that first reaches the end of its system call with it: the signal moves to that thread, whose call returns `EINTR` and which runs the handler. A call of another thread that the same signal had interrupted runs again, and keeps its wait deadline ([syscall.c](../../src/kern/syscall.c), [signal.c](../../src/kern/proc/signal.c)). A default action stays with the process. `sigreturn` and `close` are never run twice.

#### What init is spared
Nothing else adopts the orphans or shuts the system down, so the kernel does not let a signal end or stop PID 1 by its default action ([signal.c](../../src/kern/proc/signal.c)). It goes by the PID alone, so it holds for any program named by `init=`, from its first instruction and across an `exec`:
- A signal that init neither handles nor ignores, and whose default action ends or stops a process, is dropped when it is sent, like an ignored one: nobody is woken, a timer that sent it is told, and the sender gets 0. The two functions that send a signal to a process and to a thread do this, so it holds for what a program sends and for what the kernel makes for a terminal, a broken pipe, a timer or a soft limit. The signal of a fault and the kill that an exiting process puts on its own threads are not dropped.
- One that a thread blocks stays pending, because the program may take it with `sigwait`. If it is unblocked with the default action, or the handler was taken away meanwhile (also by an `exec`), the thread that is about to take a default action that ends the process drops it.
- `SIGTSTP`, `SIGTTIN` and `SIGTTOU` are not judged again there, nor when a background access to a terminal would stop init. Then only the rule for orphaned process groups (above) keeps init running. The group of PID 1 is orphaned from the start, but it stops being so when a process of another group of the same session moves a child of its own into group 1; while that lasts, such a signal that init unblocks, or such an access, stops init.
- `SIGKILL` and `SIGSTOP` are dropped when a program sends them with `kill` or `sigqueue`, init itself included. What init sends to a thread of its own, with `raise` or `pthread_kill`, is not dropped: the kernel records it as its own signal, so these two end and stop init, and no other process can send to its threads. The kernel's own are not dropped either: the end of a process that exits, a hard limit on processor time, a sandbox, and what a tracer asks for.
- The signal of a fault still ends init. Its instruction would only fault again, for ever.
- A tracer of init is not shown a signal that is dropped when it is sent. What it lets through or puts in the place of another signal is judged by where the first signal came from: it is dropped when a program or the kernel sent that one, and takes effect when that one was the signal of a fault or a trap. A `SIGKILL` or a `SIGSTOP` from the tracer takes effect.

#### Tracing and a change of identity
`ptrace` ([ptrace.c](../../src/kern/proc/ptrace.c)) rests on two checks, and each is made in the same step as what it protects:
- **Who may trace.** An attach checks the target's credential and marks the target traced under one hold of the target's lock. `exec` decides whether it takes the set-id bits of the image under that lock too: a process found traced ignores them, and a process found untraced publishes that its identity will change (`exec_set_id`). From then on an attach is judged by the identity to come and is refused with `EPERM`, except to the superuser. The decision is made once and never taken back, because the image, its stack and `AT_SECURE` are built from it, and after the other threads have been retired an `exec` can neither fail nor start again. An attach during the `exec` of an ordinary image is not affected.
- **What a request works on.** A request begins only on a process that is stopped and that the caller traces, and it holds the process there until it ends (`trace_requests`). A detach, a continue, a kill or a `SIGCONT` ends the stop at once, but each thread waits at the end of `process_stop_current()` until the requests that had begun are done. So a request never reaches the image of a later `exec`, nor the memory a `vfork` child has given back to its parent. The threads that stopped stay too, each with its task. The stop does not count a thread that is already exiting, and such a thread can be reaped while a request runs, its task before it leaves the process's list; so whoever takes a thread from the list to touch its task looks under the process's lock and passes over a thread whose exit is committed (`exit_committed`), and to a tracer that thread is no longer there. Being the tracer is checked only when a request begins: a detach takes effect at once, and the last of the requests that had begun marks every thread before it lets them move, whichever of the requests set what they step or watch and whoever has attached since. When a tracer lets go, what it set is taken back only by the thread that has it: the mark is all that another thread writes then, so letting go touches no thread's task. A marked thread takes them back before it next counts in a stop, when it leaves one, before it returns to user mode, when a step or a watched point traps, and before it stops for a tracer; a trap they made then is discarded, and so is a `SIGTRAP` of theirs that is still pending, so that nothing is left to end the thread. A tracer that dies marks the threads it lets go in the same way. A step belongs to the thread it was asked of. On x86_64 and i386 the trap flag of a user frame has two owners, the program, which may set it itself, and the tracer's step, and the task records them apart: the live frame has the flag while either asks for it, and every copy or view of the frame (the one a signal handler saves, the one a fork copies, the registers `PT_GETREGS` reads) holds only the program's own. So neither a return from a handler after the tracer has let go nor a forked child traps for a step, a signal handler starts with the flag clear, and the program's own flag stays when the step is taken back. One limit: a trap flag the program sets while it is being stepped (with `popf` or `iret`) cannot be told from the step's own, so it is not shown to the debugger and is cleared with the step. On x86_64 a step asked of a thread stopped in a system call entered by `SYSCALL` returns by `IRETQ`, because `SYSRET` would trap before the next instruction. The wait is on the side of the stopped process, in its own threads, so a signal's sender never sleeps. It always ends: a request does not wait for a stopped thread, and a tracer that dies finishes its requests before it lets go of what it traced.

**Whose child it is.** A traced process stays a child to wait for of the parent it was taken from: that parent's wait sleeps instead of failing. Its end is reported to the tracer first and then, once, to that parent, which reaps it; if that parent has ended, init takes its place. Whether its process group is orphaned is likewise judged by that parent and not by the tracer, so to attach or to detach a debugger sends a job no `SIGHUP`; nor is a process stopped under a tracer counted as a stopped member of its job.

#### The C library's heap and `RLIMIT_DATA`
The heap of the C library ([heap.c](../../src/libc/heap.c)) has three sources of memory, and every byte it takes is committed when it is taken, so a request the system cannot back fails at `malloc` with `ENOMEM` and never later at a fault:
- the memory at the break, for blocks below a threshold (a quarter of a mebibyte on 64-bit systems, an eighth on 32-bit ones), which a free end of is given back when it is large;
- mappings for small blocks, taken when the break cannot grow (its upper limit, `RLIMIT_DATA`, or another user of `sbrk`) and returned when empty, except one that is kept; and
- one mapping for each block at or above the threshold, returned whole by `free`, shrunk by `realloc` and grown in place by it when the pages after it are free.

The heap keeps its mappings in a table ordered by address, so a pointer it did not give is refused before any memory is read through it. A growing `realloc` of the last block extends the break, and one before a free block moves down into it, so doubling a buffer does not leave a hole of the old size behind.

`RLIMIT_DATA` bounds the private memory a process has committed (the break, anonymous private mappings, writable private file mappings, thread stacks), not the break alone, so it limits the heap whichever source supplies it. The initial thread's stack and shared mappings are not counted; a mapping with no access is counted when `mprotect` gives it access.

---

## 2. The Two-Tier OS Architecture: POSIX and libkeiland (The OPENSTEP Analogy)

In traditional Unix-like systems, applications either target low-level C libraries and POSIX APIs directly, or depend on fragmented, desktop-specific toolkits (GTK, Qt) that rely on external userland daemon networks (D-Bus, NetworkManager, BlueZ, PulseAudio/PipeWire, ModemManager).

zedBSD unifies this application model through a **Two-Tier OS Architecture**, drawing direct philosophical inspiration from **OPENSTEP** (where the AppKit/Foundation frameworks served as an integrated, multi-system OS API above the Unix kernel):

```
+-----------------------------------------------------------------------------------+
|                           Native Keiland Applications                             |
|          (Browser, Files, Settings, Camera, Terminal, Mail, Phone, Notes)         |
+-----------------------------------------------------------------------------------+
                                          |
                                          v
+-----------------------------------------------------------------------------------+
|                        libkeiland ("Second OS API")                               |
|  - Modern Touch-First UI Toolkit (Gestures, Pens, Glass, Transitions)             |
|  - Device Control (LAN, WiFi, Bluetooth, Display Configuration)                   |
|  - Media Subsystem (Photo Library, Video Playback / Vulkan Video)                 |
|  - Communications (Cellular Voice Calls, SMS/MMS Messaging)                       |
+-----------------------------------------------------------------------------------+
       |                                |                           |
       v                                v                           v
+-----------------------+     +-------------------+     +-----------------------+
|  Keiland Wayland      |     |  Windows Backend  |     |  Linux / FreeBSD      |
|  Backend (zedBSD)     |     |  (Win32 / D3D /   |     |  Backends             |
|  (Wayland + GPU WSI)  |     |   DirectWrite)    |     |  (Wayland / X11)      |
+-----------------------+     +-------------------+     +-----------------------+
       |                                |                           |
       v                                v                           v
+-----------------------+     +-------------------+     +-----------------------+
|  zedBSD Kernel & HAL  |     |  Windows NT / OS  |     |  Linux / FreeBSD      |
|  (Tier 1 POSIX ABI)   |     |                   |     |  Kernels              |
+-----------------------+     +-------------------+     +-----------------------+
```

### Full-Spectrum Device and Service Control in `libkeiland`
Applications linked against `libkeiland` do not need to query separate, platform-specific subsystem daemons or issue ad-hoc ioctls. `libkeiland` serves as a comprehensive, first-class operating environment API covering:
- **Vulkan as the Native Rendering Engine:** All graphical rendering in `libkeiland`—from fluid touch gestures and frosted glass blurs to 2D vector primitives and 3D scenes—targets **Vulkan as the primary, native OS graphics API**.
- **Comprehensive Network Management:** Querying interface status, joining and monitoring IEEE 802.11 WiFi networks, configuring cellular mobile data, and controlling Bluetooth pairing and peripherals.
- **Display and Environment Control:** Multi-monitor topology, panel rotation, brightness curves, color profiles, and docking states.
- **Media and Asset Management:** Photo and video album indexing, camera capture, hardware-accelerated video decoding (via Vulkan Video), and audio routing.
- **Telephony and Messaging:** Managing incoming/outgoing cellular phone calls, contact address books, and SMS/MMS transmission and notification dispatch.

### OS-Transcendental Portability
`libkeiland` is strictly decoupled from the underlying operating system kernel. Applications written using `libkeiland` are immediately portable across platforms:
- **zedBSD:** Runs natively as the primary system framework, interfacing with `networkd`, `audiod`, and the Keiland Wayland compositor.
- **Windows Port:** `libkeiland` has been ported to Microsoft Windows, utilizing native Windows APIs (Win32 windowing, Direct3D/DirectWrite, Windows networking stacks). The official **Keiland Web Browser** already runs natively on Windows using this backend without altering application code.
- **Linux and FreeBSD Ports:** `libkeiland` and the Keiland desktop environment have also been fully ported to Linux and FreeBSD, running on top of native kernel subsystems and standard GPU DRM/KMS stacks.

---

## 3. Decoupling the Client Toolkit from the Desktop Display Protocol

A foundational architectural achievement of the Keiland desktop ecosystem is the complete separation between:
1. **The Touch UI/UX Toolkit (`libkeiland`),** and
2. **The Desktop Display Protocol and Compositor Backend.**

### The Wayland Compositor as a Backend Implementation
The Keiland Wayland compositor is **one backend implementation** among several for `libkeiland`. `libkeiland` does not require a Wayland compositor to function; when running on Windows, it outputs directly through the Windows desktop subsystem.

On zedBSD, the Keiland compositor operates as the native display server:
- **Wayland as the Native Protocol:** Currently, Wayland is chosen as the native protocol because its buffer sharing model (`wl_shm`, DRM/GPU buffer handles, explicit synchronization) is clean, robust, and highly extensible.
- **Protocol Agnosticism and Evolution:** The native communication channel between `libkeiland` and the desktop compositor can be augmented or migrated to a custom protocol in the future simply by adding APIs to the compositor and switching the `libkeiland` backend plugin. Applications built on `libkeiland` remain completely unaffected by protocol revisions.
- **X11 and Traditional Wayland Compatibility:** Concurrently, the Keiland compositor fully implements standard Wayland protocols (`xdg-shell`, subsurfaces, tablet v2, text-input v3) and X11 support (via Xwayland). Existing legacy applications (GTK, Qt, SDL, X11 programs) run alongside native `libkeiland` touch-aware applications with full server-side decoration and window management.

### The Touch-First Desktop Paradigm
Keiland simultaneously achieves four major UI/UX and architectural goals:
1. **Unified Touch-First UI/UX:** Elevates touch, digital pens, mice, and keyboards to first-class, co-equal input mechanisms, eliminating the false dichotomy between "mobile/tablet mode" and "desktop mode".
2. **High-Portability Touch Toolkit:** A rich widget set supporting fluid physics, frosted glass blurs, gestures, and docking titlebars.
3. **Multi-OS Deployment:** The identical toolkit and application binaries or source code run across zedBSD, Windows, Linux, and FreeBSD.
4. **Clean Protocol Separation:** The application code is insulated from the low-level rendering and windowing protocol details.

### Vulkan Rendering Pipeline, Game Mode, and Direct Scanout
In addition to standard desktop compositing, zedBSD and Keiland feature high-performance graphical execution pathways designed around Vulkan:

- **Universal Vulkan Rendering:** Vulkan serves as the unified rendering API across the desktop ecosystem. The Keiland compositor, `libkeiland` GUI components, games, and 3D applications all render through Vulkan queues and pipelines.
- **Game Mode Activation:** When a gaming title, 3D simulation, or low-latency graphics application enters fullscreen display (or requests Game Mode), the desktop compositor automatically shifts from composited scene rendering to **direct scanout**.
- **Direct Hardware Scanout:** Under direct scanout, the application's swapchain buffers—allocated in GPU device memory and shared via kernel capability file descriptors—are handed directly to the hardware display controller pipe via `GPU_DISPLAY_PRESENT` / `GPU_DISPLAY_COMMIT`.
- **Zero-Latency and Full Hardware Throughput:**
  - **Zero Intermediate Blits:** Bypasses compositor scene rendering and intermediate compositing buffers entirely.
  - **Sub-Millisecond Input Latency:** Directly pairs GPU presentation flips with the display refresh cycle (VBLANK), eliminating frame queues and composition lag.
  - **Variable Refresh Rate (VRR):** Enables direct hardware pacing and adaptive synchronization (FreeSync / G-Sync compatible VRR) without compositor frame-rate caps.

---

## 4. Storage and Virtual File System (VFS) Boundaries

The zedBSD storage stack cleanly isolates high-level filesystem operations from block-device DMA transports:

```
Applications / Daemons (Tier 1 & Tier 2)
       | (open, read, write, fsync)
       v
Virtual File System (VFS) [src/kern/vfs/file.c]
       |
       +---> Cache & Buffer Subsystem [src/kern/block/cache.c, src/kern/block/buf.c]
       |        | (Writeback & Backing Claims)
       |        v
       +---> Filesystem Drivers (UFS [src/kern/fs/ufs.c], FAT [src/kern/fs/fat.c])
                | (Block I/O / BIO Requests)
                v
       Disk I/O Subsystem [src/kern/block/disk.c]
                |
                v
       Device Drivers (NVMe, AHCI, SDHCI, USB Storage)
```

- **SD memory cards:** [src/drivers/mmc/sd-card.c](../../src/drivers/mmc/sd-card.c) holds the SD card protocol apart from any controller: identification, selection, bus width and speed, block reads and writes, retries and recovery, a disk `mmcblk<unit>`, and the checks that notice a card taken out. A controller driver gives it a `struct drv_sd_host` with four operations (send one command and move its data, set the clock, set the bus width, reset), which the layer calls one at a time under the unit's mutex; a failed command names its fault and leaves the controller stopped with its FIFOs empty. [src/drivers/mmc/mmc-slot.c](../../src/drivers/mmc/mmc-slot.c) watches the slots. The Moonphaser SoC v1 slot ([src/drivers/platform/mp1/mp1-mmc.c](../../src/drivers/platform/mp1/mp1-mmc.c)) is such a controller driver: programmed I/O, polling and no interrupt, with preemption off while a read's FIFO is emptied for at most a few milliseconds at a time. The DesignWare, Meson and SDHCI drivers carry their own card procedures.
- **Consolidated 64-bit UFS:** The standard root and data filesystem is 64-bit UFS. Legacy UFS1 is not maintained as a runtime alternative. Userland tools ([mkfs](../../userland/base/mkfs)) maintain independent formatters to facilitate cross-platform rootfs generation without host kernel dependencies.
- **An open that creates:** An open with `O_CREAT` looks its path up once ([src/kern/vfs/namei.c](../../src/kern/vfs/namei.c), `namei_path_create_at`). The walk ends either at the object or, when only the last name is missing, in the directory that lacks it. Symbolic links are followed first, so a link whose target is missing leads to the target's directory and name, and the permission check, the letter-case check, the read-only check and the namespace transaction all belong to that directory and its mount. The creation then runs inside the transaction; if another process has taken the name since the lookup, the whole path is looked up again, a bounded number of times. With `O_EXCL` or `O_NOFOLLOW` a link as the last component is not followed: it is an existing name (`EEXIST`) for the first and refused (`ELOOP`) for the second. The operations that never follow the last component (`mkdir`, `mknod`, `link`, `rename`, `unlink`, and `bind` of a local socket) use `namei_parent_path_at` instead, which resolves only the directory and asks for its search permission, so that none of them tells which names a directory the caller may not search holds. A call that asks for a free name reports a taken one (`EEXIST`) also when the caller may not write the directory or the mount is read-only (`rename` with `RENAME_NOREPLACE` reports the read-only mount): the caller could find the name with a lookup. A slash after that last name is not part of it but is kept on the component (`COMPONENT_DIRECTORY`), and [src/kern/vfs/inode.c](../../src/kern/vfs/inode.c) judges it inside the namespace transaction: `unlink` and `rename` refuse an object that is not a directory (`ENOTDIR`, a symbolic link included), and `mknod` (hence `bind`), `link` and `symlink` make nothing under such a name (`EEXIST` when it is taken, `ENOENT` when it is free). `bind` reports any taken name as `EADDRINUSE`. `namei_parent_path_at` refuses `/`, `.` and `..` with `EINVAL`, as there is no last name; the calls that ask for a free name then look the whole path up and report it as taken when it resolves, and `unlink` reports a directory (`EPERM`). `mkdir` and `rmdir` need no check.
- **Memory file systems at boot:** Before the first process runs, the kernel mounts a tmpfs on `/tmp`, on `/run` and on `/dev/shm` ([src/kern/vfs/vfs.c](../../src/kern/vfs/vfs.c)). The root of a new tmpfs is for everyone, with the sticky bit (`01777`), which is what `/tmp` and `/dev/shm` need. `/run` is root's and `0755`: the daemons keep their sockets, locks and directories there under fixed names, and rely on no one else being able to make such a name first. A mount of `/run` that fails ends the boot; a mode that cannot be set is an error in the kernel log, and the boot goes on with `/run` left `01777`. A program of an ordinary user puts its files in `/run/user/<uid>`, never directly in `/run`.
- **Storage Concurrency & Flush Guarantees:** Block devices operate under bounded concurrency queues (e.g. NVMe default depth four). Splitting a syscall into smaller BIOs does not imply hardware command flushes; durability is governed explicitly via `fsync` and [atomic publication](../specs/block-and-storage.md).
- **Writes that keep failing:** UFS and FAT stop taking writes to a volume (every later change fails with `EROFS` until it is mounted again) when the same write of the volume's own metadata, or the flush of the disk's cache, fails three times. The tries are counted at a sync or a barrier, at least five seconds apart, so a burst of syncs is one try; a success starts the count over ([src/kern/block/disk.c](../../src/kern/block/disk.c), `disk_failure_next`). Failures that say nothing of the bytes (want of memory, a timeout, a busy device), a medium that is gone and a write of a file's data never count; a disk that refuses writes (`EROFS`) stops the volume at once. A passing error (want of memory, an interrupted or busy call; `io_error_passes` in [src/kern/block/io.c](../../src/kern/block/io.c)) is returned to the caller of a sync but kept neither as the file's nor as the mount's failure, so that it never hides a loss that nobody was told of; if a pass actually gives dirty pages up under such an error, `EIO` is recorded instead.
- **Commits short of memory:** A commit of the batched journal that cannot get memory keeps the changes in memory and is tried again for as long as it takes; only a device's failure, or a change in memory that cannot be taken back, stops the volume's writes. A call answers success only when every change it made in memory is part of the running transaction; one that fails takes its changes back (a size, a name, a run of blocks), and a partial write answers the bytes it did. Waiting for such commits is bounded, and ends with `ENOMEM`: after about 2 seconds for an ordinary operation, after 10 seconds of such waiting for a truncate or for an unlink that waits for the reclaim worker, without waiting for a page write-back, and at once for a killed thread. A map of a file's blocks on a volume with a running journal does not wait for memory: when the buffer cache gets no line, it reads the block pointers past the cache; on a volume without a journal it waits for a line. A shrinking truncate commits its final size before freeing blocks past the end; a failure before that size is recorded puts the old size back, and blocks left past the end after it are reclaimed by the worker or on the next mount. An unmount commits, writes the homes and records the commits as applied before it takes the journal down, and is refused, the mount left as it was, when any of that fails or the reclaim worker has been short of memory for 10 seconds. When the last commit of an unmount fails after that, the volume takes no more writes and what no commit sealed is discarded; while its lines are still in use the unmount answers the error and keeps the journal, to be tried again.
- **Content and the volume's own blocks:** The buffer cache records for each dirty block whether it is the content of a regular file or the volume's own (metadata, directories, symbolic links). Content that cannot be written does not stop the volume. A block in the buffer cache is given up after three tries counted as above, and a page of the page cache after three failed writes of it; the file and the mount record the error, and the volume goes on. UFS has exceptions: with the batched journal, new data that can be written neither as it is nor as zeroes stops the volume; a write-through mount can stop for a bad block that a new file takes; and with the tail journal, which the content goes through, one failed write of a file's block stops it.
- **New blocks nothing has written:** With the batched journal, blocks allocated past a file's end before their data is written are tracked until their write finishes or the commit's seal writes zeroes over them. Until then, every read of such a block returns zeroes without reading from the disk: the page cache's map, the file's reads and writes, read-ahead and the tail of a shrink ([src/kern/fs/ufs.c](../../src/kern/fs/ufs.c), `ufs_unwritten_map`). An unmount whose last commit, of what came while the journal was taken down, fails reads the volume no more and takes no more writes.
- **Shutting down over a failing volume:** A shutdown gives up on a volume once the time spent on its failures reaches one minute ([src/kern/vfs/shutdown-limit.c](../../src/kern/vfs/shutdown-limit.c)), counted for each volume by itself. One preparation syncs every volume once: those with no record of a failure (at the last preparation, or a write of the mount that failed) first, so that a failing volume does not hold the others back, and the private mounts that no bind shows are written too. A volume that fails for the first time ends the pass over its files at its first failed file, and the rest of them are written at the next preparation; a volume that failed at the last preparation too has every file tried. A walk over a volume's files takes each once: those never tried first, from the oldest, and from the other end of those left after each of them that fails; two files tried before that still have something to write go ahead of them when the walk retries first, or once none is left untried, and the tried files left come last. The volume is charged the time the failing requests took of the files, or of the file system's sync, that ended in an error (not that of requests that succeed beside them, nor of a request that passed when it was written again), and the time between two preparations it failed in without leaving fewer pages to write, at most ten seconds a gap. It is judged after its sync, and after each file that failed; when its time reaches the minute, what it has left to write is counted again: one that left fewer pages in this preparation starts its time again and leaves the rest of its files to the next one, so that files that each fail once are all written. One that did not, but has files still to try, is left for the next preparation without its time starting again, at most twice until it writes on (a second time only when a file never tried fails after a rest that a retried one caused); after such a rest the walk also waits for the second retried file, and a file never tried that fails once three quarters of the minute are spent ends the walk before the first rest. A volume with neither is given up. Fewer dirty pages of files (with those given up) than ever, or fewer dirty lines of the buffer cache than since the pages last reached a new least, show progress; before a volume's first failure, what it had when the preparation began is the measure. The kernel then stops the volume where the file system can, drops what it still held for it, names the volume in its log and goes on to the others, whose disks it flushes as usual; later preparations leave a volume given up alone. A volume that is written without failures, however slowly, is waited for. `sync(2)` and `umount` have no such limit. Where writing back a disk's cache at its flush leaves lines dirty, such as those behind the failed lines of a volume given up, each is written once more by itself, those not tried before first, for at most 15 seconds; the message that the disk could not be flushed counts the blocks still not written. A preparation that still writes after 5 seconds says so on the screen, and every 10 seconds after, naming the volume it writes, with the seconds since the first try, the files it has left of those it had and what they came to when the preparation began (or that only the volume's own records are left), the bytes written since the first try and how long the disk has taken nothing; every line says that turning the power off loses what is left. A preparation that fails says what it wrote and what is left, and until the next one its thread goes on saying every 10 seconds that another try is waited for, for two minutes at most. Those lines come from a short-lived thread for each preparation that reads only names and numbers kept for it and takes no lock; it goes on until the disks are flushed, and nothing is said while the devices are stopped. Where no thread can be made, the one of an earlier preparation goes on, or one that was made at boot and kept unstarted speaks for one preparation.

---

## 5. Low-Level Display Path and Console Handover

Three independent display paths exist within the kernel and driver tiers, ensuring that headless, board-level, and high-performance GPU systems are handled deterministically:

| Display Path | Target Destination | Initialization and Ownership |
| --- | --- | --- |
| **Text Console (`/dev/console`)** | Board firmware display buffer | Initialized once during platform bring-up via the [text-display table](../../include/kern/text-display.h). On PC/AT, this is [drv_pcat_text](../../src/drivers/platform/pcat/graphics/text.c), which renders to the UEFI GOP framebuffer or VGA memory. A UEFI boot without a framebuffer (no usable GOP, as without a monitor) falls back to VGA memory, which such a machine does not show; the kernel boots on and is reached over the network or a serial port. The grid starts at the top left of the framebuffer and, on a boot that is not quiet, goes on from the early console's cells (`pcat.early-screen`) without clearing the screen |
| **Board Graphics (`/dev/graphics`)** | Raw framebuffer drawing | The board [graphics driver](../../src/drivers/platform/pcat/graphics/pcat-graphics.c). Acquiring the device suspends the text console; final close resumes text output |
| **GPU Node (`/dev/gpu0`)** | Hardware scanout pipelines and GPU memory | Managed by dedicated GPU drivers ([i915](../../src/drivers/gpu/i915), [xe](intel-xe-gpu.md), [Venus](../../src/drivers/gpu/venus), AMD RDNA, etc.; see [GPU drivers](../specs/gpu-interface.md)). Used exclusively by the Keiland compositor via [GPU interface](../specs/gpu-interface.md) |

### Seamless Console Handover to GPU
The kernel enforces clean, flicker-free handover rules:
1. Loading a GPU driver and publishing `/dev/gpu0` does not disturb `/dev/console` or overwrite the firmware's visual state. The boot splash or console text remains intact on screen.
2. The GPU driver claims scanout display pipes only when a client (the Keiland compositor) issues an explicit display lease.
3. Upon the very first successful page flip or commit (`GPU_PRESENT`, or `GPU_DISPLAY_PRESENT`, `GPU_DISPLAY_PRESENT_SYNC`, `GPU_DISPLAY_COMMIT` under a lease), the kernel notifies the text console driver to retire its use of the physical display. From that point forward, console log messages are routed exclusively to memory ring buffers and serial debug ports, ensuring the compositor retains exclusive, tearing-free display control. The kernel counts the display leases of the whole system; when none is left for two seconds and the display driver confirms it shows the boot framebuffer again as it was, the console draws on it again (`kern_text_restart()`), and `KERN_SYSTEM_SHOW_CONSOLE` asks for that at once. A driver without the confirming operation leaves the console off the display.

---

## 6. Terminals and USB Serial Adapters

A terminal is the object a process reads and writes through the line discipline of [tty.c](../../src/kern/tty/tty.c): canonical input, echo, signals, job control, output processing and `termios`. The discipline is shared; what differs is the backend that supplies the bytes.

| Backend | Nodes | What is on the other side |
| --- | --- | --- |
| **Console** | `/dev/console`, `/dev/ttyv0` to `ttyv3` | The text display and keyboard, and when the platform has one a single serial line that mirrors the console (`serial-console(4)`). Terminal output reaches the line as the output flags leave it, escape sequences included; only the kernel's own newlines get a carriage return added |
| **Pseudo-terminal** | `/dev/ptmx`, `/dev/pts/N` | A process that holds the master side |
| **Serial port** | `/dev/ttyU0` to `/dev/ttyU15` | One UART of a USB serial adapter |

A serial port is a terminal like the others, with a line that has its own hardware: a speed, a character format, the modem lines DTR, RTS, CTS, DSR, DCD and RI, and a break. The device it belongs to can also vanish at any moment. The rules that follow from that:

- **The driver sees a narrow interface.** A driver registers a port with `tty_port_register()` and a table of operations ([include/kern/tty.h](../../include/kern/tty.h)): open, close, set the line, drive the modem lines, start and stop a break, drain, and "output is ready". The terminal layer calls them from process context, one at a time for a port (the port's mutex); the operations that must not sleep only note the work and wake the driver. In the other direction the driver gives the terminal received bytes (`tty_port_input()`), takes output (`tty_port_output_take()`) and reports the modem lines (`tty_port_modem_status()`). The terminal layer knows no chip.
- **Input is never dropped by the terminal layer.** `tty_port_input()` takes a byte only when the input queue surely has room for it, and tells the driver when room comes back. A driver that cannot deliver a byte holds it and holds the adapter back; losing a byte for want of room in the queue is not allowed (the sender is stopped by flow control instead). A canonical queue that is full of one unfinished line drops, as the console does, because no reader would ever make room.
- **Output waits in a ring.** Writers put bytes in a ring of 4096 bytes in the terminal layer and the driver takes them; a writer waits for room, so a slow line slows the writer instead of growing memory.
- **A port is hung up when its carrier falls or the device goes.** The foreground group of the controlling session receives `SIGHUP` and `SIGCONT` and the session loses the terminal; later reads return 0 and writes fail with `EIO`. The driver's `tty_port_withdraw()` returns only when no operation of the driver is running or will be called, so the driver may then free its own state.
- **The port's memory outlives the device.** A process holds its controlling terminal by pointer, so the `struct tty` of a port slot is allocated once and never freed; a slot is reused for the next port of the same number only after every file of the old one is closed, and a process with a stale reference finds it stale through the association generation.

### USB serial adapters

An adapter is made a terminal in three layers. Each depends only on the layer below it.

```
 /dev/ttyU<N>    terminal layer: serial-port backend of tty.c
      |  tty_port_* (include/kern/tty.h)
 usb-serial      common layer: transfers, worker thread, receive queue, detach
      |  drv_usb_serial_chip (include/drivers/usb/usb-serial.h)
 usb-pl2303, usb-ftdi    chip drivers: control transfers, packet format
```

- **Common layer** ([usb-serial.c](../../src/drivers/usb/usb-serial.c)). For each UART it owns the bulk IN, bulk OUT and (if the chip has one) interrupt IN transfers and one worker thread. Completion callbacks only mark work and wake the worker; the worker retires the transfers, hands what they hold to the chip driver, moves bytes to the terminal and submits the next transfers. Received bytes wait in a queue of 4096 entries (a byte with the error the chip reported for it). A bulk IN transfer is put on the bus only while the queue has room for it, so a slow reader holds the adapter back and, when hardware flow control is on, the adapter lowers RTS. A pipe that stalls is recovered by stopping all of the port's transfers and clearing the halt; a pipe that keeps failing (more than eight transfers in a row) is given up and logged. Removal withdraws the terminal, stops every transfer and the worker, removes the node and frees the port.
- **Chip drivers** ([usb-pl2303.c](../../src/drivers/usb/usb-pl2303.c), [usb-ftdi.c](../../src/drivers/usb/usb-ftdi.c)). They match by vendor and product ([ID tables](../../src/drivers/usb/usb-serial-ids.c)), tell the chip generation apart, run the chip's startup, and implement what only the chip knows: the speed encoding, the line format, DTR and RTS, the break, the drain, and how its bulk and interrupt data carry the modem lines and line errors. An FTDI chip with several UARTs binds once for each interface, so each UART is a port of its own. The arithmetic (speed divisors, line coding, status bits, ID lookup) is in separate source files that touch no device.
- **Match and attach.** A driver takes an interface only when the host controller can run several transfers at once (all PC controllers can). A chip the driver does not know, and the JTAG interface of a few FTDI-based boards, are refused with a line in the log.

The drivers are compiled in by default on x86_64 (`CONFIG_DRIVER_USB_SERIAL`, `CONFIG_DRIVER_USB_PL2303`, `CONFIG_DRIVER_USB_FTDI`) and off elsewhere.

Not implemented: hardware flow control (`CRTSCTS`), speeds above 230400, and the requests that read and set the modem lines and hold a break (`TIOCMGET`, `TIOCMSET`, `TIOCMBIS`, `TIOCMBIC`, `TIOCSBRK`, `TIOCCBRK`) are not yet part of the terminal interface, although the drivers and the terminal layer already carry the information (the adapter's own flow control is set to off, the modem inputs are read, the break is sent by `tcsendbreak`). Also not implemented: CDC ACM and other chips (the common layer is shaped for them to be added as chip drivers), the bit-bang and MPSSE modes of FTDI chips, and persistent names for a particular adapter.

The user-visible interface is in [Serial ports](../specs/control-devices.md#serial-ports-devttyun).

---

## 7. Interfaces and Policy Guidelines

- **Public C Headers:** Public libc symbols live in [include/libc](../../include/libc); kernel UAPI structures live in [include/uapi](../../include/uapi). Applications must compile against target sysroots rather than relying on host Linux/BSD headers.
- **Input and Control Separation:** Event input ([evdev](../specs/evdev.md)) and graphical display ([control-devices](../specs/control-devices.md)) have independent file descriptors. Holding a graphics lease does not grant unmediated access to raw input devices without appropriate session capability tokens.
- **Separation of Policy and Mechanism:** Kernel drivers provide hardware manipulation primitives; all configuration policy (such as WLAN association, DHCP negotiation, audio stream mixing, session startup) resides strictly in userland daemons ([networkd](../../userland/base/networkd), [audiod](../../userland/base/audiod), [sessiond](../../userland/base/sessiond)).
- **USB transfer time limits:** A class driver gives each transfer a time limit at setup. The USB core ends an asynchronous transfer (one with a completion callback) when its limit passes: one core thread cancels it and the driver's callback sees `DRV_USB_URB_TIMEOUT`; on xHCI the other transfers queued on the same endpoint end cancelled with it. Isochronous transfers with a callback take no limit. A synchronous transfer is timed by its waiter. The rules that keep a late limit off a reused transfer are at the head of [usb.c](../../src/drivers/usb/usb.c) and in [usb.h](../../include/drivers/usb/usb.h).

- **Kernel log: what a driver shows by default:** A driver logs with `kern_logf()` what a person at the machine needs without asking for it, and with `kern_logf_debug(class, ...)` ([klog.h](../../include/kern/klog.h)) everything else. Every record goes to the log buffer (`dmesg`, which only the superuser can read) and the platform debug port (the serial line on the boards that have one; nothing on the PC/AT and the PC-98); a diagnostic record is drawn on the console only when the boot parameter `kmsg.debug=` names its class (an explicit `kmsg=console` names every class), so a loud boot is not slowed by a driver's chatter. Each record is classified, the first rule that applies deciding:
  1. **Error:** the function goes on to return an error or leave through a failure path, a device or a feature is given up, or hardware or firmware failed (a timeout, a hang, a reset, a fault, a firmware that is missing or refused, memory that ran out). `kern_logf()`. An error line in a function that many callers go through stays an error even when one caller expects it.
  2. **Warning:** the work goes on, but in a worse or unexpected state (firmware data that was corrected, a resource kept on purpose, a branch that should not be reached, a count of what was refused or failed). `kern_logf()`.
  3. **Notice to the administrator:** the answer to a boot parameter or sysctl the administrator gave (`i915.start=manual`, `xe.native=off`, `hw.gpu.start`), and what the administrator has to do. `kern_logf()`.
  4. **Summary:** one to three lines for each device at its start (what was recognized, the display mode, the result). `kern_logf()`.
  5. **Diagnostic:** all the rest: the progress that succeeded, values read from hardware, register and trace dumps, firmware that loaded, the successful runtime events (jobs, frames, pipeline compiles, suspend and resume). `kern_logf_debug()`.

  When one call logs both a success and a failure and the failure is told elsewhere, the call is a diagnostic; when it is not told elsewhere, the call is split into `kern_logf()` for the failure and `kern_logf_debug()` for the success. A line that cannot be told from a failure is a warning. A new class is added with a line in the class enum of `klog.h`, in the name table of `klog.c`, and in the table of [kernel boot parameters](../specs/kernel-boot-parameters.md).

---

## 8. Related Architecture Documents

- [Keiland Desktop Architecture](keiland.md): Detailed specifications of the Keiland desktop, tablet and phone modes, client lifecycle, and Wayland extensions.
- [HAL and BSP Architecture](hal-and-bsp.md): HAL subsystems, machine primitives, and instructions for porting zedBSD to new architectures and boards.
- [Graphics and Wayland Subsystem](graphics-and-wayland.md): Deep dive into GPU handles, WSI, Vulkan Video, and `/usr/bin/wayland` compositor modes.
- [Session Management Architecture](session-management.md): Multi-seat session orchestration, `/dev/session`, authentication, and seat switching.
- [Networking Architecture](networking.md): Kernel network stack, `networkd`, WiFi management, and `/sbin/net` tooling.
- [Audio Architecture](audio.md): `audiod`, shared memory audio rings, and the application path through `libkeiland` (`kl_audio_*`) and the Keiland compositor.
