# GPU device interface

Status: specification, experimental (GPU ABI version 1)

`/dev/gpuN` is the user API of the kernel GPU framework. A process opens a
node and talks to it with `ioctl`, `poll` and `mmap`. The node exposes a GPU's
rendering and display work to the Vulkan driver (libvulkan), to the Keiland
compositor and to programs that drive the kernel directly. Every node is backed
by one driver; the framework in the kernel validates each request, keeps the
per-open state and passes the request to the driver. The design behind the
interface is in [Graphics and Wayland](../architecture/graphics-and-wayland.md).

This document holds the rules shared by every request: nodes and permissions,
calling conventions, concurrency, the request index, errors, capabilities, the
drivers, and the `hw.gpu.*` sysctl variables. The request families are in:

- [Memory and sharing](gpu-memory-and-sharing.md): resources, blobs, transfers,
  mappings, export and import.
- [Submission and synchronization](gpu-submission-and-sync.md): command
  streams, completion, fences, jobs.
- [Display](gpu-display.md): outputs, leases, presentation, control.

The ABI is experimental. Requests may still be added within version 1, so a
program does not assume that a request exists because its number is in a
header; it reads the capability bits of `GPU_GET_INFO`. A request the node does
not implement, and a request number the kernel does not know, fail with
`EOPNOTSUPP` (not `ENOTTY`). On a build without a GPU driver no `/dev/gpuN`
node exists. The operations a driver implements internally are not user API.

This is zedBSD's own ABI. It is not the Linux DRM interface or FreeBSD's
drm-kmod interface, accepts none of their ioctls and uses none of their
headers. The command stream carried by `GPU_COMMAND` and `GPU_COMMAND_SUBMIT`
uses the command numbers of the Venus protocol's wire format 1 (as shipped in
virglrenderer 1.1.0), so a Venus renderer on a virtual machine's host accepts
the stream; zedBSD's own commands start at a separate number
(`GPU_OP_PROTOCOL_VERSION` in [`gpu-op.h`](../../include/uapi/gpu-op.h)).

## Headers

| Header | Contents |
| --- | --- |
| [`gpu.h`](../../include/uapi/gpu.h) | `GPU_ABI_VERSION`, the base capability bits, size limits, pixel formats, requests 0 to 13 (info, resources, capset, blobs, transfers, commands, present, map, export and import, submit and wait), image layouts (46), device reset (56) and diagnose (57). |
| [`gpu-allocation.h`](../../include/uapi/gpu-allocation.h) | `GPU_CAP_ALLOCATION_SHARE`; requests 14 and 15. |
| [`gpu-fence.h`](../../include/uapi/gpu-fence.h) | `GPU_CAP_FENCE`; requests 16 to 23. |
| [`gpu-display.h`](../../include/uapi/gpu-display.h) | Display capability bits, output flags, formats; requests 24 to 29, 32, 39 to 45, 54, 55, 58. |
| [`gpu-scanout.h`](../../include/uapi/gpu-scanout.h) | Node roles, scanout routes, placement; requests 30, 31, 33. |
| [`gpu-job.h`](../../include/uapi/gpu-job.h) | `GPU_CAP_JOB*`; requests 34 to 38, 49, 50. |
| [`gpu-op.h`](../../include/uapi/gpu-op.h) | Command numbers of the stream. Defines no ioctl. |
| [`gpu-native.h`](../../include/uapi/gpu-native.h) | Records of native compute kernels (the device's properties, the program blob and the dispatch) carried by the stream. Defines no ioctl. |
| [`sysctl.h`](../../include/uapi/sysctl.h) | `HW_GPU_ATTACHING`, `HW_GPU_START`, `HW_GPUTELEMETRY`, `HW_GPU_STAGES`, `HW_GPU_V3D_POOL`. |

Every request number uses ioctl group `G`, built by [`<uapi/ioctl.h>`](../../include/uapi/ioctl.h)
from direction, argument size, group and number. The kernel compares the whole
value, so a number built from a different argument size is an unknown request.
A program must be built with a zedBSD target compiler: a host build takes the
host's `_IO` macros and gets the host's numbers.

## Nodes and permissions

**Names.** A node is `/dev/gpuN`; a newly registered device gets the lowest
number no registered device holds. Numbers follow probe order, so the same GPU
can get a different number after a reboot or a hardware change. A number is
free again only after the device is removed, every open is closed and every
exported resource or allocation descriptor is closed. A node is published as
soon as its driver registers it.

A program that must tell nodes apart, or pair a display node with a render
node, does not compare numbers. `GPU_DEVICE_QUERY` returns `device_id` (the
kernel's identity of the node, never reused while the kernel runs, different
for every node even of one physical GPU), `roles` (`GPU_DEVICE_RENDER`,
`GPU_DEVICE_DISPLAY`) and `companion_id` (a driver's preferred companion node;
every in-tree driver reports 0, meaning no preference). One physical GPU may
publish several nodes, each with its own number, `device_id` and capability
bits.

**Who may open.** The file mode must let the open through first, and then the
GPU framework applies a stricter rule: the caller is the superuser, or its
effective user ID is the node's owner, or it belongs to the node's group while
the node's mode gives the group both read and write. Anyone else, and a caller
without a credential, fails with `EACCES`.

devfs creates a node owned by root, group `video` (ID 44, `GPU_NODE_GROUP`),
mode 0660 (`GPU_NODE_MODE`). So without a graphical login, root and the members
of `video` can open it. While the graphical login runs, the seat manager
(`sessiond`) gives `/dev/gpu0` to `/dev/gpu3` to the seat user and the user's
primary group with mode 0600, and restores root, `video`, 0660 when it stops.
Giving a node away does not take it from a process that has it open.

**Open mode.** The access mode of the `open` is recorded and used for every
request, not later credential changes. `R` below means a readable open
(`O_RDONLY`, `O_RDWR`), `W` a writable open (`O_WRONLY`, `O_RDWR`), `none`
neither. No request needs both. A request refused for its open mode fails with
`EACCES`. `mmap` needs a readable open, and `PROT_WRITE` needs a writable one;
the limit also applies to later `mprotect`.

**A failed device.** After a device fault, requests fail with the error the
driver recorded. Requests that only look at what the open already has still
answer (`GPU_COMMAND_WAIT`, `GPU_JOB_POLICY`, the fence requests other than
`GPU_FENCE_BIND`). Binding a fence to new work fails with `ENODEV`.

A failed device recovers by itself when every open has closed: the next open
resets the hardware through the driver, once. A new open of a failed device
that is still in use, or whose reset failed, fails with `EIO`, except root's.
Root's open then succeeds without a driver session and accepts only
`GPU_DIAGNOSE`, `GPU_DEVICE_RESET` and `close`.

`GPU_DEVICE_RESET` (root only, `EPERM` otherwise) resets a device that is still
in use: it tells every other open that the device is lost (their requests fail
with `ECANCELED`, `poll` reports `POLLERR`), waits for them to close (at most
`wait_ms`, default `GPU_DEVICE_RESET_WAIT_MS`, longest
`GPU_DEVICE_RESET_WAIT_MAX_MS`), resets the hardware, and gives the asking open
a fresh driver session. The asking open must hold nothing on the device. The
request fails with `ENOTSUP` for a device that cannot reset and `EBUSY` while
another reset runs; otherwise `result` carries the reset's own result. An open
that arrives during a reset waits for it (interruptibly). `GPU_DIAGNOSE` reads
a driver-defined report (state, firmware image, screen capture) into a buffer,
like a file read at an offset; the report kinds are named by the driver's own
header, and a kind with `GPU_DIAGNOSE_ROOT` is root's only (`ENOTSUP` when the
driver has no reports).

