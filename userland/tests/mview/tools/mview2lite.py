#!/usr/bin/env python3
"""Build a lightweight mview model and 2-bone walk rig from a full mview model.

Reads an existing mview model directory (model.txt, rig.txt and tex/*.pam),
removes occluded and sub-pixel detail geometry, decimates each surface with
boundary-, seam-, normal- and skinning-aware quadric error metrics (QEM),
compresses vertex weights to at most two bones per vertex while reusing the
source clip matrices verbatim, and downscales textures to a bounded longer side.

Runs on the build host using only the Python 3 standard library and Pillow.
Repeated runs on identical inputs produce byte-identical outputs.
"""
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import argparse
import collections
import hashlib
import heapq
import json
import math
import os
import pathlib
import sys
import tempfile

from PIL import Image

MODEL_FORMAT_VERSION = 1
RIG_FORMAT_VERSION = 1
DEFAULT_MAX_TEXTURE_SIDE = 512
DEFAULT_MAX_BONES = 2
COPYRIGHT_HOLDER = 'the zedBSD project author (user); commit permitted'

# Per-material triangle budgets tuned for ~8,200 triangles total (under 9,000),
# keeping generous detail on the face (nose/mouth shading), eyes/brows, hair
# crown silhouette, hands, and animated clothing joints.
MATERIAL_TARGETS = (
    ('HairBack', 380),
    ('Hair_00_HAIR', 2850),
    ('Body_00_SKIN', 1020),
    ('Bottoms', 680),
    ('Shoes', 340),
    ('Tops', 670),
    ('FaceMouth', 40),
    ('EyeIris', 130),
    ('EyeHighlight', 20),
    ('EyeWhite', 130),
    ('FaceBrow', 58),
    ('FaceEyeline', 120),
    ('Face_00_SKIN', 1400),
)

# Targets for the bag mesh: stitched body+strap+plates as one watertight surface,
# and floating metal buckle rings decimated separately so they never starve the strap.
BAG_STITCHED_TARGET = 500
BAG_RINGS_TARGET = 100


# ---------------------------------------------------------------------------
# Formatting and atomic file I/O (matching fbx2mview.py and fbx2rig.py).

def fixed(value, digits):
    """Format value at fixed precision with negative zero normalized to zero."""
    text = f'{value:.{digits}f}'
    if text == '-' + ('0.' + '0' * digits):
        return text[1:]
    return text


def write_atomically(path, data):
    """Write bytes to path via a sibling temporary file and atomic rename."""
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f'.{path.name}.', dir=str(path.parent))
    try:
        with os.fdopen(fd, 'wb') as handle:
            handle.write(data)
        os.chmod(tmp_name, 0o644)
        os.replace(tmp_name, path)
    except Exception:
        if os.path.exists(tmp_name):
            os.unlink(tmp_name)
        raise


def sha256_bytes(data):
    """Hex SHA-256 digest of a bytes object."""
    return hashlib.sha256(data).hexdigest()


def repo_relative(path):
    """Return path relative to the current working directory if inside it."""
    try:
        return path.resolve().relative_to(pathlib.Path.cwd().resolve()).as_posix()
    except ValueError:
        return path.as_posix()


# ---------------------------------------------------------------------------
# Model, rig, and PAM texture I/O.

def read_model(model_path):
    """Parse an mview 1 model.txt file."""
    textures = []
    materials = []
    meshes = []
    for raw in model_path.read_text(encoding='ascii').splitlines():
        parts = raw.split()
        if not parts:
            continue
        tag = parts[0]
        if tag == 'texture':
            textures.append({
                'index': int(parts[1]),
                'file': parts[2],
                'width': int(parts[3]),
                'height': int(parts[4]),
            })
        elif tag == 'material':
            materials.append({
                'index': int(parts[1]),
                'name': parts[2],
                'texture': None if parts[4] == '-' else int(parts[4]),
                'alpha': parts[6],
                'cull': parts[8],
                'color': tuple(float(x) for x in parts[10:14]),
            })
        elif tag == 'mesh':
            meshes.append({
                'name': parts[1],
                'vertices': [],
                'triangles': [],
            })
        elif tag == 'v':
            meshes[-1]['vertices'].append(tuple(float(x) for x in parts[1:9]))
        elif tag == 't':
            meshes[-1]['triangles'].append((
                int(parts[1]),
                int(parts[2]),
                int(parts[3]),
                int(parts[4]),
            ))
    return textures, materials, meshes


def read_rig(rig_path):
    """Parse an mview-rig 1 rig.txt file, keeping exact clip matrix strings."""
    bones = []
    weights = []
    clips = []
    cur_clip = None
    cur_key = None
    for raw in rig_path.read_text(encoding='ascii').splitlines():
        parts = raw.split()
        if not parts:
            continue
        tag = parts[0]
        if tag == 'b':
            bones.append(parts[2])
        elif tag == 'w':
            count = int(parts[1])
            entry = []
            for i in range(count):
                entry.append((int(parts[2 + 2 * i]), float(parts[3 + 2 * i])))
            weights.append(entry)
        elif tag == 'clip':
            cur_clip = {
                'name': parts[1],
                'period_str': parts[3],
                'period': float(parts[3]),
                'keys': [],
                'key_strs': [],
            }
            clips.append(cur_clip)
        elif tag == 'key':
            cur_key = [None] * len(bones)
            cur_key_str = [None] * len(bones)
            cur_clip['keys'].append(cur_key)
            cur_clip['key_strs'].append(cur_key_str)
        elif tag == 'm':
            bi = int(parts[1])
            vals = [float(x) for x in parts[2:14]]
            cur_key[bi] = (
                (vals[0], vals[1], vals[2], vals[3]),
                (vals[4], vals[5], vals[6], vals[7]),
                (vals[8], vals[9], vals[10], vals[11]),
            )
            cur_key_str[bi] = ' '.join(parts[2:14])
    return bones, weights, clips


def read_pam(path):
    """Read an RGBA8 PAM (P7) image into a Pillow RGBA Image."""
    data = path.read_bytes()
    end_marker = b'ENDHDR\n'
    pos = data.find(end_marker)
    if pos < 0:
        raise ValueError(f'{path}: missing ENDHDR')
    header = data[:pos].decode('ascii').splitlines()
    width = height = depth = maxval = 0
    for line in header:
        parts = line.split()
        if not parts:
            continue
        if parts[0] == 'WIDTH':
            width = int(parts[1])
        elif parts[0] == 'HEIGHT':
            height = int(parts[1])
        elif parts[0] == 'DEPTH':
            depth = int(parts[1])
        elif parts[0] == 'MAXVAL':
            maxval = int(parts[1])
    if depth != 4 or maxval != 255:
        raise ValueError(f'{path}: unsupported PAM depth={depth} maxval={maxval}')
    pixels = data[pos + len(end_marker):]
    if len(pixels) != width * height * 4:
        raise ValueError(f'{path}: truncated PAM pixel data')
    return Image.frombytes('RGBA', (width, height), pixels)


def encode_pam(image):
    """Encode a Pillow RGBA image as a netpbm P7 PAM byte string."""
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


def downscale_textures(src_dir, dst_dir, textures, max_side):
    """Downscale textures exceeding max_side and write them to dst_dir/tex/."""
    out_textures = []
    provenance_textures = []
    for tex in textures:
        src_path = src_dir / tex['file']
        src_bytes = src_path.read_bytes()
        img = read_pam(src_path)
        src_w, src_h = img.size
        long_side = max(src_w, src_h)
        if long_side > max_side:
            scale = max_side / float(long_side)
            dst_w = max(1, int(round(src_w * scale)))
            dst_h = max(1, int(round(src_h * scale)))
            img = img.resize((dst_w, dst_h), Image.Resampling.LANCZOS)
        else:
            dst_w, dst_h = src_w, src_h
        pam_bytes = encode_pam(img)
        dst_path = dst_dir / tex['file']
        write_atomically(dst_path, pam_bytes)
        out_textures.append({
            'index': tex['index'],
            'file': tex['file'],
            'width': dst_w,
            'height': dst_h,
        })
        provenance_textures.append({
            'index': tex['index'],
            'file': tex['file'],
            'source_size': [src_w, src_h],
            'size': [dst_w, dst_h],
            'source_pam_sha256': sha256_bytes(src_bytes),
            'pam_sha256': sha256_bytes(pam_bytes),
        })
    return out_textures, provenance_textures


# ---------------------------------------------------------------------------
# 3D math and uniform-grid raycaster for deterministic occlusion culling.

def v_sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def v_cross(a, b):
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def v_dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def v_norm(a):
    return math.sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2])


def v_unit(a):
    length = v_norm(a)
    if length < 1e-12:
        return (0.0, 0.0, 1.0)
    return (a[0] / length, a[1] / length, a[2] / length)


def fibonacci_sphere(count):
    """Return count deterministic unit vectors evenly distributed on the sphere."""
    dirs = []
    golden_angle = math.pi * (3.0 - math.sqrt(5.0))
    for i in range(count):
        y = 1.0 - (2.0 * (i + 0.5)) / float(count)
        r = math.sqrt(max(0.0, 1.0 - y * y))
        theta = golden_angle * i
        dirs.append((math.cos(theta) * r, y, math.sin(theta) * r))
    return dirs


