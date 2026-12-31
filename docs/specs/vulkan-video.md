# Vulkan Video and media playback

Status: specification. The decode, encode and playback paths below are
implemented; playback on a physical Intel video engine has not been verified,
on either Intel driver. The `xe` driver's H.264 encode (section 1.4) has been
exercised only by tests on the host, which build its commands and compare
them with the hardware's command layouts; it has not been run on a physical
Xe2 video engine.

zedBSD offers hardware video decode and encode to programs through the Khronos
Vulkan Video extensions. There is no separate video API such as VA-API. The
native media library (`libmedia`) is the main user: it decodes H.264 and H.265
on the GPU when the GPU provides the extensions, and falls back to a software
H.264 decoder otherwise.

Sources: [`libvulkan/video.c`](../../userland/desktop/libvulkan/video.c) (the
application-facing layer, which forwards the calls to the GPU driver's
Vulkan executor), [`i915/vk/vk-video.c`](../../src/drivers/gpu/i915/vk/vk-video.c)
and [`xe/vk/vk-video.c`](../../src/drivers/gpu/xe/vk/vk-video.c) (Intel),
[`libmedia`](../../userland/desktop/libmedia).

## 1. Vulkan Video on Intel graphics

The reference implementation is the `i915` driver on Intel Gen12 and later
integrated graphics (Alder Lake and newer). It drives the video engine VCS0
(the MFX/HCP/VDEnc units). The `xe` driver ([Intel xe GPU
driver](../architecture/intel-xe-gpu.md)) offers decode and H.264 encode on the
media GT's first video engine (also VCS0, in the second GT that holds the
media engines) with the same queue family and results; where it differs, the
sections below say so. A decoded picture is read back from memory by the program; the
pictures can also be sampled or copied (section 1.5).

Other GPU drivers (`amdrdna`, `nvrtx`, `powervr`) contain their own video
paths behind the same extensions. Their limits are not described here, except
that `nvrtx` also decodes VP9 Profile 0 (8-bit 4:2:0): pictures of 128 x 128
to 4096 x 4096, at most 16 DPB slots and 3 references.

### 1.1 Availability

Video is offered when the GPU is driven by the native `i915` driver (not the
Venus path of a virtual machine) and the graphics generation is 12 or higher
(older GTs have no decoder the driver drives). It is on by default, also in a
release image. The boot word `i915.debug=video` is still accepted and changes
nothing visible.

The `xe` driver offers video decode and H.264 encode when the device has a
media GT with the first video engine (VCS0), which the driver starts on
Lunar Lake; the media GT of Meteor Lake and Arrow Lake is not started by the
driver yet, so those devices offer no video. It offers no AV1 decode and no
H.265 encode. The node's capability set ([GPU interface](gpu-interface.md),
capability set 4) names H.264 and H.265 decode and H.264 encode (bits 1, 4
and 32), so the encode extensions of section 1.2 appear on it. Neither decode
nor encode needs the HuC (the encode is constant QP, section 1.4); a device
whose HuC did not load works the same way.

A program detects video as on any Vulkan implementation: a queue family whose
`queueFlags` contains `VK_QUEUE_VIDEO_DECODE_BIT_KHR`, and the device
extensions in the next table.

### 1.2 Extensions and the queue family

| Extension | Notes |
| --- | --- |
| `VK_KHR_synchronization2` | Required by the video extensions. Translated to Vulkan 1.0 commands, so a stage or access bit that 1.0 lacks is widened. |
| `VK_KHR_video_queue` | Sessions, session parameters, coding scopes. |
| `VK_KHR_video_decode_queue` | Decode. |
| `VK_KHR_video_decode_h264`, `VK_KHR_video_decode_h265` | Per-codec decode. |
| `VK_KHR_video_decode_vp9` | VP9 decode, on `i915` only (capability set bit 128). |
| `VK_KHR_video_encode_queue`, `VK_KHR_video_encode_h264` | H.264 encode. |

