# GPU submission, command streams, fences and jobs

Status: specification (experimental), GPU ABI version 1.

This document specifies how a program sends work to a GPU node (`/dev/gpuN`)
and learns that the work is done: command streams, completion records,
fences, and producer-owned jobs. The nodes, permissions, capability bits,
calling conventions and the request index are in
[the GPU device interface](gpu-interface.md); memory objects are in
[memory and sharing](gpu-memory-and-sharing.md); outputs and presentation are
in [display](gpu-display.md). The authoritative declarations are
[`<uapi/gpu.h>`](../../include/uapi/gpu.h),
[`<uapi/gpu-fence.h>`](../../include/uapi/gpu-fence.h),
[`<uapi/gpu-job.h>`](../../include/uapi/gpu-job.h) and
[`<uapi/gpu-op.h>`](../../include/uapi/gpu-op.h); the kernel side is
[gpu.c](../../src/drivers/gpu/gpu.c) and
[gpu-fence.c](../../src/drivers/gpu/gpu-fence.c). Exact structure layouts are
in the headers and are not repeated here.

## 1. Acceptance, completion and result

Three different facts exist for one command, and a program must not confuse
them:

1. **Accepted.** The request returned success: the kernel validated the bytes
   and the driver took them. It says nothing about execution.
2. **Completed.** A completion record became terminal: the driver or
   transport finished with the stream. The record's `status` is a transport
   outcome (zero, or a positive `errno` value such as `ETIMEDOUT`, `EIO`,
   `ENODEV`).
3. **Succeeded.** The Vulkan result of the command, which travels back in the
   stream's own reply. The kernel never interprets it.

A fence is signaled successfully only by a producer that has verified fact 3.
A terminal record with `status` zero is never turned into a successful fence
signal by the kernel (section 5).

## 2. The command stream

The bytes given to `GPU_COMMAND` and `GPU_COMMAND_SUBMIT` are a stream of
Vulkan commands in the zedBSD GPU command protocol. The protocol is defined
command by command in [`<uapi/gpu-op.h>`](../../include/uapi/gpu-op.h): for each
command the header gives its number, arguments, reply, the library function
that sends it and the kernel function that decodes it. This section gives only
the form of the stream. The sender is libvulkan; a program that drives a node
directly must produce the same bytes.

### 2.1 Numbering and versions

- `GPU_OP_PROTOCOL_VERSION` is 2. Version 1 is the set of numbers below
  `GPU_OP_OWN_FIRST` (0x10000) with the wire form below. Version 2 adds the
  video commands, numbered from `GPU_OP_OWN_FIRST`; the numbers of version 1
  did not change. No code compares the constant. A program decides what to
  send from the node's capability set, and sends video commands only to a
  renderer whose capability set declares video decode.
- The numbers of version 1 are those of the Venus protocol's wire format 1 as
  shipped in virglrenderer 1.1.0, for the same Vulkan commands, so that a
  Venus renderer on a virtual machine's host accepts the stream unchanged. The
  header cites the exact upstream revision. Names, the header text and every
  later number are zedBSD's own, and the compatibility claimed is with those
  numbers and that wire form only.
- The `wire_version` word of the renderer capability set
  ([capabilities](gpu-interface.md)) names the version of the wire form (libvulkan
  accepts only 1). It is not `GPU_OP_PROTOCOL_VERSION`.
- Private records may be chained to a command: `GPU_OP_RECORD_IMPORT_RESOURCE`
  (makes `vkAllocateMemory` import a resource the context imported),
  `GPU_OP_RECORD_QUEUE_TIMELINE` (binds a queue to a timeline) and
  `GPU_OP_RECORD_IMAGE_LAYOUT` (requests a device image layout on `vkCreateImage`; sent only
  to a device that reports `GPU_CAP_IMAGE_LAYOUTS`).

### 2.2 Wire form

- Every value is little-endian. A `u32` is 4 bytes and a `u64` 8 bytes.
  Enumerations, flags, counts and indices are `u32`; sizes and offsets are
  `u64`; floats are their 32 IEEE bits. A command is a whole number of 4-byte
  words; byte arrays are zero-padded to 4 bytes.