class TriGrid:
    """Uniform 3D voxel grid for fast Möller-Trumbore ray-triangle occlusion."""

    def __init__(self, triangles, cell_size=0.025):
        self.triangles = []
        self.cell_size = cell_size
        self.inv_cell = 1.0 / cell_size
        self.cells = collections.defaultdict(list)
        if not triangles:
            self.bmin = (0.0, 0.0, 0.0)
            self.bmax = (0.0, 0.0, 0.0)
            return
        minx = miny = minz = 1e30
        maxx = maxy = maxz = -1e30
        for p0, p1, p2 in triangles:
            e1 = v_sub(p1, p0)
            e2 = v_sub(p2, p0)
            idx = len(self.triangles)
            self.triangles.append((p0, e1, e2))
            tx0 = min(p0[0], p1[0], p2[0])
            ty0 = min(p0[1], p1[1], p2[1])
            tz0 = min(p0[2], p1[2], p2[2])
            tx1 = max(p0[0], p1[0], p2[0])
            ty1 = max(p0[1], p1[1], p2[1])
            tz1 = max(p0[2], p1[2], p2[2])
            if tx0 < minx:
                minx = tx0
            if ty0 < miny:
                miny = ty0
            if tz0 < minz:
                minz = tz0
            if tx1 > maxx:
                maxx = tx1
            if ty1 > maxy:
                maxy = ty1
            if tz1 > maxz:
                maxz = tz1
        pad = 1e-4
        self.bmin = (minx - pad, miny - pad, minz - pad)
        self.bmax = (maxx + pad, maxy + pad, maxz + pad)
        inv = self.inv_cell
        bx0, by0, bz0 = self.bmin
        for idx, (p0, e1, e2) in enumerate(self.triangles):
            p1 = (p0[0] + e1[0], p0[1] + e1[1], p0[2] + e1[2])
            p2 = (p0[0] + e2[0], p0[1] + e2[1], p0[2] + e2[2])
            ix0 = int(math.floor((min(p0[0], p1[0], p2[0]) - bx0) * inv))
            iy0 = int(math.floor((min(p0[1], p1[1], p2[1]) - by0) * inv))
            iz0 = int(math.floor((min(p0[2], p1[2], p2[2]) - bz0) * inv))
            ix1 = int(math.floor((max(p0[0], p1[0], p2[0]) - bx0) * inv))
            iy1 = int(math.floor((max(p0[1], p1[1], p2[1]) - by0) * inv))
            iz1 = int(math.floor((max(p0[2], p1[2], p2[2]) - bz0) * inv))
            for ix in range(ix0, ix1 + 1):
                for iy in range(iy0, iy1 + 1):
                    for iz in range(iz0, iz1 + 1):
                        self.cells[(ix, iy, iz)].append(idx)
        self.nx = int(math.floor((self.bmax[0] - bx0) * inv)) + 1
        self.ny = int(math.floor((self.bmax[1] - by0) * inv)) + 1
        self.nz = int(math.floor((self.bmax[2] - bz0) * inv)) + 1

    def ray_hits(self, orig, direction, max_dist):
        """Return True if segment orig + t*direction (t in (1e-5, max_dist)) hits."""
        if not self.triangles:
            return False
        ox, oy, oz = orig
        dx, dy, dz = direction
        bmin = self.bmin
        bmax = self.bmax

        # Slab intersection with grid bounding box.
        tmin = 1e-5
        tmax = max_dist
        for o, d, mn, mx in (
            (ox, dx, bmin[0], bmax[0]),
            (oy, dy, bmin[1], bmax[1]),
            (oz, dz, bmin[2], bmax[2]),
        ):
            if abs(d) < 1e-12:
                if o < mn or o > mx:
                    return False
            else:
                inv_d = 1.0 / d
                t0 = (mn - o) * inv_d
                t1 = (mx - o) * inv_d
                if t0 > t1:
                    t0, t1 = t1, t0
                if t0 > tmin:
                    tmin = t0
                if t1 < tmax:
                    tmax = t1
                if tmin > tmax:
                    return False

        # Amanatides-Woo 3D DDA traversal from entry point.
        sx = ox + dx * tmin
        sy = oy + dy * tmin
        sz = oz + dz * tmin
        inv = self.inv_cell
        cs = self.cell_size
        ix = min(max(int(math.floor((sx - bmin[0]) * inv)), 0), self.nx - 1)
        iy = min(max(int(math.floor((sy - bmin[1]) * inv)), 0), self.ny - 1)
        iz = min(max(int(math.floor((sz - bmin[2]) * inv)), 0), self.nz - 1)

        if dx > 1e-12:
            step_x = 1
            t_max_x = tmin + ((bmin[0] + (ix + 1) * cs) - sx) / dx
            t_delta_x = cs / dx
        elif dx < -1e-12:
            step_x = -1
            t_max_x = tmin + ((bmin[0] + ix * cs) - sx) / dx
            t_delta_x = -cs / dx
        else:
            step_x = 0
            t_max_x = 1e30
            t_delta_x = 1e30

        if dy > 1e-12:
            step_y = 1
            t_max_y = tmin + ((bmin[1] + (iy + 1) * cs) - sy) / dy
            t_delta_y = cs / dy
        elif dy < -1e-12:
            step_y = -1
            t_max_y = tmin + ((bmin[1] + iy * cs) - sy) / dy
            t_delta_y = -cs / dy
        else:
            step_y = 0
            t_max_y = 1e30
            t_delta_y = 1e30

        if dz > 1e-12:
            step_z = 1
            t_max_z = tmin + ((bmin[2] + (iz + 1) * cs) - sz) / dz
            t_delta_z = cs / dz
        elif dz < -1e-12:
            step_z = -1
            t_max_z = tmin + ((bmin[2] + iz * cs) - sz) / dz
            t_delta_z = -cs / dz
        else:
            step_z = 0
            t_max_z = 1e30
            t_delta_z = 1e30

        cells = self.cells
        tris = self.triangles
        tested = set()
        t_cur = tmin
        while t_cur <= tmax:
            bucket = cells.get((ix, iy, iz))
            if bucket:
                for ti in bucket:
                    if ti in tested:
                        continue
                    tested.add(ti)
                    p0, e1, e2 = tris[ti]
                    hx = dy * e2[2] - dz * e2[1]
                    hy = dz * e2[0] - dx * e2[2]
                    hz = dx * e2[1] - dy * e2[0]
                    det = e1[0] * hx + e1[1] * hy + e1[2] * hz
                    if -1e-10 < det < 1e-10:
                        continue
                    f = 1.0 / det
                    tx = ox - p0[0]
                    ty = oy - p0[1]
                    tz = oz - p0[2]
                    u = f * (tx * hx + ty * hy + tz * hz)
                    if u < -1e-6 or u > 1.0 + 1e-6:
                        continue
                    qx = ty * e1[2] - tz * e1[1]
                    qy = tz * e1[0] - tx * e1[2]
                    qz = tx * e1[1] - ty * e1[0]
                    v = f * (dx * qx + dy * qy + dz * qz)
                    if v < -1e-6 or u + v > 1.0 + 1e-6:
                        continue
                    t_hit = f * (e2[0] * qx + e2[1] * qy + e2[2] * qz)
                    if 1e-5 < t_hit < max_dist:
                        return True

            if t_max_x <= t_max_y and t_max_x <= t_max_z:
                t_cur = t_max_x
                t_max_x += t_delta_x
                ix += step_x
                if ix < 0 or ix >= self.nx:
                    break
            elif t_max_y <= t_max_z:
                t_cur = t_max_y
                t_max_y += t_delta_y
                iy += step_y
                if iy < 0 or iy >= self.ny:
                    break
            else:
                t_cur = t_max_z
                t_max_z += t_delta_z
                iz += step_z
                if iz < 0 or iz >= self.nz:
                    break
        return False


def expand_triangle_rings(all_tris, verts, seed_indices, rings):
    """Expand a set of triangle indices by topological spatial-vertex rings."""
    kept = set(seed_indices)
    if rings <= 0 or not kept:
        return kept
    pos_to_tris = collections.defaultdict(list)
    tri_pkeys = []
    for ti, tri in enumerate(all_tris):
        pkeys = tuple(tuple(round(x, 5) for x in verts[vi][:3]) for vi in tri[1:])
        tri_pkeys.append(pkeys)
        for pk in pkeys:
            pos_to_tris[pk].append(ti)
    frontier = set(kept)
    for _ in range(rings):
        nxt = set()
        for ti in frontier:
            for pk in tri_pkeys[ti]:
                for nb in pos_to_tris[pk]:
                    if nb not in kept:
                        kept.add(nb)
                        nxt.add(nb)
        frontier = nxt
        if not frontier:
            break
    return kept


def connected_components_by_pos(tris, verts):
    """Partition triangle indices into connected components sharing 3D positions."""
    pos_id = {}
    tri_pids = []
    adj = collections.defaultdict(list)
    for ti, tri in enumerate(tris):
        pids = []
        for vi in tri[1:]:
            pk = tuple(round(x, 5) for x in verts[vi][:3])
            pid = pos_id.get(pk)
            if pid is None:
                pid = len(pos_id)
                pos_id[pk] = pid
            pids.append(pid)
        tri_pids.append(pids)
        for pid in pids:
            adj[pid].append(ti)

    visited = [False] * len(tris)
    comps = []
    for start in range(len(tris)):
        if visited[start]:
            continue
        stack = [start]
        visited[start] = True
        comp = []
        while stack:
            ti = stack.pop()
            comp.append(ti)
            for pid in tri_pids[ti]:
                for nb in adj[pid]:
                    if not visited[nb]:
                        visited[nb] = True
                        stack.append(nb)
        comp.sort()
        comps.append(comp)
    return comps


def component_bbox_diag(comp_tris, tris, verts):
    """Euclidean bounding-box diagonal of a triangle component."""
    xs = []
    ys = []
    zs = []
    for ti in comp_tris:
        for vi in tris[ti][1:]:
            p = verts[vi]
            xs.append(p[0])
            ys.append(p[1])
            zs.append(p[2])
    return math.sqrt(
        (max(xs) - min(xs)) ** 2
        + (max(ys) - min(ys)) ** 2
        + (max(zs) - min(zs)) ** 2
    )


def cull_occluded_triangles(tris, verts, grid, dirs, mode, min_escape_ratio, rings, extra_keep_fn=None):
    """Remove triangles hidden behind occluder grid, keeping a topological margin."""
    visible = set()
    for ti, tri in enumerate(tris):
        p0 = verts[tri[1]][:3]
        p1 = verts[tri[2]][:3]
        p2 = verts[tri[3]][:3]
        c = ((p0[0] + p1[0] + p2[0]) / 3.0,
             (p0[1] + p1[1] + p2[1]) / 3.0,
             (p0[2] + p1[2] + p2[2]) / 3.0)
        if extra_keep_fn is not None and extra_keep_fn(c, tri):
            visible.add(ti)
            continue
        nx = verts[tri[1]][3] + verts[tri[2]][3] + verts[tri[3]][3]
        ny = verts[tri[1]][4] + verts[tri[2]][4] + verts[tri[3]][4]
        nz = verts[tri[1]][5] + verts[tri[2]][5] + verts[tri[3]][5]
        nrm = v_unit((nx, ny, nz))
        # Hemisphere rays tested: ~len(dirs)/2; early-exit once threshold is met.
        if mode == 'mouth':
            min_escapes = max(1, int(math.ceil(len(dirs) * 0.5 * min_escape_ratio)))
        else:
            min_escapes = max(1, int(math.ceil(len(dirs) * 0.5 * min_escape_ratio)))
        tested = 0
        escaped = 0
        for d in dirs:
            if mode == 'hemisphere':
                if v_dot(d, nrm) <= 0.05:
                    continue
                orig = (c[0] + d[0] * 0.0006, c[1] + d[1] * 0.0006, c[2] + d[2] * 0.0006)
            elif mode == 'mouth':
                if d[2] < 0.10:
                    continue
                orig = (c[0] + d[0] * 0.0005, c[1] + d[1] * 0.0005, c[2] + d[2] * 0.0005)
            else:
                orig = (c[0] + d[0] * 0.0006, c[1] + d[1] * 0.0006, c[2] + d[2] * 0.0006)
            tested += 1
            if not grid.ray_hits(orig, d, 0.55):
                escaped += 1
                if escaped >= min_escapes:
                    break
        if tested == 0 or escaped >= min_escapes:
            visible.add(ti)
    kept = expand_triangle_rings(tris, verts, visible, rings)
    return [tris[ti] for ti in sorted(kept)]