Each extension needs the ones above it; enable them together. The device
exposes two queue families: family 0 is graphics, compute and transfer; family
1 has one queue with `VK_QUEUE_VIDEO_DECODE_BIT_KHR` and
`VK_QUEUE_VIDEO_ENCODE_BIT_KHR`, no timestamps (`timestampValidBits` 0), and the
operations H.264 decode, H.265 decode, VP9 decode and H.264 encode. Video
commands submitted on family 0 lose the device (`VK_ERROR_DEVICE_LOST`).

`xe` offers the same two families. Family 1 has one queue with both bits,
H.264 decode, H.265 decode and H.264 encode, and no timestamps. A video command
submitted on family 0 loses the device, and the submission is refused before
anything runs.

### 1.3 What decodes

| Property | H.264 | H.265 |
| --- | --- | --- |
| Profiles | Baseline (66), Main (77), High (100) | Main (1) |
| Chroma, depth | 4:2:0, 8 bits | 4:2:0, 8 bits |
| Picture layout | Progressive only | n/a |
| Largest coded extent | 4096 x 4096 | 4096 x 4096 |
| Alignment | 16 x 16 | 64 x 64 (CTB) |
| DPB slots, active references | 17, 16 | 17, 16 |
| Level reported | 5.1 | 5.1 |
| Std header | `vulkan_video_codec_h264_decode` 1.0.0 | `..._h265_decode` 1.0.0 |

Common to both: the DPB and the output picture coincide
(`VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR`), each slot has
its own image (`VK_VIDEO_CAPABILITY_SEPARATE_REFERENCE_IMAGES_BIT_KHR`), the
bitstream buffer offset alignment is 32 bytes and size alignment 1, and session
memory (row stores and motion-vector buffers, 4 KiB aligned) is reported by
`vkGetVideoSessionMemoryRequirementsKHR`. Interlaced H.264 (fields, MBAFF,
PAFF), 4:2:2, 4:4:4, more than 8 bits and AV1 are not supported. H.265 decode
exists in the driver; its finer limits are not covered here.

VP9 decode (`i915` only): profile 0 (4:2:0, 8 bits), 8 x 8 to 4096 x 4096,
access granularity 64 x 64, up to 16 DPB slots and 3 active references, level
5.1, `vulkan_video_codec_vp9_decode` 1.0.0. There are no session parameters.
Output and references are optimal (Y-tiled) NV12 images, and the output must be
a different picture from every reference. The session memory also holds the
probability contexts and the segment map the decoder keeps between pictures;
after a skipped or failed picture they start over, so the pictures that follow
are only right from the next key frame.

### 1.4 Encode

On `i915`, H.264 encode runs on the VDEnc unit in constant-QP mode (rate
control `DEFAULT` or `DISABLED`), level 5.1, one quality level, 16 x 16
granularity, one slice per picture, one P reference in list 0, QP 0 to 51. The
driver is newer and less exercised than decode.

`xe` offers the same shape, with these properties.

| Property | H.264 encode on `xe` |
| --- | --- |
| Profiles | Baseline (66), Main (77), High (100) |
| Chroma, depth, layout | 4:2:0, 8 bits, progressive only |
| Largest coded extent | 4096 x 4096 and 36864 macroblocks |
| Granularity | 16 x 16 |
| Level reported | 5.1 (a session that bounds its level above 5.1 is refused) |
| Rate control | Constant QP only: the capabilities list `DISABLED` as the one mode |
| QP | 0 to 51, taken from each slice's `constantQp` |
| Picture types | I (IDR or not) and P; no B pictures |
| References | One active reference picture, list 0 entry 0; a session asking for more than one active reference is refused |
| Slices, layers | One slice per picture, one temporal layer, one quality level |
| Std header | `vulkan_video_codec_h264_encode` 1.0.0 |

The standard syntax flags the capabilities report
(`VkVideoEncodeH264CapabilitiesKHR::stdSyntaxFlags`) leave out the three
things the encoder does not write: separate colour planes, scaling matrices
and weighted prediction. The general capabilities record is the decode's for
the limits they share (4096 on a side, 17 DPB slots, bitstream offset
alignment of 32 bytes); the one-reference rule is enforced when a session is
created and when a picture is encoded, not by the numbers in that record. The
quality level's properties name a 60 picture GOP, no B pictures, preferred
constant QPs of 24, 26 and 28, and CABAC for Main and High but not for
Baseline.

