// zedBSD browser: one pixel of a video drawn from the two planes of its
// picture, luma (R8) and interleaved Cb and Cr (R8G8), with no rounded clip
// (video-round.frag draws one cut by a rounded clip).  The video covers a
// pixel by the area of the pixel square its rectangle overlaps, as an image
// does.  The place read is the pixel's centre in the luma plane's texels, held
// within them; chroma is sited at the left of each pair of luma columns and
// between each pair of rows, and read bilinearly.  The colour is converted
// after the filtering, clamped, and goes out premultiplied by its share.  No
// loop, early return, gl_FragCoord or texelFetch, which some GPUs' compilers
// do not take.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

layout(set = 0, binding = 0) uniform sampler2D luma_plane;
layout(set = 0, binding = 1) uniform sampler2D chroma_plane;

layout(push_constant) uniform Video {
	vec4 target;
	vec4 rect;
	vec4 source;
	vec4 clip;
	vec4 radius;
	vec4 luma;
	vec4 chroma;
} video;

layout(location = 0) noperspective in vec2 pixel_position;

layout(location = 0) out vec4 color;

void main()
{
	// A quarter of a pixel more, so that the floor of a centre that lands on a
	// whole number (in a picture drawn shrunk) does not fall a pixel short.
	vec2 pixel = floor(pixel_position + 0.25);
	vec2 size = video.target.zw;
	vec2 overlap = clamp(min(video.rect.zw, pixel + 1.0) - max(video.rect.xy, pixel), 0.0, 1.0);
	float edge = overlap.x * overlap.y;

	// The place in the luma plane, and in the chroma plane of pairs.  A
	// picture turned a quarter turn or three is read down its columns: source
	// is then the rows' first.
	vec2 at = mix(pixel + 0.5, pixel.yx + 0.5, video.luma.w);
	vec2 place = clamp((at - video.source.xy) * video.source.zw, vec2(0.5), size - 0.5);
	vec2 pairs = floor((size + 1.0) * 0.5);
	vec2 pair = clamp(vec2(place.x * 0.5 + 0.25, place.y * 0.5), vec2(0.5), pairs - 0.5);

	// YCbCr to RGB.
	float y = texture(luma_plane, place / size).r;
	vec2 c = texture(chroma_plane, pair / pairs).rg - 128.0 / 255.0;
	float light = video.luma.x * (y - video.luma.y);
	vec3 rgb = vec3(light + video.chroma.x * c.y, light + video.chroma.y * c.x + video.chroma.z * c.y, light + video.chroma.w * c.x);
	rgb = clamp(rgb, 0.0, 1.0);

	float share = edge * video.luma.z;
	color = vec4(rgb * share, share);
}
