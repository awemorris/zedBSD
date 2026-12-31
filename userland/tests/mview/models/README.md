# mview models

Each directory below holds one model converted for `/bin/mview` by
`../tools/glb2mview.py`, `../tools/fbx2mview.py` or `../tools/mview2lite.py`.
The viewer reads only these files; it never sees glTF/GLB, FBX, zlib or PNG.

| File | Content |
| --- | --- |
| `model.txt` | the polygon list (format `mview 1`, below) |
| `rig.txt` | optional skeleton weights and keyframed clips (format `mview-rig 1` or `mview-rig 2`, below) |
| `tex/<index>.pam` | one uncompressed RGBA texture per `texture` line |
| `provenance.json` | source file and SHA-256, converter path and SHA-256, the exact regeneration command, downscale rule, counts, copyright |
| `LICENSE` | license text when a model carries a standalone license file |
| `source/` | the original source asset (GLB or FBX) the model was converted from |

`aurora/` is the default demo model (99 triangles, 141 vertices, 29 bones,
one 256×256 RGBA texture, one bone per vertex, eight animation clips: `Idle`,
`Walk`, `Run`, `Jump`, `Wave`, `Dance`, `Twirl`, `Cheer`), converted from
`source/aurora_256.glb` by `../tools/glb2mview.py`. It is published by the
copyright holder (Awe Morris) under the Zlib license (`aurora/LICENSE`).

`qs40/` is the character model (`QS-40-49244 r4.fbx`); the copyright holder
permitted committing it and its conversion.
`qs40-lite/` is its lightweight reduction (under 9,000 triangles, at most two
bone influences per vertex, textures bounded to 512 pixels on the longer side)
generated deterministically from `qs40/` by `../tools/mview2lite.py`.

## Format `mview 1`

UTF-8 text (in practice ASCII), LF line ends, one record per line, fields
separated by one space, no comments and no blank lines. The records appear in
this order: the header, `bounds`, all `texture` lines, all `material` lines,
then each mesh as a `mesh` line followed immediately by its `v` lines and its
`t` lines.

```
mview 1
bounds <minx> <miny> <minz> <maxx> <maxy> <maxz>
texture <index> <file> <width> <height>
material <index> <name> texture <index|-> alpha opaque|cutout|blend cull back|none color <r> <g> <b> <a> [shading lit|unlit] [cutoff <v>]
mesh <name> vertices <n> triangles <m>
v <x> <y> <z> <nx> <ny> <nz> <u> <v>
t <material> <i0> <i1> <i2>
```

### Coordinates

- Right-handed, +Y up, metres. The converter applies each mesh's bind-pose
  global transform (FBX `Lcl` translation/rotation/scaling, pivots, pre/post
  rotation, geometric transform, parent chain) and the file's `GlobalSettings`
  axes and `UnitScaleFactor`. Skinning, bones and blend shapes are not applied.
- A character model faces +Z (toward a camera placed on +Z looking at -Z) and
  stands on y = 0.
- Front faces are counter-clockwise when seen from the front (Vulkan:
  `VK_FRONT_FACE_COUNTER_CLOCKWISE` with a projection that keeps +Y up on
  screen; flip the setting if the projection flips Y).

### Records

- `bounds`: the axis-aligned box enclosing the model's bind-pose vertices (or
  the union of all animated poses when a converter pre-computes animation
  framing bounds so the default camera never clips any clip).
- `texture`: `index` counts 0, 1, 2, ... in file order. `file` is relative to
  the directory of `model.txt`. `width` and `height` repeat the PAM header.