How an `xe` encode works:

- The VDEnc unit chooses modes and motion and the MFX unit's bitstream
  packer (the PAK) writes the slice data. Constant QP needs no bit rate
  control, so the HuC firmware is not used. A rate control record a program
  chains is read and not used; another mode is not refused, the frame is
  coded at the slice's `constantQp`.
- The program gets the sequence and picture parameter sets from
  `vkGetEncodedVideoSessionParametersKHR`, which packs them as Annex-B NAL
  units (at most one SPS and one PPS per reply). They are not part of a
  picture's bitstream: the program writes them ahead of the first picture.
- What an encode writes into the destination buffer is one Annex-B slice NAL
  unit: the start code, the NAL header, the slice header and the slice data.
  The driver packs the slice header from the picture's and the slice's
  fields and the PAK inserts it, adding emulation prevention. An IDR picture
  gets NAL header 0x65, another reference picture 0x41 and a picture that is
  no reference 0x01.
- The source picture, the reconstruction (the picture of the setup slot,
  which every encode writes) and the reference picture are NV12 images
  created `OPTIMAL` with the `ENCODE_SRC` usage (the source) or the
  `ENCODE_DPB` usage (the others), section 1.5. The coded extent is the
  sequence parameter set's, in whole macroblocks, and the images must hold
  it.
- Entropy coding (CAVLC or CABAC), the 8x8 transform, the deblocking filter
  and its offsets, the initial QP and the chroma QP offsets follow the
  picture parameter set and the slice.

An encode that does not meet the conditions below is skipped, as a decode
is (section 1.6): nothing is written into the destination, a log line names
the reason, and the submission succeeds.

- The picture information has one slice entry with a header, and the
  picture's sequence and picture parameter sets are in the scope's
  parameters object and are sets the encoder takes: Baseline, Main or High;
  a level of the standard's level table; 4:2:0 and 8 bits; progressive; picture
  order count type 0 or 2; no scaling matrix; no weighted prediction and no
  redundant pictures; no CABAC in Baseline; no 8x8 transform and no second
  chroma offset outside High; quantizer offsets inside the standard's
  ranges; and an extent inside the session's.
- No reference list modification, no reference marking operation and no
  prefix NAL unit.
- Slice type I or P, first macroblock 0, `constantQp` 0 to 51, and no P slice
  in an IDR picture.
- For a P slice: exactly one reference in the command, list 0 naming it with
  one active entry, and its slot bound to a picture in the scope. An I slice
  ignores any reference.
- A setup slot that holds a picture.
- A destination buffer that is bound, has storage and holds the whole of
  `dstBufferOffset` plus `dstBufferRange` (a range that is not empty), and
  whose start is a GPU address that is a multiple of 4096 (section 1.7).
- Source, reconstruction and reference are different images, each large
  enough for the coded extent and created with the encode usage its role
  needs.

A skipped encode still moves the DPB slots as the command says, and ends its
feedback query with 0 bytes and the status `ERROR`.

A command that breaks the API's rules refuses the whole submission with
`VK_ERROR_DEVICE_LOST` before anything runs, as for decode: an encode
outside a coding scope, before the session was reset, in a decode session or
as a second one within a query; a decode in an encode session; a query not
ended in its scope.

Feedback. A `VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR` query pool (the encode
profile chained, reset outside the scope, and begun and ended around one
encode) returns the values its flags ask for. The capabilities offer the
bitstream buffer offset and the bytes written; the encoder-overrides value
reads 0. The offset the query reports is 0, and the bytes are the frame's
byte count; the data itself starts at `dstBufferOffset`. The count is the
engine's frame byte counter, stored by the last command of the frame into a
small object of the session and read by the driver once the frame has ended.
A count of 0, or one larger than the range, is reported as 0 bytes with the
status `ERROR`. `precedingExternallyEncodedBytes` is read and changes neither
value; the specification's text on it was not checked.

