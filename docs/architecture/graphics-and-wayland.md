# Graphics and Wayland Architecture

Status: current

This document describes zedBSD's graphical execution model, the custom GPU
buffer sharing mechanism that replaces Linux `dma-buf`, the Vulkan Window System
Integration (WSI), and the operation of the `/usr/bin/wayland` compositor.

---

## 1. The Design Rationale: Why Not Linux `dma-buf` and `DRI`?

Modern Unix graphics stacks have accumulated decades of architectural baggage.
zedBSD consciously departs from Linux's `dma-buf` and DRI/DRM/KMS infrastructure
in favor of a streamlined, capability-oriented model built around native Vulkan.

### 1.1 The Shift to Unified Memory and the Critique of `dma-buf`

The computing industry has decisively shifted toward Unified Memory Architecture
(UMA), prevalent in modern ARM64 SoCs, Apple Silicon, and contemporary x86 APUs
where the CPU and GPU share physical RAM. In this architectural reality, Linux's
`dma-buf` framework is excessively heavy and over-abstracted:

- **Over-Engineering**:
  The elaborate machinery of dynamic buffer attachments, exporter/importer
  treaties, and complex scatter-gather synchronization in `dma-buf` adds
  substantial kernel complexity with negligible practical benefit.
- **Narrow Real-World Utility**:
  Even on discrete GPU hardware, cross-subsystem buffer sharing in practice
  is almost exclusively used for video hardware encode/decode on VRAM and handing
  frames to the display compositor.
- **Explicit Driver Copy Control**:
  When transfers between discrete GPU VRAM pools are genuinely required, the GPU
  driver framework can explicitly orchestrate the copy, rather than requiring a
  convoluted global kernel subsystem.
- **Simplicity via Standard POSIX Primitives**:
  zedBSD replaces `dma-buf` with a lightweight kernel capability handle model
  transmitted across standard POSIX UNIX domain sockets via `SCM_RIGHTS`.
- **Operating System Portability**:
  Removing the deep dependency on Linux-specific `dma-buf` semantics ensures
  that GPU drivers and graphics components remain decoupled, modular, and far
  easier to port across operating systems.

### 1.2 Legacy Bloat, Licensing Hurdles, and Moving Past DRI/DRM/KMS

The Direct Rendering Infrastructure (DRI), Direct Rendering Manager (DRM), and
Kernel Mode Setting (KMS) subsystems on Linux suffer from acute architectural debt:

- **Historical Accretion**:
  DRI/DRM/KMS has become bloated in its effort to preserve backwards compatibility
  and abstract every historical graphics card design pattern—most of which have
  no relevance to modern computer architecture.
- **GPL Licensing Friction**:
  Linux DRM code is predominantly licensed under the GNU General Public License
  (GPL). Historically, other operating systems (such as the BSD family) have
  struggled with immense engineering overhead and legal friction trying to maintain
  out-of-tree compatibility shims for Linux DRM.
- **Direct Vulkan as the OS Graphics API**:
  Rather than perpetuating the DRM/KMS model, zedBSD replaces KMS with the
  modern paradigms of **Vulkan Display** (`VK_KHR_display` and direct scanout)
  and adopts **Vulkan directly as the native OS graphics API**. The kernel provides
  a concise, bounded device interface through `/dev/gpu0`, delegating hardware
  scheduling, command execution, and display management directly to Vulkan-oriented
  primitives.
- **Vulkan Video for Hardware Video Acceleration**:
  Similarly, instead of adopting legacy, fragmented video acceleration APIs
  such as VA-API (libva) or VDPAU, zedBSD adopts **Vulkan Video as the native
  OS API for GPU-accelerated video decoding and playback** (Khronos extensions
  `VK_KHR_video_queue`, `VK_KHR_video_decode_queue`, and `VK_KHR_video_decode_h264`).
  This unifies 3D rendering, display presentation, and video acceleration under
  a single, coherent API. Decoded video frames reside directly in GPU memory
  as native Vulkan images, ready to be sampled or composited without intermediate
  driver backends, format shims, or unnecessary memory copies.

---

## 2. Kernel Capability Handle Architecture

GPU memory sharing between processes (e.g., from an application client to the
compositor, or from the compositor to a display controller) is implemented
through kernel capability file descriptors.

```
+--------------------------------------------------------------------------+
| Client Application (Vulkan WSI)                                          |
|   1. Allocates GPU VkDeviceMemory and VkImage                            |
|   2. Calls ioctl(gpu_fd, GPU_RESOURCE_EXPORT, &export_args)              |
|      -> Kernel returns capability file descriptor: handle_fd             |
+--------------------------------------------------------------------------+
                                    |
                                    | SCM_RIGHTS (UNIX Domain Socket)
                                    | kl_gpu_buffer_v1.create_buffer(handle_fd)
                                    v
+--------------------------------------------------------------------------+
| Compositor (/usr/bin/wayland)                                                |
|   1. Receives handle_fd from client message                              |
|   2. Calls ioctl(compositor_gpu_fd, GPU_RESOURCE_IMPORT, &import_args)   |
|      -> Reconstructs local GPU resource / VkImage without data copying   |
|   3. Renders into composite scene or programs scanout plane              |
+--------------------------------------------------------------------------+
```

### 2.1 Exporting Resources (`GPU_RESOURCE_EXPORT`)

A process holding an allocation creates a capability file descriptor using
the `GPU_RESOURCE_EXPORT` request on its open GPU node:
- **Immutable Descriptor**:
  The exporter fills in the linear image dimensions: `width`, `height`,
  `format` (`GPU_PIXEL_BGRA8888` or `GPU_PIXEL_RGBA8888`), `stride`, `offset`,
  `allocation_bytes`, Vulkan `memory_type`, and `usage` flags.
- **Kernel Capability Object**:
  The kernel validates the geometry against the underlying memory blob, pins
  the memory allocation, assigns the exporting device's unique `device_id`, and
  returns a new file descriptor (`handle_fd`).
