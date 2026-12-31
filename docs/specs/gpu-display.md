# GPU display: outputs, leases, presentation and control

Status: specification (experimental), GPU ABI version 1.

A GPU node that reports `GPU_CAP_DISPLAY` exposes **outputs**: connectors with a
monitor, and virtual outputs that have none. A program enumerates them, takes an
exclusive **lease** on an output's primary plane, presents whole frames to it,
and learns when a frame has been adopted. Further requests control the
output's power, read its refresh boundaries, move a hardware cursor, and commit
several planes at once. This document specifies those requests. The shared
rules (framing with `version` and `size`, open modes, errno conventions,
capabilities) are in [the GPU device interface](gpu-interface.md); buffers that
frames are read from are in [memory and sharing](gpu-memory-and-sharing.md);
fences and the `*_SYNC` requests are in
[submission and synchronization](gpu-submission-and-sync.md). Structure layouts
are in [`<uapi/gpu-display.h>`](../../include/uapi/gpu-display.h),
[`<uapi/gpu-scanout.h>`](../../include/uapi/gpu-scanout.h) and
[`<uapi/gpu.h>`](../../include/uapi/gpu.h); the kernel side is
[gpu.c](../../src/drivers/gpu/gpu.c) and the driver contract is
[`<drivers/gpu/gpu-display.h>`](../../include/drivers/gpu/gpu-display.h).

The kernel validates framing and arguments and passes each request to the
driver, which owns lease arbitration, frame timing and scanout lifetimes. Where
a behaviour differs by driver, this document says "driver-defined" and the
program checks the output's flags (section 2) before relying on it.

| Request | Mode | Capability | Needs a lease |
| --- | --- | --- | --- |
| `GPU_DISPLAY_QUERY`, `GPU_DISPLAY_MODE`, `GPU_DISPLAY_EDID`, `GPU_DISPLAY_OVERLAY_INFO` | R | `GPU_CAP_DISPLAY` | no |
| `GPU_DISPLAY_CONSTRAINTS` | none | `GPU_CAP_DISPLAY` | no |
| `GPU_DISPLAY_CLAIM`, `GPU_DISPLAY_RELEASE` | W | `GPU_CAP_DISPLAY` | creates / ends |
| `GPU_DISPLAY_PRESENT`, `GPU_DISPLAY_COMMIT`, cursor requests | W | `GPU_CAP_DISPLAY` | yes |
| `GPU_DISPLAY_WAIT` | R | `GPU_CAP_DISPLAY` | yes |
| `GPU_DISPLAY_EVENTS` | R | `GPU_CAP_DISPLAY_EVENTS` | no |
| `GPU_DISPLAY_FENCE`, `GPU_DISPLAY_FENCE_CANCEL` | R | `GPU_CAP_DISPLAY_EVENTS` (hotplug) or `GPU_CAP_DISPLAY_CONTROL` (refresh) | no |
| `GPU_DISPLAY_POWER` | W | `GPU_CAP_DISPLAY_CONTROL` | yes (names the output) |
| `GPU_DISPLAY_REFRESH` | R | `GPU_CAP_DISPLAY_CONTROL` | no |

## 1. Outputs, identities and generations

- An output is first selected by its **ordinal**: `GPU_DISPLAY_QUERY` with
  `index` from 0 to `count - 1` returns a snapshot of one output; `index` set to
  `GPU_DISPLAY_COUNT_ONLY` returns only `count`. The ordinal exists only for
  enumeration. The snapshot carries a non-zero `display_id`, which every other
  request uses to name the output.
- An output also has a non-zero `generation` identifying one state of its
  topology. The driver advances it when the connection or topology changes (a
  monitor connected, disconnected or replaced, so the set of modes is no longer
  the one queried). A request naming a `display_id` with a stale `generation`
  fails with `ESTALE`; the program queries again and retries. A change of mode
  caused by a present, a power change and a cursor or plane change are not
  topology changes.
- A request that depends on the connection (present, wait, and on most drivers
  claim) fails with `ENXIO` for an output that is not connected. An unconnected
  output normally stays in the inventory with `GPU_DISPLAY_CONNECTED` clear.
- The snapshot also reports the number of planes (primary plus overlays; the
  cursor plane is not counted), the pixel formats, `max_frame_bytes`, the
  current, preferred and maximum sizes, the physical size in millimetres, the
  refresh of the current mode in millihertz (60000 is 60 Hz), and a NUL-terminated
  `name`. A reply with a zero `display_id` or `generation`, or an index not below
  `count`, is a driver error and the kernel fails the request with `EIO`.

## 2. Output flags

A program decides from `gpu_display_info.flags` before it calls:

| Flag | Meaning |
| --- | --- |
| `GPU_DISPLAY_CONNECTED` | A monitor is connected, or the output is virtual and present. |
| `GPU_DISPLAY_VIRTUAL_CLOCK` | No scanout of its own: refresh boundaries and presentation times come from a virtual clock. |
| `GPU_DISPLAY_FIFO` | Takes whole-frame presents shown in the order presented, one sequence number each. A program that needs presentation to follow refresh (the Vulkan FIFO present mode) requires it. |
| `GPU_DISPLAY_ATOMIC_MODE_PRESENT` | The `width`, `height` and `refresh_millihz` of a present select the mode together with the frame in one operation (section 5.3). |
| `GPU_DISPLAY_ACTIVE` | The plane is showing an image now. |
| `GPU_DISPLAY_BLOB` | Accepts `GPU_DISPLAY_PRESENT_BLOB`. |
| `GPU_DISPLAY_LIMITED` | Connected but cannot be lit now (limit of outputs shown at once reached); a claim fails with `ENOSPC`. |
| `GPU_DISPLAY_POWER_CONTROL`, `GPU_DISPLAY_POWERED_OFF`, `GPU_DISPLAY_REFRESH_COUNTER` | `GPU_DISPLAY_POWER` works / the lease holder powered it off / `GPU_DISPLAY_REFRESH` reports its boundaries. The first and third are set only on a node with `GPU_CAP_DISPLAY_CONTROL`. |
| `GPU_DISPLAY_HAS_CURSOR` | The output has a cursor plane (section 8). |
| `GPU_DISPLAY_HAS_OVERLAYS` | Planes 1 to `plane_count - 1` are overlay planes (section 9). |
| `GPU_DISPLAY_ROTATE_180` | The primary plane can show its image turned by 180 degrees. Cursor and overlay planes are never turned. No driver in the tree sets it yet. |

