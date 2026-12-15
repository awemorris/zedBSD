# Console, graphics and system controls

Status: specification; zedBSD-specific ABI

This document covers three device nodes whose requests are `ioctl`s:
`/dev/console` (text display controls), `/dev/graphics` (drawing on a simple
framebuffer) and `/dev/system` (machine administration, observation and
events). GPU nodes (`/dev/gpuN`) are a separate interface
([GPU device interface](gpu-interface.md)); input is
[evdev](evdev.md).

General rules:

- Use the target headers, not host ioctl numbers or structures. The
  [ABI selection](c-compatibility-profile.md) affects pointer-bearing records;
  records meant for both ILP32 and LP64 callers carry no native pointers (they
  use `uapi_ptr_t` or fixed 64-bit fields) and are checked by static assertions.
- Failures follow libc's `ioctl` convention (`-1` and `errno`). An invalid user
  address fails; it is never treated as a kernel pointer. An unsupported request
  generally returns `EOPNOTSUPP`; callers must not assume Linux's error mapping.
  Versioned records require the exact version, structure size and zero reserved
  fields.
- Node mode is 0666 by default; this does not override the handlers' own
  privilege checks or the graphics ownership rule. Node policy is in
  [`devfs.c`](../../src/kern/dev/devfs.c).

## Text console: `/dev/console`

Declared in [`<uapi/console.h>`](../../include/uapi/console.h), served by
[`console-device.c`](../../src/kern/tty/console-device.c) and
[`tty.c`](../../src/kern/tty/tty.c). Reading, writing, polling and termios take the
ordinary TTY path. The text display controls use ioctl group `'c'`:

| Number | Request (`KERN_CONSOLE_`) | Record |
| --- | --- | --- |
| 1 | `GET_SIZE` | `console_size`: rows, columns |
| 2 | `CLEAR` | none |
| 3 | `CLEAR_ROW` | `console_row` |
| 4 | `CLEAR_TO_EOL` | `console_position`: row, column |
| 5, 6 | `GET_CURSOR`, `SET_CURSOR` | `console_cursor`: row, column, visible |
| 7 | `SHOW_CURSOR` | `console_cursor` |
| 8 | `WRITE_AT` | `console_write_at`: position, attribute, user address, length |
| 13 | `ISATTY` | console-specific probe kept in the ABI |

Rows, columns and fields are 32-bit; `WRITE_AT.address` is a `uapi_ptr_t`.
Coordinates are bounded, and a write-at request is limited to 512 bytes. The
other numbers in the group (9 to 12, 14, 15) are unused; input events are not
part of this interface (see [evdev](evdev.md)); unknown requests fail as an
unsupported TTY operation.

Programs detect a terminal with `isatty` (termios) and identify it with
`ttyname_r` (device identity). A pseudo-terminal is a terminal but not
`/dev/console`: `tty` inside the desktop terminal prints `/dev/pts/N`.

## Graphics: `/dev/graphics`

Declared in [`<uapi/graphics.h>`](../../include/uapi/graphics.h); group `'g'`.
It is a simple drawing interface for platforms without a GPU stack: the PC/AT
backend ([`pcat-graphics.c`](../../src/drivers/platform/pcat/graphics/pcat-graphics.c))
and the PC-98 backend
([`pc98-graphics.c`](../../src/drivers/platform/pc98/graphics/pc98-graphics.c)).
Backends differ in modes and capabilities, so a program queries them instead of
assuming.

Ownership: opening `/dev/graphics` makes the open file description the single
owner. No usable backend gives `ENODEV`; a second independent open gives
`EBUSY`. Duplicated descriptors share ownership. The final close leaves
graphics mode and returns to the HAL text console. There is no framebuffer
`mmap`, no explicit leave request, and no native GPU takeover in this
interface. An ioctl from a file that is not the owner fails with `EBADF`.

| Number | Request (`KERN_GRAPHICS_`) | Purpose |
| --- | --- | --- |
| 1 | `GET_CAPS` | Capability bits (`KERN_GRAPHICS_CAP_FILL`, `LINE`, `PATTERN`, `BLIT_INDEX8`, `BLIT_RGB24`, `BLIT_MONO1`, `FLUSH`, `GLYPH`) and maximum size |
| 2 | `ENTER` | Give a preferred mode; read the mode actually selected (may differ) |
| 3 | `GET_MODE` | Read the active mode: size, bits per pixel, stride |
| 4, 5, 6 | `FILL_RECT`, `DRAW_LINE`, `PATTERN_FILL` | Primitive drawing |
| 7, 8 | `BLIT`, `BLIT_PATTERN` | Copy user pixels with explicit format and stride |
| 9 | `FLUSH` | Submit damaged rectangles |
| 10 | `GET_GLYPH` | Obtain the glyph representation (`KERN_GRAPHICS_GLYPH_MSB1`: most significant bit first) |
| 11 | `GET_MODES` | Enumerate modes through a capacity/count record |

`GET_CAPS`, `GET_MODES` and `ENTER` work before entering graphics; every other
request needs the entered state (`ENXIO`). Pixel formats are `INDEX8`, `RGB24`
and `MONO1`. Pixel, palette and mode-array addresses are `uapi_ptr_t`. The PC/AT
backend accepts at most 16 listed modes, 32 flush rectangles per call and rows
of 4096 bytes; strides, rectangles and sizes that overflow or fall outside the
display are refused. A client opens, queries capabilities, enters, draws with
the returned dimensions and stride, and closes. It leaves a display alone when
it gets `EBUSY` and rejects operations the capabilities do not list.