# ---------------------------------------------------------------------------
# Quadric math (symmetric 4x4 stored as 10 floats:
# [q00, q01, q02, q03, q11, q12, q13, q22, q23, q33]).

def plane_quadric(a, b, c, d, weight=1.0):
    return [
        a * a * weight, a * b * weight, a * c * weight, a * d * weight,
        b * b * weight, b * c * weight, b * d * weight,
        c * c * weight, c * d * weight,
        d * d * weight,
    ]


def q_add_inplace(dst, src):
    for i in range(10):
        dst[i] += src[i]


def q_sum(qa, qb):
    return [qa[i] + qb[i] for i in range(10)]


def q_eval(q, x, y, z):
    val = (
        q[0] * x * x + 2.0 * q[1] * x * y + 2.0 * q[2] * x * z + 2.0 * q[3] * x
        + q[4] * y * y + 2.0 * q[5] * y * z + 2.0 * q[6] * y
        + q[7] * z * z + 2.0 * q[8] * z
        + q[9]
    )
    return val if val > 0.0 else 0.0


def q_solve(q):
    """Solve upper-left 3x3 of quadric q for stationary point, or None."""
    a00, a01, a02, b0 = q[0], q[1], q[2], -q[3]
    a11, a12, b1 = q[4], q[5], -q[6]
    a22, b2 = q[7], -q[8]
    c00 = a11 * a22 - a12 * a12
    c01 = a02 * a12 - a01 * a22
    c02 = a01 * a12 - a02 * a11
    det = a00 * c00 + a01 * c01 + a02 * c02
    scale = max(abs(a00), abs(a11), abs(a22), 1e-12)
    if abs(det) < 1e-10 * (scale ** 3):
        return None
    c11 = a00 * a22 - a02 * a02
    c12 = a01 * a02 - a00 * a12
    c22 = a00 * a11 - a01 * a01
    inv = 1.0 / det
    x = (c00 * b0 + c01 * b1 + c02 * b2) * inv
    y = (c01 * b0 + c11 * b1 + c12 * b2) * inv
    z = (c02 * b0 + c12 * b1 + c22 * b2) * inv
    if not (math.isfinite(x) and math.isfinite(y) and math.isfinite(z)):
        return None
    return (x, y, z)


# ---------------------------------------------------------------------------
# Skinning evaluation helpers.

def skin_point_3x4(pos, weight_dict, mats):
    """Apply linear-blend skinning with 3x4 bone matrices."""
    px, py, pz = pos
    ox = oy = oz = 0.0
    for bi, w in weight_dict.items():
        m = mats[bi]
        ox += w * (m[0][0] * px + m[0][1] * py + m[0][2] * pz + m[0][3])
        oy += w * (m[1][0] * px + m[1][1] * py + m[1][2] * pz + m[1][3])
        oz += w * (m[2][0] * px + m[2][1] * py + m[2][2] * pz + m[2][3])
    return (ox, oy, oz)


def merge_weight_dicts(wa, wb, t):
    """Linearly blend two sparse bone weight dicts with (1-t)*wa + t*wb."""
    if t <= 0.0:
        return dict(wa)
    if t >= 1.0:
        return dict(wb)
    s0 = 1.0 - t
    s1 = t
    out = {}
    for b, w in wa.items():
        out[b] = out.get(b, 0.0) + s0 * w
    for b, w in wb.items():
        out[b] = out.get(b, 0.0) + s1 * w
    tot = sum(out.values())
    if tot > 0.0:
        inv = 1.0 / tot
        out = {b: w * inv for b, w in out.items() if w * inv > 1e-7}
    return out


def weight_diff_sq(wa, wb):
    """Squared L2 distance between two sparse bone weight dicts."""
    keys = set(wa.keys()) | set(wb.keys())
    acc = 0.0
    for b in keys:
        d = wa.get(b, 0.0) - wb.get(b, 0.0)
        acc += d * d
    return acc


def kinematic_diff_sq(pos, wa, wb, sample_mats):
    """Maximum squared 3D displacement between wa and wb across sampled walk keys."""
    if wa == wb or not sample_mats:
        return 0.0
    worst = 0.0
    for mats in sample_mats:
        pa = skin_point_3x4(pos, wa, mats)
        pb = skin_point_3x4(pos, wb, mats)
        dx = pa[0] - pb[0]
        dy = pa[1] - pb[1]
        dz = pa[2] - pb[2]
        d2 = dx * dx + dy * dy + dz * dz
        if d2 > worst:
            worst = d2
    return worst


# ---------------------------------------------------------------------------
# Topology-, seam-, normal-, and skinning-aware QEM mesh decimator.