## Calling conventions

**Requests.** Every request is `ioctl(fd, REQUEST, &argument)` with one
fixed-width structure and no embedded pointers except fields documented as
addresses. Layouts are identical on ILP32 and LP64.

**Version and size.** A top-level argument begins with `version`
(`GPU_ABI_VERSION`, 1) and `size` (the size of the structure, the `Bytes` column
below). A mismatch fails with `EINVAL` before any driver sees the request.
Exceptions: `GPU_COMMAND_SUBMIT_SYNC` and `GPU_DISPLAY_PRESENT_SYNC` carry the
header in their nested submit or present structure; `struct
gpu_blob_create_placed` starts with a `struct gpu_blob_create` whose `size` is
64 (the outer size); `struct gpu_display_plane_state` and `struct
gpu_placement` have no header; the image and allocation descriptors carry their
own `version` and `size`.

**Input, output and zero fields.** Fields the kernel fills (handles,
identities, sequences, results) and reserved fields must be zero on input;
a nonzero value fails with `EINVAL`. Where a request returns a file descriptor
the field is -1 on input; an absent dependency is descriptor -1 with
generation 0.

**Failure.** A request returns 0 on success; on failure `ioctl` returns -1 with
`errno`. The kernel copies the argument in, validates it, acts, and copies the
reply out only after success, so a caller must not read output fields after a
failure. A few requests copy a result out before a later step that can still
fail; their sections say so.

**Handles and identities.** The 64-bit handles are local to the open file
description. A handle that is zero, destroyed, or created by another open
fails with `EINVAL`. Handles, sequences and device identities come from one
kernel counter and are never reused. An unknown or consumed command sequence
fails with `ENOENT`. A fence is named by a descriptor and a generation: a bad
descriptor is `EBADF`, a descriptor that is not a fence `EINVAL`, a fence of
another device `EXDEV`, an old generation `ESTALE`.

**Pixel formats.** `GPU_PIXEL_BGRA8888` (1) and `GPU_PIXEL_RGBA8888` (2) are
values in the format field of presents, cursor images, plane states and image
descriptors. `GPU_DISPLAY_FORMAT_*` are the matching mask bits (1 and 2) a
display or scanout route reports in `formats`.

## Concurrency, blocking and poll

**Admission.** Each open has one admission. The resource, blob, transfer,
mapping, export/import, command, present and most display requests take it, so
on one open they run one at a time. These run outside it and may run in
parallel with each other and with an admitted request: the job requests
(`GPU_JOB_RESERVE`, `_COMMIT`, `_CANCEL`, `_CAPACITY`, `_POLICY`, `_RETIRE`),
`GPU_COMMAND_WAIT`, `GPU_DISPLAY_EVENTS`, `GPU_DISPLAY_REFRESH`,
`GPU_DISPLAY_COMMIT`, `GPU_DISPLAY_FENCE`, `GPU_DISPLAY_FENCE_CANCEL`, the six
fence requests, and the wait phase of the two `_SYNC` requests. On drivers that
record a display frame without waiting for its adoption (ghci and the
Raspberry Pi display node), `GPU_DISPLAY_PRESENT`, `_WAIT`, the cursor requests
and `GPU_DISPLAY_OVERLAY_INFO` also run outside admission. A request that needs
admission while another thread holds it waits interruptibly (`EINTR`); the wait
also ends with the device's or open's recorded error, or `ENODEV`.
`O_NONBLOCK` has no effect on any GPU request.

