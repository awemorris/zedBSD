#!/bin/sh
# Host test of the mview rig reader, walk metrics and CPU-vs-tool vertex match.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

root=$(cd "$(dirname "$0")/../../../.." && pwd)
mview="$root/userland/tests/mview"
work="$root/build/tmp/mview-rig-host"
mkdir -p "$work"

${CC:-cc} -std=c99 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$mview" \
	"$mview/tests/rig-host-test.c" \
	"$mview/rig.c" "$mview/model.c" "$mview/camera.c" "$mview/input.c" \
	-lm -o "$work/rig-host-test"

# Dump the tool's reference skinned vertex positions for all 60 keys of qs40.
PYTHONDONTWRITEBYTECODE=1 ZEDBSD_DIRECT_PYTHON=1 /usr/bin/python3 - "$mview" "$work/qs40-ref-keys.bin" <<'PY'
import array, pathlib, sys
mview_dir = pathlib.Path(sys.argv[1])
out_path = pathlib.Path(sys.argv[2])
sys.path.insert(0, str(mview_dir / 'tools'))
import fbx2mview, fbx2rig

fbx_path = mview_dir / 'models' / 'qs40' / 'source' / 'qs40-r4.fbx'
scene = fbx2mview.Scene(fbx_path.read_bytes())
conversion = fbx2mview.axis_conversion(scene)
bones, parent_of, name_of = fbx2rig.collect_skeleton(scene)
bone_order_index = {b: i for i, b in enumerate(bones)}
rest_pos, welded_meshes = fbx2rig.extract_skin_and_welds(scene, conversion, bones, parent_of)
rest_by_name = {name_of[b]: rest_pos[b] for b in bones}

# Compute exact float32 positions directly from FBX positions, top-4 quantized weights and walk pose.
quantized = []
used = set()
positions = []
for mesh in welded_meshes:
    for pos, raw in zip(mesh['positions'], mesh['weights']):
        q = fbx2rig.quantize_vertex_weights(raw, bone_order_index, fbx2rig.MAX_VERTEX_BONES)
        quantized.append(q)
        positions.append(pos)
        for bone_id, _, _ in q:
            used.add(bone_id)

exported = [b for b in bones if b in used]
exp_idx = {b: i for i, b in enumerate(exported)}
indexed = [[(exp_idx[b], w) for b, w, _ in q] for q in quantized]

keys = fbx2rig.DEFAULT_KEY_COUNT
buf = array.array('f')
for k in range(keys):
    phase = k / float(keys)
    transforms = fbx2rig.evaluate_walk_pose(phase, bones, parent_of, name_of, rest_by_name)
    mats = [transforms[b] for b in exported]
    for pos, vw in zip(positions, indexed):
        p = fbx2rig.skin_point(pos, vw, mats)
        buf.extend(p)

out_path.write_bytes(buf.tobytes())
PY

# Dump the tool's reference skinned vertex positions for all 60 keys of qs40-lite.
PYTHONDONTWRITEBYTECODE=1 ZEDBSD_DIRECT_PYTHON=1 /usr/bin/python3 - "$mview" "$work/qs40-lite-ref-keys.bin" <<'PY'
import array, pathlib, sys
mview_dir = pathlib.Path(sys.argv[1])
out_path = pathlib.Path(sys.argv[2])
sys.path.insert(0, str(mview_dir / 'tools'))
import mview2lite

lite_dir = mview_dir / 'models' / 'qs40-lite'
_, _, meshes = mview2lite.read_model(lite_dir / 'model.txt')
_, weights, clips = mview2lite.read_rig(lite_dir / 'rig.txt')
positions = [v[:3] for m in meshes for v in m['vertices']]
weight_dicts = [dict(w) for w in weights]
keys = clips[0]['keys']

buf = array.array('f')
for mats in keys:
    for pos, wd in zip(positions, weight_dicts):
        buf.extend(mview2lite.skin_point_3x4(pos, wd, mats))
out_path.write_bytes(buf.tobytes())
PY

# Dump the tool's reference skinned vertex positions for all 8 clips (all keys and midpoints) of aurora.
PYTHONDONTWRITEBYTECODE=1 ZEDBSD_DIRECT_PYTHON=1 /usr/bin/python3 - "$mview" "$work/aurora-ref-samples.bin" <<'PY'
import pathlib, struct, sys
mview_dir = pathlib.Path(sys.argv[1])
out_path = pathlib.Path(sys.argv[2])
sys.path.insert(0, str(mview_dir / 'tools'))
import glb2mview

glb_path = mview_dir / 'models' / 'aurora' / 'source' / 'aurora_256.glb'
gltf, bin_bytes = glb2mview.parse_glb(glb_path.read_bytes())
skeleton = glb2mview.build_skeleton(gltf, bin_bytes)
bones = skeleton['bones']
joint_to_bone = skeleton['joint_to_bone']
clips = glb2mview.extract_clips(gltf, bin_bytes, skeleton)

# Collect bind-pose vertices and weights across all mesh primitives in the same order as convert_glb.
positions = []
vertex_weights = []
for mesh in gltf.get('meshes', []):
    for prim in mesh.get('primitives', []):
        attrs = prim.get('attributes', {})
        pos_list = glb2mview.read_accessor(gltf, bin_bytes, attrs['POSITION'], 'VEC3')
        joints_list = glb2mview.read_accessor(gltf, bin_bytes, attrs['JOINTS_0'], 'VEC4')
        weights_list = glb2mview.read_accessor(gltf, bin_bytes, attrs['WEIGHTS_0'], 'VEC4', normalized_floats=True)
        for p, j, w in zip(pos_list, joints_list, weights_list):
            positions.append(p)
            vertex_weights.append(glb2mview.quantize_weights(j, w, joint_to_bone))

samples = []
for clip_idx, clip in enumerate(clips):
    key_times = {0.0, clip['duration']}
    for tr in clip['tracks']:
        for t, _ in tr['keys']:
            key_times.add(t)
    ordered = sorted(key_times)
    eval_times = []
    for i, t in enumerate(ordered):
        eval_times.append(t)
        if i + 1 < len(ordered) and ordered[i + 1] > t + 1.0e-6:
            eval_times.append(0.5 * (t + ordered[i + 1]))
    for t in eval_times:
        pt, pr, ps = glb2mview.sample_clip_pose(bones, clip, t)
        mats = glb2mview.skin_pose_matrices(bones, pt, pr, ps)
        verts = []
        for pos, vw in zip(positions, vertex_weights):
            verts.extend(glb2mview.skin_point(pos, vw, mats))
        samples.append((clip_idx, t, verts))

parts = [struct.pack('<II', len(samples), len(positions))]
fmt = f'<{len(positions) * 3}f'
for clip_idx, t, verts in samples:
    parts.append(struct.pack('<If', clip_idx, t))
    parts.append(struct.pack(fmt, *verts))
out_path.write_bytes(b''.join(parts))
PY

ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
	"$work/rig-host-test" "$work/scratch" "$mview/models/qs40" "$work/qs40-ref-keys.bin" \
	"$mview/models/qs40-lite" "$work/qs40-lite-ref-keys.bin" \
	"$mview/models/aurora" "$work/aurora-ref-samples.bin"
