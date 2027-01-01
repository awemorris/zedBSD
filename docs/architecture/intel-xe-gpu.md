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
| Vulkan executor | Decodes the command stream into Xe2 state and commands, one command at a time ([submission](../specs/gpu-submission-and-sync.md)). It answers the Vulkan 1.1 and 1.2 queries and offers the features and limits i915's executor offers on Gen12, except the geometry stage (its compiler has no geometry backend yet, so the device offers no geometry shader and libGL stops at OpenGL 3.1). |
| Video decode and encode | A part of the executor ([Vulkan Video](../specs/vulkan-video.md)): H.264 decode on the MFX unit, H.265 decode on the HCP unit and H.264 encode on the VDEnc and MFX units of the media GT's first video engine (VCS0), offered when the device has that engine. Section 2.1 says how decode is divided and section 2.2 how encode runs. |
| Shader compiler | Lowers the shared intermediate representation to the EU instruction set of each supported generation. |
| Display | Takes over the head the firmware lit for the panel, stopping any other head it lit (section 3.1): on display 20 it keeps the firmware's mode and flips the firmware's plane to the frames itself (with the DMC loaded, the power wells and DC states taken over, a cursor plane and the panel's light); otherwise, or when a flip fails, it copies frames into the firmware's framebuffer. On display 20 the external ports the VBT names are further outputs (section 3.2): listed with hotplug, lit on pipe B only for a lease holder's frames, in the mode the frames pick. The panel's mode is not changed. On display 20 the panel also has one NV12 overlay plane for decoded video, shown under or over the desktop by the display engine (section 3.1). |

### 2.1 Video decode

The decode part is a set of files in the executor's directory
([`vk/`](../../src/drivers/gpu/xe/vk)), divided by what each needs:

| File | Holds |
| --- | --- |
| `vk-video.c` | The part that touches the session and the hardware: the capability and format queries, the video session and parameters objects, the recording of the video coding commands (begin, control, decode or encode, end), and the submission on queue family 1 (checking the whole submission, resolving each decode into addresses, writing and running its batch). |
| `vk-video-wire.c` | The readers of what libvulkan's video layer writes (profiles, picture resources, reference slots, parameters, the codec's chained records, and for an encode the rate control, quality level and picture records) and the parameters object that keeps the parameter sets. It touches no hardware and no session, and bounds every length by the bytes left in the stream. |
| `vk-video-h264.h`, `vk-video-h265.c` and `.h` | The parameter sets and the picture of a decode as the executor keeps them. For H.265 the file also holds the checks of what the decoder takes and the reading of the slice segment headers from the bitstream (the decoder runs in the long format, so the executor reads them itself). |
| `vk-video-mfx.c`, `vk-video-hcp.c` | The command builders: given one resolved picture, each writes the MFX commands (H.264) or the HCP commands (H.265) into a batch. A builder reads nothing else and touches no object. |
| `vk-genxml-video.h` | The opcodes, packet lengths and the fields of the video commands. |
| `vk-video-h264-tables.c` | Tables the H.264 builder uses. |

The wire readers and the H.264 parameter-set types are in files of their own
(`i915` keeps its readers inside its one video file), so that each part
depends only on what it reads and a reader can be exercised without a device.
Nothing is kept by pointer between a recorded command and its submission: a
record names its objects (the session, the parameters, the bitstream buffer,
the picture views) by identity and the submission looks them up again, so an
object destroyed in between refuses the submission instead of being read.

How a decode runs:

1. A submission on queue family 1 is checked as a whole before anything runs
   (coding scopes, bound session memory, slot activity and the pictures'
   views), and the slot changes are first simulated on a copy of the
   sessions' state. A refused submission changes nothing.
2. Each decode is then checked against what the decoder takes. A decode that
   fails is skipped with a log line and still moves the DPB slots the command
   says. A decode that passes is resolved into addresses (the output picture,
   the references, the bitstream, the session's row stores and the motion
   buffers) and the builder writes its commands into the session's own batch
   object. The object is made at the session's first decode, kept, and written
   again for each decode.
3. The batch runs as one job on the session's video context (section 4.2) and
   the driver waits for it. The video buffers use the same cached
   memory-object attributes as the executor's other surfaces.
4. The result status query around the decode is ended: complete if the decode
   ran, error if it was skipped.

Pictures are NV12 images in Tile4 (section 5). The limits (coded extent,
slots, profiles) are those of [Vulkan Video](../specs/vulkan-video.md)
section 1.3.

Not done: AV1 decode (the AVP unit), 10 bit, 4:2:2, 4:4:4 and interlaced
content, and protected content (it needs the GSC).

Not verified on hardware: that the batch runs on a real VCS0 and that the
decoder reads Tile4 NV12 pictures as the commands describe them (the commands
follow Mesa's for Xe2; Intel's public documentation stops before Xe2);
whether the memory-object attributes suit the video engine; the media GT's
forcewake around a decode; the media GT's translation invalidation; and the
HuC's authentication on a real part.