**Opens share the device, not state.** Each open has its own resource table,
completion records and fence bindings. Two opens of one node share the
hardware, device-wide faults, the driver's job-queue capacity and the display
(a lease belongs to one open at a time). Capabilities an open exports
(descriptors from export, allocation export and fence create) work in other
opens and processes. A resource or allocation descriptor keeps the device from
recovering or being removed until closed; a fence descriptor does not.

**Waits.** Requests with a `timeout_ns` field (`GPU_COMMAND_WAIT`,
`GPU_FENCE_WAIT`, `GPU_JOB_CAPACITY`, `GPU_DISPLAY_WAIT`,
`GPU_DISPLAY_REFRESH`): 0 only observes (`EAGAIN` if not ready), a finite value
waits then fails with `ETIMEDOUT`, `UINT64_MAX` waits until the condition.
Display waits are capped (one second for `GPU_DISPLAY_REFRESH` and for the
display wait of the drivers that wait); a present on a driver that waits for
adoption fails with `ETIMEDOUT` if the frame is not adopted in the driver's
bound. `GPU_DISPLAY_EVENTS` never waits. There is no request that cancels a
wait: a signal ends it with `EINTR`, restarted with the full time if the
handler has `SA_RESTART`. An interrupted or timed-out request leaves the open's
state as it was. `close` from another thread does not end a wait.

**Closing.** When the last reference to the open file description goes away,
the kernel stops new work, withdraws uncommitted job reservations, lets
committed jobs finish, ends fences still bound with the open's recorded error
(`ENODEV` if none), destroys every resource and closes the driver session. A
display lease ends with the open (after the driver's close, the core counts it
gone); a claimed lease keeps the text console off the display until released or
closed.

**poll.** All events are level-triggered; failure events are reported whatever
the caller asked for.

| Event | When |
| --- | --- |
| `POLLIN`, `POLLRDNORM` (if requested) | The open has a complete, unconsumed completion record. |
| `POLLPRI` | Requested, open readable, node has `GPU_CAP_DISPLAY_EVENTS`, and the topology sequence is above the one acknowledged with `GPU_DISPLAY_EVENTS`. |
| `POLLERR` | The device or this open has failed (or the topology sequence cannot be read). |
| `POLLERR`, `POLLHUP` | The device has been withdrawn. |

A fence descriptor polls separately: `POLLIN` when it is not pending,
`POLLERR` when it failed.

## Request index

`Cap` is the capability bit the kernel always checks (`and` means both; `none`
means no bit is checked in every case, but some flags or conditions can still
be refused). A request whose node lacks a bit fails with `EOPNOTSUPP`. The
display requests (except `GPU_DISPLAY_PRESENT_SYNC`), `GPU_DISPLAY_EVENTS`,
`GPU_DISPLAY_REFRESH` and the fence requests check the capability before the
open mode; the others check the open mode first. Sizes were taken from the
headers.

