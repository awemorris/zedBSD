# mview build-host tools

## glb2mview.py

Converts a binary glTF 2.0 (`.glb`) file into `model.txt` (`mview 1`),
`rig.txt` (`mview-rig 2`), uncompressed PAM textures (`tex/*.pam`) and
`provenance.json` as described in `../models/README.md`. It runs on the build
host only using Python 3 standard library modules and Pillow; nothing it uses
enters the OS image.

```
python3 userland/tests/mview/tools/glb2mview.py <file.glb> <model directory> \
    [--max-texture-side 1024] [--date <YYYY-MM-DD>] [--keep-source]
```

Regenerating the committed `aurora` model (the exact command is also recorded
in `models/aurora/provenance.json`):

```
python3 userland/tests/mview/tools/glb2mview.py \
    userland/tests/mview/models/aurora/source/aurora_256.glb \
    userland/tests/mview/models/aurora \
    --max-texture-side 1024 --date 2026-12-29 --keep-source
```

What the converter does:

- Parses the glTF 2.0 JSON and binary chunks, reads mesh positions, normals,
  UVs, triangle indices, per-vertex `JOINTS_0` / `WEIGHTS_0`, materials
  (`KHR_materials_unlit`, `alphaMode`, `alphaCutoff`, `doubleSided`,
  `baseColorFactor`, `baseColorTexture`), embedded PNG textures, skin
  hierarchies (in topological parent order with rest TRS and inverse bind
  matrices) and all animation clips (`LINEAR` and `STEP` tracks for
  translation, rotation and scale).
- Computes the union axis-aligned bounding box across the bind pose and every
  animation clip sample so the viewer's initial camera fit keeps the character
  inside the viewport through every animation.
- Decodes embedded textures to RGBA PAM (optionally downscaling with Pillow
  LANCZOS if a side exceeds `--max-texture-side`) and writes `model.txt`,
  `rig.txt`, `tex/*.pam` and `provenance.json` atomically. Repeated runs on the
  same input produce byte-identical output.

## fbx2mview.py

Converts a binary FBX 7.x file (7.4 32-bit and 7.5+ 64-bit record headers,
zlib-compressed arrays) into the `mview 1` model described in
`../models/README.md`. It runs on the build host only and needs Python 3 and
Pillow; nothing it uses enters the OS image.

```
python3 userland/tests/mview/tools/fbx2mview.py <file.fbx> <model directory> \
    [--max-texture-side 1024] --date <YYYY-MM-DD>
```

Run from the top of the tree so the paths recorded in `provenance.json` are
repository-relative. The output directory receives `model.txt`, `tex/*.pam`
and `provenance.json`; `.pam` files of an earlier run that are no longer
produced are removed. The same input always gives byte-identical output.

Regenerating the committed model (the exact command is also stored in
`models/qs40/provenance.json`):

```
python3 userland/tests/mview/tools/fbx2mview.py \
    userland/tests/mview/models/qs40/source/qs40-r4.fbx \
    userland/tests/mview/models/qs40 --max-texture-side 1024 --date 2026-09-22
```

What the converter does:

- Reads `Geometry` (Mesh) `Vertices`, `PolygonVertexIndex`, and layer 0 of
  `LayerElementNormal`, `LayerElementUV` (ByPolygonVertex, ByVertice/ByVertex,
  ByPolygon, AllSame; Direct or IndexToDirect) and `LayerElementMaterial`
  (AllSame, ByPolygon).
- Places each `Model` (Mesh) at its bind pose: the FBX SDK local-transform
  formula along the `Connections` parent chain, times the geometric transform;
  then converts `GlobalSettings` axes and `UnitScaleFactor` to right-handed
  Y-up metres. A mirroring transform reverses triangle winding. Skin
  deformers, bones and blend shapes are ignored. The computed matrix is
  compared with the file's `BindPose` and the difference is printed.
