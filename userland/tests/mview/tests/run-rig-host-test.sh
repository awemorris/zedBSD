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

ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
	"$work/rig-host-test" "$work/scratch" "$mview/models/qs40" "$work/qs40-ref-keys.bin" \
	"$mview/models/qs40-lite" "$work/qs40-lite-ref-keys.bin"