`xe` encode has not been run on a physical video engine. What has been
checked, on the host only, is that the driver's checks, the packed headers
and the frame's commands match the values the public sources give (Mesa's
Vulkan driver, Intel's media driver and the H.264 specification), and that a
submission runs through the executor with a stand-in for the engine. Whether
the engine accepts the commands, finishes, writes a bitstream a decoder
takes and reports its size as described above is not verified.

### 1.5 Pictures

The image format of pictures is `VK_FORMAT_G8_B8R8_2PLANE_420_UNORM` (NV12), 2D,
one mip level, one layer, one sample, at most 4096 on a side. Two tilings:

- `VK_IMAGE_TILING_OPTIMAL` (Intel Tile Y; Tile4 on `xe`): usage `DECODE_DST`,
  `DECODE_DPB`, `ENCODE_SRC`, `ENCODE_DPB`, `TRANSFER_SRC`, `TRANSFER_DST`,
  `SAMPLED`. On `xe` the two encode usages are accepted on a device that
  offers video, and the format's features then carry the encode input and
  DPB bits.
- `VK_IMAGE_TILING_LINEAR`: usage `TRANSFER_SRC`, `TRANSFER_DST`, `STORAGE`,
  `SAMPLED`. Pitch is 64-byte aligned.

Create flags may only be `MUTABLE_FORMAT` and `EXTENDED_USAGE`, so planes can
be viewed in their own formats. A program normally copies a decoded optimal
picture with `vkCmdCopyImageToBuffer`. To read a bound image directly, use
`vkGetImageSubresourceLayout` with `VK_IMAGE_ASPECT_PLANE_0_BIT` (luma) and
`PLANE_1_BIT` (interleaved CbCr); the layout is the decoder's tiled layout
(Y tiles of 128 bytes by 32 rows).

On `xe` a picture's tiles are Tile4, not Y tiles. The tile has the same size
(128 bytes by 32 rows, 4 KiB), but the bytes inside it are in Tile4's own
order, which a program reading the picture directly must follow (the header
[`uapi/gpu.h`](../../include/uapi/gpu.h) gives the formula for
`GPU_IMAGE_INTEL_TILE_4`). The extent is rounded up to whole 16-pixel
macroblocks first. In an optimal picture the pitch is that width rounded up
to whole tiles, a multiple of 128 bytes; the CbCr plane starts on a tile-row
boundary right after the Y plane's rows (the Y rows are the height, rounded
to macroblocks and then to 32 rows, at the pitch), and both planes have the
image's pitch. A linear picture has a pitch that is the macroblock-rounded
width rounded to 64 bytes, with the CbCr plane right after the Y rows. The
image is rounded up to whole 4 KiB pages. Copying a decoded picture to a
buffer with `vkCmdCopyImageToBuffer` (or sampling a plane through its view)
hides the tiling, as on `i915`. The format's own features carry no
`VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT` on either driver; sample a plane
through an `R8` or `R8G8` view of an image created with `SAMPLED`.

A picture can be exported to another process in Tile4 or linear rows; see
[GPU memory and sharing](gpu-memory-and-sharing.md) for how the export
describes it.

### 1.6 Results and errors

A decode whose bitstream values the decoder cannot take is skipped: nothing is
written into the picture, the submission still succeeds, and the DPB slots
move as the command says so later pictures can still decode. The picture
contents are then undefined. Reasons include a missing or out-of-range parameter
set, slice offsets that do not increase or leave the bitstream buffer, a missing
start code, a reference picture of a different size, a picture larger than the
session, and more than 256 slices.

To learn whether a decode ran, use a `VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR`
query pool (video profile chained), reset outside the coding scope, with
`vkCmdBeginQuery`/`vkCmdEndQuery` around the decode. With
`VK_QUERY_RESULT_WITH_STATUS_BIT_KHR`, `vkGetQueryPoolResults` returns
`VK_QUERY_RESULT_STATUS_COMPLETE_KHR` (decoded on the engine),
`VK_QUERY_RESULT_STATUS_ERROR_KHR` (skipped) or `NOT_READY`.

