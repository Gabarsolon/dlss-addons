// Camera projection and inverse transforms; no game code or GPU readback.
#pragma once

void shift_camera_inverse(float *v, float x, float y)
{
	const float clip_x = -2.0f * x * v[128], clip_y = 2.0f * y * v[129];
	for (unsigned row = 23; row <= 30; ++row)
		v[row * 4 + 3] += v[row * 4] * clip_x + v[row * 4 + 1] * clip_y;
}

void shift_camera_projection(float *v, float x, float y)
{
	const float clip_x = 2.0f * x * v[128], clip_y = -2.0f * y * v[129];
	for (unsigned start : { 10u, 14u, 18u })
		for (unsigned column = 0; column < 4; ++column)
		{
			v[start * 4 + column] += clip_x * v[(start + 3) * 4 + column];
			v[(start + 1) * 4 + column] += clip_y * v[(start + 3) * 4 + column];
		}
	shift_camera_inverse(v, x, y);
}

void shift_temporal_motion(float *v, float x, float y, unsigned width, unsigned height)
{
	const float clip_x = 2.0f * x / width, clip_y = -2.0f * y / height;
	for (unsigned column = 0; column < 4; ++column)
	{
		v[32 + column] += clip_x * v[44 + column];
		v[36 + column] += clip_y * v[44 + column];
	}
}

void shift_ao_camera(float *v, float x, float y)
{
	// ViewXY = depth * (uv * scale + bias). Geometry jitter shifts uv;
	// offset the ray bias to recover the same point on the visible surface.
	v[10] -= x * v[6] * v[8];
	v[11] -= y * v[7] * v[9];
}
