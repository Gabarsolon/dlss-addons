// Watch Dogs (2014) DLAA / DLSS (ReShade add-on, D3D11).
// Replaces Temporal SMAA with DLSS. SR resolves after post processing, before
// the HUD; Windy City also uses that placement for native DLAA so late emissive
// draws get filtered. Base-game DLAA retains the original early placement.
// The game does not jitter its camera, so scene geometry is rasterised with a
// sub-pixel viewport offset instead. Motion vectors come from the game's velocity
// buffer, with camera reprojection where no object velocity was written.
// Requires the in-game anti-aliasing option set to Temporal SMAA.
// F8: DLSS on/off. F9: cycle the jitter sign mode. Log: wddlss.log.

#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "headlight_shadows.h"
#ifdef WDDLSS_DEV
#include "dev_api.h"
#endif

using namespace reshade::api;

namespace {

// ReShade also reports the Direct3D 12 work of other tools in the process
// (OptiScaler runs DLSS, FSR or neural rendering on its own D3D12 device). Those
// command lists are not D3D11 contexts and must be left alone.
bool is_d3d11(device *device)
{
	return device->get_api() == device_api::d3d11;
}


constexpr uint32_t kResolveHash = 0x3b0f9412;  // Temporal SMAA resolve
constexpr uint32_t kResolveNoHistoryHash = 0x679f923e; // the variant used when upscaling
// History-free scene-transition variant, captured after leaving the motel.
// It retains depth/colour/velocity at t0/t1/t2 and the same cb0/cb1 layout.
constexpr uint32_t kResolveTransitionHash = 0xe7dd353d;
constexpr uint32_t kCopyBackHash = 0xbb902126; // gamma decode of the history into the colour target
constexpr uint32_t kSmaaBlendHash = 0x1a091913; // last pass of the spatial SMAA after tonemapping
constexpr uint32_t kFinalHash = 0xd7160b9a;    // copy of the finished frame to the back buffer
constexpr uint32_t kDofHash = 0xe5da6ffc;      // depth of field composite
constexpr uint32_t kDofDownHash = 0xfc0ef966;  // depth of field: downsample of the scene before the blur
constexpr uint32_t kWindyBloomDownHash = 0x16342df3; // mod bloom extraction, after the DOF composite
// The Fall of Windy City II (1.3.0) ships its own shaders, so these passes have
// other hashes there. They are mapped back to the game's own here. Matched by
// where they sit in the frame and by what they read (captured with the mod); the
// no-history variant is the one with the same constant buffers as the mod's
// resolve, not yet seen running.
struct ModHash
{
	uint32_t mod, game;
};
constexpr ModHash kWindyCity2[] = {
	{ 0x7578f72b, kResolveHash }, { 0x04eac8ec, kResolveNoHistoryHash }, { 0x2ec91346, kCopyBackHash },
	{ 0xe67262a3, kSmaaBlendHash }, { 0xd5cfbbc3, kFinalHash }, { 0x02af6804, kDofHash }, { 0xe7d05e07, kDofDownHash },
	// SR uses the filtered sampler variant. Without this, HUD draws go into
	// g_ui but the game's last pass still shows the unresolved low-res frame.
	{ 0x681fca95, kFinalHash },
};

uint32_t game_hash(uint32_t hash)
{
	for (const ModHash &entry : kWindyCity2)
		if (entry.mod == hash)
			return entry.game;
	return hash;
}

// The RenoDX HDR add-on replaces the game's full scale output shader with this
// one (hash of the replacement). Below full scale the game ends with kFinalHash
// instead, which RenoDX leaves alone, so its HDR output step has to be put there.
constexpr uint32_t kRenodxFinalHash = 0xdbb1e269;
// Output shaders built with the local Windy City II RenoDX compatibility port.
constexpr uint32_t kRenodxRebuiltFinalHash = 0xefaf0372;
constexpr uint32_t kRenodxWindyFinalHash = 0xb5990d20;
constexpr uint32_t kUiFlag = 1;                // pseudo hash: shader of the FireUi HUD system
constexpr uint32_t kProjectsFlag = 2;          // pseudo hash: vertex shader that places world geometry
constexpr uint32_t kUiMaskFlag = 3;            // pseudo hash: HUD shader that cuts itself by a screen mask
constexpr uint32_t kGridGradientFlag = 4;      // world grid drawn over the scene by the pause effect
constexpr UINT kUiConstants = 21;              // registers of the HUD's constant buffer

// Engine render scale: config object found through a global of Disrupt_b64.dll.
// Addresses belong to one build of that DLL; the vtable check tells them apart.
struct ConfigBuild { uintptr_t global, vtable; };
constexpr ConfigBuild kConfigBuilds[] = {
	{ 0x3b5c8b0, 0x2e68f80 }, // linked 2019-05-06
	{ 0x3a5c3d8, 0x2ddcb30 }, // linked 2014-10-08
};
constexpr uintptr_t kConfigFactor = 0x5c;
constexpr int kQualities = 5;
const float kQualityFactors[] = { 1.0f, 1.5f, 1.724f, 2.0f, 3.0f };
const char *const kQualityNames[] = { "DLAA (100%)", "Quality (67%)", "Balanced (58%)", "Performance (50%)", "Ultra Performance (33%)" };

std::mutex g_shader_mutex; // never held across a D3D call
std::unordered_map<uint64_t, uint32_t> g_shaders;

std::wstring g_dir;
std::wstring g_ngx_data_dir;
FILE *g_log = nullptr;
#ifdef WDDLSS_DEV
FILE *g_trace = nullptr;
bool g_trace_requested = false;
std::unordered_map<uint64_t, uint32_t> g_raw_shaders;
std::unordered_map<uint32_t, std::vector<uint8_t>> g_shader_bytecode;
std::unordered_set<uint32_t> g_dumped_shaders;
bool g_hdr_capture_armed = false;
ID3D11Resource *g_hdr_capture_target = nullptr;
unsigned g_sequence_frames = 0;
uint64_t g_sequence_deadline = 0;
uint64_t g_sequence_ui_frame = ~uint64_t(0);
FILE *g_sequence_log = nullptr;
#endif

ID3D11Device *g_device = nullptr;
NVSDK_NGX_Parameter *g_params = nullptr;
NVSDK_NGX_Handle *g_feature = nullptr;
ID3DDeviceContextState *g_clean_state = nullptr;
ID3D11ComputeShader *g_inputs_shader = nullptr, *g_sharpen_shader = nullptr, *g_convert_shader = nullptr;
ID3D11Buffer *g_sharpen_constants = nullptr;

struct Texture
{
	ID3D11Texture2D *resource = nullptr;
	ID3D11ShaderResourceView *srv = nullptr;
	ID3D11UnorderedAccessView *uav = nullptr;
};
Texture g_motion, g_depth, g_output, g_final;
Texture g_low_color, g_high_color; // upscaling: DLSS input and sharpened output, 8 bit
Texture g_clean;                   // the HDR frame without invalid values
ID3D11PixelShader *g_hdr_final = nullptr, *g_restore_ps = nullptr, *g_swapped_ps = nullptr;
ID3D11ComputeShader *g_linear_shader = nullptr, *g_encode_shader = nullptr;
ID3D11ComputeShader *g_display_exposure_shader = nullptr;
bool g_hdr_frames = false; // the finished frame is 16 bit (RenoDX)
ID3D11ComputeShader *g_mask_shader = nullptr;
ID3D11Buffer *g_mask_scratch = nullptr, *g_mask_constants = nullptr, *g_mask_scale = nullptr;
ID3D11UnorderedAccessView *g_mask_uav = nullptr;
ID3D11Buffer *g_restore_constants = nullptr;
bool g_restore_constants_pending = false;
ID3D11ComputeShader *g_clean_shader = nullptr;
ID3D11Texture2D *g_edge_column = nullptr, *g_edge_row = nullptr;
UINT g_width = 0, g_height = 0;         // render size
UINT g_out_width = 0, g_out_height = 0; // DLSS output size
UINT g_screen_width = 0, g_screen_height = 0;

bool g_upscaling = false;        // the engine renders below the screen size
bool g_composed = false;         // this frame has been upscaled
uint64_t g_inputs_frame = ~0ull; // frame whose motion and depth are ready

// Full size target the HUD is redirected into after upscaling.
ID3D11Texture2D *g_ui = nullptr, *g_ui_depth = nullptr;
ID3D11RenderTargetView *g_ui_rtv[2] = {}; // unorm, srgb
ID3D11ShaderResourceView *g_ui_srv[2] = {};
ID3D11DepthStencilView *g_ui_dsv = nullptr;
ID3D11Resource *g_ui_source = nullptr; // the game's low resolution target, compared by address
D3D11_VIEWPORT g_ui_viewport = {};     // last viewport and scissor already scaled
D3D11_RECT g_ui_scissor = {};
bool g_failed = false;

bool g_enabled = true;
bool g_hotkeys_enabled = true;
unsigned g_model = 0, g_created_model = ~0u;
constexpr unsigned kModels[] = { 0, 10, 11, 12, 13, 5 };
const char *const kModelNames[] = { "Default", "J (transformer)", "K (transformer)", "L", "M", "E (legacy)" };
int g_jitter_mode = 0;
float g_sharpness = 0.0f;
float g_jitter_strength = 1.0f;
float g_mip_offset = -0.5f; // added to log2(render / screen)

// The engine's shaders turn depth back into positions with unjittered matrices.
// While the geometry is jittered they get a copy of the depth with the jitter
// removed, or slanted surfaces shadow themselves.
bool g_fix_depth = true;
bool g_dof = true; // the game has no option for its depth of field
bool g_depth_dirty = true;
int g_quality = -1; // preset chosen in the add-on, -1: leave the game's
bool g_quality_applied = false;
bool g_dof_stable = true, g_dof_bound = false;
std::atomic_bool g_windy_city2 = false;
bool g_windy_dof_stable = false; // separate opt-in: accumulation ghosts with this mod
bool g_windy_lights_stable = false; // accumulate slow highlights only in blur/glow inputs
ID3D11ComputeShader *g_dof_shader = nullptr;
ID3D11ShaderResourceView *g_dof_original = nullptr, *g_dof_replacement = nullptr;
struct BlurHistory
{
	Texture colour[2], depth[2];
	UINT width = 0, height = 0;
	uint64_t frame = 0;
	int index = 0;
	bool far_only = false, pause_grid = false;
	float jitter_x = 0.0f, jitter_y = 0.0f;
};
BlurHistory g_dof_history, g_bloom_history;
Texture g_depth_copy;
ID3D11ComputeShader *g_depth_shader = nullptr;
ID3D11VertexShader *g_ui_depth_vs = nullptr;
ID3D11PixelShader *g_ui_depth_ps = nullptr;
ID3D11DepthStencilState *g_ui_depth_state = nullptr;
std::unordered_map<uint64_t, uint32_t> g_depth_slots; // shader -> texture slots named after depth
struct Swapped { bool compute; UINT slot; ID3D11ShaderResourceView *original; };
std::vector<Swapped> g_swapped;
constexpr int kJitterModes = 5;
const char *const kJitterModeNames[kJitterModes] = { "Normal", "Flip X", "Flip Y", "Flip X and Y", "Off" };

ID3D11Resource *g_scene_depth = nullptr; // compared by address only
ID3D11ComputeShader *g_stretch_shader = nullptr; // for frames without a 3D scene
ID3D11SamplerState *g_linear = nullptr;

// Copies of the game's samplers with a negative mip bias, used while it renders
// the scene below screen size so textures keep their full resolution detail.
std::unordered_map<ID3D11SamplerState *, ID3D11SamplerState *> g_biased, g_originals;
float g_bias = 0.0f;
bool g_bias_bound = false;
ID3D11ShaderResourceView *g_restore_srv = nullptr;
float g_jitter_x = 0.0f, g_jitter_y = 0.0f; // viewport offset of the current frame, pixels
uint32_t g_phase = 0;
uint64_t g_frame = 0, g_last_resolve_frame = 0, g_last_eval_frame = 0;
bool g_resolved = false;  // this frame's resolve has run
bool g_last_resolve_no_history = false;
Texture g_game_exposure, g_neutral_exposure;
uint64_t g_game_exposure_frame = ~uint64_t(0);
bool g_created_external_exposure = false;
bool g_created_late_resolve = false;
bool g_skip_copy = false; // DLSS wrote the colour target, drop the game's copy back
bool g_reset = true;
bool g_pause_grid = false, g_pause_grid_seen = false;
uint32_t g_jittered_draws = 0, g_last_jittered_draws = 0;

void log_line(const char *format, ...)
{
	if (g_log == nullptr)
		return;
	va_list args;
	va_start(args, format);
	vfprintf(g_log, format, args);
	va_end(args);
	fputc('\n', g_log);
	fflush(g_log);
}

template <typename T> void release(T *&object)
{
	if (object != nullptr)
		object->Release();
	object = nullptr;
}

void release(Texture &texture)
{
	release(texture.uav);
	release(texture.srv);
	release(texture.resource);
}

void release_ui()
{
	for (int i = 0; i < 2; ++i)
	{
		release(g_ui_rtv[i]);
		release(g_ui_srv[i]);
	}
	release(g_ui_dsv);
	release(g_ui_depth);
	release(g_ui);
}

// Camera maths copied from the game's resolve shader. Velocity there is
// current UV minus previous UV; DLSS wants previous minus current, in pixels.
const char kInputsSource[] = R"(
cbuffer Viewport : register(b0) { float4 V[34]; };
cbuffer Antialias : register(b1) { float4 Params0; float4 Params1; };
Texture2D<float> Depth : register(t0);
Texture2D<float2> Velocity : register(t2);
RWTexture2D<float2> Motion : register(u0);
RWTexture2D<float> DepthOut : register(u1);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	uint2 size;
	Motion.GetDimensions(size.x, size.y);
	if (any(id.xy >= size))
		return;

	// The last column and row may be unrendered, see fill_edges.
	const int3 source = int3(min(id.xy, size - 2), 0);
	const float depth = Depth.Load(source);
	DepthOut[id.xy] = depth;

	float2 velocity = Velocity.Load(source);
	if (velocity.x > 1.0)
		velocity.x -= 2.0;
	if (velocity.y == -1.0)
	{
		const float2 uv = (id.xy + 0.5) / size;
		const float distance = Params1.y / (depth - Params1.x);
		const float4 view = float4((uv * Params0.xy + Params0.zw) * distance, -distance, 1.0);
		const float4 world = float4(dot(view, V[27]), dot(view, V[28]), dot(view, V[29]), 1.0);
		const float3 clip = float3(dot(world, V[30]), dot(world, V[31]), dot(world, V[33]));
		velocity = uv - (clip.xy / clip.z * float2(0.5, -0.5) + 0.5);
	}
	Motion[id.xy] = -velocity * float2(size);
}
)";

// When upscaling, depth of field runs before DLSS, on the jittered low resolution
// scene: lamps smaller than a pixel then blur into discs that change size every
// frame. Its blur gets this accumulation instead; the sharp image is untouched.
// History is dropped where the depth no longer matches (something moved away or
// in front), clamped to the neighbourhood and given up quickly during motion.
const char kDofStableSource[] = R"(
cbuffer Constants : register(b0) { float2 JitterDelta; float Reset; float FarOnly; };
Texture2D<float4> Source : register(t0);
Texture2D<float2> Motion : register(t1);
Texture2D<float4> History : register(t2);
Texture2D<float> Depth : register(t3);
Texture2D<float> HistoryNear : register(t4);
SamplerState Linear : register(s0);
RWTexture2D<float4> Target : register(u0);
RWTexture2D<float> TargetNear : register(u1);

