# Camera devices (/dev/camN)

Status: specification

A camera is a character device `/dev/cam0` to `/dev/cam3`
(`CAM_DEVICES_MAX`). The camera framework
([`src/drivers/camera/cam.c`](../../src/drivers/camera/cam.c)) owns the node,
the buffers and the stream; a source driver negotiates the mode with the
device and fills the frames. The only source today is `uvc`, the USB Video
Class driver ([`usb-uvc.c`](../../src/drivers/usb/usb-uvc.c)). Requests,
records and constants are in [`<uapi/camera.h>`](../../include/uapi/camera.h);
the ioctl group is `'C'`.

## Nodes and access

- A camera takes the lowest free number when it attaches. A program finds its
  camera with `CAM_GET_INFO` on each node, not by number.
- Nodes are mode 0600, owned by root. The session manager gives the seat's
  user the camera nodes, as it does the GPU nodes, and takes them back when the
  seat changes. Attach and detach raise the `/dev/system` event class
  `KERN_SYSTEM_EVENT_CAMERA` with subject `camN`.
- Any number of opens are allowed. Every open may use the query requests:
  `CAM_GET_INFO`, `CAM_ENUM_FORMAT`, `CAM_ENUM_MODE`, `CAM_ENUM_INTERVAL`,
  `CAM_GET_FORMAT`, `CAM_QUERY_BUFFER`, `CAM_GET_CONTROL_INFO`,
  `CAM_GET_CONTROL`, `CAM_GET_COUNTERS`.
- `read` and `write` fail with `EOPNOTSUPP`; an unknown request fails with
  `ENOTTY`. After the camera is unplugged every request and `mmap` fails with
  `ENODEV`.

## Ownership

The first open whose `CAM_SET_FORMAT` succeeds, or whose `CAM_REQUEST_BUFFERS`
has a nonzero count, becomes the owner. While there is an owner, another open's
`CAM_SET_FORMAT`, `CAM_REQUEST_BUFFERS`, `CAM_QUEUE_BUFFER`,
`CAM_DEQUEUE_BUFFER`, `CAM_STREAM_ON`, `CAM_STREAM_OFF`, `CAM_SET_CONTROL` and
`mmap` fail with `EBUSY`. `CAM_TRY_FORMAT` from another open is answered while
the owner only holds a format, and fails with `EBUSY` once the owner has
buffers.

The owner gives the camera up with `CAM_REQUEST_BUFFERS` of count 0 or by
closing; closing while streaming stops the stream and frees the buffers. A
mapped buffer keeps the file open, so the stream continues until the last
`munmap`.

## Records

Every record starts with `version` (`CAM_ABI_VERSION`, 1) and `size` (its own
size); reserved fields are zero. Records hold no pointers, 64-bit fields are
8-byte aligned, and sizes are fixed by static assertions, so one layout serves
ILP32 and LP64. A wrong version or size fails with `EINVAL`.

## Requests

