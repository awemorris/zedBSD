#!/usr/bin/env python3
"""Convert a glTF 2.0 binary (.glb) model into an mview model and mview-rig 2 rig.

Runs on the build host only using Python 3 standard library modules and Pillow.
Produces byte-identical output for identical inputs:
  - model.txt (format mview 1 with optional unlit/cutoff material attributes)
  - rig.txt (format mview-rig 2 with skeleton hierarchy, inverse bind matrices
    and per-bone TRS keyframe tracks preserving LINEAR and STEP interpolation)
  - tex/<index>.pam (uncompressed 8-bit RGBA PAM textures)
  - provenance.json
"""
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

import argparse
import hashlib
import io
import json
import math
import os
import pathlib
import re
import struct
import sys
import tempfile

from PIL import Image

MODEL_FORMAT_VERSION = 1
RIG_FORMAT_VERSION = 2
MAX_VERTEX_BONES = 4
MAX_BONES = 256
GLB_MAGIC = 0x46546C67
GLB_CHUNK_JSON = 0x4E4F534A
GLB_CHUNK_BIN = 0x004E4942

GL_UNSIGNED_BYTE = 5121
GL_UNSIGNED_SHORT = 5123
GL_UNSIGNED_INT = 5125
GL_FLOAT = 5126

COMPONENT_FORMATS = {
    GL_UNSIGNED_BYTE: ('B', 1),
    GL_UNSIGNED_SHORT: ('H', 2),
    GL_UNSIGNED_INT: ('I', 4),
    GL_FLOAT: ('f', 4),
}

ACCESSOR_COMPONENTS = {
    'SCALAR': 1,
    'VEC2': 2,
    'VEC3': 3,
    'VEC4': 4,
    'MAT4': 16,
}

SAFE_NAME_RE = re.compile(r'[^A-Za-z0-9._-]+')


def fixed(value, digits):
    """Format a finite float at fixed precision with negative zero normalized."""
    if not math.isfinite(value):
        raise ValueError(f'non-finite float: {value}')
    text = f'{value:.{digits}f}'
    zero = '0.' + ('0' * digits) if digits > 0 else '0'
    if text == '-' + zero:
        return zero
    return text


def sanitize_name(name, fallback):
    """Turn an arbitrary name into the safe ASCII identifier grammar."""
    cleaned = SAFE_NAME_RE.sub('_', (name or '').strip())
    cleaned = cleaned.strip('_')
    if not cleaned:
        cleaned = fallback
    if len(cleaned) > 120:
        cleaned = cleaned[:120]
    return cleaned


def write_atomically(path, data, mode=0o644):
    """Write a complete file via a sibling temporary file and atomic replace."""
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temp_name = tempfile.mkstemp(prefix='.' + path.name + '-', dir=path.parent)
    temp_path = pathlib.Path(temp_name)
    try:
        with os.fdopen(fd, 'wb') as out:
            out.write(data)
            out.flush()
            os.fsync(out.fileno())
        os.chmod(temp_path, mode)
        os.replace(temp_path, path)
    except BaseException:
        temp_path.unlink(missing_ok=True)
        raise


def parse_glb(data):
    """Parse a glTF 2.0 binary container into (json_dict, bin_bytes)."""
    if len(data) < 28:
        raise ValueError('input is smaller than a glTF 2.0 header')
    magic, version, total_length, json_length, json_type = struct.unpack_from('<5I', data, 0)
    if magic != GLB_MAGIC or version != 2 or json_type != GLB_CHUNK_JSON:
        raise ValueError('input is not a glTF 2.0 .glb file')
    if total_length > len(data) or json_length > len(data) - 28:
        raise ValueError('glTF JSON chunk exceeds file size')
    json_bytes = data[20:20 + json_length]
    bin_offset = 20 + json_length
    bin_length, bin_type = struct.unpack_from('<2I', data, bin_offset)
    if bin_type != GLB_CHUNK_BIN or bin_length > len(data) - bin_offset - 8:
        raise ValueError('glTF BIN chunk is missing or truncated')
    gltf = json.loads(json_bytes.decode('utf-8'))
    bin_bytes = data[bin_offset + 8:bin_offset + 8 + bin_length]
    return gltf, bin_bytes


def read_buffer_view(gltf, bin_bytes, view_index):
    """Return (slice_bytes, stride) for a glTF bufferView."""
    views = gltf.get('bufferViews', [])
    if view_index < 0 or view_index >= len(views):
        raise ValueError(f'bufferView {view_index} out of range')
    view = views[view_index]
    if view.get('buffer', 0) != 0:
        raise ValueError('only embedded buffer 0 is supported')
    offset = int(view.get('byteOffset', 0))
    length = int(view.get('byteLength', 0))
    if offset < 0 or length < 0 or offset + length > len(bin_bytes):
        raise ValueError(f'bufferView {view_index} lies outside BIN chunk')
    return bin_bytes[offset:offset + length], int(view.get('byteStride', 0))


