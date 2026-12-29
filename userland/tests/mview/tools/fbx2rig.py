#!/usr/bin/env python3
"""Extract bone weights from a binary FBX 7.x file and generate a walk rig.

Reads the same FBX geometry, bind pose and vertex-welding table as
fbx2mview.py so every vertex weight line matches model.txt by construction,
and writes rig.txt (format mview-rig 1, described in ../models/README.md).
Runs on the build host using Python 3 standard library modules and fbx2mview.
"""
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import argparse
import hashlib
import math
import pathlib
import sys

# Allow running from any working directory while reusing fbx2mview's FBX parser
# and exact vertex welding table.
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fbx2mview  # noqa: E402

# Output format version written on the first line of rig.txt.
RIG_FORMAT_VERSION = 1

# Maximum bone influences stored per vertex in rig.txt.
MAX_VERTEX_BONES = 4

# Default walk clip parameters: two steps per second at 60 keys per cycle.
DEFAULT_CLIP_NAME = 'walk'
DEFAULT_PERIOD_SECONDS = 1.0
DEFAULT_KEY_COUNT = 60

# Walk cycle gait parameters (metres, fraction of cycle).
WALK_STEP_LENGTH = 0.44
WALK_STANCE_FRACTION = 0.62

TAU = 2.0 * math.pi


# ---------------------------------------------------------------------------
# Pure-Python 3D vector and 3x3 / 4x4 matrix math.

def vec_add(a, b):
    """Component-wise sum of two 3-vectors."""
    return [a[0] + b[0], a[1] + b[1], a[2] + b[2]]


def vec_sub(a, b):
    """Component-wise difference a - b of two 3-vectors."""
    return [a[0] - b[0], a[1] - b[1], a[2] - b[2]]


def vec_scale(a, s):
    """Scale a 3-vector by scalar s."""
    return [a[0] * s, a[1] * s, a[2] * s]


def vec_dot(a, b):
    """Dot product of two 3-vectors."""
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def vec_cross(a, b):
    """Cross product a x b of two 3-vectors."""
    return [
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    ]


def vec_norm(a):
    """Euclidean length of a 3-vector."""
    return math.sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2])


def vec_unit(a):
    """Unit-length direction of a 3-vector."""
    length = vec_norm(a)
    if length < 1e-12:
        return [0.0, 0.0, 1.0]
    return [a[0] / length, a[1] / length, a[2] / length]


def mat3_eye():
    """3x3 identity matrix as three row lists."""
    return [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]]


def mat3_mul(a, b):
    """3x3 matrix product a * b."""
    return [
        [
            a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c]
            for c in range(3)
        ]
        for r in range(3)
    ]


def mat3_transpose(a):
    """Transpose of a 3x3 matrix."""
    return [[a[c][r] for c in range(3)] for r in range(3)]


def mat3_vec(a, v):
    """Multiply 3x3 matrix a by column 3-vector v."""
    return [
        a[0][0] * v[0] + a[0][1] * v[1] + a[0][2] * v[2],
        a[1][0] * v[0] + a[1][1] * v[1] + a[1][2] * v[2],
        a[2][0] * v[0] + a[2][1] * v[1] + a[2][2] * v[2],
    ]


def rot_x(radians):
    """Right-handed 3x3 rotation about +X."""
    c = math.cos(radians)
    s = math.sin(radians)
    return [[1.0, 0.0, 0.0], [0.0, c, -s], [0.0, s, c]]


def rot_y(radians):
    """Right-handed 3x3 rotation about +Y."""
    c = math.cos(radians)
    s = math.sin(radians)
    return [[c, 0.0, s], [0.0, 1.0, 0.0], [-s, 0.0, c]]


def rot_z(radians):
    """Right-handed 3x3 rotation about +Z."""
    c = math.cos(radians)
    s = math.sin(radians)
    return [[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]]


def orthonormal_basis(direction, pole):
    """3x3 matrix whose columns are (unit direction, orthogonal pole, cross)."""
    d = vec_unit(direction)
    proj = vec_dot(pole, d)
    n = vec_unit(vec_sub(pole, vec_scale(d, proj)))
    b = vec_cross(d, n)
    return [
        [d[0], n[0], b[0]],
        [d[1], n[1], b[1]],
        [d[2], n[2], b[2]],
    ]


def affine_from_rt(rot, trans):
    """4x4 affine matrix from 3x3 rotation and 3-vector translation."""
    return [
        [rot[0][0], rot[0][1], rot[0][2], trans[0]],
        [rot[1][0], rot[1][1], rot[1][2], trans[1]],
        [rot[2][0], rot[2][1], rot[2][2], trans[2]],
        [0.0, 0.0, 0.0, 1.0],
    ]


def affine_point(m, p):
    """Apply 4x4 affine matrix m to 3D point p."""
    return [
        m[0][0] * p[0] + m[0][1] * p[1] + m[0][2] * p[2] + m[0][3],
        m[1][0] * p[0] + m[1][1] * p[1] + m[1][2] * p[2] + m[1][3],
        m[2][0] * p[0] + m[2][1] * p[1] + m[2][2] * p[2] + m[2][3],
    ]


def affine_rot(m):
    """Extract upper-left 3x3 linear block of a 4x4 matrix."""
    return [m[0][:3], m[1][:3], m[2][:3]]