## System: `/dev/system`

Declared in [`<uapi/system.h>`](../../include/uapi/system.h) and
[`<uapi/mountinfo.h>`](../../include/uapi/mountinfo.h); group `'s'`; served by
[`system-device.c`](../../src/kern/dev/system-device.c). It exposes
ioctl operations rather than text. Access to the node does not authorise a
privileged operation; each handler checks the caller.

| Number | Request (`KERN_SYSTEM_`) | Record and authority |
| --- | --- | --- |
| 1 | `GET_INFO` | `system_info`: boot BIOS id, device and partition counts |
| 2 | `GET_DEVICE` | `system_device_info`: indexed device |
| 3 | `GET_VMSTAT` | `vm_statistics`: 64-bit memory accounting |
| 4, 5, 16 | `HALT`, `REBOOT`, `POWEROFF` | PID 1 only (`EPERM`); the checked shutdown precedes the platform action. A platform that cannot cut power answers `EOPNOTSUPP` to `POWEROFF` and init halts instead. |
| 6 | `GET_RESOURCES` | Live kernel object counts (not a history) |
| 7 | `GET_PROCESS` | `process_info`: the next process after the PID cursor; `ENOENT` at the end. `sleeping_threads` says how many threads sleep; for root, `wait_pc`, `wait_name` and `uninterruptible_threads` say where the first sleeping thread waits |
| 20 | `GET_PROCESS_ARGUMENTS` | `system_process_arguments`: a process's command line (at most 256 bytes), empty for another identity's process |
| 8 | `GET_FILE_USAGE` | Who uses a path (cwd, root, executable, open, mapped, socket); own UID or root |
| 9, 10 | `SWAP_ADD`, `SWAP_REMOVE` | `system_swap_control`; superuser |
| 11 | `GET_SWAP_SOURCE` | `system_swap_source_info`: source state (inactive, active, draining) and slots |
| 12 | `GET_MOUNTS` | `kern_mount_query` and `kern_mount_info` entries (see below) |
| 13, 14 | `GET_PCI_DEVICE`, `GET_USB_DEVICE` | The device at `index`; call with 0, 1, 2, ... until `ENOENT` |
| 15 | `DROP_CACHES` | Drops idle cache objects, for leak diagnosis |
| 17 | `EVENT_SUBSCRIBE` | Chooses the event classes of this open |
| 18 | `GET_POWER` | `system_power_info`: lid, AC, first battery, `KERN_SYSTEM_POWER_FLAG_CAN_SLEEP` |
| 19 | `SLEEP` | `system_sleep_request`; root only. See [power management](../architecture/power-management.md). |
| 21 | `SHOW_CONSOLE` | Returns the screen to the text console, kernel messages included; root only |
| 22, 23, 24 | `FIRMWARE_VARIABLE_GET`, `_SET`, `_NEXT` | Firmware variables (UEFI); root only; `EOPNOTSUPP` without a variable store |

Notes:

- Process and file-usage enumeration does not promise a frozen process
  population. For a non-root caller, another UID's command text and controlling
  terminal are redacted, though not all its statistics.
- Swap control version 1 is the request ABI; it is unrelated to the on-disk swap
  format. Runtime changes use backing claims and draining rather than rewriting
  boot parameters. Use `/sbin/swapon` and `/sbin/swapoff` instead of the ioctls.
- `GET_MOUNTS`: a 32-byte header followed by `capacity` entries of 544 bytes
  (`KERN_MOUNT_INFO_MAX`, 64 at most). If `capacity` is too small the call fails
  with `ENOSPC` and returns the needed `count` without entries. Membership is
  captured together; paths resolve like `getcwd`, so a concurrent rename can make
  one fail. A snapshot does not reserve against later mounts or renames.
- Use the `halt`, `reboot` and `poweroff` commands, which coordinate with init
  ([service shutdown](init-services.md)), rather than the stop ioctls.
- Resource counts are live: a boot worker that retires later can shift the
  baseline, so one before/after subtraction does not prove a leak.
- Firmware variables are named by a space (on UEFI, the vendor GUID in lowercase
  text) and a name; values are at most 65536 bytes. `GET` reports `ERANGE` with
  the needed size when the buffer is small; `SET` with size 0 deletes; `NEXT`
  walks the variables, starting from an empty name, until `ENOENT`.

### Events

An open names the classes it wants with `EVENT_SUBSCRIBE` before reading;
`read` then returns whole 128-byte `struct system_event` records (a smaller
buffer, or an open that has not subscribed, fails with `EINVAL`), waits unless
non-blocking (`EAGAIN`), and `poll` is readable while one waits. Each open keeps
`KERN_SYSTEM_EVENT_QUEUE` (64) records; on overflow the oldest are dropped and
the next read begins with an `OVERFLOW` event whose value is the count lost,
after which the reader asks for current state again.

| Class | Meaning |
| --- | --- |
| `KERN_SYSTEM_EVENT_POWER` | power and sleep buttons |
| `LID`, `AC`, `BATTERY` | lid, AC adapter, battery state |
| `DISK`, `INPUT`, `NETWORK`, `CAMERA` | device added or removed |
| `USB` | USB device attached or detached; a smart card slot's card in or out |
| `OVERFLOW` | events were lost (always delivered) |

Each record has an action (`ADD`, `REMOVE`, `CHANGE`, `PRESS`), a value, a
sequence number, a monotonic time, a subject (`"lid"`, `"da0s1"`, `"event5"`,
`"ue0"`) and space-separated `key=value` details.
