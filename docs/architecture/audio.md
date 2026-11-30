# Audio Architecture and Sound Subsystem

Status: target architecture, with the current state marked

This document describes how sound works in zedBSD: the kernel sound devices,
the sound server `/sbin/audiod`, the shared-memory ring that carries samples
between a client and `audiod`, and the clients above it (the Keiland desktop
and, as a compatibility layer, a PulseAudio-style client library).

Sections 1 to 7 describe the architecture the system is built to. Where the
code does not match it yet, the text says "current state" or "not yet
implemented". Section 8 lists every such place in one table.

---

## 1. Design rules

1. **Layers.** From the bottom up: the kernel audio device drivers; the
   kernel's zero-copy path (mmap of the DMA ring), used when the hardware
   supports it; the kernel's copying streaming path (`read()` and `write()`);
   `audiod`, the user-space sound server; and, above `audiod`, its clients:
   `libpulse` (a PulseAudio-compatible client library) and Keiland (the
   desktop and compositor).
2. **The kernel only moves samples.** The kernel sound layer provides the
   zero-copy and streaming paths and nothing else. It exposes exactly the
   formats the driver provides. It does no format conversion and no mixing,
   even for hardware without a volume control.
3. **`audiod` does all conversion and mixing.** `audiod` shows its clients
   the device's native formats. For output it also always accepts S16LE
   stereo at 44.1 kHz and converts it, whatever the device supports. For
   input (microphones) it also always provides S16LE stereo and S16LE mono
   at 44.1 kHz, converting from the device's native format.
4. **Hot-plug is event-driven.** Software learns of a sound device coming or
   going from the kernel's `/dev/system` event subscription
   (`KERN_SYSTEM_EVENT_SUBSCRIBE`). It does not scan `/dev` periodically.

The reasons: samples cross the user/kernel boundary at most once and, where
the hardware allows, not at all; one process owns the device, so several
applications can play at once; and every conversion lives in one place in
user space, where a bug cannot crash the kernel and a better algorithm can
be shipped without touching a driver.

---

## 2. Layers and data paths

```
 Applications
   |  kl_audio_* (libkeiland)                   PulseAudio API
   v                                                  |
 Keiland compositor (wayland)                      libpulse       [not yet in the tree]
   - streams for applications, volume, routes        |
   - Settings > Sound                                |
   |                                                 |
   |   /run/audiod.sock: control messages only       |
   +----------------------+--------------------------+
   |   shared-memory ring per stream: the samples
   v
 audiod
   - mixing, rate / format / channel conversion
   - software volume when the device has none
   - endpoints and routes (speaker, microphone, Bluetooth, calls)
   |
   +--- zero-copy: mmap of the DMA ring ---+--- copy: write() / read() ---+
                                            |
                                            v
 Kernel sound framework (src/drivers/audio/): /dev/dspN, /dev/mixerN
   |
 Drivers: HDA, USB audio, Raspberry Pi 4 jack, Raspberry Pi 5 HDMI,
          VisionFive 2 jack
```

| Layer | Responsibility | Does not do |
| --- | --- | --- |
| Drivers | Program the hardware, publish the formats it takes, run the DMA ring, report its position, apply a hardware volume when there is one. | Convert, mix, or emulate a missing volume control. |
| Kernel sound framework | Publish `/dev/dspN` and `/dev/mixerN`, own the ring, check that a format is one the driver listed, offer mmap and `read`/`write`. | Convert, mix, resample, or scale. |
| `audiod` | Own the device; mix every client's stream; convert formats, channel counts and rates; apply the software volume; choose where sound goes (routes); tell clients what the device supports. | Touch hardware other than through `/dev/dspN` and `/dev/mixerN`. |
| Keiland and `libpulse` | Speak `audiod`'s protocol on behalf of applications and the user (streams, volume, device and format choice). | Open `/dev/dspN`. |

Two data paths run between `audiod` and the kernel:

- **Zero-copy (mmap).** `audiod` maps the playback ring with
  `mmap(fd, 0, mmap_bytes, PROT_READ | PROT_WRITE, ...)`, mixes straight into
  it a little ahead of the hardware position, and starts it with
  `KERN_AUDIO_SET_TRIGGER`. The position comes from `KERN_AUDIO_GET_OPTR`.
  The kernel can map the capture ring read-only in the same way
  (`GET_IPTR`); `audiod` does not use that yet (section 8).
- **Copy.** `audiod` writes one fragment at a time with `write()` and reads
  captured fragments with `read()`. This path is for hardware that cannot
  map its ring.

Between a client and `audiod` no sample crosses the socket: each stream has a
ring in shared memory (section 5).

---

## 3. The kernel sound layer

### 3.1 Nodes and the framework

A driver calls `drv_audio_register()` (`include/drivers/audio/audio.h`) with
its lists of formats (one for playback and, when capture differs, one for
capture) and a small table of operations (`prepare`, `start`,
`stop`, `position`, and optionally `get_volume` and `set_volume`). The
framework publishes two nodes, `/dev/dspN` for the samples and
`/dev/mixerN` for the volume. N is the lowest free number, so it is reused
after a device goes away. Both nodes are mode 0666.

- `/dev/dspN` has one open at a time (a second open fails with `EBUSY`). The
  open's access mode picks the directions: `O_WRONLY` playback, `O_RDONLY`
  capture, `O_RDWR` both (the only way to map a playback ring).
- The framework owns the ring: one coherent DMA buffer of 8 fragments of
  4096 bytes. The hardware raises one interrupt per fragment.
- The ioctls are in `include/uapi/audio.h` (`KERN_AUDIO_*`): `GET_FORMAT`,
  `SET_FORMAT`, `GET_IFORMAT`, `SET_IFORMAT`, `GET_FORMAT_ENTRY`,
  `GET_BUFFER`, `GET_OSPACE`, `GET_ISPACE`, `DRAIN`, `FLUSH`, `GET_DELAY`,
  `GET_CAPS`, `GET_OPTR`, `GET_IPTR`, `SET_TRIGGER`, and on the mixer node
  `GET_VOLUME` and `SET_VOLUME`.
- A device posts `KERN_SYSTEM_EVENT_AUDIO` events on `/dev/system` when its
  nodes are published and withdrawn (section 7).
- When the hardware goes away while the node is open (a USB device pulled
  out), the driver calls `drv_audio_disconnect()`: requests fail with
  `ENODEV`, `poll` reports `POLLHUP`, the holder closes the node, and the
  nodes are withdrawn.

### 3.2 Formats

A format is an encoding (`S16_LE`, `S24_3LE`, `S24_LE`, `S32_LE`, `U8`), a
channel count (1 to 32) and a rate. Each direction has its own list, exactly
what the hardware takes, and its own format: a USB microphone may record S16
mono at 48 kHz while the same device plays S16 stereo.

- `KERN_AUDIO_GET_FORMAT_ENTRY` lists a direction's formats: the caller sets
  `direction` (`KERN_AUDIO_DIRECTION_PLAYBACK` or `_CAPTURE`) and `index`
  and asks for 0, 1, 2 and so on until `ENOENT`. It changes nothing and
  works on any open.
- `KERN_AUDIO_SET_FORMAT` sets the format of each direction of the open
  whose list has it exactly; a direction whose list lacks it keeps its own.
  When no direction of the open has it, it fails with `EINVAL` and reports
  the format that stays in effect. `GET_FORMAT` (and `GET_BUFFER`'s frame
  size) reports the playback's format, or the capture's on an open without
  playback.
- `KERN_AUDIO_GET_IFORMAT` and `SET_IFORMAT` read and set the capture's
  format alone, on an open that has capture.
- A change of a direction while it runs or holds data fails with `EBUSY`. A
  new open starts each direction with the first format of its list.