def hermite(x0, x1, m0, m1, u):
    """Cubic Hermite scalar interpolation at parameter u in [0, 1]."""
    u2 = u * u
    u3 = u2 * u
    return ((2.0 * u3 - 3.0 * u2 + 1.0) * x0
            + (u3 - 2.0 * u2 + u) * m0
            + (-2.0 * u3 + 3.0 * u2) * x1
            + (u3 - u2) * m1)


def hermite_vec(a0, a1, d0, d1, u):
    """Cubic Hermite 3-vector interpolation at parameter u in [0, 1]."""
    return [hermite(a0[i], a1[i], d0[i], d1[i], u) for i in range(3)]


# ---------------------------------------------------------------------------
# FBX skeleton and weight extraction (exact welding table).

def collect_skeleton(scene):
    """Walk all LimbNode bones under the armature Null node in DFS order.

    Returns (bones, parent_of, name_of) where bones is a list of FBX node ids.
    """
    armatures = [
        identifier for identifier, node in scene.objects.items()
        if node.name == 'Model' and node.properties[2] == b'Null'
    ]
    if not armatures:
        raise ValueError('FBX scene has no armature Null node')

    bones = []
    parent_of = {}
    name_of = {}

    def walk(node_id, parent_id):
        for child_id in scene.children_of(node_id, 'Model'):
            child = scene.objects[child_id]
            if child.properties[2] == b'LimbNode':
                bones.append(child_id)
                parent_of[child_id] = parent_id
                name_of[child_id] = fbx2mview.object_name(child)
                walk(child_id, child_id)

    for armature_id in armatures:
        walk(armature_id, None)

    if not bones:
        raise ValueError('FBX scene has no LimbNode bones')
    return bones, parent_of, name_of


def extract_skin_and_welds(scene, conversion, bones, parent_of):
    """Extract rest bone positions and exact per-welded-vertex bone weights.

    Uses fbx2mview.triangulate_with_control_points and weld_with_control_points
    so welded vertex order matches model.txt identically.
    """
    meshes = fbx2mview.collect_meshes(scene)
    material_order = []
    for _, _, materials in meshes:
        for material in materials:
            if material not in material_order:
                material_order.append(material)
    material_index = {material: idx for idx, material in enumerate(material_order)}
    bone_set = set(bones)

    rest_pos = {}
    welded_meshes = []

    for model_id, geometry_id, materials in meshes:
        model_node = scene.objects[model_id]
        geometry_node = scene.objects[geometry_id]
        mesh_name = fbx2mview.output_name(fbx2mview.object_name(model_node))

        # Bind-pose transform matching fbx2mview.py identically.
        model_global = fbx2mview.global_transform(scene, model_id)
        matrix = fbx2mview.multiply(model_global, fbx2mview.geometric_transform(scene, model_node))
        matrix = fbx2mview.multiply(conversion, matrix)

        ids = [material_index[material] for material in materials]
        triangles, _ = fbx2mview.triangulate_with_control_points(geometry_node, ids, matrix)
        lines, positions, faces, _, control_points = fbx2mview.weld_with_control_points(triangles)

        # Read skin deformers and cluster weights indexed by control point.
        cp_count = len(geometry_node.child('Vertices').properties[0]) // 3
        cp_weights = [{} for _ in range(cp_count)]

        for deformer_id in scene.children_of(geometry_id, 'Deformer'):
            if scene.objects[deformer_id].properties[2] != b'Skin':
                continue
            for cluster_id in scene.children_of(deformer_id, 'Deformer'):
                cluster = scene.objects[cluster_id]
                if cluster.properties[2] != b'Cluster':
                    continue
                cluster_bones = [
                    child for child in scene.children_of(cluster_id, 'Model')
                    if child in bone_set
                ]
                if not cluster_bones:
                    continue
                bone_id = cluster_bones[0]

                link_node = cluster.child('TransformLink')
                if link_node is not None and link_node.properties:
                    link_vals = link_node.properties[0]
                    link_mat = [[link_vals[c * 4 + r] for c in range(4)] for r in range(4)]
                    link_world = fbx2mview.multiply(conversion, link_mat)
                    rest_pos[bone_id] = [link_world[0][3], link_world[1][3], link_world[2][3]]

                indexes_node = cluster.child('Indexes')
                weights_node = cluster.child('Weights')
                if indexes_node is not None and weights_node is not None:
                    idxs = indexes_node.properties[0]
                    wts = weights_node.properties[0]
                    for cp_idx, wt in zip(idxs, wts):
                        if wt > 0.0:
                            cp_weights[cp_idx][bone_id] = cp_weights[cp_idx].get(bone_id, 0.0) + float(wt)

        # Resolve per-welded-vertex bone weights from the exact weld table.
        vertex_weights = []
        for cp_idx in control_points:
            raw = cp_weights[cp_idx]
            if not raw:
                raise ValueError(f'mesh {mesh_name} control point {cp_idx} has no skin weights')
            vertex_weights.append(raw)

        material_names = [
            fbx2mview.output_name(fbx2mview.object_name(scene.objects[m]))
            for m in material_order
        ]
        welded_meshes.append({
            'name': mesh_name,
            'lines': lines,
            'positions': positions,
            'faces': faces,
            'weights': vertex_weights,
            'material_names': material_names,
        })

    # Fill rest positions for unweighted end/helper bones from their global
    # transform (falling back to parent if needed).
    for bone_id in bones:
        if bone_id not in rest_pos:
            gmat = fbx2mview.multiply(conversion, fbx2mview.global_transform(scene, bone_id))
            pos = [gmat[0][3], gmat[1][3], gmat[2][3]]
            if vec_norm(pos) > 1e-9:
                rest_pos[bone_id] = pos
            elif parent_of[bone_id] in rest_pos:
                rest_pos[bone_id] = list(rest_pos[parent_of[bone_id]])
            else:
                rest_pos[bone_id] = [0.0, 0.0, 0.0]

    return rest_pos, welded_meshes


