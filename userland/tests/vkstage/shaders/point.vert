#version 450
// vkstage geometry: the point's position and colour, passed on to the geometry shader.
layout(location = 0) in vec3 position;
layout(location = 1) in vec4 colour;
layout(location = 0) out vec4 shade;
void main() { gl_Position = vec4(position, 1.0); shade = colour; }