The kernel does not convert between formats, change the channel count,
resample, scale samples, or mix. Whatever a program writes is what the
driver sends to the hardware, and what it reads is what the hardware
recorded.

### 3.3 Zero-copy and streaming

`KERN_AUDIO_GET_CAPS` tells what a node can do and the size of the mapping.
A direction is mapped before any `read`/`write` has moved it; afterwards
`read`/`write` of that direction fail with `EBUSY` until close. `GET_OPTR` and
`GET_IPTR` report the frontier of a mapped direction in the manner of OSS.

The mapping is the framework's ring itself; `mmap_lead_bytes` is zero.

How each driver feeds the hardware, which decides whether mapping is truly
zero-copy:

| Driver | Direction | Formats it lists | Hardware volume | Ring and DMA |
| --- | --- | --- | --- | --- |
| HDA (`pci-hda.c`) | playback, capture when the codec has an input | each converter's own list: S16, and S32 when the converter has 32-bit samples, at every rate from 8 to 192 kHz it reports; stereo for the DAC, stereo or mono as the ADC is | amplifier gain and mute, when the codec's amplifier has steps | The controller's DMA reads the framework ring. |
| USB audio (`usb-audio*.c`) | playback and capture the device offers | each direction's own list: every encoding, channel count (up to 32) and rate its alternate settings (and a few common rates for continuous ranges) provide; a 24-bit sample in four bytes is S32_LE, as it is left-justified | Feature Unit volume and mute, when the unit of the device's volume has a writable level | Isochronous packets are planned over the framework ring. |
| Raspberry Pi 4 jack (`rpi4-audio.c`) | playback | S16 stereo 48 kHz and 44.1 kHz | none | The PWM needs duty words, so the driver converts each fragment of the ring into a second buffer at its interrupt; the DMA reads that buffer. |
| Raspberry Pi 5 HDMI (`rpi5-hdmi-audio.c`) | playback | S16 stereo 48 kHz | none | The HDMI FIFO needs IEC 60958 subframes, so the driver converts as the Pi 4 driver does. |
| VisionFive 2 jack (`vf2-pwmdac.c`) | playback | S16 stereo (one rate) | none | The DMA feeds the ring to the PWM-DAC as it is. |

On the Pi 4 and Pi 5 the conversion is the hardware's own wire encoding of
the single format the device lists, not a format offered to programs. It does
mean the mapped ring is not what the hardware reads there, so those two
drivers are not zero-copy end to end.

The Pi 5 driver reuses the HDMI port the firmware set up and never changes
the mode. It offers the first port that is out of reset, has clocks running,
sends HDMI and sees a sink; a boot without a sink offers no device. A kernel
thread watches a running stream and, when the port stops taking sound (sink
unplugged, clocks stopped), advances the stream by a clock and drops the
sound so writers and drains do not stall.

### 3.4 Volume

`/dev/mixerN` reads and sets a volume in percent per channel plus a mute
flag. It exists for every device, but only a driver with a hardware control
supplies `get_volume`/`set_volume`. Without `set_volume`, `SET_VOLUME` fails
with `ENOTSUP` and `GET_VOLUME` reports 100 percent, unmuted. A USB device
offers them only when the Feature Unit of its volume (playback's when it
plays) has a writable level. No driver scales samples in software; the
software volume is `audiod`'s (section 4.3).

---

## 4. `audiod`

`/sbin/audiod` is a single thread with one `poll` loop over the listening
socket, each client, and the sound device. It starts as a service
(`/etc/service.d/audiod`) when enabled in `/etc/rc.conf`. It is the only
program that is meant to open `/dev/dspN`.

### 4.1 Devices and routes

- At start `audiod` opens `/dev/dsp0` and `/dev/mixer0`. A missing device is
  not an error: the streams then run on a clock of their own at 48 kHz stereo
  and the sound goes nowhere.
- Each `/dev/dspN` it finds becomes an internal *endpoint*: a speaker for
  output, a microphone for input. Daemons (Bluetooth, a modem) register
  endpoints of their own, each with a ring in shared memory. Two *routes*,
  media and call, say which output and input each uses. The desktop chooses
  routes; changing the media route switches the device `audiod` has open.