| Request | Nr | Argument | Bytes | Open | Cap | Family |
| --- | ---: | --- | ---: | --- | --- | --- |
| `GPU_GET_INFO` | 0 | `gpu_info` | 56 | none | none | here |
| `GPU_RESOURCE_CREATE` | 1 | `gpu_resource_create` | 32 | W | `RESOURCE` | memory |
| `GPU_RESOURCE_DESTROY` | 2 | `gpu_resource_destroy` | 16 | W | none | memory |
| `GPU_GET_CAPSET` | 3 | `gpu_capset` | 280 | none | `CAPSET` | here |
| `GPU_BLOB_CREATE` | 4 | `gpu_blob_create` | 40 | W | `BLOB` | memory |
| `GPU_RESOURCE_READ` | 5 | `gpu_transfer` | 40 | R | `TRANSFER` | memory |
| `GPU_RESOURCE_WRITE` | 6 | `gpu_transfer` | 40 | W | `TRANSFER` | memory |
| `GPU_COMMAND` | 7 | `gpu_command` | 24 | W | `COMMAND` | submission |
| `GPU_PRESENT` | 8 | `gpu_present` | 48 | W | `PRESENT` | submission |
| `GPU_RESOURCE_MAP` | 9 | `gpu_resource_map` | 32 | R | `MAPPING` | memory |
| `GPU_RESOURCE_EXPORT` | 10 | `gpu_resource_export` | 88 | W | `SHARE` | memory |
| `GPU_RESOURCE_IMPORT` | 11 | `gpu_resource_import` | 96 | W | none | memory |
| `GPU_COMMAND_SUBMIT` | 12 | `gpu_command_submit` | 40 | W | `NOTIFICATION` | submission |
| `GPU_COMMAND_WAIT` | 13 | `gpu_command_wait` | 32 | R | `NOTIFICATION` | submission |
| `GPU_ALLOCATION_EXPORT` | 14 | `gpu_allocation_export` | 184 | W | `ALLOCATION_SHARE` | memory |
| `GPU_ALLOCATION_IMPORT` | 15 | `gpu_allocation_import` | 192 | W | `ALLOCATION_SHARE` | memory |
| `GPU_FENCE_CREATE` | 16 | `gpu_fence_create` | 32 | W | `FENCE` | submission |
| `GPU_FENCE_QUERY` / `_WAIT` | 17, 18 | `gpu_fence_state` | 40 | R | `FENCE` | submission |
| `GPU_FENCE_RESET` / `_SIGNAL` | 19, 20 | `gpu_fence_state` | 40 | W | `FENCE` | submission |
| `GPU_FENCE_BIND` | 21 | `gpu_fence_bind` | 32 | W | `FENCE` | submission |
| `GPU_COMMAND_SUBMIT_SYNC` | 22 | `gpu_command_submit_sync` | 64 | W | `FENCE` and `NOTIFICATION` | submission |
| `GPU_DISPLAY_PRESENT_SYNC` | 23 | `gpu_display_present_sync` | 104 | W | `FENCE` and `DISPLAY` | display |
| `GPU_DISPLAY_QUERY` | 24 | `gpu_display_info` | 152 | R | `DISPLAY` | display |
| `GPU_DISPLAY_MODE` | 25 | `gpu_display_mode` | 48 | R | `DISPLAY` | display |
| `GPU_DISPLAY_CLAIM` | 26 | `gpu_display_claim` | 32 | W | `DISPLAY` | display |
| `GPU_DISPLAY_RELEASE` | 27 | `gpu_display_release` | 16 | W | `DISPLAY` | display |
| `GPU_DISPLAY_PRESENT` | 28 | `gpu_display_present` | 80 | W | `DISPLAY` | display |
| `GPU_DISPLAY_WAIT` | 29 | `gpu_display_wait` | 56 | R | `DISPLAY` | display |
| `GPU_DEVICE_QUERY` | 30 | `gpu_device_info` | 40 | none | none | memory |
| `GPU_DISPLAY_CONSTRAINTS` | 31 | `gpu_scanout_constraints` | 56 | none | `DISPLAY` | display |
| `GPU_DISPLAY_EVENTS` | 32 | `gpu_display_events` | 40 | R | `DISPLAY_EVENTS` | display |
| `GPU_BLOB_CREATE_PLACED` | 33 | `gpu_blob_create_placed` | 64 | W | `BLOB` | memory |
| `GPU_JOB_RESERVE` | 34 | `gpu_job_reserve` | 40 | W | `JOB` | submission |
| `GPU_JOB_COMMIT` / `_CANCEL` | 35, 36 | `gpu_job_action` | 24 | W | `JOB` | submission |
| `GPU_JOB_CAPACITY` | 37 | `gpu_job_capacity` | 48 | none | `JOB_CAPACITY` | submission |
| `GPU_JOB_POLICY` | 38 | `gpu_job_policy` | 40 | none | `JOB` | submission |
| `GPU_DISPLAY_POWER` | 39 | `gpu_display_power` | 32 | W | `DISPLAY` and `DISPLAY_CONTROL` | display |
| `GPU_DISPLAY_REFRESH` | 40 | `gpu_display_refresh` | 56 | R | `DISPLAY_CONTROL` | display |
| `GPU_DISPLAY_CURSOR_SET` | 41 | `gpu_display_cursor_image` | 64 | W | `DISPLAY` | display |
| `GPU_DISPLAY_CURSOR_MOVE` | 42 | `gpu_display_cursor_move` | 40 | W | `DISPLAY` | display |
| `GPU_DISPLAY_CURSOR_HIDE` | 43 | `gpu_display_cursor_hide` | 32 | W | `DISPLAY` | display |
| `GPU_DISPLAY_COMMIT` | 44 | `gpu_display_commit` | 552 | W | `DISPLAY` | display |
| `GPU_DISPLAY_OVERLAY_INFO` | 45 | `gpu_display_overlay_info` | 56 | R | `DISPLAY` | display |
| `GPU_IMAGE_LAYOUTS` | 46 | `gpu_image_layouts` | 288 | none | none | memory |
| `GPU_JOB_SUBMIT` | 49 | `gpu_job_submit` | 56 | W | `JOB` and `COMMAND` | submission |
| `GPU_JOB_RETIRE` | 50 | `gpu_job_retire` | 32 | R | `JOB` | submission |
| `GPU_DISPLAY_FENCE` | 54 | `gpu_display_fence` | 40 | R | `DISPLAY_EVENTS` or `DISPLAY_CONTROL` | display |
| `GPU_DISPLAY_FENCE_CANCEL` | 55 | `gpu_display_fence_cancel` | 16 | R | `DISPLAY_EVENTS` or `DISPLAY_CONTROL` | display |
| `GPU_DEVICE_RESET` | 56 | `gpu_device_reset` | 32 | none | none (root) | here |
| `GPU_DIAGNOSE` | 57 | `gpu_diagnose` | 64 | none | none | here |
| `GPU_DISPLAY_EDID` | 58 | `gpu_display_edid` | 544 | R | `DISPLAY` | display |

`GPU_RESOURCE_DESTROY` is available on a node with `RESOURCE` or `BLOB` and on
a node whose display imports foreign images; `GPU_RESOURCE_IMPORT` needs
`SHARE` or such a display; both therefore show `none`.

## Errors

Each request's family document lists its own errors; the values below mean the
same thing across the interface. A driver may return other values from its own
operations; the kernel passes them through.