float4 Finite(float4 c) { return any(isnan(c)) || any(isinf(c)) ? 0.0 : c; }

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	float2 size;
	Target.GetDimensions(size.x, size.y);
	if (any(id.xy >= uint2(size)))
		return;
	// History stays in the current frame's jittered pixel grid. Reproject the
	// previous grid by its jitter difference instead of unjittering only the
	// blur input while the sharp scene still contains the viewport offset.
	const float2 centre = id.xy + 0.5;
	const float4 now = Finite(Source.SampleLevel(Linear, centre / size, 0));
	const float2 motion = Motion[id.xy];
	const float2 before = centre + motion + JitterDelta;
	// 1 - depth: 0 for the sky, growing as things get closer
	const int2 last = int2(size) - 1;
	const float near = 1.0 - Depth.Load(int3(id.xy, 0));
	TargetNear[id.xy] = near;
	float lowest = near, highest = near;
	for (int v = -1; v <= 1; ++v)
		for (int u = -1; u <= 1; ++u)
		{
			const float n = 1.0 - Depth.Load(int3(clamp(int2(id.xy) + int2(u, v) * 2, int2(0, 0), last), 0));
			lowest = min(lowest, n);
			highest = max(highest, n);
		}
	const float was = HistoryNear.Load(int3(clamp(int2(before), int2(0, 0), last), 0));
	// the margin keeps far lamps against the sky, where depth itself flickers
	if (Reset > 0.5 || any(before < 0.0) || any(before > size) ||
		was > highest * 1.3 + 0.002 || was < lowest / 1.3 - 0.002)
	{
		Target[id.xy] = now;
		return;
	}
	if (FarOnly > 0.5)
	{
		// Cover the visible street/shop lights too, not only lamps beyond 50m.
		// The previous .005/.5 gates rejected those lights in both DOF and
		// bloom. This affects only the blur/glow input, never sharp scene colour.
		const float speed = length(motion);
		const float4 history = Finite(History.SampleLevel(Linear, before / size, 0));
		const float peak = max(max(now.r, max(now.g, now.b)), max(history.r, max(history.g, history.b)));
		if (near > 0.05 || speed > 0.5 || peak < 0.05)
		{
			Target[id.xy] = now;
			return;
		}
		// A subpixel lamp can miss every sample this frame. Clamping history
		// to that frame's dark neighbourhood would erase the very light being
		// stabilized. Depth and motion gate this persistence instead.
		const float weight = lerp(0.15, 0.65, saturate(speed / 0.5));
		Target[id.xy] = float4(lerp(max(history.rgb, 0.0), max(now.rgb, 0.0), weight), now.a);
		return;
	}
	float3 lo = now.rgb, hi = now.rgb;
	for (int y = -1; y <= 1; ++y)
		for (int x = -1; x <= 1; ++x)
		{
			const float3 c = Finite(Source.SampleLevel(Linear, (centre + float2(x, y) * 1.5) / size, 0)).rgb;
			lo = min(lo, c);
			hi = max(hi, c);
		}
	const float3 history = clamp(Finite(History.SampleLevel(Linear, before / size, 0)).rgb, lo * 0.6, hi * 1.7 + 0.005);
	const float weight = lerp(0.1, 0.6, saturate(length(Motion[id.xy]) / 3.0));
	Target[id.xy] = float4(lerp(history, now.rgb, weight), now.a);
}
)";

// AMD's RCAS filter on the DLSS output, in a reversibly tonemapped space because
// the image is HDR. With sharpness 0 it only copies and sets alpha to 1.
const char kSharpenSource[] = R"(
cbuffer Constants : register(b0) { float Sharpness; float3 Padding; };
Texture2D<float4> Source : register(t0);
RWTexture2D<float4> Target : register(u0);

float3 Load(int2 p, int2 size)
{
	float3 c = max(Source.Load(int3(clamp(p, int2(0, 0), size - 1), 0)).rgb, 0.0);
	return c / (1.0 + max(c.r, max(c.g, c.b)));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	int2 size;
	Source.GetDimensions(size.x, size.y);
	int2 p = int2(id.xy);
	if (any(p >= size))
		return;
	if (Sharpness <= 0.0)
	{
		Target[p] = float4(max(Source.Load(int3(p, 0)).rgb, 0.0), 1.0);
		return;
	}
	float3 e = Load(p, size);
	float3 b = Load(p + int2(0, -1), size);
	float3 d = Load(p + int2(-1, 0), size);
	float3 f = Load(p + int2(1, 0), size);
	float3 h = Load(p + int2(0, 1), size);
	float3 lo = min(b, min(d, min(f, h)));
	float3 hi = max(b, max(d, max(f, h)));
	float3 hitLo = min(lo, e) / max(4.0 * hi, 1e-5);
	float3 hitHi = (1.0 - max(hi, e)) / min(4.0 * lo - 4.0, -1e-5);
	float3 limit = max(-hitLo, hitHi);
	float lobe = max(-0.1875, min(max(limit.r, max(limit.g, limit.b)), 0.0)) * Sharpness;
	float3 c = saturate((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0));
	Target[p] = float4(c / max(1.0 - max(c.r, max(c.g, c.b)), 1e-4), 1.0);
}
)";

// The game's tonemapped frame into a texture DLSS accepts. The last column and
// row may be unrendered, see fill_edges.
const char kConvertSource[] = R"(
Texture2D<float4> Source : register(t0);
RWTexture2D<unorm float4> Target : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	uint2 size;
	Target.GetDimensions(size.x, size.y);
	if (any(id.xy >= size))
		return;
	Target[id.xy] = float4(Source.Load(int3(min(id.xy, size - 2), 0)).rgb, 1.0);
}
)";

const char kStretchSource[] = R"(
Texture2D<float4> Source : register(t0);
SamplerState Linear : register(s0);
RWTexture2D<unorm float4> Target : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	uint2 size;
	Target.GetDimensions(size.x, size.y);
	if (any(id.xy >= size))
		return;
	Target[id.xy] = Source.SampleLevel(Linear, (id.xy + 0.5) / size, 0);
}
)";

// The game's resolve also removed negative and NaN colours. Without it they reach
// DLSS and the bloom chain, which spreads one bad pixel into dark rectangles.
// max and min return the other operand for NaN.
const char kCleanSource[] = R"(
Texture2D<float4> Source : register(t0);
RWTexture2D<float4> Target : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	uint2 size;
	Target.GetDimensions(size.x, size.y);
	if (any(id.xy >= size))
		return;
	Target[id.xy] = float4(min(max(Source.Load(int3(id.xy, 0)).rgb, 0.0), 65000.0), 1.0);
}
)";

// Some HUD shaders discard pixels covered in a mask of the 3D frame, looked up as
// (SV_Position - (viewport - mask) / 2) / mask size. SV_Position is now in screen
// pixels while the constants are in render pixels, so the constants are rescaled.
const char kMaskSource[] = R"(
cbuffer Viewport : register(b0) { float4 V[39]; };
cbuffer FireUi : register(b1) { float4 U[21]; };
cbuffer Scale : register(b2) { float4 ScreenOverRender; };
RWBuffer<float4> Target : register(u0);

[numthreads(21, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	float4 value = U[id.x];
	if (id.x == 3)
	{
		const float2 s = ScreenOverRender.xy;
		value = float4(V[35].xy - s * (V[35].xy - value.xy), value.zw / s);
	}
	Target[id.x] = value;
}
)";

// Image content is shifted by +Jitter, so the surface seen along this pixel's
// unjittered ray is stored at pixel + Jitter. Device depth is linear across a
// plane; the smaller of the two differences keeps edges out of the slope. On a
// line or gap one pixel wide both differences are jumps: extrapolating them
// pushed the gaps in fences past the far plane, so they lost their lighting.
const char kDepthSource[] = R"(
cbuffer Constants : register(b0) { float2 Jitter; float2 Padding; };
Texture2D<float> Depth : register(t0);
RWTexture2D<float> Target : register(u0);

float Load(int2 p, int2 size) { return Depth.Load(int3(clamp(p, int2(0, 0), size - 1), 0)); }
float Slope(float next, float d, float previous)
{
	const float a = next - d, b = d - previous;
	if (a * b < 0.0 && min(abs(a), abs(b)) > 0.25 * max(abs(a), abs(b)))
		return 0.0; // thin feature: no plane to follow
	return abs(a) < abs(b) ? a : b;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	int2 size;
	Target.GetDimensions(size.x, size.y);
	int2 p = int2(id.xy);
	if (any(p >= size))
		return;
	const float d = Load(p, size);
	const float x = Slope(Load(p + int2(1, 0), size), d, Load(p - int2(1, 0), size));
	const float y = Slope(Load(p + int2(0, 1), size), d, Load(p - int2(0, 1), size));
	const float corrected = saturate(d + Jitter.x * x + Jitter.y * y);
	// a surface must never become sky
	Target[p] = d >= 1.0 || corrected >= 1.0 ? d : corrected;
}
)";

// With RenoDX the finished frame is 16 bit linear light, not limited to 1 (its
// output shader applies the display curve itself). DLSS gets it as it is, in HDR
// mode: decoding it a second time pushed the darks below what DLSS can resolve.
// These two passes only drop negative values and set alpha.
const char kLinearSource[] = R"(
Texture2D<float4> Source : register(t0);
RWTexture2D<float4> Target : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	uint2 size;
	Target.GetDimensions(size.x, size.y);
	if (any(id.xy >= size))
		return;
	const float3 c = Source.Load(int3(min(id.xy, size - 2), 0)).rgb;
	Target[id.xy] = float4(min(max(c, 0.0), 65000.0), 1.0);
}
)";

// RenoDX stores its first settings vector at b13: type, peak, game and UI nits.
// Its post-tonemap scene is in 80-nit scRGB units. Normalize DLSS's perception
// to the renderer's diffuse white without changing the displayed scene values.
const char kDisplayExposureSource[] = R"(
cbuffer RenoDX : register(b0) { float4 Settings; };
RWTexture2D<float> Target : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	const bool valid = !any(isnan(Settings)) && !any(isinf(Settings)) &&
		Settings.x >= 0.0 && Settings.x <= 4.0 && Settings.z >= 1.0 && Settings.z <= 10000.0;
	Target[uint2(0, 0)] = valid ? 80.0 / Settings.z : 1.0;
}
)";

const char kEncodeSource[] = R"(
Texture2D<float4> Source : register(t0);
RWTexture2D<float4> Target : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	uint2 size;
	Target.GetDimensions(size.x, size.y);
	if (any(id.xy >= size))
		return;
	Target[id.xy] = float4(max(Source.Load(int3(id.xy, 0)).rgb, 0.0), 1.0);
}
)";

bool create_shader(const char *source, size_t size, ID3D11ComputeShader **shader)
{
	ID3DBlob *code = nullptr, *errors = nullptr;
	HRESULT hr = D3DCompile(source, size, nullptr, nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
	if (SUCCEEDED(hr))
		hr = g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader);
	if (errors != nullptr)
		log_line("shader compile: %s", static_cast<const char *>(errors->GetBufferPointer()));
	release(code);
	release(errors);
	if (FAILED(hr))
		log_line("shader setup failed 0x%08lx", hr);
	return SUCCEEDED(hr);
}

// World markers are drawn among the HUD and depth tested. When upscaling they need
// the scene depth at screen size: one triangle writes it into the HUD's depth buffer.
const char kUiDepthSource[] = R"(
Texture2D<float> Depth : register(t0);
void vs(uint id : SV_VertexID, out float4 position : SV_Position, out float2 uv : TEXCOORD)
{
	uv = float2((id << 1) & 2, id & 2);
	position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float ps(float4 position : SV_Position, float2 uv : TEXCOORD) : SV_Depth
{
	uint2 size;
	Depth.GetDimensions(size.x, size.y);
	return Depth.Load(int3(min(uint2(uv * size), size - 1), 0));
}
)";

bool create_ui_depth_pass()
{
	ID3DBlob *vs = nullptr, *ps = nullptr;
	const size_t size = sizeof(kUiDepthSource) - 1;
	bool ok = SUCCEEDED(D3DCompile(kUiDepthSource, size, nullptr, nullptr, nullptr, "vs", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs, nullptr)) &&
		SUCCEEDED(D3DCompile(kUiDepthSource, size, nullptr, nullptr, nullptr, "ps", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps, nullptr)) &&
		SUCCEEDED(g_device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g_ui_depth_vs)) &&
		SUCCEEDED(g_device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &g_ui_depth_ps));
	D3D11_DEPTH_STENCIL_DESC desc = {};
	desc.DepthEnable = TRUE;
	desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
	desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
	ok = ok && SUCCEEDED(g_device->CreateDepthStencilState(&desc, &g_ui_depth_state));
	release(vs);
	release(ps);
	if (!ok)
		log_line("HUD depth pass setup failed");
	return ok;
}

bool create_texture(Texture &texture, DXGI_FORMAT format, UINT width, UINT height)
{
	release(texture);
	D3D11_TEXTURE2D_DESC desc = {};
	desc.Width = width;
	desc.Height = height;
	desc.MipLevels = desc.ArraySize = 1;
	desc.Format = format;
	desc.SampleDesc.Count = 1;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	return SUCCEEDED(g_device->CreateTexture2D(&desc, nullptr, &texture.resource)) &&
		SUCCEEDED(g_device->CreateShaderResourceView(texture.resource, nullptr, &texture.srv)) &&
		SUCCEEDED(g_device->CreateUnorderedAccessView(texture.resource, nullptr, &texture.uav));
}

bool create_mask_buffers()
{
	D3D11_BUFFER_DESC desc = {};
	desc.ByteWidth = kUiConstants * 16;
	desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	D3D11_UNORDERED_ACCESS_VIEW_DESC view = {};
	view.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	view.Buffer.NumElements = kUiConstants;
	if (FAILED(g_device->CreateBuffer(&desc, nullptr, &g_mask_scratch)) ||
		FAILED(g_device->CreateUnorderedAccessView(g_mask_scratch, &view, &g_mask_uav)))
		return false;
	desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	if (FAILED(g_device->CreateBuffer(&desc, nullptr, &g_mask_constants)))
		return false;
	desc.ByteWidth = 16;
	return SUCCEEDED(g_device->CreateBuffer(&desc, nullptr, &g_mask_scale));
}