- When the output a route uses goes away, the media streams that were
  playing are held (not read) until their client starts them again or the
  desktop chooses another output.
- On playback `audiod` uses the mmap path when the node reports
  `KERN_AUDIO_CAP_MMAP`, otherwise `write()`. Capture uses `read()`.

Current state: the device must have a stereo format (`audiod` tries to set
S16 stereo 48 kHz when the first format is not stereo and refuses a device
that will not take a stereo format). It tracks `/dev/dsp0` to `/dev/dsp6`.

### 4.2 Format negotiation

*Toward the device.* The kernel has no format list ioctl, so `audiod`
builds its list of the device's native formats by trying `SET_FORMAT` for
each of five encodings at 44.1, 48, 88.2, 96, 176.4, 192 and 384 kHz in
stereo, and then restores the active format. It reports the active format in
the `WELCOME` reply, and the list in `FORMAT_LIST`/`FORMAT_INFO`. A client
(the Settings Sound page, through Keiland) can switch the active hardware
format with `FORMAT_SET`; `audiod` reopens the device in it and resets every
stream's converter.

*Toward clients.* `STREAM_CREATE` takes any combination of sample format
`S16_LE`, `S32_LE` or `F32_LE`, 1 or 2 channels, and a rate from 8000 to
192000 Hz, whatever the device runs at. S16LE stereo 44.1 kHz is therefore
always accepted for playback, and S16LE stereo or mono at 44.1 kHz is always
available for capture. Anything else is `EINVAL`.

Current state: the native-format list `audiod` shows holds only stereo
formats of the rates above, and may name encodings (`S24_3LE`, `S24_LE`,
`U8`) that a client cannot use as a stream format, since streams are S16, S32
or F32. A device that lists mono or other rates in its driver table does not
show them.

### 4.3 Mixing, conversion and volume

Inside `audiod` every sample is a 32-bit signed value at the top of a 64-bit
accumulator, stereo. For each device period `audiod`:

1. reads each running playback stream from its ring (a mono stream plays on
   both channels), converting its encoding (S16, S32, F32) to that scale and
   its rate to the device's, and adds it at the stream's volume;
2. adds the feedback sound when one was asked for, and applies the route
   (to a daemon's endpoint instead of the device, or a call's voice);
3. applies the device volume in software when the device has none, with a
   curve of 50 dB per decade so equal steps sound even;
4. writes the sum, saturated, in the device's native encoding (U8, S16, S24,
   S32), into the mapped ring or a scratch fragment.

Capture runs the other way: the device period is turned into stereo, the
capture stream's rate is produced from it, and a mono stream records the
average of the two channels.

Rates of application streams are converted by linear interpolation with a
32.32 fixed-point position; equal rates never interpolate. A higher-quality
adaptive converter (a polyphase Kaiser-windowed sinc, with a controller that
follows clock difference) exists in `asrc.c` and is used for daemon endpoints
such as Bluetooth, not for application streams.

Volume has three layers: a per-stream volume (`STREAM_VOLUME`, 65536 is
unity), the device volume (`DEVICE_VOLUME`, 0 to 100), and the call gain.
The device volume goes to `/dev/mixerN` when the device takes it; when
`SET_VOLUME` is refused, `audiod` applies it itself and reports it the same
way.

---

## 5. The `audiod` protocol and the shared-memory ring

`audiod` listens on `/run/audiod.sock` (mode 0666) and speaks
length-prefixed messages defined in `userland/base/audiod/protocol.h`. The
socket carries control only.

### 5.1 Establishing a stream

1. The client sends `HELLO { version }`. `audiod` answers `WELCOME` with the
   agreed protocol version (1 or 2), whether an output exists, and the active
   device's format, channel count, rate and period size.