- `material`: `index` counts 0, 1, 2, ... in file order. `name` has no spaces
  (anything but ASCII letters, digits, `.`, `-`, `_` became `_`). `texture` is
  a texture index or `-` for none. `color` is the diffuse colour and opacity,
  each 0..1; the fragment colour is `texture * color` (only `color` when the
  texture is `-`). Optional trailing fields (each at most once, in any order):
  - `shading lit|unlit`: defaults to `lit`; `unlit` outputs `texture * color`
    without lighting.
  - `cutoff <v>`: finite alpha threshold in `0..1` for `alpha cutout`
    (defaults to `0.5`).
  - `alpha opaque`: alpha is ignored.
  - `alpha cutout`: discard fragments with alpha < `cutoff` (default 0.5); no
    blending.
  - `alpha blend`: straight (non-premultiplied) alpha blending, drawn after
    opaque and cutout geometry, far to near.
  - `cull back`: back faces are culled. `cull none`: drawn double-sided.
- `mesh`: `name` as for materials; `vertices` and `triangles` count exactly
  the `v` and `t` lines that follow.
- `v`: position (metres), unit normal, texture coordinate. Several vertices of
  one mesh are never byte-identical: identical vertices were welded.
- `t`: `material` is a material index; `i0 i1 i2` index the `v` lines of the
  **same mesh**, counted from 0. Within a mesh, triangles are grouped by
  ascending material index, so each material is one contiguous index range.

### Numbers

Fixed precision, so conversion is byte-for-byte reproducible: positions and
texture coordinates `%.6f`, normals `%.5f`, `bounds` and `color` `%.6f`
(negative zero is written as `0.000...`). Indices and sizes are decimal
integers.

### Texture coordinates

`u` runs left to right. `v` is already flipped for Vulkan: `v = 0` is the
first (top) row of the PAM image (the converter writes `v' = 1 - v` because FBX
puts `v = 0` at the bottom of the image). Values outside 0..1 wrap (repeat
addressing).

### Textures

PAM (netpbm `P7`), header exactly:

```
P7
WIDTH <w>
HEIGHT <h>
DEPTH 4
MAXVAL 255
TUPLTYPE RGB_ALPHA
ENDHDR
```

followed by `w * h * 4` bytes: rows from top to bottom, each pixel R, G, B, A,
straight alpha, sRGB-encoded colour (sample as `VK_FORMAT_R8G8B8A8_SRGB`).
Only diffuse (base colour) textures are exported; normal, emission and
separate alpha textures of the source are dropped. Identical embedded images
are stored once. Images whose longer side exceeds 1024 are shrunk to 1024
keeping the aspect ratio.

## Format `mview-rig 1`

Optional companion file `rig.txt` sitting beside `model.txt`, produced by
`../tools/fbx2rig.py`. UTF-8 text (in practice ASCII), LF line ends, one record
per line, fields separated by one space, no comments and no blank lines.
`model.txt` is unchanged when a rig is present.

```
mview-rig 1
bones <B>
b <index> <name>
weights <V>
w <n> <j0> <w0> [<j1> <w1> ...]
clip <name> period <seconds> keys <K>
key <k>
m <bone> <m00> <m01> <m02> <m03> <m10> <m11> <m12> <m13> <m20> <m21> <m22> <m23>
```

### Records

- `mview-rig 1`: required first line naming the format version.
- `bones <B>`: number of exported bones (`1 <= B <= 256`). Only bones with
  nonzero weight on at least one vertex are written. Followed immediately by
  exact `B` lines `b <index> <name>` with `<index>` counting `0, 1, ..., B - 1`
  and sanitized unique ASCII names (same character rules as `model.txt`).
- `weights <V>`: vertex count, which must equal the total number of `v` lines
  across all meshes in `model.txt`. Followed immediately by exact `V` lines in
  the exact mesh and `v` order of `model.txt`:
  `w <n> <j0> <w0> ...` with `1 <= n <= 4`, distinct bone indices `0 <= ji < B`,
  finite weights `0 <= wi <= 1`, and `sum(wi) == 1` (within `1e-4`; written at
  `%.6f` summing to `1.000000`).
