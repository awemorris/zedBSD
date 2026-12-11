# Intel xe GPU driver

Status: current

The xe driver drives the integrated graphics of Intel's Meteor Lake, Arrow
Lake and Lunar Lake processors and publishes them as `/dev/gpuN` nodes through
the kernel GPU framework ([GPU interface](../specs/gpu-interface.md)). It
stands beside the i915 driver, which keeps the generations from Skylake to
Raptor Lake. Discrete Intel Arc cards are outside its scope.

---

## 1. Why a second Intel driver

From Meteor Lake on, Intel's graphics differs from the generations i915 drives
in the parts a driver is built around:

- **Submission through the GuC.** Work reaches the engines through the GuC
  microcontroller's scheduler instead of the execlist ports the driver writes
  itself.
- **Memory without the shared last-level cache.** Each page table entry names
  an index into a page attribute table that selects caching and coherency;
  stolen memory is reached through BAR 2 and addressed in the global GTT by
  its offset, not its physical address.
- **A separate media GT.** Video engines live in a second GT with its own
  registers, forcewake, interrupts and GuC.
- **New shader ISA and display.** Xe2 (Lunar Lake) has 64-byte registers and
  SIMD16/32 dispatch; display versions 14 and 20 use the C10/C20 PHYs; images
  are tiled in Tile4 instead of Y tiles.

Carrying both models in one driver would put a branch on the generation in
most of its files. xe is therefore an independent driver: it shares no source
with i915. Code that suits both was copied and adapted, so a change in one
driver never alters the other.

Both drivers use the same GPU framework, display helpers (EDID, modes,
timing), SPIR-V front end and command stream codec.

---

## 2. Parts

| Part | Responsibility |
| --- | --- |
| Attach and start | PCI attach records the device; a start worker brings the hardware up once the kernel can run threads and timed waits, then publishes the node. |
| Platform description | The PCI ID decides that a device is xe's; the GMD_ID registers (graphics, media, display) give the IP versions, and a table of per-version descriptions holds every difference (engines, page attributes, forcewake and steering ranges, workarounds, firmware names, shader backend, display). A version missing from the table is not driven. |
| GTs | The primary GT (render, compute, copy) and the media GT (video), each with its own GuC, command transport, context IDs and reset. |
| Memory | Stolen memory, the global GTT, page attribute tables, per-process page tables, objects and TLB invalidation through the GuC. |
| Firmware | GuC, HuC and display DMC images read from the root file system and placed in the global GTT for the microcontrollers to load. |
| Submission | Contexts registered with the GuC; jobs, fences, recovery and session failure through the GPU framework. |
| Vulkan executor | Decodes the command stream into Xe2 state and commands, one command at a time ([submission](../specs/gpu-submission-and-sync.md)). |
| Shader compiler | Lowers the shared intermediate representation to the EU instruction set of each supported generation. |
| Display | Takes over the head the firmware lit: first by copying frames into the firmware's framebuffer, then by driving the display engine itself. |

---

## 3. Starting and publishing a node

A node is a promise that the desktop can appear on it: the seat manager waits
for `/dev/gpu0` and starts the graphical login there
([session management](session-management.md)). xe therefore publishes a node
by itself only for a device whose display it can drive (the head the firmware
lit). A device it cannot show the desktop on, because its display could not
be brought up, is held: it is counted in `hw.gpu.start`, and root starts it by
writing that variable. The boot word `xe.start=manual` holds every device even
when its display works.

While the driver keeps the firmware's picture, the election of an unshown
GPU ([graphics](graphics-and-wayland.md#7-which-gpu-shows-the-desktop-when-there-are-several))
starts nothing, as for i915.

The kernel's `hw.gpu.start` keeps the operations of every driver that can hold
devices, so i915, xe and other holding drivers answer it together.

---

## 4. Firmware and the GuC

- The GuC is required: without its image the device is not driven and the
  firmware's screen stays. There is no execlist path.
- The microcontrollers' memory (WOPCM) is partitioned once and then locked
  until a cold boot or a driver-initiated function reset. The partition
  includes the HuC from the first load, so it never changes later.
- The HuC is loaded into the media GT before its GuC and authenticated by the
  GuC for unprotected media work. The GSC microcontroller is not loaded:
  nothing in the system uses protected content, and the HuC is not needed by
  the Vulkan video paths, which use the fixed-function decode and constant-QP
  encode engines.
- Recovery escalates: the GuC resets a hung engine and the driver fails only
  that context's session; a GuC that stops answering leads to a GT reset and a
  GuC reload, failing every session of that GT; a reload that fails marks the
  device failed until every open has closed.
- Before the machine restarts, the driver resets the function, so the next
  boot finds the microcontrollers unloaded and the WOPCM unlocked.

The firmware files come from linux-firmware in one package; their licences
forbid disassembly, so firmware faults are diagnosed only from the GuC log,
status registers and the messages the GuC sends.

---

## 5. Memory and image layouts

- Objects the kernel and the GuC share with the CPU use a cached, coherent
  page attribute, so no cache flush is needed between them.
- Vulkan memory types offer cached coherent and write-combined memory;
  scanout images use the display's attribute.
- Compressed page attributes are never used, by the kernel or by programs, so
  the compression metadata of a page is never read and need not be cleared.
- Images shared between processes or scanned out are linear rows or Intel's
  Tile4 layout (`GPU_IMAGE_LAYOUTS` names what the device offers).

---

## 6. Related documents

- [Kernel, HAL and driver boundaries](kernel-and-hal.md)
- [Graphics and Wayland architecture](graphics-and-wayland.md)
- [Session management](session-management.md)
- [GPU device interface](../specs/gpu-interface.md)
- [GPU submission and synchronization](../specs/gpu-submission-and-sync.md)
- [GPU memory and sharing](../specs/gpu-memory-and-sharing.md)
