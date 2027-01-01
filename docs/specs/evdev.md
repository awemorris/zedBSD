# Input events (evdev)

Status: specification; experimental interface

`/dev/input/eventN` is zedBSD's event interface for keyboards, mice, tablets
and touch devices. Its behaviour follows Linux and FreeBSD evdev for the
keyboard and pointer subset it declares. It is an independent implementation:
there is no `<linux/input.h>`, the ioctl numbers are zedBSD's, and no source of
either system is incorporated. The public header is
[`<uapi/input.h>`](../../include/uapi/input.h); the FreeBSD-style path
[`<dev/evdev/input.h>`](../../include/libc/dev/evdev/input.h) only includes it.

The header declares the codes needed for ordinary PC keyboards and their
volume keys (`KEY_MUTE`, `KEY_VOLUMEDOWN`, `KEY_VOLUMEUP`), relative mice
with wheels, absolute pointers, pens, and basic multitouch position and
tracking. It is not the full Linux code catalogue, and a declared constant does
not mean that a device producing it exists.

## Nodes

- An `eventN` number is an allocation result, not a device identity. A program
  enumerates the nodes, reads identity and capabilities, and chooses by those.
- Detaching a device removes its pathname at once. The number stays reserved
  while any descriptor still refers to that device; those descriptors drain
  the records already queued, then see end-of-file and `POLLHUP`, and never
  see a later device. After the last one closes the number may be reused.
  When the table of nodes is exhausted, attaching fails; numbers are never
  aliased.
- Detaching first queues a release for every key and button the kernel knew to
  be held, followed by `SYN_REPORT`.
- The node accepts no `write`. Access is set by device-node permissions; the
  kernel does not trust a node by its number.
- The nodes are root's, group `wheel`, with a mode that follows the boot
  parameter `login=` ([kernel-boot-parameters](kernel-boot-parameters.md)):
  `0600` with `graphical`, where the session manager opens them for the
  compositor that holds the seat, and `0640` otherwise. The session manager sets
  the existing nodes to `0640` while the console has the screen.

## Event stream

`struct input_event` is a native `struct timeval`, a 16-bit `type`, a 16-bit
`code` and a signed 32-bit `value`: 24 bytes on LP64 and 20 bytes on i386
(where `time_t` is 64 bits). The timestamp is the kernel's monotonic time at
publication; the clock cannot be selected.

| Type | Meaning of `value` |
| --- | --- |
| `EV_KEY` | 0 release, 1 press, 2 repeat. Keys and buttons (`BTN_*`). |
| `EV_REL` | A delta (`REL_X`, `REL_Y`, `REL_WHEEL`, `REL_HWHEEL`). |
| `EV_ABS` | A current value in the range given by `EVIOCGABS` (`ABS_X`, `ABS_Y`, pressure, tilt, distance, multitouch slot, position, tracking id and tool). On a touch pad `ABS_MT_TOOL_TYPE` says whether a slot holds a finger (`MT_TOOL_FINGER`) or a contact the pad does not take for one (`MT_TOOL_PALM`): a resting palm, and on some pads a fingertip resting at an edge. A palm's slot tells where it landed and that it lifted; `BTN_TOUCH`, `BTN_TOOL_*`, `ABS_X` and `ABS_Y` leave it out, and a reader that does not know the tool must not take the slot for a finger. A contact may turn from a palm into a finger and back. A touch screen does not publish its palms. |
| `EV_MSC` | `MSC_TIMESTAMP`: a touch screen's own scan time in microseconds, sent before the `SYN_REPORT` of a frame of a screen that reports one. |
| `EV_SYN` | `SYN_REPORT` ends one logical update; `SYN_DROPPED` marks lost records. |

Reading:

- `read` returns whole records only. A buffer smaller than one record fails
  with `EINVAL`; an empty queue on a non-blocking descriptor fails with
  `EAGAIN`. `poll` reports readability when a whole record exists.
- A newly opened descriptor starts at the current position; older records are
  not replayed.
- Each open has its own cursor over a queue of 256 records per device. A reader
  that falls behind gets `SYN_DROPPED` as its next record and then resumes at
  the oldest record kept.
- A producer that loses input before publishing (a keyboard scan buffer that
  overflowed) replaces the device's key state atomically from an authoritative
  snapshot, then emits `SYN_DROPPED` and `SYN_REPORT`.

After `SYN_DROPPED` a program discards records up to the next `SYN_REPORT`,
then reads the current key and axis state before trusting later records.

## Queries (ioctl)

Implemented: `EVIOCGVERSION`, `EVIOCGID`, `EVIOCGNAME`, `EVIOCGPHYS`,
`EVIOCGUNIQ`, `EVIOCGPROP`, `EVIOCGBIT`, `EVIOCGKEY`, `EVIOCGABS`,
`EVIOCGRAB`, `EVIOCREVOKEOTHERS`. `EVIOCGREP`, `EVIOCSREP` and `EVIOCGLED` are declared but have no
handler. Any other request fails with `ENOTTY` and leaves the caller's memory
unchanged.

- `EVIOCGPROP` returns the `INPUT_PROP_*` bits the driver declared
  (`POINTER`, `DIRECT`, `BUTTONPAD`).
- `EVIOCGABS(axis)` succeeds only for an axis the device registered. The
  built-in relative pointers register none.