- **Inheritance Flags**:
  The caller can specify `GPU_HANDLE_CLOEXEC` and `GPU_HANDLE_CLOFORK`.

### 2.2 IPC Transmission via `SCM_RIGHTS`

Because the capability is an ordinary file descriptor backed by a kernel
object, the client transmits it across the Wayland UNIX domain socket using
standard POSIX `SCM_RIGHTS` ancillary control messages. The receiving
compositor receives a distinct descriptor number referencing the same
underlying capability object.

### 2.3 Importing Resources (`GPU_RESOURCE_IMPORT`)

The importing process calls `GPU_RESOURCE_IMPORT`:
- The kernel validates that the capability object matches the target GPU node
  (cross-device imports are rejected with `EXDEV`, unless `GPU_IMPORT_SCANOUT`
  is explicitly supported by a display node).
- The kernel returns the immutable image description to the importer and creates
  a new, local GPU resource handle.
- The underlying physical memory remains valid and pinned as long as either
  the capability descriptor or an imported resource handle exists.
- A refusal for want of memory (`ENOMEM`, `ENOBUFS`: the kernel's records of
  the import; `ENOSPC`: the importer's GPU address space or page tables) is the
  importer's own shortage and may pass.  libvulkan reports it as
  `VK_ERROR_OUT_OF_HOST_MEMORY` or `VK_ERROR_OUT_OF_DEVICE_MEMORY`; any other
  refusal (not an image capability, another device's, an unreadable layout) as
  `VK_ERROR_INVALID_EXTERNAL_HANDLE`.  The kernel logs each refusal with the
  step that refused it and its errno (rate limited).

---

### 2.4 The GPU Memory of a Process

The resident size of a process does not have its GPU buffers: a buffer is memory
of the driver, mapped or not, and a mapping of it is a device mapping, which the
counts of the address space leave out. The GPU framework counts it apart, per
open of the node and for the process that opened it.
`KERN_SYSTEM_GET_PROCESS_MEMORY` adds the opens up.

- The driver counts what each open holds into an account the framework gives it
  right after the open (`memory_account` in `struct drv_gpu_ops`): the objects
  it made, its page tables and its command buffers, as system memory or as the
  GPU's own. The framework cannot count these itself, because a driver makes
  objects no resource of the framework stands for.
- The framework counts imports. A shared buffer is in the count of the process
  that made it, and in `gpu_imported` of each that opened it, so the sum over
  all processes has it once. A compositor's `gpu_imported` is its clients'
  windows.
- A driver without `memory_account` makes the memory of the processes that use
  it not known, which is shown as such and not as zero.

---

## 3. The `kl_gpu_buffer_v1` Wayland Protocol

Instead of `zwp_linux_dmabuf_v1`, zedBSD defines the native `kl_gpu_buffer_v1`
global interface in the compositor.

### Revisions & Capabilities

| Revision | Features |
| :---: | :--- |
| **v1** | Basic GPU buffer construction: passes the exported `handle_fd`, width, height, stride, and pixel format. Commits are assumed completed upon submission. |
| **v2** | **Acquire Fences**: Introduces asynchronous presentation. The client can attach a synchronization fence (`set_acquire_fence`) so the compositor waits for GPU rendering completion before sampling. |
| **v3** | **Premultiplied Alpha**: Adds `set_alpha` support (`KL_GPU_BUFFER_V1_ALPHA_PREMULTIPLIED` vs opaque) enabling translucent window compositing. |
| **v4** | **Overlay Capabilities**: Adds the first event, `overlay_caps(formats, flags, max_src_width, max_src_height, max_dst_width, max_dst_height)`: what the overlay plane of the compositor's output can show (`GPU_DISPLAY_FORMAT_*` bits, `KL_GPU_BUFFER_V1_OVERLAY_BELOW` when it can be stacked below the desktop, the largest source and destination). Sent at the binding and whenever it changes; all zeros means no overlay. |

### Protocol Flow

1. **Registry Binding**:
   The client binds to `kl_gpu_buffer_v1` during display setup. A client bound
   at revision 4 is told the overlay's capabilities right away (all zeros until
   the compositor knows its output) and again when they change; a client bound
   at an earlier revision is told nothing and must treat the overlay as absent.
2. **Buffer Creation**:
   The client invokes `kl_gpu_buffer_v1_create_buffer(factory, handle_fd, &metadata)`.
   The marshaller passes `handle_fd` as ancillary data. The compositor adopts
   the image and instantiates a `struct wl_buffer`.
   A buffer whose description or fd cannot be imported is the client's error:
   the compositor ends the client with a protocol error (a forged buffer must
   not be drawn).  A buffer that could not be imported only for want of the
   compositor's own memory (`VK_ERROR_OUT_OF_HOST_MEMORY`,
   `VK_ERROR_OUT_OF_DEVICE_MEMORY`) is not the client's error: the wl_buffer
   is kept without an image (`KWL IMPORT_ERROR ... kept=1`) and the client
   goes on.
3. **Commit & Damage**:
   The client attaches the buffer to a `wl_surface`, posts damage regions, and
   calls `wl_surface_commit()`.  A commit of a buffer without an image is
   taken as a commit without attach: the surface keeps its earlier content,
   the buffer is released at once, and the acquire fences that came for it are
   not waited for.
   While a commit's acquire fence is not done, the surface's earlier image is
   shown.  What goes with the commit waits with it: the positions of its
   sub-surfaces and the commits its synchronized sub-surfaces cached are taken
   in the pass that takes the image (`kwl_subsurface_adopted`,
   `kwl_subsurface_waits` in `userland/desktop/wayland/subsurface.c`), so a
   picture under a hole of the window never moves before the hole does.  The
   source and the size (`wp_viewport`, the buffer scale) a sub-surface's commit
   set go with its buffer in the same way (`viewport.c`).

---

## 4. Vulkan Window System Integration (WSI)

