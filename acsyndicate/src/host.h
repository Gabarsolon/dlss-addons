// What the loader (the ReShade add-on) and the hot swappable core share.
// Changing this file or loader.cpp needs a game restart; core.cpp does not.
#pragma once
#include <d3d11.h>
#include <cstdint>

// Render width of a preset.
inline int preset_width(int screen_width, int preset)
{
	const float factors[] = { 1.0f, 1.5f, 1.724f, 2.0f, 3.0f };
	return static_cast<int>(screen_width / factors[preset] + 0.5f);
}

struct Host
{
	wchar_t dir[MAX_PATH];
	unsigned long long frame;
	int enabled, sign; // overlay settings, kept across swaps
	float sharpness;
	// 0: preset (index + 1, 0 none), 1: count of preset choices made, 2-3: screen
	// size, 4-5: the game's resolution setting as the core reads it (5 negative while a
	// switch is under way), 6: DLSS
	// model (render preset number, 0 default),
	// 7: extra jitter + 1 (1 off, 2 small, 3 full pixel; 0 not set)
	float extra[8];
	// written by the core
	unsigned long long last_eval;
	unsigned width, height;
	int failed;
};

using core_draw_fn = bool (*)(ID3D11DeviceContext *, uint32_t, Host *);
using core_clear_depth_fn = void (*)(ID3D11Resource *, int);
using core_stop_fn = void (*)();
// Optional in older development cores; leaves the Host layout unchanged.
using core_set_hotkeys_fn = void (*)(bool);
// the game bound pixel shader samplers (the loader may be older and not call it)
using core_samplers_fn = void (*)(ID3D11DeviceContext *, uint32_t, uint32_t, ID3D11SamplerState *const *);

#ifdef ACS_SINGLE
// The release is one DLL: the loader calls the core directly.
extern "C" bool core_draw(ID3D11DeviceContext *, uint32_t, Host *);
extern "C" void core_samplers(ID3D11DeviceContext *, uint32_t, uint32_t, ID3D11SamplerState *const *);
extern "C" void core_clear_depth(ID3D11Resource *, int);
extern "C" void core_stop();
extern "C" void core_set_hotkeys(bool);
extern "C" void core_start(HMODULE);
extern "C" void core_shader(uint64_t, uint32_t, const void *, size_t);
extern "C" void core_set_character_motion(bool);
extern "C" void core_set_vehicle_motion(bool);
extern "C" void core_set_video_vsr(bool, unsigned);
extern "C" bool core_has_video_vsr();
#endif