| Error | Meaning |
| --- | --- |
| `EINVAL` | Malformed request: wrong `version` or `size`; a reserved or output field nonzero; unknown flag or flag combination; value out of range; a resource handle that is zero, unknown, destroyed or another open's. |
| `EOPNOTSUPP` | The kernel or node does not provide the request: unknown request number, missing capability bit, missing driver operation, or a flag or format the node cannot do. `ENOTSUP` is the same value. |
| `EACCES` | The open lacks the access mode the request needs. |
| `EPERM` | The open does not own the object it acts on (a fence binding owned by a job); root-only requests by others. |
| `EBADF` | A descriptor in the argument is not an open descriptor of the caller, or not a GPU kernel handle. |
| `ENOENT` | A completion sequence names no record of this open. |
| `ESTALE` | A generation is not current (fence reset, display generation changed); read the state and try again. |
| `EXDEV` | The object belongs to another device. |
| `EBUSY` | The object is in use (a mapped resource cannot be destroyed; a fence generation already has a producer; a display lease is held by another open). |
| `EALREADY` | The job is already committed or finished. |
| `EAGAIN` | The request would wait and was told not to, or no record or binding is free. State unchanged. |
| `ETIMEDOUT` | A finite wait expired or reached its cap; also recorded as the error of an open whose supervised job missed its deadline. |
| `EINTR` | A signal ended an interruptible wait; the request did nothing. |
| `ENODEV` | The device was withdrawn or the open is closing. |
| `EIO` | The device or open has failed and returns its recorded error; or a driver reply broke the request's contract. |
| `ENOMEM`, `ENOSPC` | Out of kernel memory; the open already holds `max_resources` resources. |
| `EMFILE`, `ESRCH` | No free descriptor for the returned capability; the thread has no descriptor table. |
| `E2BIG` | A command stream is larger than `GPU_COMMAND_MAX`. |
| `EOVERFLOW` | A counter or limit is exhausted. |
| `EFAULT` | An address in the argument cannot be read or written. |

## Capabilities

`GPU_GET_INFO` returns `capabilities`, `max_resources` (resources one open can
hold; `UINT32_MAX` for no count limit), `max_resource_bytes` (largest single
resource) and `driver_name` (at most 31 characters). The caller sets only
`version` and `size`.

| Bit | Value | Requests it enables |
| --- | ---: | --- |
| `GPU_CAP_RESOURCE` | 1 | `GPU_RESOURCE_CREATE` (storage resources). |
| `GPU_CAP_CAPSET` | 2 | `GPU_GET_CAPSET`. |
| `GPU_CAP_BLOB` | 4 | `GPU_BLOB_CREATE`, `GPU_BLOB_CREATE_PLACED`. |
| `GPU_CAP_TRANSFER` | 8 | `GPU_RESOURCE_READ`, `GPU_RESOURCE_WRITE`. |
| `GPU_CAP_COMMAND` | 16 | `GPU_COMMAND`. |
| `GPU_CAP_PRESENT` | 32 | `GPU_PRESENT` (separate from `DISPLAY`). |
| `GPU_CAP_MAPPING` | 64 | `GPU_RESOURCE_MAP` and `mmap`. |
| `GPU_CAP_DISPLAY` | 128 | The display requests, subject to driver operations. |
| `GPU_CAP_SHARE` | 256 | Resource export and import; `GPU_BLOB_SHAREABLE`. |
| `GPU_CAP_NOTIFICATION` | 512 | `GPU_COMMAND_SUBMIT`, `GPU_COMMAND_WAIT`, completion `POLLIN`. |
| `GPU_CAP_ALLOCATION_SHARE` | 1024 | Allocation export and import. |
| `GPU_CAP_FENCE` | 2048 | The fence requests and the two `_SYNC` requests. |
| `GPU_CAP_DISPLAY_EVENTS` | 0x1000 | `GPU_DISPLAY_EVENTS`, `POLLPRI`. |
| `GPU_CAP_JOB` | 0x2000 | Job reserve, commit, cancel, policy, retire, submit. |
| `GPU_CAP_JOB_CAPACITY` | 0x4000 | `GPU_JOB_CAPACITY`. |
| `GPU_CAP_DISPLAY_CONTROL` | 0x8000 | `GPU_DISPLAY_POWER`, `GPU_DISPLAY_REFRESH`. |
| `GPU_CAP_HOST_BLOB` | 0x10000 | Cached system memory for `GPU_BLOB_HOST` blobs. Not required: without it the kernel clears the flag. |
| `GPU_CAP_IMAGE_LAYOUTS` | 0x20000 | Set by the kernel when the driver names its own image layouts. |
| `GPU_CAP_JOB_SUBMIT`, `GPU_CAP_JOB_RETIRE` | 0x40000, 0x80000 | Set by the kernel with `GPU_CAP_JOB`: `GPU_JOB_RETIRE` always, `GPU_JOB_SUBMIT` when the node has `COMMAND` and runs a job's stream at once. |

Rules:

1. The bits returned are the driver's report limited to the mask the node
   registered, plus the bits the kernel derives. A driver may report fewer bits
   than it registered, never more.
2. The bits do not change during a node's life. A node that disappears and
   reappears is a new registration and may differ; open it and ask again.
3. Registration is refused for inconsistent masks: `JOB` without
   `NOTIFICATION`, `JOB_CAPACITY` without `JOB`, `SHARE` or
   `ALLOCATION_SHARE` without `BLOB`, `MAPPING` without `RESOURCE` or `BLOB`,
   `DISPLAY_EVENTS` or `DISPLAY_CONTROL` without display operations. A program
   can rely on these implications.