bool prepare_ngx_data_directory()
{
	if (!g_ngx_data_dir.empty()) return true;
	const DWORD needed = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
	if (needed == 0) { log_line("NGX data path: LOCALAPPDATA unavailable (Win32 %lu)", GetLastError()); return false; }
	std::wstring path(needed, L'\0');
	const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", path.data(), needed);
	if (length == 0 || length >= needed) return false;
	path.resize(length);
	for (const wchar_t *part : { L"DLSS-addons", L"WatchDogs", L"NGX" })
	{
		path += L"\\"; path += part;
		if (!CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
		{
			log_line("NGX data path: cannot create directory (Win32 %lu)", GetLastError());
			return false;
		}
		const DWORD attributes = GetFileAttributesW(path.c_str());
		if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
	}
	g_ngx_data_dir = path;
	if (g_log == nullptr) g_log = _wfopen((path + L"\\wddlss.log").c_str(), L"a");
	log_line("NGX data path: %ls", path.c_str());
	return true;
}

bool init()
{
	if (g_params != nullptr)
		return true;
	if (!prepare_ngx_data_directory()) return false;
	const bool runtime_present = GetFileAttributesW((g_dir + L"\\nvngx_dlss.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
	log_line("DLSS runtime in game bin: %s", runtime_present ? "present" : "MISSING nvngx_dlss.dll");
	IDXGIDevice *dxgi_device = nullptr;
	if (SUCCEEDED(g_device->QueryInterface(&dxgi_device)))
	{
		IDXGIAdapter *adapter = nullptr;
		if (SUCCEEDED(dxgi_device->GetAdapter(&adapter)))
		{
			DXGI_ADAPTER_DESC desc = {};
			if (SUCCEEDED(adapter->GetDesc(&desc)))
				log_line("D3D11 adapter: %ls vendor=0x%04x device=0x%04x feature_level=0x%x", desc.Description, desc.VendorId, desc.DeviceId, g_device->GetFeatureLevel());
			adapter->Release();
		}
		dxgi_device->Release();
	}

	const wchar_t *paths[] = { g_dir.c_str() };
	NVSDK_NGX_FeatureCommonInfo info = {};
	info.PathListInfo.Path = paths;
	info.PathListInfo.Length = 1;

	NVSDK_NGX_Result result = NVSDK_NGX_D3D11_Init_with_ProjectID(
		"3f8a6c21-5d4e-4b97-a0c3-91e7b2d4f658", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0",
		g_ngx_data_dir.c_str(), g_device, &info);
	log_line("NGX initialize result=0x%08x", result);
	if (NVSDK_NGX_SUCCEED(result))
	{
		result = NVSDK_NGX_D3D11_GetCapabilityParameters(&g_params);
		log_line("NGX capabilities result=0x%08x", result);
	}

	int available = 0;
	if (g_params != nullptr)
	{
		g_params->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
		int needs_driver = 0;
		unsigned driver_major = 0, driver_minor = 0;
		g_params->Get(NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_driver);
		g_params->Get(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &driver_major);
		g_params->Get(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &driver_minor);
		log_line("DLSS driver capability: needs_update=%d minimum=%u.%u", needs_driver, driver_major, driver_minor);
	}
	log_line("NGX init result=0x%08x dlss_available=%d", result, available);

	ID3D11Device1 *device1 = nullptr;
	if (SUCCEEDED(g_device->QueryInterface(&device1)))
	{
		const D3D_FEATURE_LEVEL level = g_device->GetFeatureLevel();
		device1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device1), nullptr, &g_clean_state);
		device1->Release();
	}
	log_line("D3D11.1 context state: %s", g_clean_state ? "ready" : "FAILED");

	D3D11_SAMPLER_DESC linear = {};
	linear.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	linear.AddressU = linear.AddressV = linear.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	linear.ComparisonFunc = D3D11_COMPARISON_NEVER;

	D3D11_BUFFER_DESC buffer = {};
	buffer.ByteWidth = 16;
	buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

	return g_params != nullptr && available && g_clean_state != nullptr &&
		SUCCEEDED(g_device->CreateBuffer(&buffer, nullptr, &g_sharpen_constants)) &&
		create_shader(kInputsSource, sizeof(kInputsSource) - 1, &g_inputs_shader) &&
		create_shader(kConvertSource, sizeof(kConvertSource) - 1, &g_convert_shader) &&
		create_shader(kCleanSource, sizeof(kCleanSource) - 1, &g_clean_shader) &&
		create_shader(kLinearSource, sizeof(kLinearSource) - 1, &g_linear_shader) &&
		create_shader(kEncodeSource, sizeof(kEncodeSource) - 1, &g_encode_shader) &&
		create_shader(kDisplayExposureSource, sizeof(kDisplayExposureSource) - 1, &g_display_exposure_shader) &&
		create_shader(kDepthSource, sizeof(kDepthSource) - 1, &g_depth_shader) &&
		create_ui_depth_pass() &&
		create_shader(kDofStableSource, sizeof(kDofStableSource) - 1, &g_dof_shader) &&
		create_shader(kMaskSource, sizeof(kMaskSource) - 1, &g_mask_shader) && create_mask_buffers() &&
		create_shader(kStretchSource, sizeof(kStretchSource) - 1, &g_stretch_shader) &&
		SUCCEEDED(g_device->CreateSamplerState(&linear, &g_linear)) &&
		create_shader(kSharpenSource, sizeof(kSharpenSource) - 1, &g_sharpen_shader);
}

bool create_strip(ID3D11Texture2D *&strip, D3D11_TEXTURE2D_DESC desc, UINT width, UINT height)
{
	release(strip);
	desc.Width = width;
	desc.Height = height;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	desc.MiscFlags = 0;
	return SUCCEEDED(g_device->CreateTexture2D(&desc, nullptr, &strip));
}

// A negative viewport offset leaves the last column or row unrendered (the GPU
// cuts the viewport to whole pixels), so repeat the neighbouring one there.
// A texture cannot be copied onto itself, hence the strips.
void fill_edges(ID3D11DeviceContext *context, ID3D11Resource *color)
{
	if (g_jitter_x < 0.0f)
	{
		const D3D11_BOX box = { g_width - 2, 0, 0, g_width - 1, g_height, 1 };
		context->CopySubresourceRegion(g_edge_column, 0, 0, 0, 0, color, 0, &box);
		context->CopySubresourceRegion(color, 0, g_width - 1, 0, 0, g_edge_column, 0, nullptr);
	}
	if (g_jitter_y < 0.0f)
	{
		const D3D11_BOX box = { 0, g_height - 2, 0, g_width, g_height - 1, 1 };
		context->CopySubresourceRegion(g_edge_row, 0, 0, 0, 0, color, 0, &box);
		context->CopySubresourceRegion(color, 0, 0, g_height - 1, 0, g_edge_row, 0, nullptr);
	}
}

bool late_resolve()
{
	// Windy City draws emissive/translucent lighting after the native resolve.
	// Resolve native DLAA alongside SR, after those effects and before the HUD.
	return g_upscaling || g_windy_city2.load(std::memory_order_relaxed);
}

bool external_exposure(bool dlaa)
{
	return late_resolve() || !dlaa || (g_game_exposure.resource &&
		(g_game_exposure_frame == g_frame || g_game_exposure_frame + 1 == g_frame));
}

bool create_feature(ID3D11DeviceContext *context, UINT width, UINT height, UINT out_width, UINT out_height)
{
	if (g_feature != nullptr)
		NVSDK_NGX_D3D11_ReleaseFeature(g_feature);
	g_feature = nullptr;

	// DLAA works on the linear HDR frame, upscaling on the tonemapped one.
	const bool dlaa = width == out_width && height == out_height;
	g_created_late_resolve = late_resolve();
	const float ratio = static_cast<float>(out_width) / width;

	NVSDK_NGX_DLSS_Create_Params create = {};
	create.Feature.InWidth = width;
	create.Feature.InHeight = height;
	create.Feature.InTargetWidth = out_width;
	create.Feature.InTargetHeight = out_height;
	create.Feature.InPerfQualityValue = dlaa ? NVSDK_NGX_PerfQuality_Value_DLAA :
		ratio < 1.6f ? NVSDK_NGX_PerfQuality_Value_MaxQuality :
		ratio < 1.85f ? NVSDK_NGX_PerfQuality_Value_Balanced :
		ratio < 2.5f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
	create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
	g_hdr_frames = g_hdr_final != nullptr;
	const bool hdr_input = (!g_created_late_resolve && dlaa) || g_hdr_frames;
	g_created_external_exposure = hdr_input && external_exposure(dlaa);
	if (hdr_input)
	{
		create.InFeatureCreateFlags |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
		if (!g_created_external_exposure)
			create.InFeatureCreateFlags |= NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
	}
	if (g_created_external_exposure && g_created_late_resolve && !g_neutral_exposure.resource)
	{
		if (!create_texture(g_neutral_exposure, DXGI_FORMAT_R32_FLOAT, 1, 1)) return false;
		const float neutral = 1.0f;
		context->UpdateSubresource(g_neutral_exposure.resource, 0, nullptr, &neutral, sizeof(neutral), 0);
	}

	for (const char *hint : { NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,
		NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,
		NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance })
		g_params->Set(hint, g_model);
	g_created_model = g_model;
	log_line("DLSS model %u", g_model);
	log_line("DLSS exposure: %s", g_created_external_exposure ?
		(!g_created_late_resolve ? "game HDR exposure" : "RenoDX diffuse-white normalization") : "runtime automatic");
	log_line("DLSS placement: %s", g_created_late_resolve ? "after lighting/bloom, before HUD" : "native temporal pass");
	const NVSDK_NGX_Result result = NGX_D3D11_CREATE_DLSS_EXT(context, &g_feature, g_params, &create);
	log_line("DLSS create %ux%u -> %ux%u result=0x%08x", width, height, out_width, out_height, result);
	g_width = width;
	g_height = height;
	g_out_width = out_width;
	g_out_height = out_height;
	g_reset = true;
	release_ui();

	return NVSDK_NGX_SUCCEED(result) &&
		create_texture(g_motion, DXGI_FORMAT_R16G16_FLOAT, width, height) &&
		create_texture(g_depth, DXGI_FORMAT_R32_FLOAT, width, height) &&
		create_texture(g_depth_copy, DXGI_FORMAT_R32_FLOAT, width, height) &&
		create_texture(g_clean, DXGI_FORMAT_R16G16B16A16_FLOAT, width, height) &&
		create_texture(g_output, DXGI_FORMAT_R16G16B16A16_FLOAT, out_width, out_height) &&
		create_texture(g_final, DXGI_FORMAT_R16G16B16A16_FLOAT, out_width, out_height) &&
		(!g_created_late_resolve || (create_texture(g_low_color, g_hdr_frames ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM, width, height) &&
			create_texture(g_high_color, g_hdr_frames ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM, out_width, out_height)));
}

bool prepare(ID3D11DeviceContext *context, const D3D11_TEXTURE2D_DESC &desc, UINT out_width, UINT out_height)
{
	// RenoDX's output shader can appear after the first frames: the formats and
	// DLSS mode chosen without it would never match the game's 16 bit frame.
	if (g_feature != nullptr && desc.Width == g_width && desc.Height == g_height &&
		out_width == g_out_width && out_height == g_out_height && g_hdr_frames == (g_hdr_final != nullptr) &&
		g_created_model == g_model && g_created_late_resolve == late_resolve())
	{
		const bool dlaa = desc.Width == out_width;
		if (g_created_external_exposure == (((!g_created_late_resolve && dlaa) || g_hdr_frames) && external_exposure(dlaa)))
			return true;
	}
	if (!create_feature(context, desc.Width, desc.Height, out_width, out_height))
		return false;
	return create_strip(g_edge_column, desc, 1, desc.Height) && create_strip(g_edge_row, desc, desc.Width, 1);
}

bool evaluate(ID3D11DeviceContext *context, ID3D11Resource *color)
{
	NVSDK_NGX_D3D11_DLSS_Eval_Params eval = {};
	eval.Feature.pInColor = color;
	eval.Feature.pInOutput = g_output.resource;
	eval.pInDepth = g_depth.resource;
	eval.pInMotionVectors = g_motion.resource;
	eval.InRenderSubrectDimensions.Width = g_width;
	eval.InRenderSubrectDimensions.Height = g_height;
	eval.InMVScaleX = eval.InMVScaleY = 1.0f;
	eval.InJitterOffsetX = g_jitter_x;
	eval.InJitterOffsetY = g_jitter_y;
	eval.InReset = g_reset || g_frame > g_last_eval_frame + 1;
	if (g_created_external_exposure)
		eval.pInExposureTexture = !g_created_late_resolve ? g_game_exposure.resource : g_neutral_exposure.resource;

	const NVSDK_NGX_Result result = NGX_D3D11_EVALUATE_DLSS_EXT(context, g_feature, g_params, &eval);
	const bool done = NVSDK_NGX_SUCCEED(result);

	static int logged = 0;
	static uint32_t evaluations = 0;
	if (++evaluations % 600 == 0 || logged < 10 || (!done && logged < 20))
	{
		++logged;
		log_line("evaluate result=0x%08x %ux%u -> %ux%u jitter=(%.3f, %.3f) reset=%d jittered_draws=%u",
			result, g_width, g_height, g_out_width, g_out_height, eval.InJitterOffsetX, eval.InJitterOffsetY, eval.InReset, g_jittered_draws);
	}
	if (done)
	{
		g_reset = false;
		g_last_eval_frame = g_frame;
	}
	return done;
}

// Sharpens (or only copies) the DLSS output into the given view.
void finish(ID3D11DeviceContext *context, ID3D11UnorderedAccessView *target)
{
	const float values[4] = { g_sharpness, 0, 0, 0 };
	context->ClearState();
	context->UpdateSubresource(g_sharpen_constants, 0, nullptr, values, 0, 0);
	context->CSSetShader(g_sharpen_shader, nullptr, 0);
	context->CSSetConstantBuffers(0, 1, &g_sharpen_constants);
	context->CSSetShaderResources(0, 1, &g_output.srv);
	context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
	context->Dispatch((g_out_width + 7) / 8, (g_out_height + 7) / 8, 1);
	context->ClearState();
}

// Development capture of the exact colour handed to DLSS (after the edge fill).
#ifdef WDDLSS_DEV
void capture_dlss_input(ID3D11DeviceContext *context, ID3D11Resource *color);
#else
inline void capture_dlss_input(ID3D11DeviceContext *, ID3D11Resource *) {}
#endif

// At the game's temporal resolve: motion vectors and depth are built here. Returns
// true when the game's draw must be skipped. In DLAA mode DLSS runs right away.
bool at_resolve(ID3D11DeviceContext1 *context)
{
	ID3D11ShaderResourceView *srvs[3] = {}; // depth, colour, velocity
	ID3D11Buffer *constants[2] = {};
	context->PSGetShaderResources(0, 3, srvs);
	context->PSGetConstantBuffers(0, 2, constants);

	ID3D11Resource *depth = nullptr, *color = nullptr;
	if (srvs[0] != nullptr) srvs[0]->GetResource(&depth);
	if (srvs[1] != nullptr) srvs[1]->GetResource(&color);

	bool done = false;
	if (depth != nullptr && color != nullptr && srvs[2] != nullptr && constants[0] != nullptr && constants[1] != nullptr)
	{
		g_scene_depth = depth;
		D3D11_TEXTURE2D_DESC desc;
		static_cast<ID3D11Texture2D *>(color)->GetDesc(&desc);
		g_upscaling = g_screen_width > desc.Width + 8;

		if (g_enabled && !g_failed && !init())
			g_failed = true;

		if (g_enabled && !g_failed)
		{
			ID3DDeviceContextState *previous = nullptr;
			context->SwapDeviceContextState(g_clean_state, &previous);
			context->ClearState();

			g_failed = !prepare(context, desc, g_upscaling ? g_screen_width : desc.Width,
				g_upscaling ? g_screen_height : desc.Height);

			if (!g_failed)
			{
				ID3D11UnorderedAccessView *uavs[2] = { g_motion.uav, g_depth.uav };
				context->ClearState();
				context->CSSetShader(g_inputs_shader, nullptr, 0);
				context->CSSetConstantBuffers(0, 2, constants);
				context->CSSetShaderResources(0, 3, srvs);
				context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
				context->Dispatch((g_width + 7) / 8, (g_height + 7) / 8, 1);
				context->ClearState();
				g_inputs_frame = g_frame;

				context->CSSetShader(g_clean_shader, nullptr, 0);
				context->CSSetShaderResources(0, 1, &srvs[1]);
				context->CSSetUnorderedAccessViews(0, 1, &g_clean.uav, nullptr);
				context->Dispatch((g_width + 7) / 8, (g_height + 7) / 8, 1);
				context->ClearState();
				context->CopyResource(color, g_clean.resource);
				// Also when DLSS runs late: the game's motion blur would smear an
				// unrendered row or column into the picture before DLSS sees it.
				fill_edges(context, color);

				if (late_resolve())
					done = true; // the frame stays unresolved, DLSS follows after the post processing
				else
				{
					capture_dlss_input(context, color);
					done = evaluate(context, color);
					if (done)
					{
						finish(context, g_final.uav);
						context->CopyResource(color, g_final.resource);
					}
				}
			}

			context->ClearState();
			context->SwapDeviceContextState(previous, nullptr);
			release(previous);
		}
	}

	release(depth);
	release(color);
	for (auto *&view : srvs) release(view);
	for (auto *&buffer : constants) release(buffer);
	return done;
}

bool create_ui()
{
	if (g_ui != nullptr)
		return true;
	D3D11_TEXTURE2D_DESC desc = {};
	desc.Width = g_out_width;
	desc.Height = g_out_height;
	desc.MipLevels = desc.ArraySize = 1;
	desc.Format = g_hdr_frames ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_TYPELESS;
	desc.SampleDesc.Count = 1;
	desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_ui)))
		return false;
	const DXGI_FORMAT formats[2] = {
		g_hdr_frames ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM,
		g_hdr_frames ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB };
	for (int i = 0; i < 2; ++i)
	{
		D3D11_RENDER_TARGET_VIEW_DESC rtv = {};
		rtv.Format = formats[i];
		rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
		D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
		srv.Format = formats[i];
		srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srv.Texture2D.MipLevels = 1;
		if (FAILED(g_device->CreateRenderTargetView(g_ui, &rtv, &g_ui_rtv[i])) ||
			FAILED(g_device->CreateShaderResourceView(g_ui, &srv, &g_ui_srv[i])))
			return false;
	}
	desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
	desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
	return SUCCEEDED(g_device->CreateTexture2D(&desc, nullptr, &g_ui_depth)) &&
		SUCCEEDED(g_device->CreateDepthStencilView(g_ui_depth, nullptr, &g_ui_dsv));
}