def quantize_vertex_weights(raw_weights, bone_order_index, max_bones):
    """Select top max_bones influences and quantize to 6 decimals summing to 1.000000.

    Returns a list of (bone_id, weight_float, weight_str) sorted by descending
    weight (tie-broken by bone order index for determinism).
    """
    items = [
        (bone_id, weight)
        for bone_id, weight in raw_weights.items()
        if weight > 0.0
    ]
    items.sort(key=lambda pair: (-pair[1], bone_order_index[pair[0]]))
    items = items[:max_bones]

    total = sum(weight for _, weight in items)
    if total <= 0.0:
        raise ValueError('vertex weight sum is not positive')

    # Quantize to 1e-6 integers so the formatted decimals sum to 1000000 exactly.
    scaled = [weight / total * 1000000.0 for _, weight in items]
    ints = [int(math.floor(val + 0.5)) for val in scaled]
    remainder = 1000000 - sum(ints)
    ints[0] += remainder

    result = []
    for (bone_id, _), micro in zip(items, ints):
        if micro <= 0:
            continue
        result.append((bone_id, micro / 1000000.0, f'{micro / 1000000.0:.6f}'))

    # Re-verify exact sum in case any zeroed tail entry was dropped.
    if not result:
        raise ValueError('vertex has no nonzero quantized weight')
    return result


# ---------------------------------------------------------------------------
# Procedural walk cycle generator (FK upper body + 2-bone leg IK).

def evaluate_foot_target(phase, side, rest_by_name):
    """Compute ankle target, foot pitch and toe counter-bend for one leg.

    phase is in [0, 1), side is +1 for left and -1 for right.
    During stance the foot rolls from heel contact through flat foot onto the
    exact ToeBase pivot so the planted sole neither sinks nor slides.
    """
    side_tag = 'L' if side > 0 else 'R'
    ankle_rest = rest_by_name[f'J_Bip_{side_tag}_Foot']
    toe_rest = rest_by_name[f'J_Bip_{side_tag}_ToeBase']
    heel_rest = [ankle_rest[0], 0.0, -0.085]

    yaw_foot = side * math.radians(4.0)
    rot_yaw = rot_y(yaw_foot)
    heel_flat = vec_add(toe_rest, mat3_vec(rot_yaw, vec_sub(heel_rest, toe_rest)))

    def stance(u):
        z_shift = WALK_STEP_LENGTH * (0.5 - u) * (WALK_STANCE_FRACTION * 2.0) - 0.02
        if u < 0.16:
            k = 1.0 - u / 0.16
            pitch = -math.radians(13.0) * k * k * (3.0 - 2.0 * k)
            rot_foot = mat3_mul(rot_yaw, rot_x(pitch))
            ankle = vec_add(heel_flat, mat3_vec(rot_foot, vec_sub(ankle_rest, heel_rest)))
        elif u < 0.56:
            pitch = 0.0
            ankle = vec_add(toe_rest, mat3_vec(rot_yaw, vec_sub(ankle_rest, toe_rest)))
        else:
            k = (u - 0.56) / 0.44
            pitch = math.radians(23.5) * k * k * (1.4 - 0.4 * k)
            rot_foot = mat3_mul(rot_yaw, rot_x(pitch))
            ankle = vec_add(toe_rest, mat3_vec(rot_foot, vec_sub(ankle_rest, toe_rest)))

        ankle = [
            ankle[0] + side * 0.054 - ankle_rest[0],
            ankle[1],
            ankle[2] + z_shift,
        ]
        toe_bend = pitch if pitch > 0.0 else 0.0
        return ankle, pitch, toe_bend

    if phase < WALK_STANCE_FRACTION:
        return stance(phase / WALK_STANCE_FRACTION)

    u = (phase - WALK_STANCE_FRACTION) / (1.0 - WALK_STANCE_FRACTION)
    a0, p0, _ = stance(1.0)
    a1, p1, _ = stance(0.0)
    h = 1e-3
    b0, q0, _ = stance(1.0 - h)
    b1, q1, _ = stance(h)
    scale = (1.0 - WALK_STANCE_FRACTION) / WALK_STANCE_FRACTION

    d0 = vec_scale(vec_sub(a0, b0), scale / h)
    d1 = vec_scale(vec_sub(b1, a1), scale / h)
    # Give liftoff immediate upward velocity so the toe clears the floor.
    if d0[1] < 0.14:
        d0[1] = 0.14

    ankle = hermite_vec(a0, a1, d0, d1, u)
    pitch = hermite(p0, p1, (p0 - q0) * scale / h, (q1 - p1) * scale / h, u)
    lift = math.sin(math.pi * (u ** 0.72))
    ankle[1] += 0.052 * lift * lift
    toe_bend = max(0.0, pitch) * ((1.0 - u) ** 1.5)
    return ankle, pitch, toe_bend


