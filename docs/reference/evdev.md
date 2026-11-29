# evdev compatibility profile

Status: experimental UAPI. The event core, capability/current-state queries,
console-keyboard adapter, PC/AT PS/2 mouse, PC-98 bus mouse, and USB HID Report
Protocol keyboard/mouse/tablet producers are implemented. USB HID is tested
on xHCI and paired EHCI/UHCI with concurrent USB-root storage, and physical
USB keyboard and mouse operation has been confirmed.

zedBSD reserves `/dev/input/eventN` for an independently implemented event
interface whose initial keyboard and pointer subset is source-oriented toward
Linux and FreeBSD evdev. The authoritative public header is
[`<uapi/input.h>`](../../include/uapi/input.h). The compatibility
include path [`<dev/evdev/input.h>`](../../include/libc/dev/evdev/input.h)
includes that same header; it does not provide a second ABI. zedBSD does not
provide `<linux/input.h>`: the event interface is Linux-compatible in behavior,
but the headers are deliberately not Linux-compatible.

## ABI and event stream

`struct input_event` contains a native `struct timeval`, 16-bit type and code,
and signed 32-bit value. The frozen zedBSD layouts are 24 bytes for x86-64
LP64 and 20 bytes for i386 ILP32. Events are timestamped from the kernel
monotonic tick count at publication time; they are not wall-clock timestamps.

Reads return only whole records. A buffer smaller than one record fails with
`EINVAL`; a nonblocking empty read fails with `EAGAIN`. `poll()` reports
readability when a complete record exists. A newly opened reader starts at the
current producer position and does not replay older records. Production
logical updates end with `EV_SYN/SYN_REPORT`. `EV_KEY` values are release `0`,
press `1`, and repeat `2`; relative axes carry deltas, while absolute axes
carry current values described by `EVIOCGABS`.

Each open file has an independent cursor over a bounded 256-record device
queue. If that reader falls behind, its next read starts with
`EV_SYN/SYN_DROPPED`; the application discards through the next `SYN_REPORT`
boundary and then queries current key/axis state before trusting later
packets. Device detach first queues releases for every kernel-known held
`EV_KEY` code (including pointer buttons), followed by `SYN_REPORT`, then
wakes readers. Already queued records drain before `read()` returns
end-of-file; `poll()` reports `POLLHUP` and may report readability at the same
time while records remain.

An `eventN` number is an allocation result, not a stable device identity.
Programs enumerate the nodes, query identity and capabilities, and select a
device by those properties. Detach unpublishes the pathname immediately, but
the number stays reserved while any fd still refers to that terminal device
generation. Those stale fds drain only old queued records before EOF/HUP and
cannot observe a later generation. After the final old fd closes, a new device
may reuse the released number. Bounded registry exhaustion fails attachment
instead of aliasing generations.

## Initial ioctl and policy subset

The operational subset is `EVIOCGVERSION`, `EVIOCGID`, `EVIOCGNAME`,
`EVIOCGPHYS`, `EVIOCGUNIQ`, `EVIOCGPROP`, `EVIOCGBIT`, `EVIOCGKEY`,
`EVIOCGABS`, and `EVIOCGRAB`. `EVIOCGPROP` returns the `INPUT_PROP_*` bits the
device's driver declared. `EVIOCGABS` succeeds only for an axis registered by
that device; the current built-in relative pointers register no absolute
axes. Repeat get/set (`EVIOCGREP`, `EVIOCSREP`) and current LED state
(`EVIOCGLED`) are declared in the header but have no handler. Unsupported requests return `ENOTTY` without changing
caller memory.

Capability and key-state buffers use the caller architecture's native
`unsigned long[]` representation, matching the Linux/FreeBSD source
convention: code `n` is bit `n % (sizeof(unsigned long) * 8)` in word `n /
(sizeof(unsigned long) * 8)`. The natural bitmap size is rounded up to a whole
native word. A zero encoded length is a successful no-op, a shorter length
receives the corresponding byte prefix, and bytes beyond the natural size in
an oversized query are zero-filled. All dynamic-length requests require the
exact output-direction encoding.

A grab excludes delivery to other evdev file readers but does not disable the
kernel console path. On release, non-grabbing readers resume at the current
queue position rather than receiving records produced during the grab.
Writing events to an evdev node is not supported. Device-node permissions are an
installation policy; the kernel does not infer trust from an event-device
number.