def decimate_mesh_group(
    tris,
    verts,
    vert_weights,
    target_tris,
    sample_mats,
    profile,
    locked_pos_keys=None,
):
    """Decimate a set of triangles sharing one spatial graph to target_tris.

    Input:
      tris: list of (mat_idx, v0, v1, v2) indexing into verts
      verts: list of (x, y, z, nx, ny, nz, u, v)
      vert_weights: list of [(bone_idx, weight), ...] matching verts
      target_tris: desired triangle count
      sample_mats: sampled walk key matrices for kinematic joint preservation
      profile: dict of tuning weights and region protection rules
      locked_pos_keys: optional set of rounded 3D pos tuples that cannot move

    Returns:
      (out_verts, out_weights, out_tris) where out_tris uses local vertex indices.
    """
    if len(tris) <= target_tris:
        # Remap cleanly without decimation.
        used = {}
        ov = []
        ow = []
        ot = []
        for mat, a, b, c in tris:
            r = []
            for vi in (a, b, c):
                ni = used.get(vi)
                if ni is None:
                    ni = len(ov)
                    used[vi] = ni
                    ov.append(verts[vi])
                    ow.append(dict(vert_weights[vi]))
                r.append(ni)
            if r[0] != r[1] and r[1] != r[2] and r[2] != r[0]:
                ot.append((mat, r[0], r[1], r[2]))
        return ov, ow, ot

    if locked_pos_keys is None:
        locked_pos_keys = set()

    # 1. Build spatial vertices (pverts) and per-attribute vertices (averts).
    # Each pvert has a unique 3D position; multiple averts at one pvert represent
    # UV seams, hard normal creases, or shared cross-material seams.
    pos_to_pvid = {}
    p_pos = []
    p_weights = []
    p_averts = []  # pvid -> set of avid
    p_tris = []    # pvid -> set of tid
    p_locked = []
    p_mult = []

    a_pvid = []
    a_mat = []
    a_nrm = []
    a_uv = []
    a_key_map = {}

    t_mat = []
    t_pv = []
    t_av = []
    t_alive = []

    for mat, v0, v1, v2 in tris:
        pvs = []
        avs = []
        for vi in (v0, v1, v2):
            v = verts[vi]
            pk = (round(v[0], 5), round(v[1], 5), round(v[2], 5))
            pvid = pos_to_pvid.get(pk)
            if pvid is None:
                pvid = len(p_pos)
                pos_to_pvid[pk] = pvid
                p_pos.append((v[0], v[1], v[2]))
                p_weights.append(dict(vert_weights[vi]))
                p_averts.append(set())
                p_tris.append(set())
                p_locked.append(pk in locked_pos_keys)
                p_mult.append(1.0)
            akey = (
                pvid,
                mat,
                round(v[3], 4), round(v[4], 4), round(v[5], 4),
                round(v[6], 5), round(v[7], 5),
            )
            avid = a_key_map.get(akey)
            if avid is None:
                avid = len(a_pvid)
                a_key_map[akey] = avid
                a_pvid.append(pvid)
                a_mat.append(mat)
                a_nrm.append(v_unit((v[3], v[4], v[5])))
                a_uv.append((v[6], v[7]))
                p_averts[pvid].add(avid)
            pvs.append(pvid)
            avs.append(avid)
        if pvs[0] == pvs[1] or pvs[1] == pvs[2] or pvs[2] == pvs[0]:
            continue
        tid = len(t_mat)
        t_mat.append(mat)
        t_pv.append([pvs[0], pvs[1], pvs[2]])
        t_av.append([avs[0], avs[1], avs[2]])
        t_alive.append(True)
        for pv in pvs:
            p_tris[pv].add(tid)

    num_p = len(p_pos)
    alive_tris = sum(1 for x in t_alive if x)
    if alive_tris <= target_tris:
        return _extract_decimated(t_alive, t_mat, t_pv, t_av, p_pos, p_weights, a_nrm, a_uv)

    # 2. Classify edges (open boundary, material seam, UV seam, non-manifold),
    # detect hair tips and region protection multipliers, and initialize quadrics.
    p_quad = [[0.0] * 10 for _ in range(num_p)]
    p_mats = [set() for _ in range(num_p)]
    pe_tris = collections.defaultdict(list)
    ae_tris = collections.defaultdict(list)

    for tid in range(len(t_mat)):
        if not t_alive[tid]:
            continue
        mat = t_mat[tid]
        i0, i1, i2 = t_pv[tid]
        a0, a1, a2 = t_av[tid]
        p_mats[i0].add(mat)
        p_mats[i1].add(mat)
        p_mats[i2].add(mat)
        p0, p1, p2 = p_pos[i0], p_pos[i1], p_pos[i2]
        e1 = v_sub(p1, p0)
        e2 = v_sub(p2, p0)
        cr = v_cross(e1, e2)
        cr_len = v_norm(cr)
        if cr_len > 1e-12:
            fn = (cr[0] / cr_len, cr[1] / cr_len, cr[2] / cr_len)
            d = -(fn[0] * p0[0] + fn[1] * p0[1] + fn[2] * p0[2])
            # Slight area boost prevents tiny slivers from dominating while
            # keeping small high-curvature detail well represented.
            area = 0.5 * cr_len
            qw = 1.0 + area * 100.0
            q = plane_quadric(fn[0], fn[1], fn[2], d, qw)
            q_add_inplace(p_quad[i0], q)
            q_add_inplace(p_quad[i1], q)
            q_add_inplace(p_quad[i2], q)
        for u, v, au, av in ((i0, i1, a0, a1), (i1, i2, a1, a2), (i2, i0, a2, a0)):
            ek = (u, v) if u < v else (v, u)
            pe_tris[ek].append(tid)
            aek = (au, av) if au < av else (av, au)
            ae_tris[aek].append(tid)

    # Track per-pvert boundary/seam classification and add boundary/seam wall quadrics.
    p_boundary = [False] * num_p
    p_uv_seam = [False] * num_p
    boundary_neighbors = collections.defaultdict(list)
    wall_boundary = profile.get('wall_boundary', 80.0)
    wall_seam = profile.get('wall_seam', 40.0)
    wall_mat_seam = profile.get('wall_mat_seam', 200.0)

    for (u, v), tids in pe_tris.items():
        mats_on_edge = {t_mat[ti] for ti in tids}
        is_open = (len(tids) == 1)
        is_mat_seam = (len(mats_on_edge) > 1)
        # Detect UV/attribute seam when spatial edge has 2 tris but attribute edges differ.
        is_attr_seam = False
        if len(tids) == 2 and not is_mat_seam:
            t0, t1 = tids[0], tids[1]
            # Check if corners at u or v differ between t0 and t1.
            iu0 = t_pv[t0].index(u)
            iv0 = t_pv[t0].index(v)
            iu1 = t_pv[t1].index(u)
            iv1 = t_pv[t1].index(v)
            if t_av[t0][iu0] != t_av[t1][iu1] or t_av[t0][iv0] != t_av[t1][iv1]:
                is_attr_seam = True

        if is_open:
            p_boundary[u] = True
            p_boundary[v] = True
            boundary_neighbors[u].append(v)
            boundary_neighbors[v].append(u)
        if is_attr_seam:
            p_uv_seam[u] = True
            p_uv_seam[v] = True

        if is_open or is_mat_seam or is_attr_seam:
            pu, pv = p_pos[u], p_pos[v]
            ev = v_sub(pv, pu)
            elen = v_norm(ev)
            if elen > 1e-10:
                w_wall = wall_mat_seam if is_mat_seam else (wall_boundary if is_open else wall_seam)
                for ti in tids:
                    i0, i1, i2 = t_pv[ti]
                    fn = v_unit(v_cross(v_sub(p_pos[i1], p_pos[i0]), v_sub(p_pos[i2], p_pos[i0])))
                    wn = v_unit(v_cross(ev, fn))
                    wd = -(wn[0] * pu[0] + wn[1] * pu[1] + wn[2] * pu[2])
                    wq = plane_quadric(wn[0], wn[1], wn[2], wd, w_wall * elen)
                    q_add_inplace(p_quad[u], wq)
                    q_add_inplace(p_quad[v], wq)

    # Protect sharp open-boundary corners (silhouette tips and ribbon ends).
    corner_cos = math.cos(math.radians(140.0))
    for u, nbs in boundary_neighbors.items():
        if len(nbs) == 2:
            d0 = v_unit(v_sub(p_pos[nbs[0]], p_pos[u]))
            d1 = v_unit(v_sub(p_pos[nbs[1]], p_pos[u]))
            if v_dot(d0, d1) > corner_cos:
                p_mult[u] = max(p_mult[u], profile.get('corner_mult', 25.0))
        elif len(nbs) > 2:
            p_mult[u] = max(p_mult[u], profile.get('corner_mult', 25.0))

    # Apply profile-specific region importance multipliers (face nose/mouth,
    # hair crown & strand tips, shoe soles, shirt hem, bag metal plates).
    region_fn = profile.get('region_fn')
    if region_fn is not None:
        for u in range(num_p):
            mult, lock = region_fn(p_pos[u], p_mats[u])
            if mult > p_mult[u]:
                p_mult[u] = mult
            if lock:
                p_locked[u] = True

    if profile.get('protect_hair_tips'):
        _protect_hair_strand_tips(t_alive, t_pv, p_pos, p_mult, p_locked)

    # Lock vertices on 3-way material junctions (e.g. Metalli plates on bag strap).
    if profile.get('lock_3mat_junctions'):
        for u in range(num_p):
            if len(p_mats[u]) >= 3:
                p_locked[u] = True
            elif 14 in p_mats[u] and len(p_mats[u]) >= 2:
                p_locked[u] = True

    # 3. Precompute initial vertex normals (average of averts at each pvert) and
    # version counters for lazy priority-queue invalidation.
    p_alive = [len(p_tris[u]) > 0 for u in range(num_p)]
    p_ver = [0] * num_p

    w_normal = profile.get('w_normal', 1.0e-4)
    w_skin = profile.get('w_skin', 4.0)
    w_wdiff = profile.get('w_wdiff', 2.0e-4)
    w_uv = profile.get('w_uv', 2.0e-5)
    w_len4 = profile.get('w_len4', 0.0)
    cross_seam_mult = profile.get('cross_seam_mult', 1.0)
    flip_cos = profile.get('flip_cos', 0.30)
    max_nrm_dot = profile.get('min_nrm_dot', -1.0)
    allow_interior_opt = profile.get('allow_interior_opt', True)
    no_inward_opt = profile.get('no_inward_opt', False)

    def map_attributes_for_collapse(src_p, dst_p, shared_tids):
        """Return dict {src_avid: dst_avid} if src_p -> dst_p preserves seams, else None."""
        # Collect exact edge attribute pairs from triangles being deleted.
        mapping = {}
        for tid in shared_tids:
            pv = t_pv[tid]
            av = t_av[tid]
            isrc = pv.index(src_p)
            idst = pv.index(dst_p)
            sa = av[isrc]
            da = av[idst]
            prev = mapping.get(sa)
            if prev is not None and prev != da:
                return None
            mapping[sa] = da

        # Every attribute vertex of src_p used by surviving triangles must map cleanly.
        for tid in p_tris[src_p]:
            if tid in shared_tids or not t_alive[tid]:
                continue
            pv = t_pv[tid]
            av = t_av[tid]
            sa = av[pv.index(src_p)]
            if sa in mapping:
                continue
            # Fallback only when dst_p has a single avert of the exact same material
            # and src_p is not crossing a UV seam.
            mat = a_mat[sa]
            cands = [da for da in p_averts[dst_p] if a_mat[da] == mat]
            if len(cands) == 1:
                # Check UV proximity to avoid collapsing across a UV cut.
                su, sv = a_uv[sa]
                du, dv = a_uv[cands[0]]
                if abs(su - du) < 0.25 and abs(sv - dv) < 0.25:
                    mapping[sa] = cands[0]
                else:
                    return None
            else:
                return None
        return mapping

    def check_geometry_ok(u, v, new_pos, shared_tids, min_flip_cos):
        """Check that moving u and v to new_pos causes no foldovers or slivers."""
        for src in (u, v):
            for tid in p_tris[src]:
                if tid in shared_tids or not t_alive[tid]:
                    continue
                i0, i1, i2 = t_pv[tid]
                op0, op1, op2 = p_pos[i0], p_pos[i1], p_pos[i2]
                oc = v_cross(v_sub(op1, op0), v_sub(op2, op0))
                olen = v_norm(oc)
                np0 = new_pos if (i0 == u or i0 == v) else op0
                np1 = new_pos if (i1 == u or i1 == v) else op1
                np2 = new_pos if (i2 == u or i2 == v) else op2
                nc = v_cross(v_sub(np1, np0), v_sub(np2, np0))
                nlen = v_norm(nc)
                if nlen < 1e-12:
                    return False
                if olen > 1e-12:
                    cos_a = v_dot(oc, nc) / (olen * nlen)
                    if cos_a < min_flip_cos:
                        return False
                # Reject extreme sliver creation compared to original aspect.
                e0 = v_norm(v_sub(np1, np0))
                e1 = v_norm(v_sub(np2, np1))
                e2 = v_norm(v_sub(np0, np2))
                max_e = max(e0, e1, e2)
                if max_e > 1e-9:
                    aspect = nlen / (max_e * max_e)
                    if aspect < 0.015:
                        oe0 = v_norm(v_sub(op1, op0))
                        oe1 = v_norm(v_sub(op2, op1))
                        oe2 = v_norm(v_sub(op0, op2))
                        omax_e = max(oe0, oe1, oe2)
                        oaspect = olen / (omax_e * omax_e) if omax_e > 1e-9 else 0.0
                        if aspect < oaspect * 0.35:
                            return False
        return True

    def evaluate_edge(u, v):
        """Evaluate best valid collapse for spatial edge (u, v).

        Returns (cost, mode, pos, t_param) or None if collapse is disallowed.
        mode: 'u_to_v' (t=1), 'v_to_u' (t=0), or 'opt' (0 < t < 1, interior only).
        """
        if not p_alive[u] or not p_alive[v]:
            return None
        if p_locked[u] and p_locked[v]:
            return None

        # Collect shared triangles and link-condition check.
        shared_tids = p_tris[u] & p_tris[v]
        if not shared_tids:
            return None

        # Never delete the last remaining triangle of any locked vertex.
        opp_verts = set()
        for tid in shared_tids:
            for pv in t_pv[tid]:
                if pv != u and pv != v:
                    opp_verts.add(pv)
        for opp in opp_verts:
            if p_locked[opp] and len(p_tris[opp] - shared_tids) == 0:
                return None
        u_nbs = set()
        for tid in p_tris[u]:
            for pv in t_pv[tid]:
                if pv != u:
                    u_nbs.add(pv)
        v_nbs = set()
        for tid in p_tris[v]:
            for pv in t_pv[tid]:
                if pv != v:
                    v_nbs.add(pv)
        common = (u_nbs & v_nbs) - opp_verts
        if common:
            return None

        # Do not collapse a boundary-to-boundary interior bridge edge.
        if p_boundary[u] and p_boundary[v] and len(shared_tids) >= 2:
            return None

        # Material containment rules prevent cracking cross-material seams.
        can_u_to_v = (not p_locked[u]) and p_mats[u].issubset(p_mats[v])
        can_v_to_u = (not p_locked[v]) and p_mats[v].issubset(p_mats[u])
        if p_boundary[u] and not p_boundary[v]:
            can_u_to_v = False
        if p_boundary[v] and not p_boundary[u]:
            can_v_to_u = False
        if p_uv_seam[u] and not p_uv_seam[v]:
            can_u_to_v = False
        if p_uv_seam[v] and not p_uv_seam[u]:
            can_v_to_u = False

        if can_u_to_v:
            if len(p_averts[u]) == 1 and len(p_averts[v]) == 1:
                au0 = next(iter(p_averts[u]))
                av0 = next(iter(p_averts[v]))
                if a_mat[au0] != a_mat[av0]:
                    can_u_to_v = False
            elif map_attributes_for_collapse(u, v, shared_tids) is None:
                can_u_to_v = False
        if can_v_to_u:
            if len(p_averts[u]) == 1 and len(p_averts[v]) == 1:
                au0 = next(iter(p_averts[u]))
                av0 = next(iter(p_averts[v]))
                if a_mat[au0] != a_mat[av0]:
                    can_v_to_u = False
            elif map_attributes_for_collapse(v, u, shared_tids) is None:
                can_v_to_u = False

        if not can_u_to_v and not can_v_to_u:
            return None

        pu, pv = p_pos[u], p_pos[v]
        ev = v_sub(pv, pu)
        elen = v_norm(ev)
        elen2 = elen * elen

        # Check normal continuity on shared edges.
        nrm_pen = 0.0
        uv_pen = 0.0
        for tid in shared_tids:
            tpv = t_pv[tid]
            tav = t_av[tid]
            au = tav[tpv.index(u)]
            av = tav[tpv.index(v)]
            ndot = v_dot(a_nrm[au], a_nrm[av])
            if ndot < max_nrm_dot:
                return None
            diff_n = max(0.0, 1.0 - ndot)
            if diff_n > nrm_pen:
                nrm_pen = diff_n
            du = a_uv[au][0] - a_uv[av][0]
            dv = a_uv[au][1] - a_uv[av][1]
            uvd2 = du * du + dv * dv
            if uvd2 > uv_pen:
                uv_pen = uvd2

        # Skinning kinematic & weight divergence cost (preserves joints).
        mid = ((pu[0] + pv[0]) * 0.5, (pu[1] + pv[1]) * 0.5, (pu[2] + pv[2]) * 0.5)
        skin_pen = (
            w_skin * kinematic_diff_sq(mid, p_weights[u], p_weights[v], sample_mats)
            + w_wdiff * elen2 * weight_diff_sq(p_weights[u], p_weights[v])
        )
        # Quartic edge-length penalty discourages long chords on curved domes and straps.
        len_pen = w_len4 * elen2 * elen2
        attr_pen = w_normal * elen2 * nrm_pen + w_uv * uv_pen + skin_pen + len_pen

        # Discourage collapsing smooth ridge vertices into sharp side seams on tubular strands.
        seam_mult = cross_seam_mult if (p_uv_seam[u] != p_uv_seam[v]) else 1.0

        # Build candidate collapse targets.
        qsum = q_sum(p_quad[u], p_quad[v])
        cands = []
        if can_u_to_v:
            cands.append(('u_to_v', pv, 1.0, p_mult[u] * seam_mult))
        if can_v_to_u:
            cands.append(('v_to_u', pu, 0.0, p_mult[v] * seam_mult))

        # Smooth interior vertices (1 avert each, same single material, not boundary/seam/locked)
        # can also try QEM optimal placement and midpoint to preserve convex curvature.
        if (allow_interior_opt
                and can_u_to_v and can_v_to_u
                and not p_boundary[u] and not p_boundary[v]
                and not p_uv_seam[u] and not p_uv_seam[v]
                and len(p_averts[u]) == 1 and len(p_averts[v]) == 1):
            mult_both = max(p_mult[u], p_mult[v])
            au0 = next(iter(p_averts[u]))
            av0 = next(iter(p_averts[v]))
            navg = v_unit((
                a_nrm[au0][0] + a_nrm[av0][0],
                a_nrm[au0][1] + a_nrm[av0][1],
                a_nrm[au0][2] + a_nrm[av0][2],
            ))
            if not no_inward_opt:
                cands.append(('opt', mid, 0.5, mult_both))
            p_opt = q_solve(qsum)
            if p_opt is not None and elen2 > 1e-12:
                # Keep p_opt close to the edge so it cannot shoot off on near-planar patches.
                d_opt = v_norm(v_sub(p_opt, mid))
                if d_opt <= elen * 1.1:
                    if (not no_inward_opt) or v_dot(v_sub(p_opt, mid), navg) >= -1e-4:
                        t_proj = v_dot(v_sub(p_opt, pu), ev) / elen2
                        t_proj = max(0.05, min(0.95, t_proj))
                        cands.append(('opt', p_opt, t_proj, mult_both))

        best = None
        for mode, cand_pos, t_param, mult in cands:
            if not check_geometry_ok(u, v, cand_pos, shared_tids, flip_cos):
                continue
            qcost = q_eval(qsum, cand_pos[0], cand_pos[1], cand_pos[2])
            # Penalize shifting a high-importance vertex even when geometric plane error is small.
            total_cost = (qcost + attr_pen + 1e-11 * elen2) * mult
            if best is None or total_cost < best[0]:
                best = (total_cost, mode, cand_pos, t_param)
        return best

    # 4. Populate priority queue with all initial spatial edges.
    heap = []
    for u, v in sorted(pe_tris.keys()):
        res = evaluate_edge(u, v)
        if res is not None:
            cost, mode, pos, t_param = res
            heapq.heappush(heap, (cost, u, v, p_ver[u], p_ver[v], mode, pos, t_param))

    # 5. Iteratively contract lowest-cost valid edges until target_tris is reached.
    while alive_tris > target_tris and heap:
        cost, u, v, vu, vv, mode, new_pos, t_param = heapq.heappop(heap)
        if not p_alive[u] or not p_alive[v]:
            continue
        if p_ver[u] != vu or p_ver[v] != vv:
            continue

        # Re-check link condition and geometry against current neighborhood.
        shared_tids = p_tris[u] & p_tris[v]
        if not shared_tids:
            continue
        opp_verts = set()
        for tid in shared_tids:
            for pv in t_pv[tid]:
                if pv != u and pv != v:
                    opp_verts.add(pv)
        if any(p_locked[opp] and len(p_tris[opp] - shared_tids) == 0 for opp in opp_verts):
            continue
        u_nbs = {pv for tid in p_tris[u] for pv in t_pv[tid] if pv != u}
        v_nbs = {pv for tid in p_tris[v] for pv in t_pv[tid] if pv != v}
        if (u_nbs & v_nbs) - opp_verts:
            continue
        if p_boundary[u] and p_boundary[v] and len(shared_tids) >= 2:
            continue
        if not check_geometry_ok(u, v, new_pos, shared_tids, flip_cos):
            continue

        # Perform the collapse (merge src into dst).
        if mode == 'u_to_v':
            src, dst = u, v
            amap = map_attributes_for_collapse(src, dst, shared_tids)
            if amap is None:
                continue
            # Keep dst position, attributes, and weights intact.
        elif mode == 'v_to_u':
            src, dst = v, u
            amap = map_attributes_for_collapse(src, dst, shared_tids)
            if amap is None:
                continue
        else:
            # Interior optimal placement: merge v into u, update u's single avert & weights.
            src, dst = v, u
            if len(p_averts[u]) != 1 or len(p_averts[v]) != 1:
                continue
            au = next(iter(p_averts[u]))
            av = next(iter(p_averts[v]))
            amap = {av: au}
            p_pos[dst] = new_pos
            nu = a_nrm[au]
            nv = a_nrm[av]
            s0 = 1.0 - t_param
            s1 = t_param
            a_nrm[au] = v_unit((s0 * nu[0] + s1 * nv[0],
                                s0 * nu[1] + s1 * nv[1],
                                s0 * nu[2] + s1 * nv[2]))
            a_uv[au] = (s0 * a_uv[au][0] + s1 * a_uv[av][0],
                        s0 * a_uv[au][1] + s1 * a_uv[av][1])
            p_weights[dst] = merge_weight_dicts(p_weights[u], p_weights[v], t_param)

        # Delete triangles shared by (src, dst).
        for tid in list(shared_tids):
            if t_alive[tid]:
                t_alive[tid] = False
                alive_tris -= 1
                for pv in t_pv[tid]:
                    p_tris[pv].discard(tid)

        # Redirect surviving triangles from src to dst.
        for tid in list(p_tris[src]):
            if not t_alive[tid]:
                continue
            pv = t_pv[tid]
            av = t_av[tid]
            for k in range(3):
                if pv[k] == src:
                    pv[k] = dst
                    av[k] = amap[av[k]]
            if pv[0] == pv[1] or pv[1] == pv[2] or pv[2] == pv[0]:
                t_alive[tid] = False
                alive_tris -= 1
                for qv in pv:
                    p_tris[qv].discard(tid)
            else:
                p_tris[dst].add(tid)

        # Update quadrics, flags, and liveness.
        q_add_inplace(p_quad[dst], p_quad[src])
        p_mats[dst].update(p_mats[src])
        p_boundary[dst] = p_boundary[dst] or p_boundary[src]
        p_uv_seam[dst] = p_uv_seam[dst] or p_uv_seam[src]
        p_locked[dst] = p_locked[dst] or p_locked[src]
        if p_mult[src] > p_mult[dst]:
            p_mult[dst] = p_mult[src]
        p_tris[src].clear()
        p_alive[src] = False
        p_ver[src] += 1
        p_ver[dst] += 1
        if not p_tris[dst]:
            p_alive[dst] = False
            continue

        # Re-evaluate all 1-ring edges incident to dst (neighbors' own positions and
        # quadrics did not change; link & foldover checks run again on pop).
        ring1 = set()
        for tid in p_tris[dst]:
            for pv in t_pv[tid]:
                if pv != dst and p_alive[pv]:
                    ring1.add(pv)

        for nb in sorted(ring1):
            eu, ev = (dst, nb) if dst < nb else (nb, dst)
            res = evaluate_edge(eu, ev)
            if res is not None:
                ecost, emode, epos, et = res
                heapq.heappush(heap, (ecost, eu, ev, p_ver[eu], p_ver[ev], emode, epos, et))

    return _extract_decimated(t_alive, t_mat, t_pv, t_av, p_pos, p_weights, a_nrm, a_uv)