| Request | Record | Behaviour |
| --- | --- | --- |
| `CAM_GET_INFO` | `cam_info` | Driver, product name, location, capabilities (`CAM_CAP_RAW`, `YUV`, `RGB`, `COMPRESSED`, `IMPORT_GPU`, `EXPORT`, `CONTROLS`), `max_buffers`, `format_count`, `clock_hz`, `host_payload_max` (the most payload one service interval of the transport carries; 0 is no limit). |
| `CAM_ENUM_FORMAT` | `cam_format_desc` | The format at `index`: code, flags (`CAM_FORMAT_SUPPORTED`, `CAM_FORMAT_COMPRESSED`), bits per pixel, mode count. `EINVAL` past the last. |
| `CAM_ENUM_MODE` | `cam_mode_desc` | The frame size at `index` of a format, interval type (`CAM_INTERVAL_DISCRETE` or `CONTINUOUS`), the first `CAM_MODE_INTERVALS_INLINE` (8) discrete intervals and their total, or the continuous range. Intervals are in 100 ns units. |
| `CAM_ENUM_INTERVAL` | `cam_interval_desc` | A discrete interval of a mode beyond the first eight. |
| `CAM_GET_FORMAT`, `CAM_SET_FORMAT`, `CAM_TRY_FORMAT` | `cam_format` | In: format, width, height, interval (0 is the mode's default). Out: interval used, line stride (0 when compressed), image bytes, `payload_bytes` per service interval, mode index. The size must be one of the modes. `SET` fails with `EBUSY` when buffers exist and takes ownership; `TRY` changes nothing. A mode whose `payload_bytes` exceeds `host_payload_max` fails with `ENOSPC`, with the output fields still filled. |
| `CAM_REQUEST_BUFFERS` | `cam_request_buffers` | Makes up to `count` buffers (at most `CAM_BUFFERS_MAX`, 8) of `memory` (`CAM_MEMORY_DEVICE` or `CAM_MEMORY_IMPORT`) and returns the count and `bytes`. Count 0 frees them and releases ownership. `EBUSY` while streaming or mapped; `ENOMEM` if no buffer can be made; `EOPNOTSUPP` for memory the camera cannot fill. |
| `CAM_QUERY_BUFFER` | `cam_buffer` | Memory kind, size, `mmap_offset` and state flags (`CAM_BUFFER_QUEUED`, `ACTIVE`, `DONE`, `MAPPED`, `IMPORTED`). |
| `CAM_QUEUE_BUFFER` | `cam_buffer` | Gives an unused buffer to the camera. A queued, active or undequeued buffer fails with `EBUSY`. |
| `CAM_DEQUEUE_BUFFER` | `cam_buffer` | Takes the oldest finished frame and its metadata. Waits up to `timeout_ms` (0 waits without limit; on a non-blocking descriptor it does not wait and fails with `EAGAIN`). Failures: `ETIMEDOUT`, `EINTR`, `EINVAL` (stream stopped), `EIO` (camera faulted), `ENODEV` (unplugged). |
| `CAM_STREAM_ON`, `CAM_STREAM_OFF` | none | ON needs at least one queued buffer (`EINVAL`); a transport that cannot carry the mode fails with `ENOSPC`. OFF stops the device, returns every buffer to unused (including undequeued frames) and clears a fault. |
| `CAM_GET_CONTROL_INFO` | `cam_control_info` | Range, step, default and flags of control `id`. |
| `CAM_GET_CONTROL`, `CAM_SET_CONTROL` | `cam_control` | A control's value. Only the owner sets. |
| `CAM_GET_COUNTERS` | `cam_counters` | Frames, frames dropped (no buffer, overflow, error, transport), transport errors, sequence gaps, no-signal count, time since the last frame. |
| `CAM_EXPORT_BUFFER` | none | Reserved; `CAM_CAP_EXPORT` is never set. |

`poll` reports `POLLIN` to the owner when a frame can be dequeued, `POLLERR`
when the camera faulted, and `POLLERR | POLLHUP` when it was unplugged. A
non-owner never sees `POLLIN`.

## Formats

| Code | Name | Layout |
| --- | --- | --- |
| `0x0101`-`0x0106` | `CAM_FORMAT_RAW8`, `RAW10P`, `RAW10`, `RAW12P`, `RAW12`, `RAW16` | Bayer mosaic; order in `bayer_order` (`CAM_BAYER_*`). Unpacked forms hold one sample in 16 bits, shifted by `sample_shift`. |
| `0x0201` | `YUYV` | Two pixels in four bytes: Y0 U Y1 V. |
| `0x0202` | `UYVY` | U Y0 V Y1. |
| `0x0203` | `NV12` | A Y plane, then interleaved UV at half resolution. |
| `0x0204` | `YUV420P` | Y, U, V planes; U and V at half resolution. |
| `0x0301`-`0x0303` | `RGB565`, `RGB888`, `XRGB8888` | Packed RGB. |
| `0x0401` | `MJPEG` | One JPEG per frame, SOI to EOI. A frame may omit its Huffman tables; the reader then uses the standard ones. Length is `used_bytes`. |
| `0x0402` | `H264` | Reserved. |

The `uvc` driver offers YUYV, UYVY, NV12 and MJPEG. It recognises
uncompressed formats by the USB Video Class format GUIDs (YUY2, UYVY, NV12);
a format with another GUID is not offered.

## Buffers

**Camera memory (`CAM_MEMORY_DEVICE`).** Each buffer is a physically
contiguous run of whole pages, zeroed when made, so a new buffer never shows an
earlier owner's frame. The owner maps it read-only with
`mmap(NULL, bytes, PROT_READ, MAP_SHARED, fd, mmap_offset)`. A mapping must
stay inside one buffer (`EINVAL`); a writable mapping fails with `EACCES`.

**Imported GPU memory (`CAM_MEMORY_IMPORT`).** When `CAM_CAP_IMPORT_GPU` is
set the camera writes frames straight into memory a Vulkan program allocated:

1. The program allocates exportable memory of at least `image_bytes` and gets a
   descriptor for it (`vkGetMemoryFdKHR`, opaque-fd handle type).
2. `CAM_REQUEST_BUFFERS` with `memory = CAM_MEMORY_IMPORT` creates slots with
   no memory yet.
3. The first `CAM_QUEUE_BUFFER` of each slot passes the descriptor in `fd`. The
   camera keeps its own reference until the buffers are freed, so the program
   may close the descriptor. Later queues of the slot pass `fd = -1`; anything
   else is `EINVAL`.
4. The memory must be one contiguous run of RAM, mapped uncached by the GPU,
   that holds a whole frame. Other memory fails with `EXDEV`; a descriptor that
   is not a GPU allocation fails with `EINVAL`.
5. The program requeues a slot only after the GPU work reading it has finished.
   The camera does not wait for the GPU.

Imported buffers cannot be mapped through the camera (`mmap` fails with
`EINVAL`). They report `memory = CAM_MEMORY_IMPORT`, `mmap_offset = 0` and,
once bound, `CAM_BUFFER_IMPORTED`. See [graphics and Wayland](../architecture/graphics-and-wayland.md)
for GPU memory sharing.

## Frame metadata

`CAM_DEQUEUE_BUFFER` fills `cam_frame_metadata`:

- `sequence` counts every frame the camera began, including those dropped for
  lack of a buffer, so a gap is the number lost.
- `timestamp_ns` is the monotonic time the host saw the frame's first data;
  `CAM_METADATA_APPROXIMATE` says it is not the capture instant (for USB it is
  late by up to a few milliseconds).
- `used_bytes` is the bytes written: the image size, or the JPEG length.
- `device_pts` and `device_scr` hold the device's presentation time and source
  clock when `CAM_METADATA_PTS` and `CAM_METADATA_SCR` are set.
- `exposure` and `analogue_gain` are `CAM_METADATA_UNKNOWN` for USB cameras.
- `CAM_FRAME_ERROR`: the device or transport reported an error, or an MJPEG
  frame does not start with SOI. `CAM_FRAME_INCOMPLETE`: the frame is probably
  short; unwritten lines keep an older frame's pixels, or an MJPEG frame lacks
  EOI.

## Controls

Identifiers are fixed: 1 to 7 for image sensors (exposure, gain, horizontal
and vertical flip, test pattern, automatic exposure, automatic gain), and 32
onward for a USB camera's processing unit and camera terminal: brightness 32,
contrast 33, hue 34, saturation 35, sharpness 36, gamma 37, white balance
temperature 38 and its automatic mode 39, backlight compensation 40, gain 41,
power line frequency 42, exposure 48 and its automatic mode 49, focus 50 and
its automatic mode 51, zoom 52. A control the camera lacks reports
`CAM_CONTROL_UNSUPPORTED` and fails with `EOPNOTSUPP`. A camera with any
control sets `CAM_CAP_CONTROLS`.

- Range, step and default come from the device. `CAM_CONTROL_BOOLEAN` controls
  are 0 or 1. Power line frequency is 0 (off), 1 (50 Hz) or 2 (60 Hz).
- Exposure time is in units of 100 microseconds. Automatic exposure 1 selects
  the device's automatic mode (aperture priority where it has one), 0 manual.
- A value out of range fails with `EINVAL`. A read-only control, or one
  disabled while its automatic mode is on, fails with `EACCES`.

## USB cameras

- An isochronous camera states the payload it sends per service interval for
  each mode. The host has a limit per interval (`host_payload_max`); a mode
  above it fails with `ENOSPC` rather than streaming with losses. A smaller
  frame, a lower rate or MJPEG usually fits.
- The host accepts isochronous endpoints at full and high speed; at high speed
  up to three transactions per microframe (3072 bytes). SuperSpeed isochronous
  cameras are not supported.
- Bulk cameras have no per-interval limit (`host_payload_max` is 0).
- While a camera streams over isochronous USB, system suspend is not
  guaranteed (not verified against the code). A program that streams should
  stop the stream (`CAM_STREAM_OFF`) before the system sleeps and restart it
  after resume.