Two name spaces describe pixel formats and must not be mixed. The `formats` of
`gpu_display_info`, of `struct gpu_scanout_constraints` and of the overlay info
are masks of `GPU_DISPLAY_FORMAT_BGRA8888` (1) and `GPU_DISPLAY_FORMAT_RGBA8888`
(2). The `format` of a present, a plane state or a cursor image is a single
value, `GPU_PIXEL_BGRA8888` or `GPU_PIXEL_RGBA8888`. The numbers coincide, but
the first is a set of bits and the second one value.

## 3. Leases

A lease is an exclusive reservation of one plane of one output. `GPU_DISPLAY_CLAIM`
creates it and returns a non-zero `lease` value; `plane_index` must be 0 (the
primary plane, the only plane a claim names in this ABI; overlays and the cursor
are used through the primary lease). `display_id` and `generation` must come
from a query.

- The lease belongs to the **open file description** that claimed it, shared by
  `dup()` and by passing the descriptor over a socket; every holder uses the same
  lease. A lease is never transferred to another open, and another open cannot
  use the value (the driver refuses it, typically with `EBUSY`, on some drivers
  `EPERM` or `EINVAL`).
- A plane that is already leased by any open, including the claimant, fails with
  `EBUSY`. A `GPU_DISPLAY_LIMITED` output fails with `ENOSPC`; a stale generation
  with `ESTALE`. If the reply cannot be copied out the kernel releases the lease
  again, so no lease exists that the program cannot name.
- `GPU_DISPLAY_RELEASE` ends a lease explicitly: the driver retires the scanout
  and the private buffers of the lease before the call returns, and the value is
  invalid afterwards. A failed release leaves the lease with the open. Closing
  the last reference to the open file description ends every lease of the open in
  the same way. A session failure of the open does not by itself end a lease
  (see the failure rules in
  [submission](gpu-submission-and-sync.md#4-session-failure-device-failure-and-recovery)).
- After a lease ends the output belongs to nobody and the next claim succeeds.
  What it shows meanwhile is driver-defined; once no lease is left in the system
  the text console may come back (section 12).

## 4. Modes and EDID

`GPU_DISPLAY_MODE` never selects a mode; it enumerates or validates.

- `GPU_DISPLAY_MODE_ENUMERATE`: `index` from 0 to `count - 1` returns `width`,
  `height`, `refresh_millihz` of that mode (`GPU_DISPLAY_COUNT_ONLY` returns
  `count`). Mode 0 is the output's default: the sink's preferred timing when it
  can be shown at 50 Hz or more; otherwise the fastest mode of that size at 50 Hz
  or more; otherwise the largest mode at 50 Hz or more; otherwise the largest
  mode. The rest follow by pixel count, most first, then by refresh, highest
  first.
- `GPU_DISPLAY_MODE_VALIDATE`: `index` zero and non-zero `width` and `height`;
  `refresh_millihz` zero asks the driver to choose its preferred supported
  frequency and report it. A mode the output cannot show fails with the driver's
  error. A driver that reports success but leaves a zero field is an `EIO`.

A listed mode passes every limit the driver knows: the sink's EDID ranges (a
timing the sink spells out itself, a detailed timing of the base block, of a
CTA-861 extension or of a DisplayID section, is not held to them), the
link (for example a DVI sink takes a single link of at most 165 MHz; an HDMI sink
up to 340 MHz without scrambling), the controller's pixel clock and size, and the
driver's own checks. Interlaced timings and rates below 23 Hz are not listed.
The detailed timings of the EDID's DisplayID sections (Type I and Type VII) are
read after the others; the preferred one is the sink's preferred mode when the
base block names none, or names a smaller one.

`GPU_DISPLAY_EDID` returns the EDID the sink sent, as kept for the output's
generation; it does not read the sink again. `length` is the bytes copied (whole
128-byte blocks, at most `GPU_DISPLAY_EDID_MAX`, 512), zero when the output has
no EDID; `total` is the bytes the driver keeps. The bytes are the sink's: check
header and checksums before use. A driver that keeps no EDID answers
`EOPNOTSUPP`.

## 5. Presentation

### 5.1 Whole frames

`GPU_DISPLAY_PRESENT` presents one whole frame to a leased plane. `lease` and
`generation` are non-zero, `sequence` zero on input. `flags` is
`GPU_DISPLAY_PRESENT_FIFO` or that with `GPU_DISPLAY_PRESENT_BLOB`, either
optionally with `GPU_DISPLAY_PRESENT_ROTATE_180`; any other value is `EINVAL`.
The frame is `height` rows of `stride` bytes starting at `offset` in the resource
named by `handle`, each row beginning with `width` packed 4-byte pixels; `width`,
`height` and `refresh_millihz` are non-zero, `stride` is a multiple of 4 and at
least `4 * width`, `format` is one of the two `GPU_PIXEL_*` values, and the whole
extent lies inside the resource. There is no partial update or damage rectangle.
`frame` is the caller's own number; the kernel and drivers ignore it.

- Without `GPU_DISPLAY_PRESENT_BLOB`, `handle` names ordinary storage
  ([memory](gpu-memory-and-sharing.md)). The driver copies the rows before the
  call returns, so the program may write the storage again at once.
- With it, `handle` names a blob or a scanout allocation imported from another
  device (any other resource kind is `EINVAL`). The display reads the allocation
  without a copy and it stays borrowed until a later frame replaces it or the
  lease ends; the program must not destroy or overwrite it meanwhile.
- `GPU_DISPLAY_PRESENT_ROTATE_180` shows the frame turned by 180 degrees: pixel
  (x, y) appears at (W - 1 - x, H - 1 - y). The kernel refuses it with
  `EOPNOTSUPP` before the driver when the driver does not declare it can turn
  (`DRV_GPU_DISPLAY_ROTATE_180`); a driver that does refuses it on an output
  lacking `GPU_DISPLAY_ROTATE_180`.
- The kernel does not wait for rendering that writes the frame. The program
  finishes rendering first, or uses `GPU_DISPLAY_PRESENT_SYNC` to wait for a
  fence.

### 5.2 Sequence numbers, adoption and waiting

Each present on a lease, and each commit, is given the next number of a
non-zero increasing count, returned in `sequence`. A number has meaning only
with the lease that returned it; most drivers restart the count with a new lease
(the i915 node does not: its count is one for the output and never goes back),
so a program does not compare numbers across leases.

A frame is **adopted** when the display has taken it to be shown, or a later frame
that replaces it has been adopted. `GPU_DISPLAY_WAIT` with a `sequence` waits
until that number is adopted, at most `timeout_ns` on a driver that waits, and
reports `completed_sequence` (the highest number adopted together with every
lower one, at least `sequence`), the time of that adoption in `present_time_ns`
and the output's `generation`. With `GPU_DISPLAY_VIRTUAL_CLOCK` the time is the
virtual clock's, not a monitor's refresh. A not-yet-adopted sequence gives
`EAGAIN` with a zero timeout and `ETIMEDOUT` when the time runs out; the lease
ending during the wait is `EBUSY`. The usual driver-defined differences: a call
waits at most one second on drivers that wait (ghci, VideoCore, i915, xe while it flips natively and on its external outputs); a driver whose
presents return only once adopted answers at once and ignores `timeout_ns`; the
i915 node answers a number already adopted at once without reading the hardware,
gives `EAGAIN` for a zero `timeout_ns`, and otherwise waits for the armed flip to
latch and fails with `EIO` if it never does (a stuck flip); whether a signal ends
the wait is driver-defined.

Where the call returns is therefore decided by the output. On an output whose
presents return only once adopted, `GPU_DISPLAY_WAIT` for that number answers at
once; on one that returns once the frame is queued for the next refresh boundary,
`GPU_DISPLAY_WAIT` waits. No flag distinguishes the two. A program that must know
its frame is on the display calls `GPU_DISPLAY_WAIT` with the returned number and
a non-zero `timeout_ns` and takes success as adoption. After `ETIMEDOUT` the
output may keep the frame's buffers and refuse the lease's later presents with
`EBUSY`; releasing the lease or closing the open lets them go.

### 5.3 Changing the mode with a present

There is no request that only sets a mode: a program changes an output's mode by
presenting a frame of the new mode's `width`, `height` and `refresh_millihz` (in
Vulkan, a swapchain on another `VkDisplayModeKHR`). A driver sets
`GPU_DISPLAY_ATOMIC_MODE_PRESENT` on an output when it keeps this contract (in
the tree, the nvrtx and venus drivers set it, xe on its external outputs, and
i915 on the external outputs of display 9 and 11 to 13):