def _protect_hair_strand_tips(t_alive, t_pv, p_pos, p_mult, p_locked):
    """Detect connected hair strands and protect their tips so strands keep length."""
    adj = collections.defaultdict(set)
    for tid, alive in enumerate(t_alive):
        if not alive:
            continue
        a, b, c = t_pv[tid]
        adj[a].update((b, c))
        adj[b].update((a, c))
        adj[c].update((a, b))

    head_center = (0.0, 1.49, -0.02)
    visited = set()
    for start in sorted(adj.keys()):
        if start in visited:
            continue
        comp = []
        stack = [start]
        visited.add(start)
        while stack:
            u = stack.pop()
            comp.append(u)
            for nb in adj[u]:
                if nb not in visited:
                    visited.add(nb)
                    stack.append(nb)
        if len(comp) < 4:
            continue
        # Lowest-Y vertex (hanging strand tip) and furthest vertex from head center.
        lowest = min(comp, key=lambda u: (p_pos[u][1], u))
        furthest = max(
            comp,
            key=lambda u: (
                (p_pos[u][0] - head_center[0]) ** 2
                + (p_pos[u][1] - head_center[1]) ** 2
                + (p_pos[u][2] - head_center[2]) ** 2,
                -u,
            ),
        )
        for tip in (lowest, furthest):
            p_mult[tip] = max(p_mult[tip], 150.0)
            p_locked[tip] = True


def _extract_decimated(t_alive, t_mat, t_pv, t_av, p_pos, p_weights, a_nrm, a_uv):
    """Collect surviving vertices, weights and triangles from decimator state."""
    out_v = []
    out_w = []
    out_t = []
    v_map = {}
    for tid, alive in enumerate(t_alive):
        if not alive:
            continue
        mat = t_mat[tid]
        pvs = t_pv[tid]
        avs = t_av[tid]
        tri_idx = []
        for pv, av in zip(pvs, avs):
            key = (pv, av)
            vi = v_map.get(key)
            if vi is None:
                vi = len(out_v)
                v_map[key] = vi
                px, py, pz = p_pos[pv]
                nx, ny, nz = a_nrm[av]
                uu, vv = a_uv[av]
                out_v.append((px, py, pz, nx, ny, nz, uu, vv))
                out_w.append(dict(p_weights[pv]))
            tri_idx.append(vi)
        if tri_idx[0] != tri_idx[1] and tri_idx[1] != tri_idx[2] and tri_idx[2] != tri_idx[0]:
            out_t.append((mat, tri_idx[0], tri_idx[1], tri_idx[2]))
    return out_v, out_w, out_t