### 2.2 Video encode

H.264 encode uses the same video engine, queue family, submission checks,
session objects and result handling as decode (section 2.1); what it adds is
one module in the executor's directory and an encode path in the files of
section 2.1. The files it uses:

| File | Holds |
| --- | --- |
| `vk-video-vdenc.c` | The encoder module: the packers of the SPS, the PPS and the slice header (Annex-B), the check of the sets, the layout of a session's scratch binding and of the 4x down-scaled pictures, and the builder of one frame's commands (`drv_xe_video_vdenc_build()`). It holds no object and takes no lock, so the host tests run it without a device. |
| `vk-video.c` | The encode objects and queries (capabilities, formats, quality levels, encoded parameters), the recording of the encode command, and the encode half of the submission: the checks that skip an encode, the resolving of its addresses, the run and the feedback. |
| `vk-genxml-video.h` | The VDEnc, MFX-encode and MI commands' opcodes, lengths and fields, beside the decode's. |
| `vk-query.c` | The encode feedback query pool and its results. |

The path of one encode:

1. The submission is checked as a whole and its slots simulated, as for
   decode. An encode in a decode session, or the reverse, refuses the
   submission.
2. The encode is checked against what the encoder takes (the conditions are
   listed in [Vulkan Video](../specs/vulkan-video.md) section 1.4). One that
   fails is skipped with a log line.