- An object is named by a `u64` identity chosen by the sender and adopted by
  the executor; libvulkan never reuses an identity within a session. The null
  handle is 0.
- A pointer argument is a `u64` presence word (0 or 1) followed by the pointee
  when it is 1. An array argument is its `u32` count parameter, a `u64` element
  count, then the elements. A structure is its fields in declaration order:
  `sType` as `u32`, `pNext` as a presence word followed by any chained record,
  then the other fields.
- Every command starts with two `u32` words: its number and a flag word. The
  flag word is `GPU_OP_FLAG_REPLY` (1) when the sender wants the reply, and 0
  for recorded commands and transport commands. A command has no length field,
  so an executor that does not know a number cannot find the next command and
  stops the stream there.
- A reply is written at the reply cursor set by the transport commands: the
  command's number as `u32`, a `u32` Vulkan result when the command returns
  one, then its outputs. The sender checks that the first word is the number it
  sent and treats anything else as a lost device.

### 2.3 One submission

Because the kernel runs one stream per request, libvulkan wraps each command
that needs a reply in a frame of transport commands:

1. `GPU_OP_SET_REPLY_STREAM` names the reply blob (resource identity, offset 0,
   capacity); the reply cursor starts at its beginning.
2. The command itself. A command too large for one stream
   (`GPU_COMMAND_MAX` less 128 bytes) is first copied into a second session blob
   and replaced by `GPU_OP_EXECUTE_STREAMS`, which names that blob.
3. `GPU_OP_SEEK_REPLY_STREAM` moves the reply cursor to the last 20 bytes of
   the reply blob.
4. `GPU_OP_ENUMERATE_INSTANCE_VERSION` with `GPU_OP_FLAG_REPLY`: the
   completion trailer.

The trailer is 20 bytes: the command number, a Vulkan result of 0, the presence
word 1 as `u64`, and a `u32` API version of 1.1.0 or later, written last. A
reader that sees the version word and the other three as expected knows every
earlier command in the frame ran and its reply is complete. The caller's own
reply is at the start of the blob, ahead of the trailer.

With `GPU_CAP_NOTIFICATION` the sender waits for the completion record
(section 3) and then reads the trailer; an incomplete trailer after a terminal
record means the session is lost. Without it the sender polls the trailer until
a transport deadline (10 seconds in libvulkan) and then treats the session as
lost.

When an executor refuses a command it stops the frame there and the trailer is
never written. libvulkan then reports `VK_ERROR_DEVICE_LOST` for the session,
with one exception recorded in the header: a command that creates objects and
is refused for a shape the executor does not take (`ENOTSUP`, `E2BIG`,
`EINVAL`, `ERANGE`) or for lack of memory (`ENOMEM`, `ENOSPC`) fails alone and
the session continues, because a refused create leaves no object behind.

### 2.4 Executors

| Node | Who decodes | Unknown command |
| --- | --- | --- |
| amdrdna, bcm2711 (VideoCore), ghci, i915, mali, nvrtx, powervr, xe | The driver's own executor in the kernel, one command at a time. | Refused with `ENOTSUP`; the stream stops there. |
| venus | The Venus renderer on the VM host. The driver only checks that the length is a multiple of 4 and forwards the bytes (virtio-gpu `SUBMIT_3D`). | The host decides. |

Each executor reads commands in order and the first refused command ends the
stream; earlier commands have already run. Video decode commands (numbers from
`GPU_OP_OWN_FIRST`) are implemented by the executors of some drivers (the
`vk/` directories of amdrdna, i915, nvrtx, powervr and VideoCore); the others
refuse them like any unknown command. The i915 node also accepts a native batch
in its own format, told apart by the first word of the stream; it is not part
of this protocol.

## 3. Submission requests and completion records

Capabilities and open modes are in [the device interface](gpu-interface.md).
Unless noted, a request runs under the open's admission: a second thread's
request on the same open waits (interruptibly, `EINTR`) until it returns.

### 3.1 `GPU_COMMAND`