A command that breaks the API's rules (a decode before the session was reset, a
reference slot holding no picture, an open coding scope, a command on the wrong
queue family) refuses the whole submission with `VK_ERROR_DEVICE_LOST` before
anything runs. The same result is returned when the video engine does not
respond. The engine is then reset and video continues, up to three hangs; a
stream that keeps hanging it stops video until the GPU is reset. A session that
hangs the engine itself is quarantined and decodes nothing more. Drawing on
family 0 continues in every case.

On `xe` the picture checks and the skipped-decode rule are the same, and a
decode that runs makes its query `COMPLETE`. A decode is one job on the video
context, which the driver waits for (up to ten seconds). If that job fails or
does not finish, the submission returns `VK_ERROR_DEVICE_LOST`, the video
session it named is lost (every later submission naming it is refused, and the
memory its commands were read from is never reused), and the query stays
`NOT_READY`; the slot moves of the failed decode are kept. The GT's hang
handling then acts as for any context ([Intel xe GPU driver](../architecture/intel-xe-gpu.md),
section 4): a context that ran past its time limit is stopped and the engine
reset, and the node session (the program's open of the device) it belongs to
fails; a GT reset fails every session. How a hung video engine behaves on
real hardware is not verified. When the driver cannot make the memory for a
decode's commands, the submission returns `VK_ERROR_OUT_OF_DEVICE_MEMORY` or
`VK_ERROR_OUT_OF_HOST_MEMORY` and the session stays usable. The limit of three
hangs above is `i915`'s; `xe` follows its own recovery rule (three asked GT
resets within ten seconds fail the device).

### 1.7 Differences from the specification

- NV12 and its plane aspects are used without
  `VK_KHR_sampler_ycbcr_conversion`.
- More than 256 slices in a picture are skipped, not accepted.
- A duplicate parameter-set key or an identifier outside the H.264 range is
  refused with `VK_ERROR_INITIALIZATION_FAILED`.
- A result-status query pool's profile is not checked against the session it
  is used with.
- Inline queries (`VK_KHR_video_maintenance1`) are not verified to be offered.
- On `xe`, the video queue (family 1) runs only the video coding commands and
  query resets. A graphics or transfer command recorded in a command buffer
  that is submitted on family 1 is not run, and a pipeline barrier is accepted
  without effect; the API's rules say such a command is invalid on that
  family, and a program that follows them is not affected. A command buffer with
  a video coding command submitted on family 0 is refused with
  `VK_ERROR_DEVICE_LOST` before anything runs, as on `i915`.
- On `xe`, the picture's Tile4 order is not described by the Vulkan
  specification; a program reads a decoded picture with a copy (section 1.5).
- On `xe`, the capabilities' bitstream buffer offset alignment (32 bytes)
  does not cover an encode: the destination range of an encode must start at
  a GPU address that is a multiple of 4096, which a buffer's memory binding
  and `dstBufferOffset` must make so, or the encode is skipped (section 1.4).
  The capabilities do not say so.
- On `xe`, an encode feedback query reports the bitstream offset 0 whatever
  `dstBufferOffset` is, and the encoder-overrides value is always 0.

## 2. The media library

`libmedia` plays the media files the desktop's programs share (the browser's
`<video>` and `<audio>`, Video Player, Music). How a program asks what it can
decode, and which video codecs the browser takes, are in
[Media decoding](../architecture/media-decoding.md). A thread reads and decodes ahead;
the caller takes the picture whose time has come and scales it into its own
pixels. The library's interface is internal to the desktop, not an SDK.

Decoder back ends are tried in this order for each track, and a back end that
cannot work or does not take the codec passes it on:

1. Vulkan Video (`vkvideo`): H.264 and H.265 as in section 1. It asks Vulkan for
   the profile, level, image format, reference capacity and transfer
   capabilities; a GPU without them is skipped.
2. A software H.264 decoder.
3. The native AAC-LC decoder.
4. The native MP3 (MPEG audio Layer III) decoder.
5. The native FLAC decoder.
6. The native Opus decoder.
7. The PCM decoder (uncompressed sound, as a WAVE file holds it).