1. `GPU_DISPLAY_MODE_ENUMERATE` lists only real timings a present on the output
   can switch to; an output that cannot change timing lists its present mode
   alone.
2. When a present's size and refresh differ from the present mode and match a
   listed mode, the driver changes the timing before showing the frame. A present
   that matches no listed mode fails with `EINVAL` and changes nothing.
3. If the change fails (a clock does not lock, an underflow), the driver tries to
   return to the previous mode and fails the present with `EIO`; `current_width`,
   `current_height` and `refresh_millihz` of a query then say which mode the
   output is in. The i915 node of display 11 to 13 fails it with `ENXIO`; on
   its first output the rest of the lease fails the same way, and the next
   lease lights the previous mode. An external output of display 9 fails it
   with `EIO` after lighting the previous mode again; when that does not light
   either, the output stays dark, later presents fail with `ENXIO`, and a
   release and a new claim try again. Its modes return to the default when the
   lease ends.
4. A mode change is not a topology change: `generation` stays the same.
5. Cursor positions and overlay positions are in pixels of the present mode; the
   GPU does not scale the primary plane. A commit whose primary differs in size
   from the present mode fails with `EINVAL`: only a present changes the mode.
   A program asks for overlay limits again after a mode change.
6. Two refresh rates closer than 0.05 Hz are the same rate.

An output without the flag does not promise that a frame of another size changes
the mode: the driver may show it at its fixed mode or refuse it.

An output without the flag may still list several refresh rates at one size and
change between them when a present asks for a listed one; a present at a rate
not listed is shown at the present rate. When such a change fails, the driver
may withdraw the other rates: it returns to a listed mode, moves `generation`
on, since the set of modes is no longer the one queried (§1), and fails the
present with `ESTALE`.

### 5.4 Scanout routes

`GPU_DISPLAY_CONSTRAINTS` tells which routes a program may use to get a frame to
one generation of an output, before any allocation or import. `flags` is a mask
of `GPU_SCANOUT_COPY` (ordinary storage and a present without BLOB work),
`GPU_SCANOUT_SHARED` (an allocation may be tried for import and presented with
BLOB) and `GPU_SCANOUT_FOREIGN` (in addition, backing from another device may be
imported). Neither of the last two promises that an arbitrary allocation imports.
The reply also gives `formats`, `stride_alignment` and `offset_alignment` (zero
means byte alignment, otherwise a power of two), the `placement` mask
(`GPU_PLACEMENT_DMA32`, `GPU_PLACEMENT_CONTIGUOUS`, `GPU_PLACEMENT_COHERENT`) the
allocation must meet, and `max_dma_address` (zero: the backend exposes no limit).
The kernel checks the reply and fails with `EIO` for unknown bits, a copy route on
a node without `GPU_CAP_RESOURCE` and `GPU_CAP_TRANSFER`, alignments that are not
powers of two, a foreign route without a shared route or an import operation, or
a changed `display_id` or `generation`. A program picks a route once per
swapchain from the constraints of the generation it queried and does not change
it per presentation.

