// zedBSD browser: places the quad of a video drawn from its planes
// (paint/video-gpu.c).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The target's size and the luma plane's (xy and zw); the video's rectangle in
// pixels cut to its clip; its uncut left and top with its texels to a pixel;
// the rounded clip and its corners' radii (both zero without one); the luma
// scale and offset with the opacity (x, y, z), and w, 1 for a picture read
// down its columns (turned a quarter turn or three); and the chroma coefficients
// (red by Cr, green by Cb, green by Cr, blue by Cb).  The fragment shaders
// declare the same block.
layout(push_constant) uniform Video {
	vec4 target;
	vec4 rect;
	vec4 source;
	vec4 clip;
	vec4 radius;
	vec4 luma;
	vec4 chroma;
} video;

// The corner of the unit square, from the vertex buffer (no gl_VertexIndex,
// which i915's native compiler does not take).
layout(location = 0) in vec4 corner;

// The position in pixels, as display.vert gives it.
layout(location = 0) noperspective out vec2 pixel_position;

void main()
{
	// The quad covers every pixel the rectangle touches, so that the fragment
	// shader weighs a partly covered edge pixel.
	vec2 position = mix(floor(video.rect.xy), ceil(video.rect.zw), corner.xy);

	gl_Position = vec4(position / video.target.xy * 2.0 - 1.0, 0.0, 1.0);
	pixel_position = position;
}