Needs a writable open and `GPU_CAP_COMMAND`. Hands one stream to the driver,
which receives a private kernel copy. There is no completion record: success
means the driver took the stream. `flags` must be zero; `bytes` must be a
non-zero multiple of four and at most `GPU_COMMAND_MAX` (65536), otherwise
`EINVAL`; `address` must be a readable user range. A driver that runs a stream
synchronously on the calling thread may answer `EAGAIN` while earlier work of
the same open is still queued; the caller then uses `GPU_COMMAND_SUBMIT`.
Whether a stream has already run when the call returns is the driver's choice; a
program that needs to know reads the reply. A driver is called while the
admission is held, so a synchronous driver keeps the open's other requests
waiting. The caller may reuse its buffer as soon as the call returns.

### 3.2 `GPU_COMMAND_SUBMIT`

Needs a writable open and `GPU_CAP_NOTIFICATION`. Accepts a stream (or an empty
marker) with a new completion record and returns its `sequence`.

- `reserved` and `sequence` are zero on input. `flags` is zero or
  `GPU_COMMAND_CONTEXT_FENCE`; without that flag `timeline` must be zero.
  `bytes` may be zero only with `GPU_COMMAND_CONTEXT_FENCE` set and `address`
  zero (a marker with no stream). `bytes` above `GPU_COMMAND_MAX` fails with
  `E2BIG`. The kernel does not require a multiple of four; each driver checks
  the length (venus refuses a length that is not a multiple of four).
- `timeline` selects a completion domain defined by the node; zero is the open's
  default domain. The kernel passes it to the driver, which refuses numbers it
  does not serve (some renderers refuse values from 64 up with `EINVAL`). A node
  declares its timelines in its capability set. Records are independent: the
  kernel keeps no order among them, so a program that needs an order waits for
  the earlier sequence before submitting the later stream.
- A `sequence` is a non-zero 64-bit number drawn from one counter shared with
  other kernel identities (resource handles among them); it is unique across
  opens and nodes and is not consecutive. It is meaningful only on the open that
  received it. It is written into the caller's structure before the driver sees
  the stream, so after a failed request the field may hold a number that names
  nothing.
- `EAGAIN` when all `GPU_SUBMIT_MAX` (64) records of the open are in use; that
  pool is shared with job reservations and with `GPU_COMMAND_SUBMIT_SYNC`.
  `EOVERFLOW` if the sequence counter is exhausted. Other errors come from the
  driver unchanged. On failure no record remains.

### 3.3 `GPU_COMMAND_WAIT`

Needs a readable open and `GPU_CAP_NOTIFICATION`. Observes the record named by
`sequence`, optionally waits for it to become terminal, and returns `status`.
It does not run under the admission, so other threads may submit and wait on the
same open meanwhile.

- `timeout_ns` zero only observes (`EAGAIN` if not terminal); a finite value
  waits at most that long, rounded up to the clock tick (`ETIMEDOUT`);
  `UINT64_MAX` waits without limit. A signal ends the wait with `EINTR`
  (unless the handler used `SA_RESTART`). After `EAGAIN`, `ETIMEDOUT` or `EINTR`
  the record is unchanged.
- A terminal record stays observable by any number of waits until a wait with
  `GPU_WAIT_CONSUME` retires it, after the whole output was copied out (a failed
  copy leaves it terminal). A second consuming wait that arrives during the
  consumption fails with `EAGAIN`; afterwards the sequence names nothing
  (`ENOENT`). `status` is written only on success.
- `ENOENT` for a sequence never issued, issued to another open, refused, or
  consumed. A reservation cancelled with `GPU_JOB_CANCEL` flags zero leaves no
  record; only a wait already asleep on it sees `ECANCELED`.
- `ENODEV` if the device was withdrawn while a waiting call found the record not
  terminal.

A record is pending from acceptance until the driver reports a terminal result
or the open fails; the first terminal result is final. `poll` on the open
reports `POLLIN` while any terminal record has not been consumed.

## 4. Session failure, device failure and recovery

A **session failure** loses one open's context and no other. The open records
the first errno that caused it, permanently: `ETIMEDOUT` when a supervised
job's deadline expires, `EIO` when the kernel can no longer prove what the
context's native work did, `ENODEV` when the open is being closed, or a value a
driver reports. Afterwards:

- Every request that runs under the admission, and the display requests that
  skip it, fail with the recorded errno without reaching the driver. Requests
  that run outside the admission apply their own rules.
- Pending completion records become terminal at once with the recorded errno as
  `status`; already terminal records keep theirs. Committed jobs of a gracefully
  closing producer are the exception: they keep running and finish with their
  own result (section 7).
- Fences bound to the open with `GPU_FENCE_BIND` are signaled with the errno.
  A display lease is not ended by the failure.
- `poll` reports `POLLERR`, plus `POLLIN` while a terminal record remains.
- Other opens of the node are unaffected.

The kernel then asks the driver to stop the context's native work. If the
driver cannot confirm in time, the kernel isolates the context when the driver
supports isolation, and otherwise escalates to a device failure.

A **device failure** loses the whole device. A driver reports it with a
non-zero errno, or the kernel does when a stop could not be confirmed. Every
open is failed with it, new requests on every open (including opens made later)
fail with the device's errno, and `poll` reports `POLLERR`. A withdrawn
(removed) device reports `ENODEV` with `POLLERR` and `POLLHUP`.

**Recovery** is to close the failed open and open the node again; nothing of the
old open (resources, handles, fences, sequences) is revived. After a session
failure alone the new open succeeds at once. After a device failure, once every
old open has closed and nothing exported from them remains, the next open
resets the hardware through the driver (one attempt per open); while an old open
remains, a new open fails with `EIO` until it closes or root resets the device
with `GPU_DEVICE_RESET`. Root's own open of a failed, in-use device succeeds
without a driver session and accepts only `GPU_DIAGNOSE`, `GPU_DEVICE_RESET` and
`close`. `GPU_DEVICE_RESET` tells the other opens the device was lost (their
requests fail with `ECANCELED`), waits for them and for every exported
descriptor to go (at most `wait_ms`, default 10 s, at most 600 s), resets the
hardware and clears the device's errno on success. See `struct gpu_device_reset`
and `struct gpu_diagnose` in [`<uapi/gpu.h>`](../../include/uapi/gpu.h).

In libvulkan this is how `VK_ERROR_DEVICE_LOST` arises: a failed submission or
wait, a non-zero completion `status`, a missing or malformed reply, or an
expired transport deadline.

## 5. Fences

A fence records whether one piece of GPU work finished, so that submissions,
displays and processes can order work against it. A program holds a fence
through a file descriptor. The fence requests need `GPU_CAP_FENCE`;
`GPU_FENCE_QUERY` and `GPU_FENCE_WAIT` need a readable open, the rest a writable
one. They run outside the admission and do not fail merely because the open
itself has failed.

### 5.1 Model

- A fence holds `generation`, `state` and `error`. A new fence has generation
  one and state `GPU_FENCE_PENDING`, or `GPU_FENCE_SIGNALED` when created with
  `signaled` set. `GPU_FENCE_ERROR` carries the positive `errno` that ended the
  generation. The first terminal state of a generation is final.
- The values belong to the fence, not to the open that created it or to one
  descriptor: all duplicates and descriptors sent to other processes (for
  example by `SCM_RIGHTS`) see the same values. The fence lives until its last
  descriptor is closed and no open holds a binding.
- A fence belongs to the device whose node created it. Requests naming a fence
  of another device fail with `EXDEV`, except that the `wait_fd` of
  `GPU_DISPLAY_PRESENT_SYNC` and of each plane of `GPU_DISPLAY_COMMIT` is not
  compared with the device. A descriptor that is not a kernel handle
  descriptor fails with `EBADF`; a GPU descriptor of another kind (for example
  an exported resource) with `EINVAL`.
- A generation is one use. `GPU_FENCE_RESET` starts the next one (pending,
  `error` zero). Requests that wait, reset or signal name the generation they
  mean; any other than the current one fails with `ESTALE`, and a wait asleep
  across a reset wakes with `ESTALE`. Only `GPU_FENCE_QUERY` accepts generation
  zero (meaning the current generation). Generations never wrap; resetting
  `UINT64_MAX` fails with `EOVERFLOW`.