## 6. Display events

A node with `GPU_CAP_DISPLAY_EVENTS` reports changes of its set of outputs (the
kind that advances a `generation`) through `GPU_DISPLAY_EVENTS` and `poll`.

- The driver keeps a per-device sequence number, starting at one and increasing
  per change; a new open has acknowledged nothing and must first do a complete
  query of the outputs.
- `GPU_DISPLAY_EVENTS` without `GPU_DISPLAY_EVENT_ACK` is a query: it returns the
  current `sequence`, and `events` is `GPU_DISPLAY_EVENT_CHANGE` when it is newer
  than the one this open has acknowledged.
- Protocol: query the events and keep `sequence`; re-enumerate the outputs with
  `GPU_DISPLAY_QUERY` (new ids and generations); then acknowledge with
  `GPU_DISPLAY_EVENT_ACK` in `flags` and the kept value in `ack_sequence`. A
  change that happens during re-enumeration leaves the open ready, so it is not
  lost. `ack_sequence` newer than the highest sequence this open received, or
  than the current one, fails with `EINVAL`; an older one is accepted without
  moving the acknowledgement back.
- `poll` with `POLLPRI` reports an unacknowledged change, only for an open that
  can read and only on such a node (`POLLERR` if the snapshot fails).
- The acknowledgement belongs to the open file description. The kernel records an
  observation or acknowledgement only after the reply was copied out. Notifications
  may coalesce or repeat; the sequence is not an output generation.
- `events` also carries `GPU_DISPLAY_EVENT_OVERLAY_LOST` when the driver took
  an overlay picture off by itself since the last reply of this open that
  reported it (not for a commit that hid it: a window's end, a relight, an
  output that went, the overlays given up). The reply consumes it (it needs no
  acknowledgement), it moves no `sequence` and signals no
  `GPU_DISPLAY_FENCE_HOTPLUG` registration, and `poll` with `POLLPRI` reports it
  until a reply did. It asks the lease holder to compose what the overlay
  showed; a later commit may show it again. The i915 and xe nodes raise it.
- The request runs outside the admission, so it works while another thread of the
  same open presents or waits.

