// zedBSD browser: colors one pixel of a plain opaque rectangle (paint/vulkan.c's
// measuring mode): every pixel the quad touches is covered whole, so the item's
// color is the pixel's, and the pipeline does not blend.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

layout(location = 1) flat in vec4 item_color;

layout(location = 0) out vec4 color;

void main()
{
	color = item_color;
}