- Numbers materials in the order meshes first use them (a Model's connected
  materials, in connection order, are its material slots) and takes the
  diffuse colour, opacity and the `DiffuseColor` texture's embedded `Video`
  PNG. Normal maps (`_nml`, `Normal` in the file name) are never exported.
- Fan-triangulates polygons, writes vertices at fixed precision, and welds
  vertices whose written line is identical. Triangles of a mesh are grouped by
  material.
- Converts textures to RGBA, shrinks the longer side to the maximum (Pillow
  LANCZOS), and writes PAM. Alpha class per material: `opaque` when every
  texel has alpha 255; `cutout` when at least 98% of texels have alpha <= 8 or
  >= 247; otherwise `blend`; a material opacity below 1 forces `blend`.
- Culling: `none` for material names containing `hair`, `eye`, `facebrow`,
  `faceeyeline`, `facemouth` (any case) and for every `cutout`/`blend`
  material; `back` otherwise.

The summary printed on standard output lists per mesh the FBX polygon count,
the expected fan triangle count (sum of polygon size - 2), the written triangle
and vertex counts, and per texture and material the chosen classes.

## fbx2rig.py

Extracts FBX skin deformers and cluster weights using the exact vertex-welding
table of `fbx2mview.py`, generates a periodic walking clip (upper-body FK and
two-bone leg IK, two steps per second by default), verifies foot contact and
cloth/bag clearances, and writes `rig.txt` (`mview-rig 1`, see
`../models/README.md`). It uses only the Python 3 standard library and
`fbx2mview.py`.

```
python3 userland/tests/mview/tools/fbx2rig.py <file.fbx> <model directory> \
    [--clip walk] [--period 1.0] [--keys 60]
```

Regenerating the committed `qs40` rig:

```
python3 userland/tests/mview/tools/fbx2rig.py \
    userland/tests/mview/models/qs40/source/qs40-r4.fbx \
    userland/tests/mview/models/qs40
```

When `model.txt` already exists in the output directory, `fbx2rig.py` checks
that every welded vertex line matches `model.txt` line for line before writing
`rig.txt` atomically. Only bones referenced with nonzero weight are exported,
and repeated runs produce byte-identical output.

## mview2lite.py

Builds a lightweight `mview 1` model, 2-bone `mview-rig 1` rig and downscaled
PAM textures from an existing full model directory (`model.txt`, `rig.txt` and
`tex/*.pam`). It runs on the build host using only Python 3 standard library
modules and Pillow.

```
python3 userland/tests/mview/tools/mview2lite.py <source dir> <output dir> \
    [--max-texture-side 512] [--max-bones 2] [--date <YYYY-MM-DD>]
```

Regenerating the committed `qs40-lite` model:

```
python3 userland/tests/mview/tools/mview2lite.py \
    userland/tests/mview/models/qs40 \
    userland/tests/mview/models/qs40-lite \
    --max-texture-side 512 --max-bones 2 --date 2026-12-29
```

What the tool does:

- Removes occluded geometry first: body skin hidden beneath clothing and
  shoes, inner mouth geometry behind the closed lips, skull-facing inner hair
  faces, and sub-pixel bag logo/zipper details while keeping stitched strap
  plates intact.
- Decimates each surface with a deterministic quadric error metric (QEM) that
  preserves open boundaries, UV and material seams, face nose/mouth shading
  normals, hair crown curvature and strand tips, shoe sole contact, and
  animated joint edge loops (knees, elbows, wrists and shirt hem).
- Compresses vertex skinning weights to at most two bones per vertex using
  per-vertex least-squares fitting over the walk clip and reuses the source
  clip's keyframe matrices verbatim for all referenced bones.
- Shrinks any texture whose longer side exceeds 512 pixels (Pillow LANCZOS on
  RGBA) and writes `model.txt`, `rig.txt`, `tex/*.pam` and `provenance.json`
  atomically. Repeated runs produce byte-identical output.
