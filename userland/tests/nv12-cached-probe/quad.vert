// nv12-cached-probe: a full-target quad from a vertex buffer of two triangles.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The quad's corner in the target's unit square (a vertex buffer rather than
// gl_VertexIndex, which not every driver's compiler takes).
layout(location = 0) in vec2 corner;

layout(location = 0) out vec2 texcoord;

void main()
{
	gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
	texcoord = corner;
}