The header currently declares only the constants needed for ordinary PC
keyboards, relative mice, wheels, absolute pointers, and basic multitouch
position/tracking. It is deliberately not the complete Linux event-code
catalog. Declared constants do not imply that a live producer currently exists.

## Source ownership and console delivery

Each registered producer owns one `input_device`: identity, capabilities,
current key/button/axis state, reader cursors, grab, and detach state are not
shared with unrelated producers. The registration and publication contract is
declared by [`input-device.h`](../../include/kern/input-device.h) and
implemented by [`input-device.c`](../../src/drivers/generic/input.c). Built-in
mouse button state is backend-local in the [PC/AT PS/2
driver](../../src/drivers/isa/ps2-8042.c) and [PC-98 bus-mouse
driver](../../src/drivers/platform/pc98/pc98-busmouse.c).

The production [`usb-hid.c`](../../src/drivers/usb/usb-hid.c) matches validated HID
interfaces rather than device IDs, fetches and parses each Report descriptor,
requires checked `SET_PROTOCOL(REPORT)` for boot-subclass devices, and publishes
truthful `BUS_USB` identity and capabilities. A malformed or unsupported Report
Protocol interface fails attachment; there is no silent Boot-Protocol runtime
fallback. Each interface owns one interrupt-IN URB and one independent event
device. Keyboard events also reach the console subscriber, while evdev readers
remain independent and `EVIOCGRAB` still does not disable console text input.

The HAL advertises whether a console source has physical release/repeat
information or only characters through `struct hal_cons_input_info` returned
by [`hal_cons_get_input_info()`](../../include/hal/hal.h). PC/AT and PC-98
keyboard adapters preserve physical press, release, and repeat events. A
character-only arm64 or sparcv9 console is registered as a momentary source:
each character that maps to a public key code publishes press, synthetic
release, and `SYN_REPORT` in one bounded report, so `EVIOCGKEY` cannot retain a
fabricated held key. Truthful platform declarations are in the
[PC/AT](../../src/hal/x86_64/bsp-pcat/cons.c),
[PC-98](../../src/hal/i386/bsp-pc98/cons.c),
[arm64](../../src/hal/arm64/cons.c), and
[sparcv9](../../src/hal/sparcv9/bsp-sun4u/console.c) HAL sources. The X68000
console has no keyboard input yet
([x68k-console.c](../../src/drivers/platform/x68k/x68k-console.c)), so it
publishes no key events. The arm64 and sparcv9 declarations are
source-audited. This reference does not claim fresh hardware or QEMU
acceptance for every architecture.

The console is a bounded kernel-internal subscriber to the same publication
stream; it does not open an event node or assume an event number. Translation,
modifier, active-key, resynchronization, and detach state are maintained per
source. Subscriber callbacks are required to be bounded and nonblocking, and
unsubscribe joins already admitted callbacks. A user-space `EVIOCGRAB` affects
only evdev readers, not this console subscriber.

Stable `jis-*` position symbols let PC-98 retain physical identity
when modifiers change between make, repeat, and break. A console-only symbol
which has no code in the frozen public subset remains internal to the console
subscriber and does not fabricate an evdev capability or event.

## Resynchronization

There are two ways to observe `SYN_DROPPED`:

- A slow evdev reader can overrun its independent cursor. The queue emits
  `SYN_DROPPED` only to that reader and then resumes from the oldest retained
  record.
- A physical HAL scan ring can overflow before publication. Its private
  begin/snapshot/end protocol stages authoritative held-key state. Completion
  atomically replaces the device's `EVIOCGKEY` state, emits `SYN_DROPPED`
  followed by `SYN_REPORT` to evdev, and updates the console's per-source state
  without replaying snapshot keys as tty text.

In both cases, user space treats state before `SYN_DROPPED` as unreliable and
queries current state before interpreting subsequent packets. The first path
is implemented by [`input-queue.c`](../../src/drivers/generic/input.c); the
transactional producer path is implemented by
[`input-device.c`](../../src/drivers/generic/input.c) and the [console
subscriber](../../src/drivers/generic/console.c).

## Compatibility differences