# ---------------------------------------------------------------------------
# Optimal 2-bone weight reduction and fixed-point quantization.

def best_2bone_weights(pos, weight_dict, sample_mats, max_bones):
    """Compress sparse bone weights to at most max_bones minimizing pose error.

    For >2 influences, tests every bone pair (bi, bj) and solves the closed-form
    1D least-squares blend t*P(bi) + (1-t)*P(bj) across sampled animation keys.
    """
    items = [(b, w) for b, w in weight_dict.items() if w > 0.0]
    if not items:
        raise ValueError('vertex has no positive bone weights')
    items.sort(key=lambda pair: (-pair[1], pair[0]))
    if len(items) <= max_bones or max_bones != 2 or not sample_mats:
        chosen = items[:max_bones]
        tot = sum(w for _, w in chosen)
        return [(b, w / tot) for b, w in chosen]

    # Limit candidate pool to top 4 bones for determinism and speed.
    pool = items[:4]
    w_map = dict(pool)
    b_ids = [b for b, _ in pool]
    full_tot = sum(w for _, w in items)
    norm_full = {b: w / full_tot for b, w in items}

    targets = [skin_point_3x4(pos, norm_full, mats) for mats in sample_mats]
    b_pos = {}
    px, py, pz = pos
    for b in b_ids:
        pts = []
        for mats in sample_mats:
            m = mats[b]
            pts.append((
                m[0][0] * px + m[0][1] * py + m[0][2] * pz + m[0][3],
                m[1][0] * px + m[1][1] * py + m[1][2] * pz + m[1][3],
                m[2][0] * px + m[2][1] * py + m[2][2] * pz + m[2][3],
            ))
        b_pos[b] = pts

    best_score = 1e30
    best_res = None
    for i in range(len(b_ids)):
        for j in range(i + 1, len(b_ids)):
            bi, bj = b_ids[i], b_ids[j]
            pi_list = b_pos[bi]
            pj_list = b_pos[bj]
            num = 0.0
            den = 0.0
            for k in range(len(sample_mats)):
                dx = pi_list[k][0] - pj_list[k][0]
                dy = pi_list[k][1] - pj_list[k][1]
                dz = pi_list[k][2] - pj_list[k][2]
                rx = targets[k][0] - pj_list[k][0]
                ry = targets[k][1] - pj_list[k][1]
                rz = targets[k][2] - pj_list[k][2]
                num += dx * rx + dy * ry + dz * rz
                den += dx * dx + dy * dy + dz * dz
            if den < 1e-12:
                wi, wj = w_map[bi], w_map[bj]
                t = wi / (wi + wj) if (wi + wj) > 0.0 else 0.5
            else:
                t = max(0.0, min(1.0, num / den))
            err = 0.0
            for k in range(len(sample_mats)):
                qx = t * pi_list[k][0] + (1.0 - t) * pj_list[k][0] - targets[k][0]
                qy = t * pi_list[k][1] + (1.0 - t) * pj_list[k][1] - targets[k][1]
                qz = t * pi_list[k][2] + (1.0 - t) * pj_list[k][2] - targets[k][2]
                err += qx * qx + qy * qy + qz * qz
            # Deterministic tiebreaker favoring larger original weight sum.
            score = err + 1e-10 * (1.0 - (w_map[bi] + w_map[bj]))
            if score < best_score:
                best_score = score
                if t >= 0.999999:
                    best_res = [(bi, 1.0)]
                elif t <= 0.000001:
                    best_res = [(bj, 1.0)]
                else:
                    best_res = [(bi, t), (bj, 1.0 - t)]
    return best_res


def quantize_weights(pairs):
    """Quantize [(bone_idx, weight), ...] to %.6f units summing to 1.000000."""
    pairs = [(b, w) for b, w in pairs if w > 0.0]
    pairs.sort(key=lambda pair: (-pair[1], pair[0]))
    total = sum(w for _, w in pairs)
    scaled = [(b, (w / total) * 1_000_000.0) for b, w in pairs]
    units = [int(math.floor(val)) for _, val in scaled]
    rem = 1_000_000 - sum(units)
    fracs = sorted(
        range(len(scaled)),
        key=lambda idx: (-(scaled[idx][1] - units[idx]), scaled[idx][0]),
    )
    for idx in fracs[:rem]:
        units[idx] += 1
    out = []
    for (b, _), u in zip(scaled, units):
        if u > 0:
            out.append((b, u / 1_000_000.0, f'{u / 1_000_000.0:.6f}'))
    out.sort(key=lambda item: (-item[1], item[0]))
    return out


# ---------------------------------------------------------------------------
# Region protection profiles for QS-40 materials.

def target_for_material(mat_name):
    for key, count in MATERIAL_TARGETS:
        if key in mat_name:
            return count
    return None


def profile_for_material(mat_name):
    """Return QEM profile tuned for a specific material class."""
    if 'Face_00_SKIN' in mat_name:
        def face_region(pos, _mats):
            x, y, z = pos
            # Strongest protection on nose bridge, tip, nostrils, philtrum, lips, chin
            # so per-vertex Lambert shading matches the original without faceting.
            if z > 0.042 and abs(x) < 0.042 and 1.370 <= y <= 1.448:
                return 45.0, False
            # Secondary protection around eye sockets, eyebrows, and front cheeks.
            if z > 0.025 and abs(x) < 0.065 and 1.380 <= y <= 1.498:
                return 10.0, False
            return 1.0, False
        return {
            'w_normal': 8.0e-4,
            'w_skin': 2.0,
            'w_wdiff': 2.0e-4,
            'w_uv': 3.0e-5,
            'wall_boundary': 120.0,
            'wall_seam': 60.0,
            'flip_cos': 0.65,
            'min_nrm_dot': 0.85,
            'corner_mult': 30.0,
            'region_fn': face_region,
            'allow_interior_opt': True,
        }

    if 'HairBack' in mat_name or 'Hair_00_HAIR' in mat_name:
        def hair_region(pos, _mats):
            x, y, z = pos
            # Strongly protect the curved top-of-head crown silhouette and keep
            # back-of-head curvature tight above HairBack plus ponytail volume.
            if y > 1.545:
                return 14.0, False
            if y > 1.505:
                return 6.0, False
            if x > 0.08 and z < -0.04:
                return 3.0, False
            if z < -0.03:
                return 4.0, False
            return 1.0, False
        is_strands = ('Hair_00_HAIR' in mat_name)
        return {
            'w_normal': 1.5e-3,
            'w_skin': 4.0,
            'w_wdiff': 3.0e-4,
            'w_uv': 3.0e-5,
            'w_len4': 8.0 if is_strands else 2.0,
            'cross_seam_mult': 8.0 if is_strands else 1.0,
            'wall_boundary': 140.0,
            'wall_seam': 60.0,
            'flip_cos': 0.50,
            'min_nrm_dot': 0.55,
            'corner_mult': 50.0,
            'region_fn': hair_region,
            'protect_hair_tips': is_strands,
            'allow_interior_opt': True,
            'no_inward_opt': is_strands,
        }

    if 'Shoes' in mat_name:
        def shoe_region(pos, _mats):
            # Keep sole contact vertices fixed so walk ground contact stays exact.
            if pos[1] < 0.012:
                return 200.0, True
            return 1.0, False
        return {
            'w_normal': 2.0e-4,
            'w_skin': 6.0,
            'w_wdiff': 4.0e-4,
            'w_uv': 3.0e-5,
            'wall_boundary': 100.0,
            'wall_seam': 50.0,
            'flip_cos': 0.35,
            'region_fn': shoe_region,
            'allow_interior_opt': True,
        }

    if 'Tops' in mat_name:
        def tops_region(pos, _mats):
            # Preserve the hem edge so pants do not poke through during walking,
            # and keep back smoothness where the bag strap crosses.
            if pos[1] < 0.860:
                return 8.0, False
            if pos[2] < -0.04 and 0.90 <= pos[1] <= 1.25:
                return 3.0, False
            return 1.0, False
        return {
            'w_normal': 2.0e-4,
            'w_skin': 8.0,
            'w_wdiff': 5.0e-4,
            'w_uv': 4.0e-5,
            'wall_boundary': 150.0,
            'wall_seam': 60.0,
            'flip_cos': 0.40,
            'region_fn': tops_region,
            'allow_interior_opt': True,
        }

    if 'Bottoms' in mat_name:
        def bottoms_region(pos, _mats):
            # Preserve knee region and cuffs.
            if 0.40 <= pos[1] <= 0.56:
                return 4.0, False
            return 1.0, False
        return {
            'w_normal': 2.0e-4,
            'w_skin': 8.0,
            'w_wdiff': 5.0e-4,
            'w_uv': 3.0e-5,
            'wall_boundary': 120.0,
            'wall_seam': 50.0,
            'flip_cos': 0.40,
            'region_fn': bottoms_region,
            'allow_interior_opt': True,
        }

    if 'Body_00_SKIN' in mat_name:
        def body_region(pos, _mats):
            # Protect hands/fingers and elbow joints.
            if abs(pos[0]) > 0.52:
                return 3.5, False
            if 0.30 <= abs(pos[0]) <= 0.44:
                return 2.5, False
            return 1.0, False
        return {
            'w_normal': 2.0e-4,
            'w_skin': 8.0,
            'w_wdiff': 5.0e-4,
            'w_uv': 3.0e-5,
            'wall_boundary': 100.0,
            'wall_seam': 50.0,
            'flip_cos': 0.35,
            'region_fn': body_region,
            'allow_interior_opt': True,
        }

    if any(k in mat_name for k in ('Eye', 'Brow', 'Eyeline', 'Mouth')):
        return {
            'w_normal': 3.0e-4,
            'w_skin': 2.0,
            'w_wdiff': 2.0e-4,
            'w_uv': 8.0e-5,
            'wall_boundary': 180.0,
            'wall_seam': 80.0,
            'flip_cos': 0.45,
            'corner_mult': 50.0,
            'allow_interior_opt': True,
        }

    if 'bag_rings' == mat_name:
        return {
            'w_normal': 2.0e-4,
            'w_skin': 4.0,
            'w_wdiff': 3.0e-4,
            'w_uv': 0.0,
            'wall_boundary': 80.0,
            'wall_seam': 40.0,
            'flip_cos': 0.25,
            'allow_interior_opt': True,
        }

    # Unified stitched bag body + shoulder strap + metal plates profile.
    def bag_region(pos, mats):
        # Keep the back-of-strap and front solid plates fixed, and keep extra
        # ring density over the curved shoulder/chest/back arc of the strap so
        # straight chords never dip into Tops or bow out during walking.
        if 14 in mats and len(mats) >= 2:
            return 500.0, True
        if pos[1] > 1.24:
            return 30.0, False
        if pos[2] < -0.07 and 1.02 <= pos[1] <= 1.11:
            return 25.0, False
        if pos[1] > 1.00:
            return 10.0, False
        return 1.0, False

    return {
        'w_normal': 1.5e-3,
        'w_skin': 20.0,
        'w_wdiff': 2.0e-3,
        'w_uv': 1.0e-5,
        'w_len4': 10.0,
        'wall_boundary': 160.0,
        'wall_seam': 80.0,
        'wall_mat_seam': 250.0,
        'flip_cos': 0.40,
        'min_nrm_dot': 0.10,
        'corner_mult': 60.0,
        'region_fn': bag_region,
        'lock_3mat_junctions': True,
        'allow_interior_opt': True,
        'no_inward_opt': True,
    }


