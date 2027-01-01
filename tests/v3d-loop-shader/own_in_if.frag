#version 450
// A loop in a condition, left early by some fragments, whose body has locals of its own beside one read after both.
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
layout(location = 0) in vec4 v;
layout(location = 0) out vec4 color;

void main()
{
	vec3 sum = vec3(0.25);
	float last = 0.5;

	if (v.x > 0.0)
	{
		for (int i = 0; i < 6; i++)
		{
			vec3 own = v.yzw * float(i) + vec3(0.125);
			float edge = own.x + own.y;
			if (edge > 0.75)
				break;
			for (int p = 0; p < 2; p++)
			{
				vec3 inner = own * 0.5 + vec3(float(p));
				sum += inner * 0.125;
			}
			own = own * own + sum;
			last = own.z - edge;
		}
		sum.x += last;
	}
	color = vec4(sum * 0.5, last);
}