- The descriptor is independent of the GPU open that created it and works with
  any open of the same device. `GPU_HANDLE_CLOEXEC` and `GPU_HANDLE_CLOFORK`
  select its inheritance. `poll` reports `POLLIN | POLLRDNORM` (as asked) while
  the state is not pending, and `POLLERR` in the error state; readiness is level
  triggered and ends when a reset starts the next generation. Closing a
  descriptor never changes the fence's state.

### 5.2 Producers and binding

Only a producer that **bound** a generation may signal it; holding the
descriptor gives no right. `GPU_FENCE_BIND` gives the calling open (the open
file description) the exclusive right to end one generation, made before the
work starts. A generation has at most one binding (`EBUSY` if it already has an
owner or is no longer pending); a bound generation cannot be reset (`EBUSY`); an
open holds at most `GPU_SUBMIT_MAX` bindings (`EAGAIN`). Binding needs a healthy
device (`ENODEV` otherwise). Three forms:

- `sequence` zero, `flags` zero: reserve ownership before native submission.
  The producer ends it with `GPU_FENCE_SIGNAL`.
- `sequence` non-zero: also associate the generation with the completion record
  that `GPU_COMMAND_SUBMIT` returned on this open (`ENOENT` if it is not listed).
  A transport failure of the record turns the fence into `GPU_FENCE_ERROR`.
  Success of the record does not signal the fence. This form cannot be released.
- `GPU_FENCE_BIND_RELEASE` with `sequence` zero: undo a reservation, leaving the
  fence pending and unowned.

`GPU_FENCE_SIGNAL` (`error` zero or a positive `errno`; negative is `EINVAL`)
ends a generation the calling open bound. `error` zero declares success and must
be issued only after the producer observed success authoritatively, for example
from the command stream's reply. Signalling without a binding, or one bound by a
job, fails with `EPERM`.

The kernel itself moves a bound generation to `GPU_FENCE_ERROR` when the
associated completion record becomes terminal with a non-zero `status` (the
fence takes that status; already failed at bind time means error at once), when
the binding open suffers a session failure or the device fails (the recorded
errno), and when the binding open is closed for the last time while still bound
(`ENODEV`). A binding the kernel ended this way keeps its slot until the open
closes. A generation bound by a job is signaled by the kernel with the job's own
result, success included, and the program cannot signal or release it.

### 5.3 Fence requests

| Request | Behaviour |
| --- | --- |
| `GPU_FENCE_CREATE` | Creates a fence (generation one), returns its descriptor in `fd`. `fd` must be -1 and `generation` zero on input. `EMFILE` when out of descriptors. |
| `GPU_FENCE_QUERY` | Returns `generation`, `state` and `error` of one generation as of one instant; generation zero means current. |
| `GPU_FENCE_WAIT` | Waits for an exact generation to leave pending. `timeout_ns` zero does not wait (`EAGAIN`); finite waits at most that long (`ETIMEDOUT`); `UINT64_MAX` is unbounded; `EINTR` on a signal; `ESTALE` if reset during the wait. A fence that ended in `GPU_FENCE_ERROR` does not fail the request: it succeeds with `state` `GPU_FENCE_ERROR` and `error` set, so a caller reads `state` before trusting the work. The wait does not require work to have been submitted. |
| `GPU_FENCE_RESET` | Starts the next generation; the current generation must be named and unowned. Returns the new generation. Wakes old-generation waiters with `ESTALE`. |
| `GPU_FENCE_SIGNAL` | Ends the bound generation as above. |
| `GPU_FENCE_BIND` | As above. Writes nothing back. |

None of these calls the driver; every errno comes from the kernel's own checks.

### 5.4 Dependencies: `GPU_COMMAND_SUBMIT_SYNC` and `GPU_DISPLAY_PRESENT_SYNC`