bool is_srgb(DXGI_FORMAT format)
{
	return format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
}

// A low resolution tonemapped frame of the game: 8 bit, render sized, typeless.
bool is_frame(ID3D11Resource *resource)
{
	D3D11_RESOURCE_DIMENSION dimension;
	resource->GetType(&dimension);
	if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
		return false;
	D3D11_TEXTURE2D_DESC desc;
	static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
	return desc.Width == g_width && desc.Height == g_height && desc.SampleDesc.Count == 1 &&
		(g_hdr_frames ? desc.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS :
			desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS || desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS);
}

// DLSS from the game's finished low resolution frame into the full size target.
void compose(ID3D11DeviceContext *context, ID3D11Resource *source)
{
	ID3D11DeviceContext1 *context1 = nullptr;
	if (FAILED(context->QueryInterface(&context1)))
		return;

	D3D11_TEXTURE2D_DESC desc;
	static_cast<ID3D11Texture2D *>(source)->GetDesc(&desc);
	ID3D11Buffer *hdr_settings = nullptr;
	if (g_hdr_frames && g_created_external_exposure)
		context->PSGetConstantBuffers(13, 1, &hdr_settings);

	ID3DDeviceContextState *previous = nullptr;
	context1->SwapDeviceContextState(g_clean_state, &previous);
	context1->ClearState();

	D3D11_SHADER_RESOURCE_VIEW_DESC view = {};
	view.Format = g_hdr_frames ? DXGI_FORMAT_R16G16B16A16_FLOAT :
		desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
	view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	view.Texture2D.MipLevels = 1;

	ID3D11ShaderResourceView *srv = nullptr;
	if (create_ui() && SUCCEEDED(g_device->CreateShaderResourceView(source, &view, &srv)))
	{
		if (g_hdr_frames && g_created_external_exposure && g_neutral_exposure.uav)
		{
			const float neutral[4] = { 1, 1, 1, 1 };
			context1->ClearUnorderedAccessViewFloat(g_neutral_exposure.uav, neutral);
			if (hdr_settings)
			{
				D3D11_BUFFER_DESC settings_desc;
				hdr_settings->GetDesc(&settings_desc);
				if (settings_desc.ByteWidth >= 16 && settings_desc.ByteWidth <= 4096)
				{
					context1->CSSetShader(g_display_exposure_shader, nullptr, 0);
					context1->CSSetConstantBuffers(0, 1, &hdr_settings);
					context1->CSSetUnorderedAccessViews(0, 1, &g_neutral_exposure.uav, nullptr);
					context1->Dispatch(1, 1, 1);
					context1->ClearState();
				}
			}
		}
		context1->CSSetShader(g_hdr_frames ? g_linear_shader : g_convert_shader, nullptr, 0);
		context1->CSSetShaderResources(0, 1, &srv);
		context1->CSSetUnorderedAccessViews(0, 1, &g_low_color.uav, nullptr);
		context1->Dispatch((g_width + 7) / 8, (g_height + 7) / 8, 1);
		context1->ClearState();

		const bool dlss = g_inputs_frame == g_frame;
		if (dlss)
			capture_dlss_input(context1, g_low_color.resource);
		if (!dlss)
		{
			// A menu: only the HUD has to be at screen size.
			context1->CSSetShader(g_stretch_shader, nullptr, 0);
			context1->CSSetSamplers(0, 1, &g_linear);
			context1->CSSetShaderResources(0, 1, &g_low_color.srv);
			context1->CSSetUnorderedAccessViews(0, 1, g_hdr_frames ? &g_final.uav : &g_high_color.uav, nullptr);
			context1->Dispatch((g_out_width + 7) / 8, (g_out_height + 7) / 8, 1);
			context1->ClearState();
		}
		if (!dlss || evaluate(context1, g_low_color.resource))
		{
			if (dlss)
				finish(context1, g_hdr_frames ? g_final.uav : g_high_color.uav);
			if (g_hdr_frames)
			{
				context1->CSSetShader(g_encode_shader, nullptr, 0);
				context1->CSSetShaderResources(0, 1, &g_final.srv);
				context1->CSSetUnorderedAccessViews(0, 1, &g_high_color.uav, nullptr);
				context1->Dispatch((g_out_width + 7) / 8, (g_out_height + 7) / 8, 1);
				context1->ClearState();
			}
			context1->CopyResource(g_ui, g_high_color.resource);
			context1->ClearDepthStencilView(g_ui_dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
			if (dlss && (g_out_width != g_width || g_out_height != g_height))
			{
				const D3D11_VIEWPORT full = { 0, 0, static_cast<float>(g_out_width), static_cast<float>(g_out_height), 0, 1 };
				context1->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				context1->VSSetShader(g_ui_depth_vs, nullptr, 0);
				context1->PSSetShader(g_ui_depth_ps, nullptr, 0);
				context1->PSSetShaderResources(0, 1, &g_depth.srv);
				context1->RSSetViewports(1, &full);
				context1->OMSetDepthStencilState(g_ui_depth_state, 0);
				context1->OMSetRenderTargets(0, nullptr, g_ui_dsv);
				context1->Draw(3, 0);
				context1->ClearState();
			}
			g_ui_source = source;
			g_composed = true;
			g_ui_viewport = {};
			g_ui_scissor = {};
		}
	}
	release(srv);
	release(hdr_settings);

	context1->ClearState();
	context1->SwapDeviceContextState(previous, nullptr);
	release(previous);
	context1->Release();
}

// After upscaling, draws aimed at the low resolution frame go to the full size one.
void redirect_ui(ID3D11DeviceContext *context)
{
	ID3D11RenderTargetView *rtv = nullptr;
	ID3D11DepthStencilView *dsv = nullptr;
	context->OMGetRenderTargets(1, &rtv, &dsv);
	ID3D11Resource *resource = nullptr;
	if (rtv != nullptr)
		rtv->GetResource(&resource);

	bool ours = resource != nullptr && resource == g_ui;
	if (resource != nullptr && resource == g_ui_source)
	{
		D3D11_RENDER_TARGET_VIEW_DESC desc;
		rtv->GetDesc(&desc);
		// At native size the game's own depth still fits and holds the scene.
		const bool native = g_out_width == g_width && g_out_height == g_height;
		context->OMSetRenderTargets(1, &g_ui_rtv[is_srgb(desc.Format)], dsv != nullptr && !native ? g_ui_dsv : dsv);
		ours = true;
	}

	if (ours)
	{
		const float sx = static_cast<float>(g_out_width) / g_width, sy = static_cast<float>(g_out_height) / g_height;
		D3D11_VIEWPORT viewport = {};
		UINT count = 1;
		context->RSGetViewports(&count, &viewport);
		if (count == 1 && std::memcmp(&viewport, &g_ui_viewport, sizeof(viewport)) != 0)
		{
			viewport.TopLeftX *= sx;
			viewport.TopLeftY *= sy;
			viewport.Width *= sx;
			viewport.Height *= sy;
			context->RSSetViewports(1, &viewport);
			g_ui_viewport = viewport;
		}
		D3D11_RECT rect = {};
		count = 1;
		context->RSGetScissorRects(&count, &rect);
		if (count == 1 && std::memcmp(&rect, &g_ui_scissor, sizeof(rect)) != 0)
		{
			rect.left = static_cast<LONG>(rect.left * sx);
			rect.top = static_cast<LONG>(rect.top * sy);
			rect.right = static_cast<LONG>(std::ceil(rect.right * sx));
			rect.bottom = static_cast<LONG>(std::ceil(rect.bottom * sy));
			context->RSSetScissorRects(1, &rect);
			g_ui_scissor = rect;
		}
	}

	release(resource);
	release(rtv);
	release(dsv);
}

// Rescales the mask lookup constants for one redirected HUD draw.
void fix_ui_mask(ID3D11DeviceContext *context)
{
	ID3D11DeviceContext1 *context1 = nullptr;
	if (FAILED(context->QueryInterface(&context1)))
		return;
	ID3D11Buffer *constants[2] = {};
	context->PSGetConstantBuffers(0, 2, constants);
	if (constants[0] != nullptr && constants[1] != nullptr && constants[1] != g_mask_constants)
	{
		ID3DDeviceContextState *previous = nullptr;
		context1->SwapDeviceContextState(g_clean_state, &previous);
		context1->ClearState();
		const float scale[4] = { static_cast<float>(g_out_width) / g_width, static_cast<float>(g_out_height) / g_height };
		context1->UpdateSubresource(g_mask_scale, 0, nullptr, scale, 0, 0);
		ID3D11Buffer *inputs[3] = { constants[0], constants[1], g_mask_scale };
		context1->CSSetShader(g_mask_shader, nullptr, 0);
		context1->CSSetConstantBuffers(0, 3, inputs);
		context1->CSSetUnorderedAccessViews(0, 1, &g_mask_uav, nullptr);
		context1->Dispatch(1, 1, 1);
		context1->ClearState();
		context1->CopyResource(g_mask_constants, g_mask_scratch);
		context1->SwapDeviceContextState(previous, nullptr);
		release(previous);

		context->PSSetConstantBuffers(1, 1, &g_mask_constants);
		release(g_restore_constants);
		g_restore_constants = constants[1]; // keeps the reference
		constants[1] = nullptr;
		g_restore_constants_pending = true;
	}
	release(constants[0]);
	release(constants[1]);
	context1->Release();
}

ID3D11Resource *bound_target(ID3D11DeviceContext *context)
{
	ID3D11RenderTargetView *rtv = nullptr;
	context->OMGetRenderTargets(1, &rtv, nullptr);
	ID3D11Resource *resource = nullptr;
	if (rtv != nullptr)
		rtv->GetResource(&resource);
	release(rtv);
	return resource;
}

// Passes the shader resource in the given slot through to the render target.
bool pass_through(ID3D11DeviceContext *context, UINT slot)
{
	ID3D11ShaderResourceView *srv = nullptr;
	context->PSGetShaderResources(slot, 1, &srv);
	ID3D11Resource *source = nullptr, *target = bound_target(context);
	if (srv != nullptr)
		srv->GetResource(&source);

	bool done = false;
	if (source != nullptr && target != nullptr && source != target)
	{
		D3D11_TEXTURE2D_DESC a, b;
		static_cast<ID3D11Texture2D *>(source)->GetDesc(&a);
		static_cast<ID3D11Texture2D *>(target)->GetDesc(&b);
		if (a.Width == b.Width && a.Height == b.Height && a.Format == b.Format && a.SampleDesc.Count == b.SampleDesc.Count)
		{
			context->CopyResource(target, source);
			done = true;
		}
	}
	release(source);
	release(target);
	release(srv);
	return done;
}

// The game's last pass: show the full size frame instead of the low one.
void at_final(ID3D11DeviceContext *context)
{
	ID3D11ShaderResourceView *srv = nullptr;
	context->PSGetShaderResources(0, 1, &srv);
	if (srv == nullptr)
		return;
	ID3D11Resource *source = nullptr;
	srv->GetResource(&source);
	if (source != nullptr && is_frame(source))
	{
		if (!g_composed)
			compose(context, source); // no HUD this frame
		if (g_composed && source == g_ui_source)
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC desc;
			srv->GetDesc(&desc);
			context->PSSetShaderResources(0, 1, &g_ui_srv[is_srgb(desc.Format)]);
			release(g_restore_srv);
			g_restore_srv = srv; // keeps the reference, put back before the next draw
			srv = nullptr;
		}
	}
	release(source);
	release(srv);
}

// The engine's OutputScalingFactor, or null when this is not the expected build.
float *render_factor()
{
	uint8_t *base = reinterpret_cast<uint8_t *>(GetModuleHandleW(L"Disrupt_b64.dll"));
	if (base == nullptr)
		return nullptr;
	// ReadProcessMemory on ourselves fails instead of faulting on a bad pointer.
	const auto read = [](const void *address, void *value, size_t size) {
		SIZE_T got = 0;
		return ReadProcessMemory(GetCurrentProcess(), address, value, size, &got) && got == size;
	};
	for (const ConfigBuild &build : kConfigBuilds)
	{
		uint8_t *holder = nullptr, *config = nullptr, *vtable = nullptr;
		float value = 0.0f;
		if (read(base + build.global, &holder, sizeof(holder)) && read(holder, &config, sizeof(config)) &&
			read(config, &vtable, sizeof(vtable)) && vtable == base + build.vtable &&
			read(config + kConfigFactor, &value, sizeof(value)) && value >= 0.1f && value <= 4.0f)
			return reinterpret_cast<float *>(config + kConfigFactor);
	}
	return nullptr;
}

void release_bias(ID3D11DeviceContext *context);