`GPU_DISPLAY_FENCE` registers a fence the kernel signals on a display event, for
callers that prefer a descriptor to `poll`. It needs a readable open (`GPU_DISPLAY_FENCE_CANCEL` takes the descriptor). `event` is
`GPU_DISPLAY_FENCE_HOTPLUG` (the node's topology sequence moves past the one read
at registration; needs `GPU_CAP_DISPLAY_EVENTS`, names no display) or
`GPU_DISPLAY_FENCE_REFRESH` (the first refresh boundary of the named output after
registration; needs `GPU_CAP_DISPLAY_CONTROL`; a change to another generation
ends it with `ESTALE`; an output that makes no boundary stays unsignaled until
cancelled). The returned descriptor is an ordinary fence (see
[fences](gpu-submission-and-sync.md#5-fences)); `poll` it for `POLLIN`. Device
withdrawal or failure, or the final close of the open, signal it with `ENODEV`.
An open holds at most `GPU_DISPLAY_FENCE_MAX` (16) unsignaled registrations
(`ENOSPC` beyond). `GPU_DISPLAY_FENCE_CANCEL` withdraws an unsignaled
registration (`ENOENT` if none).

## 7. Refresh boundaries and power

A **refresh boundary** is the instant an output starts a new refresh.
`GPU_DISPLAY_REFRESH` (readable open, no lease, outside the admission) reports
them as a count `sequence` and the time `time_ns` of the latest on the kernel's
monotonic scheduler clock, which advances in 1 ms steps. The count never goes
back and counts boundaries, not calls. `cursor` is a count the program has seen:
zero reports the current count at once; non-zero waits for a boundary with a
count above it. `timeout_ns` is cut to one second per call, so a program that
needs longer calls again; zero with a non-zero `cursor` makes one check and fails
with `ETIMEDOUT` if no boundary after `cursor` has come. A reply with a
non-zero `cursor` and a `sequence` not above it is rejected with `EIO`. The usual
loop passes the last reply's `sequence` as the next `cursor`.

On an output that scans out, a boundary is a frame of the display controller. A
`GPU_DISPLAY_VIRTUAL_CLOCK` output counts ticks of a clock the driver keeps at the
output's refresh rate and says so in the reply's `flags`. An output that does not
scan out makes no boundary and a wait ends with `ETIMEDOUT`; which outputs those
are depends on the driver (for example an output powered off makes none on some
drivers, i915 counts only on its resident output, and an xe external output counts only while it is lit). The output's flag
`GPU_DISPLAY_REFRESH_COUNTER` says it has boundaries.

Other changes are tied to a boundary: a cursor change shows from the next one and
the call does not wait; the planes of one commit show together from one boundary.

`GPU_DISPLAY_POWER` (writable open, this open's lease on the output, names
`display_id` and `generation`) sets `state` to `GPU_DISPLAY_POWER_ON`,
`GPU_DISPLAY_POWER_OFF` or `GPU_DISPLAY_POWER_SUSPEND` (which may equal off). It
writes nothing back and takes the admission. Asking for the state the output
already has succeeds. What off does is driver-defined (black, scanout disabled, or
an eDP panel's light off); the output reports it with `GPU_DISPLAY_POWERED_OFF`.
The end of the lease powers the output on again. A power change is not a topology
change. An output without `GPU_DISPLAY_POWER_CONTROL` is answered by its driver,
usually `EOPNOTSUPP`; an output the open has not leased gives `EBUSY`.

## 8. Cursor

An output with `GPU_DISPLAY_HAS_CURSOR` has a hardware cursor plane (not counted
in `plane_count`) used through the primary lease. All three requests need a
writable open, `lease` (this open's) and the output's `generation`, and write
nothing back. A node whose driver has no cursor operations answers `EOPNOTSUPP`; a
driver may also answer it for an output without the plane.

- `GPU_DISPLAY_CURSOR_SET`: `handle`, `offset`, `width` and `height` (1 to
  `GPU_DISPLAY_CURSOR_MAX`, 64), `stride` (at least `4 * width`, multiple of 4)
  and `format` describe a premultiplied-alpha image in ordinary storage, a blob or
  a scanout allocation of this open; every row lies inside the storage. The driver
  copies the image before returning, so the storage is not borrowed afterwards.
  A shown cursor shows the new image from the next boundary; a hidden one stays
  hidden until the next move. The call can fail with `EBUSY` for a moment even for
  the open's own lease, when every cursor image the hardware has is still named by
  a display list it has not left; nothing changed and it may succeed a refresh
  later.
- `GPU_DISPLAY_CURSOR_MOVE`: shows the cursor with its top-left corner at (`x`,
  `y`) in output pixels (the caller subtracts the hotspot); parts outside the
  output are clipped. It takes effect at the next boundary without waiting, a
  later move before that boundary replaces it, and it shows a hidden cursor. The
  lease must have an image (`EINVAL` otherwise).
- `GPU_DISPLAY_CURSOR_HIDE`: hides the cursor from the next boundary and keeps the
  image. The end of the lease and a device fault hide it too.

## 9. Planes and commits

`GPU_DISPLAY_COMMIT` changes several planes of one leased output at once. Only
drivers with a commit operation support it; in the tree those are the Raspberry
Pi VideoCore display (bcm2711), which has two overlays, the VisionFive 2's
PowerVR node (one overlay), the i915 node's resident output (one NV12
overlay on display 13, see below) and the xe node's panel (one NV12 overlay on
display 20, see below); any other node fails with `EOPNOTSUPP`. The
same holds for `GPU_DISPLAY_OVERLAY_INFO`.

- **Planes.** Plane 0 (`GPU_DISPLAY_PLANE_PRIMARY`) shows the whole output,
  unscaled. Planes 1 to `plane_count - 1` are overlays, at most
  `GPU_DISPLAY_OVERLAY_MAX` (4), so a commit names at most five planes
  (`count` from 1 to 5). Planes not named keep their state; a plane named twice,
  or above `GPU_DISPLAY_OVERLAY_MAX`, is `EINVAL`.
- **States.** `GPU_DISPLAY_PLANE_SHOWN` puts the plane in the displayed list; clear,
  it is hidden and no image is read. `GPU_DISPLAY_PLANE_IMAGE` says the image
  fields name a new image; clear, the plane keeps its image (`handle` zero,
  `wait_fd` -1). The image is a blob or scanout allocation of this open (ordinary
  storage is `EINVAL`), with `format` a `GPU_PIXEL_*` value, `stride` at least
  `4 * width` and a multiple of 4, inside the allocation. Overlay pixels carry
  premultiplied alpha; the primary is opaque.
  `GPU_DISPLAY_PLANE_ROTATE_180` on the shown primary turns it as the present flag
  does (`EINVAL` on an overlay or hidden primary; `EOPNOTSUPP` as for a present).
- **Rectangles.** For a shown plane the source rectangle lies inside the image and
  the destination inside the output, both non-zero. The primary shows the whole
  image unscaled. An overlay may be smaller than the output and scaled within the
  limits `GPU_DISPLAY_OVERLAY_INFO` reports (largest source and destination sizes,
  `GPU_DISPLAY_OVERLAY_SCALE_UP`, `..._SCALE_DOWN_X`, `..._SCALE_DOWN_Y`, and the
  accepted `formats`, for the output's current mode); the limits, scaling and
  formats are per plane, and `GPU_DISPLAY_OVERLAY_SCALE_NV12_ONLY` says that the
  scaling holds for an NV12 picture only (other formats show at their own size).
  A commit within them can still fail with `ENOSPC`. An overlay needs a shown
  primary on VideoCore.
- **Serials.** Each state carries a non-zero `serial` that increases per plane. A
  state at or below the plane's last recorded serial is not recorded and reports
  `GPU_DISPLAY_PLANE_DROPPED` in `result`; a recorded one reports
  `GPU_DISPLAY_PLANE_APPLIED`. A dropped state does not fail the call or stop
  the others: the one exception to all-or-nothing. If the record itself fails,
  nothing is recorded.
- **Fences.** `wait_fd` with `wait_generation` names a fence the image's producer
  signals; the commit waits for every one before recording anything, without the
  admission, and accepts a fence of another GPU node. A fence the driver has not
  taken responsibility for fails at once with `EAGAIN`; a fence in error fails the
  commit with its error. With `GPU_DISPLAY_COMMIT_WAIT` (allowed only with the
  primary named), `signal_fd` with `signal_generation` names a fence of this node
  that is signaled at adoption, or with the error if recording or adoption fails.
  Fences need `GPU_CAP_FENCE`.
- **Borrowing and numbers.** A recorded image is borrowed until a list that does
  not name it is adopted (a later state replaces it or hides the plane, or the
  lease ends); a program does not write it meanwhile, and finishes writing before
  committing it. A commit that records at least one state takes the next number of
  the shared count and returns it in `sequence`; `adopted` is the highest number
  adopted with every lower one at return. Without `GPU_DISPLAY_COMMIT_WAIT` the call
  records and returns (`adopted` may be below `sequence`); with it, it returns after
  a list from this record or a later one is adopted. If nothing was recorded,
  `sequence` is the output's last number.
- **Failure.** `ENOSPC` when the planes would exceed the output's bandwidth or the
  overlay limits, nothing changed. On the Pi 5's VideoCore display a commit (or a
  present) that cannot be recorded for now, because every place for replaced
  images waits for an adoption or other records kept coming, fails with `EAGAIN`,
  nothing changed; the same call a refresh later may succeed (with a
  `signal_fd`, the failed call has signaled that fence with the error, so it is
  reset before it is named again). With
  `GPU_DISPLAY_COMMIT_WAIT` the driver bounds
  the wait for adoption (about 100 ms on VideoCore) and fails with `ETIMEDOUT`; the
  record was already made and is not undone, no result is written back, the output
  keeps every borrowed image, and the lease's later commits and presents fail with
  `EBUSY` until the lease is released or the open closed. If the reply cannot be
  copied out the planes have already been recorded.

**VideoCore (bcm2712, Pi 5).** Plane 1 can show an NV12 picture, scaled to its
destination, below or above the primary; plane 2 shows RGB only, and RGB
overlays show at their own size (a scaled one is `ENOSPC`). The picture is linear
rows as the image descriptor lays it out (the CbCr rows' offset, colour space and
range in `layout_parameter`), with rows of at most 8160 bytes, a multiple of 4;
its source rectangle has an even place and size. A scaled destination is at least
4 pixels on each axis and shrunk at most 16 times. BT.601 is shown as BT.709; a
full-range or BT.2020 picture is `ENOSPC`, as is every picture on an HVS whose
colour-conversion tables could not be loaded, and so is a commit whose planes with
the picture pass the output's bandwidth budget or the HVS's clock (counted from
the shown sizes). A refused picture is composed by the
program (the compositor falls back to drawing the video). The first overlay
reports NV12 and `GPU_DISPLAY_OVERLAY_SCALE_NV12_ONLY` with its scaling where a
page and a 1920x1080 picture fit the output's bandwidth and the HVS's clock.
Plane 1 then takes an NV12 source up to the largest of 4096x2160, 3840x2160,
2560x1440 and 1920x1080 that the budget allows with a page, even larger than
the output (2560x1440 on a 1920x1080 60 Hz output); an RGB picture on it is no
larger than the output or that size. The bandwidth test reads the picture's rows
three times an output row, and has been measured only at 1920x1080 60 Hz. The
HVS of the early Pi 5 boards (C0) is driven by its own plane words and
colour-conversion tables; it has not been verified on real hardware. Where a
video is shown wrong on such a board, the compositor's `--no-overlay` keeps every
video composed (added to its line in `/etc/keiland/session`).

**i915.** The resident output of a display 13 (Alder Lake-P) node has one overlay
plane (`plane_count` 2, `GPU_DISPLAY_HAS_OVERLAYS`) unless the kernel is built with
`I915_DISPLAY_NO_OVERLAYS` or `I915_PRESENT_NO_VSYNC`, or the boot gave it up; the
second output (head) has none (`GPU_DISPLAY_OVERLAY_INFO` on it is `ENOENT`, a
commit on its lease `EOPNOTSUPP`). The overlay shows an NV12 picture of up to
4096 by 4320 luma pixels, in linear rows (a stride of 64-byte units) or in Intel's
Y tiles (`GPU_IMAGE_INTEL_TILE_Y`), described by the descriptor its import
carried: the plane names that descriptor's `stride` and `offset`, the Y half
starts on a page, a Y-tiled CbCr half on a row of tiles. The source is even, at
least 20 by 2; a scaled one at least 16 by 16 shown at least 8 by 8 and shrunk
less than three times each way (`EINVAL` otherwise). It shows under the primary
(`GPU_DISPLAY_PLANE_BELOW`: the primary is then blended over it with its
premultiplied alpha) or over it. Whether the running display carries it (its
buffer, the CD clock, which only xe raises for the overlay and the other
drivers never raise, and the memory bandwidth)
is known only at the commit: `ENOSPC`, nothing changed (a 1080p picture shrunk
to 854 by 480 on the 5330's panel, for one). The primary is never hidden and
shows the whole output from a frame at least its size. A commit, like a present,
waits under the lease for the update before it and returns once its own is armed
(a primary frame scanned out directly waits for its own latch), so `adopted` is
usually below `sequence`; `COMMIT_WAIT` and `GPU_DISPLAY_WAIT` then wait for the
vertical blank. A presentation of the primary alone keeps the overlay. The
driver takes the picture off at the lease's end (before the output holds the
last primary for the next lease) and at the window's end, and raises
`GPU_DISPLAY_EVENT_OVERLAY_LOST` for the latter (section 6). An update that does
not latch keeps every image, refuses the lease's later commits and presents with
`EBUSY`, and gives the overlays up for the boot (later commits naming the overlay
fail with `ENOSPC`). The descriptor's colour space 0 (BT.601) is shown as BT.709
limited range for now, as the compositor's own NV12 composition shows it, since
no producer names the colour space yet.

**PowerVR.** The VisionFive 2's node (the DC8200 display controller) has one
overlay plane. Colour space 0 (BT.601) is shown as BT.709, as i915 and xe do,
so a limited-range picture agrees with what a compositor makes of the same NV12
picture (a compositor composes NV12 as BT.709 limited range); BT.709 and BT.2020
are shown as named, and the full-range flag is honoured. A producer that names
no colour space leaves 0 too, so a picture named BT.601 cannot be told from an
unnamed one and is shown as BT.709 as well.

**xe.** The panel of a display 20 node (display 1; Meteor Lake, Arrow Lake and
Lunar Lake) has one overlay plane (`plane_count` 2, `GPU_DISPLAY_HAS_OVERLAYS`,
`formats` including `GPU_DISPLAY_FORMAT_NV12`) and the driver declares
`GPU_DISPLAY_OVERLAY_BELOW`. It is offered only while all of these hold, and
the query, `GPU_DISPLAY_OVERLAY_INFO` and `GPU_IMAGE_LAYOUTS` for NV12 follow
it as the state changes (a program asks again after a change of the output's
generation or after an `EOPNOTSUPP`):

- the kernel was built with the overlay (the build option `XE_OVERLAY_ENABLE`;
  the default build does not offer it yet, so a program meets `plane_count` 1
  and no NV12 scanout layout there);
- the panel's plane is flipped natively (section 3.1 of
  [the xe driver](../architecture/intel-xe-gpu.md); with the copies there is no
  second plane);
- the driver has not given the overlays up for the boot (the native display
  failing does it, see below);
- no external output is lit (lighting one splits the display buffer in two and
  takes half of it from the panel).

The external outputs have none: `GPU_DISPLAY_OVERLAY_INFO` on one is `ENOENT`,
a commit on its lease `EOPNOTSUPP`; the same answers a commit gets on the panel
while the overlay is not offered (`EOPNOTSUPP`; the info request too).

- **Picture.** An NV12 picture of the overlay's plane (plane 1) is an image with
  a descriptor, as for i915: Tile4 (`GPU_IMAGE_INTEL_TILE_4`) or linear rows,
  at most 4096 by 4320 luma pixels. The plane names the descriptor's `stride`
  and `offset` (the offset on a page); a linear picture's pitch is a multiple of
  64 bytes at least its width, and its CbCr rows follow the Y rows or lie where
  the layout parameter says. The source rectangle starts and ends on even
  coordinates, is at least 20 by 16 and inside the picture; the destination is
  not empty and inside the output. A scaled picture goes through one of the
  pipe's two scalers (the first may shrink in both directions, the second only
  across); a source more than about three times the destination in a direction
  a scaler can shrink is `EINVAL`, and so is a size no scaler takes.
  `GPU_DISPLAY_OVERLAY_INFO` reports the largest source (4096 by 4320), the
  destination as the output's size, scaling up and down and `BELOW`.
  `GPU_IMAGE_LAYOUTS` for NV12 names Tile4 and linear rows as scanout
  (together with sampled and shared) when the question names display 1 and the
  overlay is offered.
