#version 450
// Seven storage buffers read by a fragment, then a uniform block at a computed index; the answer is the colour and a word of an eighth buffer.
layout(set = 0, binding = 0, std430) readonly buffer B0 { uint b0[]; };
layout(set = 0, binding = 1, std430) readonly buffer B1 { uint b1[]; };
layout(set = 0, binding = 2, std430) readonly buffer B2 { uint b2[]; };
layout(set = 0, binding = 3, std430) readonly buffer B3 { uint b3[]; };
layout(set = 0, binding = 4, std430) readonly buffer B4 { uint b4[]; };
layout(set = 0, binding = 5, std430) readonly buffer B5 { uint b5[]; };
layout(set = 0, binding = 6, std430) readonly buffer B6 { uint b6[]; };
layout(set = 0, binding = 7, std430) writeonly buffer Out { uint o[]; };
layout(set = 0, binding = 8, std140) uniform U { uvec4 u[64]; } block;
layout(location = 0) out uint color;
void main() {
	uvec2 pixel = uvec2(gl_FragCoord.xy);
	uint p = pixel.y * 64u + pixel.x;
	uint v = b0[p];
	v = v * 31u + b1[p];
	v = v * 31u + b2[p];
	v = v * 31u + b3[p];
	v = v * 31u + b4[p];
	v = v * 31u + b5[p];
	v = v * 31u + b6[p];
	v ^= block.u[p & 63u].y;
	color = v;
	o[p] = v;
}