// Swaps the pixel shader samplers between the game's and the biased copies.
void apply_mip_bias(ID3D11DeviceContext *context, bool scene)
{
	const bool wanted = scene && g_upscaling && g_out_width != 0 && g_width != 0;
	if (!wanted && !g_bias_bound)
		return;

	const float bias = wanted ? std::log2(static_cast<float>(g_width) / g_out_width) + g_mip_offset : g_bias;
	if (wanted && bias != g_bias) // sliders and presets rebuild the copies
	{
		release_bias(context);
		g_bias = bias;
	}

	ID3D11SamplerState *samplers[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] = {};
	context->PSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
	for (UINT slot = 0; slot < D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT; ++slot)
	{
		ID3D11SamplerState *current = samplers[slot], *replacement = nullptr;
		if (current == nullptr)
			continue;
		const auto original = g_originals.find(current);
		if (!wanted)
		{
			if (original != g_originals.end())
				replacement = original->second;
		}
		else if (original == g_originals.end())
		{
			auto found = g_biased.find(current);
			if (found == g_biased.end())
			{
				D3D11_SAMPLER_DESC desc;
				current->GetDesc(&desc);
				ID3D11SamplerState *copy = nullptr;
				// Shadow comparison samplers and single level ones stay as they are.
				if (desc.Filter < D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT && desc.MaxLOD > 0.0f)
				{
					desc.MipLODBias += g_bias;
					g_device->CreateSamplerState(&desc, &copy);
				}
				current->AddRef();
				found = g_biased.emplace(current, copy).first;
				if (copy != nullptr)
					g_originals.emplace(copy, current);
			}
			replacement = found->second;
		}
		if (replacement != nullptr && replacement != current)
			context->PSSetSamplers(slot, 1, &replacement);
		current->Release();
	}
	g_bias_bound = wanted;
}

void release_bias(ID3D11DeviceContext *context)
{
	if (g_bias_bound && context != nullptr)
		apply_mip_bias(context, false);
	for (auto &entry : g_biased)
	{
		entry.first->Release();
		if (entry.second != nullptr)
			entry.second->Release();
	}
	g_biased.clear();
	g_originals.clear();
	g_bias_bound = false;
}

// Called before every draw: scene geometry gets this frame's offset, everything
// else gets none. The game does not set the viewport again between all passes.
// Whether the geometry of the draw being recorded is jittered.
bool jittering()
{
	return g_enabled && !g_failed && g_jitter_mode != 4 && (late_resolve() ? !g_composed : !g_resolved) &&
		g_frame <= g_last_resolve_frame + 1;
}

// Bindings are put back only while the slot still holds the replacement: the game
// has already bound its next draw's resources when that draw's callback runs.
void restore_depth(ID3D11DeviceContext *context)
{
	for (const Swapped &entry : g_swapped)
	{
		ID3D11ShaderResourceView *current = nullptr;
		if (entry.compute)
			context->CSGetShaderResources(entry.slot, 1, &current);
		else
			context->PSGetShaderResources(entry.slot, 1, &current);
		if (current == g_depth_copy.srv)
		{
			if (entry.compute)
				context->CSSetShaderResources(entry.slot, 1, &entry.original);
			else
				context->PSSetShaderResources(entry.slot, 1, &entry.original);
		}
		release(current);
		entry.original->Release();
	}
	g_swapped.clear();
}

bool build_depth(ID3D11DeviceContext *context, ID3D11ShaderResourceView *source)
{
	ID3D11DeviceContext1 *context1 = nullptr;
	if (FAILED(context->QueryInterface(&context1)))
		return false;
	ID3DDeviceContextState *previous = nullptr;
	context1->SwapDeviceContextState(g_clean_state, &previous);
	context1->ClearState();
	const float values[4] = { g_jitter_x, g_jitter_y, 0, 0 };
	context1->UpdateSubresource(g_sharpen_constants, 0, nullptr, values, 0, 0);
	context1->CSSetShader(g_depth_shader, nullptr, 0);
	context1->CSSetConstantBuffers(0, 1, &g_sharpen_constants);
	context1->CSSetShaderResources(0, 1, &source);
	context1->CSSetUnorderedAccessViews(0, 1, &g_depth_copy.uav, nullptr);
	context1->Dispatch((g_width + 7) / 8, (g_height + 7) / 8, 1);
	context1->ClearState();
	context1->SwapDeviceContextState(previous, nullptr);
	release(previous);
	context1->Release();
	g_depth_dirty = false;
	return true;
}

// Replaces the scene depth in the texture slots the current shader reads it from.
void swap_depth(ID3D11DeviceContext *context, ID3D11DeviceChild *shader, bool compute)
{
	// In DLAA mode the passes after the resolve (depth of field) read it too.
	const bool resolved_dlaa = g_enabled && !g_failed && g_resolved && !late_resolve() && g_jitter_mode != 4;
	if (!g_fix_depth || shader == nullptr || g_depth_copy.srv == nullptr || !(jittering() || resolved_dlaa))
		return;
	uint32_t slots = 0;
	{
		const std::lock_guard<std::mutex> lock(g_shader_mutex);
		const auto it = g_depth_slots.find(reinterpret_cast<uint64_t>(shader));
		if (it != g_depth_slots.end())
			slots = it->second;
	}
	for (UINT slot = 0; slots != 0; ++slot, slots >>= 1)
	{
		if ((slots & 1) == 0)
			continue;
		ID3D11ShaderResourceView *srv = nullptr;
		if (compute)
			context->CSGetShaderResources(slot, 1, &srv);
		else
			context->PSGetShaderResources(slot, 1, &srv);
		if (srv == nullptr)
			continue;
		ID3D11Resource *resource = nullptr;
		srv->GetResource(&resource);
		bool swapped = false;
		D3D11_SHADER_RESOURCE_VIEW_DESC view;
		srv->GetDesc(&view);
		if (resource == g_scene_depth && view.Format == DXGI_FORMAT_R24_UNORM_X8_TYPELESS && (!g_depth_dirty || build_depth(context, srv)))
		{
			if (compute)
				context->CSSetShaderResources(slot, 1, &g_depth_copy.srv);
			else
				context->PSSetShaderResources(slot, 1, &g_depth_copy.srv);
			g_swapped.push_back({ compute, slot, srv });
			swapped = true;
		}
		release(resource);
		if (!swapped)
			srv->Release();
	}
}

// Notes that the scene depth changed, so the copy has to be rebuilt.
void track_depth_writes(ID3D11DeviceContext *context)
{
	if (g_depth_dirty)
		return;
	ID3D11DepthStencilState *state = nullptr;
	UINT reference = 0;
	context->OMGetDepthStencilState(&state, &reference);
	D3D11_DEPTH_STENCIL_DESC desc = {};
	desc.DepthEnable = TRUE;
	desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
	if (state != nullptr)
		state->GetDesc(&desc);
	if (desc.DepthEnable && desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL)
		g_depth_dirty = true;
	release(state);
}

// Returns true for a draw of the scene geometry; fullscreen: not world geometry.
bool apply_viewport(ID3D11DeviceContext *context, bool fullscreen, bool ui)
{
	if (g_width == 0 && g_scene_depth == nullptr)
		return false;

	D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
	UINT count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	context->RSGetViewports(&count, viewports);
	if (count != 1 || viewports[0].Width < 640.0f || std::fabs(viewports[0].TopLeftX) >= 1.0f || std::fabs(viewports[0].TopLeftY) >= 1.0f)
		return false;

	float x = 0.0f, y = 0.0f;
	bool scene = false;
	// When upscaling, the whole frame up to DLSS has to be jittered the same way,
	// including the effects drawn after the game's resolve.
	const bool active = g_enabled && !g_failed && !ui && g_jitter_mode != 4 &&
		(late_resolve() ? !g_composed : !g_resolved) && g_frame <= g_last_resolve_frame + 1;
	if (active && !fullscreen)
	{
		ID3D11DepthStencilView *dsv = nullptr;
		context->OMGetRenderTargets(0, nullptr, &dsv);
		if (dsv != nullptr)
		{
			ID3D11Resource *resource = nullptr;
			dsv->GetResource(&resource);
			if (resource == g_scene_depth)
			{
				scene = true;
				x = g_jitter_x;
				y = g_jitter_y;
				++g_jittered_draws;
			}
			release(resource);
			dsv->Release();
		}
	}

	if (viewports[0].TopLeftX != x || viewports[0].TopLeftY != y)
	{
		viewports[0].TopLeftX = x;
		viewports[0].TopLeftY = y;
		context->RSSetViewports(1, viewports);
	}
	return scene;
}

uint32_t shader_hash(ID3D11DeviceChild *shader)
{
	if (shader == nullptr)
		return 0;
	uint32_t hash = 0;
	{
		const std::lock_guard<std::mutex> lock(g_shader_mutex);
		const auto it = g_shaders.find(reinterpret_cast<uint64_t>(shader));
		if (it != g_shaders.end())
			hash = it->second;
	}
	shader->Release();
	return hash;
}

void restore_dof(ID3D11DeviceContext *context)
{
	if (!g_dof_bound)
		return;
	ID3D11ShaderResourceView *current = nullptr;
	context->PSGetShaderResources(0, 1, &current);
	if (current == g_dof_replacement)
		context->PSSetShaderResources(0, 1, &g_dof_original);
	release(current);
	release(g_dof_original);
	g_dof_replacement = nullptr;
	g_dof_bound = false;
}

// Each blur input owns its history: the bloom extractor reads a different,
// post-DOF colour image and must never re-use the DOF history from this frame.
void track_game_exposure(ID3D11DeviceContext *context)
{
	if (!g_device) return;
	ID3D11ShaderResourceView *view = nullptr;
	ID3D11Resource *resource = nullptr;
	ID3D11Texture2D *texture = nullptr;
	context->PSGetShaderResources(1, 1, &view);
	if (view) view->GetResource(&resource);
	if (resource && SUCCEEDED(resource->QueryInterface(&texture)))
	{
		D3D11_TEXTURE2D_DESC desc;
		texture->GetDesc(&desc);
		if (desc.Width == 1 && desc.Height == 1 && desc.ArraySize == 1 &&
			desc.MipLevels == 1 && desc.SampleDesc.Count == 1 && desc.Format == DXGI_FORMAT_R32_FLOAT &&
			(g_game_exposure.resource || create_texture(g_game_exposure, DXGI_FORMAT_R32_FLOAT, 1, 1)))
		{
			// DLAA runs earlier in the frame and uses the preceding frame's smooth
			// eye adaptation. Keep our own copy so engine ping-pong writes cannot
			// change the resource while NGX consumes it. No GPU/CPU round trip.
			context->CopyResource(g_game_exposure.resource, texture);
			g_game_exposure_frame = g_frame;
		}
	}
	release(texture); release(resource); release(view);
}

void stabilize_blur_input(ID3D11DeviceContext *context, BlurHistory &history, bool far_only)
{
	ID3D11ShaderResourceView *source = nullptr;
	context->PSGetShaderResources(0, 1, &source);
	if (source == nullptr)
		return;
	ID3D11Resource *resource = nullptr;
	source->GetResource(&resource);
	D3D11_TEXTURE2D_DESC desc = {};
	D3D11_RESOURCE_DIMENSION dimension;
	resource->GetType(&dimension);
	if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
		static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
	resource->Release();
	ID3D11DeviceContext1 *context1 = nullptr;
	if (desc.Width != g_width || desc.Height != g_height || g_motion.srv == nullptr ||
		FAILED(context->QueryInterface(&context1)))
	{
		source->Release();
		return;
	}
	bool reset = g_frame > history.frame + 1 || g_reset || history.far_only != far_only ||
		history.pause_grid != g_pause_grid;
	history.far_only = far_only;
	history.pause_grid = g_pause_grid;
	if (history.width != g_width || history.height != g_height)
	{
		if (!create_texture(history.colour[0], DXGI_FORMAT_R16G16B16A16_FLOAT, g_width, g_height) ||
			!create_texture(history.colour[1], DXGI_FORMAT_R16G16B16A16_FLOAT, g_width, g_height) ||
			!create_texture(history.depth[0], DXGI_FORMAT_R32_FLOAT, g_width, g_height) ||
			!create_texture(history.depth[1], DXGI_FORMAT_R32_FLOAT, g_width, g_height))
		{
			source->Release();
			context1->Release();
			return;
		}
		history.width = g_width;
		history.height = g_height;
		reset = true;
	}
	history.frame = g_frame;
	history.index ^= 1;

	ID3DDeviceContextState *previous = nullptr;
	context1->SwapDeviceContextState(g_clean_state, &previous);
	context1->ClearState();
	// Late DLAA/SR are still jittered; base-game early DLAA is already resolved.
	const float jitter_x = late_resolve() ? g_jitter_x : 0.0f;
	const float jitter_y = late_resolve() ? g_jitter_y : 0.0f;
	const float values[4] = { history.jitter_x - jitter_x, history.jitter_y - jitter_y,
		reset ? 1.0f : 0.0f, far_only ? 1.0f : 0.0f };
	history.jitter_x = jitter_x; history.jitter_y = jitter_y;
	context1->UpdateSubresource(g_sharpen_constants, 0, nullptr, values, 0, 0);
	ID3D11ShaderResourceView *const inputs[5] = { source, g_motion.srv, history.colour[history.index ^ 1].srv,
		g_depth.srv, history.depth[history.index ^ 1].srv };
	ID3D11UnorderedAccessView *const outputs[2] = { history.colour[history.index].uav, history.depth[history.index].uav };
	context1->CSSetShader(g_dof_shader, nullptr, 0);
	context1->CSSetConstantBuffers(0, 1, &g_sharpen_constants);
	context1->CSSetSamplers(0, 1, &g_linear);
	context1->CSSetShaderResources(0, 5, inputs);
	context1->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
	context1->Dispatch((g_width + 7) / 8, (g_height + 7) / 8, 1);
	context1->ClearState();
	context1->SwapDeviceContextState(previous, nullptr);
	release(previous);
	context1->Release();

	g_dof_replacement = history.colour[history.index].srv;
	context->PSSetShaderResources(0, 1, &g_dof_replacement);
	g_dof_original = source; // keeps the reference
	g_dof_bound = true;
}

void restore_draw_state(ID3D11DeviceContext *context)
{
	if (g_restore_srv != nullptr)
	{
		ID3D11ShaderResourceView *current = nullptr;
		context->PSGetShaderResources(0, 1, &current);
		if (current == g_ui_srv[0] || current == g_ui_srv[1])
			context->PSSetShaderResources(0, 1, &g_restore_srv);
		release(current);
		release(g_restore_srv);
	}

	if (g_restore_constants_pending)
	{
		ID3D11Buffer *current = nullptr;
		context->PSGetConstantBuffers(1, 1, &current);
		if (current == g_mask_constants)
			context->PSSetConstantBuffers(1, 1, &g_restore_constants);
		release(current);
		release(g_restore_constants);
		g_restore_constants_pending = false;
	}

	restore_dof(context);
	restore_depth(context);
	if (g_restore_ps != nullptr)
	{
		ID3D11PixelShader *current = nullptr;
		context->PSGetShader(&current, nullptr, nullptr);
		if (current == g_swapped_ps)
			context->PSSetShader(g_restore_ps, nullptr, 0);
		release(current);
		release(g_restore_ps);
	}

}

