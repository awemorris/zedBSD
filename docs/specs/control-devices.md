# Console, graphics and system controls

Status: specification; zedBSD-specific ABI

This document covers three device nodes whose requests are `ioctl`s:
`/dev/console` (text display controls), `/dev/graphics` (drawing on a simple
framebuffer) and `/dev/system` (machine administration, observation and
events). It ends with the terminals of serial ports (`/dev/ttyU<N>`), which
have no requests of their own beyond the terminal interface. GPU nodes
(`/dev/gpuN`) are a separate interface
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
| 32 | `GET_PROCESS_MEMORY` | `system_process_memory`: the resident and shared bytes of one process, for any caller, and with the `DETAIL` flag, for its own UID or root, the proportional, unique and swapped bytes from a walk of its pages; the GPU memory held for its opens, apart from all of these; `valid` names the fields that are filled in |
| 8 | `GET_FILE_USAGE` | Who uses a path (cwd, root, executable, open, mapped, socket); own UID or root |
| 9, 10 | `SWAP_ADD`, `SWAP_REMOVE` | `system_swap_control`; superuser |
| 11 | `GET_SWAP_SOURCE` | `system_swap_source_info`: source state (inactive, active, draining) and slots |
| 12 | `GET_MOUNTS` | `kern_mount_query` and `kern_mount_info` entries (see below) |
| 13, 14 | `GET_PCI_DEVICE`, `GET_USB_DEVICE` | The device at `index`; call with 0, 1, 2, ... until `ENOENT` |
| 15 | `DROP_CACHES` | Drops idle cache objects, for leak diagnosis |
| 17 | `EVENT_SUBSCRIBE` | Chooses the event classes of this open |
| 18 | `GET_POWER` | `system_power_info`: lid, AC, first battery, `KERN_SYSTEM_POWER_FLAG_CAN_SLEEP` |
| 19 | `SLEEP` | `system_sleep_request`; root only. See [power management](../architecture/power-management.md). |
| 21 | `SHOW_CONSOLE` | Returns the screen to the text console; kernel messages turned off with `CONSOLE_LOG` stay off; root only |
| 22, 23, 24 | `FIRMWARE_VARIABLE_GET`, `_SET`, `_NEXT` | Firmware variables (UEFI); root only; `EOPNOTSUPP` without a variable store |
| 31 | `CONSOLE_LOG` | `uint32_t`, `KERN_SYSTEM_CONSOLE_LOG_OFF` or `_ON`: keeps the kernel's messages off the console or writes them there again (see [kernel boot parameters](kernel-boot-parameters.md)); they stay in the log. `init` asks for off as it starts. Root only (`EPERM`); `EINVAL` for another value |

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

## Serial ports: `/dev/ttyU<N>`

Status: specification; zedBSD-specific node names

A serial port is a terminal whose other end is a UART on a USB serial adapter.
It is served by the serial-port backend of
[`tty.c`](../../src/kern/tty/tty.c), is made by the adapter's driver
([common part](../../include/drivers/usb/usb-serial.h), chip drivers for
[PL2303](../../include/drivers/usb/usb-pl2303.h) and
[FTDI](../../include/drivers/usb/usb-ftdi.h)), and is used with the ordinary
terminal interface (`<termios.h>`, [`<uapi/termios.h>`](../../include/uapi/termios.h)):
`read`, `write`, `poll`, `tcgetattr`, `tcsetattr`, `tcdrain`, `tcflush`,
`tcsendbreak`, the job-control rules and the controlling-terminal rules of the
other terminals. This section lists only what is particular to a serial port.
The adapters are described in `usb-serial(4)`, `usb-pl2303(4)` and
`usb-ftdi(4)`.

### The node

- One node for each UART: a PL2303 has one, an FT232R or FT232H has one, an
  FT2232 has two and an FT4232 has four (each is a separate interface of the
  adapter). The node is `/dev/ttyU<N>`, where `N` is the lowest free number
  from 0 to 15 at the time the UART is attached. At most 16 ports exist at
  once.
- The device number is major `0x001c`, minor `N`.
- Mode `0660`, owner root, group `dialer` (gid 68). `chown` and `chmod` stay
  with the device number in the usual way of [devfs](../../userland/base/man/man4/devfs.4).
- The kernel log names each port when it appears and when it goes, for example
  `ttyU0: usb-pl2303 PL2303 HX at usb1 port 2` and `ttyU0: removed`; this is
  the only way to learn which adapter has which number.
- When the adapter is unplugged the node disappears. If a file is still open on
  it, the number stays taken until every such file is closed, and an adapter
  plugged in meanwhile gets the next number.

### Open and close

- A port opens for reading, writing or both. A session leader that opens it
  without `O_NOCTTY` takes it as its controlling terminal, as with the slave of
  a [pseudo-terminal](../../userland/base/man/man4/pty.4).
