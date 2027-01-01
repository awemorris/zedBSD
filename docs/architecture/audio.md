# Audio Architecture and Sound Subsystem

Status: target architecture, with the current state marked

This document describes how sound works in zedBSD: the kernel sound devices,
the sound server `/usr/sbin/audiod`, the shared-memory ring that carries samples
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
| USB audio (`usb-audio*.c`) | playback and capture the device offers | each direction's own list: every encoding, channel count (up to 32) and rate its alternate settings (and a few common rates for continuous ranges) provide; a 24-bit sample in four bytes is S32_LE, as it is left-justified | Feature Unit volume and mute, when the unit of the device's volume has a writable level | Each isochronous transfer has a buffer of its own (the URB's reserved staging, when the controller reserves one). The driver copies between that buffer and the framework ring: playback reads the next bytes of the ring into the buffer before a submit, and capture writes the packets of a finished transfer into the ring, one after another by the length each carried. |
| Raspberry Pi 4 jack (`rpi4-audio.c`) | playback | S16 stereo 48 kHz and 44.1 kHz | none | The PWM needs duty words, so the driver converts each fragment of the ring into a second buffer at its interrupt; the DMA reads that buffer. |
| Raspberry Pi 5 HDMI (`rpi5-hdmi-audio.c`) | playback | S16 stereo 48 kHz | none | The HDMI FIFO needs IEC 60958 subframes, so the driver converts as the Pi 4 driver does. |
| VisionFive 2 jack (`vf2-pwmdac.c`) | playback | S16 stereo (one rate) | none | The DMA feeds the ring to the PWM-DAC as it is. |

On the Pi 4 and Pi 5 the conversion is the hardware's own wire encoding of
the single format the device lists, not a format offered to programs. It does
mean the mapped ring is not what the hardware reads there, so those two
drivers are not zero-copy end to end.

The USB audio driver is not zero-copy either. The ring is a fixed size that
a packet size does not divide, so a packet that reaches the end of the ring
would have to be shortened or split; the driver copies each packet through
the transfer's buffer instead, which lets every packet keep its length and
the stream keep its exact rate.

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

`/usr/sbin/audiod` is a single thread with one `poll` loop over the listening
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
- Playback runs in the device's stereo format when it has one, otherwise in
  its own channel count (a mono speaker, a multichannel device). Capture
  runs in a format of the capture's own list, the nearest to the playback's
  (its encoding and rate, stereo before mono): beside playback on the same
  unit through `SET_IFORMAT`, on another unit through its own descriptor.

- When nothing has needed the device for 5 seconds, `audiod` stops it (it
  *rests*) and waits for its clients only. Needed means: the feedback sound
  is playing, a stream is running that is neither held nor broken (playback
  or capture, draining included; a monitor stream does not count), or a
  call's voice flows. Resting stops
  playback and capture (`KERN_AUDIO_FLUSH`). The next sound mixes one
  silent fragment and the first fragment of sound, then starts the device
  (`SET_TRIGGER`), so the sound is heard one fragment after the start; a
  refused start is tried again 100 ms later. A drain still waiting when
  the device's byte count starts over (a rest, or a device closed) is
  counted again from the next period. A device played with `write()`
  does not rest.

`audiod` tracks `/dev/dsp0` to `/dev/dsp6`.

### 4.2 Format negotiation

*Toward the device.* `audiod` reads each direction's native formats with
`KERN_AUDIO_GET_FORMAT_ENTRY`; on an older kernel without it (`ENOTTY`) it
tries `SET_FORMAT` (or `SET_IFORMAT`) on candidates instead. It reports the
playback's active format in the `WELCOME` reply, and both lists in
`FORMAT_LIST`: one `FORMAT_INFO` per format, with `direction`
(`AUDIOD_PLAYBACK` for the active output, `AUDIOD_CAPTURE` for the active
input) and whether it is in use. A client (the Settings Sound page, through
Keiland) can switch the active playback format with `FORMAT_SET`; `audiod`
reopens the device in it and resets every stream's converter.

*Toward clients.* `STREAM_CREATE` takes any combination of sample format
`S16_LE`, `S32_LE` or `F32_LE`, 1 or 2 channels, and a rate from 8000 to
192000 Hz, whatever the device runs at. S16LE stereo 44.1 kHz is therefore
always accepted for playback, and S16LE stereo or mono at 44.1 kHz is always
available for capture. Anything else is `EINVAL`.

The native-format list may name encodings (`S24_3LE`, `S24_LE`, `U8`) that
a client cannot use as a stream format, since streams are S16, S32 or F32;
it tells what the device runs at, and `audiod` converts.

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
   S32) and channels (the average of the two for a mono device; left and
   right on the first two of more channels and silence on the rest), into
   the mapped ring or a scratch fragment.