# ---------------------------------------------------------------------------
# Main reduction pipeline.

def collect_occluder_tris(meshes, materials, name_substrings):
    """Collect 3D triangle coordinate tuples for all materials matching substrings."""
    mat_ids = {
        m['index'] for m in materials
        if any(sub in m['name'] for sub in name_substrings)
    }
    out = []
    for mesh in meshes:
        verts = mesh['vertices']
        for mat, a, b, c in mesh['triangles']:
            if mat in mat_ids:
                out.append((verts[a][:3], verts[b][:3], verts[c][:3]))
    return out


def weld_mesh_output(verts, weight_dicts, tris, sample_mats, max_bones):
    """Format vertices at fixed precision, weld identical lines, and sort tris by material."""
    v_lines = []
    v_weights = []
    v_index = {}
    remapped = []

    for mat, a, b, c in tris:
        tri_idx = []
        for vi in (a, b, c):
            v = verts[vi]
            nrm = v_unit((v[3], v[4], v[5]))
            line = (
                f'v {fixed(v[0], 6)} {fixed(v[1], 6)} {fixed(v[2], 6)} '
                f'{fixed(nrm[0], 5)} {fixed(nrm[1], 5)} {fixed(nrm[2], 5)} '
                f'{fixed(v[6], 6)} {fixed(v[7], 6)}'
            )
            idx = v_index.get(line)
            if idx is None:
                idx = len(v_lines)
                v_index[line] = idx
                v_lines.append(line)
                raw_w = best_2bone_weights((v[0], v[1], v[2]), weight_dicts[vi], sample_mats, max_bones)
                v_weights.append(quantize_weights(raw_w))
            tri_idx.append(idx)
        if tri_idx[0] != tri_idx[1] and tri_idx[1] != tri_idx[2] and tri_idx[2] != tri_idx[0]:
            remapped.append((mat, tri_idx[0], tri_idx[1], tri_idx[2]))

    # Sort triangles by ascending material index, preserving deterministic order within each.
    remapped.sort(key=lambda t: t[0])
    t_lines = [f't {m} {a} {b} {c}' for m, a, b, c in remapped]
    return v_lines, v_weights, t_lines, remapped


