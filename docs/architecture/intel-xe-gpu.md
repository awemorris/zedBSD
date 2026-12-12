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
| Memory | Stolen memory, the global GTT (keeping the range the firmware's display uses), page attribute tables, per-process page tables, objects and TLB invalidation through the GuC. |
| Firmware | Microcontroller images read from the root file system: the GuC image is placed in the global GTT and copied into the microcontrollers' memory by DMA; the display DMC program is written by the driver through registers. |
| Submission | Contexts registered with the GuC; jobs, fences, recovery and session failure through the GPU framework. |
| Vulkan executor | Decodes the command stream into Xe2 state and commands, one command at a time ([submission](../specs/gpu-submission-and-sync.md)). It answers the Vulkan 1.1 and 1.2 queries and offers the features and limits i915's executor offers on Gen12, except the geometry stage (its compiler has no geometry backend yet, so the device offers no geometry shader and libGL stops at OpenGL 3.1) and video. |
| Shader compiler | Lowers the shared intermediate representation to the EU instruction set of each supported generation. |
| Display | Takes over the head the firmware lit (section 3.1): on display 20 it keeps the firmware's mode and flips the firmware's plane to the frames itself (with the DMC loaded, the power wells and DC states taken over, a cursor plane and the panel's light); otherwise, or when a flip fails, it copies frames into the firmware's framebuffer. Mode setting and other outputs come later. |

---

## 3. Starting and publishing a node

A node is a promise that the desktop can appear on it: the seat manager waits
for `/dev/gpu0` and starts the graphical login there
([session management](session-management.md)). xe therefore publishes a node
by itself only for a device whose display it can drive (the head the firmware
lit). A device it cannot show the desktop on, because its display could not
be brought up, is held: it is counted in `hw.gpu.start`, and root starts it by
writing that variable, which publishes a node that renders only. The boot word `xe.start=manual` holds every device even
when its display works.

While the driver keeps the firmware's picture, the election of an unshown
GPU ([graphics](graphics-and-wayland.md#7-which-gpu-shows-the-desktop-when-there-are-several))
starts nothing, as for i915.

The kernel's `hw.gpu.start` keeps the operations of every driver that can hold
devices, so i915, xe and other holding drivers answer it together: reading it
gives the devices all of them hold, and writing 1 starts each of them.

The start publishes the node before it stops counting the device in
`hw.gpu.attaching`, so the graphical login, which waits while that count is
nonzero, finds `/dev/gpu0`.

### 3.1 The display of the panel the firmware lit

- The firmware's plane keeps scanning out the framebuffer the loader handed
  over, which lies in the stolen memory; the start kept that plane's GGTT
  range and the stolen pages it names (section 5). The device has a display
  when the loader's framebuffer lies wholly in the usable stolen memory BAR 2
  shows and the start kept at least one lit plane; a framebuffer elsewhere
  is another device's picture.
- The node offers one output, as i915's boot framebuffer display does: the
  built-in panel, connected, in the firmware's mode; FIFO presentation of
  copied or shared frames in BGRA or RGBA; one lease at a time; no overlays
  and no EDID. How frames reach the panel depends on the display version.
- **Display 20, flipped natively.** When exactly one pipe is lit, its
  transcoder runs, and its first plane scans the loader's framebuffer out
  in linear 32-bit XRGB with no rotation, offset, asynchronous flip or
  panel self refresh, the driver takes that plane over without touching
  the pipe, the port, the clocks or the PLLs. It holds the DC states off,
  takes over the power wells the firmware lit, loads the DMC (and then
  lets the DC states the version allows in), measures the refresh from the
  pipe's frame counter, and makes two buffers of the plane's extent in
  system memory. A presentation waits for the flip before it to latch, then
  either points the plane at a shared frame where it lies (linear rows
  bound into the global GTT, or a Tile4 frame through a display page table:
  one GGTT-format entry per page, the table bound on 2 MiB, since the
  display reads every tiled surface through one) and waits for that flip to
  latch, or copies the frame into the buffer the plane does not show
  (gathering a Tile4 frame from its tiles) and arms the flip. The flip takes
  effect at the next vertical blank, so frames do not tear; refresh
  boundaries are the pipe's frame counter. A flip that does not latch
  within a second puts the plane back on the firmware's framebuffer and the
  copies below take over for the rest of the boot. The end of a lease, and
  the device's stop, put the plane back on the firmware's framebuffer.
- **Cursor plane (display 20).** The pipe's cursor plane shows the lease
  holder's cursor in 64x64 ARGB from two buffers. It needs a part of the
  display buffer: the start moves the end of the first plane's part to the
  cursor (as many blocks as the deepest level of a 256-pixel cursor needs,
  at least 32), turns off the first plane's watermark levels the smaller
  part cannot hold, and computes the cursor's watermarks from the memory
  latencies, the line total and the pixel rate (the measured refresh times
  the totals). Without such a part the output has no `HAS_CURSOR`.
- **The panel's light (display 20).** The VBT in the firmware's OpRegion
  says whether the panel's light is the display's PWM (the firmware's
  period, polarity and enable are kept; only the duty moves) or the
  panel's own brightness over the eDP AUX channel (the VESA DPCD
  registers, with the panel put in that mode). The light is a backlight
  device (`/dev/backlight`), and `GPU_DISPLAY_POWER` turns it off and on
  for the lease holder; the end of the lease turns it on.
- **Copies (other versions, or after a failed flip).** The mode is reported
  at 60 Hz (the firmware's refresh is not read) with refresh boundaries
  from a virtual clock, and there is no cursor and no power control.
  A presentation is synchronous. The CPU reads the frame from the session's
  memory, which is one physically contiguous run in the direct map, and
  writes its rows into the framebuffer through a write-combining view,
  swapping red and blue when the framebuffer's order is not the frame's.
  The GPU takes no part: an extra copy through it would not spare the CPU's.
  Memory the GPU writes without snooping the CPU's caches has its lines
  dropped first. A larger frame is clipped to its top-left; a smaller one
  leaves the rest as the claim cleared it. Frames can tear, since the copy
  does not wait for the panel's refresh. A Tile4 frame is gathered from its
  tiles.
- A claim stops the kernel's text console and clears the framebuffer; the
  end of the lease, also by the holder's exit, gives the console the screen
  back.

---

## 4. Firmware and the GuC

- The GuC is required: without its image the device is not driven and the
  firmware's screen stays. There is no execlist path.
- The microcontrollers' memory (WOPCM) is partitioned by whoever writes it
  first (the firmware, an earlier system or this driver) and then stays
  locked until a cold boot or a function reset. Every GuC load, also after a
  GT reset or a resume, reads the lock and fits the GuC into the partition it
  finds.
- Each GT loads its own GuC: a minimal load first, to read the hardware
  configuration table, then the real load, the command transport, the
  recording of each engine class's default context, and the GuC's frequency
  and power management.
- The GuC picks each GT's frequency and puts the GT to sleep when it idles.
  After every load the driver resets the GuC's management on a shared page,
  keeps its range within the fused highest frequency, asks for the strategy
  that favors compute and the base power profile, and hands the render
  sleep states to the GuC; it takes them back before the GuC stops. The
  power gating of idle units is the driver's own setting. A GuC whose
  management does not start leaves the GT at the firmware's frequency and
  the device still starts.
- `hw.gputelemetry` lists an `xe` entry per started device: the frequency
  the primary GT runs at (0 asleep) and the one requested, the range, and
  the time the GT slept.
- Recovery escalates. A context that runs past its time limit has its
  scheduling disabled through the GuC, and the GuC resets a hung engine; only
  that context's session fails. A GuC that stops answering leads to a GT
  reset and a GuC reload, failing every session of that GT. A reload that
  fails marks the device failed until every open has closed.
- GT resets run on a recovery thread of the device's own, which anyone may
  ask (the transport's receiver too, when the transport breaks or the GuC
  reports an engine it could not reset). The reset refuses new work, stops
  the GuC, resets the whole GT, fails every context of the GT (the GuC forgot
  them all, and contexts their owners already gave up on are freed only
  now), and runs the GT's start again from the memory attributes to the
  GuC's load; the golden images recorded at the first start are reused.
  Three asked resets within ten seconds fail the device instead, as does a
  reset that fails. A failed device refuses new work and fails every
  context, but keeps every memory the GPU may still reach; only a device
  reset (root's) brings it back.
- The driver's reports (`GPU_DIAGNOSE`, laid out in `<uapi/xe.h>`) are the
  device's state (each GT's GuC, transport, submission, resets and contexts
  by state), a GT's GuC log as the GuC wrote it (root's only: it holds the
  firmware's records and the kernel's GPU addresses), and a GT's contexts
  one by one.
- The HuC is loaded into the media GT before its GuC and authenticated by the
  GuC, which is what unprotected media work needs. The Vulkan video paths
  (fixed-function decode, constant-QP encode) do not use it. The GSC
  microcontroller is not loaded: only protected content and HDCP 2.x need it,
  and both also need the host's management-engine interface, which the
  system does not drive.
- Before the machine restarts, the driver resets the function, so the next
  boot finds the microcontrollers stopped and the WOPCM unlocked.
- Every firmware file xe needs comes from linux-firmware in one package,
  `xe-firmware`, which carries both licences the files are under.
- The firmware licences forbid disassembly, so firmware faults are diagnosed
  only from the GuC log, status registers and the messages the GuC sends.

### 4.1 Contexts and jobs

- A context is one object: its image (a page of per-process status, then
  the engine state the engine saves and restores) followed by its ring.
  Each GT gives its contexts GuC IDs from a space of its own; an ID is free
  again only once the GuC has answered the context's deregistration.
- A context is registered with the GuC at its first job. A job's commands
  go into the ring, the ring's new tail into the image, and the GuC is told
  to schedule the context, the first time by turning its scheduling on.
  A job ends by writing its sequence number into the status page and
  raising the engine's user interrupt; the interrupt, or a waiter that
  reads the number, finishes every job the number has passed.
- Every message that moves a context is posted. The GuC answers scheduling
  changes and deregistrations with events, which the GT's receiver thread
  turns into state changes; the receiver never sends, and a sender waits
  for an answer without holding the lock other senders take, so the two
  never wait for each other. An answer that does not come leaves the
  context lost until the GuC is loaded again.
- After its load each GT runs a first job (a copy engine stores a word
  that the driver reads back) and records each engine class's default
  context: a context made from nothing runs the class's setup, a second
  context runs so the engine saves the first one's state, and that image is
  kept. Later contexts of the class start from it, and the GuC restores an
  engine's state from it after a reset. The images are recorded once and
  copied into the GuC's data again after every load.
- TLB invalidations go through the GuC once the GT's submission is on, and
  through the GuC's registers before.

### 4.2 Sessions

- Each open of the node has its own GPU address space, with an address
  space ID no other live open has (the GPU tags its translations with
  it). Its contexts on the render and copy engines are made at their
  first job.
- A session's memory (storage resources and blobs) is one physically
  contiguous run of system memory each, seen by the CPU through the direct
  map and by the GPU with the cached coherent page attribute, so neither
  side flushes for the other. The GPU gets the run's physical address, so
  the node is published only on a bus that maps memory one to one.
- Addresses are never given twice in a session: the executor's own
  objects take them below 4 GiB, where a compute thread's 32-bit reads
  reach, and the program's memory from 4 GiB up. Every object starts on a
  64 KiB boundary, where a Tile64 image may begin. Freeing memory drops the
  GPU's translations of it through the GuC first; memory whose
  translations could not be proven gone is never given back.
- A blob can be shared with another open of the node, as with i915: an
  export holds the blob's pages, and an import maps the same pages into
  the importer's address space, at an address of its own with the page
  attribute the blob was made with. The pages go back when the blob, its
  exports and its imports have all gone, and are kept for good if any of
  them could not have its translations dropped. Nothing is shared with
  another device. The first export with an image's description records it
  with the pages; a later export with another description is refused, and
  a display presenting the blob lays it out as recorded. On a node with
  the display a scanout import is an ordinary import, since the display
  shows any frame (scanned out where it lies, or copied); on one without,
  it is refused and the program copies.
- A marker or a supervised job is a job of the session's render context
  that writes only its sequence number, so it completes after every
  earlier job of the context.
- Stopping a session turns its contexts' scheduling off through the GuC
  and ends their jobs; a context the GuC does not answer for has its GT
  reset. There is no isolation of a single context, so a stop the
  framework cannot wait out fails the device. A device the recovery
  failed is reported to the GPU framework as lost.

### 4.3 Workarounds and tunings

- The hardware's workaround and tuning register settings are data in each
  IP version's description: a register, the bits it changes, their value,
  and where it goes. Settings that apply only to pre-production steppings
  are left out.
- There are four places. GT settings are written at every start of the GT
  (on each engine of a class when the register belongs to the engine).
  Engine settings are written on each engine of their classes, and
  render-reset-domain settings on the first render or compute engine only;
  both are also in the engine's register list, so the GuC saves and
  restores them around the engine's reset (replicated registers with the
  steering target the GuC reads them through). Context settings are
  written into each class's default context, so every context starts with
  them.
- A setting of a register that is not masked keeps the register's other
  bits: the driver reads the register, through its steering target when it
  is replicated, and writes every instance. For a context setting the
  driver reads the value once, before any context of the class has run.
- Each engine's idle delay is kept below its power context's wait, and the
  bit that would stop it switching contexts until a preemption is cleared,
  once the GT's clock is known.

---

## 5. Memory and image layouts

- Objects the kernel and the GuC share with the CPU use a cached, coherent
  page attribute, so no cache flush is needed between them.
- Vulkan memory types offer cached coherent and write-combined memory;
  scanout images use the display's attribute.
- Compressed page attributes are never used, by the kernel or by programs, so
  the compression metadata of a page is never read and need not be cleared.
- The firmware's framebuffer and the global GTT range its display reads
  through are kept while the driver starts, so the firmware's picture stays
  until the desktop's first frame.
- Images shared between processes or scanned out are linear rows or Intel's
  Tile4 layout (`GPU_IMAGE_INTEL_TILE_4`); `GPU_IMAGE_LAYOUTS` names what the
  device offers. The node names Tile4 for 32-bit RGB images it shares and
  its display scans out (scanout only while the plane is flipped
  natively), Tile4 first, then linear rows. The executor still draws and
  samples colour images in linear rows only, so a question that names
  drawing or sampling, as a swapchain's does, gets linear rows alone, the
  answer of a device without layouts; a swapchain keeps linear rows until
  the executor draws colour images in Tile4. NV12 is linear rows, and an
  NV12 export that names no layout is refused until the video decoder
  describes its pictures.
- Inside the Vulkan executor a colour image is linear rows whatever tiling
  the program asks for, as with i915: shaders read storage images as
  buffers of texels and the executor's CPU paths copy texels by row. Its
  mip levels are aligned to 128 bytes across and 4 rows down, as Xe2 wants
  for a linear surface. Depth and stencil planes are in Tile4, which Xe2
  requires for them, without a mip tail.
- Xe2 multisamples only Tile64 surfaces, so a multisampled image (2D, one
  level and one layer, two or four samples) is in Tile64: whole 64 KiB
  tiles, starting on a 64 KiB boundary. A colour image's tiles hold every
  sample of the pixels they cover; a depth or stencil image interleaves
  its samples (two side by side, four in a square) in a plane of one
  sample that is that much larger.
- Nothing reads or writes a sample on the CPU: Tile64's arrangement of
  the samples within a tile is the hardware's, and the sampler's
  multisample fetch knows it. A multisampled colour image is filled on
  every sample by one rectangle, copied sample by sample (a rectangle
  that fetches one sample and writes only that sample), and resolved
  (vkCmdResolveImage and a subpass's resolve attachments) by a rectangle
  that averages the samples, or copies sample 0 of an integer format. A
  multisampled depth or stencil plane is filled and copied as the larger
  plane of one sample it is, in windows of whole tiles no wider or taller
  than a surface state names, and resolved by fetching sample 0.
- A sampled surface whose format lacks some channels selects 0 for a
  missing red, green or blue and 1 for a missing alpha, as Xe2 requires;
  a render target keeps its own channels.
- The executor's own state, batches and kernels live in three objects of
  each session below 4 GiB, made at the session's first GPU operation:
  slots of surface and dynamic state (one per operation of a batch),
  instruction windows, and the batch itself.

---

## 6. Shader compiler

The Xe2 backend (`src/drivers/gpu/xe/compiler/`) lowers the shared scalar
IR, one instruction at a time, to Xe2 EU code.

- **SIMD16, one value to a register.** A thread runs sixteen channels and a
  register holds 64 bytes, so a 32-bit IR value of every channel is one
  register from its definition to its last use, widened over the loops that
  read it again. A shader whose values do not fit the registers at once is
  refused; nothing is moved to scratch memory.
- **Memory through the load/store cache.** Storage buffers, and uniform
  blocks too large for the push data or read at a run-time offset, are read
  and written by a 64-bit flat address per channel, built from the address
  the push data carries plus the channel's offset; shared memory by a 32-bit
  offset per channel. Fences are LSC fence messages; a workgroup barrier is
  the message gateway's barrier.
- **The push data is the shader's to read.** A compute dispatch writes no
  register but the thread header. The thread loads its push data (the push
  constants, then the uniform blocks' ranges and the buffers' addresses) from
  the start of the dispatch's indirect data, whose address the header gives,
  and, when it reads a local invocation ID, its own four registers of IDs
  after that data, at its number in the group times 256 bytes. The executor
  writes both; the compiled binary says how many registers each takes.
- **No integer divide.** Xe2's math unit divides no integers, so a division
  or remainder is a float reciprocal estimate corrected in integer
  arithmetic.
- **Vertex and fragment threads are SIMD16 too, and their push data is
  pushed.** Unlike a compute thread, the draw's push data arrives in
  registers, from the register the binary names (`dispatch_grf_start`): after
  the URB handles for a vertex thread, after the barycentrics and whatever
  else the kernel asked for (linear barycentrics, source depth and w,
  coverage mask) for a fragment thread. A vertex attribute follows as four
  registers; a fragment input's setup data follows at five components to a
  register. The binary lists the inputs, varyings and sampled images in the
  order the kernel numbers them, and what the draw must declare (discard,
  dual source, depth and sample mask written, point size).
- **A multisampled image is read one sample at a time.** A fetch of a
  sample (`texelFetch` of a `sampler2DMS`) is the sampler's multisample
  fetch, whose parameters (the sample, the four words of a control surface,
  which are zero because no surface is compressed, and the coordinate) are
  16-bit values, each parameter's sixteen packed into a register of its
  own.
- **Outputs are messages.** A vertex thread writes its VUE (header with the
  1x1 shading rate, position, varyings) to the URB with LSC stores, two
  slots at a time; a vertex shader with too many attributes and varyings to
  stage its VUE writes each stored component directly. A fragment thread
  writes each colour location with its own render-target write, binding
  table entry 0 for location 0 and 16 + n for location n; texture n is entry
  1 + n and sampler n. Derivatives gather the quad's pixels with integer
  moves first, since Xe2 keeps a float channel's bytes where its source has
  them.

---

## 7. Related documents

- [Kernel, HAL and driver boundaries](kernel-and-hal.md)
- [Graphics and Wayland architecture](graphics-and-wayland.md)
- [Session management](session-management.md)
- [GPU device interface](../specs/gpu-interface.md)
- [GPU submission and synchronization](../specs/gpu-submission-and-sync.md)
- [GPU memory and sharing](../specs/gpu-memory-and-sharing.md)
