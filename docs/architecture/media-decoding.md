# Media decoding and what the hardware takes

Status: design

This document says how `libmedia` chooses between the GPU and the CPU to decode,
how a program asks what the system can decode, and which video codecs the
browser takes. The interfaces and limits of the decoders themselves are in
[Vulkan Video](../specs/vulkan-video.md).

## 1. The decoding back ends

`libmedia` tries its back ends in one order for each track: the hardware first
(Vulkan Video: H.264, H.265 and VP9 where the GPU decodes them), then the
software decoders (H.264 among the video codecs, and the sound codecs). A back
end that cannot work, or does not take the codec, passes the track on. So a
video codec without a software decoder plays only where the hardware decodes it.

## 2. Asking what can be decoded

A program asks with `media_codec_ask`
([`media-decoder.h`](../../userland/desktop/libmedia/media-decoder.h)): one row a
codec (H.264, H.265 or VP9), each answered with

- whether the hardware decodes it, or why not;
- the largest coded size the hardware takes;
- whether `libmedia` has a software decoder of it.

`media_codec_hardware` asks about one codec's hardware alone.

The question makes a Vulkan instance and reads the physical devices'
capabilities; it makes no logical device and no video session. It may still take
tens to hundreds of milliseconds, so it is not asked on a thread that draws. The
answer is not kept by the library, and it does not say whether a video session
is free. The H.264 answer is that of the High profile, which stands for Baseline
and Main too: the decoders take all three up to the same size.

## 3. Which video codecs the browser takes

The browser takes a video codec by what the hardware decodes:

| The hardware decodes | H.264 | VP9 |
| --- | --- | --- |
| Neither | taken (software) | refused |
| H.264 only | taken | refused |
| VP9 only | taken (software) | taken |
| Both | taken | taken (the page chooses) |

H.264 is always taken: its software decoder is light enough to play video. VP9
is taken only where the hardware decodes it, because decoding it on the CPU
costs far more than decoding H.264. This stays so if `libmedia` gains a
software VP9 decoder: without the hardware the browser does not answer a page
that VP9 is taken, so that the page offers H.264. The `software` field of
`media_codec_ask` therefore does not change the browser's answer about a type.

The browser asks once for the process, on a thread of its own. Until the answer
is there, VP9 is refused and no video is reported as power efficient.

## 4. `decodingInfo`

`navigator.mediaCapabilities.decodingInfo` answers a video by the same question:

- A video the hardware decodes, within the hardware's largest picture, is
  `powerEfficient`, and `smooth` up to 1920 x 1080 at 60 frames a second.
- An H.264 video the hardware does not take (there is no hardware, or the
  picture is larger than it takes) stays `supported`: the software decoder
  plays it. It is not `powerEfficient`, and is `smooth` up to 1280 x 720 at 60.
- A VP9 video the hardware does not take is not `supported`.

## 5. `BROWSER_VP9`

The environment variable `BROWSER_VP9` overrides the question about VP9:

| Value | What is asked | VP9 |
| --- | --- | --- |
| unset, on zedBSD | H.264 and VP9 | taken where the hardware decodes it |
| unset, elsewhere | nothing | refused |
| `0` | H.264 | refused |
| `1` | H.264 and VP9 | taken even where the hardware refuses it, so that the failing path can be run |
