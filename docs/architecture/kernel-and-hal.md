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
| **Drivers** | Bus discovery (PCI, USB, I2C), block storage, network MAC/PHY, GPU submission, and audio codecs; [generic](../../src/drivers/generic), [PCI](../../src/drivers/pci), [USB](../../src/drivers/usb), [filesystems](../../src/drivers/fs) | Device teardown must retire DMA and inflight requests before resource reclamation |
| **Core Userland** | System initialization, device policy daemons, and C library; [init](../../userland/base/init), [networkd](../../userland/base/networkd), [audiod](../../userland/base/audiod), [sessiond](../../userland/base/sessiond), [libc](../../src/libc) | Sits on Tier 1 POSIX syscalls; manages system-wide state and policy |
| **Application Framework** | **libkeiland** (Tier 2 "Second OS API"); [libkeiland](../../userland/desktop/include/keiland/keiland.h) | Unified application API spanning UI, peripherals, communications, and media; abstracted from display backends and underlying OS |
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

The commit limit (about the physical memory free at boot, less 256 KiB, plus the swap) is the promise that every committed page has a place in memory or in swap, so a fault inside committed memory waits for reclaim rather than failing. zedBSD assumes the swap is large enough for this; a shortage of commit is a swap-sizing matter, described in [Sizing swap](../howto/boot-and-storage.md#sizing-swap).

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
       +---> Filesystem Drivers (UFS [src/drivers/fs/ufs.c], FAT [src/drivers/fs/fat.c])
                | (Block I/O / BIO Requests)
                v
       Disk I/O Subsystem [src/kern/block/disk.c]
                |
                v
       Device Drivers (NVMe, AHCI, SDHCI, USB Storage)
```

- **Consolidated 64-bit UFS:** The standard root and data filesystem is 64-bit UFS. Legacy UFS1 is not maintained as a runtime alternative. Userland tools ([mkfs](../../userland/base/mkfs)) maintain independent formatters to facilitate cross-platform rootfs generation without host kernel dependencies.
- **Storage Concurrency & Flush Guarantees:** Block devices operate under bounded concurrency queues (e.g. NVMe default depth four). Splitting a syscall into smaller BIOs does not imply hardware command flushes; durability is governed explicitly via `fsync` and [atomic publication](../specs/block-and-storage.md).

---

## 5. Low-Level Display Path and Console Handover

Three independent display paths exist within the kernel and driver tiers, ensuring that headless, board-level, and high-performance GPU systems are handled deterministically:

| Display Path | Target Destination | Initialization and Ownership |
| --- | --- | --- |
| **Text Console (`/dev/console`)** | Board firmware display buffer | Initialized once during platform bring-up via the [text-display table](../../include/kern/text-display.h). On PC/AT, this is [drv_pcat_text](../../src/drivers/platform/pcat/graphics/text.c), which renders to the UEFI GOP framebuffer or VGA memory. A UEFI boot without a framebuffer (no usable GOP, as without a monitor) falls back to VGA memory, which such a machine does not show; the kernel boots on and is reached over the network or a serial port |
| **Board Graphics (`/dev/graphics`)** | Raw framebuffer drawing | The board [graphics driver](../../src/drivers/platform/pcat/graphics/pcat-graphics.c). Acquiring the device suspends the text console; final close resumes text output |
| **GPU Node (`/dev/gpu0`)** | Hardware scanout pipelines and GPU memory | Managed by dedicated GPU drivers ([i915](../../src/drivers/gpu/i915), [xe](intel-xe-gpu.md), [Venus](../../src/drivers/gpu/venus), AMD RDNA, etc.; see [GPU drivers](../specs/gpu-interface.md)). Used exclusively by the Keiland compositor via [GPU interface](../specs/gpu-interface.md) |

### Seamless Console Handover to GPU
The kernel enforces clean, flicker-free handover rules:
1. Loading a GPU driver and publishing `/dev/gpu0` does not disturb `/dev/console` or overwrite the firmware's visual state. The boot splash or console text remains intact on screen.
2. The GPU driver claims scanout display pipes only when a client (the Keiland compositor) issues an explicit display lease.
3. Upon the very first successful page flip or commit (`GPU_PRESENT`, or `GPU_DISPLAY_PRESENT`, `GPU_DISPLAY_PRESENT_SYNC`, `GPU_DISPLAY_COMMIT` under a lease), the kernel notifies the text console driver to retire its use of the physical display. From that point forward, console log messages are routed exclusively to memory ring buffers and serial debug ports, ensuring the compositor retains exclusive, tearing-free display control. The kernel counts the display leases of the whole system; when none is left for two seconds and the display driver confirms it shows the boot framebuffer again as it was, the console draws on it again (`kern_text_restart()`), and `KERN_SYSTEM_SHOW_CONSOLE` asks for that at once. A driver without the confirming operation leaves the console off the display.

---

## 6. Interfaces and Policy Guidelines

- **Public C Headers:** Public libc symbols live in [include/libc](../../include/libc); kernel UAPI structures live in [include/uapi](../../include/uapi). Applications must compile against target sysroots rather than relying on host Linux/BSD headers.
- **Input and Control Separation:** Event input ([evdev](../specs/evdev.md)) and graphical display ([control-devices](../specs/control-devices.md)) have independent file descriptors. Holding a graphics lease does not grant unmediated access to raw input devices without appropriate session capability tokens.
- **Separation of Policy and Mechanism:** Kernel drivers provide hardware manipulation primitives; all configuration policy (such as WLAN association, DHCP negotiation, audio stream mixing, session startup) resides strictly in userland daemons ([networkd](../../userland/base/networkd), [audiod](../../userland/base/audiod), [sessiond](../../userland/base/sessiond)).
- **USB transfer time limits:** A class driver gives each transfer a time limit at setup. The USB core ends an asynchronous transfer (one with a completion callback) when its limit passes: one core thread cancels it and the driver's callback sees `DRV_USB_URB_TIMEOUT`; on xHCI the other transfers queued on the same endpoint end cancelled with it. Isochronous transfers with a callback take no limit. A synchronous transfer is timed by its waiter. The rules that keep a late limit off a reused transfer are at the head of [usb.c](../../src/drivers/usb/usb.c) and in [usb.h](../../include/drivers/usb/usb.h).

---

## 7. Related Architecture Documents

- [Keiland Desktop Architecture](keiland.md): Detailed specifications of the Keiland desktop, tablet and phone modes, client lifecycle, and Wayland extensions.
- [HAL and BSP Architecture](hal-and-bsp.md): HAL subsystems, machine primitives, and instructions for porting zedBSD to new architectures and boards.
- [Graphics and Wayland Subsystem](graphics-and-wayland.md): Deep dive into GPU handles, WSI, Vulkan Video, and `/usr/bin/wayland` compositor modes.
- [Session Management Architecture](session-management.md): Multi-seat session orchestration, `/dev/session`, authentication, and seat switching.
- [Networking Architecture](networking.md): Kernel network stack, `networkd`, WiFi management, and `/sbin/net` tooling.
- [Audio Architecture](audio.md): `audiod`, shared memory audio rings, and the application path through `libkeiland` (`kl_audio_*`) and the Keiland compositor.