def reduce_model(src_dir, dst_dir, max_texture_side, max_bones, date_str, cmd_line):
    """Execute the full deterministic reduction pipeline from src_dir to dst_dir."""
    src_model_path = src_dir / 'model.txt'
    src_rig_path = src_dir / 'rig.txt'
    src_model_bytes = src_model_path.read_bytes()
    src_rig_bytes = src_rig_path.read_bytes()

    textures, materials, meshes = read_model(src_model_path)
    bones, rig_weights, clips = read_rig(src_rig_path)

    total_src_verts = sum(len(m['vertices']) for m in meshes)
    if len(rig_weights) != total_src_verts:
        raise ValueError(f'rig weights ({len(rig_weights)}) != model vertices ({total_src_verts})')

    # Slice rig weights per mesh.
    mesh_weights = []
    offset = 0
    for mesh in meshes:
        n = len(mesh['vertices'])
        mesh_weights.append(rig_weights[offset:offset + n])
        offset += n

    # Pick 12 evenly spaced keys for 2-bone fitting and 4 gait-extreme keys for QEM speed.
    sample_mats = []
    qem_mats = []
    if clips and clips[0]['keys']:
        keys = clips[0]['keys']
        step = max(1, len(keys) // 12)
        sample_mats = [keys[k] for k in range(0, len(keys), step)]
        qem_step = max(1, len(keys) // 4)
        qem_mats = [keys[k] for k in range(0, len(keys), qem_step)]

    # Build deterministic ray directions and occluder spatial grids.
    dirs = fibonacci_sphere(64)
    body_occ_grid = TriGrid(
        collect_occluder_tris(meshes, materials, ('Tops', 'Bottoms', 'Shoes', 'Face_00_SKIN', 'HairBack')),
        cell_size=0.025,
    )
    mouth_occ_grid = TriGrid(
        collect_occluder_tris(meshes, materials, ('Face_00_SKIN', 'Body_00_SKIN', 'HairBack')),
        cell_size=0.015,
    )
    scalp_occ_grid = TriGrid(
        collect_occluder_tris(meshes, materials, ('HairBack', 'Hair_00_HAIR')),
        cell_size=0.015,
    )
    hair_inner_occ_grid = TriGrid(
        collect_occluder_tris(meshes, materials, ('HairBack', 'Face_00_SKIN', 'Hair_00_HAIR')),
        cell_size=0.015,
    )

    # Lock the six global bounding-box extreme positions so camera auto-framing
    # matches the full model exactly.
    global_locked_pkeys = set()
    for axis in range(3):
        mn_v = min((v[axis], v[:3]) for m in meshes for v in m['vertices'])[1]
        mx_v = max((v[axis], v[:3]) for m in meshes for v in m['vertices'])[1]
        global_locked_pkeys.add((round(mn_v[0], 5), round(mn_v[1], 5), round(mn_v[2], 5)))
        global_locked_pkeys.add((round(mx_v[0], 5), round(mx_v[1], 5), round(mx_v[2], 5)))

    # Identify cross-material shared spatial vertices on Face (lips & eye sockets)
    # so independent material decimation keeps them seamlessly stitched.
    face_locked_pkeys = set(global_locked_pkeys)
    for mesh in meshes:
        if mesh['name'] == 'Face':
            pos_mats = collections.defaultdict(set)
            for mat, a, b, c in mesh['triangles']:
                for vi in (a, b, c):
                    v = mesh['vertices'][vi]
                    pos_mats[(round(v[0], 5), round(v[1], 5), round(v[2], 5))].add(mat)
            for pk, ms in pos_mats.items():
                if len(ms) > 1:
                    face_locked_pkeys.add(pk)

    dst_dir.mkdir(parents=True, exist_ok=True)
    out_textures, prov_textures = downscale_textures(src_dir, dst_dir, textures, max_texture_side)

    # Process each mesh, preserving the exact 4 original meshes and 16 material indices.
    final_meshes = []
    summary_rows = []
    for mi, mesh in enumerate(meshes):
        verts = mesh['vertices']
        weights = mesh_weights[mi]
        mesh_out_v = []
        mesh_out_w = []
        mesh_out_t = []

        if mesh['name'] == 'laukku_Tekstuuri_0':
            # Phase 1 on bag: remove tiny embossed logo letters (Tekstuuri small comps)
            # and microscopic zipper-pull details (Metalli small comps), while preserving
            # the 2-triangle stitched back-strap and front plates. Split floating metal
            # rings from the stitched bag+strap so ring decimation never starves the strap.
            stitched_tris = []
            ring_tris = []
            mat_counts_before = collections.Counter(t[0] for t in mesh['triangles'])
            pos_mats_bag = collections.defaultdict(set)
            for mat, a, b, c in mesh['triangles']:
                for vi in (a, b, c):
                    v = verts[vi]
                    pos_mats_bag[(round(v[0], 5), round(v[1], 5), round(v[2], 5))].add(mat)

            for mat_idx in sorted(mat_counts_before.keys()):
                mat_name = materials[mat_idx]['name']
                mtris = [t for t in mesh['triangles'] if t[0] == mat_idx]
                comps = connected_components_by_pos(mtris, verts)
                for comp in comps:
                    diag = component_bbox_diag(comp, mtris, verts)
                    stitched = False
                    for ti in comp:
                        for vi in mtris[ti][1:]:
                            v = verts[vi]
                            if len(pos_mats_bag[(round(v[0], 5), round(v[1], 5), round(v[2], 5))]) > 1:
                                stitched = True
                                break
                        if stitched:
                            break
                    if 'Tekstuuri' in mat_name and not stitched and diag < 0.025:
                        continue
                    if 'Metalli' in mat_name and not stitched and diag < 0.020:
                        continue
                    if 'Metalli' in mat_name and not stitched:
                        for ti in comp:
                            ring_tris.append(mtris[ti])
                    else:
                        for ti in comp:
                            stitched_tris.append(mtris[ti])

            # Phase 2 on bag: decimate stitched body+strap+plates together, rings separately.
            ov1, ow1, ot1 = decimate_mesh_group(
                stitched_tris,
                verts,
                weights,
                BAG_STITCHED_TARGET,
                qem_mats,
                profile_for_material('laukku'),
                locked_pos_keys=global_locked_pkeys,
            )
            ov2, ow2, ot2 = decimate_mesh_group(
                ring_tris,
                verts,
                weights,
                BAG_RINGS_TARGET,
                qem_mats,
                profile_for_material('bag_rings'),
            )
            v_base = len(ov1)
            mesh_out_v = ov1 + ov2
            mesh_out_w = ow1 + ow2
            mesh_out_t = ot1 + [(m, a + v_base, b + v_base, c + v_base) for m, a, b, c in ot2]
            after_counts = collections.Counter(t[0] for t in mesh_out_t)
            kept_counts = collections.Counter(t[0] for t in stitched_tris + ring_tris)
            for mat_idx in sorted(mat_counts_before.keys()):
                summary_rows.append((
                    materials[mat_idx]['name'],
                    mat_counts_before[mat_idx],
                    kept_counts[mat_idx],
                    after_counts[mat_idx],
                ))
        else:
            # Decimate each material within the mesh (preserving lip/eye shared seams on Face).
            by_mat = collections.defaultdict(list)
            for t in mesh['triangles']:
                by_mat[t[0]].append(t)

            for mat_idx in sorted(by_mat.keys()):
                mat_name = materials[mat_idx]['name']
                mtris = by_mat[mat_idx]
                n0 = len(mtris)
                kept = mtris

                # Phase 1: Invisible geometry removal.
                if 'Body_00_SKIN' in mat_name:
                    # Drop isolated stray single-triangle fragments inside the torso first.
                    comps = connected_components_by_pos(mtris, verts)
                    filtered = []
                    for comp in comps:
                        if len(comp) <= 2:
                            continue
                        for ti in comp:
                            filtered.append(mtris[ti])
                    kept = cull_occluded_triangles(
                        filtered,
                        verts,
                        body_occ_grid,
                        dirs,
                        mode='hemisphere',
                        min_escape_ratio=0.04,
                        rings=2,
                    )
                elif 'FaceMouth' in mat_name:
                    kept = cull_occluded_triangles(
                        mtris,
                        verts,
                        mouth_occ_grid,
                        dirs,
                        mode='mouth',
                        min_escape_ratio=0.04,
                        rings=1,
                    )
                elif 'Face_00_SKIN' in mat_name:
                    # Only test back-of-head scalp strictly behind ears and high under hair;
                    # keep the entire front face, jaw, cheeks, ears and neck untouched by culling.
                    kept = cull_occluded_triangles(
                        mtris,
                        verts,
                        scalp_occ_grid,
                        dirs,
                        mode='hemisphere',
                        min_escape_ratio=0.02,
                        rings=2,
                        extra_keep_fn=lambda c, _t: (c[2] > -0.015 or c[1] < 1.445),
                    )
                elif 'Hair_00_HAIR' in mat_name:
                    # Drop degenerate 2-triangle fragments buried inside the ponytail knot
                    # and cull inner-layer hair faces pressed invisibly against the skull
                    # (Hair_00_HAIR is rendered double-sided; outer layer and loose ponytail
                    # / hanging strands are preserved unconditionally).
                    comps = connected_components_by_pos(mtris, verts)
                    filtered = []
                    for comp in comps:
                        if len(comp) <= 2:
                            continue
                        for ti in comp:
                            filtered.append(mtris[ti])
                    hc = (0.0, 1.49, -0.02)

                    def keep_visible_hair(c, tri):
                        v0, v1, v2 = verts[tri[1]], verts[tri[2]], verts[tri[3]]
                        nx = v0[3] + v1[3] + v2[3]
                        ny = v0[4] + v1[4] + v2[4]
                        nz = v0[5] + v1[5] + v2[5]
                        rx, ry, rz = c[0] - hc[0], c[1] - hc[1], c[2] - hc[2]
                        if nx * rx + ny * ry + nz * rz >= 0.0:
                            return True
                        if rx * rx + ry * ry + rz * rz > 0.145 * 0.145 or c[1] < 1.38:
                            return True
                        return False

                    kept = cull_occluded_triangles(
                        filtered,
                        verts,
                        hair_inner_occ_grid,
                        dirs,
                        mode='hemisphere',
                        min_escape_ratio=0.08,
                        rings=0,
                        extra_keep_fn=keep_visible_hair,
                    )

                n1 = len(kept)
                target = target_for_material(mat_name)
                if target is None:
                    target = n1
                profile = profile_for_material(mat_name)
                locked = face_locked_pkeys if mesh['name'] == 'Face' else global_locked_pkeys

                ov, ow, ot = decimate_mesh_group(
                    kept,
                    verts,
                    weights,
                    target,
                    qem_mats,
                    profile,
                    locked_pos_keys=locked,
                )

                v_base = len(mesh_out_v)
                mesh_out_v.extend(ov)
                mesh_out_w.extend(ow)
                for m, a, b, c in ot:
                    mesh_out_t.append((m, a + v_base, b + v_base, c + v_base))
                summary_rows.append((mat_name, n0, n1, len(ot)))

        v_lines, v_weights, t_lines, remapped_tris = weld_mesh_output(
            mesh_out_v,
            mesh_out_w,
            mesh_out_t,
            sample_mats,
            max_bones,
        )
        final_meshes.append({
            'name': mesh['name'],
            'v_lines': v_lines,
            'v_weights': v_weights,
            't_lines': t_lines,
            'tris': remapped_tris,
        })

    # Compute exact bounding box over written vertex positions.
    min_pt = [1e30, 1e30, 1e30]
    max_pt = [-1e30, -1e30, -1e30]
    for fm in final_meshes:
        for line in fm['v_lines']:
            p = line.split()
            x, y, z = float(p[1]), float(p[2]), float(p[3])
            if x < min_pt[0]:
                min_pt[0] = x
            if y < min_pt[1]:
                min_pt[1] = y
            if z < min_pt[2]:
                min_pt[2] = z
            if x > max_pt[0]:
                max_pt[0] = x
            if y > max_pt[1]:
                max_pt[1] = y
            if z > max_pt[2]:
                max_pt[2] = z

    # Write model.txt (format mview 1).
    model_lines = [
        f'mview {MODEL_FORMAT_VERSION}',
        (
            f'bounds {fixed(min_pt[0], 6)} {fixed(min_pt[1], 6)} {fixed(min_pt[2], 6)} '
            f'{fixed(max_pt[0], 6)} {fixed(max_pt[1], 6)} {fixed(max_pt[2], 6)}'
        ),
    ]
    for tex in out_textures:
        model_lines.append(f"texture {tex['index']} {tex['file']} {tex['width']} {tex['height']}")
    for mat in materials:
        tex_field = '-' if mat['texture'] is None else str(mat['texture'])
        c = mat['color']
        model_lines.append(
            f"material {mat['index']} {mat['name']} texture {tex_field} "
            f"alpha {mat['alpha']} cull {mat['cull']} color "
            f"{fixed(c[0], 6)} {fixed(c[1], 6)} {fixed(c[2], 6)} {fixed(c[3], 6)}"
        )
    for fm in final_meshes:
        model_lines.append(
            f"mesh {fm['name']} vertices {len(fm['v_lines'])} triangles {len(fm['t_lines'])}"
        )
        model_lines.extend(fm['v_lines'])
        model_lines.extend(fm['t_lines'])

    model_bytes = ('\n'.join(model_lines) + '\n').encode('ascii')
    write_atomically(dst_dir / 'model.txt', model_bytes)

    # Export only bones referenced with nonzero weight, preserving source order and
    # reusing source clip matrices verbatim.
    used_bones = set()
    for fm in final_meshes:
        for vw in fm['v_weights']:
            for bi, _, _ in vw:
                used_bones.add(bi)
    exported_bones = [bi for bi in range(len(bones)) if bi in used_bones]
    bone_remap = {old_i: new_i for new_i, old_i in enumerate(exported_bones)}

    total_out_verts = sum(len(fm['v_lines']) for fm in final_meshes)
    total_out_tris = sum(len(fm['t_lines']) for fm in final_meshes)

    rig_lines = [
        f'mview-rig {RIG_FORMAT_VERSION}',
        f'bones {len(exported_bones)}',
    ]
    for new_i, old_i in enumerate(exported_bones):
        rig_lines.append(f'b {new_i} {bones[old_i]}')
    rig_lines.append(f'weights {total_out_verts}')
    for fm in final_meshes:
        for vw in fm['v_weights']:
            parts = ['w', str(len(vw))]
            for old_i, _, w_str in vw:
                parts.append(str(bone_remap[old_i]))
                parts.append(w_str)
            rig_lines.append(' '.join(parts))
    for clip in clips:
        rig_lines.append(
            f"clip {clip['name']} period {clip['period_str']} keys {len(clip['key_strs'])}"
        )
        for k, key_strs in enumerate(clip['key_strs']):
            rig_lines.append(f'key {k}')
            for new_i, old_i in enumerate(exported_bones):
                rig_lines.append(f'm {new_i} {key_strs[old_i]}')

    rig_bytes = ('\n'.join(rig_lines) + '\n').encode('ascii')
    write_atomically(dst_dir / 'rig.txt', rig_bytes)

    # Write provenance.json recording exact inputs, tool hash, command and counts.
    tool_path = pathlib.Path(__file__).resolve()
    tool_bytes = tool_path.read_bytes()
    provenance = {
        'source': {
            'directory': repo_relative(src_dir),
            'model_txt_sha256': sha256_bytes(src_model_bytes),
            'rig_txt_sha256': sha256_bytes(src_rig_bytes),
        },
        'converter': {
            'path': repo_relative(tool_path),
            'sha256': sha256_bytes(tool_bytes),
        },
        'command': cmd_line,
        'date': date_str,
        'copyright': COPYRIGHT_HOLDER,
        'format': 'mview 1 and mview-rig 1, userland/tests/mview/models/README.md',
        'downscale': (
            f'an image whose longer side exceeds {max_texture_side} is resized so that side '
            f'is {max_texture_side}, keeping the aspect ratio (Pillow LANCZOS on RGBA); '
            f'smaller images are kept at their size'
        ),
        'max_vertex_bones': max_bones,
        'model_txt_sha256': sha256_bytes(model_bytes),
        'rig_txt_sha256': sha256_bytes(rig_bytes),
        'counts': {
            'meshes': len(final_meshes),
            'vertices': total_out_verts,
            'triangles': total_out_tris,
            'materials': len(materials),
            'textures': len(out_textures),
            'bones': len(exported_bones),
        },
        'meshes': [
            {
                'name': fm['name'],
                'vertices': len(fm['v_lines']),
                'triangles': len(fm['t_lines']),
            }
            for fm in final_meshes
        ],
        'textures': prov_textures,
    }
    prov_bytes = (json.dumps(provenance, indent=2) + '\n').encode('ascii')
    write_atomically(dst_dir / 'provenance.json', prov_bytes)

    return {
        'summary_rows': summary_rows,
        'vertices': total_out_verts,
        'triangles': total_out_tris,
        'bones': len(exported_bones),
        'model_sha256': sha256_bytes(model_bytes),
        'rig_sha256': sha256_bytes(rig_bytes),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('source', type=pathlib.Path, help='source mview model directory (with model.txt, rig.txt, tex/)')
    parser.add_argument('output', type=pathlib.Path, help='destination lightweight model directory')
    parser.add_argument('--max-texture-side', type=int, default=DEFAULT_MAX_TEXTURE_SIDE,
                        help='maximum texture side in pixels (default 512)')
    parser.add_argument('--max-bones', type=int, default=DEFAULT_MAX_BONES,
                        help='maximum bone influences per vertex (default 2)')
    parser.add_argument('--date', default='2026-12-29', help='conversion date YYYY-MM-DD for provenance.json')
    args = parser.parse_args()

    if args.max_texture_side < 1:
        raise SystemExit('--max-texture-side must be positive')
    if args.max_bones < 1 or args.max_bones > 4:
        raise SystemExit('--max-bones must be between 1 and 4')

    cmd_line = (
        f'python3 {repo_relative(pathlib.Path(__file__))} '
        f'{repo_relative(args.source)} {repo_relative(args.output)} '
        f'--max-texture-side {args.max_texture_side} '
        f'--max-bones {args.max_bones} --date {args.date}'
    )

    result = reduce_model(
        args.source,
        args.output,
        args.max_texture_side,
        args.max_bones,
        args.date,
        cmd_line,
    )
    for name, n0, n1, n2 in result['summary_rows']:
        print(f'LITE {name:42s} {n0:6d} -> visible {n1:6d} -> {n2:5d}')
    print(
        f"TOTAL vertices={result['vertices']} triangles={result['triangles']} "
        f"bones={result['bones']} model_sha256={result['model_sha256']} "
        f"rig_sha256={result['rig_sha256']}"
    )


if __name__ == '__main__':
    main()