In `userland/desktop/libmedia/`, `h264/` and `h265/` hold each codec's CPU and Vulkan Video paths, `video/` what
the two share, `aac/` the AAC codec, `mp3/` the MP3 decoder, `flac/` the FLAC decoder, `opus/` the Opus decoder, `pcm/` PCM and `audio/` the converter the sound codecs
share.

Decoded video becomes CPU NV12 pictures through `vkCmdCopyImageToBuffer`, or,
when a program asks for GPU-held pictures and the device allows it, sampled
NV12 images exported to the program without readback. Applications may keep and
scale the pictures after closing the decoder. Sample aspect ratio and the
BT.601, BT.709 or BT.2020 colour coefficients accompany each picture. A hardware
decode error ends playback, except on devices whose firmware decoder skips
failed pictures; a successful seek resets decoder state.

Limits:

- Hardware H.264 takes progressive, 8-bit, 4:2:0 Baseline, Main and High. A
  picture that needs a reference that is not available is dropped.
- AAC support is AAC-LC only. The decoder accepts one to eight channels and
  produces stereo; the LFE channel is left out of the downmix. HE-AAC, SBR and
  Parametric Stereo are rejected, including SBR signalled inside a packet.
- MP3 support is Layer III of MPEG-1, MPEG-2 and MPEG-2.5. Layers I and II
  and the free format (no declared bit rate) are not taken. A frame that is
  damaged, or whose main data is missing, plays as silence of its length.
- FLAC support is native FLAC files (RFC 9639), up to 192 kHz and eight
  channels, 4 to 32 bits; a stream whose rate, channels or sample size change
  in the middle is not taken, and FLAC in Ogg, Matroska or MP4 is not read. A
  damaged frame is left out.
- Opus support is RFC 6716 in Ogg, Matroska, WebM and MP4, with the header of
  RFC 7845 and its output gain: mapping families 0 and 1 (1 to 8 channels). The
  channels are mixed to two, the LFE channel left out, with the gains FLAC and
  PCM use; other mapping families are refused. A lost or broken frame is filled
  in from the sound before it, and the error correction a stream carries (LBRR)
  is read past and not used.
- The MP4 reader applies edit-list start and end trimming. `iTunSMPB` metadata
  is not read.

### Writing MP4 files

`mediafile/mp4-write.h` (`media_writer_*`, part of `libmedia`) writes H.264
pictures and AAC-LC sound to an MP4 file as they are made, through a sink the
caller gives (writes at an offset and syncs; the writer opens no file). The file
starts with `ftyp`, a 16-byte `free` box and a movie box without samples
(`mvex`), then a movie fragment and its `mdat` about every two seconds (or once
8 MiB is kept), so a file cut anywhere plays up to its last complete fragment.
The finish appends the movie box of the whole file (always `co64`), syncs, then
turns the `free` box into the head of an `mdat` over everything before that movie
box with one 16-byte write, and syncs again; the result is an ordinary MP4. The
pictures come from an encoder opened with 4-byte lengths, and their `avcC` from
`media_encoder_codec_data` (`MEDIA_CODEC_DATA_AVCC`: the profile, compatibility
and level of the first SPS, then the SPS and PPS units).

### Optional software codecs in the applications

Video Player and Music can load an installed, compatible FFmpeg `libavcodec`
with `dlopen` when a native codec, profile or device is unsupported (for example
HE-AAC). The optional codec belongs to the applications; `libmedia` neither
links nor loads it. If it is absent, such a file cannot be played.

### Diagnostics

Test images can include `media-probe`
([`userland/tests/media-probe`](../../userland/tests/media-probe)), which always
uses the native `libmedia` and has no application codec fallback. It accepts
`--video-hash`, `--audio-rms`, `--seek=SECONDS`, `--twice`, `--time` and
`--expect=FILE`, and prints presentation timestamps with the SHA-256 of the
visible NV12 picture, or the normalized stereo RMS of successive blocks of 1024
output frames at 48 kHz.
