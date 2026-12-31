# mview

A Wayland model viewer using standard Vulkan 1.0, `VK_KHR_surface`,
`VK_KHR_wayland_surface` and `VK_KHR_swapchain`, with the standard
`wl_compositor`, `xdg-shell` and `wl_seat` (`wl_pointer`, `wl_keyboard`) client
interfaces. Like `wltest` it contains no GPU ioctl, Venus command or zedBSD
buffer ABI; the selected Vulkan library owns its WSI transport.

It shows a model converted by `tools/glb2mview.py` or `tools/fbx2mview.py`
(format: [`models/README.md`](models/README.md)). The package installs the
converted `aurora` model to `/usr/share/mview/aurora/` (the default, published
under the Zlib license), the `qs40` model to `/usr/share/mview/qs40/`, and its
lightweight reduction to `/usr/share/mview/qs40-lite/`.

```
/usr/bin/wayland --socket=/tmp/wayland-0 --width=640 --height=480 &
/bin/mview --display=/tmp/wayland-0
/bin/mview --display=/tmp/wayland-0 --animate=walk
/bin/mview --display=/tmp/wayland-0 --model=/usr/share/mview/qs40 --animate=walk
/bin/mview --display=/tmp/wayland-0 --model=/usr/share/mview/qs40-lite --animate=walk
/bin/mview --display=/tmp/wayland-0 --model=/usr/share/mview/qs40 --token=run1 --timeout-s=300
/bin/mview --direct --frames=600
```

## Options

| Option | Meaning |
| --- | --- |
| `--display=NAME` | Wayland display; without it the standard environment selects one |
| `--model=DIR` | directory holding `model.txt`, its textures and optional `rig.txt` (default `/usr/share/mview/aurora`) |
| `--animate=NAME\|all\|none` | play one clip from `rig.txt` (case-insensitive; for Aurora: `Idle`, `Walk`, `Run`, `Jump`, `Wave`, `Dance`, `Twirl`, `Cheer`), cycle through all clips in order (`all`, spending at least 3 s per clip with a 0.2 s smoothstep crossfade), or disable animation (`none`). When omitted, `mview-rig 2` models default to `all` and `mview-rig 1` models stay static |
| `--token=NAME` | label of every log line (1–64 of `A-Z a-z 0-9 - _`, default `manual`) |
| `--frames=N` | stop after N presented frames and draw continuously; `0` (default) draws on demand until quit |
| `--timeout-s=N` | stop normally after N seconds; `0` (default) means no deadline |
| `--spin=N` | turn the model for N seconds, drawing every frame, and report the frame rate |
| `--shading=vertex\|pixel` | lighting per vertex (default, the p013 images) or per pixel (see Rendering) |
| `--windowed` | a window the compositor places instead of asking for fullscreen |
| `--size=WxH` | the window's size when the compositor leaves it to the viewer (64–4096 each, default 640x480) |
| `--content=none\|video\|game` | the content type the window says it shows (`wp_content_type_v1`, when the compositor offers it); `game` lets Keiland show a fullscreen window straight on the display (default `none`) |
| `--present=fifo\|mailbox\|immediate` | the swapchain's presentation mode; FIFO when the surface does not offer the one asked (default `fifo`) |
| `--copies=N` | draws N copies of the model (1–65536) side by side in a grid, the viewer moved back so the grid shows: a heavier scene for measuring (default 1).  With `--direct`, 0 draws nothing: a frame of an empty render pass.  Each copy's place is a per-instance vertex attribute (location 3) |
| `--draws=instanced\|each` | one instanced draw per material group for all copies (default), or each copy its own draws (16 per copy for qs40): many commands in one command buffer |
| `--submits=N` | splits each frame into N command buffers submitted one by one (1–4096; the first clears, the last presents), the copies shared out among them |
| `--inflight=N` | how many frames may be in flight (1–2, default 1): with 1 a frame waits for its own fence before the next is recorded; with 2 each frame has its own command buffers, fence and acquire semaphore and waits only for the frame two before it |
| `--images=N` | the swapchain's image count (2–8, at least the surface's minimum); by default the surface's minimum, at least three.  Linux's RADV gives a Wayland mailbox swapchain four, so the measurements ask four on both systems |
| `--depth=clear\|load` | `load` makes a frame load the depth image as the frame before left it instead of clearing it (the first frame still clears; one submission a frame), to tell the cost of a depth clear from the rest (default `clear`) |
| `--color=clear\|load` | the same for the colour image (the first frame into each image of the chain clears; default `clear`) |
| `--gpu-times` | with `--offscreen` or `--direct` and one frame in flight, prints the GPU's own time for each frame's stages from timestamps (see Log) |
| `--direct` | no Wayland and no compositor: draws straight to the first display of the GPU through `VK_KHR_display`, at the display's first mode (or the mode `--size` names), the model turning about the vertical axis by the clock (36 degrees a second; there is no input).  Ends after `--frames` frames, `--timeout-s` or `--spin` seconds, or on SIGINT or SIGTERM, and gives the display back.  `--frames`, `--timeout-s`, `--spin`, `--shading`, `--present` and the measuring options apply; `--display`, `--windowed`, `--content` and `--offscreen` do not.  When another process (the compositor) holds the display it prints `mview: display held by another process (compositor?)` and exits with 1 |
| `--offscreen` | no window: draws `--frames` frames (one when none is asked) of the first view at `--size` into images of its own and reads the last one back |
| `--shot=FILE.ppm` | with `--offscreen`, writes the last frame as a binary PPM |
| `--zoom=N` | with `--offscreen`, looks N times nearer than the framed view (1–64, default 1) |
| `--look=XxY` | with `--offscreen`, centres the view on that pixel of the framed view (default the centre) |
| `--shots=DIR` | with `--offscreen`, writes every frame to `DIR/mview-NNNN.ppm` (frame number from 0, at most 9999 frames); `DIR` must exist |
| `--turn=DEG` | with `--offscreen`, turns the view DEG degrees about the vertical axis after each frame (-360 to 360, default 0) |
| `--pitch=DEG` | with `--offscreen`, tilts the first view DEG degrees, positive looking down (-89 to 89, default 0) |
| `--first=N` | with `--offscreen`, starts at frame N (0 to one less than `--frames`): the view is turned by `--turn` N times first, only the frames from N on are drawn, and `--shots` files and lines are numbered from N, so a run that failed can go on from the next frame |
| `--fps=N` | with `--offscreen`, frames per second (1–240, default 60) used to map global frame numbers deterministically to animation time (`frame / fps`) |
| `--texture=on\|off` | `off` draws without sampling any texture, for a device that cannot (see Rendering); not with `--shading=pixel` (default `on`) |
| `--device=TEXT` | uses the first physical device whose name contains TEXT (default: the first one that can draw) |