Both add an optional prerequisite fence and an optional completion target to a
submission or a present. They need `GPU_CAP_FENCE` and a writable open
(`GPU_COMMAND_SUBMIT_SYNC` also `GPU_CAP_NOTIFICATION`,
`GPU_DISPLAY_PRESENT_SYNC` also `GPU_CAP_DISPLAY`). The outer structure has no
header; the nested `command` or `present` keeps `version` `GPU_ABI_VERSION` and
its own `size`. A dependency is absent when its descriptor is -1 and generation
zero; any other mismatch is `EINVAL`.

Order of operation:

1. The nested header and the signal pair's shape are checked; the signal
   descriptor is resolved and pinned.
2. The prerequisite is waited for, before the admission is taken and before
   anything is queued or shown. A signaled prerequisite proceeds. An errored
   prerequisite fails the request with that fence's `error` as errno, and nothing
   is submitted. A pending prerequisite is waited for (interruptibly, no timeout)
   only when a driver accepted responsibility for completing it, that is, a
   generation owned by a *committed* job (section 7). A pending generation
   nobody guarantees (bound by `GPU_FENCE_BIND`, or a still-reserved job) fails
   at once with `EAGAIN`: the kernel does not wait for a program to signal future
   work. A reset during the wait gives `ESTALE`.
3. The target is bound to the calling open before the nested request runs, so
   closing the open always ends it (`EBUSY` if it already has an owner).
4. The nested submission or present runs under the admission (the present of an
   ungated display only checks admission), with the validation and errors of
   `GPU_COMMAND_SUBMIT` or `GPU_DISPLAY_PRESENT`.
5. On failure of a nested command the target is released and stays pending; on
   failure of a nested present the target ends in `GPU_FENCE_ERROR` with the
   present's errno. If the open or device fails while the target is bound, the
   kernel ends it with the recorded errno.

After success: for `GPU_COMMAND_SUBMIT_SYNC` the target is associated with the
accepted record (`command.sequence`); only a failure of that record signals it,
and the program signals success itself after verifying it. For
`GPU_DISPLAY_PRESENT_SYNC` the request signals the target (`GPU_FENCE_SIGNALED`)
when it returns, which is the moment the frame was selected for display, not a
physical refresh. A queue notification never replaces a verified
`GPU_FENCE_SIGNAL`.

## 6. Constants

| Name | Value | Meaning |
| --- | ---: | --- |
| `GPU_COMMAND_CONTEXT_FENCE` | 1 | Flag of `GPU_COMMAND_SUBMIT`: tie the record to a context-fence marker in the selected timeline. |
| `GPU_WAIT_CONSUME` | 1 | Flag of `GPU_COMMAND_WAIT`: retire a terminal record. |
| `GPU_SUBMIT_MAX` | 64 | Records and fence bindings one open can hold. |
| `GPU_COMMAND_MAX` | 0x10000 | Largest stream in bytes. |
| `GPU_FENCE_PENDING` / `SIGNALED` / `ERROR` | 0 / 1 / 2 | Fence states. |
| `GPU_FENCE_BIND_RELEASE` | 1 | Flag of `GPU_FENCE_BIND`. |

## 7. Jobs

A **job** is GPU work that a producer owns from before it submits to the
hardware until the work is finished. The producer is the program that drives
the node natively (in libvulkan, the queue submission path). It reserves
completion storage and backend capacity with `GPU_JOB_RESERVE`, submits the work
itself, then publishes the job with `GPU_JOB_COMMIT` or withdraws it with
`GPU_JOB_CANCEL`. From the reservation on, the kernel supervises the job with
deadlines, so a producer that stops, hangs or dies cannot leave a fence
unsignaled or a record pending for ever. The result is observed through the
completion record with `GPU_COMMAND_WAIT`.

Capabilities: `GPU_CAP_JOB` offers reserve, commit, cancel and policy (it
requires `GPU_CAP_NOTIFICATION` and a driver with reserve, commit, cancel and
fault operations); `GPU_CAP_JOB_CAPACITY` offers `GPU_JOB_CAPACITY`. The core
adds `GPU_CAP_JOB_RETIRE` to every job-capable node and `GPU_CAP_JOB_SUBMIT`
when the driver can run a job's stream at once on the calling thread.