def read_accessor(gltf, bin_bytes, acc_index, expected_type=None, normalized_floats=False):
    """Decode every element of a glTF accessor."""
    accessors = gltf.get('accessors', [])
    if acc_index < 0 or acc_index >= len(accessors):
        raise ValueError(f'accessor {acc_index} out of range')
    acc = accessors[acc_index]
    if 'sparse' in acc:
        raise ValueError('sparse accessors are not supported')
    if 'bufferView' not in acc:
        raise ValueError(f'accessor {acc_index} has no bufferView')
    acc_type = acc['type']
    if expected_type is not None and acc_type != expected_type:
        raise ValueError(f'accessor {acc_index} has type {acc_type}, expected {expected_type}')
    comps = ACCESSOR_COMPONENTS.get(acc_type)
    if comps is None:
        raise ValueError(f'unsupported accessor type {acc_type}')
    ctype = int(acc['componentType'])
    if ctype not in COMPONENT_FORMATS:
        raise ValueError(f'unsupported componentType {ctype}')
    fmt_char, comp_size = COMPONENT_FORMATS[ctype]
    count = int(acc['count'])
    if count < 1:
        raise ValueError(f'accessor {acc_index} has count {count}')
    view_bytes, stride = read_buffer_view(gltf, bin_bytes, int(acc['bufferView']))
    byte_offset = int(acc.get('byteOffset', 0))
    elem_size = comps * comp_size
    if stride == 0:
        stride = elem_size
    if byte_offset < 0 or byte_offset + (count - 1) * stride + elem_size > len(view_bytes):
        raise ValueError(f'accessor {acc_index} exceeds its bufferView')

    fmt = f'<{comps}{fmt_char}'
    scale = 1.0
    if normalized_floats and ctype == GL_UNSIGNED_BYTE:
        scale = 1.0 / 255.0
    elif normalized_floats and ctype == GL_UNSIGNED_SHORT:
        scale = 1.0 / 65535.0

    values = []
    for i in range(count):
        raw = struct.unpack_from(fmt, view_bytes, byte_offset + i * stride)
        if normalized_floats and ctype != GL_FLOAT:
            raw = tuple(float(v) * scale for v in raw)
        if comps == 1:
            values.append(raw[0])
        else:
            values.append(raw)
    return values


def normalize3(vec):
    """Normalize a 3-vector, falling back to +Z on a degenerate input."""
    length = math.sqrt(vec[0] * vec[0] + vec[1] * vec[1] + vec[2] * vec[2])
    if length < 1.0e-6:
        return (0.0, 0.0, 1.0)
    return (vec[0] / length, vec[1] / length, vec[2] / length)


def normalize_quat(q):
    """Normalize a quaternion (x, y, z, w)."""
    length = math.sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3])
    if length < 1.0e-6:
        return (0.0, 0.0, 0.0, 1.0)
    return (q[0] / length, q[1] / length, q[2] / length, q[3] / length)


def dot4(a, b):
    """Four-component dot product."""
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]


def affine_identity():
    """Return a row-major 3x4 identity affine matrix."""
    return (
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
    )


def affine_from_trs(t, r, s):
    """Build a row-major 3x4 affine matrix from translation, unit quat, scale."""
    x, y, z, w = normalize_quat(r)
    sx, sy, sz = s
    return (
        (1.0 - 2.0 * (y * y + z * z)) * sx,
        2.0 * (x * y - z * w) * sy,
        2.0 * (x * z + y * w) * sz,
        t[0],
        2.0 * (x * y + z * w) * sx,
        (1.0 - 2.0 * (x * x + z * z)) * sy,
        2.0 * (y * z - x * w) * sz,
        t[1],
        2.0 * (x * z - y * w) * sx,
        2.0 * (y * z + x * w) * sy,
        (1.0 - 2.0 * (x * x + y * y)) * sz,
        t[2],
    )


def affine_mul(a, b):
    """Multiply two row-major 3x4 affine matrices."""
    out = [0.0] * 12
    for row in range(3):
        base = row * 4
        a0, a1, a2, a3 = a[base], a[base + 1], a[base + 2], a[base + 3]
        for col in range(4):
            out[base + col] = a0 * b[col] + a1 * b[4 + col] + a2 * b[8 + col]
        out[base + 3] += a3
    return tuple(out)