4. A set bit does not promise every guarded request succeeds: a driver may lack
   the operation (a display without a cursor plane fails the cursor requests
   with `EOPNOTSUPP`; read the output's flags). A Venus node (a virtual
   machine's GPU) reports `JOB` and `JOB_CAPACITY` always. Its job
   reservation works when the host's capset reports strict queue completion
   (the paired profile) and also on every other host (the stock Venus profile
   below), where a job completes when the host retires its fence.
5. libvulkan uses a node for native Vulkan only if it has `CAPSET`, `BLOB`,
   `TRANSFER`, `COMMAND`, `MAPPING`, `JOB` and `JOB_CAPACITY`, and uses
   `NOTIFICATION` for queued submission.

### Capability set 4

`GPU_GET_CAPSET` returns a payload of up to `GPU_CAPSET_MAX` (256) bytes chosen
by `capset_id` and `capset_version`. The caller sets `capacity` (1 to 256) and
leaves `bytes` 0; the driver fills `data` and `bytes`; bytes after `bytes` are
zero. The kernel does not interpret the selectors. Every driver has one capset,
id 4 version 0, and any other id or version fails (`ENOTSUP`, `EOPNOTSUPP` on
Venus). A `capacity` smaller than the payload fails (`EINVAL`; `EMSGSIZE` on
Venus), except that nvrtx, powervr and bcm2711 return the 168-byte form when
`capacity` is 168 to 175; libvulkan passes 256.

Capset 4 describes the renderer behind the command stream. It is defined here
and read by libvulkan. All words are little-endian 32-bit.

| Offset | Field | Meaning |
| ---: | --- | --- |
| 0 | `wire_version` | Command stream wire format; libvulkan accepts only 1. |
| 4 | `xml_version` | Vulkan registry version the stream was generated from, `VK_MAKE_VERSION` encoding; libvulkan accepts 1.3.269 (0x0040310d) or any later one, with no upper bound. Native drivers write 1.3.269. |
| 8..151 | renderer data | A VM host's renderer data (Venus copies it); zero on native drivers. |
| 152 | `timelines` | Nonzero if the renderer completes work on timelines; libvulkan rejects 0. |
| 160 | `vendor_magic` | `0x5a424453` (stored bytes `S D B Z`), present when `bytes` is 168 or 176. |
| 164 | `vendor_flags` | Bits below; libvulkan acts only on exact combinations. |
| 168 | `native_magic` | `0x5a4e4154` (bytes `T A N Z`), present when `bytes` is 176. |
| 172 | `native_flags` | Bits below; unknown bits are ignored. |

libvulkan accepts a node only when `bytes` is at least 156, `wire_version` is
1, `xml_version` is at least 1.3.269 and `timelines` is not 0. An older value
(1.3.252, upstream 1.0.x) is refused: the library's commands are within the
1.3.269 set only.

Vendor flags: `OPAQUE` (1) allocations share by an opaque descriptor;
`STRICT_QUEUE` (2) a native fence completes only when the work succeeded;
`QUIESCE` (4) the renderer can prove a session's work has retired so one
session can be stopped without failing the others; `HOST_SCANOUT` (8) the
display may use renderer images directly. libvulkan reads exact values: 1, 3,
7 or 15 select the opaque-descriptor external memory type; 3, 7 and 15 give a
strict queue; 7 and 15 give quiescence. When the vendor word is present, a native Vulkan
device needs 7 or 15, `bytes` 168 or 176 and the node's `JOB` and `JOB_CAPACITY`
bits, and any other value leaves the `BLOB_FD` default and no native device.
When the vendor word is absent (any `bytes`) the stock Venus profile below
decides. Every native driver reports vendor flags 7.

Stock Venus profile: a record whose `bytes` is 156 or 160, or whose
`vendor_magic` is absent or not `0x5a424453`, describes an unmodified
virglrenderer Venus renderer. libvulkan then uses the node for native Vulkan
under these terms: the `xml_version` is at least 1.3.269; there is no vendor
word, so the `BLOB_FD` external memory type stays; a job completes when the
host retires its fence, which is not a proof that the work succeeded;
there is no quiescence, so the driver never sends the private stop packet
and stopping a session waits for the session's queued descriptors and for an
empty standard fence (the same fence-and-ring-index request a job marker uses)
on each timeline the session reserved a job on, which the host retires after
the work that came before it on that timeline; the display is the ordinary
copied one (`copy_display`), never the renderer's images. A paired record
(vendor flags 7 or 15) keeps its own terms. Of the paired records, flags 15
(`HOST_SCANOUT`) is the only one whose display uses the renderer's own scanout
memory (host scanout); the others are shown by a copy, except a record whose
`xml_version` is 1.3.269 (the Linux pair), which shares the scanout memory
with the display as it always has. A stock record with a nonzero `use_guest_vram`
word (offset 156 of a 160-byte record) is refused: its blobs would not be host
memory.

Native flags: `VIDEO_DECODE_H264` (1), `SYNC_COMMAND` (2, `GPU_COMMAND` runs at
once on the calling thread, so libvulkan sends commands with it first when the
node also has `NOTIFICATION`), `VIDEO_DECODE_H265` (4), `CORE11_QUERIES` (8),
`CORE12_QUERIES` (16), `VIDEO_ENCODE_H264` (32), `NATIVE_COMPUTE` (64, the
node takes compute kernels already built for its instruction set,
`VK_ZEDBSD_native_compute`). Without the native suffix
libvulkan assumes the Vulkan 1.1 and 1.2 queries are answered (as a Venus host
does) and no video queue families. Which bits each driver sets and whether it
returns the 168- or the 176-byte form differs by driver and hardware.

## Drivers and node kinds

Nine kernel drivers publish nodes, each built when its driver option is
enabled for the platform. Six publish one node per GPU that renders and
displays (an xe node whose device's display could not be taken over renders only); bcm2711, mali and powervr publish a display node and a render node
per GPU. The capability bits decide what a node offers at run time.

| Driver | Hardware | Nodes | Display behaviour |
| --- | --- | --- | --- |
| amdrdna | AMD RDNA | One. | One output, one plane, hardware cursor; power control and refresh counter. The Vulkan executor and the display can each be turned off at boot. |
| bcm2711 | Raspberry Pi 4 and 5 (V3D, HVS) | Render (V3D); display (HVS) | The display node shows the one mode the firmware lit, with primary and two overlay planes (`GPU_DISPLAY_HAS_OVERLAYS`). The Raspberry Pi 5 can hold the GPU start until root writes `hw.gpu.start`. |
| ghci | PCIe GPU with the GPU Host Controller Interface | One. | One output, one plane; a frame's adoption is waited by the core. Built only when its driver option is on. |
| i915 | Intel | One per GPU; a variant for firmware-owned displays (boot framebuffer). | Several outputs (the resident one plus connectors). Frames flip, or copy on the boot-framebuffer variant. |
| mali | Arm Mali (ODROID-C5) | Render; display on the boot framebuffer | One output in the loader's mode. Built only when its driver option is on. |
| nvrtx | NVIDIA RTX | One. | One output, the head the firmware lit; mode changes with EDID. |
| powervr | Imagination PowerVR (VisionFive 2) | Render; display (DC8200) on the boot framebuffer | One output in the loader's mode. |
| venus | QEMU's virtual GPU | One per virtual GPU. | One output per virtual output; mode and image change in one step; virtual refresh clock. |
| xe | Intel Meteor Lake, Arrow Lake and Lunar Lake | One per GPU. | The panel the firmware lit (display 1), in the firmware's mode or, on display 20, at the other refresh rates its EDID names at the same clock (a present at one changes it), with no EDID. On display 20 the firmware's plane is flipped natively: FIFO without tearing, refresh boundaries from the pipe's frame counter, shared frames scanned out where they lie (linear or Tile4), a hardware cursor (`HAS_CURSOR`) and power control of the panel's light (`POWER_CONTROL`), the light also a backlight device, and, in a kernel built with the overlay plane (the build option `XE_OVERLAY_ENABLE`, off in the default build), one NV12 overlay plane (`HAS_OVERLAYS`, `plane_count` 2, `GPU_DISPLAY_COMMIT`, `GPU_DISPLAY_OVERLAY_INFO`) shown under or over the desktop, offered while no external output is lit and refused with `ENOSPC` when the display buffer, the memory's slow points, the frame buffer compressor or the scalers cannot carry the picture ([display](gpu-display.md) section 9); otherwise, or after a flip fails, frames are copied by the CPU into the firmware's framebuffer at 60 Hz with a virtual refresh clock and no cursor. Shared or copied (`GPU_SCANOUT_SHARED`, `GPU_SCANOUT_COPY`). On display 20 every external port the VBT names is one more output (display 2 on, connected or not): hotplug from a poll of the ports' live status moves its generation and the device's event sequence (`GPU_CAP_DISPLAY_EVENTS`), `GPU_DISPLAY_EDID` returns the sink's EDID, and the modes are those DisplayPort 8b/10b SST (to HBR3) or HDMI TMDS (to 600 MHz, scrambled above 340) carry at the CD clock the firmware left. A claim writes nothing; the lease holder's first frame lights the output on pipe B in the mode the frames pick (`ATOMIC_MODE_PRESENT`), and the release, the holder's exit or an unplug turns it dark. One external output is lit at a time (the others are `LIMITED` while one is claimed); its frames are flipped to where they lie when shared (linear, or Tile4 through a display page table) or copied, with refresh boundaries from pipe B, and no cursor, overlay or power control. A device whose framebuffer cannot be taken over is held, and its node, rendering only, is published when root writes `hw.gpu.start` ([Intel xe GPU driver](../architecture/intel-xe-gpu.md)). Blobs are shared between the opens of the node (`SHARE`, and `ALLOCATION_SHARE` for an export without an image, as a video decoder's pictures) in linear rows or, for 32-bit RGB, Tile4 (`GPU_IMAGE_LAYOUTS` lists Tile4 only when neither drawing nor sampling is asked for), and the video decoder's NV12 pictures in Tile4 and then linear rows (sampled and shared, and scanout on the panel's display while it offers its overlay plane); a scanout import from the same node is an ordinary import on a node with the display and refused (`ENOTSUP`) on one without. Its capset is the 176-byte form with vendor flags 7 and the Vulkan 1.1 and 1.2 queries. On a device whose media GT has its first video engine (Lunar Lake) the native flags also name H.264 and H.265 decode (bits 1 and 4) and H.264 encode (bit 32), and libvulkan then offers a video queue family (family 1, one queue, decode and encode); a device without that engine offers no video, and none of the three bits is set ([Vulkan Video](vulkan-video.md)). Built only when its driver option is on. Its reports (`GPU_DIAGNOSE`) are in [`<uapi/xe.h>`](../../include/uapi/xe.h). |