- The first open readies the adapter, applies the settings the terminal holds,
  and raises DTR and RTS. If the speed is `B0`, the lines stay down.
- With `CLOCAL` set (the initial state) an open never waits. With `CLOCAL`
  clear and DCD down, an open that may block waits until DCD is raised
  (interrupted by a signal with `EINTR`); an open with `O_NONBLOCK` does not
  wait.
- The last close sends what the port still holds (waiting at most two seconds
  for the adapter driver to take the terminal's output, and then at most two
  more for it to leave the adapter's transmitter), then lowers DTR and RTS if `HUPCL` is set, and quiets the adapter. Output that
  could not be sent in that time is dropped, and input nobody read is dropped
  when the port is next opened.
- The settings are kept across opens, so a program can set a speed with `stty`
  on its standard input and another program can then use the port. Unplugging
  the adapter and plugging it in again restores the initial settings.
- Initial settings: 9600 baud, 8 data bits, no parity, one stop bit, `CREAD`,
  `CLOCAL` and `HUPCL`; the input, output and local flags are those of a
  pseudo-terminal (`ICRNL`, `IXON`, `OPOST`, `ONLCR`, `ECHO`, `ICANON` and so
  on).

### Line settings

| Item | PL2303 | FTDI |
| --- | --- | --- |
| Speed | the names `B75` to `B230400` of `<termios.h>` | `B200` to `B230400` |
| Data bits | 5 to 8 | 7 and 8 |
| Parity | none, even, odd | none, even, odd |
| Stop bits | 1 or 2 (2 with 5 data bits is sent as 1.5) | 1 or 2 |
| Flow control | `IXON` and `IXOFF` (done by the terminal, in software) | the same |

- A speed is taken when the adapter can make a rate within 3% of it; the speed
  reported afterwards is the one asked for. Speeds above 230400 and hardware
  flow control (`CRTSCTS`) are not implemented: the headers do not name them,
  and the adapters' hardware flow control stays off.
- Different input and output speeds are not taken (the adapter has one rate).
  `B0` lowers DTR and RTS, and any other speed raises them again.
- An item the adapter cannot take is left as it was, and `tcgetattr` reports
  the line as it really is, as for the serial line of the console. `tcsetattr`
  still succeeds and applies the other items.
- Anyone who has the node open may change the line. The restriction to the
  superuser and the console's controlling terminal that applies to the
  console's own serial line does not apply to a port.

### Receiving and sending

- Received bytes are held in the adapter driver until the terminal can take
  them. A reader that is slow makes the driver stop asking the adapter for
  more, so no byte is lost in the kernel; what the adapter cannot hold when
  the sender does not stop for `XOFF` is lost in the adapter.
- A byte received with an error follows the input flags of the terminal
  (`IGNBRK`, `BRKINT`, `IGNPAR`, `PARMRK`, `INPCK`): a break, a parity error
  or a framing error is dropped, turned into a null byte, marked, or (for a
  break with `BRKINT`) turned into `SIGINT`. An overrun is reported as data.
- A write puts bytes in a ring of 4096 bytes and returns when they have fit;
  it waits for room, or fails with `EAGAIN` under `O_NONBLOCK`. `tcdrain`
  waits until the adapter has sent what it was given.

### Modem lines and break

- DTR and RTS are driven by the kernel only: raised at the first open (unless
  `B0`), lowered by `B0` and, with `HUPCL`, by the last close. The requests
  that read and set them (`TIOCMGET`, `TIOCMSET`, `TIOCMBIS`, `TIOCMBIC`) are
  not implemented.
- CTS, DSR, DCD and RI are read from the adapter. Only DCD is used: when it
  falls while `CLOCAL` is clear, the terminal is hung up (below). The lines
  cannot yet be read by a program.
- `tcsendbreak` sends a break of 250 ms for a duration of 0, and of 250 ms
  times the duration for 1 to 10; a longer duration sends 2.5 s. A PL2303
  clone that stalls the read of its line coding cannot send a break, and
  `tcsendbreak` then does nothing. `TIOCSBRK` and `TIOCCBRK` are not
  implemented.
- A received break is delivered as described above.

### Hangup and removal

- When DCD falls with `CLOCAL` clear, and when the adapter is unplugged, the
  terminal is hung up: the foreground process group of its controlling session
  receives `SIGHUP` and `SIGCONT` and the session loses the terminal. From
  then on a `read` returns 0 and a `write` fails with `EIO`; after an
  unplug `ioctl` fails with `EIO` and `poll` reports `POLLHUP` too.
- A hangup caused by DCD ends when every file of the port has been closed; the
  next open starts afresh. A hangup caused by unplugging does not end: the
  files remain open until the program closes them, and the node is gone.
- An adapter that is unplugged while files are open does not disturb the
  kernel; the kernel never frees the port's terminal structure, because a
  process may still hold it as its controlling terminal.