#ifdef WDDLSS_DEV
// Private diagnostic readbacks, never part of the single-file release.
bool capture_resource(ID3D11DeviceContext *context, ID3D11Resource *resource, const wchar_t *name,
	const wchar_t *folder = L"wddlss-hdr-capture")
{
	if (!resource || !g_device) return false;
	const std::wstring dir = g_dir + L"\\" + folder;
	CreateDirectoryW(dir.c_str(), nullptr);
	D3D11_RESOURCE_DIMENSION dimension;
	resource->GetType(&dimension);
	ID3D11Resource *staging = nullptr;
	UINT width = 0, height = 0, depth = 1;
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
	if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
	{
		D3D11_TEXTURE2D_DESC desc;
		static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
		if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1) return false;
		width = desc.Width; height = desc.Height; format = desc.Format;
		desc.MipLevels = 1; desc.BindFlags = desc.MiscFlags = 0;
		desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ID3D11Texture2D *texture = nullptr;
		if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &texture))) return false;
		staging = texture;
	}
	else if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE3D)
	{
		D3D11_TEXTURE3D_DESC desc;
		static_cast<ID3D11Texture3D *>(resource)->GetDesc(&desc);
		width = desc.Width; height = desc.Height; depth = desc.Depth; format = desc.Format;
		desc.MipLevels = 1; desc.BindFlags = desc.MiscFlags = 0;
		desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ID3D11Texture3D *texture = nullptr;
		if (FAILED(g_device->CreateTexture3D(&desc, nullptr, &texture))) return false;
		staging = texture;
	}
	if (!staging) return false;
	UINT bytes = 4;
	if (format >= DXGI_FORMAT_R32G32B32A32_TYPELESS && format <= DXGI_FORMAT_R32G32B32A32_SINT) bytes = 16;
	else if (format >= DXGI_FORMAT_R16G16B16A16_TYPELESS && format <= DXGI_FORMAT_R16G16B16A16_SINT) bytes = 8;
	else if (format != DXGI_FORMAT_R8G8B8A8_TYPELESS && format != DXGI_FORMAT_R8G8B8A8_UNORM &&
		format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB && format != DXGI_FORMAT_B8G8R8A8_TYPELESS &&
		format != DXGI_FORMAT_B8G8R8A8_UNORM && format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
		format != DXGI_FORMAT_R32_FLOAT && format != DXGI_FORMAT_R16G16_FLOAT &&
		format != DXGI_FORMAT_R10G10B10A2_UNORM && format != DXGI_FORMAT_R11G11B10_FLOAT)
	{
		log_line("HDR readback unsupported format %u", format);
		staging->Release();
		return false;
	}
	context->CopySubresourceRegion(staging, 0, 0, 0, 0, resource, 0, nullptr);
	D3D11_MAPPED_SUBRESOURCE mapped = {};
	bool saved = false;
	if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
	{
		if (FILE *file = _wfopen((dir + L"\\" + name + L".bin").c_str(), L"wb"))
		{
			const uint32_t header[] = { 0x57444831, width, height, depth, static_cast<uint32_t>(format) };
			saved = fwrite(header, sizeof(header), 1, file) == 1;
			for (UINT z = 0; z < depth; ++z)
				for (UINT y = 0; y < height; ++y)
					saved = (fwrite(static_cast<uint8_t *>(mapped.pData) + z * mapped.DepthPitch +
						y * mapped.RowPitch, bytes, width, file) == width) && saved;
			fclose(file);
		}
		context->Unmap(staging, 0);
	}
	staging->Release();
	log_line("HDR readback %ls %ux%ux%u format=%u saved=%d", name, width, height, depth, format, saved);
	return saved;
}

void capture_sequence(ID3D11DeviceContext *context, uint32_t hash, bool ui)
{
	// A manually requested engine-AA baseline must remain capturable with DLSS off.
	if (!g_sequence_frames || !g_device) return;
	const unsigned index = 4 - g_sequence_frames;
	const auto save = [&](ID3D11Resource *resource, const wchar_t *stage) {
		wchar_t name[96];
		swprintf_s(name, L"frame-%02u-%ls", index, stage);
		capture_resource(context, resource, name, L"wddlss-sequence-capture");
	};
	if (hash == kCopyBackHash && g_skip_copy)
	{
		ID3D11Resource *target = bound_target(context);
		save(target, L"after-resolve");
		release(target);
	}
	else if (hash == kCopyBackHash)
	{
		ID3D11ShaderResourceView *view = nullptr;
		ID3D11Resource *source = nullptr;
		context->PSGetShaderResources(0, 1, &view);
		if (view) view->GetResource(&source);
		save(source, L"after-native-resolve");
		release(source); release(view);
	}
	if (hash == kDofDownHash)
	{
		ID3D11ShaderResourceView *srv = nullptr;
		ID3D11Resource *source = nullptr;
		context->PSGetShaderResources(0, 1, &srv);
		if (srv) srv->GetResource(&source);
		save(source, L"before-dof");
		release(source); release(srv);
	}
	if (hash == kWindyBloomDownHash)
	{
		ID3D11ShaderResourceView *srv = nullptr;
		ID3D11Resource *source = nullptr;
		context->PSGetShaderResources(0, 1, &srv);
		if (srv) srv->GetResource(&source);
		save(source, L"bloom-source");
		release(source); release(srv);
		// The engine's exposure is a separate tiny texture, not scene radiance.
		context->PSGetShaderResources(1, 1, &srv);
		if (srv) srv->GetResource(&source);
		save(source, L"engine-exposure");
		release(source); release(srv);
	}
	if (hash == kResolveHash || hash == kResolveNoHistoryHash)
	{
		ID3D11ShaderResourceView *view = nullptr;
		ID3D11Resource *source = nullptr;
		context->PSGetShaderResources(1, 1, &view);
		if (view) view->GetResource(&source);
		save(source, L"before-resolve");
		release(source); release(view);
		// Preserve the actual engine reprojection constants, including frozen
		// current/previous camera matrices, rather than inferring pause from draws.
		for (UINT slot = 0; slot < 2; ++slot)
		{
			ID3D11Buffer *source = nullptr;
			context->PSGetConstantBuffers(slot, 1, &source);
			if (!source) continue;
			D3D11_BUFFER_DESC desc;
			source->GetDesc(&desc);
			desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = 0;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			ID3D11Buffer *staging = nullptr;
			if (SUCCEEDED(g_device->CreateBuffer(&desc, nullptr, &staging)))
			{
				context->CopyResource(staging, source);
				D3D11_MAPPED_SUBRESOURCE mapped;
				if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
				{
					wchar_t name[96];
					swprintf_s(name, L"\\wddlss-sequence-capture\\frame-%02u-resolve-cb%u.bin", index, slot);
					if (FILE *file = _wfopen((g_dir + name).c_str(), L"wb"))
					{
						fwrite(mapped.pData, desc.ByteWidth, 1, file);
						fclose(file);
					}
					context->Unmap(staging, 0);
				}
			}
			release(staging); release(source);
		}
	}
	if (ui && g_sequence_ui_frame != g_frame)
	{
		g_sequence_ui_frame = g_frame;
		ID3D11Resource *target = bound_target(context);
		save(target, L"before-ui");
		if (g_inputs_frame == g_frame)
		{
			save(g_motion.resource, L"motion");
			save(g_depth.resource, L"depth");
		}
		if (g_created_external_exposure)
			save(g_created_late_resolve ? g_neutral_exposure.resource : g_game_exposure.resource, L"dlss-exposure");
		if (g_dof_history.frame == g_frame) save(g_dof_history.colour[g_dof_history.index].resource, L"dof-input");
		if (g_bloom_history.frame == g_frame) save(g_bloom_history.colour[g_bloom_history.index].resource, L"bloom-input");
		release(target);
	}
	if (hash == kFinalHash)
	{
		if (g_enabled && !g_failed && g_last_eval_frame == g_frame)
		{
			save(g_output.resource, L"dlss-output");
			save(g_final.resource, L"post-sharpen");
		}
		ID3D11Resource *source = nullptr;
		ID3D11ShaderResourceView *srv = nullptr;
		context->PSGetShaderResources(0, 1, &srv);
		if (srv) srv->GetResource(&source);
		save(g_composed && g_ui ? g_ui : source, L"menu");
		if (g_sequence_log)
		{
			fprintf(g_sequence_log, "frame=%u game-frame=%llu size=%ux%u output=%ux%u SR=%d HDR=%d inputs=%d jitter=(%.6f,%.6f) jittered=%u enabled=%d failed=%d\n",
				index, g_frame, g_width, g_height, g_out_width, g_out_height, g_upscaling,
				g_hdr_frames, g_inputs_frame == g_frame, g_jitter_x, g_jitter_y, g_jittered_draws,
				g_enabled, g_failed);
			fflush(g_sequence_log);
		}
		release(source); release(srv);
		if (--g_sequence_frames == 0)
		{
			if (g_sequence_log) fclose(g_sequence_log);
			g_sequence_log = nullptr;
			log_line("Four-frame image sequence complete: wddlss-sequence-capture");
		}
	}
}

void capture_dlss_input(ID3D11DeviceContext *context, ID3D11Resource *color)
{
	if (!g_sequence_frames || !g_device || color == nullptr) return;
	wchar_t name[96];
	swprintf_s(name, L"frame-%02u-dlss-input", 4 - g_sequence_frames);
	capture_resource(context, color, name, L"wddlss-sequence-capture");
}

void capture_hdr_pass(ID3D11DeviceContext *context, ID3D11PixelShader *shader)
{
	if (g_hdr_capture_target)
	{
		capture_resource(context, g_hdr_capture_target, L"tonemap-output");
		release(g_hdr_capture_target);
		log_line("HDR input/LUT/output capture complete: wddlss-hdr-capture");
	}
	if (!g_hdr_capture_armed && !g_sequence_frames) return;
	{
		const std::lock_guard<std::mutex> lock(g_shader_mutex);
		const auto entry = g_raw_shaders.find(reinterpret_cast<uint64_t>(shader));
		if (entry == g_raw_shaders.end() || (entry->second != 0x8c850611 && entry->second != 0x7e7c3f8a)) return;
	}
	if (g_sequence_frames)
	{
		ID3D11ShaderResourceView *srv = nullptr;
		ID3D11Resource *source = nullptr;
		context->PSGetShaderResources(0, 1, &srv);
		if (srv) srv->GetResource(&source);
		wchar_t name[96];
		swprintf_s(name, L"frame-%02u-bloom", 4 - g_sequence_frames);
		capture_resource(context, source, name, L"wddlss-sequence-capture");
		release(source); release(srv);
	}
	if (!g_hdr_capture_armed) return;
	g_hdr_capture_armed = false;
	ID3D11ShaderResourceView *views[5] = {};
	context->PSGetShaderResources(0, 5, views);
	const wchar_t *names[] = { L"bloom", L"mask", L"scene-hdr", L"lut", L"exposure" };
	for (UINT i = 0; i < 5; ++i)
	{
		ID3D11Resource *resource = nullptr;
		if (views[i])
		{
			views[i]->GetResource(&resource);
			D3D11_SHADER_RESOURCE_VIEW_DESC view;
			views[i]->GetDesc(&view);
			log_line("HDR input t%u view format=%u", i, view.Format);
		}
		capture_resource(context, resource, names[i]);
		release(resource);
		release(views[i]);
	}
	ID3D11Buffer *constants = nullptr, *staging = nullptr;
	context->PSGetConstantBuffers(0, 1, &constants);
	if (constants)
	{
		D3D11_BUFFER_DESC desc; constants->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (SUCCEEDED(g_device->CreateBuffer(&desc, nullptr, &staging)))
		{
			context->CopyResource(staging, constants);
			D3D11_MAPPED_SUBRESOURCE mapped = {};
			if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
			{
				if (FILE *file = _wfopen((g_dir + L"\\wddlss-hdr-capture\\constants.bin").c_str(), L"wb"))
				{
					fwrite(mapped.pData, 1, desc.ByteWidth, file);
					fclose(file);
				}
				context->Unmap(staging, 0);
			}
		}
	}
	release(staging); release(constants);
	ID3D11RenderTargetView *rtv = nullptr;
	context->OMGetRenderTargets(1, &rtv, nullptr);
	if (rtv)
	{
		D3D11_RENDER_TARGET_VIEW_DESC view;
		rtv->GetDesc(&view);
		log_line("HDR tonemap output view format=%u", view.Format);
	}
	release(rtv);
	g_hdr_capture_target = bound_target(context);
}

void trace_draw(ID3D11DeviceContext *context, uint32_t hash, uint32_t vertex_hash, bool ui)
{
	// An unrecognised resolve is itself a capture target: retain upstream draws.
	if (!g_trace) return;
	ID3D11PixelShader *ps = nullptr;
	ID3D11VertexShader *vs = nullptr;
	ID3D11RenderTargetView *rtv = nullptr;
	ID3D11ShaderResourceView *srv = nullptr;
	context->PSGetShader(&ps, nullptr, nullptr);
	context->VSGetShader(&vs, nullptr, nullptr);
	context->OMGetRenderTargets(1, &rtv, nullptr);
	context->PSGetShaderResources(0, 1, &srv);
	uint32_t raw_ps = 0, raw_vs = 0;
	{
		const std::lock_guard<std::mutex> lock(g_shader_mutex);
		const auto p = g_raw_shaders.find(reinterpret_cast<uint64_t>(ps));
		const auto v = g_raw_shaders.find(reinterpret_cast<uint64_t>(vs));
		if (p != g_raw_shaders.end()) raw_ps = p->second;
		if (v != g_raw_shaders.end()) raw_vs = v->second;
	}
	const auto dump_shader = [&](uint32_t raw, const wchar_t *stage) {
		if (!raw || !g_dumped_shaders.insert(raw).second) return;
		std::vector<uint8_t> code;
		{
			const std::lock_guard<std::mutex> lock(g_shader_mutex);
			const auto entry = g_shader_bytecode.find(raw);
			if (entry != g_shader_bytecode.end()) code = entry->second;
		}
		if (code.empty()) return;
		wchar_t filename[96];
		swprintf_s(filename, L"\\wddlss-pass-capture\\%08x.%ls.cso", raw, stage);
		if (FILE *file = _wfopen((g_dir + filename).c_str(), L"wb"))
		{
			fwrite(code.data(), 1, code.size(), file);
			fclose(file);
		}
	};
	dump_shader(raw_ps, L"ps");
	dump_shader(raw_vs, L"vs");
	D3D11_VIEWPORT vp = {}; UINT count = 1;
	context->RSGetViewports(&count, &vp);
	fprintf(g_trace, "ps=%08x/%08x vs=%08x/%08x ui=%d composed=%d inputs=%d viewport=%.0fx%.0f",
		raw_ps, hash, raw_vs, vertex_hash, ui, g_composed, g_inputs_frame == g_frame, vp.Width, vp.Height);
	const auto describe = [](const char *name, ID3D11View *view) {
		if (!view) return;
		ID3D11Resource *resource = nullptr;
		view->GetResource(&resource);
		ID3D11Texture2D *texture = nullptr;
		if (SUCCEEDED(resource->QueryInterface(&texture)))
		{
			D3D11_TEXTURE2D_DESC desc;
			texture->GetDesc(&desc);
			fprintf(g_trace, " %s=%p:%ux%u/fmt%u", name, resource, desc.Width, desc.Height, desc.Format);
			texture->Release();
		}
		resource->Release();
	};
	describe("rt0", rtv);
	describe("t0", srv);
	ID3D11DepthStencilView *dsv = nullptr;
	context->OMGetRenderTargets(0, nullptr, &dsv);
	describe("dsv", dsv);
	ID3D11DepthStencilState *depth_state = nullptr;
	UINT reference = 0;
	context->OMGetDepthStencilState(&depth_state, &reference);
	D3D11_DEPTH_STENCIL_DESC depth = {};
	depth.DepthEnable = TRUE;
	depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
	depth.DepthFunc = D3D11_COMPARISON_LESS;
	if (depth_state) depth_state->GetDesc(&depth);
	D3D11_DEPTH_STENCIL_VIEW_DESC view = {};
	if (dsv) dsv->GetDesc(&view);
	fprintf(g_trace, " z=%d/func%d/write%d stencil=%d/func%d/ref%u dsvflags=%u", depth.DepthEnable,
		depth.DepthFunc, depth.DepthWriteMask, depth.StencilEnable, depth.FrontFace.StencilFunc, reference, view.Flags);
	release(dsv); release(depth_state);
	fputc('\n', g_trace);
	release(ps); release(vs); release(rtv); release(srv);
}
#endif