3. One that passes is resolved into addresses and values: the source and the
   reconstruction, the reference with its 4x down-scaled picture, the
   session's row stores, the regions of its scratch binding, the motion
   vector buffer a reference picture writes, the destination range, the
   feedback address and the memory-object attributes (the cached ones the
   executor's other surfaces use).
4. `drv_xe_video_vdenc_build()` writes the frame's commands into the
   session's batch object (made at the session's first encode that passes, as
   decode's is). A frame it refuses, or whose commands do not fit, is not run and is
   treated as a skipped encode.
5. The batch runs as one job on the session's video context, on the media
   GT's VCS0, and the driver waits for it. A failed or unfinished job loses
   the session as for decode.
6. The driver reads the frame's byte count from the session's feedback
   object (one page, made at the first encode that passes), drops the
   destination range from the executor's cache so it reads what the engine
   wrote, and ends the feedback query with that count.

The frame's commands, in the order the builder writes them: the video
pipeline's caches invalidated and the MFX power well kept awake; the VDEnc
initialised; the MFX pipe set to AVC encode with the VDEnc, and the surfaces
(reconstruction, source and the 4x down-scaled reconstruction); the MFX
buffers (the reconstruction as the deblocked output, the source, the
stream-out, the two row stores, the reference list) and the bitstream's base
and upper bound; the VDEnc's mode, its source, reference and down-scaled
reference surfaces, and its buffers (including the down-scaled
reconstruction the next frame uses); the frame's MFX and VDEnc image states
and flat quantizer matrices; for a P frame the reference index list; the MFX
and VDEnc slice states; two PAK inserts holding the slice header; the VDEnc
weights state and the walker over the whole picture; then a wait, the
pipeline flush of the MFX and the VDEnc, a cache flush, and a store of the
frame's byte count register at the feedback address. Constant QP uses no
HuC and no second-level batch: the commands are written inline.

Where Xe2 differs. The VDEnc's commands changed between Gen12.0 and Xe2,
and the encoder writes the Xe2 forms. The lengths in dwords:

| Command | Gen12.0 | Xe2 |
| --- | --- | --- |
| `VDENC_PIPE_BUF_ADDR_STATE` | 71 | 89 |
| Image state | `VDENC_IMG_STATE`, 35, and `VDENC_CONST_QPT_STATE`, 61 | `VDENC_AVC_IMG_STATE`, 26, and `VDENC_CMD3`, 23; no constant QP table command |
| Slice state | `MFX_AVC_SLICE_STATE` only | `MFX_AVC_SLICE_STATE` 11 (10 on Gen12) and a new `VDENC_AVC_SLICE_STATE`, 4 |
| `VDENC_WALKER_STATE` | 27 | 3 |
| `VDENC_WEIGHTSOFFSETS_STATE` | 3 | 7 |
| `MFX_PIPE_BUF_ADDR_STATE` (encode) | 65 | 68 |

The frame's byte count is read with `MI_STORE_REGISTER_MEM` using the
register's offset relative to the engine's register block (the command's
relative-MMIO bit), so the executor does not need the media GT's register
base for a video engine. The encoder keeps the intra prediction row store in
memory (the session's binding) and does not use the engine's on-chip row
store cache, whose size and offset rules depend on the platform.

The values come from two public sources read together, because Mesa 26.3.1's
Vulkan driver does not turn H.264 encode on for Xe2 (the reason is not
stated in its source): Intel's media driver (its Xe2 command layouts and the
tables for an AVC VDEnc encode on Lunar Lake, whose capabilities mark AVC
VDEnc as present) decides the commands whose length or position changed, and
Mesa's command packers check the fields that did not. A command whose
length or position the two sources disagree on follows the media driver.

Not done: H.265 and AV1 encode, B pictures, more than one reference
picture, more than one slice, rate control other than constant QP (it needs
the HuC), interlaced content, 10 bit, 4:2:2 and 4:4:4.

Verified on hardware: a Lunar Lake laptop's VCS0 takes the commands above and
finishes frames, and a stream of I and P pictures it writes decodes to
pictures that match the source (PSNR 48 dB or more). The decode path's
`MFX_PIPE_BUF_ADDR_STATE` is 65 dwords while the encode writes the 68 that
Intel's media driver writes on Xe2; that the engine takes 65 for decode is
not verified.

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
- The node's first output (display 1), as i915's boot framebuffer display
  does: the built-in panel, connected, in the panel's own extent when the
  firmware scaled a smaller source (below), else the firmware's mode, at the
  refresh rates below; FIFO presentation of copied or shared frames in BGRA
  or RGBA; one lease at a time; no EDID (`GPU_DISPLAY_EDID` answers `EOPNOTSUPP`);
  an NV12 overlay plane on display 20 only (the overlay bullet below).
  How frames reach the panel depends on the display version. On display 20
  the external outputs follow it (section 3.2).
- **Display 20, flipped natively.** When the panel's pipe (below) runs
  its transcoder, and its first plane scans the loader's framebuffer out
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
- **The pipes the firmware lit (display 20).** The firmware may light an
  external screen together with the panel, or alone. Before writing
  anything the driver reads each pipe's first plane, transcoder and the port
  its DDI function names. The panel's pipe is the only lit one on port A
  (the panel's eDP port), or the single lit pipe when it names no port.
  Its plane is taken as the panel's; when the start kept more than one lit
  plane, or it is not the first one, it must also read the loader's
  framebuffer, or the takeover is refused like the cases that follow. When no
  pipe can be told to be the panel's (only external screens are lit, or two
  pipes drive port A), nothing is written, no panel light is made and the
  copies below stay. A panel the driver cannot take over (its plane's
  format, or panel self refresh) also leaves every pipe as the firmware
  left it.
- **Stopping the other pipes.** When the panel is taken over, every other
  pipe that is on is stopped, after the DC states are held off and the power
  wells are the driver's, and before anything of the panel's state is
  recorded: the first plane, the transcoder, its AVI InfoFrame, the port's
  DDI buffer and clock, then each port once (the PHY's PLL, the AUX power,
  and for a Type-C port the ownership and TCSS power), and the pipe's power
  well. The PICA's well is held until every Type-C port is given back. A
  Thunderbolt port's PHY, ownership and power are left alone. A step that
  times out is logged and the next goes on. The display buffer, the memory
  bus, the power demand and the CD clock are not changed: they are as after
  an external output was lit and turned dark. The port is then free for its
  external output, which lights it as after a hotplug (section 3.2). If the
  takeover fails after this, the panel stays on the firmware's settings with
  the copies, and the external screen stays dark. The external outputs are
  made only for a panel on pipe A.
- **The panel's own extent (display 20).** The firmware may light the panel
  at its own timing and show a smaller source through a pipe scaler (a GOP
  mode chosen for the boot splash). The transcoder's active extent is the
  panel's; the pipe's source is the firmware's. When every enabled scaler of
  the pipe is the pipe's own, uses a built-in filter, and the source is
  smaller, frames are shown at the panel's extent: the display reports it as
  current, preferred and largest, and the two buffers are made at it. A
  claim switches the pipe to it on the black buffer: the source is set to
  the panel's extent, the first plane gets its size and watermarks for that
  width, then the pipe scalers are turned off. The end of a lease, and a
  failed flip, put the plane back first, then the firmware's source and
  scalers. The writes are made outside the lines just before the delayed
  vertical blank, with interrupts off, so that they normally latch at one
  vertical blank; the order keeps every intermediate frame unscaled or
  scaled 1:1 with the plane inside the pipe's source. The timing, the link
  and the clocks are not touched: the pipe's pixel rate does not change, and
  the plane is no longer upscaled. The text console, which draws only while
  no lease holds the display, keeps the firmware's scaled picture. If the
  flips fail during a lease, the display's generation moves on, so the
  compositor queries the firmware's extent again. The panel's physical size
  comes from its EDID's base block over the eDP AUX channel.
- **The panel's refresh rates (display 20).** The panel's EDID is read over
  the eDP AUX channel with the detailed timings of its DisplayID sections.
  When the firmware's timing is one of them, the display lists, at the
  panel's extent, the firmware's refresh and every other refresh the EDID
  names at the same pixel clock, line and visible height, inside the EDID's
  range: the EDID's preferred timing first, then the highest refresh first.
  Another refresh is listed only when the sink can ignore the stream's timing
  parameters (DPCD 0x007), variable refresh is off or runs at one fixed
  refresh, and the vertical blank of that timing holds the memory latencies
  of every watermark level the plane and the cursor use. A present at a
  listed refresh changes the transcoder's vertical total, blank and sync
  before the frame is shown, written in the active lines before the vertical
  blank so that they take effect at one frame's end; the link, the clocks and
  the watermarks are not touched, since the pixel rate does not change. When
  the firmware runs the panel on the variable refresh timing generator at one
  fixed refresh, that generator is stopped before the first change and runs
  again as the firmware left it when the lease ends. The refresh is measured
  afterwards; a change that did not take puts the firmware's timing back,
  leaves the firmware's refresh the only one listed until the next boot,
  moves the generation on and fails the present with `ESTALE`. A present at a
  refresh not listed is shown at the present one. The end of a lease, and a
  failed flip, put the firmware's timing back first. A change that takes does
  not move the generation. With the development token `xe.safe=1` on the boot
  command line (temporary, see the kernel boot parameters) only the
  firmware's refresh is listed.
- **Cursor plane (display 20).** The pipe's cursor plane shows the lease
  holder's cursor in 64x64 ARGB from two buffers. It needs a part of the
  display buffer: the start moves the end of the first plane's part to the
  cursor (as many blocks as the deepest level of a 256-pixel cursor needs,
  at least 32), turns off the first plane's watermark levels the smaller
  part cannot hold, and computes the cursor's watermarks from the memory
  latencies, the line total and the pixel rate (the measured refresh times
  the totals). Without such a part the output has no `HAS_CURSOR`.
- **Overlay plane (display 20).** A decoded video frame (an NV12 picture)
  is shown by the pipe's own planes instead of being composed into the
  desktop's frame, so a player's frames cost the desktop no copy or
  draw. Pipe A has five universal planes; the driver uses them in one of
  three arrangements, which the commit's plan (`display/planes.c`) picks:
  - **None**: the desktop alone on plane 1, as the firmware left it.
  - **Under** (`GPU_DISPLAY_PLANE_BELOW`): the picture's CbCr half on plane
    1, the desktop on plane 2 above it, blended with its premultiplied
    alpha, so a transparent hole in the desktop shows the video; the
    picture's Y half is on plane 4, linked to the CbCr plane.
  - **Over**: the desktop on plane 1, the CbCr half on plane 2, the Y half
    on plane 4.

  The planes that can read a picture's CbCr half are 1 to 3 (they have the
  chroma upsampler), and planes 4 and 5 are the Y planes. A scaled picture
  takes one of the pipe's two scalers, bound to the CbCr plane, taken from
  those the panel's switch left off. While the picture is shown, the
  desktop's frames, which presentations flip, go to the plane the
  arrangement put the desktop on. A picture is a Tile4 NV12 picture bound
  through a display page table (as a Tile4 desktop frame is) or a linear
  one bound straight into the global GTT; up to 24 pictures stay bound
  (the video decoder cycles through a pool of pictures), the one least
  recently used that no plane reads is given back first.

  - **The planes' words in one window.** A commit writes every plane's
    words, each plane's surface last, in one window before the vertical
    blank (the window the panel's switch uses), so all planes change at the
    same blank; the watermarks and the planes' parts of the display buffer
    are written in an order in which no plane's new part overlaps a part
    another plane still has. The input colour conversion is the picture's:
    colour space 0 (BT.601) is shown as BT.709, as a compositor's own
    composition of an NV12 picture shows it.
  - **The display buffer's split between the planes.** The pipe's share
    for the universal planes is read from the registers when a commit is
    planned: from the first plane's start to the cursor's start. The plan
    computes each surface's watermarks (the desktop for both a linear and a
    Tile4 frame, taking the larger, because a presentation flips either),
    keeps the highest watermark level whose minimum blocks all fit, and
    shares what is left in proportion to the planes' data rates. A plan
    that does not fit even level 0 is refused. The cursor's part stays the
    one the cursor fixed.
  - **When a picture is refused (`ENOSPC`, the client composes it).** The
    display buffer cannot hold the plan; the pipe has a memory slow point
    (SAGV) and a plane would not keep up while the memory is slow; no scaler
    that can take the scale is free; the commit finds the frame buffer
    compressor on: it compresses the first plane's frames, and an NV12 plane
    next to it is not allowed, so a commit that shows a picture is refused
    while it runs (a commit that hides one is not; the start logs once
    whether it ran, and a refusal logs once). Not checked: the memory's
    bandwidth (the QGV points). The CD clock is checked at every commit: a
    plane needs a clock of half its pixel rate (two pixels a clock, rounded
    up to the next row of the clock table). The driver can set the clock to
    any row of the table, 153600 to 652800 kHz (the 38.4 MHz reference's
    PLL ratio and a squash pattern, a step in two parts through a middle
    row when both change; the PUnit is told with the power demand
    registers, the memory bus clock ratio and the audio clock's time stamp
    are written with it). A commit that needs more than the present clock
    raises it, before the planes change, to the row the old and the new
    planes both need at least; the clock goes back to the value the
    firmware left when the plane is hidden, taken off or the display
    stops, and is never lowered while a picture is shown. A picture
    shrunk so far that it needs more than 652800 kHz is refused with
    `ENOSPC` and composed by the program. When the clock the firmware left
    is not a row of the table, or the PUnit has a power demand open at the
    start, the driver does not change the clock (the start logs `changes
    off`) and checks the planes against the present one. The Lunar Lake
    laptop this was run on left the compressor off.
  - **An external output.** Lighting an external output (section 3.2) splits
    the display buffer and keeps pipe A's first plane alone in its half, so
    the planes the picture reads must be off first: the lighting marks the
    output lit before anything else (the overlay then answers that it is not
    offered; the layouts for NV12 lose their scanout use), takes the picture
    off (the `none` arrangement written and waited for, the slots given back,
    the sessions told with `GPU_DISPLAY_EVENT_OVERLAY_LOST`), reads the
    control of planes 2 to 5, and when one is still on does not light the
    output (the present fails with `EIO`; a lighting that fails limits the
    output until its generation moves). The external output's presents then take the panel's
    lease mutex around each present, since the lighting writes and waits on the
    panel's planes. Pipe B going dark again does not join the display buffer
    again, so the panel keeps its half and a plan for a large picture is
    refused more often afterwards.
  - **The lease and failures.** A claim starts the overlay's serials from
    1 and forgets any picture. The end of a lease takes the picture off
    first, waits a frame boundary, gives every slot back, and only then points
    the plane back at the firmware's framebuffer. When the native display
    fails, planes 2 to 5 are turned off by it, the overlays are given up for
    the boot and the sessions are told.
  - **Build option.** The overlay is made at start, once the native display
    is ready (the display works without it), only in a kernel built with
    `XE_OVERLAY_ENABLE` set to 1 (`CONFIG_CPPFLAGS=-DXE_OVERLAY_ENABLE=1`).
    The default build does not make it: the start logs `xe: overlay: off in
    this build`, the panel reports one plane and BGRA and RGBA, and
    `GPU_IMAGE_LAYOUTS` for NV12 names no scanout. Built in, it logs that the
    plane is ready, with the compressor's state.
  - **Locks.** From the outside in: the panel's lease mutex, the external
    outputs' mutex, the overlay's lock, the native display's plane lock.
    The native display's cursor lock may be taken under the overlay's lock
    (a failure hides the cursor); the cursor lock is also taken after the
    lease mutex, never before it. Nothing under the overlay's lock takes the
    lease mutex or the outputs' mutex.
    The display gate, a mutex that no other lock is taken under, serializes the
    AUX channel, the GMBUS and a CD clock change for an external output's mode; it is taken under the
    overlay's lock and under the outputs' and the backlight's mutexes.
  - **Checked.** A kernel with the plane built in, on a Lunar Lake laptop,
    started with the plane ready, kept the desktop at 60 frames a second
    with no underrun, and played a hardware-decoded video in the browser
    with no dropped frame. The start logged the CD clock as 360000 kHz with
    changes on, up to 652800 kHz. A 720p picture shrunk to 1024 by 576 raised
    the clock to 556800 kHz (the planes needed 554400) and a 1080p picture
    shrunk to 1440 by 810 raised it to 652800 kHz (630333 needed); hiding
    the picture lowered it to 360000 kHz each time; a 1080p picture shrunk
    to 1024 by 576 needed more than the highest row and was refused. No
    underrun, power demand failure or failed crawl was logged in
    these runs. Not yet checked on the hardware: an external
    monitor plugged and unplugged with the clock raised, a picture resized
    by the window or entering and leaving full screen, and the
    brightness keys while a picture is shrunk.