- Bitmaps (`EVIOCGBIT`, `EVIOCGKEY`, `EVIOCGPROP`) use the caller's native
  `unsigned long[]` layout: code `n` is bit `n % bits_per_word` of word
  `n / bits_per_word`. The natural size is rounded up to a whole word. A zero
  length succeeds and does nothing; a shorter buffer receives the leading bytes;
  extra bytes of a longer buffer are zeroed. Variable-length requests must use
  the output-direction encoding exactly.
- `EVIOCGRAB` with 1 gives the caller exclusive delivery among event readers;
  other readers see no records during the grab and resume at the current
  position when it ends. A grab does not disable the kernel console: keyboard
  text input continues.
- `EVIOCREVOKEOTHERS` with 0 makes the caller's open the device's only one.
  Every other open of the device, with its duplicates (`dup`, `fork`,
  `SCM_RIGHTS`), is revoked: its reads fail with `ENODEV` (a sleeping read is
  woken), its polls report `POLLERR` and `POLLHUP`, its other requests fail with
  `ENODEV`, and only `close` is of use to it. A grab one of them held ends.
  Opens made later are not affected. Only the superuser may (`EPERM`). The
  kernel console is not an open of the device and keeps its input.

A device registers the capabilities it will use, including `EV_SYN` /
`SYN_REPORT`. Events a producer did not declare are rejected, so what
`EVIOCGBIT` advertises matches what readers receive.

## Producers

Each producer owns one input device (identity, capabilities, key and axis
state, reader cursors, grab, detach state). The registration contract is in
[`<kern/input-device.h>`](../../include/kern/input-device.h) and the core in
[`src/drivers/generic/input.c`](../../src/drivers/generic/input.c).

- **Console keyboards** of the PC/AT and PC-98 families publish physical
  press, release and repeat. A console that can deliver only characters is a
  momentary source: each character that maps to a public key code is published
  as press, release and `SYN_REPORT` together, so `EVIOCGKEY` never holds a
  key that was not physically held. A platform whose console has no keyboard
  input publishes no key events. The console itself is a bounded kernel
  subscriber to the same stream, with its own per-source translation and
  resynchronisation state; it does not open an event node.
- **PS/2 mouse** ([`ps2-8042.c`](../../src/drivers/isa/ps2-8042.c)) and **PC-98
  bus mouse** ([`pc98-busmouse.c`](../../src/drivers/platform/pc98/pc98-busmouse.c))
  publish relative pointers.
- **USB HID** ([`usb-hid.c`](../../src/drivers/usb/usb-hid.c)) matches HID
  interfaces by class, fetches and parses the Report descriptor, and for a
  boot-subclass device requires a successful `SET_PROTOCOL(Report)`. It
  publishes keyboards, mice, tablets and touch devices with a truthful
  `BUS_USB` identity. A malformed or unsupported Report interface fails to
  attach; there is no fallback to the Boot protocol. Each interface has one
  interrupt-IN transfer and one event device.
- **Input bridge** `/dev/input/bridge`
  ([`<uapi/input-bridge.h>`](../../include/uapi/input-bridge.h); kernels with
  `CONFIG_DRIVER_INPUT_BRIDGE`): root only, up to `INPUT_BRIDGE_OPENS_MAX`
  opens. The first write is one `struct input_bridge_setup` (bus
  `BUS_BLUETOOTH` or `BUS_VIRTUAL`, identity, names, report descriptor);
  later writes are input reports as the device sent them (at most
  `INPUT_BRIDGE_REPORT_MAX` bytes). The kernel parses the descriptor as it does
  for USB and creates the devices it declares, which readers see as ordinary
  event nodes. FIDO descriptors are refused (`ENXIO`): a security key is not an
  input device (see [security keys](security-keys.md)). Closing the file removes
  the devices and releases their held keys. The Bluetooth daemon uses it.
- **Test injector** `/dev/input-inject`
  ([`<uapi/input-inject.h>`](../../include/uapi/input-inject.h); test kernels
  only, `CONFIG_INPUT_TEST_INJECT`): root only, declares a virtual pen, touch
  screen, touch pad, mouse or keyboard, which then behave like the USB devices
  of the same shape. It is not part of release images.

There is no `uinput` equivalent for ordinary programs.

## Consumers

The Keiland compositor and the X server `Xzed`
([`input-posix.c`](../../userland/x11/xzed/input-posix.c)) discover event
nodes by capability and use only this interface. The legacy `/dev/console`
event, input-mode, drain and key-state requests are gone and their numbers are
unused; unknown console requests fail as an ordinary unsupported TTY operation
(`EOPNOTSUPP`). `/dev/console` keeps normal TTY reading, termios, geometry and
cursor operations. There is no `/dev/mouse`.

## Differences from Linux and FreeBSD

| Property | zedBSD |
| --- | --- |
| Header | `<uapi/input.h>`; FreeBSD-style wrapper; no `<linux/input.h>` |
| ioctl numbers | zedBSD's ioctl encoding; names match, numbers are not binary-compatible |
| i386 event size | 20 bytes (64-bit `time_t`); Linux commonly uses 16 |
| Timestamp clock | fixed monotonic |
| Grab | excludes other event readers only; console input stays active |
| Revoke | no `EVIOCREVOKE`; `EVIOCREVOKEOTHERS` revokes every other open of the device |
| Event codes | the frozen subset in the header |
| Injection | no `uinput`; root-only bridge and test-only injector as above |
| Hot-unplug | node unpublished at once; number held until the last descriptor closes |