bool handle_draw(command_list *cmd_list)
{
	if (!is_d3d11(cmd_list->get_device()))
		return false;
	auto *context = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());
	if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
		return false;

	restore_draw_state(context);

	ID3D11PixelShader *ps = nullptr;
	ID3D11VertexShader *vs = nullptr;
	context->PSGetShader(&ps, nullptr, nullptr);
	context->VSGetShader(&vs, nullptr, nullptr);
	ID3D11PixelShader *const bound_ps = ps; // address only, shader_hash releases it
	const uint32_t hash = shader_hash(ps);
	const uint32_t vertex_hash = shader_hash(vs);
	const bool ui = hash == kUiFlag || hash == kUiMaskFlag || vertex_hash == kUiFlag;
	if (hash == kGridGradientFlag && g_resolved)
		g_pause_grid_seen = true;
#ifdef WDDLSS_DEV
	capture_hdr_pass(context, bound_ps);
	capture_sequence(context, hash, ui);
	trace_draw(context, hash, vertex_hash, ui);
#endif

	const bool scene = apply_viewport(context, vertex_hash != kProjectsFlag, ui);
	apply_mip_bias(context, scene);
	if (scene)
		track_depth_writes(context);
	if (hash != kResolveHash && hash != kResolveNoHistoryHash)
		swap_depth(context, bound_ps, false);
	const bool menu = g_frame > g_last_resolve_frame + 1; // no 3D scene is being resolved

	if (hash == kCopyBackHash && g_skip_copy)
	{
		g_skip_copy = false;
		return true;
	}
	if (hash == kResolveHash || hash == kResolveNoHistoryHash)
	{
		ID3D11DeviceContext1 *context1 = nullptr;
		if (FAILED(context->QueryInterface(&context1)))
			return false;
		if (g_device == nullptr)
			context->GetDevice(&g_device);

		const bool no_history = hash == kResolveNoHistoryHash;
		const bool changed = no_history != g_last_resolve_no_history;
		if (changed) g_reset = true;
		g_last_resolve_no_history = no_history;
		g_last_resolve_frame = g_frame;
		g_resolved = true;
		g_skip_copy = at_resolve(context1);
		if (changed)
			log_line("resolve %s at frame %llu: inputs=%d evaluated=%d SR=%d failed=%d",
				no_history ? "without game history" : "with game history", g_frame,
				g_inputs_frame == g_frame, g_last_eval_frame == g_frame, g_upscaling, g_failed);
		context1->Release();
		return g_skip_copy;
	}

	if (hash == kFinalHash && g_hdr_final != nullptr)
	{
		// RenoDX's settings buffer stays bound from its earlier shaders.
		context->PSGetShader(&g_restore_ps, nullptr, nullptr);
		g_swapped_ps = g_hdr_final;
		context->PSSetShader(g_hdr_final, nullptr, 0);
	}
	const bool stable_dof = g_windy_city2.load(std::memory_order_relaxed) ? g_windy_dof_stable : g_dof_stable;
	const bool stable_lights = g_windy_city2.load(std::memory_order_relaxed) && g_windy_lights_stable;
	if (hash == kWindyBloomDownHash)
		track_game_exposure(context);
	if (hash == kDofDownHash && g_dof && ((stable_dof && g_upscaling) || stable_lights) &&
		g_enabled && !g_failed && !g_composed &&
		g_inputs_frame == g_frame)
		stabilize_blur_input(context, g_dof_history, !(stable_dof && g_upscaling));
	if (hash == kWindyBloomDownHash && stable_lights && g_enabled && !g_failed && !g_composed &&
		g_inputs_frame == g_frame)
		stabilize_blur_input(context, g_bloom_history, true);
	if (hash == kDofHash && !g_dof)
		return pass_through(context, 0);

	if (!g_enabled || g_failed || (g_inputs_frame != g_frame && !(menu && late_resolve() && g_feature != nullptr)))
		return false;
	if (hash == kSmaaBlendHash)
		return pass_through(context, 1); // the spatial SMAA would blur DLSS's input or output
	if (!late_resolve())
		return false;

	if (hash == kFinalHash)
	{
		at_final(context);
		return false;
	}
	if (!g_composed && ui)
	{
		ID3D11Resource *target = bound_target(context);
		if (target != nullptr && is_frame(target))
			compose(context, target);
		release(target);
	}
	if (g_composed)
	{
		redirect_ui(context);
		ID3D11Resource *target = bound_target(context);
		if (hash == kUiMaskFlag && target != nullptr && target == g_ui)
			fix_ui_mask(context);
		release(target);
	}
	return false;
}

bool on_dispatch(command_list *cmd_list, uint32_t, uint32_t, uint32_t)
{
	if (!is_d3d11(cmd_list->get_device()))
		return false;
	auto *context = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());
	if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
		return false;
	restore_depth(context);
	ID3D11ComputeShader *shader = nullptr;
	context->CSGetShader(&shader, nullptr, nullptr);
	swap_depth(context, shader, true);
	if (shader != nullptr)
		shader->Release();
	return false;
}

bool on_draw(command_list *cmd_list, uint32_t, uint32_t, uint32_t, uint32_t)
{
	return handle_draw(cmd_list);
}

bool on_draw_indexed(command_list *cmd_list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t)
{
	return handle_draw(cmd_list);
}

bool on_draw_indirect(command_list *cmd_list, indirect_command type, resource, uint64_t, uint32_t, uint32_t)
{
	return type != indirect_command::dispatch && handle_draw(cmd_list);
}

// Whether a vertex shader reads a projection matrix. Screen quads of post passes
// do not; world geometry does, however few vertices it has (glows, decals).
bool uses_projection(const void *code, size_t size)
{
	ID3D11ShaderReflection *reflection = nullptr;
	if (FAILED(D3DReflect(code, size, __uuidof(ID3D11ShaderReflection), reinterpret_cast<void **>(&reflection))))
		return false;
	D3D11_SHADER_DESC shader = {};
	reflection->GetDesc(&shader);
	bool found = false;
	for (UINT i = 0; i < shader.ConstantBuffers && !found; ++i)
	{
		ID3D11ShaderReflectionConstantBuffer *buffer = reflection->GetConstantBufferByIndex(i);
		D3D11_SHADER_BUFFER_DESC description = {};
		if (FAILED(buffer->GetDesc(&description)))
			continue;
		for (UINT v = 0; v < description.Variables && !found; ++v)
		{
			D3D11_SHADER_VARIABLE_DESC variable = {};
			if (FAILED(buffer->GetVariableByIndex(v)->GetDesc(&variable)) || (variable.uFlags & D3D_SVF_USED) == 0)
				continue;
			const std::string_view name(variable.Name);
			found = name.find("Proj") != std::string_view::npos && name.find("Inv") == std::string_view::npos &&
				name.find("Previous") == std::string_view::npos && name.find("Shadow") == std::string_view::npos;
		}
	}
	reflection->Release();
	return found;
}

uint32_t depth_slots(const void *code, size_t size)
{
	ID3D11ShaderReflection *reflection = nullptr;
	if (FAILED(D3DReflect(code, size, __uuidof(ID3D11ShaderReflection), reinterpret_cast<void **>(&reflection))))
		return 0;
	D3D11_SHADER_DESC shader = {};
	reflection->GetDesc(&shader);
	uint32_t slots = 0;
	for (UINT i = 0; i < shader.BoundResources; ++i)
	{
		D3D11_SHADER_INPUT_BIND_DESC binding = {};
		if (FAILED(reflection->GetResourceBindingDesc(i, &binding)) || binding.Type != D3D_SIT_TEXTURE || binding.BindPoint >= 32)
			continue;
		const std::string_view name(binding.Name);
		if (name.find("Depth") != std::string_view::npos && name.find("Shadow") == std::string_view::npos)
			slots |= 1u << binding.BindPoint;
	}
	reflection->Release();
	return slots;
}

void on_init_pipeline(device *device, pipeline_layout, uint32_t count, const pipeline_subobject *subobjects, pipeline handle)
{
	if (!is_d3d11(device))
		return;
	for (uint32_t i = 0; i < count; ++i)
	{
		const bool pixel = subobjects[i].type == pipeline_subobject_type::pixel_shader;
		if (pixel || subobjects[i].type == pipeline_subobject_type::compute_shader)
		{
			const auto *code = static_cast<const shader_desc *>(subobjects[i].data);
			if (const uint32_t slots = depth_slots(code->code, code->code_size))
			{
				const std::lock_guard<std::mutex> lock(g_shader_mutex);
				g_depth_slots[handle.handle] = slots;
			}
		}
		if (!pixel && subobjects[i].type != pipeline_subobject_type::vertex_shader)
			continue;
		const auto *desc = static_cast<const shader_desc *>(subobjects[i].data);
		const uint8_t *bytes = static_cast<const uint8_t *>(desc->code);
		uint32_t hash = 2166136261u;
		for (size_t k = 0; k < desc->code_size; ++k)
			hash = (hash ^ bytes[k]) * 16777619u;
#ifdef WDDLSS_DEV
		{
			const std::lock_guard<std::mutex> lock(g_shader_mutex);
			g_raw_shaders[handle.handle] = hash;
			g_shader_bytecode.try_emplace(hash, bytes, bytes + desc->code_size);
		}
#endif
		if (pixel)
		{
			const uint32_t mapped = game_hash(hash);
			if (mapped != hash)
				g_windy_city2.store(true, std::memory_order_relaxed);
			hash = mapped == kResolveTransitionHash ? kResolveNoHistoryHash : mapped;
		}

		if (pixel && (hash == kRenodxFinalHash || hash == kRenodxRebuiltFinalHash || hash == kRenodxWindyFinalHash))
		{
			const bool windy_final = hash == kRenodxWindyFinalHash;
			release(g_hdr_final);
			g_hdr_final = reinterpret_cast<ID3D11PixelShader *>(handle.handle);
			g_hdr_final->AddRef();
			log_line("RenoDX output shader found");
			if (!windy_final)
				continue;
			// This replacement also runs in SR: retain the final-pass role so
			// the game samples our display-size scene/HUD target.
			hash = kFinalHash;
		}
		if (!pixel || (hash != kResolveHash && hash != kResolveNoHistoryHash && hash != kCopyBackHash &&
			hash != kSmaaBlendHash && hash != kFinalHash && hash != kDofHash && hash != kDofDownHash &&
			hash != kWindyBloomDownHash))
		{
			// The HUD shaders name their constant buffer in the reflection data.
			const std::string_view code(reinterpret_cast<const char *>(bytes), desc->code_size);
			if (code.find("FireUiPrimitive") != std::string_view::npos)
				hash = pixel && code.find("_PostFxMaskViewportSize") != std::string_view::npos &&
					code.find("PostFxMaskTexture") != std::string_view::npos ? kUiMaskFlag : kUiFlag;
			else if (pixel && code.find("GridGradient") != std::string_view::npos)
				hash = kGridGradientFlag;
			else if (!pixel && uses_projection(bytes, desc->code_size))
				hash = kProjectsFlag;
			else
				continue;
		}
		const std::lock_guard<std::mutex> lock(g_shader_mutex);
		g_shaders[handle.handle] = hash;
	}
}

void on_destroy_pipeline(device *, pipeline handle)
{
	const std::lock_guard<std::mutex> lock(g_shader_mutex);
	g_shaders.erase(handle.handle);
	g_depth_slots.erase(handle.handle);
#ifdef WDDLSS_DEV
	g_raw_shaders.erase(handle.handle);
#endif
}

float halton(uint32_t index, uint32_t base)
{
	float result = 0.0f, fraction = 1.0f;
	for (; index != 0; index /= base)
	{
		fraction /= base;
		result += fraction * (index % base);
	}
	return result;
}

void save_settings()
{
	reshade::set_config_value(nullptr, "WDDLSS", "Enabled", g_enabled);
	reshade::set_config_value(nullptr, "WDDLSS", "HotkeysEnabled", g_hotkeys_enabled);
	reshade::set_config_value(nullptr, "WDDLSS", "Model", g_model);
	reshade::set_config_value(nullptr, "WDDLSS", "JitterMode", g_jitter_mode);
	reshade::set_config_value(nullptr, "WDDLSS", "Sharpness", g_sharpness);
	reshade::set_config_value(nullptr, "WDDLSS", "DepthFix", g_fix_depth);
	reshade::set_config_value(nullptr, "WDDLSS", "DepthOfField", g_dof);
	reshade::set_config_value(nullptr, "WDDLSS", "StableDepthOfField", g_dof_stable);
	reshade::set_config_value(nullptr, "WDDLSS", "WindyCityStableDepthOfField", g_windy_dof_stable);
	reshade::set_config_value(nullptr, "WDDLSS", "WindyCityStableDistantLights", g_windy_lights_stable);
	reshade::set_config_value(nullptr, "WDDLSS", "Quality", g_quality);
	reshade::set_config_value(nullptr, "WDDLSS", "MipOffset", g_mip_offset);
	reshade::set_config_value(nullptr, "WDDLSS", "JitterStrength", g_jitter_strength);
}

void set_enabled(bool enabled)
{
	g_enabled = enabled;
	g_reset = true;
	log_line("DLAA %s", g_enabled ? "on" : "off (game Temporal SMAA)");
}

void set_jitter_mode(int mode)
{
	g_jitter_mode = mode;
	g_reset = true;
	log_line("jitter mode %d (%s)", mode, kJitterModeNames[mode]);
}

