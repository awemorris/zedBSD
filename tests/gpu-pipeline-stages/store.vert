#version 450
/* A vertex shader whose work is its stores (the form transform feedback takes): a record per vertex, and the position. */
layout(location = 0) in vec2 corner;
layout(location = 0) out vec4 place;
layout(set = 0, binding = 0, std430) buffer Records {
	vec4 records[];
};

void main()
{
	place = vec4(corner, 0.0, 1.0);
	records[gl_VertexIndex] = place;
	gl_Position = place;
}