- **Stacking.** The picture shows under the primary (`GPU_DISPLAY_PLANE_BELOW`;
  the primary is blended over it with its premultiplied alpha) or over it. The
  primary's state must be shown, cover the whole output unscaled and not be
  `BELOW`; it is never hidden. A commit may name the primary, the overlay or
  both, and all of its states show at one vertical blank. A presentation of the
  primary alone keeps the picture.
- **Colour.** Colour space 0 (BT.601) is shown as BT.709, as i915 does, so the
  picture agrees with what a compositor makes of the same NV12 picture; BT.709
  and BT.2020 are shown as named, and the full-range flag is honoured.
- **`ENOSPC`, nothing changed.** The picture is refused, and the program
  composes it into the primary, when: the display buffer's share of the pipe
  cannot hold the lowest watermark level of the primary and the two halves of
  the picture (a large picture needs more than the part of the buffer the
  panel has, and the part is half after an external output was lit once); the
  memory's slow points (SAGV) would not be kept; the frame buffer compressor is
  running (it compresses the primary's frames and an NV12 plane next to it is
  not allowed; a commit that hides the picture is never refused for this); no
  scaler is free for the scale; a plane's pixel rate is beyond twice the highest
  CD clock the driver can raise the display to (two pixels a clock; where the
  driver cannot change the clock, beyond twice the clock the display runs at
  the commit, and a clock it cannot read is not checked); or the driver has
  no binding left for a new picture (it keeps up to 24 pictures bound and
  frees the one least recently used that no plane reads). The memory
  bandwidth is not checked.