def evaluate_walk_pose(phase, bones, parent_of, name_of, rest_by_name):
    """Evaluate 4x4 bind-to-posed skinning matrices for every bone at phase in [0, 1)."""
    rad = math.radians
    rotations = {}
    transforms = {}

    def s(harmonic, offset=0.0):
        return math.sin(TAU * (harmonic * phase + offset))

    def c(harmonic, offset=0.0):
        return math.cos(TAU * (harmonic * phase + offset))

    # Pelvis sway, vertical bounce and counter-rotating spine/head.
    yaw = -rad(5.5) * c(1, 0.0)
    roll = rad(2.4) * s(1, -0.03)
    hips_offset = [0.015 * s(1, -0.05), -0.024 - 0.012 * c(2, -0.06), 0.0]

    rotations['J_Bip_C_Hips'] = mat3_mul(mat3_mul(rot_y(yaw), rot_z(roll)), rot_x(rad(2.0)))
    rotations['J_Bip_C_Spine'] = mat3_mul(rot_y(-yaw * 0.6), rot_z(-roll * 0.7))
    rotations['J_Bip_C_Chest'] = mat3_mul(rot_y(-yaw * 0.7), rot_z(-roll * 0.5))
    rotations['J_Bip_C_UpperChest'] = mat3_mul(rot_y(-yaw * 0.5), rot_x(rad(-1.5)))
    rotations['J_Bip_C_Neck'] = rot_y(yaw * 0.4)
    rotations['J_Bip_C_Head'] = mat3_mul(rot_y(yaw * 0.4), rot_x(rad(1.2) * c(2, -0.1)))

    # Arms swing in opposition to the same-side legs.  The left arm carries a
    # slight outward clearance so the hand never clips the left-hip bag.
    for side_tag, sign in (('L', 1.0), ('R', -1.0)):
        swing = -sign * rad(18.0) * c(1, -0.03)
        if side_tag == 'R':
            rotations[f'J_Bip_{side_tag}_Shoulder'] = rot_z(-sign * rad(5.0))
            rotations[f'J_Bip_{side_tag}_UpperArm'] = mat3_mul(
                rot_x(-swing + rad(3.0)),
                rot_z(-sign * rad(70.0)),
            )
            elbow = rad(11.0) + max(-0.08, 0.36 * swing)
            rotations[f'J_Bip_{side_tag}_LowerArm'] = rot_y(-sign * elbow)
            rotations[f'J_Bip_{side_tag}_Hand'] = rot_z(-sign * rad(4.0))
        else:
            swing_l = swing * 0.85
            clear_bump = math.exp(-((swing_l - rad(4.0)) / rad(14.0)) ** 2)
            abduct = rad(59.0) - rad(3.5) * clear_bump
            rotations[f'J_Bip_{side_tag}_Shoulder'] = rot_z(-sign * rad(3.5))
            rotations[f'J_Bip_{side_tag}_UpperArm'] = mat3_mul(
                rot_x(-swing_l + rad(3.0)),
                rot_z(-sign * abduct),
            )
            elbow = rad(9.0) + max(-0.04, 0.28 * swing_l)
            rotations[f'J_Bip_{side_tag}_LowerArm'] = rot_y(-sign * elbow)
            rotations[f'J_Bip_{side_tag}_Hand'] = rot_z(-sign * rad(-2.0))

        for finger, angle in (('Index', 24.0), ('Middle', 29.0), ('Ring', 32.0), ('Little', 35.0)):
            for joint in ('1', '2', '3'):
                rotations[f'J_Bip_{side_tag}_{finger}{joint}'] = rot_z(-sign * rad(angle))
        rotations[f'J_Bip_{side_tag}_Thumb1'] = mat3_mul(
            rot_y(sign * rad(22.0)),
            rot_z(-sign * rad(14.0)),
        )
        rotations[f'J_Bip_{side_tag}_Thumb2'] = rot_z(-sign * rad(14.0))

    # Secondary hair and chest sway.
    for bone_id in bones:
        bname = name_of[bone_id]
        if bname.startswith('J_Sec_Hair') and not bname.endswith('_end'):
            chain_idx = int(bname[10])
            rotations[bname] = mat3_mul(
                rot_x(rad(1.6) * s(2, -0.12 * chain_idx)),
                rot_z(rad(1.5) * s(1, -0.10 * chain_idx - 0.05)),
            )
        if 'Bust1' in bname:
            rotations[bname] = rot_x(rad(0.8) * s(2, -0.15))

    # Optional small local bone-space offset for cloth hem clearance.
    hem_offsets = {}

    def apply_fk(bname, bone_id):
        parent_id = parent_of[bone_id]
        if bname == 'J_Bip_C_Hips':
            parent_mat = affine_from_rt(mat3_eye(), hips_offset)
        elif parent_id in transforms:
            parent_mat = transforms[parent_id]
        else:
            parent_mat = fbx2mview.identity()

        if bname in rotations:
            rot = rotations[bname]
            pivot = rest_by_name[bname]
            trans = vec_sub(pivot, mat3_vec(rot, pivot))
            if bname in hem_offsets:
                trans = vec_add(trans, hem_offsets[bname])
            local_mat = affine_from_rt(rot, trans)
        else:
            local_mat = fbx2mview.identity()
        transforms[bone_id] = fbx2mview.multiply(parent_mat, local_mat)

    # Walk hierarchy in parent-before-child DFS order, solving 2-bone leg IK at
    # each UpperLeg once Hips is positioned.
    for bone_id in bones:
        bname = name_of[bone_id]
        for side_tag, sign in (('L', 1.0), ('R', -1.0)):
            u_name = f'J_Bip_{side_tag}_UpperLeg'
            if bname != u_name:
                continue
            k_name = f'J_Bip_{side_tag}_LowerLeg'
            f_name = f'J_Bip_{side_tag}_Foot'
            leg_phase = (phase + (0.0 if sign > 0.0 else 0.5)) % 1.0
            ankle_target, pitch, toe_bend = evaluate_foot_target(leg_phase, sign, rest_by_name)

            hips_mat = transforms[parent_of[bone_id]]
            hip_world = affine_point(hips_mat, rest_by_name[u_name])
            len1 = vec_norm(vec_sub(rest_by_name[k_name], rest_by_name[u_name]))
            len2 = vec_norm(vec_sub(rest_by_name[f_name], rest_by_name[k_name]))
            delta = vec_sub(ankle_target, hip_world)
            dist = vec_norm(delta)
            clamped = min(dist, (len1 + len2) * 0.9995)

            axis_e = vec_scale(delta, 1.0 / dist)
            along = (len1 * len1 - len2 * len2 + clamped * clamped) / (2.0 * clamped)
            perp = math.sqrt(max(0.0, len1 * len1 - along * along))

            pole = [sign * 0.06, 0.0, 1.0]
            pole = vec_unit(vec_sub(pole, vec_scale(axis_e, vec_dot(pole, axis_e))))
            knee_world = vec_add(vec_add(hip_world, vec_scale(axis_e, along)), vec_scale(pole, perp))
            ankle_world = vec_add(hip_world, vec_scale(axis_e, clamped))

            rest_pole = [0.0, 0.0, 1.0]
            u_world = mat3_mul(
                orthonormal_basis(vec_sub(knee_world, hip_world), pole),
                mat3_transpose(orthonormal_basis(vec_sub(rest_by_name[k_name], rest_by_name[u_name]), rest_pole)),
            )
            l_world = mat3_mul(
                orthonormal_basis(vec_sub(ankle_world, knee_world), pole),
                mat3_transpose(orthonormal_basis(vec_sub(rest_by_name[f_name], rest_by_name[k_name]), rest_pole)),
            )
            f_world = mat3_mul(rot_y(sign * rad(4.0)), rot_x(pitch))

            hips_rot = affine_rot(hips_mat)
            rotations[u_name] = mat3_mul(mat3_transpose(hips_rot), u_world)
            rotations[k_name] = mat3_mul(mat3_transpose(u_world), l_world)
            rotations[f_name] = mat3_mul(mat3_transpose(l_world), f_world)
            rotations[f'J_Bip_{side_tag}_ToeBase'] = rot_x(-toe_bend)

            # Flare the shirt-hem bones gently outward over the swinging thigh so
            # the trousers stay beneath the hem across the full stride.
            u_rel = rotations[u_name]
            thigh_pitch = math.atan2(u_rel[2][1], u_rel[1][1])
            fwd = max(0.0, -thigh_pitch)
            bwd = max(0.0, thigh_pitch)

            front_name = f'J_Sec_{side_tag}_TopsUpperLegFront_01'
            back_name = f'J_Sec_{side_tag}_TopsUpperLegBack_01'
            side_name = f'J_Sec_{side_tag}_TopsUpperLegSide_01'

            rotations[front_name] = mat3_mul(
                rot_z(sign * rad(6.0 + 18.0 * fwd)),
                rot_x(-rad(11.0) - 0.45 * fwd - 0.55 * bwd),
            )
            hem_offsets[front_name] = [sign * (0.003 + 0.006 * fwd), 0.0, 0.005 + 0.010 * fwd]

            rotations[back_name] = mat3_mul(
                rot_z(sign * rad(6.0 + 14.0 * bwd)),
                rot_x(rad(11.0) + 0.45 * bwd + 0.55 * fwd),
            )
            hem_offsets[back_name] = [sign * (0.003 + 0.005 * bwd), 0.0, -(0.004 + 0.008 * bwd)]

            rotations[side_name] = mat3_mul(
                rot_z(sign * rad(8.0 + 12.0 * fwd + 6.0 * bwd)),
                rot_x(-thigh_pitch * 0.35),
            )
            hem_offsets[side_name] = [sign * (0.003 + 0.005 * fwd), 0.0, 0.0]

        apply_fk(bname, bone_id)

    return transforms