The venus driver's jobs work on every host. With the paired host's strict queue completion
(`VENDOR_STRICT_QUEUE` in the capability set) a completion proves the work
succeeded. With any other host (the stock Venus profile of `gpu-interface.md`,
which includes a record whose vendor flags do not give strict completion) a
completion is the host's retire of the fence and proves nothing about success,
and the host has no quiescence packet, so the venus driver never sends one.
Instead, stopping a session posts one empty standard fence on each timeline the
session reserved a job on, one after another, and waits for each: the host
retires it after the work that came before it on that timeline, so work that was
submitted but never committed (a producer that died, or a commit that failed) is
waited for too. A timeline the session never reserved a job on gets no fence.

### 7.1 Life cycle

A job is one completion record of the calling open in the shared pool of
`GPU_SUBMIT_MAX` records, named by the `sequence` that reserve returns. The job
requests find only job records (others give `ENOENT`).

| State | Meaning |
| --- | --- |
| reserved | Reserve succeeded; the kernel holds storage and the driver holds capacity. The producer may submit natively, but the work is not yet treated as accepted. A reservation deadline runs. |
| committed | Commit succeeded; the driver owes a completion. An execution deadline runs. |
| finished | The record is terminal (`status` zero, or a positive errno). It still counts against `GPU_SUBMIT_MAX` until consumed. |

Transitions:

- Reserve succeeds: no record to reserved. If it fails, no record remains.
- `GPU_JOB_COMMIT`: reserved to committed; the execution deadline replaces the
  reservation deadline, and a bound fence becomes a valid kernel dependency.
  If the commit fails after the job was verified reserved, the native work may
  already exist, so the kernel asks the driver to cancel as a fault: the open
  fails with `EIO` and the record becomes terminal with the open's errno.
- `GPU_JOB_CANCEL` flags zero (only for a reserved job; the producer states the
  hardware did not accept the work): the record is discarded, a bound fence stays
  pending and unbound. `GPU_JOB_CANCEL_FAULT` (reserved or committed; work may
  have reached the hardware, or the device was lost): the open fails with `EIO`,
  every record the driver still owns becomes terminal with the open's errno,
  bound fences are signaled with it, and memory the work may still access is
  retained until the driver confirms the work stopped or the device is reset.
- The driver reports completion: committed to finished with `status` zero or the
  driver's errno; a bound fence takes the same result, success included.
- A deadline expires, or the open or device fails: to finished, with the open's
  recorded errno (the first failure of an open decides every record it ends).
- Closing the open: a reserved job finishes with `ENODEV`. A committed job is not
  ended by the close; it keeps its deadline and real completion.
- `GPU_COMMAND_WAIT` with `GPU_WAIT_CONSUME`: finished to no record.

Commit and cancel on a finished record return its own errno, or `EALREADY` when
it finished with `status` zero.

### 7.2 Optional fence

`fd` and `generation` of reserve select a fence generation (-1 and zero for
none). A generation is bound to one job at a time, and the binding gives the job
sole authority to signal it. A reserved generation has a producer deadline but
is not a GPU dependency: a kernel dependency wait on it fails at once with
`EAGAIN` until commit. At finish the fence is signaled with the job's result.
Cancel with flags zero unbinds it and leaves it pending.

### 7.3 Supervision

One supervisor per device (started by the first reservation) enforces three
intervals fixed at kernel build time, which a client cannot extend:

| Interval | Build setting | Default | If it expires |
| --- | --- | --- | --- |
| Reservation | `CONFIG_GPU_JOB_RESERVATION_MS` | 10000 ms | The job's open fails with `ETIMEDOUT`. |
| Execution | `CONFIG_GPU_JOB_EXECUTION_MS` | 60000 ms | The job's open fails with `ETIMEDOUT`. |
| Stop | `CONFIG_GPU_JOB_STOP_MS` | 10000 ms | The context is isolated if the driver can, otherwise the device fails. |