Render/display pairs: a display node has `GPU_CAP_DISPLAY` and none of the
rendering bits, and `GPU_DEVICE_QUERY` reports only `GPU_DEVICE_DISPLAY`; the
render node reports only `GPU_DEVICE_RENDER`. Since `companion_id` is 0 in every
driver today, a program reads `roles` and `device_id` of every node and asks
the display node for `GPU_DISPLAY_CONSTRAINTS` to see which routes its frames
can take (`GPU_SCANOUT_SHARED`, `GPU_SCANOUT_COPY`, `GPU_SCANOUT_FOREIGN`). The
three display nodes (bcm2711, mali, powervr) report all three routes with
4-byte stride and offset alignment. mali and powervr import only a linear
packed 4-byte image exported by their render node; bcm2711 additionally
requires contiguous placement and a DMA address below 1 GiB. Any other image is
refused and the swapchain copies its frames through ordinary storage.
A node that does both jobs answers only
`GPU_SCANOUT_SHARED` and `GPU_SCANOUT_COPY`.

The core moves the text console off the display at the first flip any node
accepts. When no lease is left in the system for two seconds the core asks the
display drivers (the optional `console_surface` display operation) whether the
boot framebuffer is shown again as it was, and gives the display back to the
console if exactly one says so; see
[the display ABI](gpu-display.md#12-user-visible-side-effects). A program must
not count on the text console coming back.

The `/usr/sbin/gpu` command ([`userland/base/gpu/`](../../userland/base/gpu/)) is
root's tool for these nodes: it lists nodes and capabilities, shows each
display and a render node's Vulkan, OpenGL and video support, changes a
display's mode through the desktop session, and resets a GPU and reads its
driver reports (it uses `GPU_DEVICE_RESET` and `GPU_DIAGNOSE`).

## Sysctl variables

Defined in [`sysctl.h`](../../include/uapi/sysctl.h), read through `sysctl(3)`
or the `sysctl` command, not part of the `/dev/gpuN` interface. Reading needs no
privilege; a write to a read-only variable fails with `EPERM`.

| Name | Type | Meaning |
| --- | --- | --- |
| `hw.gpu.attaching` | `uint32_t`, read-only | Devices a driver has attached but has not yet published a node for or given up on. |
| `hw.gpu.start` | `uint64_t` | Read: devices a driver holds back for a start root asks for. Write 1 (superuser only) starts them. |
| `hw.gputelemetry` | header plus entries, read-only | Per-GPU work counters. |
| `hw.gpu.powervr.stages` | string, at most 256 bytes, read-only | How far the PowerVR driver has come since boot; `ENOENT` without the driver. |
| `hw.gpu.v3d.pool` | string, at most 128 bytes, read-only | The Raspberry Pi GPU driver's buffer pool: size, taken now, most ever taken and longest free run, and the converted texture copies its renderer keeps (from the pool or not), in KiB; `ENOENT` without the driver or before it has started its engine. |

`hw.gpu.attaching` is how the graphical login decides how long to wait for the
display: while it is nonzero `sessiond` keeps looking for `/dev/gpu0` (for at
most 120 seconds); when it is zero and no node exists it falls back to the text
login. Drivers that count are amdrdna, i915, mali, nvrtx, powervr and xe.

`hw.gpu.start`: the i915 driver on amd64 holds its devices when booted with
`i915.start=manual`; the xe driver holds its devices when booted with
`xe.start=manual`, and holds a device it has brought up without a display
it can show the desktop on, whose node (rendering only) a write publishes;
the Raspberry Pi 5 driver holds the V3D engine
and display when booted with `rpi5gpu.start=hold` (otherwise it starts at
boot). A write
must be one 8-byte value equal to 1; it fails with `EPERM` (not superuser),
`EINVAL` (wrong length or value), `ENODEV` (no driver holds a device), or the
driver's start error. `sysctl hw.gpu.start=1` writes it.

`hw.gpu.powervr.stages` is seven words separated by spaces, `<stage>=<state>`,
for `firmware`, `render-node`, `compute`, `ta`, `3d`, `transfer`, `present`;
the state is `ok`, `-` (not reached) or `fail:<reason>`, and shows each
stage's latest state.

`hw.gputelemetry` is a 24-byte `struct gpu_telemetry_header` (`version`
= `GPU_TELEMETRY_VERSION`, `struct_size`, `element_size`, `count`) followed by
`count` 88-byte `struct gpu_telemetry_entry`, one per GPU whose driver reports
telemetry (at most 8; i915, powervr and the bcm2711 V3D render node report,
the other drivers have no entry). A reader asks for the length first, checks the
version and the two sizes, and treats an entry's `valid` bits (`BUSY`,
`CUR_MHZ`, `REQ_MHZ`, `RANGE_MHZ`, `OBJECTS`, `SLEEP`, `AWAKE`) as the only
fields that mean anything. `busy_ns` over `time_ns` between two reads is the
GPU's use in that interval; `sleep_ns` over `time_ns` is the share it slept.

## Related documents

- [Console, graphics and system controls](control-devices.md): `/dev/console`
  and `/dev/graphics`, a different interface; on a GPU node display ownership is
  a lease from `GPU_DISPLAY_CLAIM`.
- [Vulkan Video decode](vulkan-video.md).
- [Kernel, HAL and driver boundaries](../architecture/kernel-and-hal.md).
