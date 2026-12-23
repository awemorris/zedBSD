// zedBSD browser: colors one pixel of a plain rectangle (paint/vulkan.c's
// short way): every pixel the quad touches is covered whole, so the color goes
// out premultiplied by its alpha as the display shader writes it.  An opaque one
// is drawn without blending, a see-through one blended as the display shader's.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450

layout(location = 1) flat in vec4 item_color;

layout(location = 0) out vec4 color;

void main()
{
	color = vec4(item_color.rgb * item_color.a, item_color.a);
}