- **Numbers and waits.** A commit that records a state takes the panel's next
  number, the same count a presentation uses. Like a presentation it waits under
  the lease for the update before it to latch and returns once its own update is
  armed (a primary scanned out where it lies waits for its own latch), so
  `adopted` is usually below `sequence`; `COMMIT_WAIT` and `GPU_DISPLAY_WAIT`
  wait for the vertical blank. A session that does not hold the panel's lease
  gets `EBUSY`; a commit of another generation `ESTALE`.
- **Taking the picture off.** The driver takes the picture off by itself and
  raises `GPU_DISPLAY_EVENT_OVERLAY_LOST` (section 6) when an external output is
  about to be lit and when the native display fails (a flip or an update of the
  planes does not latch); after the failure the overlays stay given up for the
  boot (frames are copied from then on, and later commits are `EOPNOTSUPP`). Lighting an external output
  never goes on over a picture: if the picture cannot be taken off, the output
  stays dark and the present fails with `EIO`. The end of the lease takes the
  picture off before the plane goes back to the firmware's framebuffer and
  tells nobody. A commit that hides the picture does not raise the event.

## 10. Legacy whole-frame present

`GPU_PRESENT` (writable open, `GPU_CAP_PRESENT`) shows one complete frame on the
node's display without a lease: ordinary storage (`handle`, `offset`), `width` and
`height` 1 to 4096, `stride` at least `4 * width` with `stride * height` bytes
inside the resource, `format` a `GPU_PIXEL_*` value, and a caller-chosen `frame`
the kernel ignores. The call returns when the driver accepted the image, and the
resource is not borrowed afterwards. It is implemented by the paravirtual
renderer's node of a virtual machine (venus), which copies the image into the
host's image for its first output; it cannot address another output. It excludes
a lease on that output and vice versa (`EBUSY`), and the presenting open keeps the
display reserved until it closes. An invalid `handle` answers `EINVAL`, not
`ENOENT`. Other nodes answer `EOPNOTSUPP`.