void on_present(effect_runtime *runtime)
{
	if (!is_d3d11(runtime->get_device()))
		return;
	static bool f8_down = false, f9_down = false;
	const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
	const bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;

	++g_frame;
#ifdef WDDLSS_DEV
	if (g_sequence_frames && g_frame >= g_sequence_deadline)
	{
		g_sequence_frames = 0;
		if (g_sequence_log) fclose(g_sequence_log);
		g_sequence_log = nullptr;
		log_line("Image sequence stopped: final pass was not recognised within eight frames");
	}
	static bool f10_down = false;
	const bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
	const bool capture_key = g_hotkeys_enabled && f10 && !f10_down;
	const std::wstring sequence_request = g_dir + L"\\wddlss_capture_sequence";
	if ((GetFileAttributesW(sequence_request.c_str()) != INVALID_FILE_ATTRIBUTES ||
		capture_key || g_trace_requested) && !g_sequence_frames)
	{
		DeleteFileW(sequence_request.c_str());
		g_sequence_frames = 4;
		g_sequence_deadline = g_frame + 8;
		CreateDirectoryW((g_dir + L"\\wddlss-sequence-capture").c_str(), nullptr);
		g_sequence_log = _wfopen((g_dir + L"\\wddlss-sequence-capture\\frames.txt").c_str(), L"w");
		log_line("Four-frame image/resolve-constant capture armed");
	}
	const std::wstring hdr_request = g_dir + L"\\wddlss_capture_hdr";
	if (GetFileAttributesW(hdr_request.c_str()) != INVALID_FILE_ATTRIBUTES)
	{
		DeleteFileW(hdr_request.c_str());
		g_hdr_capture_armed = true;
		log_line("HDR source/LUT readback armed");
	}
	if (g_trace) { fclose(g_trace); g_trace = nullptr; log_line("SR frame trace saved: wddlss-trace.log"); }
	const std::wstring request = g_dir + L"\\wddlss_trace";
	const bool requested = GetFileAttributesW(request.c_str()) != INVALID_FILE_ATTRIBUTES;
	// Trigger files wait for SR gameplay instead of capturing the title screen.
	// F10/the overlay can also capture menus.
	if (capture_key || g_trace_requested ||
		(requested && g_upscaling && g_frame <= g_last_resolve_frame + 1))
	{
		g_trace_requested = false;
		if (requested) DeleteFileW(request.c_str());
		CreateDirectoryW((g_dir + L"\\wddlss-pass-capture").c_str(), nullptr);
		g_dumped_shaders.clear();
		g_trace = _wfopen((g_dir + L"\\wddlss-trace.log").c_str(), L"w");
		if (g_trace) fprintf(g_trace, "core built %s %s; frame=%llu last-resolve=%llu enabled=%d failed=%d render=%ux%u output=%ux%u HDR=%d\n",
			__DATE__, __TIME__, g_frame, g_last_resolve_frame, g_enabled, g_failed,
			g_width, g_height, g_out_width, g_out_height, g_hdr_frames);
	}
	f10_down = f10;
#endif
	// The game only keeps the scale when it saves its own settings, so the preset
	// is written again once the engine's settings object exists and a scene runs.
	if (!g_quality_applied && g_quality >= 0 && g_quality < kQualities && g_frame <= g_last_resolve_frame + 1)
		if (float *factor = render_factor())
		{
			*factor = kQualityFactors[g_quality];
			g_quality_applied = true;
			g_reset = true;
			log_line("restored render scale factor %.3f", *factor);
		}
	if (g_hotkeys_enabled && f8 && !f8_down)
	{
		set_enabled(!g_enabled);
		save_settings();
	}
	if (g_hotkeys_enabled && f9 && !f9_down)
	{
		set_jitter_mode((g_jitter_mode + 1) % kJitterModes);
		save_settings();
	}
	f8_down = f8;
	f9_down = f9;

	uint32_t width = 0, height = 0;
	runtime->get_screenshot_width_and_height(&width, &height);
	g_screen_width = width;
	g_screen_height = height;
	// The pause menu draws its world grid after the temporal resolve against
	// the scene depth. Cycling scene jitter under that late, unresolved effect
	// makes its depth tests shimmer. Keep DLSS running with zero jitter while
	// the effect is present, and reset history at both transitions.
	if (g_pause_grid != g_pause_grid_seen)
	{
		g_pause_grid = g_pause_grid_seen;
		g_reset = true;
		log_line("pause grid background %s; %s jitter", g_pause_grid ? "on" : "off",
			g_pause_grid ? "stationary" : "normal");
	}
	g_pause_grid_seen = false;

	// Offset for the next frame, in render pixels, y down. Upscaling needs more
	// phases, by the square of the scale.
	const float ratio = g_upscaling && g_width != 0 ? static_cast<float>(g_out_width) / g_width : 1.0f;
	g_phase = g_phase % static_cast<uint32_t>(std::ceil(8.0f * ratio * ratio)) + 1;
	g_jitter_x = halton(g_phase, 2) - 0.5f;
	g_jitter_y = halton(g_phase, 3) - 0.5f;
	if (g_jitter_mode == 1 || g_jitter_mode == 3) g_jitter_x = -g_jitter_x;
	if (g_jitter_mode == 2 || g_jitter_mode == 3) g_jitter_y = -g_jitter_y;
	if (g_jitter_mode == 4 || g_pause_grid) g_jitter_x = g_jitter_y = 0.0f;
	g_jitter_x *= g_jitter_strength;
	g_jitter_y *= g_jitter_strength;

	g_resolved = false;
	g_depth_dirty = true;
	g_composed = false;
	g_ui_source = nullptr;
	g_skip_copy = false;
	g_last_jittered_draws = g_jittered_draws;
	g_jittered_draws = 0;
}

void draw_settings(effect_runtime *)
{
	static auto headlights = headlight_shadows::inspect(g_dir);
#ifdef WDDLSS_DEV
	ImGui::Text("Core built %s %s", __DATE__, __TIME__);
	if (ImGui::Button("Capture trace and four image frames (F10)")) g_trace_requested = true;
#endif
	bool enabled = g_enabled;
	if (ImGui::Checkbox("DLSS (F8), off = game anti-aliasing and stretch", &enabled))
	{
		set_enabled(enabled);
		save_settings();
	}
	int mode = g_jitter_mode;
	if (ImGui::Combo("Jitter (F9)", &mode, kJitterModeNames, kJitterModes))
	{
		set_jitter_mode(mode);
		save_settings();
	}
	if (float *factor = render_factor())
	{
		int quality = -1;
		for (int i = 0; i < kQualities; ++i)
			if (std::fabs(*factor - kQualityFactors[i]) < 0.01f)
				quality = i;
		// The engine reads the factor every frame and saves it with its settings.
		if (ImGui::Combo("Quality", &quality, kQualityNames, kQualities) && quality >= 0)
		{
			*factor = kQualityFactors[quality];
			g_reset = true;
			g_quality = quality;
			g_quality_applied = true;
			save_settings();
			log_line("render scale factor %.3f", *factor);
		}
	}
	else
		ImGui::TextUnformatted("Render scale setting not found in this game version.");
	int model = 0;
	for (int i = 0; i < static_cast<int>(std::size(kModels)); ++i)
		if (kModels[i] == g_model) model = i;
	if (ImGui::Combo("DLSS model", &model, kModelNames, static_cast<int>(std::size(kModels))))
	{
		g_model = kModels[model];
		g_reset = true;
		// A failed feature request may be retried with another model. The last
		// initialization shader only exists after all startup resources succeeded.
		if (g_params && g_clean_state && g_sharpen_shader) g_failed = false;
		save_settings();
	}
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Default uses the DLSS runtime's choice. Support depends on the installed runtime and driver overrides. Changes recreate DLSS without restarting the game.");
	if (ImGui::SliderFloat("Jitter strength", &g_jitter_strength, 0.0f, 1.0f, "%.2f"))
		save_settings();
	// 1.0 and above cancels the bias in every upscaling preset.
	if (ImGui::SliderFloat("Texture mip offset", &g_mip_offset, -1.0f, 1.6f, "%.2f"))
		save_settings();
	if (ImGui::Checkbox("Depth of field", &g_dof))
		save_settings();
	const bool windy_city2 = g_windy_city2.load(std::memory_order_relaxed);
	bool &stable_dof = windy_city2 ? g_windy_dof_stable : g_dof_stable;
	if (ImGui::Checkbox("Stable depth of field (upscaling)", &stable_dof))
		save_settings();
	if (windy_city2)
		ImGui::TextDisabled("Off by default with Windy City II to avoid ghosting.");
	if (windy_city2 && ImGui::Checkbox("Stabilize distant lights", &g_windy_lights_stable))
		save_settings();
	if (headlights.available)
	{
		bool shadows = headlights.enabled;
		if (ImGui::Checkbox("Car headlight shadows (Windy City II)", &shadows))
		{
			headlights = headlight_shadows::set(g_dir, shadows);
			log_line("Windy City headlight shadows: %s, %s", headlights.enabled ? "on" : "off",
				headlights.message.empty() ? "applies next game launch" : headlights.message.c_str());
		}
		ImGui::TextDisabled("Changes apply at the next game launch.");
	}
	if (!headlights.message.empty()) ImGui::TextWrapped("%s", headlights.message.c_str());
	if (ImGui::Checkbox("Depth correction", &g_fix_depth))
		save_settings();
	if (ImGui::SliderFloat("Sharpness", &g_sharpness, 0.0f, 1.0f, "%.2f"))
		save_settings();
	if (ImGui::Checkbox("Enable hotkeys", &g_hotkeys_enabled))
	{
		save_settings();
		log_line("hotkeys %s", g_hotkeys_enabled ? "enabled" : "disabled");
	}
	if (!g_hotkeys_enabled)
		ImGui::TextDisabled("Keyboard shortcuts are off. Overlay controls remain available.");

	ImGui::Separator();
	if (g_frame > g_last_resolve_frame + 5)
		ImGui::TextUnformatted("Resolve pass not running. Set the game's anti-aliasing to Temporal SMAA.");
	else if (g_failed)
		ImGui::TextUnformatted("DLSS failed to start, see wddlss.log.");
	else
	{
		ImGui::Text("Resolution: %u x %u -> %u x %u", g_width, g_height, g_out_width, g_out_height);
		ImGui::Text("Jittered draws last frame: %u", g_last_jittered_draws);
	}
}

void shutdown()
{
	if (g_device != nullptr)
	{
		ID3D11DeviceContext *context = nullptr;
		g_device->GetImmediateContext(&context);
		restore_draw_state(context);
		release_bias(context);
		context->Release();
	}
	if (g_feature != nullptr)
		NVSDK_NGX_D3D11_ReleaseFeature(g_feature);
	g_feature = nullptr;
	if (g_params != nullptr)
	{
		NVSDK_NGX_D3D11_DestroyParameters(g_params);
		NVSDK_NGX_D3D11_Shutdown1(g_device);
		g_params = nullptr;
	}
	release(g_motion);
	release(g_depth);
	release(g_output);
	release(g_final);
	release(g_low_color);
	release(g_clean);
	release(g_clean_shader);
	release(g_linear_shader);
	release(g_encode_shader);
	release(g_display_exposure_shader);
	release(g_restore_ps);
	release(g_hdr_final);
	release(g_depth_copy);
	release(g_game_exposure);
	release(g_neutral_exposure);
	g_game_exposure_frame = ~uint64_t(0);
	g_created_external_exposure = false;
	g_created_late_resolve = false;
	release(g_depth_shader);
	release(g_ui_depth_vs);
	release(g_ui_depth_ps);
	release(g_ui_depth_state);
	release(g_dof_shader);
	for (auto *history : { &g_dof_history, &g_bloom_history })
	{
		release(history->colour[0]); release(history->colour[1]);
		release(history->depth[0]); release(history->depth[1]);
		*history = {};
	}
	release(g_dof_original);
	g_dof_replacement = nullptr;
	for (const Swapped &entry : g_swapped)
		entry.original->Release();
	g_swapped.clear();
	release(g_mask_shader);
	release(g_mask_uav);
	release(g_mask_scratch);
	release(g_mask_constants);
	release(g_mask_scale);
	release(g_restore_constants);
	g_restore_constants_pending = false;
	release(g_high_color);
	release_ui();
	release(g_restore_srv);
	release(g_convert_shader);
	release(g_stretch_shader);
	release(g_linear);
	release_bias(nullptr);
	release(g_edge_column);
	release(g_edge_row);
	release(g_sharpen_constants);
	release(g_sharpen_shader);
	release(g_inputs_shader);
	release(g_clean_state);
	release(g_device);
	g_scene_depth = nullptr;
	g_width = g_height = g_out_width = g_out_height = 0;
	g_failed = false;
}


void on_destroy_device(device *device)
{
	if (g_device != nullptr && reinterpret_cast<ID3D11Device *>(device->get_native()) == g_device)
		shutdown();
}

void load_settings()
{
	reshade::get_config_value(nullptr, "WDDLSS", "Enabled", g_enabled);
	reshade::get_config_value(nullptr, "WDDLSS", "HotkeysEnabled", g_hotkeys_enabled);
	reshade::get_config_value(nullptr, "WDDLSS", "Model", g_model);
	bool supported_model = false;
	for (unsigned model : kModels) supported_model |= model == g_model;
	if (!supported_model) g_model = 0;
	reshade::get_config_value(nullptr, "WDDLSS", "JitterMode", g_jitter_mode);
	reshade::get_config_value(nullptr, "WDDLSS", "Sharpness", g_sharpness);
	reshade::get_config_value(nullptr, "WDDLSS", "DepthFix", g_fix_depth);
	reshade::get_config_value(nullptr, "WDDLSS", "DepthOfField", g_dof);
	reshade::get_config_value(nullptr, "WDDLSS", "StableDepthOfField", g_dof_stable);
	reshade::get_config_value(nullptr, "WDDLSS", "WindyCityStableDepthOfField", g_windy_dof_stable);
	reshade::get_config_value(nullptr, "WDDLSS", "WindyCityStableDistantLights", g_windy_lights_stable);
	reshade::get_config_value(nullptr, "WDDLSS", "Quality", g_quality);
	reshade::get_config_value(nullptr, "WDDLSS", "MipOffset", g_mip_offset);
	reshade::get_config_value(nullptr, "WDDLSS", "JitterStrength", g_jitter_strength);
	if (g_jitter_mode < 0 || g_jitter_mode >= kJitterModes)
		g_jitter_mode = 0;
}

}

#ifndef WDDLSS_DEV
extern "C" __declspec(dllexport) const char *NAME = "Watch Dogs DLSS";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA and DLSS upscaling in place of Temporal SMAA. F8 on/off, F9 jitter mode.";

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		if (!reshade::register_addon(module))
			return FALSE;

		wchar_t path[MAX_PATH];
		GetModuleFileNameW(module, path, MAX_PATH);
		g_dir = path;
		g_dir.resize(g_dir.find_last_of(L'\\'));
		g_log = _wfopen((g_dir + L"\\wddlss.log").c_str(), L"w");

		load_settings();

		reshade::register_overlay("Watch Dogs DLAA", draw_settings);
		reshade::register_event<reshade::addon_event::init_pipeline>(on_init_pipeline);
		reshade::register_event<reshade::addon_event::destroy_pipeline>(on_destroy_pipeline);
		reshade::register_event<reshade::addon_event::dispatch>(on_dispatch);
		reshade::register_event<reshade::addon_event::draw>(on_draw);
		reshade::register_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
		reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(on_draw_indirect);
		reshade::register_event<reshade::addon_event::reshade_present>(on_present);
		reshade::register_event<reshade::addon_event::destroy_device>(on_destroy_device);
	}
	else if (reason == DLL_PROCESS_DETACH)
	{
		reshade::unregister_addon(module);
		if (g_log != nullptr)
			fclose(g_log);
	}
	return TRUE;
}

#else
namespace {
bool dev_start(const wddev::Host *host)
{
	if (!host || !host->owner || !host->reshade || !host->dir || !host->imgui)
		return false;
	reshade::internal::get_current_module_handle(host->owner);
	reshade::internal::get_reshade_module_handle(host->reshade);
	imgui_function_table_instance() = host->imgui;
	g_dir = host->dir;
	g_log = _wfopen((g_dir + L"\\wddlss.log").c_str(), L"a");
	load_settings();
	log_line("development core built %s %s", __DATE__, __TIME__);
	return true;
}
void dev_stop()
{
	if (g_sequence_log) fclose(g_sequence_log);
	g_sequence_log = nullptr;
	release(g_hdr_capture_target);
	if (g_trace) fclose(g_trace);
	g_trace = nullptr;
	shutdown();
	{
		const std::lock_guard<std::mutex> lock(g_shader_mutex);
		g_shaders.clear();
		g_depth_slots.clear();
		g_raw_shaders.clear();
		g_shader_bytecode.clear();
		g_dumped_shaders.clear();
	}
	log_line("development core stopped");
	if (g_log) fclose(g_log);
	g_log = nullptr;
}
const wddev::Core kDevCore = {
	wddev::kVersion, sizeof(wddev::Core), dev_start, dev_stop,
	on_init_pipeline, on_destroy_pipeline, on_destroy_device,
	on_draw, on_draw_indexed, on_draw_indirect, on_dispatch, on_present, draw_settings
};
}
extern "C" __declspec(dllexport) const wddev::Core *wd_get_core_api(uint32_t version, uint32_t size)
{
	return version == wddev::kVersion && size == sizeof(wddev::Core) ? &kDevCore : nullptr;
}
#endif
