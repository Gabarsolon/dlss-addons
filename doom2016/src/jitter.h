// Shared by both cores: how far the add-on moves the scene's viewport this frame, in render pixels.
#pragma once

namespace jitter {
inline float halton(unsigned index, unsigned base)
{
	float f = 1.0f, r = 0.0f;
	for (; index; index /= base) { f /= base; r += f * (index % base); }
	return r;
}
// The game's own 8 positions in TSSAA (8TX). TAA (1TX) has none, so there the add-on supplies them.
constexpr float kGame[8][2] = { { 3 / 18.0f, 0 }, { -3 / 18.0f, 0.25f }, { 7 / 18.0f, -0.25f }, { 1 / 18.0f, 0.375f },
	{ -5 / 18.0f, -0.125f }, { 5 / 18.0f, 0.125f }, { -1 / 18.0f, -0.375f }, { -7 / 18.0f, 0.4375f } };
// still: the game does not jitter by itself. more: a small extra step after each round of 8. Never beyond half a pixel.
inline void shift(unsigned frame, bool still, bool more, float out[2])
{
	out[0] = still ? kGame[frame % 8][0] : 0; out[1] = still ? kGame[frame % 8][1] : 0;
	if (!more) return;
	const unsigned round = frame / 8 % 4;
	out[0] += (halton(round, 3) - 0.5f) / 9.0f; out[1] += (halton(round, 2) - 0.5f) / 8.0f;
}
// Frames in a row in which the game's own jitter was zero. One of its 8 positions is never zero in both axes.
inline unsigned count_still(unsigned before, const float own[2])
{
	return own[0] < 1e-3f && own[0] > -1e-3f && own[1] < 1e-3f && own[1] > -1e-3f ? before + 1 : 0;
}
}