zedBSD's Vulkan implementation integrates natively with Wayland through
[`userland/desktop/libvulkan/wsi-wayland.c`](../../userland/desktop/libvulkan/wsi-wayland.c):

1. **Swapchain Creation (`vkCreateSwapchainKHR`)**:
   - Queries `kl_gpu_buffer_v1` capabilities from the compositor registry.
   - Allocates `VkImage` instances backed by device-local, shareable blobs
     (`GPU_BLOB_SHAREABLE`).
   - For each swapchain image, calls `GPU_RESOURCE_EXPORT` to generate a
     capability file descriptor.
   - Instantiates a `wl_buffer` for each swapchain image via
     `kl_gpu_buffer_v1_create_buffer()`.
2. **Presentation (`vkQueuePresentKHR`)**:
   - Acquires the rendering completion fence.
   - If `kl_gpu_buffer_v1` revision 2+ is available, passes the acquire fence
     descriptor to the compositor via `kl_gpu_buffer_v1_set_acquire_fence()`.
   - Attaches the swapchain buffer and commits the surface.
   - The commit is sent by the swapchain's own thread, after the frame before
     it was shown, so `vkQueuePresentKHR` returns earlier.  A program that
     moves a sub-surface with its frame (a video under a hole) waits for the
     present fence (`VK_EXT_swapchain_maintenance1`) of the present before,
     tells the sub-surface its place, and presents: told earlier, the place
     would go with the earlier frame (the browser's `shell/video.c`).
3. **Hardware Video Acceleration via Vulkan Video**:
   - Hardware decode (e.g. H.264 playback) submits bitstreams directly to the
     GPU's video decode queue (`VK_QUEUE_VIDEO_DECODE_BIT_KHR`).
   - The decoded output is written directly into a device `VkImage`.
   - Because video output images and 3D rendering surfaces share the same
     unified Vulkan memory model, decoded frames can be sampled by composition
     shaders or presented via swapchains with zero copying and without
     requiring external video driver frameworks such as VA-API.
4. **Game Mode and Direct Scanout**:
   - When a 3D application or game requests fullscreen mode without translucent
     desktop overlays, `/usr/bin/wayland` engages **direct scanout**.
   - Instead of blitting or compositing the client's swapchain image into the
     desktop scene, the compositor assigns the client's imported `VkImage`
     buffer handle directly to the primary hardware display scanout plane.
   - Page flips occur at the display controller level via `GPU_DISPLAY_PRESENT`
     synchronized with hardware VBLANK, achieving bare-metal performance,
     ultra-low latency, and Variable Refresh Rate (VRR) support.
   - The other displays are drawn by the composed frames. While another display
     (a screen or a network display) mirrors the desktop or extends it, a
     fullscreen game or video is therefore composed, and every display keeps
     its picture. Direct scanout starts once the output is the only display
     shown. A display connected during direct scanout lights when it ends.
   - The display's scale (125 %, 200 %) does not prevent it. The window fills
     the logical screen, and its image has the display's own pixels: a program
     draws at the display mode's size and gives the logical size as its
     viewport's destination (`wp_viewporter`), or sets the buffer scale. An
     image of any other size, or one shown in part (a viewport source), is
     composed.
   - A fullscreen game hides the cursor on its own display only.
5. **Video Overlays (Underlay)**:
   - A decoded NV12 picture can be shown by a hardware overlay plane instead of
     being composed: the compositor punches a transparent hole (premultiplied
     alpha 0) into its frame and asks, through the backend's overlay calls
     (`kl_backend_gpu_overlay_*`, `overlay-zedbsd.c`), `libvulkan`'s zedBSD display
     extension to put the picture on the overlay, below the desktop (`belowPrimary`) or over
     it; `libvulkan` commits the frame and the picture together with
     `GPU_DISPLAY_COMMIT` (see [the display specification](../specs/gpu-display.md#9-planes-and-commits)).
   - A composed video in its window draws the plane's physical rectangle and
     even source rectangle, and the NV12 shaders read chroma sited on the left
     of each luma pair, so that switching between the plane and composing does
     not move the picture (only the scaling filters differ). A window in an
     animation, and a head drawn at its own scale, keep their own places. The
     chroma sample's place comes from the NV12 vertex shader and a push
     constant, since not every native compiler takes a texture size query. A
     driver that refuses the NV12 pipeline leaves only NV12 pictures uncomposed;
     the desktop starts all the same.
   - An image drawn opaque (XRGB, or a GPU buffer declared opaque) writes
     alpha 1 whatever its fourth byte holds, so that drawing it over the hole
     closes it: the glass look's shader takes the shape's opaque flag, and the
     plain quad samples through a second view whose alpha reads as one (made
     the first time it is needed, with its own descriptor sets, and let go
     with the image). The punch itself keeps the window's own view, as it
     writes the window's alpha. It writes only the pixels that the window's
     rounded box covers wholly: outside a rounded corner, and on its
     antialiased rim, what was composed there stays, so a video that reaches
     the window's corner on the plane is cut to the rounding (a sheet's top
     corners and a whole window's are square).
   - A scheduled state goes with the first primary present asked for after it,
     whose hole it matches. While such a state is not presented, a commit of the
     picture alone at the same place (source, destination and side of the
     primary) puts its picture into the state instead, and the frame carries the
     newest picture; elsewhere, or over a hide, it waits (`VK_NOT_READY`). The
     primary commit that takes a state waits for the record before first, so a
     picture that comes meanwhile is the one shown. The compositor itself holds
     a new picture back while a frame carrying the state is not presented
     yet, where a commit would pass ahead of it. It holds one back too while
     the windows the last frame told may still answer: until that frame is
     shown, and then for the frame pacing's wait, half a refresh at the most.
     The output takes one record a refresh, so a picture committed alone just
     before a window's image would take the blank of that window's frame; held,
     it goes with the frame, and it goes alone when no window answers in time.
     A picture swapped out of a
     state never shows: `libvulkan` counts them and, at most every five
     seconds, writes `WSI OVERLAY swapped=N taken=N ms=N` (the states primary
     commits took in the same time), and `KWL PERF overlay` counts the passes
     the compositor held a picture back (`held=`). A state the output
     refuses lets that frame be shown alone only where the plane already shows
     the state's place; otherwise the frame is not shown, the screen keeps the
     earlier one, the refusal is reported once, and the compositor composes
     the video and draws the dropped frame again.
   - The compositor's main thread does not wait for the output: a commit of the
     picture alone (unless a waiting state takes its picture) and the question
     whether a buffer is still read answer "not ready" and "in use" while a
     present or a commit is in flight or the last record is not on the screen
     yet, and a timer asks again (`KWL PERF overlay` counts them). A record that has not reached the screen 250 ms
     after it was made is waited for no longer this way: the next commit goes
     to the kernel, which waits for the latch and judges it (an error composes
     the video). The third such commit in a row, with no record found on the
     screen in between, is refused (`VK_ERROR_OUT_OF_DATE_KHR`), so an output
     that keeps falling behind composes the video rather than showing a few
     pictures a second. While only the overlay's state is busy the in-use question
     answers by the buffer's holds, so a free buffer is never reported in use
     for as long as presents go on.
   - A client offers its video for the overlay (and cuts the hole for it) only
     while `kl_gpu_buffer_v1.overlay_caps` tells it an NV12 overlay. The
     compositor tells nothing (all zeros) while its output has no NV12 overlay
     or cannot use it (no output, turned, closed). It tells the output's
     capability alone: a video that is composed for now is told no change.
     Chromium (`0005`) follows it, so on outputs without an overlay (RTX,
     RDNA, QEMU) it composes its video itself as before.
   - Which way the video is shown is one state machine
     (`wayland/overlay-state.c`, free of Vulkan and Wayland types):
     `unavailable` (the output or the session cannot use the overlay),
     `composed`, `settling`, `entering`, `plane` and `backoff`. The output
     also cannot use it while a move of the output or a resolution's trial is
     not proven yet: those are proven by composed frames. Only
     `entering` and `plane` cut the hole. `overlay.c` gathers each pass's
     facts and does what a transition asks; every transition and change of
     reason is a `KWL OVERLAY ... state=<from>-><to> why=<why>` log line
     (at most ten a second). Every ten seconds with a video, one `KWL OVERLAY
     sum` line gives how long it covered (longer while nothing was drawn), the
     state and reason now, the share of the time on the plane, the ways into
     `entering`, the refusals and how often each reason came.
   - A video is composed while a mirrored display (another screen or a network
     display) copies the desktop, since the plane is not in the copy, and while
     the video or its window reaches another output of the extended desktop,
     which draws its own picture of the window.
   - What of the compositor's own UI keeps a video composed depends on the
     side of the desktop the video is on. Whole-screen things keep it composed
     on either side: the lock screen, App Home and the glass look's other
     gestures (Wiseview, a corner's hint, the on-screen keyboard, a
     notification's popup), the switcher and window animations, the power,
     Bluetooth pairing and admin dialogs, and a picture of the desktop being
     taken. The rest (the shell's menus, the system indicator's popup,
     Cloud Storage's popup, the screen recording's panel, the arrangement
     menu, an application's previews, a titlebar field's suggestions, the input method's candidates,
     clients' popups, and what the frames draw at the pointer: a drag's icon
     or badge with the drop's mark, and the cursor while no cursor plane shows
     it) give their place (`kwl_*_box`): on a plane above
     the desktop any that overlaps the video keeps it composed, while a video
     below the desktop shows through the hole and they blend over it as over
     the composed video. The exception below the desktop is glass that reads
     the desktop under itself (`draw_backdrop` in `shell.c`: the arrangement
     menu, and the on-screen keyboard of `--keyboard-blur`, which keeps every
     video composed anyway): it would sample the hole, so it keeps the video
     composed when it comes within the blur's reach of it
     (`kwl_backdrop_reach`). The glass of a window that asked for a blur
     (`set_blur`), or centred in the docked space, reads the scene too, but
     only the windows below it: a video takes the plane from the window on top
     alone, so that glass never reads the hole. All other glass samples the
     blurred wallpaper.
     **A new piece of UI must be given to `overlay.c`**: a box function in
     the list of `overlay_ui_blocked`, or a whole-screen check in
     `overlay_global_blocked` (or `kwl_glass_overlay`), and, if its glass
     samples the scene (`draw_backdrop`), `overlay_glass_blocked`. UI left out
     is hidden under a video on a plane above it, or shows the hole as black.
   - Of several videos the one with the largest visible area times pictures
     per second is offered; another takes over after being at least 1.5 times
     larger for a second. A video enters the plane only after three pictures
     and 100 ms with the same size, format, memory layout, output and position
     (a move starts the count again); a video already on the plane or being put
     there is followed where it moves. One that left the plane three times
     within ten seconds is waited for a second instead.
   - A refused video is tried again after 1 s, the wait doubling up to 32 s
     while refusals go on; the wait is dropped when the size, format, layout
     or output changes, or after ten seconds on the plane. At the longest
     wait the output's capability is asked again. A frame refused by the
     output is drawn again composed.
   - Before a window is shown straight (the game mode) or the machine
     suspends, the video is composed and the plane hidden
     (`kwl_overlay_quiesce`): the compositor goes on once the frame that hid
     it is on screen, or after a second, when the plane counts as off so that
     the next such use does not wait for the same hiding again. A wait not
     asked about for a second is forgotten. Blanking the screen waits for
     nothing: the black frame carries the hiding.
   - The kernel driver decides whether its planes carry it: a picture the planes
     cannot take is refused (`EINVAL`, `ENOSPC`) and the compositor composes it
     itself. The VisionFive 2's DC8200 and, on display 13, the i915 resident
     output offer an overlay; on i915 a picture below the desktop is scanned out
     by the lowest universal plane (its two NV12 halves on planes 1 and 4) with
     the desktop moved above it with premultiplied alpha, since Intel's planes
     stack by their number.
   - When the driver takes a picture off by itself (a window's end, an output
     that went), `GPU_DISPLAY_EVENTS` reports `GPU_DISPLAY_EVENT_OVERLAY_LOST`
     and wakes `POLLPRI` without a topology change, so the lease holder can
     compose what the overlay showed without re-reading its outputs.
     `libvulkan` reads it in two ways: the next overlay schedule or commit
     reports it once with `VK_SUBOPTIMAL_KHR` (the state is taken; this is
     not the refusal's `VK_ERROR_OUT_OF_DATE_KHR`), and a fence registered
     for the zedBSD device event `VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD`
     (an open of the node of its own, which `poll`s for `POLLPRI`) is
     signaled. The compositor's hotplug thread waits for that fence beside the
     hotplug fence, so a compositor that draws nothing (a paused video) is
     woken: it drops the overlay's state without counting it against the
     video, draws the whole output with the shown buffer composed, and puts
     the video on the overlay again once it is stable.

### Pictures turned by their container

An MP4's track header can say that the stored picture is shown turned by 90,
180 or 270 degrees (a phone held upright records this way). mediafile reads it
as `media_track.turn`, quarter turns clockwise; any other matrix is not turned.
libmedia's pictures carry it: their size and sample aspect are the shown ones,
and `media_frame_scale` writes the turned picture, so a program that asks for
pixels does nothing. A program that draws the samples itself turns them with
its coordinates: Video Player gives its quad's corners the places of
`media_frame_corners`, and the browser's shader reads the planes down their
columns. A turned video in the browser is drawn into the window, never in a
video layer below it, since neither the compositor nor a hardware plane turns
the samples.

### Software video decoding that falls behind

Where no GPU decodes a video, `libmedia` decodes it on the CPU. Pictures that
later pictures are predicted from (reference pictures) are always decoded and
deblocked according to the standard, so prediction errors never accumulate
across pictures until the next key frame. When decoding falls behind the clock,
work is shed only on pictures that nothing predicts from, and on presentation:

- **Non-reference deblocking**: after pictures accumulate lateness, the
  deblocking filter moves from exact to fast, leaving reference pictures
  filtered as the standard specifies and skipping deblocking only on
  non-reference pictures. Skipping deblocking on every picture (`OFF`) is never
  chosen automatically and exists only for comparisons.
- **Non-reference decode skipping**: without waiting for the deblocking step,
  whenever decoded pictures are coming out late (or nearly so), an H.264 avcC
  packet whose picture nothing predicts from (`nal_ref_idc` zero) is passed
  over without decoding, up to the decoder's observed reorder depth plus a
  small margin (capped at 0.3 seconds ahead of the clock).
- **Late picture presentation**: every reference picture is still decoded. A
  CPU-decoded picture that arrives up to 0.3 seconds late is shown whenever no
  other picture waits in the ring; of even later pictures, about ten a second
  are shown so the video keeps moving.

When pictures come in time for a calm period (starting at 10 seconds and
doubling up to 160 seconds on relapse within 30 seconds of stepping back), the
deblocking filter returns to exact; decode skipping stops as soon as pictures
stop arriving late. Skipped and dropped pictures are counted in `dropped`,
which the page's player may read to choose a lower quality; the engine never
switches stream quality on its own.

---

## 5. Software Rendering Fallback (`wl_shm`)

For non-GPU clients or software rendering (e.g. cairo-image, traditional software
clients), zedBSD implements the standard Wayland `wl_shm` interface:

- **Anonymous Shared Memory**:
  Because zedBSD does not implement Linux's `memfd_create()`, clients call
  `shm_open()` with a unique name, immediately call `shm_unlink()` to detach
  the name from the VFS namespace, call `ftruncate()`, and pass the resulting
  anonymous file descriptor over the Wayland socket via `SCM_RIGHTS`.
- **Zero-Leaked Inodes**:
  Since `shm_unlink` is called before transmission, abnormal client crashes
  never leave orphaned shared memory files in `/tmp` or `/run`.
- **The compositor maps a pool and checks it**:
  The compositor takes only a readable regular file as a pool and maps it
  read-only (on Linux not one of huge pages, in whose middle the pages of
  zeros below cannot be put).  Before each copy it looks at the size of the file, and while a row
  is copied a fault of the row's pages (`SIGBUS`, or `SIGSEGV` with
  `SEGV_MAPERR`) is answered once by putting shared pages of zeros, held from
  the start, in the place of all of them.  Either way the rows are not shown: it
  is a protocol error of that client alone.  A buffer wider than the device's
  largest image is not shown either.

---

## 6. The `/usr/bin/wayland` Compositor

`/usr/bin/wayland` is the unified, fullscreen Wayland display server and window
manager for zedBSD. It operates in multiple execution modes governed by its
command-line role resolver.

### 6.1 Execution Roles

The role is resolved once during startup by `userland/desktop/wayland/role.c`:

1. **Normal Desktop Session (`KWL_ROLE_NORMAL`)**:
   - Invoked as default or with `--session`.
   - Manages the full desktop UI: dock bar, window management, application menus,
     virtual keyboard, and status popups.
   - Accepts multiple Wayland client connections on `/run/user/<uid>/wayland-0`.
2. **Greeter Mode (`KWL_ROLE_GREETER`)**:
   - Invoked with `--greeter --auth-fd=<fd>`.
   - Runs as the unprivileged `_greeter` system user under `sessiond`.
   - Displays the graphical login screen (user selection, password prompt).
   - Does not expose an open client socket. Communicates user authentication
     events directly to `sessiond` over `--auth-fd`.
3. **Testing Mode (`KWL_ROLE_TESTING`)**:
   - Invoked with `--testing [--timeout=<sec>] [--max-frames=<n>]`.
   - Used for continuous integration, regression testing, and smoke verification.
   - Automatically shuts down when the frame limit or deadline expires.

### 6.2 Command-Line Options

| Option | Argument | Description |
| --- | --- | --- |
| `--socket=` | `<path>` | Absolute path to the Wayland listening UNIX socket (default: `$XDG_RUNTIME_DIR/wayland-0`). |
| `--width=` | `<pixels>` | Explicit output display width (e.g. for emulator or fixed display mode). |
| `--height=` | `<pixels>` | Explicit output display height. |
| `--rotate=` | `0\|90\|180\|270` | Screen orientation rotation angle in degrees. |
| `--greeter` | *None* | Selects the login greeter role. |
| `--auth-fd=` | `<fd>` | IPC descriptor connecting the greeter to `sessiond`. |
| `--control-fd=` | `<fd>` | Descriptor to notify `sessiond` when the user session is `READY`. |
| `--lock-idle=` | `<seconds>` | Screen lock idle timeout (0 to disable). |
| `--glass` | *None* | Holds the glass look against the user's setting. Beside `--session` it only names the default, and the setting decides. |
| `--simple` | *None* | Holds the solid look (the glass look without blur and see-through windows and panels) against the user's setting. |
| `--plain` | *None* | The plain look, which has no title bars either; for development. |
| `--single` | *None* | Shows one window at a time, always maximized; not with `--plain`. |
| `--keyboard-blur` | *None* | Enables dynamic scene background blur under the on-screen keyboard. |
| `--no-layer-cache`| *None* | Disables intermediate layer surface caching (forces full redraw). |
| `--log-frames` | *None* | Logs per-frame presentation latency and timing to the console/log. |

### 6.3 Internal Threading Architecture

`/usr/bin/wayland` employs dedicated worker threads to guarantee fluid rendering
regardless of client IPC load:

- **Main Event Loop**:
  Dispatches client Wayland socket protocol messages, surface damage tracking,
  and seat input events (`input-thread.c`).
- **Render Thread (`render-thread.c`)**:
  Compiles draw lists, executes Vulkan GPU rendering pipelines, and manages
  composition layers.
- **Display Thread (`display-thread.c`)**:
  Interacts with `/dev/gpu0` display presentation ioctls, synchronizing scene
  flips with hardware vertical blanking intervals (VSync).
- **Cursor Thread (`cursor-thread.c`)**:
  Independent cursor positioning thread allowing low-latency mouse and stylus
  movement even under heavy GPU composition loads.
  It shows the cursor on the display's cursor plane, apart from the frames.
  The frames draw the cursor instead whenever a picture is a copy of them:
  while the screen is recorded, and while a display (another screen or a
  network display) mirrors the desktop. The same holds for the cursor the
  bridge between two GPUs lays. An extended desktop keeps the plane.

### 6.4 The scene under blurred glass

Glass that reads the scene under itself (a window that asked for a blur, and
the other callers of `draw_backdrop` in `shell.c`) samples one small image, an
eighth of the output's size. Making it ends the output's pass, draws the scene
under the glass again, blurs it, and takes the pass up again, so `backdrop.c`
keeps the image while the scene under the glass stays the same.

- The compositor marks its display list (`draw-list.c`) before it ends the
  output's pass, and records the scene as if to draw it.
- A key is made of the operations recorded after the mark and their vertices,
  of the surfaces drawn (each surface's commits, place, size, buffer and
  sub-surfaces, mixed in by the caller) and of the generation and version of
  each host image the scene samples (the wallpaper, its blurred copy, the
  glyph atlases, the copies of `wl_shm` buffers).
- When the key equals the kept one, the list is taken back to the mark: the
  output's pass is not broken and the glass samples the kept image. A change
  of the window that asked for the blur does not change the key.
- The scene is drawn again when anything under the glass changes; after an
  image of the backdrop is destroyed, a frame fails to record or submit, or
  the output is made again (a lost GPU, a change of size or rotation); and
  always for a scene that copies, blits, clears or places a barrier, which
  the key cannot tell.
- There is one image: two pieces of such glass in one frame replace each
  other's, and both are drawn every frame.
- `KWL PERF backdrop drawn=N kept=N` counts both cases in each report.

A new input of a scene drawn under the glass that the recorded commands do
not show (contents changed in place in a buffer or an image the commands
name) must be mixed into the key.

### 6.5 Frame pacing

A window draws when its frame callback comes, and the compositor draws when the
window's image is ready.  Both have to be done before the next blank for the
window to show a new image at each one.

- The callbacks of a frame are sent when its present is done (its present fence
  is signaled), except at the early pace below.  Where the display scans the
  drawn image out itself, that is the blank the frame is shown at, so a window
  starts right after a blank.  Where the present copies the image, it is when
  the display has taken the flip: after the copy and after the blank of the
  frame before, and before the frame's own.
- After that the compositor waits for the windows it told.  When all have
  committed it draws at once; otherwise it draws at the last moment a frame
  still makes the next blank: the refresh interval less what a frame costs and
  a margin of 2 ms (`kwl_frame_pace_spare()` in `frame-pace.c`).
- While a frame given is not done yet, the next is not drawn
  (`kwl_compose_holds()` in `compose.c`).  The display takes one frame at a
  blank.  If each of two windows had a frame of its own in the same interval,
  the second frame would be shown a blank later, and both windows would be told
  only at every other blank from then on: 30 images a second each on a 60 Hz
  display, though the work of both fits in an interval.
- The cost is the time from the start of a frame's drawing to its completion.
  A dearer frame raises it at once, a cheaper one lowers it by an eighth of the
  difference.
- When the frames leave less than three tenths of the interval (5 ms at 60 Hz),
  when the output says no refresh, or when the device has no present fences to
  tell when a present is done, a frame may be drawn while the one before is under
  way, and the wait is half the frame's time (4 to 50 ms).  A frame held for so
  little would miss its blank as soon as anything took longer.
- Moving the pointer, an opening or closing of App Home or Wiseview and the
  compositor's own animations end the wait for the windows, but not the wait
  for the frame before.

So far a window and the compositor work one after the other, and when their times
together exceed an interval the window shows an image at every other blank.  Then
the pace becomes **early**: the callbacks of a frame are sent as soon as its
drawing was given to the render thread (`compose_tell_early()` in `compose.c`),
and the window draws its next image while the compositor draws this one.

```
ordinary  blank 0: callback -> window 10 ms -> compositor 9 ms -> misses blank 1, shown at blank 2
early     blank 0: callback and frame n drawn; meanwhile the window draws image n + 1
          blank 1: frame n shown; callback and frame n + 1 drawn
```

- It begins when three of the last eight frames with an answer came out a blank
  late, and the times of the window and the compositor (with a margin of 3 ms)
  do not fit.  It costs an interval of delay from a window's drawing to the
  screen, so it is not used while the times fit.
- It ends when fewer than three of the last 32 would be slow at the ordinary
  pace, and with the first commit that comes a second or more after the last
  answer.  The second rule is needed where a window's submission returns only
  when the GPU is done: its answer then always holds the wait for the
  compositor's work, and its own time cannot be told from that.
- No frame is drawn before the last one is shown, however little time is left:
  the windows, told earlier, would otherwise run ahead of the display.
- The callbacks are not sent as the drawing ends: the two would then still work
  one after the other.
- A window whose committed image is still being drawn is not told by the frames
  that do not show it.  Told, it would commit another image in place of the
  waiting one, and a window slow enough would never have one shown.
- Each callback is sent once: what was sent early leaves nothing in the frame's
  record for the moment it is shown.  Without present fences, and with no
  refresh, the pace is never early.

`KWL PERF pace` in the log counts the windows' images that came late: `queued`
by the order of the frames, `slow` by the time the window and the compositor
needed together.  `enter` counts how often the early pace began, and `early` the
images shown by frames drawn at it; `app_ms` of those may hold the wait for the
compositor's work.

---

## 7. Which GPU shows the desktop when there are several

`/dev/gpu0` is the first GPU device that registers, and `sessiond` waits for
`/dev/gpu0` and shows the graphical login on it. A machine with several GPUs
therefore needs one rule for which GPU's driver starts first, and the rule
follows the firmware's picture: the display the firmware lit (UEFI GOP) is the
one the desktop continues on.

- A driver that keeps the firmware's picture (the GPU that decodes the
  framebuffer address the loader handed over) takes it over and registers the
  GPU device. Other GPUs are left to the firmware.
- The `nvrtx` driver (NVIDIA RTX, Turing and later) refuses to bind a GPU that
  shows no firmware picture, but offers it to an election that is held when
  the root file system is live, after every PCI function has been found.
  The election starts one offered GPU only when the firmware's picture is on
  no GPU any driver keeps: the framebuffer is on a function with no driver
  bound (an older NVIDIA GPU, a baseboard controller, a GPU the system has no
  driver for), on no function, or was not handed over. When another driver
  keeps the picture, nothing is started and the machine's display is
  unchanged.
- Among the offered GPUs the boot parameter `nvrtx.primary=[ssss:]bb:dd.f`
  names the one to start (hexadecimal PCI place); without it, or when it is not
  among them, the smallest (segment, bus, device, function) is started.
  `nvrtx.gsp=1` still starts every RTX the way it did, and `nvrtx.gsp=0`
  leaves every RTX to the firmware.
- The GPU the election started has no head the firmware lit, so its driver
  lights one output itself (a cold modeset): the first connected output in
  the board's order, on a free head, with an output resource the GPU's
  resource manager assigns, in the monitor's preferred mode (1024x768 when
  the monitor names none). A DisplayPort link is trained for the mode. The
  head shows black until the desktop's frames come, and is turned off again
  when the machine stops. With no monitor connected at boot no output is lit
  and no GPU device is made. This is the one exception to the rule that a
  driver only scans out where the firmware did; on every other GPU the
  driver still takes over only the firmware's head.  A driver may still move
  that head's output to another connector when the monitor is moved there
  (amdrdna does, when the lit output's monitor is gone and another connector
  has one): the timing generator and the plane stay the firmware's, only the
  encoder's back end and its PHY change.
- `ZEDBSD_VULKAN_DEVICE=<text>` narrows the devices a Vulkan instance lists to
  those whose name (`deviceName`) contains the text, ignoring ASCII case; a
  text that names no device leaves every device listed, with one line on
  stderr. A compositor that draws on one GPU and shows on another (the
  `--scanout-device` form), or that runs on a machine with two or more GPUs,
  puts the device it draws on (the render text, or else the chosen device's
  name) in this variable for the programs it starts, so their buffers are
  drawn on the device it imports from. On a machine with one GPU and without
  the `--scanout-device` form the compositor sets nothing. A program started
  from outside the compositor's session (a shell over ssh, for one) does not
  get it and takes the first GPU unless the variable is set by hand. Unset,
  the instance lists every GPU node as before.

### 7.1 Two displays on one GPU

The compositor shows the desktop on one display, the *output*, and every other display is a *head* (`userland/desktop/wayland/heads.c`). The i915 driver lights a head only beside the built-in panel: with the output on an external display it refuses the panel as a head (`src/drivers/gpu/i915/display/head.c`).

- Whenever the built-in panel is shown, the output is on the panel and the external display is a head. This holds for the mirror and the extended mode.
- When a choice shows the panel while the output is external, the compositor moves the output to the panel first and opens the heads afterwards.
- A display that was refused is left alone until the next hotplug, or until the user changes the mode or turns a display on or off.
- When the panel cannot take the output, the desktop returns to the external display; when a head cannot be lit, the desktop stays on the panel.

---

## 8. CPU-Cached Memory on the Raspberry Pi 5

The VideoCore driver gives its V3D 7.1 two memory types, both device local and host visible. The V3D 4.2 (Raspberry Pi 4) has the first only.

| Type | Flags besides device local and host visible | CPU mapping | For |
| --- | --- | --- | --- |
| 0 | host coherent | Normal non-cacheable, in the kernel and in every process | everything |
| 1 | host cached | cached, in the kernel and in every process | an NV12 image whose usage is only `SAMPLED` and `TRANSFER_SRC`; the display may scan such a picture out |

Rules that keep type 1 coherent with devices that do not snoop the CPU's caches:

- One memory has one CPU mapping type for its whole life. A repeated export and an import name the same type; an export whose description names another type is refused, and an import that does is refused as an invalid external handle.
- The kernel cleans a new run's zeros to RAM before the GPU or the display can read it, and cleans an imported cached run again.
- The GPU and the video block never write a cached run: binding any other resource, or a video session picture, to type 1 fails, and the copy paths refuse a cached run.
- The application makes its writes visible with `vkFlushMappedMemoryRanges`, which cleans the lines of the range (`dc cvac`, then one `dsb sy`); `VK_WHOLE_SIZE` ends at the end of the mapping. No device writes type 1, so `vkInvalidateMappedMemoryRanges` checks the range and succeeds without a cache operation.
- A thread may move to another CPU between its cleans and its `dsb`, so the context switch completes the departing CPU's maintenance first.
- libvulkan shows noncoherent host-visible types only where it can clean the caches itself (zedBSD on arm64); elsewhere it hides them.

---

## 9. VideoCore Shader Compiler Register Policy

The VideoCore shader compiler (`src/drivers/gpu/videocore/compiler/`) lowers scalar IR directly to QPU instructions without a register-spilling path:

- **Register budget**: In two-thread mode, each QPU thread has 64 physical registers—4 payload registers (`rf0`–`rf3`), 56 expression registers (`rf4`–`rf59`), and 4 materialization scratch registers (`rf60`–`rf63`). In four-thread mode, each thread has 32 registers—24 expression registers (`rf4`–`rf27`) and 4 scratch registers (`rf28`–`rf31`). Fragment and compute programs try four threads first and fall back to two threads on `E2BIG`.
- **Fragment input lifetime**: Preloaded fragment varyings arrive once before the shader body. Each varying register is released after its final reader rather than pinned for the whole program (unread varyings are released once the FIFO is drained). Because preloaded varyings originate before every loop, any fragment `LOAD_INPUT` read inside a loop stays live through the loop's `LOOP_END` so later iterations never read a recycled register. Point coordinates (`gl_PointCoord`), vertex inputs, and hardware IDs remain pinned.
- **Indirect uniform block reads and clamping**: V3D 7.1 enables `DRV_GPU_SPIRV_FEATURE_INDIRECT_BLOCKS` through `bcm2711_shader_spirv_features()`, lowering dynamically indexed uniform block arrays to `DRV_GPU_IR_LOAD_UBO_INDIRECT` reads through the general memory TMU rather than constant selection ladders (V3D 4.2 keeps the base feature set). Every indirect block address is clamped twice—first to the array length by the shared SPIR-V frontend, and again in native lowering as `base + umin(offset, limit)` (`BCM2711_SHADER_BLOCK_BASE` and `BCM2711_SHADER_BLOCK_LIMIT`)—so an out-of-range index cannot read outside the bound descriptor range on the shared GPU page table. Uniform buffer descriptors remain retained in the prepared job snapshot through DMA retirement, and the job runner invalidates L2T and slice caches before bin, render, and compute jobs.
- **Sinking indirect block reads**: Before lowering, `sink_block_loads()` moves each `LOAD_UBO_INDIRECT` forward (bounded to 1,024 instructions per load) to immediately before its first reader (using the same operand, contiguous-run, and guard rules as analysis), loop or skippable-block boundary, discard, barrier, fence, or loop-variable `MOVE` redefining its offset. Keeping loads adjacent to their consumers shortens live ranges without altering immutable uniform reads.
- **No register spilling**: The compiler does not spill registers to memory. A program whose live values still exceed the two-thread register window is refused with `E2BIG` instead of emitting invalid code; when the browser's fragment pipeline is refused, the browser falls back to CPU rendering for that group.

## 10. Workgroup Barriers in Loops

The shared SPIR-V frontend (`src/drivers/gpu/compiler/`) lowers a loop to a do-while that every thread runs at least once, and a `BARRIER` waits once each time a thread passes it, whatever the predicates of its channels. Threads that run a loop around a barrier a different number of times would hang the GPU, so the frontend lowers a workgroup barrier in loops only when every thread is known to reach it equally often.

- A barrier in one loop that every invocation enters is accepted as it is.
- A barrier in a loop that some invocation might not enter (a nested loop, or a loop inside an `if`) is accepted when the value that every enclosing loop goes round by is computed only from inputs shared by the whole workgroup: constants, push constants, uniform blocks, the length of a storage buffer, the workgroup's number, and arithmetic on such values (`spirv-barrier.inc`). The check reads the finished IR and makes at most 32 passes over it.
- Every other such barrier is refused (`ENOTSUP`, "workgroup barrier in a loop not every invocation enters"), as is a barrier after a `return`. No driver changes its code for barriers: they all use a hardware barrier.

Some correct shaders are still refused:

| Form | Why |
| --- | --- |
| A nested loop whose trip count comes from the contents of a read-only storage buffer, `gl_NumWorkGroups` or a `workgroupUniformLoad` | The IR does not say a buffer is read-only, and memory cannot be shown to be the same in every invocation |
| A nested loop with an `if (...) continue;` of the invocation's own after the barrier | The loop's condition becomes `(p and c) or (p and not c)`, which the check does not see as `p` |
| A barrier in a `do { if (...) break; ... } while (false)` inside a loop | The check does not see that "anything and false" is false |

## 11. Related Documents

- [Kernel, HAL and driver boundaries](kernel-and-hal.md)
- [Session management and graphical login](session-management.md)
- [Intel xe GPU driver](intel-xe-gpu.md)
- [GPU device interface](../specs/gpu-interface.md)
- [GPU memory and sharing between opens and devices](../specs/gpu-memory-and-sharing.md)
- [Vulkan Video decode and media playback](../specs/vulkan-video.md)