Each must be at least 1 ms or the kernel does not build. The reservation and
execution deadlines apply to job records only, not to `GPU_COMMAND_SUBMIT`
records. After a deadline the open fails as in section 4; the kernel asks the
driver to stop the native work and polls about every 100 ms until the stop
interval ends. A graceful close does not start the stop while a committed job
still runs within its own execution deadline. `GPU_JOB_POLICY` returns the three
intervals in nanoseconds (read-only, outside the admission, works on a failed
open).

### 7.4 Capacity

Capacity lets a producer reserve without blocking. `GPU_JOB_CAPACITY` owns no
job: QUERY (`GPU_JOB_CAPACITY_QUERY` in `flags`) returns the node's capacity
sequence at once; WAIT (`flags` zero) takes a sequence from an earlier call and
returns when the node's sequence differs from it or room exists now
(`timeout_ns`: zero `EAGAIN`, finite `ETIMEDOUT`, `UINT64_MAX` unbounded and
interruptible). The sequence belongs to the node, starts at one, advances when a
record retires or is consumed, a reservation is cancelled, an open or the device
fails or recovers, or the driver reports a capacity change, and never wraps
(afterwards the request fails with `EOVERFLOW`). `available` is a hint only.
`domain` is numbered like `timeline`; the driver validates it (venus accepts 1 to
63). Recommended producer order: QUERY, consume terminal records, try reserve;
on `EAGAIN` WAIT with the observed sequence and repeat. Reserve returns `EAGAIN`
when the open has no free record or fence-binding slot, or the driver has no
capacity.

### 7.5 Requests

- `GPU_JOB_RESERVE` (writable open, `GPU_CAP_JOB`): `flags`, `reserved` and
  `sequence` zero; `fd` -1 with `generation` zero, or a fence of this device
  with a current pending generation no other job owns (`EBADF`, `EXDEV`,
  `ESTALE`, `EBUSY`). `timeline` selects the completion domain. Runs outside the
  admission. `sequence` is written before the driver is asked and is meaningless
  after a failure. A reservation neither committed nor cancelled before its
  deadline fails the open with `ETIMEDOUT`.
- `GPU_JOB_COMMIT` / `GPU_JOB_CANCEL` (writable open, `GPU_CAP_JOB`; `struct
  gpu_job_action`): commit takes flags zero; cancel takes zero or
  `GPU_JOB_CANCEL_FAULT`. Outside the admission; write nothing back. `ENOENT`
  for an unknown or non-job sequence; `EALREADY` for committing a committed job
  or cancelling a committed job with flags zero.
- `GPU_JOB_CAPACITY`, `GPU_JOB_POLICY`: as above; need no open mode.
- `GPU_JOB_SUBMIT` (writable open; needs `GPU_CAP_JOB_SUBMIT`, otherwise
  `EOPNOTSUPP`): reserves a job, runs its command stream at once on the caller's
  thread through the driver, and commits or cancels it by the stream's outcome,
  in one call. An errno return means nothing native ran and nothing is left.
  A zero return reports `outcome`: `GPU_JOB_SUBMIT_COMMITTED` (stream ran and
  every queue operation was accepted), `GPU_JOB_SUBMIT_CANCELED` (no work
  reached the GPU; `error` says why), `GPU_JOB_SUBMIT_FAULTED` (work may have
  reached the GPU but not all was accepted; the job ends with an error and the
  open is lost, as for `GPU_JOB_CANCEL_FAULT`), or `GPU_JOB_SUBMIT_DEFERRED` (the
  driver could not run it now; nothing ran and the job is gone, so the caller uses
  reserve, `GPU_COMMAND` and commit instead). The caller never sends commit or
  cancel for it.
- `GPU_JOB_RETIRE` (readable open; needs `GPU_CAP_JOB`): consumes up to `GPU_JOB_RETIRE_MAX`
  (equal to `GPU_SUBMIT_MAX`) named job records that have ended, each as a
  `GPU_COMMAND_WAIT` of no time with consumption. Each entry is written back as
  `GPU_JOB_RETIRE_RETIRED` (consumed, with `status`), `GPU_JOB_RETIRE_PENDING`
  (not ended, being consumed by another caller, or named twice) or
  `GPU_JOB_RETIRE_MISSING`. A failed copy back consumes nothing. Outside the
  admission.