# ---------------------------------------------------------------------------
# Quality verification on the generated keys (pure Python).

def skin_point(pos, weights, matrices):
    """Apply linear blend skinning to one 3D point using its quantized weights."""
    x, y, z = pos
    ox = 0.0
    oy = 0.0
    oz = 0.0
    for bone_idx, weight in weights:
        m = matrices[bone_idx]
        ox += weight * (m[0][0] * x + m[0][1] * y + m[0][2] * z + m[0][3])
        oy += weight * (m[1][0] * x + m[1][1] * y + m[1][2] * z + m[1][3])
        oz += weight * (m[2][0] * x + m[2][1] * y + m[2][2] * z + m[2][3])
    return [ox, oy, oz]


def verify_walk_metrics(welded_meshes, vertex_weights_by_mesh, key_matrices, bone_names, keys):
    """Check foot sink, planted foot slide, cycle wrap, bag clearance and hem clearance."""
    body_mesh = None
    bag_mesh = None
    body_weights = None
    bag_weights = None
    for mesh, vw in zip(welded_meshes, vertex_weights_by_mesh):
        if mesh['name'] == 'Body':
            body_mesh = mesh
            body_weights = vw
        elif 'laukku' in mesh['name'].lower():
            bag_mesh = mesh
            bag_weights = vw

    if body_mesh is None:
        return {}

    mat_names = body_mesh['material_names']
    v_mat = [''] * len(body_mesh['positions'])
    tops_tris = []
    for mat_idx, indices in body_mesh['faces']:
        mname = mat_names[mat_idx]
        for vi in indices:
            v_mat[vi] = mname
        if 'Tops' in mname:
            tops_tris.append(indices)

    lshoe = [i for i, mn in enumerate(v_mat) if 'Shoes' in mn and body_mesh['positions'][i][0] > 0.0]
    rshoe = [i for i, mn in enumerate(v_mat) if 'Shoes' in mn and body_mesh['positions'][i][0] < 0.0]

    larm_bone_idxs = {
        idx for idx, bname in enumerate(bone_names)
        if bname.startswith('J_Bip_L_') and any(
            part in bname for part in ('LowerArm', 'Hand', 'Thumb', 'Index', 'Middle', 'Ring', 'Little')
        )
    }
    larm = [
        i for i, vw in enumerate(body_weights)
        if sum(w for b, w in vw if b in larm_bone_idxs) > 0.5
    ]

    pouch = []
    if bag_mesh is not None:
        pouch = [
            i for i, p in enumerate(bag_mesh['positions'])
            if p[1] < 1.02 and p[0] > 0.08
        ]

    bots_hem = [
        i for i, mn in enumerate(v_mat)
        if 'Bottoms' in mn and 0.77 < body_mesh['positions'][i][1] < 0.92
    ]
    hips_idx = bone_names.index('J_Bip_C_Hips') if 'J_Bip_C_Hips' in bone_names else 0

    min_y_l = 1e9
    min_y_r = 1e9
    runs_l = {}
    runs_r = {}
    min_bag_dist = 1e9
    hem_pokes = 0
    max_hem_poke = 0.0

    for k in range(keys):
        ph = k / float(keys)
        mats = key_matrices[k]

        # Feet sink and stance slide.
        for side_verts, ph_s, runs, is_left in (
            (lshoe, ph, runs_l, True),
            (rshoe, (ph + 0.5) % 1.0, runs_r, False),
        ):
            for vi in side_verts:
                p = skin_point(body_mesh['positions'][vi], body_weights[vi], mats)
                if is_left and p[1] < min_y_l:
                    min_y_l = p[1]
                if (not is_left) and p[1] < min_y_r:
                    min_y_r = p[1]
                if ph_s < WALK_STANCE_FRACTION and p[1] <= 0.004:
                    runs.setdefault(vi, []).append((p[0], p[2] + 2.0 * WALK_STEP_LENGTH * ph_s))

        # Left arm to bag pouch clearance (every 2nd key for speed, then exact check).
        if bag_mesh is not None and pouch and larm:
            arm_pts = [skin_point(body_mesh['positions'][vi], body_weights[vi], mats) for vi in larm]
            bag_pts = [skin_point(bag_mesh['positions'][vi], bag_weights[vi], mats) for vi in pouch]
            # Bounding-box prefilter on bag pouch to keep pure-Python check fast.
            b_xmin = min(p[0] for p in bag_pts) - 0.15
            b_xmax = max(p[0] for p in bag_pts) + 0.15
            b_ymin = min(p[1] for p in bag_pts) - 0.15
            b_ymax = max(p[1] for p in bag_pts) + 0.15
            b_zmin = min(p[2] for p in bag_pts) - 0.15
            b_zmax = max(p[2] for p in bag_pts) + 0.15
            near_arm = [
                p for p in arm_pts
                if b_xmin <= p[0] <= b_xmax and b_ymin <= p[1] <= b_ymax and b_zmin <= p[2] <= b_zmax
            ]
            for ap in near_arm:
                ax, ay, az = ap
                for bp in bag_pts:
                    dx = ax - bp[0]
                    dy = ay - bp[1]
                    dz = az - bp[2]
                    d2 = dx * dx + dy * dy + dz * dz
                    if d2 < min_bag_dist * min_bag_dist:
                        min_bag_dist = math.sqrt(d2)

        # Shirt hem vs trousers poke-through raycast (sampled every 3rd key).
        if k % 3 == 0 and tops_tris and bots_hem:
            tops_vset = {vi for tri in tops_tris for vi in tri}
            tops_posed = {
                vi: skin_point(body_mesh['positions'][vi], body_weights[vi], mats)
                for vi in tops_vset
            }
            hip_m = mats[hips_idx]
            hip_x = hip_m[0][3]
            hip_z = hip_m[2][3]
            # Precompute lower-hem triangles.
            hem_tris = []
            for a, b, c in tops_tris:
                pa = tops_posed[a]
                pb = tops_posed[b]
                pc = tops_posed[c]
                ymin = min(pa[1], pb[1], pc[1])
                ymax = max(pa[1], pb[1], pc[1])
                if ymin < 0.93:
                    hem_tris.append((ymin, ymax, pa, vec_sub(pb, pa), vec_sub(pc, pa)))

            for vi in bots_hem:
                p = skin_point(body_mesh['positions'][vi], body_weights[vi], mats)
                dx = p[0] - hip_x
                dz = p[2] - hip_z
                r_bot = math.hypot(dx, dz)
                if r_bot < 0.02:
                    continue
                dvec = [dx / r_bot, 0.0, dz / r_bot]
                orig = [hip_x, p[1], hip_z]
                r_top = -1.0
                for ymin, ymax, v0, e1, e2 in hem_tris:
                    if p[1] < ymin or p[1] > ymax:
                        continue
                    hv = vec_cross(dvec, e2)
                    det = vec_dot(e1, hv)
                    if abs(det) < 1e-8:
                        continue
                    inv_det = 1.0 / det
                    sv = vec_sub(orig, v0)
                    u = inv_det * vec_dot(sv, hv)
                    if u < 0.0 or u > 1.0:
                        continue
                    qv = vec_cross(sv, e1)
                    v_b = inv_det * vec_dot(dvec, qv)
                    if v_b < 0.0 or u + v_b > 1.0:
                        continue
                    t_hit = inv_det * vec_dot(e2, qv)
                    if t_hit > 0.02 and t_hit > r_top:
                        r_top = t_hit
                if r_top > 0.0 and r_bot > r_top + 0.0005:
                    hem_pokes += 1
                    poke = r_bot - r_top
                    if poke > max_hem_poke:
                        max_hem_poke = poke

    def max_slide(runs):
        best = 0.0
        for pts in runs.values():
            if len(pts) < 2:
                continue
            xs = [pt[0] for pt in pts]
            zs = [pt[1] for pt in pts]
            span = math.hypot(max(xs) - min(xs), max(zs) - min(zs))
            if span > best:
                best = span
        return best

    return {
        'foot_sink_l_mm': -min_y_l * 1000.0,
        'foot_sink_r_mm': -min_y_r * 1000.0,
        'foot_slide_l_mm': max_slide(runs_l) * 1000.0,
        'foot_slide_r_mm': max_slide(runs_r) * 1000.0,
        'min_arm_bag_mm': min_bag_dist * 1000.0,
        'hem_pokes': hem_pokes,
        'max_hem_poke_mm': max_hem_poke * 1000.0,
    }