| Property | Linux | FreeBSD | zedBSD initial profile |
| --- | --- | --- | --- |
| Include path | `<linux/input.h>` | `<dev/evdev/input.h>` | FreeBSD wrapper plus authoritative `<uapi/input.h>`; no `<linux/input.h>` |
| LP64 event layout | Native timeval; 24 bytes on x86-64 | Native timeval; 24 bytes on x86-64 | 24 bytes |
| i386 event layout | Linux compat/time-mode dependent; commonly 16 bytes | Native FreeBSD timeval layout | 20 bytes because zedBSD `time_t` is 64-bit |
| ioctl encoding | Linux `_IOC` ABI | FreeBSD ioctl ABI | zedBSD ioctl ABI; source names match but numbers are not binary-compatible |
| Timestamp selection | Clock selection facilities exist | Native evdev behavior | Fixed `CLOCK_MONOTONIC` initially |
| Grab effect | Linux evdev exclusive delivery | FreeBSD evdev-compatible behavior | Other evdev readers excluded; console broker remains active |
| Code catalog | Broad Linux catalog | Tracks Linux codes closely | Frozen keyboard/pointer subset only |
| Event injection | Separate uinput facility | Separate uinput facility | No uinput. A root-only node `/dev/input/bridge` (kernels with `CONFIG_DRIVER_INPUT_BRIDGE`) makes HID devices from a report descriptor and their reports, as the Bluetooth daemon does; a root-only `/dev/input-inject` makes a test pen, touch screen, touch pad, mouse or keyboard, only in test kernels (`CONFIG_INPUT_TEST_INJECT`) |
| Hotplug node generation | Dynamic event nodes | Dynamic event nodes | Immediate unpublish; stale generation reserved through final fd close, then number reuse permitted |

The Linux UAPI and event semantics are maintained in the [Linux input
header](https://github.com/torvalds/linux/blob/master/include/uapi/linux/input.h)
and [input documentation](https://github.com/torvalds/linux/blob/master/Documentation/input/input.rst).
FreeBSD maintains its corresponding [evdev
header](https://github.com/freebsd/freebsd-src/blob/main/sys/dev/evdev/input.h).
These are compatibility references; no source from either implementation is
incorporated into the zedBSD base system.

## Evidence and remaining boundaries

| Current claim | Production owner | Executable evidence |
| --- | --- | --- |
| Public layout, constants, and wrapper identity | [`input.h`](../../include/uapi/input.h), [FreeBSD wrapper](../../include/libc/dev/evdev/input.h) | in LP64 and ILP32 modes |
| Independent queues, read/poll/grab, overflow, and detach | [`input-device.c`](../../src/drivers/generic/input.c), [`input-queue.c`](../../src/drivers/generic/input.c) | — |
| Capability registration and current key/ABS state | [`input-capability.c`](../../src/drivers/generic/input.c) | and |
| Per-source physical/momentary input, console subscription, resync, and detach | [`input-device.c`](../../src/drivers/generic/input.c), [`input-subscriber.c`](../../src/drivers/generic/input.c), [`console.c`](../../src/drivers/generic/console.c) | and |
| HID descriptor/report parsing | [`hid-report.c`](../../src/drivers/usb/usb-hid.c) | and |
| USB HID Report-Protocol producers, hotplug, and generation-safe nodes | [`usb-hid.c`](../../src/drivers/usb/usb-hid.c), [`input-device.c`](../../src/drivers/generic/input.c), [`devfs.c`](../../src/kern/devfs.c) | — |
| Xzed evdev-only consumer | [Xzed input owner](../../userland/x11/xzed/input-posix.c) | and its |
| Noct 2.0.3 BeUI evdev consumer | zedBSD BeUI backend in the upstream release, adapted to this tree by [patch 0001](../../userland/base/noct/patches/0001-connect-zedbsd-target-adapter.patch) | — |

Registration requires `EV_SYN/SYN_REPORT`; malformed declarations and
undeclared producer events are rejected, keeping advertised capabilities and
the delivered public stream consistent. The ownership tests pass, as do the
Report-Protocol keyboard, relative mouse, and absolute tablet production
fixtures and the generation-safe cdev/devfs lifecycle checks. The QEMU tests
pass with xHCI and paired EHCI/UHCI, including hotplug, stale-fd isolation,
event-number reuse, console coexistence, and concurrent USB-root I/O, and
physical USB HID operation has been confirmed.

Xzed and the selected Noct 2.0.3 BeUI backend both discover
`/dev/input/eventN` by capabilities and consume evdev without the console
event interface. `/dev/mouse` is absent. The legacy
`/dev/console` continuous-event, input-mode, drain-input, and key-state ioctls
and their private event queue have been removed. Their request numbers remain
unused; unknown
console requests follow the ordinary TTY unsupported-operation path
(`EOPNOTSUPP`). Console read/poll still use the normal TTY discipline,
including termios and character input. Geometry/cursor operations and the
ISATTY request at number 13 remain. 