- **Presentation outside the open's admission (display 20 and the copies).**
  The panel's present, wait, cursor, commit and overlay requests run without
  the open's admission (the display is `DRV_GPU_DISPLAY_UNGATED`). The panel's
  presentation count never goes back: a claim does not reset it, so a number
  names one presentation or commit of the panel for the whole boot (an
  external output counts its own the same way). A presentation waits under
  the lease mutex for the flip before it, and a frame scanned out where it lies
  for its own, so the core's wait for adoption has nothing to wait for: the
  display's adoption operation answers the newest number whose flip it has
  seen latch, without waiting. The cursor requests take the cursor's lock,
  not the lease mutex, and check there a copy of the lease (holder, value,
  generation) that is written under both.
- **The panel's light (display 20).** The VBT in the firmware's OpRegion
  says whether the panel's light is the display's PWM (the firmware's
  period, polarity and enable are kept; only the duty moves) or the
  panel's own brightness over the eDP AUX channel (the VESA DPCD
  registers, with the panel put in that mode). The light is a backlight
  device (`/dev/backlight`), and `GPU_DISPLAY_POWER` turns it off and on
  for the lease holder; the end of the lease turns it on. While no lease
  holds the panel and an external output is lit, the light is off: the
  panel's next lease or the end of the external output's lease turns it on.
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
- A claim stops the kernel's text console and clears the framebuffer. The
  end of the lease, also by the holder's exit, points the plane back at the
  firmware's framebuffer; a lease that showed no frame lets the console
  draw again at once. After a frame, the console stays off the screen until
  no display lease is left in the system and 2 s have passed, when the GPU
  core asks the display (`console_surface`) and gives the console the screen
  back (`docs/specs/gpu-display.md` §12). The display answers yes when no
  session holds the lease and the plane's live surface, control and stride
  registers (not the surface last armed, which a flip back that did not
  latch also sets) are the firmware's.