2. The client sends `STREAM_CREATE` with the direction (playback or capture),
   the format, channels, rate, ring size and period, and in version 2 a role
   (media or alert).
3. `audiod` creates the ring with `shm_open()`, unlinks the name at once
   (the memory is anonymous), sizes it to a 4096-byte header plus the ring in
   whole pages, and replies `STREAM_CREATED` with the descriptor in
   `SCM_RIGHTS`.
4. `STREAM_START`, `STREAM_STOP`, `STREAM_DRAIN` (answered by `DRAINED` once
   the device has played everything), `STREAM_FLUSH`, `STREAM_VOLUME` and
   `STREAM_DESTROY` control the stream. `UNDERRUN`, `OVERRUN` and `REQUEST`
   events flow back. `SUBSCRIBE` selects volume, endpoint and route change
   notifications.

Version 2 adds endpoints and routes (`ENDPOINT_*`, `ROUTE_*`, `CALL_*`) and
`FORMAT_LIST`/`FORMAT_SET`. Registering endpoints and setting calls is limited
to root and the Bluetooth daemon; choosing routes to root, that daemon and
the desktop's user.

### 5.2 Layout and synchronization

```
Offset 0       +----------------------------------------------------------+
               | struct audiod_shm_header (one 4096-byte page)            |
Offset 4096    +----------------------------------------------------------+
               | Ring storage: capacity_frames * frame_bytes,             |
               | rounded up to whole pages                                |
               +----------------------------------------------------------+
```

The header holds the magic (`AUDD`), version, format, channels, rate,
`frame_bytes`, `capacity_frames`, `period_frames`, and then the positions,
each written by one side only and placed on a cache line of its own:

- `write_position`: written by the client (playback) or `audiod` (capture);
- `read_position`: written by `audiod` (playback) or the client (capture);
- `played_position` with `played_time_ns` (`CLOCK_MONOTONIC`): what has been
  heard, for latency and lip-sync;
- `underruns`, `overruns` and a `state` word.

Positions count frames and only grow. Each has a sequence word so that on a
32-bit machine, where a 64-bit store is not atomic, a reader retries a torn
read; where an 8-byte atomic is lock-free the sequence is unused. `audiod`
checks a client's positions on every period and marks a stream broken, rather
than trusting it, if they are inconsistent; a fault in memory a client shrank
ends that stream only.

---

## 6. Clients

### 6.1 Keiland (the desktop)

Applications play sound through `libkeiland` (`kl_audio_*`): each stream
connects to the Keiland compositor over the Wayland connection and receives
a ring. The compositor checks the request (S16, S32 or F32; 1 or 2 channels;
8000 to 192000 Hz) and opens its own connection to `audiod` for the stream
(`libkeiland-backend-zedbsd/audio-stream-zedbsd.c`), passing the ring
through. A second backend connection (`audio-zedbsd.c`) follows the volume,
endpoints, routes and hardware format: it says `HELLO` and `SUBSCRIBE`,
reads change reports, and sends `DEVICE_VOLUME`, `FEEDBACK`, `ROUTE_SET`,
`FORMAT_LIST` and `FORMAT_SET`. The system bar's volume control and
Settings > Sound use it. That page shows the volume and mute, the output
devices, the input devices, and the device's formats as `audiod` lists them,
and saves the choices to restore at the next start.

Keiland therefore sees the device's native formats (through `FORMAT_LIST`)
and any application format it can pass (through `STREAM_CREATE`), exactly as
section 4.2 says.

### 6.2 `libpulse`

Browsers and cross-platform libraries typically play sound through the
PulseAudio client API. The intent is a small clean-room `libpulse.so.0` that
translates that API into `audiod`'s protocol, with no PulseAudio or PipeWire
server and no D-Bus. The intended mapping:

| PulseAudio call | `audiod` action |
| --- | --- |
| `pa_context_connect()` | Connect to `/run/audiod.sock`, `HELLO`/`WELCOME`. |
| `pa_stream_connect_playback()` / `_record()` | `STREAM_CREATE`, receive the ring, `mmap()` it. |
| `pa_stream_write()` | Copy samples into the ring, advance `write_position`. |
| `pa_stream_begin_write()` | Return a pointer into the ring so a decoder writes in place. |
| `pa_stream_cork()` | `STREAM_START` / `STREAM_STOP`. |
| `pa_stream_get_latency()` / `_get_time()` | From `played_position` and `played_time_ns`. |
| `pa_stream_drain()` / `_flush()` | `STREAM_DRAIN` / `STREAM_FLUSH`. |

Format conversion stays in `audiod`: the library hands over the sample spec
the application asked for.

Not yet implemented: there is no `libpulse` in the source tree, and the
Chromium build does not use PulseAudio. Applications reach `audiod` through
`libkeiland` and Keiland (section 6.1).

---

## 7. Hot-plug

Rule 4 says a sound device appearing or disappearing is learned from the
kernel's event queue. A program opens `/dev/system`, subscribes to the
classes it wants with `KERN_SYSTEM_EVENT_SUBSCRIBE`, and reads fixed-size
`struct system_event` records (`include/uapi/system.h`) or polls the
descriptor. That interface exists today; Keiland, `sessiond`, the volume daemon
and the Bluetooth daemon already subscribe to it for other classes.

The event classes today are power, lid, AC, battery, disk, input, network,
USB and camera. There is no audio class: the kernel does not post an event
when `drv_audio_register()` publishes a node or when a device is withdrawn.
The USB class announces a device on the bus, which can be before its audio
driver has published `/dev/dspN`, so it is not a substitute.

Current state: `audiod` does not subscribe to `/dev/system`. Every second it
calls `stat()` on `/dev/dsp0` to `/dev/dsp6` and probes a node that is new
or that has changed (`userland/base/audiod/route.c`). The only event-driven
part is the loss of a device `audiod` already has open: `poll` returns
`POLLHUP`, and `audiod` closes it and removes its endpoints. A device that
appears after `audiod` started becomes an endpoint but is not selected
automatically; the desktop or a client must set the route. Bluetooth
endpoints come from the Bluetooth daemon over the protocol and are not
scanned.

---

## 8. Current state against the rules

| Rule | State |
| --- | --- |
| 2. Kernel exposes exactly the driver's formats, no conversion, no mixing | Yes. Each direction has its own list, enumerated by `GET_FORMAT_ENTRY`. The framework converts and mixes nothing, and no driver scales samples. The Pi 4 and Pi 5 drivers re-encode the ring into the hardware's wire format (PWM duty words, IEC 60958 subframes); this is the hardware's fixed encoding of the listed format, not a conversion. |
| 2. Zero-copy when the hardware supports it | The mmap path exists for both directions and `audiod` uses it for playback. `audiod` captures with `read()`. On the Pi 4 and Pi 5 the mapped ring is not what the hardware reads. |
| 3. `audiod` shows clients the native formats | `FORMAT_LIST` shows stereo formats found by probing at fixed rates, for the active output device only. Mono and other rates are never probed. Some listed encodings cannot be used as a stream format. |
| 3. Output always accepts S16LE stereo 44.1 kHz | Yes, for any device `audiod` accepts (stereo-capable). |
| 3. Input always provides S16LE stereo and mono 44.1 kHz | Yes for a device that is stereo and used for both directions. By reading the code (not exercised): a capture device on a different unit than the output is not given a format of its own and is read as the output device's format, and a mono-only microphone is rejected at probe. |
| 3. Rate conversion quality | Application streams use linear interpolation; the manual page describes the windowed-sinc converter, which is used for daemon endpoints only. |
| 3. Volume when the device has none | `audiod` scales in software when `SET_VOLUME` is refused, which it is for every device without a hardware level, USB included. |
| 4. Hot-plug is event-driven | Not yet implemented: no audio event class exists and `audiod` scans every second. |
| 1. `libpulse` over `audiod` | Not yet implemented: the library is not in the tree. |