Capture runs the other way: the device period, in the capture's own format
(a mono microphone on both channels), is turned into stereo, the capture
stream's rate is produced from it, and a mono stream records the average of
the two channels.

A *monitor* stream (protocol version 3) records what the streams play: it
is taken after the streams are summed and before the feedback sound, the
routes and the device volume, so it holds neither a call's voice nor the
feedback sound, and is as loud whatever the device's volume or mute. It is
S16 stereo, converted to the stream's rate like a capture. It neither keeps
the device running nor starts it, and records nothing while the device
rests; a reader a whole ring behind loses the new frames and is told of an
overrun. Only those who may choose routes may make one. `audiod` counts the
running capture and monitor streams and tells those who subscribed to the
recordings when either count changes, so that the desktop can show that
something is being recorded.

A screen recording ([keiland.md, Screen recording](keiland.md#screen-recording))
takes the system's sound with a monitor stream and the microphone with a
capture stream, each only when the person chose it, both opened by
`keiland-recorder` itself. It mixes them into one AAC track laid on the
pictures' times. A source that cannot be opened or is lost leaves silence, and
the recording says at its end that it is missing or incomplete.

Rates are converted by `asrc.c`, a polyphase Kaiser-windowed sinc, for
application streams (at the rates' nominal ratio) and for daemon endpoints
such as Bluetooth (with a controller that follows the clock difference);
equal rates are not converted. A stream whose converter cannot be allocated
falls back to linear interpolation.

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
   agreed protocol version (1, 2 or 3: the lower of the client's and its
   own), whether an output exists, and the active device's format, channel
   count, rate and period size.
2. The client sends `STREAM_CREATE` with the direction (playback or capture,
   and in version 3 monitor), the format, channels, rate, ring size and
   period, and from version 2 a role (media or alert).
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

While a call is set the microphone carries the user's side of it, so only the
clients that may choose routes record. Another client's `STREAM_CREATE` and
`STREAM_START` of a capture are refused with `EACCES`, and a capture of its
that runs when the call is set is stopped (the ring's state says so) and stays
stopped after the call until the client starts it again.

Version 3 adds the monitor direction of `STREAM_CREATE` (section 4.3) and
the `SUBSCRIBE` bit for the recordings: `RECORDING_INFO` carries how many
capture and monitor streams are running, once after subscribing and then on
each change. A version 1 or 2 client has neither.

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

- `write_position`: written by the client (playback) or `audiod` (capture
  and monitor);
- `read_position`: written by `audiod` (playback) or the client (capture and
  monitor);
- `played_position` with `played_time_ns` (`CLOCK_MONOTONIC`): for playback,
  what has been heard, for latency and lip-sync; for a capture or monitor
  stream, the position `audiod` has written to and the time of that position,
  set each period before `write_position` (a capture's is when the sound came
  in, a monitor's when the sample there is heard, which may lie ahead). What
  is heard is reckoned from the output the streams play to (the call's while
  one flows): the kernel device's ring, or, with a kernel device or without
  one, a daemon's sink's ring and the latency the daemon tells. A
  reader takes sample p to be at
  `played_time_ns + (p - played_position) / rate`; after a rest or a dropped
  period the times jump;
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

Applications that play media files (the Browser, Video Player and Music)
decode them with `libmedia` (AAC-LC, MP3, FLAC, Opus and uncompressed PCM; see section 2
of [the media library](../specs/vulkan-video.md)) before writing the samples
to these streams.

Applications play sound through `libkeiland` (`kl_audio_*`): each stream
connects to the Keiland compositor over the Wayland connection and receives
a ring. The compositor checks the request (S16, S32 or F32; 1 or 2 channels;
8000 to 192000 Hz) and opens its own connection to `audiod` for the stream
(`userland/desktop/wayland/backend/zedbsd/audio-stream-zedbsd.c`), passing the ring
through. A second backend connection (`audio-zedbsd.c`) follows the volume,
endpoints, routes and hardware format: it says `HELLO` and `SUBSCRIBE`,
reads change reports, and sends `DEVICE_VOLUME`, `FEEDBACK`, `ROUTE_SET`,
`FORMAT_LIST` and `FORMAT_SET`. The system bar's volume control and
Settings > Sound use it. That page shows the volume and mute, the output
devices, the input devices, and the device's formats as `audiod` lists them,
and saves the choices to restore at the next start.

Keiland therefore sees the device's native formats (through `FORMAT_LIST`)
and any application format it can pass (through `STREAM_CREATE`), exactly as
section 4.2 says. Settings > Sound lists the output's playback formats; the
backend passes over the capture's (`FORMAT_INFO` with `direction`
`AUDIOD_CAPTURE`), which have no setting of their own.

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

### 6.3 libkeiland without a Keiland compositor

Section 6.1 describes how `kl_audio_*` reaches sound when a Keiland compositor is
on the other side of the Wayland connection: the compositor makes a ring,
the application writes into it, and the compositor plays it. On Linux there is a
second case, where libkeiland runs as a client of an ordinary Wayland
compositor that has no `kl_audio_v1`. The Linux layer of libkeiland (see
[Where libkeiland runs](keiland.md#where-libkeiland-runs)) then plays the
streams itself, inside the application's process. This is what lets
a libkeiland program such as the Browser App's Linux build make sound on a
development machine. The code is in `apps/libkeiland/linux/`; this section
describes what it does and not how it is written.

**One API, two transports.** libkeiland's audio code (`audio.c`) does the
bookkeeping of the streams and gives them to a *transport*, which is the part
that talks to whoever plays the sound. The Wayland transport speaks to the
compositor. The Linux layer replaces it with a local transport that keeps the
same rules the compositor keeps, so a program sees the same behaviour: the same
checks of a stream's format (S16, S32 or F32; 1 or 2 channels; 8000 to
192000 Hz), the same limit of 8 streams in a process, and the same order of
events (ready, then stopped or running, draining, an underrun told once after
each control, failure). The two are written separately, so a change in the
compositor's rules is made in both.

**Ring, pump and sink.** Each stream has a ring of the kind section 6.1 describes,
in a memfd sealed against growing and shrinking, and a *pump*, a thread of the library
that carries frames from the ring to a *sink*. The application's thread never
writes to a device; only the pump does. A sink is one of:

| Sink | Where the frames go |
| --- | --- |
| `pulse` | alsa-lib's `pulse` PCM, which the PulseAudio of alsa-plugins and PipeWire's `pipewire-pulse` both serve. |
| `alsa` | alsa-lib's `default` PCM, which on a desktop with PipeWire goes through `pipewire-alsa`. |
| `null` | Nowhere. The sink takes frames at the stream's rate by `CLOCK_MONOTONIC`, holding about 40 ms, as a sound card would, and drops them. The program sees a stream that plays in real time. |
| `wav` | Like `null`, and each frame is also appended to a new file `stream-<pid>-<n>.wav` in a directory. The header is rewritten after each write, so the file is a whole WAV file even if the process ends at once. |

alsa-lib is opened at run time (`dlopen`), so the program needs no sound
library to build and starts without one; without alsa-lib, the `pulse` and
`alsa` sinks are not there.

**Choosing the sink.** The environment variable `KEILAND_AUDIO` is read once,
when the process opens its first stream:

- `auto` (also the default when it is unset or empty) tries `pulse`, then
  `alsa`, and takes `null` if neither answers. A candidate counts only when it
  reports that it is ready; one that fails because its device is missing or unusable,
  or does not answer, is skipped. Both candidates share one deadline of two seconds, so the
  first stream waits at most that long (and then a moment for `null`). The
  result is kept for the life of the process, and later streams wait for
  nothing.
- `pulse`, `alsa` and `null` ask for that sink and nothing else.
- `wav:<absolute directory>` asks for `wav`; the directory must exist.
- Any other value plays to `null`.

The choice is printed once on the standard error as a line that starts with
`keiland: sound:`, with the reason for each candidate that `auto` skipped. A
sink asked for by name does not fall back: if its device cannot be opened, the
stream reports an error to the application and the program goes on without
sound.

**When the ring runs dry.** If the application does not keep the ring filled,
the pump writes silence to the sink, so that the device keeps its clock, and it
tells the application of one underrun when the dry spell begins; it tells again
only after real frames have come and the ring has gone dry again. For `wav`,
the silence is written to the file as well, so a test that compares a waveform
should fill the ring before it starts the stream. The position the application
reads leaves the silence out. The pump is not joined when the process exits, so
the last few milliseconds of a file may be missing.

**What it does not do.** This layer has no mixing or volume of its own and no
choice of device: it plays to one PCM, and the desktop's sound server (PipeWire
or PulseAudio) does the mixing. The system's audio controls (`kl_system_audio_*`:
the list of devices, volume, mute) belong to a Keiland compositor and are stubs
here, answering "not supported".

**On Windows.** The Windows layer of libkeiland (`apps/libkeiland/win32/`) also plays
the streams itself, but it does not share the Linux code: its files are standard C
that every Windows compiler takes, and the stream needs no transport because nothing
is on the other side of a process. A stream has a ring in the process's memory and a
pump thread, as above, and the pump plays to the default render device through WASAPI
in shared mode, driven by an event. The audio engine converts the stream's format and rate
to the device's, so the library has no resampler. `KEILAND_AUDIO` takes `auto` (WASAPI,
also the default), `null` and `wav:<absolute directory>`, with the same clock devices
as on Linux.

Windows has no sound service that goes away while the process runs, so a stream is
never lost: it does not tell `KL_AUDIO_EVENT_LOST` and its controls do not answer
`EPIPE`. What changes is the device. The pump follows the default render device: it moves
the stream to the new default when the system tells it changed, and when the device is
unplugged or disabled (a call of WASAPI fails) it opens the default device again; with
none, the stream plays to the null clock and WASAPI is tried again each second and when a
device comes, so a player that depends on the stream's clock keeps running. When the
default device changes, the new one is opened before the old one is let go, so a failed
switch leaves the stream where it was; a device that failed is closed first. A device that
fails within a second of being opened is not opened again at once: the stream plays to the
null clock and WASAPI is tried a second later. The open of a stream does not wait for
WASAPI, whose first open can be slow: it answers with the null clock and the pump opens
WASAPI right after. A control that times out (`ETIMEDOUT`) is not dropped: the pump still
carries it out when it comes to it, and the next control answers `EAGAIN` until the pump takes it.
The position heard is reckoned from the device clock of WASAPI, with the silence the pump
adds to keep the device going left out, and its time is in the nanoseconds of the
performance counter. The system's audio controls (`kl_system_audio_*`) are stubs; Windows'
own settings do their work.

---

## 7. Hot-plug

Rule 4 says a sound device appearing or disappearing is learned from the
kernel's event queue. A program opens `/dev/system`, subscribes to the
classes it wants with `KERN_SYSTEM_EVENT_SUBSCRIBE`, and reads fixed-size
`struct system_event` records (`include/uapi/system.h`) or polls the
descriptor. That interface exists today; Keiland, `sessiond`, the volume daemon
and the Bluetooth daemon already subscribe to it for other classes.

The audio class, `KERN_SYSTEM_EVENT_AUDIO`, is posted by the framework:
`ADD` once `drv_audio_register()` has published `/dev/dspN` and
`/dev/mixerN`, `REMOVE` once `drv_audio_unregister()` has withdrawn them.
The subject is the node (`dsp1`) and the detail says its directions
(`playback=1 capture=1`). The USB class announces a device on the bus,
which can be before its audio driver has published `/dev/dspN`, so it is
not a substitute.

`audiod` subscribes to the audio class before it first looks at
`/dev/dsp0` to `/dev/dsp6`, and looks again (a `stat()` of each node,
probing only one that is new or changed) on an `ADD`, a `REMOVE` or an
`OVERFLOW`, and when a client asks for `ENDPOINT_LIST`. It does not scan on
a timer. The loss of a device `audiod` has open comes first through `poll`:
`POLLHUP`, after which `audiod` closes it and removes its endpoints, and the
kernel can then withdraw the nodes. A device that appears after `audiod`
started becomes an endpoint but is not selected automatically; the desktop
or a client must set the route. Bluetooth endpoints come from the Bluetooth
daemon over the protocol.

---

## 8. Current state against the rules

| Rule | State |
| --- | --- |
| 2. Kernel exposes exactly the driver's formats, no conversion, no mixing | Yes. Each direction has its own list, enumerated by `GET_FORMAT_ENTRY`. The framework converts and mixes nothing, and no driver scales samples. The Pi 4 and Pi 5 drivers re-encode the ring into the hardware's wire format (PWM duty words, IEC 60958 subframes); this is the hardware's fixed encoding of the listed format, not a conversion. |
| 2. Zero-copy when the hardware supports it | The mmap path exists for both directions and `audiod` uses it for playback. `audiod` captures with `read()`. On the Pi 4 and Pi 5 the mapped ring is not what the hardware reads. |
| 3. `audiod` shows clients the native formats | `FORMAT_LIST` gives the active output's playback formats and the active input's capture formats, as the kernel lists them. Some listed encodings cannot be used as a stream format. |
| 3. Output always accepts S16LE stereo 44.1 kHz | Yes, for any device, whatever its channel count. |
| 3. Input always provides S16LE stereo and mono 44.1 kHz | Yes: the capture runs in its own native format, on the output's unit or another, and is converted. |
| 3. Rate conversion quality | Application streams and daemon endpoints use the windowed-sinc converter. |
| 3. Volume when the device has none | `audiod` scales in software when `SET_VOLUME` is refused, which it is for every device without a hardware level, USB included. |
| 4. Hot-plug is event-driven | Yes: `KERN_SYSTEM_EVENT_AUDIO`, which `audiod` subscribes to. |
| 1. `libpulse` over `audiod` | Not yet implemented: the library is not in the tree. |
