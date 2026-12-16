#version 450
// vkstage geometry: one point becomes a quad of 16 x 16 pixels (0.25 either side in a 64-pixel image) in the point's colour.
layout(points) in;
layout(triangle_strip, max_vertices = 4) out;
layout(location = 0) in vec4 shade[];
layout(location = 0) out vec4 shade_out;
void main() {
	vec4 centre = gl_in[0].gl_Position;
	gl_Position = centre + vec4(-0.25, -0.25, 0.0, 0.0);
	shade_out = shade[0];
	EmitVertex();
	gl_Position = centre + vec4(0.25, -0.25, 0.0, 0.0);
	shade_out = shade[0];
	EmitVertex();
	gl_Position = centre + vec4(-0.25, 0.25, 0.0, 0.0);
	shade_out = shade[0];
	EmitVertex();
	gl_Position = centre + vec4(0.25, 0.25, 0.0, 0.0);
	shade_out = shade[0];
	EmitVertex();
	EndPrimitive();
}