To turn the model and keep every frame, use the framed view: do not combine
`--turn` with `--zoom` or `--look`.  With the framed view every vertex of the
model stays inside the view volume at every yaw and pitch; zooming moves parts
of the model out of the picture and in front of the near plane, and costs
depth precision.

## Controls

| Input | Action |
| --- | --- |
| left drag | orbit: yaw 0.5° per pixel, pitch 0.5° per pixel (clamped to ±89°) |
| right or middle drag | pan in the view plane; the model follows the cursor |
| wheel | zoom: distance × 1.1 per notch (down = away), clamped to 0.05–20 × model radius |
| arrows | orbit 5° per press |
| `1`–`8` | select animation clip 1 through 8 with a 0.2 s crossfade |
| `[`, `]` | step to the previous / next animation clip |
| `Space` | return to sequential tour playback (`all`) |
| `+` / `=` / keypad `+`, `-` / keypad `-` | zoom one step in / out |
| `R` | reset to the initial view |
| `Q`, `Esc` | quit |

Keys are Linux evdev codes (zdesktop sends no keymap); keyboard repeat is not
synthesized. Left and right arrows remain bound to camera orbit, so `[` and `]`
step between animation clips. Without a `wl_seat` the viewer still renders,
without input.

## Log

```
MVIEW START run=<t> model=<dir> vertices=<n> triangles=<m> materials=<k> textures=<t>[ shading=pixel|unlit][ texture=off][ animate=<clip>|all]
MVIEW DEVICE run=<t> name=<deviceName> format=<VkFormat> depth=<VkFormat>
MVIEW PRESENT run=<t> asked=<mode> mode=<mode> format=<VkFormat> images=<n> copies=<n> draws=instanced|each submits=<n> inflight=<n> content=<type> content_manager=0|1
MVIEW INPUT run=<t> kind=motion|button|axis|key <event fields> yaw=<deg> pitch=<deg> distance=<d> pan=<x>,<y>
MVIEW FRAME run=<t> frame=<n> yaw=<deg> pitch=<deg> distance=<d> pan=<x>,<y>
MVIEW DISPLAY run=<t> width=<w> height=<h>
MVIEW DIRECT run=<t> size=<w>x<h> copies=<n> frames=<n> fps=<f> ms=<avg> min=<ms> max=<ms>
MVIEW SHOTS run=<t> frame=<n> yaw=<deg> checksum=<hex> file=<path>
MVIEW DONE run=<t> frames=<n> reason=quit|closed|timeout|frames|spin|signal
MVIEW FAILED run=<t> api=<operation> result=<VkResult> cleanup=<VkResult> errno=<e> frames=<n>
```

