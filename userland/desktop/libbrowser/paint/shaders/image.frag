// zedBSD browser: an image drawn the short way (image.vert): the texel under
// each pixel's centre, held within the image, times the image's alpha.  The
// same pixels as display.frag's for such an image with no rounded clip.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

// The atlas, or the image's own texture.
layout(set = 0, binding = 0) uniform sampler2D glyphs;

layout(location = 0) noperspective in vec2 pixel_position;
layout(location = 1) flat in vec4 item_source;
layout(location = 2) flat in vec4 item_place;
layout(location = 3) flat in vec3 item_reach;

layout(location = 0) out vec4 color;

void main()
{
	vec2 place = (floor(pixel_position) + 0.5 - item_source.xy) * item_source.zw;

	place = clamp(place, vec2(0.5), item_reach.xy);
	color = texture(glyphs, (item_place.xy + place) / item_place.zw) * item_reach.z;
}