### 3.2 External outputs (display 20)

The scanout rule of every GPU driver holds: the driver lights nothing but
the head the firmware lit, unless the graphical session asks. So the
external outputs are listed and watched, and an output is lit only by its
lease holder's first frame. An external screen the firmware lit is turned
off when the panel is taken over (section 3.1).

- **Listing.** The VBT's child devices name the external ports: A and B on
  C10 PHYs, TC1 to TC4 on C20 PHYs. Each child gives the signals (DP, HDMI,
  DVI), the AUX channel, the DDC pin, whether the port is a USB Type-C
  connector or a fixed connector the board wires to the port, the lane
  reversal and the VBT's limits. The panel's eDP port is not listed. Every
  port is an output from display 2 on, with or without a sink
  (`GPU_DISPLAY_QUERY`'s count is one more than the ports). Its key is
  `zedbsd-port-v1:pci:<address>:dp:TC1` or `...:hdmi:B`. The outputs need
  the display engine the native panel took over, and the panel on pipe A
  (the outputs light pipe B): without the native display, with the panel on
  another pipe, or without a VBT, the node lists the panel alone. An
  external screen the firmware lit is stopped at the panel's takeover
  (section 3.1) and lit again as any other output.
- **Hotplug.** No display interrupt is used. A thread reads the ports'
  hotplug live status every 500 ms: the PICA's status for DP alternate mode
  and Thunderbolt, the south display's for a fixed connector. A status read
  twice in a row is the port's state. A port that changed is probed with
  the DC states held off. A Type-C port is first connected for one lane
  (the PICA's power well, the TCSS power, the PHY ready, the ownership),
  then let go again after the probe. A DisplayPort sink answers its
  capabilities and EDID over AUX. Without one, an HDMI or DVI sink answers
  its EDID on the DDC through GMBUS.
  - A sink that came, went or was replaced moves the output's generation.
    Each poll that moved any generation moves the device's event sequence
    once (`GPU_DISPLAY_EVENTS`) and signals the hotplug fences.
  - A live port whose sink does not answer is probed again for up to four
    polls, since a Type-C alternate mode may not be ready when its pins
    are.
  - A Thunderbolt connection (TBT alt mode) is logged, and the output
    stays unconnected.
- **Modes and EDID.** The modes are those of the shared EDID and mode
  helpers that the link, the controller and the PHY can all carry. For
  DisplayPort that is the lanes and rate both ends take (8b/10b up to HBR3,
  SST). For TMDS it is up to 165 MHz for DVI and up to 600 MHz for HDMI,
  scrambled above 340 MHz for a sink with SCDC. The pixel clock is limited
  to twice the CD clock the firmware left (an external output's mode never
  raises the clock; only the overlay does, for a while, and never below the
  firmware's value), and the plane to 5120 by 4320. On a C10 PHY, only the clocks in its PLL tables are listed.
  `GPU_DISPLAY_EDID` returns the EDID the probe read for the output's
  generation.
- **Leases.** An external output has a lease of its own, apart from the
  panel's. Lease values come from one counter for the whole device, so a
  value names one display. A claim writes no hardware. One external output
  is lit at a time (on pipe B), so while one is claimed the others are
  `GPU_DISPLAY_LIMITED` and their claims fail with `ENOSPC`.
- **Lighting.** The lease holder's first frame picks a listed mode by its
  size and rate (`GPU_DISPLAY_ATOMIC_MODE_PRESENT`). The output is lit in
  that mode, in the hardware's order, with the plane on the first of two
  black buffers; the frame is then shown as every later one is (below):
  - For every output: the DC states held off, the Type-C port connected
    for the link's lanes, and the PUnit's power demand raised (two pipes,
    the slices, the PHYs, the PLLs, the DDI clock and voltage). Then the
    display buffer is split: when the firmware joined the memory bus,
    pipe A's planes are moved into slices 0 and 1 and the bus is split,
    and slices 2 and 3 serve pipe B. Before the split the panel's overlay
    picture is taken off, and the split is refused when any of planes 2 to 5
    of pipe A is still on (section 3.1). Then pipe B's power well.
  - For DisplayPort: the AUX power, the sink woken, the PHY's PLL, the
    transcoder clock and the DDI function selected. Then the link is
    trained (clock recovery and channel equalization, a lower link tried
    when it fails), the stream starts, and the timings and M/N, the plane
    and the transcoder follow.
  - For HDMI and DVI: the PHY's PLL, the clock, and an AVI InfoFrame (RGB,
    full range) for an HDMI sink. Then the timings, the plane and the
    transcoder; the sink's scrambling and TMDS clock ratio over SCDC; the
    swing and the DDI buffer.
  - The steps done are recorded. Turning dark undoes exactly those, in
    reverse, with the DisplayPort sink put to sleep before its port stops.
    A lighting that fails leaves nothing on and limits the output until
    its generation moves.
- **Frames.** Every frame waits for the flip before it to latch, then is
  shown one of two ways, as on the panel (the same slots of bound frames):
  - **Direct.** A shared frame (`GPU_DISPLAY_PRESENT_BLOB`) that pipe B's
    plane can read where it lies is bound and flipped to: linear rows
    (at least the mode's extent, rows of whole 64-byte units, starting on
    a page) straight into the global GTT, or a Tile4 frame through a
    display page table. The present waits for that flip to latch, so the
    frame shown before may be drawn into again. Up to four frames stay
    bound; the output going dark gives them back.
  - **Copied.** Any other frame, and a shared one the plane cannot read
    where it lies, is copied by the CPU into the buffer the plane does not
    show, and the flip to it is armed.
  - Either flip takes effect at the next vertical blank, so frames do not
    tear, and `GPU_DISPLAY_WAIT` waits for the latch. A flip that does not
    latch within a second fails the present with `EIO`.
    `GPU_DISPLAY_CONSTRAINTS` offers shared and copied frames (a shared
    one starting on a page).
  - A frame of another listed mode turns the output dark and lights it in
    the new mode, or back in the old one when that fails (`EIO`).
  - Refresh boundaries are pipe B's frame counter while the output is lit.
    A dark output makes none.
  - There is no power control, no cursor plane and no overlay (lighting one
    takes the panel's overlay picture off first, section 3.1). pipe B's
    watermarks are computed for linear rows, as the panel's are.
- **Dark again.** The release, the end of the holder's session, an unplug
  and the device's stop turn the output dark. pipe A keeps its half of the
  display buffer, and the bus is not joined again.
- **Not supported.** DisplayPort UHBR (128b/132b), MST, DSC and FEC; HDMI
  FRL; audio; HDCP; the Thunderbolt DisplayPort tunnel; a CD clock change for an external output's mode;
  a second external output lit at the same time; external outputs across
  S0ix.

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
  now), gives back the memory that waited for this reset, and runs the GT's
  start again from the memory attributes to the GuC's load; the golden images
  recorded at the first start are reused.
  Three asked resets within ten seconds fail the device instead, as does a
  reset that fails, or one asked for a device that cannot be woken. A failed
  device refuses new work and fails every context, but keeps every memory
  the GPU may still reach; only a device reset (root's) brings it back.
  Neither a GT reset nor a device reset starts while the device sleeps, and
  a sleep waits for one that runs.
- The driver's reports (`GPU_DIAGNOSE`, laid out in `<uapi/xe.h>`) are the
  device's state (each GT's GuC, transport, submission, resets and contexts
  by state), a GT's GuC log as the GuC wrote it (root's only: it holds the
  firmware's records and the kernel's GPU addresses), and a GT's contexts
  one by one.
- The HuC is a microcontroller of the media GT; the primary GT has none. The
  driver reads the family's HuC image at start (Lunar Lake's
  `xe/lnl_huc.bin`; the platform description names each family's file) and
  checks the image's headers and sizes before it keeps the file. The WOPCM
  split gives the HuC room at its bottom, and the base register is marked so
  that the GuC is the agent that loads it. On every start of the media GT the
  DMA engine copies the HuC's header and code there just before the GuC's own
  load, and once the GuC's transport answers the driver asks the GuC to
  authenticate the HuC with the image's RSA key and waits for the status bit.
  A HuC that survived a GT reset and is still authenticated is not asked
  again.
- The HuC is optional. A missing or unusable file, a WOPCM that an earlier
  owner locked with no room for it, a failed copy and a refused
  authentication are each logged and the GT starts without it; the device's
  start is not stopped. The Vulkan video paths (fixed-function decode and
  the constant QP encode) do not use it, so they are the same with or
  without it. The GSC microcontroller
  is not loaded: only protected content and HDCP 2.x need it, and both also
  need the host's management-engine interface, which the system does not
  drive.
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
  context lost until the GT is reset; its ID, image and ring are kept until
  then.
- After its load each GT runs a first job (a copy engine stores a word
  that the driver reads back) and records each engine class's default
  context: a context made from nothing runs the class's setup, a second
  context runs so the engine saves the first one's state, and that image is
  kept. Later contexts of the class start from it, and the GuC restores an
  engine's state from it after a reset. The images are recorded once and
  copied into the GuC's data again after every load.
- TLB invalidations go through the GuC once the GT's submission is on, and
  through the GuC's registers before (the GGTT's only). A GuC that does not
  answer one is asked to be reset.