## 11. Concurrency

Most requests run under the open's admission (one at a time per open). Display
requests that record or observe without waiting run outside it on a driver that
declares ungated presentation (`DRV_GPU_DISPLAY_UNGATED`): `GPU_DISPLAY_PRESENT`,
`GPU_DISPLAY_WAIT`, the three cursor requests and `GPU_DISPLAY_OVERLAY_INFO`, and
they then pin only the resource they name, and only while the driver callback
runs. `GPU_DISPLAY_COMMIT`, `GPU_DISPLAY_REFRESH`, `GPU_DISPLAY_EVENTS`,
`GPU_DISPLAY_FENCE` and `GPU_DISPLAY_FENCE_CANCEL` always run outside it. An
ungated request still checks the open's and device's recorded failure. The i915
node is ungated but its `GPU_DISPLAY_PRESENT` and `GPU_DISPLAY_COMMIT` still wait,
under the lease, for the flip of the record before them (and a zero-copy frame for
its own flip) before they return, as presentations did under admission; its
adoption wait therefore answers at once.
The xe node is ungated the same way on its panel: a presentation or commit waits
under the lease for the flip or update before it (a frame scanned out where it
lies for its own flip as well) and returns once its own is armed; its adoption
wait does not wait, it answers the highest number whose flip it has seen latch
(`EBUSY` when the open does not hold the lease), and an external output's answers
the number asked about. The cursor requests do not take the lease's lock; they
check the lease under a lock of the cursor's own.
See [the device interface](gpu-interface.md) for the general rules.

## 12. User-visible side effects

- **The first flip moves the text console off the display.** After the first
  successful `GPU_PRESENT`, or a `GPU_DISPLAY_PRESENT`, `GPU_DISPLAY_PRESENT_SYNC`
  or `GPU_DISPLAY_COMMIT` while a lease is held, on any GPU node, the kernel asks
  the text console to stop drawing on the display and release its mapping of the
  boot framebuffer. A failed flip does not trigger it, and neither does a flip
  that arrives after its lease ended. The console's characters then reach only
  the serial line and the log. A board without a display console is unaffected.
- **The text console may come back.** The kernel counts the display leases of the
  whole system (a claim counts from the moment it is asked). When none is left and
  the display has been without one for two seconds, the kernel asks every display
  device whether the boot framebuffer is its own and shown again exactly as it
  was, with no other user of its memory. If exactly one device says so and the
  screen it names is the boot framebuffer, the console maps it again, paints it
  white (black for a quiet console), and draws the text and cursor it kept (a
  quiet console only the black; the text appears when the console is revealed). A claim during the two seconds
  cancels the return, so handing the display from one client to the next does
  not show the console. `KERN_SYSTEM_SHOW_CONSOLE` asks for the return at once
  when no lease is held. If a device cannot say (it has no such operation; one
  device without the operation keeps the console off the display whichever other
  device would answer), is busy or not showing the boot screen, the console stays
  off the display, and the kernel logs the reason once per boot. A device that is
  bringing the boot framebuffer back answers "in progress" instead of busy: the
  kernel waits, logs nothing, and asks again when the device says it is done. A
  device whose GPU has failed is asked like any other, since its display often
  runs apart from the GPU, so a failed GPU does not keep the console off the
  screen; a device being reset or withdrawn is not asked and counts as busy, and
  the kernel asks again once a reset has succeeded. A device that draws the console
  itself, or never shows the boot framebuffer again, answers that the boot
  framebuffer is not its own (venus; ghci too when the boot framebuffer is outside
  its BARs, and it answers busy when it is inside them).
  The i915 display on Gen12 (the resident display) holds the last picture after a
  lease ends and, when the firmware's framebuffer can be scanned out again (it lies
  in the device's aperture and is the boot framebuffer, in the byte order and with
  the rows the plane reads), ends the hold by flipping the plane to it: the question
  of the two seconds ends the hold at once, and the device answers "in progress" to it
  (and to every question until the flip) and asks the core again after the flip; a
  hold that runs out flips there too. The device then says yes while
  the plane shows exactly those pages, and busy during a lease or when the flip is
  refused (the output is then stopped as before). The next lease's first frame
  leaves the framebuffer again. The i915 capture build says yes while no lease is
  held and the boot framebuffer lies in its aperture, as it never touches the
  firmware's display.
  The nvrtx display, on the head the firmware lit with its console kept, leaves a
  lease's mode in place when the lease ends; when the kernel asks and the head
  shows a black frame because the console does not fit that mode, the device puts
  back the mode it took the head over in, with the console, answers "in progress",
  and asks the kernel again when the console is back (once in each time without a
  lease).
  The i915 display of a Gen9 node (the boot framebuffer display, whose plane is
  flipped while a lease runs) lights its built-in panel at the end of a lease if
  the panel is dark, before the plane goes back to the firmware's surface. The
  panel is dark only when a sleep or a mode change did not bring it back on; this
  node has no request that turns the panel off. A panel that cannot be lit is
  logged and the device keeps answering busy.
  The text console's own restart is
  needed too: the PC console and the framebuffer text console of arm64, riscv64
  and mac99 map the boot framebuffer again for it. The boot's splash
  and logo and `/dev/graphics` do not come back. The console never comes back on a
  board where the display driver gave the boot framebuffer's memory away for good
  (`kern_text_end()`).
- **A claim holds the keyboard.** The first claim ends the boot's progress display
  if the board shows one. While any claim exists anywhere in the system, keyboard
  events do not reach the text console. `GPU_DISPLAY_RELEASE` or closing the open
  gives back the hold; the keyboard returns to the console when the last hold ends.
- **When a lease ends** the output shows what the driver leaves: some keep the last
  picture, some blank. The text console draws again only by the rule above, after
  the whole system has been without a lease for the delay and the driver agrees.
  Programs must not rely on the text console coming back.