- `clip <name> period <seconds> keys <K>`: one or more animation clips (at most
  16 clips, `seconds > 0`, `1 <= K <= 1024`, unique names). Followed immediately
  by `K` key blocks in order:
  - `key <k>` with `k` counting `0, 1, ..., K - 1`. Key `k` is sampled at phase
    `k / K` of the cycle; key `K` wraps to key `0` for seamless looping.
  - Exact `B` lines `m <bone> <m00> ... <m23>` with `<bone>` counting
    `0, 1, ..., B - 1` and 12 finite floating-point entries forming a row-major
    3x4 affine matrix applied directly to bind-pose vertices in `model.txt`
    coordinates (right-handed, +Y up, metres):
    `p' = (m00*x + m01*y + m02*z + m03, m10*x + m11*y + m12*z + m13, m20*x + m21*y + m22*z + m23)`
    and `n' = normalize(M_3x3 * n)`.

### Numbers

Weights, clip periods and matrix entries are written at fixed precision `%.6f`
(negative zero written as `0.000000`) so regeneration is byte-for-byte
reproducible. Indices and counts are unsigned decimal integers.

## Format `mview-rig 2`

Hierarchical skeleton and per-bone TRS keyframe format, produced by
`../tools/glb2mview.py`. Storing parent relationships, inverse bind matrices
and local translation, unit quaternion rotation and scale allows smooth
crossfading between animation clips in local TRS space before computing world
skinning matrices.

```
mview-rig 2
bones <B>
b <index> <name> parent <parent|-1>
rest <index> <tx> <ty> <tz> <rx> <ry> <rz> <rw> <sx> <sy> <sz>
inv <index> <m00> <m01> <m02> <m03> <m10> <m11> <m12> <m13> <m20> <m21> <m22> <m23>
weights <V>
w <n> <j0> <w0> [<j1> <w1> ...]
clip <name> duration <seconds> tracks <T>
track <bone> t|r|s linear|step keys <K>
k <time> <v0> <v1> <v2> [<v3>]
```

### Records

- `mview-rig 2`: required first line naming the format version.
- `bones <B>`: number of skeleton bones (`1 <= B <= 256`) in topological parent
  order. For each bone `0, 1, ..., B - 1`, three consecutive lines appear:
  - `b <index> <name> parent <parent|-1>`: `parent` is `-1` for a root bone or
    strictly less than `<index>` (`0 <= parent < index`).
  - `rest <index> <tx> <ty> <tz> <rx> <ry> <rz> <rw> <sx> <sy> <sz>`: rest local
    translation, unit quaternion `(x, y, z, w)` (non-zero length) and scale.
  - `inv <index> <m00> ... <m23>`: row-major 3x4 affine inverse bind matrix.
- `weights <V>`: identical syntax and validation rules as `mview-rig 1`.
- `clip <name> duration <seconds> tracks <T>`: one or more animation clips
  (`1 <= clips <= 16`, `seconds > 0`, `0 <= T <= 3 * B`, unique names).
  Followed by `T` track blocks:
  - `track <bone> t|r|s linear|step keys <K>`: animates translation (`t`, 3
    floats), rotation quaternion (`r`, 4 floats `(x, y, z, w)`), or scale (`s`,
    3 floats) of `<bone>` with `linear` or `step` interpolation and `1 <= K <= 1024`.
    Each `(bone, path)` pair appears at most once per clip.
  - Exact `K` lines `k <time> <v0> ...`: finite timestamps monotonically
    non-decreasing (`time[i] >= time[i - 1]`), finite values; rotation keys
    must have non-zero quaternion length.
- Sampling starts from `rest`, evaluates each track at `t` (clamping outside
  the track's key time range, snapping `step` tracks and using shortest-arc
  normalized linear interpolation for `r`), optionally blends local TRS poses
  during clip transitions, computes `world[i] = world[parent[i]] * TRS(pose[i])`
  and outputs `skin[i] = world[i] * inv[i]`.