- Memory goes back only once every GT that may hold its translations has
  shown that it dropped them: its GuC answered an invalidation, or the whole
  GT was reset. An invalidation that times out, a broken transport, a GT
  stopped for a reset and a reset of the GuC alone show nothing. Memory
  whose GT showed neither waits on the device's kept list, and the GT's next
  reset gives it back.
- A sleep shows nothing either. A GT that has a job ended before its
  sequence number was written, a context the GuC did not take down or memory
  that waits for its reset, or whose GuC did not stop, is reset on the way
  into the sleep, where no job runs; any other GT sleeps without a reset. If
  that reset cannot run, those contexts are lost and the memory stays on the
  list.

### 4.2 Sessions

- Each open of the node has its own GPU address space, with an address
  space ID no other live open has (the GPU tags its translations with
  it). Its contexts on the render and copy engines are made at their
  first job; its video context, on the media GT's first video engine, is made
  at the first video decode or encode and registered with that GT's GuC like the
  others. From then on, freeing memory drops the GPU's translations of it on
  the media GT too.
- A session's memory (storage resources and blobs) is one physically
  contiguous run of system memory each, seen by the CPU through the direct
  map and by the GPU with the cached coherent page attribute, so neither
  side flushes for the other. The GPU gets the run's physical address, so
  the node is published only on a bus that maps memory one to one.