`MVIEW FRAME` is printed for the first presented frame and for the first
frame presented after the view changed; an unchanged view is not redrawn.
Drag motions are coalesced into one `kind=motion` line per frame. A model that
cannot be read prints `MVIEW MODEL ERROR` with the file, line and reason before
`MVIEW FAILED api=mview_model_load`.

`MVIEW DEVICE` is printed once, right after the renderer opens.  `MVIEW SHOTS`
is printed for every frame an offscreen run writes (`--shots`), with the yaw
the frame was drawn at and the checksum of its RGB bytes.  With `--shots` the
time `MVIEW OFFSCREEN` reports for a frame includes reading it back and
writing the file.

With `--gpu-times` each frame prints `MVIEW GPU run=... frame=N clear_ms= draw_ms=
end_ms= total_ms=`: from timestamps, the pass's start to the end of its clears,
that to the last draw's end, and that to the pass's end.  After the run
`MVIEW GPU SUMMARY` gives the average, least and most of each stage (and the
total) over the frames after the first.  A device whose queue has no valid
timestamp bits prints `MVIEW GPU ... unsupported` once instead.

A `--direct` run prints `MVIEW DISPLAY` (the display mode's size) after the
device, and `MVIEW DIRECT` at the end: the rate over the frames after the first
in the same fields as `MVIEW OFFSCREEN`, followed by the stage times (the fence
among them) that a spin reports.

The first frame is deterministic (no time-based animation), and `R` restores
every view parameter exactly, so the frame after `R` equals the first frame
pixel for pixel.

## Rendering

- One device-local vertex buffer (position, normal, UV; 32-byte stride) and
  one 32-bit index buffer hold every mesh. Indices are sorted into one draw
  group per material, ordered opaque, cutout, blend.
- Six pipelines: alpha mode (opaque; cutout, which discards alpha < 0.5;
  blend, straight alpha without depth writes) × cull mode (back, none).
  Viewport and scissor are dynamic.
- One descriptor set per texture (one combined image sampler, trilinear,
  repeat); untextured materials sample a 1×1 white texture.
- Push constants (128 bytes, both stages): the clip transform and the normal
  rotation as columns, and the material colour.
- Lighting: Lambert from a fixed view-space direction plus 0.35 ambient,
  per vertex, times texture × material colour. Clear colour is dark grey.
- `--shading=pixel` lights every pixel instead (`shaders/pixel.vert`,
  `pixel.frag`, `pixel-cutout.frag`): a host-visible uniform buffer, binding 1
  of every texture's set, holds the scene block (`struct mview_scene`, std140:
  model, view and projection matrices and the normal matrix, whose product is
  the per-vertex path's clip transform; an ambient term; three lights). The
  fragment shader loops over the lights -- one directional, two point lights
  with constant/linear/quadratic attenuation in units of the model radius --
  with Blinn-Phong (`normalize`, `dot`, `max`, `pow`), multiplies texture ×
  material colour by the diffuse light and adds the specular light; the cutout
  variant discards alpha < 0.5. The lights are fixed in view space, so `R`
  still restores the first frame exactly. The block is rewritten before each
  frame is recorded (the previous frame's fence has been waited on).
- Textures are uploaded through one reused host-visible staging buffer (the
  Venus host-visible window is small) and mipmapped with `vkCmdBlitImage`, or
  with a CPU box filter when the format cannot be blitted with linear
  filtering. Depth is D32 (or D24S8 / D32S8 / D16, in that order of
  preference). An offscreen run draws into B8G8R8A8 images, or R8G8B8A8 when
  the device cannot draw into those.
- `--texture=off` samples no texture, for a device that cannot.  Each material
  is drawn in its colour times the mean colour of the opaque texels (alpha of
  128 or more) of its texture, lit per vertex, with `shaders/plain.frag`.  A
  cut-out triangle whose centre texel (the texel under the mean of its three
  texture coordinates) is transparent is left out of the index list instead of
  being discarded per fragment.  No texture is uploaded; every draw binds one
  white texel.
- Unlit models (every material marked `shading unlit` in `model.txt`, such as
  `aurora`) select dedicated unlit shaders (`shaders/unlit.vert`,
  `unlit-skin.vert`, `unlit.frag`, `unlit-cutout.frag`, `unlit-plain.frag`)
  that output `texture * color` directly without lighting and test per-material
  `alpha_cutoff` (carried in push constant offset 108) for cutout discard.
  When the surface or offscreen target and the device support sRGB formats,
  unlit models render to an sRGB colour attachment and sample `R8G8B8A8_SRGB`
  textures so mipmaps and linear filtering operate in linear light; otherwise
  they fall back to UNORM colour and texture formats.
- `--animate=NAME|all|none` (or automatic tour for `mview-rig 2`) loads
  `rig.txt` (`mview-rig 1` or `mview-rig 2`, see
  [`models/README.md`](models/README.md)), uploads per-vertex bone indices and
  weights to vertex binding 2 (locations 4 and 5, `R32G32B32A32_SFLOAT`), and
  draws with separate skinned vertex shaders (`shaders/skin.vert`,
  `shaders/pixel-skin.vert` or `shaders/unlit-skin.vert`) and pipelines.  Each
  in-flight slot owns a host-visible `std140` uniform buffer
  (`mat3x4 bone[256]`, set 1 binding 0) written on the CPU after that slot's
  fence completes.  For `mview-rig 2`, per-bone local translation, rotation
  (quaternion) and scale are sampled and crossfaded before computing
  hierarchical skin matrices.  When animation is disabled, none of the skinning
  resources are created and the static shaders, pipelines and push constants
  run unchanged.
- Shaders are `shaders/*.vert|frag`, compiled offline by
  `shaders/regenerate.py` (glslc, spirv-val) into `shaders/*.spv` and
  `shaders.h`; `shaders/provenance.json` records tool versions and hashes.

## Limits

- Skeletal skinning supports linear-blend skinning (up to four bones per vertex
  and 256 bones per rig) without blend shapes.
- Simple lighting: no normal maps, shadows or MToon-style shading; specular
  highlights only with `--shading=pixel`.
- Lit models sample textures as UNORM because their surface is UNORM; unlit
  models prefer sRGB targets and textures and fall back to UNORM when the
  device or surface does not advertise sRGB.
- Blend materials are drawn after all others but are not sorted far to near.
- A resize keeps the camera; the initial fit is computed for the first size.

## Test

`plan/ws031/tests/run-mview-host-test.sh` builds the model reader, camera and
input handling on the host (ASan/UBSan) and checks the fixture in
`models/test/` (a textured cube with opaque, cutout and blend faces and a
second mesh), malformed models, the initial fit, the front-face winding, and
that `R` restores the view bit for bit. It also loads `models/qs40/` when
present.

`tests/run-rig-host-test.sh` builds the `rig.txt` reader and CPU skinning
reference on the host (ASan/UBSan) and checks valid `mview-rig 1` and
`mview-rig 2` rigs, malformed inputs (truncated files, out-of-range indices,
parent ordering, non-finite values, zero quaternions, unnormalized weights and
trailing lines), CPU-vs-tool vertex agreement across all keys and midpoints,
crossfade continuity, and walk cycle ground/slide/wrap bounds.