def is_identity_trs(t, r, s, tol=1.0e-6):
    """Return True if TRS is identity within tolerance."""
    if any(abs(v) > tol for v in t):
        return False
    if any(abs(v - 1.0) > tol for v in s):
        return False
    q = normalize_quat(r)
    return abs(q[0]) <= tol and abs(q[1]) <= tol and abs(q[2]) <= tol and abs(abs(q[3]) - 1.0) <= tol


def build_skeleton(gltf, bin_bytes):
    """Extract a topologically sorted skeleton (parents strictly before children).

    Returns a dictionary containing:
      - bones: list of dicts {name, parent, rest_t, rest_r, rest_s, inv_bind, gltf_node}
      - node_to_bone: dict mapping glTF node index -> exported bone index
      - joint_to_bone: list mapping skin joint index -> exported bone index
    """
    skins = gltf.get('skins', [])
    if len(skins) != 1:
        raise ValueError(f'expected 1 skin, found {len(skins)}')
    skin = skins[0]
    nodes = gltf.get('nodes', [])
    total_nodes = len(nodes)
    skin_joints = [int(x) for x in skin.get('joints', [])]
    if not skin_joints or len(skin_joints) > MAX_BONES:
        raise ValueError(f'skin joint count {len(skin_joints)} outside 1..{MAX_BONES}')

    parent_of = [-1] * total_nodes
    for idx, node in enumerate(nodes):
        for child in node.get('children', []):
            child = int(child)
            if child < 0 or child >= total_nodes:
                raise ValueError('node child index out of range')
            parent_of[child] = idx

    # Mark animated nodes so non-joint animated ancestors are never dropped.
    animated_nodes = set()
    for anim in gltf.get('animations', []):
        for ch in anim.get('channels', []):
            target = ch.get('target', {})
            if 'node' in target:
                animated_nodes.add(int(target['node']))

    # Collect all joints and their ancestors.
    joint_set = set(skin_joints)
    used_nodes = set()
    for jn in skin_joints:
        if jn < 0 or jn >= total_nodes:
            raise ValueError('skin joint index out of range')
        cur = jn
        seen = set()
        while cur >= 0:
            if cur in seen:
                raise ValueError('cycle in node hierarchy')
            seen.add(cur)
            used_nodes.add(cur)
            cur = parent_of[cur]

    # Extract node TRS and reject matrix-encoded skeleton nodes.
    node_trs = {}
    for idx in used_nodes:
        node = nodes[idx]
        if 'matrix' in node:
            raise ValueError(f'skeleton node {idx} uses a matrix instead of TRS')
        t = tuple(float(x) for x in node.get('translation', (0.0, 0.0, 0.0)))
        r = normalize_quat(tuple(float(x) for x in node.get('rotation', (0.0, 0.0, 0.0, 1.0))))
        s = tuple(float(x) for x in node.get('scale', (1.0, 1.0, 1.0)))
        node_trs[idx] = (t, r, s)

    # Drop unanimated identity root ancestors that are not joints.
    changed = True
    while changed:
        changed = False
        for idx in list(used_nodes):
            p = parent_of[idx]
            if p not in used_nodes and idx not in joint_set and idx not in animated_nodes:
                if is_identity_trs(*node_trs[idx]):
                    used_nodes.remove(idx)
                    changed = True

    if len(used_nodes) > MAX_BONES:
        raise ValueError(f'skeleton has {len(used_nodes)} active nodes, max {MAX_BONES}')

    # Compute depth within used_nodes and sort topologically (parents first).
    depth = {}
    for idx in used_nodes:
        d = 0
        cur = parent_of[idx]
        while cur in used_nodes:
            d += 1
            cur = parent_of[cur]
        depth[idx] = d

    skin_rank = {jn: i for i, jn in enumerate(skin_joints)}
    ordered_nodes = sorted(
        used_nodes,
        key=lambda idx: (depth[idx], skin_rank.get(idx, len(skin_joints) + idx), idx),
    )

    node_to_bone = {nid: bi for bi, nid in enumerate(ordered_nodes)}
    joint_to_bone = [node_to_bone[jn] for jn in skin_joints]

    # Read inverse bind matrices (glTF column-major 4x4 -> row-major 3x4).
    ibm_raw = read_accessor(gltf, bin_bytes, int(skin['inverseBindMatrices']), expected_type='MAT4')
    if len(ibm_raw) < len(skin_joints):
        raise ValueError('inverseBindMatrices shorter than skin joints')
    ibm_by_node = {}
    for ji, jn in enumerate(skin_joints):
        col = ibm_raw[ji]
        row3x4 = tuple(float(col[(k % 4) * 4 + (k // 4)]) for k in range(12))
        ibm_by_node[jn] = row3x4

    used_names = set()
    bones = []
    for bi, nid in enumerate(ordered_nodes):
        raw_name = nodes[nid].get('name', f'bone_{bi}')
        base_name = sanitize_name(raw_name, f'bone_{bi}')
        name = base_name
        suffix = 1
        while name in used_names:
            name = f'{base_name}_{suffix}'
            suffix += 1
        used_names.add(name)

        p_node = parent_of[nid]
        p_bone = node_to_bone[p_node] if p_node in node_to_bone else -1
        if p_bone >= bi:
            raise ValueError('topological sort invariant violated')
        t, r, s = node_trs[nid]
        bones.append({
            'index': bi,
            'name': name,
            'parent': p_bone,
            'rest_t': t,
            'rest_r': r,
            'rest_s': s,
            'inv_bind': ibm_by_node.get(nid, affine_identity()),
            'gltf_node': nid,
        })

    return {
        'bones': bones,
        'node_to_bone': node_to_bone,
        'joint_to_bone': joint_to_bone,
    }


def quantize_weights(joint_tuple, weight_tuple, joint_to_bone):
    """Order up to 4 nonzero influences strongest-first and quantize to sum 1.000000."""
    by_bone = {}
    for j_idx, w in zip(joint_tuple, weight_tuple):
        if w <= 0.0:
            continue
        if j_idx < 0 or j_idx >= len(joint_to_bone):
            raise ValueError(f'vertex joint index {j_idx} out of range')
        bone = joint_to_bone[j_idx]
        by_bone[bone] = by_bone.get(bone, 0.0) + float(w)
    if not by_bone:
        raise ValueError('vertex has zero skinning weights')
    ranked = sorted(by_bone.items(), key=lambda kv: (-kv[1], kv[0]))[:MAX_VERTEX_BONES]
    total = sum(w for _, w in ranked)
    if total <= 0.0:
        raise ValueError('vertex weight sum is non-positive')
    scaled = [(bone, w / total) for bone, w in ranked]
    units = [int(round(w * 1000000.0)) for _, w in scaled]
    filtered = [(bone, u) for (bone, _), u in zip(scaled, units) if u > 0]
    if not filtered:
        filtered = [(scaled[0][0], 1000000)]
    diff = 1000000 - sum(u for _, u in filtered)
    first_bone, first_u = filtered[0]
    filtered[0] = (first_bone, first_u + diff)
    return [(bone, u / 1000000.0) for bone, u in filtered]


def extract_clips(gltf, bin_bytes, skeleton):
    """Extract all glTF animations into mview-rig 2 clip records."""
    animations = gltf.get('animations', [])
    if not animations:
        raise ValueError('expected at least one animation clip')
    bones = skeleton['bones']
    node_to_bone = skeleton['node_to_bone']
    used_clip_names = set()
    clips = []

    for aidx, anim in enumerate(animations):
        raw_name = anim.get('name', f'clip_{aidx}')
        name = sanitize_name(raw_name, f'clip_{aidx}')
        key_lower = name.lower()
        if key_lower in used_clip_names:
            suffix = 1
            while f'{name}_{suffix}'.lower() in used_clip_names:
                suffix += 1
            name = f'{name}_{suffix}'
            key_lower = name.lower()
        used_clip_names.add(key_lower)

        samplers = anim.get('samplers', [])
        channels = anim.get('channels', [])
        duration = 0.0
        tracks = []
        seen_bone_path = set()

        for ch in channels:
            target = ch.get('target', {})
            node_idx = target.get('node')
            path = target.get('path')
            if node_idx is None or int(node_idx) not in node_to_bone:
                continue
            if path == 'translation':
                path_code, expected_type, comp_count = 't', 'VEC3', 3
            elif path == 'rotation':
                path_code, expected_type, comp_count = 'r', 'VEC4', 4
            elif path == 'scale':
                path_code, expected_type, comp_count = 's', 'VEC3', 3
            else:
                continue

            bone_idx = node_to_bone[int(node_idx)]
            if (bone_idx, path_code) in seen_bone_path:
                raise ValueError(f'duplicate track for bone {bone_idx} path {path_code} in clip {name}')
            seen_bone_path.add((bone_idx, path_code))

            sampler = samplers[int(ch['sampler'])]
            interp_raw = sampler.get('interpolation', 'LINEAR')
            if interp_raw == 'LINEAR':
                interp = 'linear'
            elif interp_raw == 'STEP':
                interp = 'step'
            else:
                raise ValueError(f'unsupported interpolation {interp_raw} in clip {name}')

            times = read_accessor(gltf, bin_bytes, int(sampler['input']), expected_type='SCALAR')
            values = read_accessor(
                gltf,
                bin_bytes,
                int(sampler['output']),
                expected_type=expected_type,
                normalized_floats=True,
            )
            if len(values) != len(times):
                raise ValueError(f'clip {name} key count mismatch')
            if not times:
                raise ValueError(f'clip {name} has empty timeline')
            for i in range(1, len(times)):
                if times[i] < times[i - 1]:
                    raise ValueError(f'clip {name} has decreasing timestamps')
            if times[-1] > duration:
                duration = float(times[-1])

            norm_values = []
            for k, val in enumerate(values):
                v = tuple(float(c) for c in val)
                if path_code == 'r':
                    v = normalize_quat(v)
                    if k > 0 and dot4(v, norm_values[-1]) < 0.0:
                        v = (-v[0], -v[1], -v[2], -v[3])
                norm_values.append(v)

            # Collapse constant channels to 1 key, or omit if identical to rest pose.
            first = norm_values[0]
            constant = all(
                all(abs(v[c] - first[c]) <= 1.0e-6 for c in range(comp_count))
                for v in norm_values
            )
            if constant:
                rest_val = bones[bone_idx][f'rest_{path_code}']
                if path_code == 'r' and dot4(first, rest_val) < 0.0:
                    cmp_val = (-first[0], -first[1], -first[2], -first[3])
                else:
                    cmp_val = first
                if all(abs(cmp_val[c] - rest_val[c]) <= 1.0e-6 for c in range(comp_count)):
                    continue
                keys = [(0.0, first)]
            else:
                keys = [(float(t), v) for t, v in zip(times, norm_values)]

            tracks.append({
                'bone': bone_idx,
                'path': path_code,
                'interp': interp,
                'keys': keys,
            })

        if duration <= 0.0:
            raise ValueError(f'clip {name} has non-positive duration {duration}')

        path_order = {'t': 0, 'r': 1, 's': 2}
        tracks.sort(key=lambda tr: (tr['bone'], path_order[tr['path']]))
        clips.append({
            'name': name,
            'duration': duration,
            'tracks': tracks,
        })

    return clips


def sample_clip_pose(bones, clip, sample_time):
    """Evaluate a clip's local bone TRS pose at sample_time (seconds)."""
    pose_t = [b['rest_t'] for b in bones]
    pose_r = [b['rest_r'] for b in bones]
    pose_s = [b['rest_s'] for b in bones]

    for tr in clip['tracks']:
        keys = tr['keys']
        if len(keys) == 1:
            val = keys[0][1]
        else:
            lo = 0
            hi = len(keys) - 1
            while hi - lo > 1:
                mid = (lo + hi) // 2
                if keys[mid][0] <= sample_time:
                    lo = mid
                else:
                    hi = mid
            t0, a = keys[lo]
            t1, b = keys[hi]
            span = t1 - t0
            f = 0.0 if span <= 0.0 else (sample_time - t0) / span
            if f < 0.0:
                f = 0.0
            elif f > 1.0:
                f = 1.0
            if tr['interp'] == 'step':
                f = 1.0 if f >= 1.0 else 0.0
            if tr['path'] == 'r':
                if dot4(a, b) < 0.0:
                    b = (-b[0], -b[1], -b[2], -b[3])
                val = normalize_quat(tuple(a[c] + (b[c] - a[c]) * f for c in range(4)))
            else:
                val = tuple(a[c] + (b[c] - a[c]) * f for c in range(3))

        bi = tr['bone']
        if tr['path'] == 't':
            pose_t[bi] = val
        elif tr['path'] == 'r':
            pose_r[bi] = val
        else:
            pose_s[bi] = val

    return pose_t, pose_r, pose_s


def skin_pose_matrices(bones, pose_t, pose_r, pose_s):
    """Compute world * inverseBind 3x4 skinning matrices for all bones."""
    world = [None] * len(bones)
    for i, b in enumerate(bones):
        local = affine_from_trs(pose_t[i], pose_r[i], pose_s[i])
        p = b['parent']
        world[i] = local if p < 0 else affine_mul(world[p], local)
    return [affine_mul(world[i], bones[i]['inv_bind']) for i in range(len(bones))]


def skin_point(pos, weights, matrices):
    """Skin a single bind-pose vertex position with 1..4 bone weights."""
    x, y, z = pos
    ox = 0.0
    oy = 0.0
    oz = 0.0
    for bone_idx, w in weights:
        m = matrices[bone_idx]
        ox += (m[0] * x + m[1] * y + m[2] * z + m[3]) * w
        oy += (m[4] * x + m[5] * y + m[6] * z + m[7]) * w
        oz += (m[8] * x + m[9] * y + m[10] * z + m[11]) * w
    return (ox, oy, oz)


def measure_animated_bounds(positions, vertex_weights, bones, clips):
    """Compute the axis-aligned bounds across bind pose and every clip key."""
    bmin = [min(p[c] for p in positions) for c in range(3)]
    bmax = [max(p[c] for p in positions) for c in range(3)]

    for clip in clips:
        sample_times = {0.0, clip['duration']}
        for tr in clip['tracks']:
            for t, _ in tr['keys']:
                sample_times.add(t)
        for sample_time in sorted(sample_times):
            pt, pr, ps = sample_clip_pose(bones, clip, sample_time)
            mats = skin_pose_matrices(bones, pt, pr, ps)
            for pos, vw in zip(positions, vertex_weights):
                sp = skin_point(pos, vw, mats)
                for c in range(3):
                    if sp[c] < bmin[c]:
                        bmin[c] = sp[c]
                    if sp[c] > bmax[c]:
                        bmax[c] = sp[c]
    return tuple(bmin), tuple(bmax)


def encode_pam_rgba(image):
    """Encode a Pillow RGBA image as a binary Netpbm P7 PAM file."""
    rgba = image.convert('RGBA')
    width, height = rgba.size
    header = (
        f'P7\n'
        f'WIDTH {width}\n'
        f'HEIGHT {height}\n'
        f'DEPTH 4\n'
        f'MAXVAL 255\n'
        f'TUPLTYPE RGB_ALPHA\n'
        f'ENDHDR\n'
    ).encode('ascii')
    return header + rgba.tobytes()


def convert_glb(glb_path, out_dir, max_texture_side, date_str, cli_command):
    """Convert one .glb into model.txt, rig.txt, tex/*.pam and provenance.json."""
    glb_bytes = glb_path.read_bytes()
    gltf, bin_bytes = parse_glb(glb_bytes)

    meshes = gltf.get('meshes', [])
    if len(meshes) != 1:
        raise ValueError(f'expected 1 mesh, found {len(meshes)}')
    primitives = meshes[0].get('primitives', [])
    if len(primitives) != 1:
        raise ValueError(f'expected 1 primitive, found {len(primitives)}')
    primitive = primitives[0]
    if int(primitive.get('mode', 4)) != 4:
        raise ValueError('only triangle list primitives (mode 4) are supported')

    skeleton = build_skeleton(gltf, bin_bytes)
    bones = skeleton['bones']
    clips = extract_clips(gltf, bin_bytes, skeleton)

    # Read geometry attributes.
    attrs = primitive['attributes']
    positions = [tuple(float(c) for c in v) for v in read_accessor(gltf, bin_bytes, int(attrs['POSITION']), 'VEC3')]
    uvs = [tuple(float(c) for c in v) for v in read_accessor(gltf, bin_bytes, int(attrs['TEXCOORD_0']), 'VEC2')]
    joints_raw = read_accessor(gltf, bin_bytes, int(attrs['JOINTS_0']), 'VEC4')
    weights_raw = read_accessor(gltf, bin_bytes, int(attrs['WEIGHTS_0']), 'VEC4', normalized_floats=True)
    indices = [int(i) for i in read_accessor(gltf, bin_bytes, int(primitive['indices']), 'SCALAR')]
    if len(indices) % 3 != 0:
        raise ValueError('index count is not a multiple of 3')
    vertex_count = len(positions)
    if len(uvs) != vertex_count or len(joints_raw) != vertex_count or len(weights_raw) != vertex_count:
        raise ValueError('vertex attribute counts do not match')
    for idx in indices:
        if idx < 0 or idx >= vertex_count:
            raise ValueError(f'triangle index {idx} out of range')

    if 'NORMAL' in attrs:
        normals = [normalize3(tuple(float(c) for c in v)) for v in read_accessor(gltf, bin_bytes, int(attrs['NORMAL']), 'VEC3')]
        if len(normals) != vertex_count:
            raise ValueError('normal count does not match position count')
    else:
        normals = [(0.0, 0.0, 1.0)] * vertex_count

    vertex_weights = [
        quantize_weights(j_row, w_row, skeleton['joint_to_bone'])
        for j_row, w_row in zip(joints_raw, weights_raw)
    ]

    # Material and texture.
    mat_idx = int(primitive.get('material', -1))
    materials = gltf.get('materials', [])
    if mat_idx < 0 or mat_idx >= len(materials):
        raise ValueError('primitive has no valid material')
    mat = materials[mat_idx]
    mat_name = sanitize_name(mat.get('name', 'material_0'), 'material_0')
    pbr = mat.get('pbrMetallicRoughness', {})
    color = tuple(float(c) for c in pbr.get('baseColorFactor', (1.0, 1.0, 1.0, 1.0)))
    alpha_mode_raw = mat.get('alphaMode', 'OPAQUE')
    if alpha_mode_raw == 'OPAQUE':
        alpha_mode = 'opaque'
    elif alpha_mode_raw == 'MASK':
        alpha_mode = 'cutout'
    elif alpha_mode_raw == 'BLEND':
        alpha_mode = 'blend'
    else:
        raise ValueError(f'unsupported alphaMode {alpha_mode_raw}')
    alpha_cutoff = float(mat.get('alphaCutoff', 0.5))
    cull_mode = 'none' if mat.get('doubleSided', False) else 'back'
    unlit = 'KHR_materials_unlit' in mat.get('extensions', {})

    tex_records = []
    tex_ref = pbr.get('baseColorTexture')
    mat_tex_index = '-'
    if tex_ref is not None:
        tex_obj = gltf['textures'][int(tex_ref['index'])]
        img_obj = gltf['images'][int(tex_obj['source'])]
        img_bytes, _ = read_buffer_view(gltf, bin_bytes, int(img_obj['bufferView']))
        image = Image.open(io.BytesIO(img_bytes)).convert('RGBA')
        src_size = image.size
        long_side = max(src_size)
        if long_side > max_texture_side:
            scale = max_texture_side / float(long_side)
            new_size = (max(1, int(round(src_size[0] * scale))), max(1, int(round(src_size[1] * scale))))
            image = image.resize(new_size, Image.Resampling.LANCZOS)
        pam_bytes = encode_pam_rgba(image)
        tex_rel = 'tex/0.pam'
        write_atomically(out_dir / tex_rel, pam_bytes)
        mat_tex_index = '0'
        tex_records.append({
            'index': 0,
            'file': tex_rel,
            'source': img_obj.get('name', 'texture_0'),
            'source_png_sha256': hashlib.sha256(img_bytes).hexdigest(),
            'source_size': list(src_size),
            'size': list(image.size),
            'pam_sha256': hashlib.sha256(pam_bytes).hexdigest(),
        })

    # Compute animated bounds across all clips so the default camera never clips the model.
    bmin, bmax = measure_animated_bounds(positions, vertex_weights, bones, clips)

    # Format model.txt (format mview 1 with optional shading/cutoff).
    mesh_name = sanitize_name(meshes[0].get('name', 'mesh_0'), 'mesh_0')
    triangle_count = len(indices) // 3
    model_lines = [
        f'mview {MODEL_FORMAT_VERSION}',
        'bounds ' + ' '.join(fixed(v, 6) for v in (*bmin, *bmax)),
    ]
    for trec in tex_records:
        model_lines.append(f"texture {trec['index']} {trec['file']} {trec['size'][0]} {trec['size'][1]}")
    mat_line = (
        f'material 0 {mat_name} texture {mat_tex_index} alpha {alpha_mode} cull {cull_mode} color '
        + ' '.join(fixed(c, 6) for c in color)
    )
    if unlit:
        mat_line += ' shading unlit'
    if alpha_mode == 'cutout':
        mat_line += f' cutoff {fixed(alpha_cutoff, 6)}'
    model_lines.append(mat_line)
    model_lines.append(f'mesh {mesh_name} vertices {vertex_count} triangles {triangle_count}')
    for pos, nrm, uv in zip(positions, normals, uvs):
        model_lines.append(
            'v '
            + ' '.join(fixed(c, 6) for c in pos)
            + ' '
            + ' '.join(fixed(c, 5) for c in nrm)
            + ' '
            + ' '.join(fixed(c, 6) for c in uv)
        )
    for tri in range(triangle_count):
        i0, i1, i2 = indices[tri * 3], indices[tri * 3 + 1], indices[tri * 3 + 2]
        model_lines.append(f't 0 {i0} {i1} {i2}')

    model_bytes = ('\n'.join(model_lines) + '\n').encode('ascii')
    write_atomically(out_dir / 'model.txt', model_bytes)

    # Format rig.txt (format mview-rig 2).
    rig_lines = [
        f'mview-rig {RIG_FORMAT_VERSION}',
        f'bones {len(bones)}',
    ]
    for b in bones:
        rig_lines.append(f"b {b['index']} {b['name']} parent {b['parent']}")
        trs_vals = (*b['rest_t'], *b['rest_r'], *b['rest_s'])
        rig_lines.append(f"rest {b['index']} " + ' '.join(fixed(v, 6) for v in trs_vals))
        rig_lines.append(f"inv {b['index']} " + ' '.join(fixed(v, 6) for v in b['inv_bind']))
    rig_lines.append(f'weights {vertex_count}')
    for vw in vertex_weights:
        parts = [f'w {len(vw)}']
        for bone_idx, weight in vw:
            parts.append(f'{bone_idx} {fixed(weight, 6)}')
        rig_lines.append(' '.join(parts))
    for clip in clips:
        rig_lines.append(f"clip {clip['name']} duration {fixed(clip['duration'], 6)} tracks {len(clip['tracks'])}")
        for tr in clip['tracks']:
            rig_lines.append(f"track {tr['bone']} {tr['path']} {tr['interp']} keys {len(tr['keys'])}")
            for t, val in tr['keys']:
                rig_lines.append(f'k {fixed(t, 6)} ' + ' '.join(fixed(c, 6) for c in val))

    rig_bytes = ('\n'.join(rig_lines) + '\n').encode('ascii')
    write_atomically(out_dir / 'rig.txt', rig_bytes)

    # Format provenance.json.
    converter_path = pathlib.Path(__file__).resolve()
    cwd = pathlib.Path.cwd().resolve()
    try:
        rel_converter = converter_path.relative_to(cwd).as_posix()
    except ValueError:
        rel_converter = converter_path.as_posix()
    try:
        rel_source = glb_path.resolve().relative_to(cwd).as_posix()
    except ValueError:
        rel_source = glb_path.as_posix()

    provenance = {
        'source': {
            'file': glb_path.name,
            'path': rel_source,
            'sha256': hashlib.sha256(glb_bytes).hexdigest(),
        },
        'converter': {
            'path': rel_converter,
            'sha256': hashlib.sha256(converter_path.read_bytes()).hexdigest(),
        },
        'command': cli_command,
        'date': date_str,
        'license': 'Zlib',
        'copyright': '(C) 2026 Awe Morris; published under the Zlib license by the copyright holder',
        'format': 'mview 1 and mview-rig 2, userland/tests/mview/models/README.md',
        'downscale': f'an image whose longer side exceeds {max_texture_side} is resized so that side is {max_texture_side}, keeping the aspect ratio (Pillow LANCZOS on RGBA); smaller images are kept at their size',
        'model_txt_sha256': hashlib.sha256(model_bytes).hexdigest(),
        'rig_txt_sha256': hashlib.sha256(rig_bytes).hexdigest(),
        'counts': {
            'meshes': 1,
            'vertices': vertex_count,
            'triangles': triangle_count,
            'materials': 1,
            'textures': len(tex_records),
            'bones': len(bones),
            'clips': len(clips),
        },
        'clips': [
            {
                'name': clip['name'],
                'duration': round(clip['duration'], 6),
                'tracks': len(clip['tracks']),
            }
            for clip in clips
        ],
        'textures': tex_records,
    }
    prov_bytes = (json.dumps(provenance, indent=2) + '\n').encode('utf-8')
    write_atomically(out_dir / 'provenance.json', prov_bytes)

    print(
        f'glb2mview: vertices={vertex_count} triangles={triangle_count} '
        f'bones={len(bones)} clips={len(clips)} textures={len(tex_records)}'
    )
    print(
        f'glb2mview: model.txt={len(model_bytes)} bytes, '
        f'rig.txt={len(rig_bytes)} bytes'
    )


def main():
    parser = argparse.ArgumentParser(description='Convert a glTF 2.0 .glb into an mview model and mview-rig 2 rig.')
    parser.add_argument('source', type=pathlib.Path, help='input .glb file')
    parser.add_argument('output', type=pathlib.Path, help='output model directory')
    parser.add_argument('--max-texture-side', type=int, default=1024, help='maximum texture dimension (default 1024)')
    parser.add_argument('--date', default='2026-12-29', help='conversion date recorded in provenance.json')
    args = parser.parse_args()

    cli = (
        f'python3 userland/tests/mview/tools/glb2mview.py '
        f'{args.source.as_posix()} {args.output.as_posix()} '
        f'--max-texture-side {args.max_texture_side} --date {args.date}'
    )
    convert_glb(args.source, args.output, args.max_texture_side, args.date, cli)


if __name__ == '__main__':
    main()