- Addresses are never given twice in a session: the executor's own
  objects take them below 4 GiB, where a compute thread's 32-bit reads
  reach, and the program's memory from 4 GiB up. Every object starts on a
  64 KiB boundary, where a Tile64 image may begin. A map that fails maps
  nothing. Freeing memory drops the GPU's translations of it through the GuC
  first; memory whose translations a GT did not drop waits until that GT is
  reset.
- Close takes the contexts down, frees the memory, and then has each GT drop
  every translation of the address space before the page tables go. The
  tables wait for a GT's reset when the GT did not drop them, or when a
  context on it that the GuC did not take down may still walk them.
- A blob can be shared with another open of the node, as with i915: an
  export holds the blob's pages, and an import maps the same pages into
  the importer's address space, at an address of its own with the page
  attribute the blob was made with. The pages go back when the blob, its
  exports and its imports have all gone, and, if a GT did not drop the
  translations of any of them, once that GT is reset. Nothing is shared with
  another device. The node offers `GPU_CAP_ALLOCATION_SHARE` too: an export
  that names no image (libvulkan's `OPAQUE_FD` export, as of the video
  decoder's pictures) holds the pages as they are and records nothing, and
  its import is the same alias. The first export with an image's description records it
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
  the executor draws colour images in Tile4.
- The video decoder's NV12 pictures (`VK_FORMAT_G8_B8R8_2PLANE_420_UNORM`,
  on a device that offers video decode) are the exception to the rule below
  that colour images are linear rows. Their extent is rounded up to whole
  16-pixel macroblocks. An optimal picture is Tile4: the pitch is the width
  rounded to whole 128-byte tiles, the Y plane takes the height in whole
  32-row tile rows, and the CbCr plane follows on a tile-row boundary, half
  the height, also in whole tile rows. A linear picture has a pitch that is a
  multiple of 64 bytes, with the CbCr rows right after the Y rows. Both are
  rounded up to whole pages and are at most 4096 on a side. The planes are
  sampled through views of their own formats (`R8` and `R8G8`) and copied to
  and from buffers and images plane by plane.
- The node answers `GPU_IMAGE_LAYOUTS` for NV12 with Tile4 first (its
  `layout_parameter` carries the CbCr plane's offset, in 64-byte units, for
  that extent) and then linear rows, each for the uses sampled and shared; it
  names no render use. It names the scanout use too, for both, only when the
  question names the panel's display and the panel offers its overlay plane
  (section 3.1); otherwise there is no NV12 scanout. An
  export that names no layout (tiling 0) is described by the picture the
  executor bound to the allocation: its layout, pitch, offset and CbCr offset,
  with the colour space and range as the exporter gave them. It is refused with
  `ENOENT` when no NV12 picture is bound to the allocation (or the node has no
  executor), and with `EINVAL` when more than one picture is bound, since the
  export cannot say which it means, or the bound one is not the extent
  described. An export that names Tile4 is checked against the bytes the
  picture takes in that layout.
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
  instruction windows, and the batch itself. Once a batch fails with the
  session's context, the GPU may still read them, so nothing writes them
  again: the session stays lost until it closes, and the objects then go as
  any memory does, kept until the GT's reset when it is not shown to have
  let go.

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