# ---------------------------------------------------------------------------
# Conversion entry point.

def verify_model_match(model_path, welded_meshes):
    """Ensure welded vertex lines match model.txt line for line."""
    expected_lines = []
    for line in model_path.read_text(encoding='ascii').splitlines():
        if line.startswith('v '):
            expected_lines.append(line)

    actual_lines = [line for mesh in welded_meshes for line in mesh['lines']]
    if len(expected_lines) != len(actual_lines):
        raise ValueError(
            f'vertex count mismatch against {model_path}: '
            f'model.txt has {len(expected_lines)}, FBX weld has {len(actual_lines)}'
        )
    for index, (exp, act) in enumerate(zip(expected_lines, actual_lines)):
        if exp != act:
            raise ValueError(
                f'vertex {index} mismatch against {model_path}:\n  model: {exp}\n  fbx:   {act}'
            )


def generate_rig(source, output_dir, clip_name, period, keys, check_model):
    """Read source FBX, generate walk clip, verify metrics and write rig.txt."""
    data = source.read_bytes()
    scene = fbx2mview.Scene(data)
    conversion = fbx2mview.axis_conversion(scene)

    bones, parent_of, name_of = collect_skeleton(scene)
    bone_order_index = {bone_id: idx for idx, bone_id in enumerate(bones)}
    rest_pos, welded_meshes = extract_skin_and_welds(scene, conversion, bones, parent_of)

    model_path = output_dir / 'model.txt'
    if check_model and model_path.exists():
        verify_model_match(model_path, welded_meshes)

    # Quantize every vertex's top-4 weights and record which bones are actually used.
    quantized_by_mesh = []
    used_bones = set()
    for mesh in welded_meshes:
        mesh_q = []
        for raw in mesh['weights']:
            q = quantize_vertex_weights(raw, bone_order_index, MAX_VERTEX_BONES)
            mesh_q.append(q)
            for bone_id, _, _ in q:
                used_bones.add(bone_id)
        quantized_by_mesh.append(mesh_q)

    # Export only bones with nonzero weight, preserving deterministic DFS tree order.
    exported_bones = [bone_id for bone_id in bones if bone_id in used_bones]
    exported_index = {bone_id: idx for idx, bone_id in enumerate(exported_bones)}
    exported_names = [fbx2mview.output_name(name_of[bone_id]) for bone_id in exported_bones]
    if len(set(exported_names)) != len(exported_names):
        raise ValueError('duplicate sanitized bone names after filtering')

    # Map rest positions by unsanitized FBX bone name for the procedural walk.
    rest_by_name = {name_of[bone_id]: rest_pos[bone_id] for bone_id in bones}

    # Evaluate keyframes for the full periodic cycle [0, 1).
    key_matrices = []
    for k in range(keys):
        phase = k / float(keys)
        transforms = evaluate_walk_pose(phase, bones, parent_of, name_of, rest_by_name)
        frame_mats = [transforms[bone_id] for bone_id in exported_bones]
        key_matrices.append(frame_mats)

    # Verify periodic wrap (phase 1.0 matches phase 0.0).
    wrap_transforms = evaluate_walk_pose(1.0, bones, parent_of, name_of, rest_by_name)
    wrap_diff = 0.0
    for bone_idx, bone_id in enumerate(exported_bones):
        m0 = key_matrices[0][bone_idx]
        m1 = wrap_transforms[bone_id]
        for r in range(3):
            for c in range(4):
                diff = abs(m1[r][c] - m0[r][c])
                if diff > wrap_diff:
                    wrap_diff = diff

    # Remap quantized weights to exported bone indices for formatting and metrics.
    indexed_weights_by_mesh = []
    for mesh_q in quantized_by_mesh:
        mesh_w = []
        for q in mesh_q:
            mesh_w.append([(exported_index[bone_id], w_val) for bone_id, w_val, _ in q])
        indexed_weights_by_mesh.append(mesh_w)

    # Build rig.txt lines (format mview-rig 1).
    total_vertices = sum(len(mesh['lines']) for mesh in welded_meshes)
    lines = [
        f'mview-rig {RIG_FORMAT_VERSION}',
        f'bones {len(exported_bones)}',
    ]
    for idx, bname in enumerate(exported_names):
        lines.append(f'b {idx} {bname}')

    lines.append(f'weights {total_vertices}')
    for mesh_q in quantized_by_mesh:
        for q in mesh_q:
            parts = ['w', str(len(q))]
            for bone_id, _, w_str in q:
                parts.append(str(exported_index[bone_id]))
                parts.append(w_str)
            lines.append(' '.join(parts))

    lines.append(f'clip {fbx2mview.output_name(clip_name)} period {fbx2mview.fixed(period, 6)} keys {keys}')
    for k in range(keys):
        lines.append(f'key {k}')
        for bone_idx in range(len(exported_bones)):
            m = key_matrices[k][bone_idx]
            entries = [
                fbx2mview.fixed(m[r][c], 6)
                for r in range(3)
                for c in range(4)
            ]
            lines.append(f'm {bone_idx} ' + ' '.join(entries))

    rig_bytes = ('\n'.join(lines) + '\n').encode('ascii')
    rig_path = output_dir / 'rig.txt'
    fbx2mview.write_atomically(rig_path, rig_bytes)

    # Verify walk quality metrics against the exact exported matrices and weights.
    metrics = verify_walk_metrics(
        welded_meshes,
        indexed_weights_by_mesh,
        key_matrices,
        [name_of[b] for b in exported_bones],
        keys,
    )
    metrics['wrap_diff'] = wrap_diff
    metrics['bones'] = len(exported_bones)
    metrics['vertices'] = total_vertices
    metrics['keys'] = keys
    metrics['rig_bytes'] = len(rig_bytes)
    metrics['rig_sha256'] = hashlib.sha256(rig_bytes).hexdigest()
    return metrics


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('source', type=pathlib.Path, help='binary FBX 7.x file')
    parser.add_argument('output', type=pathlib.Path, help='model directory to write rig.txt into')
    parser.add_argument('--clip', default=DEFAULT_CLIP_NAME, help='animation clip name')
    parser.add_argument('--period', type=float, default=DEFAULT_PERIOD_SECONDS, help='cycle period in seconds')
    parser.add_argument('--keys', type=int, default=DEFAULT_KEY_COUNT, help='number of keyframes per cycle')
    parser.add_argument('--no-check-model', action='store_true', help='skip checking welded vertices against model.txt')
    args = parser.parse_args()

    if args.period <= 0.0:
        raise SystemExit('--period must be positive')
    if args.keys < 1:
        raise SystemExit('--keys must be at least 1')

    metrics = generate_rig(
        args.source,
        args.output,
        args.clip,
        args.period,
        args.keys,
        not args.no_check_model,
    )
    print(
        f"rig.txt: bones={metrics['bones']} vertices={metrics['vertices']} "
        f"keys={metrics['keys']} bytes={metrics['rig_bytes']} sha256={metrics['rig_sha256']}"
    )
    print(
        f"walk check: sink_L={metrics['foot_sink_l_mm']:.2f}mm sink_R={metrics['foot_sink_r_mm']:.2f}mm "
        f"slide_L={metrics['foot_slide_l_mm']:.2f}mm slide_R={metrics['foot_slide_r_mm']:.2f}mm "
        f"wrap_diff={metrics['wrap_diff']:.2e}"
    )
    print(
        f"clearances: min_L_arm_bag={metrics['min_arm_bag_mm']:.1f}mm "
        f"hem_pokes={metrics['hem_pokes']} max_hem_poke={metrics['max_hem_poke_mm']:.2f}mm"
    )


if __name__ == '__main__':
    main()
