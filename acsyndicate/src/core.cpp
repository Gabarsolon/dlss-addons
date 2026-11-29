// AC Syndicate DLAA: the hot swappable part (acsdlss_core.dll), see loader.cpp.
//
// With anti-aliasing set to FXAA the game runs FXAA and then its own temporal
// pass. The FXAA draw is turned into a plain copy, and DLSS (DLAA) replaces the
// temporal draw, fed with the game's depth, motion vectors and camera jitter.

#include "host.h"
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>
#include <atomic>
#include <cmath>
#include <unordered_map>

// Development builds (ACS_DEV) carry the capture and test code and are loaded as
// a separate DLL by loader.cpp. The release (ACS_SINGLE) is one file: the loader
// calls these directly, and none of the test code is built.
#ifdef ACS_SINGLE
#define CORE_EXPORT extern "C"
#else
#define CORE_EXPORT extern "C" __declspec(dllexport)
#endif

namespace {

constexpr uint32_t kFxaaHash = 0x05551a09;
constexpr uint32_t kHudHash = 0x06a98a66;     // blends the 2x multisampled HUD layer onto the frame
constexpr uint32_t kStretchHash = 0x3fc07d53; // plain copy; with a larger target, the stretch to the screen
constexpr uint32_t kTaaHashes[] = { 0x48f1ac4e, 0xc3b53fc5 };
// camera motion from depth into the motion target; its first input is device depth
constexpr uint32_t kMotionHashes[] = { 0xf85dcf04, 0x5eb04017, 0xc4db27e6 };

std::wstring g_dir;
FILE *g_log = nullptr;

ID3D11Device *g_device = nullptr;
ID3DDeviceContextState *g_clean_state = nullptr;
ID3D11ComputeShader *g_decode = nullptr;
NVSDK_NGX_Parameter *g_params = nullptr;
NVSDK_NGX_Handle *g_feature = nullptr;

ID3D11Texture2D *g_motion = nullptr, *g_output = nullptr;
ID3D11ShaderResourceView *g_marks = nullptr;
ID3D11Texture2D *g_bias_mask = nullptr;
ID3D11UnorderedAccessView *g_bias_uav = nullptr;
float g_bias_strength = 1.0f;
ID3D11UnorderedAccessView *g_motion_uav = nullptr;
UINT g_width = 0, g_height = 0;
ID3D11Buffer *g_pass_copy = nullptr; // the motion pass's constants
ID3D11ShaderResourceView *g_depth_srv = nullptr; // this frame's, from the motion pass
ID3D11Buffer *g_jitter_staging[2] = {};
float g_jitter[2][2] = {}; // by frame parity

bool g_enabled = true, g_failed = false, g_inverted = false, g_depth_known = false;
int g_sign = 0;
uint64_t g_frame = 0, g_last_eval = 0, g_depth_frame = 0, g_fxaa_frame = 0, g_fxaa_seen = 0;
uint32_t g_evaluations = 0;
// The motion pass is recorded on deferred contexts, on other threads.
std::mutex g_depth_mutex;
std::unordered_map<uint64_t, bool> g_cleared; // depth resource -> cleared to 0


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

// The camera motion the game stores in its 10 bit motion texture, worked out
// again at full precision with the same matrices, because the camera's slow sway
// is smaller than that texture can hold. The result includes the change of
// camera jitter (twice this frame's offset), which DLSS must not see.
const char kDecodeSource[] = R"(
cbuffer Constants : register(b0) { float2 Jitter; float Strength; float Padding; };
cbuffer MotionPass : register(b1) { float4 V[31]; };      // the motion pass: rows 27..30 screen to world
cbuffer TemporalPass : register(b2) { float4 T[14]; };  // temporal pass: rows 8..11 world to last screen
// Moved: our viewport offset then minus now. Change: DLSS jitter now minus then.
cbuffer Flow : register(b3) { float2 Moved; float2 Change; float Estimate; float3 Unused; };
Texture2D<float4> Previous : register(t2); // the last two input pictures
Texture2D<float4> Current : register(t3);
SamplerState Linear : register(s0);
Texture2D<float> Depth : register(t0);
Texture2D<float4> Marks : register(t1); // the game's motion texture: alpha marks moving objects
RWTexture2D<float2> Motion : register(u0);
RWTexture2D<unorm float> Bias : register(u1);
float Luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
// How different the 5x5 around p now is from the 5x5 around "from" last frame.
float Cost(int2 p, float2 from, float2 size)
{
	float sum = 0.0;
	for (int y = -2; y <= 2; ++y)
		for (int x = -2; x <= 2; ++x)
			sum += abs(Luma(Current.Load(int3(clamp(p + int2(x, y), int2(0, 0), int2(size) - 1), 0)).rgb) -
				Luma(Previous.SampleLevel(Linear, (from + float2(x, y)) / size, 0).rgb));
	return sum / 25.0;
}
float Fraction(float before, float at, float after)
{
	const float bend = before - 2.0 * at + after;
	return bend > 1e-5 ? clamp(0.5 * (before - after) / bend, -0.5, 0.5) : 0.0;
}
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	float2 size;
	Motion.GetDimensions(size.x, size.y);
	if (any(id.xy >= uint2(size)))
		return;
	const float2 uv = (id.xy + 0.5) / size;
	const float4 screen = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), Depth.Load(int3(id.xy, 0)), 1.0);
	const float4 world = float4(float3(dot(screen, V[27]), dot(screen, V[28]), dot(screen, V[29])) / dot(screen, V[30]), 1.0);
	const float2 before = float2(dot(world, T[8]), dot(world, T[9])) / dot(world, T[11]) * float2(0.5, -0.5) + 0.5;
	const bool moving = Marks.Load(int3(id.xy, 0)).a > 0.5;
	Motion[id.xy] = (before - uv) * size + 2.0 * Jitter;
	Bias[id.xy] = moving ? Strength : 0.0;
	if (!moving || Estimate == 0.0)
		return;

	// Moving objects have no motion vectors: look for this piece of the picture in
	// the last one, around where the camera's motion alone would put it.
	const float2 expected = (before - uv) * size + Moved;
	// Or around where it already is: the camera follows its character, who then
	// stays put on screen while the camera's motion says many pixels.
	float2 start = expected;
	const float2 still = -Change;
	if (Cost(id.xy, id.xy + 0.5 + still, size) < Cost(id.xy, id.xy + 0.5 + expected, size))
		start = still;
	const float2 centre = id.xy + 0.5 + start;
	int2 best = int2(0, 0);
	float lowest = Cost(id.xy, centre, size) - 0.004; // staying put wins ties
	for (int y = -4; y <= 4; ++y)
		for (int x = -4; x <= 4; ++x)
		{
			const float cost = Cost(id.xy, centre + float2(x, y), size) + 0.0006 * length(float2(x, y));
			if (cost < lowest)
			{
				lowest = cost;
				best = int2(x, y);
			}
		}
	const float2 found = centre + best;
	const float at = Cost(id.xy, found, size);
	const float2 fine = float2(
		Fraction(Cost(id.xy, found - float2(1, 0), size), at, Cost(id.xy, found + float2(1, 0), size)),
		Fraction(Cost(id.xy, found - float2(0, 1), size), at, Cost(id.xy, found + float2(0, 1), size)));
	Motion[id.xy] = start + best + fine + Change;
	// a good match can be trusted with history; a poor one keeps the current frame
	Bias[id.xy] = Strength * saturate((at - 0.02) / 0.05);
}
)";

// The HUD layer (premultiplied alpha, 2 samples) over the upscaled picture.
const char kComposeSource[] = R"(
Texture2D<float4> Scene : register(t0);
Texture2DMS<float4, 2> Hud : register(t1);
SamplerState Linear : register(s0);
RWTexture2D<unorm float4> Target : register(u0);
float4 Load(int2 p, int2 size)
{
	p = clamp(p, int2(0, 0), size - 1);
	return 0.5 * (Hud.Load(p, 0) + Hud.Load(p, 1));
}
// A scene smaller than the screen (map, menus): Catmull-Rom, kept inside the four
// nearest texels so that edges do not ring. Same size: the texel itself.
float3 ScenePixel(uint2 id, float2 size)
{
	float2 from;
	Scene.GetDimensions(from.x, from.y);
	if (all(from == size))
		return Scene.Load(int3(id, 0)).rgb;
	const float2 at = (id + 0.5) / size * from - 0.5;
	const int2 p = int2(floor(at));
	const float2 f = at - p;
	float weights[4][2];
	for (int axis = 0; axis < 2; ++axis)
	{
		const float t = f[axis];
		weights[0][axis] = t * (-0.5 + t * (1.0 - 0.5 * t));
		weights[1][axis] = 1.0 + t * t * (-2.5 + 1.5 * t);
		weights[2][axis] = t * (0.5 + t * (2.0 - 1.5 * t));
		weights[3][axis] = t * t * (-0.5 + 0.5 * t);
	}
	float3 sum = 0.0, lo = 1.0, hi = 0.0;
	for (int y = 0; y < 4; ++y)
		for (int x = 0; x < 4; ++x)
		{
			const float3 c = Scene.Load(int3(clamp(p + int2(x - 1, y - 1), int2(0, 0), int2(from) - 1), 0)).rgb;
			sum += c * weights[x][0] * weights[y][1];
			if ((x == 1 || x == 2) && (y == 1 || y == 2))
			{
				lo = min(lo, c);
				hi = max(hi, c);
			}
		}
	return clamp(sum, lo, hi);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	float2 size;
	Target.GetDimensions(size.x, size.y);
	if (any(id.xy >= uint2(size)))
		return;
	int2 low;
	int samples;
	Hud.GetDimensions(low.x, low.y, samples);
	const float2 at = (id.xy + 0.5) / size * low - 0.5;
	const int2 p = int2(floor(at));
	const float2 f = at - p;
	const float4 hud = lerp(lerp(Load(p, low), Load(p + int2(1, 0), low), f.x),
		lerp(Load(p + int2(0, 1), low), Load(p + int2(1, 1), low), f.x), f.y);
	const float3 scene = ScenePixel(id.xy, size);
	Target[id.xy] = float4(hud.rgb + scene * (1.0 - hud.a), 1.0);
}
)";

// Super resolution state. The screen size is learnt from the stretch pass.
UINT g_screen_width = 0, g_screen_height = 0, g_out_width = 0, g_out_height = 0;
ID3D11ComputeShader *g_compose = nullptr;
ID3D11SamplerState *g_linear = nullptr;
ID3D11Texture2D *g_final = nullptr;
ID3D11UnorderedAccessView *g_final_uav = nullptr;
ID3D11ShaderResourceView *g_sharp_srv = nullptr;
ID3D11Buffer *g_temporal_copy = nullptr;
uint64_t g_temporal_frame = 0, g_final_frame = 0, g_temporal_seen = 0;
UINT g_width_render = 0; // the size the game draws at

// AMD's RCAS filter on the DLSS output (already tonemapped, 0 to 1).
const char kSharpenSource[] = R"(
cbuffer Constants : register(b0) { float Sharpness; float3 Padding; };
Texture2D<float4> Source : register(t0);
RWTexture2D<unorm float4> Target : register(u0);
float3 Load(int2 p, int2 size) { return Source.Load(int3(clamp(p, int2(0, 0), size - 1), 0)).rgb; }
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	int2 size;
	Source.GetDimensions(size.x, size.y);
	int2 p = int2(id.xy);
	if (any(p >= size))
		return;
	const float4 centre = Source.Load(int3(p, 0));
	const float3 e = centre.rgb;
	const float3 b = Load(p + int2(0, -1), size), d = Load(p + int2(-1, 0), size);
	const float3 f = Load(p + int2(1, 0), size), h = Load(p + int2(0, 1), size);
	const float3 lo = min(b, min(d, min(f, h))), hi = max(b, max(d, max(f, h)));
	const float3 hitLo = min(lo, e) / max(4.0 * hi, 1e-5);
	const float3 hitHi = (1.0 - max(hi, e)) / min(4.0 * lo - 4.0, -1e-5);
	const float3 limit = max(-hitLo, hitHi);
	const float lobe = max(-0.1875, min(max(limit.r, max(limit.g, limit.b)), 0.0)) * Sharpness;
	Target[p] = float4(saturate((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0)), centre.a);
}
)";

ID3D11ComputeShader *g_sharpen = nullptr;
ID3D11Buffer *g_constants = nullptr;
ID3D11Texture2D *g_sharp = nullptr;
ID3D11ShaderResourceView *g_output_srv = nullptr;
ID3D11UnorderedAccessView *g_sharp_uav = nullptr;
float g_sharpness = 0.0f;
unsigned g_model = 0, g_model_created = 0;
// After a resolution switch DLSS could stay black (its output all zero, success
// reported, a history reset not helping) until the feature was made anew. So it
// is made once more shortly after each change of size.
uint64_t g_remake_at = 0;
int g_remakes_left = 0;
#ifdef ACS_DEV
// F10 sweep: each model in turn, a picture once its history has settled.
const unsigned kSweepModels[] = { 0, 5, 10, 11, 12, 13 };
int g_sweep = -1; // index into the list, -1: not sweeping
uint64_t g_sweep_since = 0;
int g_sweep_count = 6;
// Ghosting test: each model with the moving object bias off and on, consecutive frames.
const struct { unsigned model; float bias; } kGhost[] = { { 0, 0 }, { 0, 0.5f }, { 0, 1 } }; // the default model only
constexpr int kGhostFrames = 6;
int g_ghost = -1, g_ghost_taken = 0;
uint64_t g_ghost_since = 0;
float g_ghost_previous_bias = 1.0f;

#else
constexpr int g_ghost = -1, g_sweep = -1;

#endif
// The last two input pictures, for the motion estimate. F3 switches it on.
ID3D11Texture2D *g_history[2] = {};
ID3D11ShaderResourceView *g_history_srv[2] = {};
ID3D11Buffer *g_flow_constants = nullptr;
D3D11_TEXTURE2D_DESC g_history_desc = {};
int g_history_now = 0;
uint64_t g_history_frame = 0;
float g_history_jitter[2] = {}, g_history_extra[2] = {};
bool g_estimate = false; // looked worse in game than none

void drop_history()
{
	for (int i = 0; i < 2; ++i)
	{
		release(g_history_srv[i]);
		release(g_history[i]);
	}
	g_history_desc = {};
	g_history_frame = 0;
}

bool keep_history(const D3D11_TEXTURE2D_DESC &color)
{
	if (g_flow_constants == nullptr)
	{
		D3D11_BUFFER_DESC constants = {};
		constants.ByteWidth = 32;
		constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		g_device->CreateBuffer(&constants, nullptr, &g_flow_constants);
	}
	if (color.Width != g_history_desc.Width || color.Height != g_history_desc.Height || color.Format != g_history_desc.Format)
	{
		drop_history();
		D3D11_TEXTURE2D_DESC desc = color;
		desc.MipLevels = desc.ArraySize = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.CPUAccessFlags = desc.MiscFlags = 0;
		D3D11_SHADER_RESOURCE_VIEW_DESC view = {};
		view.Format = color.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS ? DXGI_FORMAT_R8G8B8A8_UNORM : color.Format;
		view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		view.Texture2D.MipLevels = 1;
		for (int i = 0; i < 2; ++i)
			if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_history[i])) ||
				FAILED(g_device->CreateShaderResourceView(g_history[i], &view, &g_history_srv[i])))
			{
				drop_history();
				return false;
			}
		g_history_desc = color;
	}
	return g_flow_constants != nullptr;
}

bool init(ID3D11DeviceContext *context)
{
	if (g_params != nullptr)
		return true;
	context->GetDevice(&g_device);

	ID3DBlob *code = nullptr, *errors = nullptr;
	if (FAILED(D3DCompile(kDecodeSource, sizeof(kDecodeSource) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)) ||
		FAILED(g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_decode)))
	{
		log_line("shader failed");
		return false;
	}
	code->Release();

	if (FAILED(D3DCompile(kComposeSource, sizeof(kComposeSource) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)) ||
		FAILED(g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_compose)))
	{
		log_line("compose shader failed");
		return false;
	}
	code->Release();

	D3D11_SAMPLER_DESC linear = {};
	linear.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	linear.AddressU = linear.AddressV = linear.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	if (FAILED(g_device->CreateSamplerState(&linear, &g_linear)))
		return false;

	D3D11_BUFFER_DESC constants = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER };
	if (FAILED(D3DCompile(kSharpenSource, sizeof(kSharpenSource) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)) ||
		FAILED(g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_sharpen)) ||
		FAILED(g_device->CreateBuffer(&constants, nullptr, &g_constants)))
	{
		log_line("sharpen shader failed");
		return false;
	}
	code->Release();

	ID3D11Device1 *device1 = nullptr;
	if (FAILED(g_device->QueryInterface(&device1)))
		return false;
	const D3D_FEATURE_LEVEL level = g_device->GetFeatureLevel();
	device1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device1), nullptr, &g_clean_state);
	device1->Release();

	const wchar_t *paths[] = { g_dir.c_str() };
	NVSDK_NGX_FeatureCommonInfo info = {};
	info.PathListInfo.Path = paths;
	info.PathListInfo.Length = 1;
	NVSDK_NGX_Result result = NVSDK_NGX_D3D11_Init_with_ProjectID(
		"7c1d0a54-2b9e-4f63-8a10-5e3c9d2b6f41", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", g_dir.c_str(), g_device, &info);
	if (NVSDK_NGX_SUCCEED(result))
		result = NVSDK_NGX_D3D11_GetCapabilityParameters(&g_params);
	log_line("NGX init result=0x%08x", result);
	return NVSDK_NGX_SUCCEED(result) && g_clean_state != nullptr;
}

bool create(ID3D11DeviceContext *context, const D3D11_TEXTURE2D_DESC &color, UINT out_width, UINT out_height)
{
	if (g_feature != nullptr && color.Width == g_width && color.Height == g_height &&
		out_width == g_out_width && out_height == g_out_height && g_model == g_model_created &&
		(g_remake_at == 0 || g_frame < g_remake_at))
		return true;
	const bool remake = g_feature != nullptr && color.Width == g_width && color.Height == g_height &&
		out_width == g_out_width && out_height == g_out_height;
	// soon, for a short black time, and once more in case that was still too early
	if (!remake)
		g_remakes_left = 2;
	else if (g_remakes_left > 0)
		--g_remakes_left;
	g_remake_at = g_remakes_left == 2 ? g_frame + 15 : g_remakes_left == 1 ? g_frame + 75 : 0;
	if (g_feature != nullptr)
		NVSDK_NGX_D3D11_ReleaseFeature(g_feature);
	g_feature = nullptr;
	release(g_motion_uav);
	release(g_motion);
	release(g_output);
	release(g_output_srv);
	release(g_sharp_uav);
	release(g_sharp);
	release(g_sharp_srv);
	release(g_final_uav);
	release(g_final);
	g_width = color.Width;
	g_height = color.Height;
	g_out_width = out_width;
	g_out_height = out_height;

	D3D11_TEXTURE2D_DESC desc = {};
	desc.Width = g_width;
	desc.Height = g_height;
	desc.MipLevels = desc.ArraySize = 1;
	desc.SampleDesc.Count = 1;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	release(g_bias_uav);
	release(g_bias_mask);
	desc.Format = DXGI_FORMAT_R8_UNORM;
	if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_bias_mask)) ||
		FAILED(g_device->CreateUnorderedAccessView(g_bias_mask, nullptr, &g_bias_uav)))
		return false;
	desc.Format = DXGI_FORMAT_R16G16_FLOAT;
	if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_motion)) ||
		FAILED(g_device->CreateUnorderedAccessView(g_motion, nullptr, &g_motion_uav)))
		return false;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.Width = out_width;
	desc.Height = out_height;
	if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_output)) ||
		FAILED(g_device->CreateShaderResourceView(g_output, nullptr, &g_output_srv)) ||
		FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_sharp)) ||
		FAILED(g_device->CreateUnorderedAccessView(g_sharp, nullptr, &g_sharp_uav)) ||
		FAILED(g_device->CreateShaderResourceView(g_sharp, nullptr, &g_sharp_srv)) ||
		FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_final)) ||
		FAILED(g_device->CreateUnorderedAccessView(g_final, nullptr, &g_final_uav)))
		return false;

	NVSDK_NGX_DLSS_Create_Params params = {};
	params.Feature.InWidth = g_width;
	params.Feature.InHeight = g_height;
	params.Feature.InTargetWidth = out_width;
	params.Feature.InTargetHeight = out_height;
	const float ratio = static_cast<float>(out_width) / g_width;
	params.Feature.InPerfQualityValue = out_width == g_width ? NVSDK_NGX_PerfQuality_Value_DLAA :
		ratio < 1.6f ? NVSDK_NGX_PerfQuality_Value_MaxQuality :
		ratio < 1.85f ? NVSDK_NGX_PerfQuality_Value_Balanced :
		ratio < 2.5f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
	params.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
		(g_inverted ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0);
	for (const char *name : { NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
			 NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
			 NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance })
		g_params->Set(name, g_model);
	g_model_created = g_model;
	log_line("DLSS model %u", g_model);
	const NVSDK_NGX_Result result = NGX_D3D11_CREATE_DLSS_EXT(context, &g_feature, g_params, &params);
	log_line("DLSS create %ux%u -> %ux%u inverted=%d result=0x%08x", g_width, g_height, out_width, out_height, g_inverted, result);
	return NVSDK_NGX_SUCCEED(result);
}

// The game's jitter offset difference sits in c12.yz of the temporal pass. Its
// constants are copied each time and read back when the GPU is done, never
// waited for. The two positions alternate, so a value that is an odd number of
// temporal passes old is this frame's, negated.
constexpr int kReadbacks = 4;
ID3D11Buffer *g_readback[kReadbacks] = {};
uint64_t g_readback_pass[kReadbacks] = {};
uint64_t g_pass_count = 0;

void read_jitter(ID3D11DeviceContext *context, UINT width, UINT height)
{
	ID3D11Buffer *buffer = nullptr;
	context->PSGetConstantBuffers(7, 1, &buffer);
	if (buffer == nullptr)
		return;
	D3D11_BUFFER_DESC desc;
	buffer->GetDesc(&desc);
	++g_pass_count;
	const int slot = static_cast<int>(g_pass_count % kReadbacks);
	if (g_readback[slot] == nullptr)
	{
		D3D11_BUFFER_DESC staging = desc;
		staging.Usage = D3D11_USAGE_STAGING;
		staging.BindFlags = 0;
		staging.MiscFlags = 0;
		staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		g_device->CreateBuffer(&staging, nullptr, &g_readback[slot]);
		g_readback_pass[slot] = 0;
	}
	if (g_readback[slot] != nullptr && desc.ByteWidth >= 52 * 4)
	{
		context->CopyResource(g_readback[slot], buffer);
		g_readback_pass[slot] = g_pass_count;
	}
	buffer->Release();

	// the newest copy that has arrived
	for (uint64_t age = 1; age < kReadbacks && age < g_pass_count; ++age)
	{
		const int older = static_cast<int>((g_pass_count - age) % kReadbacks);
		D3D11_MAPPED_SUBRESOURCE mapped;
		if (g_readback[older] == nullptr || g_readback_pass[older] != g_pass_count - age ||
			FAILED(context->Map(g_readback[older], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped)))
			continue;
		const float *v = static_cast<const float *>(mapped.pData);
		// content shifts opposite to the game's value
		const float sign = (age & 1) != 0 ? 1.0f : -1.0f;
		g_jitter[0][0] = sign * v[49] * width * 0.5f;
		g_jitter[0][1] = sign * v[50] * height * 0.5f;
		context->Unmap(g_readback[older], 0);
		// for the search for the table behind it: any change of size is logged
		static float last_x = 0.25f, last_y = 0.25f;
		const float x = std::fabs(g_jitter[0][0]), y = std::fabs(g_jitter[0][1]);
		if (std::fabs(x - last_x) > 0.02f || std::fabs(y - last_y) > 0.02f)
		{
			log_line("game jitter now %.4f %.4f (pass %llu)", g_jitter[0][0], g_jitter[0][1], g_pass_count);
			last_x = x;
			last_y = y;
		}
		return;
	}
	// nothing arrived: carry on alternating
	g_jitter[0][0] = -g_jitter[0][0];
	g_jitter[0][1] = -g_jitter[0][1];
}

#ifdef ACS_DEV
// F10: 12 frames of DLSS input and output (width, height, format, rows) into
// capture\, plus depth and motion of the first, written after the last.
constexpr int kCaptureFrames = 12;
struct Captured
{
	ID3D11Texture2D *staging;
	std::wstring name;
};
std::vector<Captured> g_captured;
int g_capture = 0;
bool g_f10_down = false;

void capture_texture(ID3D11DeviceContext *context, ID3D11Resource *resource, int frame, const wchar_t *name)
{
	D3D11_TEXTURE2D_DESC desc;
	static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
	desc.Usage = D3D11_USAGE_STAGING;
	desc.BindFlags = 0;
	desc.MiscFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Texture2D *staging = nullptr;
	if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &staging)))
		return;
	context->CopyResource(staging, resource);
	g_captured.push_back({ staging, std::to_wstring(frame) + L"_" + name });
}

void capture_write(ID3D11DeviceContext *context)
{
	CreateDirectoryW((g_dir + L"\\capture").c_str(), nullptr);
	for (const Captured &entry : g_captured)
	{
		D3D11_TEXTURE2D_DESC desc;
		entry.staging->GetDesc(&desc);
		D3D11_MAPPED_SUBRESOURCE mapped;
		if (SUCCEEDED(context->Map(entry.staging, 0, D3D11_MAP_READ, 0, &mapped)))
		{
			if (FILE *f = _wfopen((g_dir + L"\\capture\\" + entry.name + L".bin").c_str(), L"wb"))
			{
				const uint32_t header[3] = { desc.Width, desc.Height, static_cast<uint32_t>(desc.Format) };
				fwrite(header, 4, 3, f);
				const UINT bytes = desc.Format >= DXGI_FORMAT_R16G16B16A16_TYPELESS && desc.Format <= DXGI_FORMAT_R16G16B16A16_SINT ? 8 : 4;
				for (UINT y = 0; y < desc.Height; ++y)
					fwrite(static_cast<const uint8_t *>(mapped.pData) + y * mapped.RowPitch, bytes, desc.Width, f);
				fclose(f);
			}
			context->Unmap(entry.staging, 0);
		}
		entry.staging->Release();
	}
	log_line("capture: %u textures written", static_cast<unsigned>(g_captured.size()));
	g_captured.clear();
}

#endif
// Returns true when the temporal draw was replaced by DLAA.
bool super_resolution();

#ifdef ACS_DEV
// Settings tried one after another by the automated test: "mip_offset extra" per
// line of run_variants. Three consecutive frames of input and output each.
struct Variant
{
	float mip;
	int extra;
};
std::vector<Variant> g_variants;
#endif
#ifdef ACS_DEV
// Performance test (run_perf): -1 none, 0 everything, 1 without extra jitter,
// 2 without texture mip bias, 3 add-on off.
int g_perf_step = -1;
std::atomic<long long> g_cpu_ticks{ 0 };
long long g_main_ticks = 0, g_upscale_ticks = 0; // immediate context's thread
double g_gpu_ms = 0.0;
unsigned g_gpu_samples = 0;
#else
constexpr int g_perf_step = -1;
#endif
// The game's adapted exposure: a 1x1 float the pass bcf349ae renders to. It can
// come out of a resolution switch broken (black or white picture that stays).
constexpr uint32_t kExposureHash = 0xbcf349ae;
std::mutex g_exposure_mutex;
ID3D11Texture2D *g_exposure = nullptr, *g_exposure_staging = nullptr;
bool g_exposure_pending = false;
float g_exposure_value = 0.0f, g_exposure_good = 0.0f;
unsigned long long g_switched_ms = 0; // when a resolution switch was last under way
int g_exposure_bad = 0;   // reads in a row, shortly after a switch
int g_exposure_heals = 0; // resizes already repeated for the current choice
#ifdef ACS_DEV
// Switch test: render widths from run_switch, tried in order; "direct" ones skip
// the stop at half size. One input picture after each.
std::vector<int> g_switches; // negative: direct
int g_switch_step = -1;
bool g_switch_shot = false;
int g_variant = -1; // index being captured, -1: none
bool g_variant_reference = false;
int g_variant_taken = 0;
uint64_t g_variant_since = 0;
#else
constexpr int g_variant = -1;
#endif
float g_mip_offset = 0.0f; // added to log2(render / screen)
ID3D11Resource *g_game_motion = nullptr; // the temporal pass's motion input, with its marks
bool g_map_open = false;

// The game jitters between two positions only, too few to upscale from. While
// upscaling, geometry drawn against the scene depth is also shifted by a
// sub-pixel viewport offset that follows a Halton sequence per frame. F7: off/on.
std::atomic<ID3D11Resource *> g_scene_depth{ nullptr }; // address only
int g_extra = 2; // F7 and the overlay: 0 off, 2 on (1 behaves like 2 and is only kept for saved settings)
int g_extra_choice = 2; // what the user picked; tests change g_extra only

float halton(unsigned index, unsigned base)
{
	float result = 0.0f, fraction = 1.0f;
	for (; index != 0; index /= base)
	{
		fraction /= base;
		result += fraction * (index % base);
	}
	return result;
}

// A viewport shifted by a negative amount leaves the last row or column
// unwritten, and the game's fog and motion blur then smear that into the picture.
// So our offset is never negative; its middle is taken off again in what DLSS is
// told, which only moves the whole upscaled scene by half a render pixel.
std::mutex g_offset_mutex;
struct FrameOffset
{
	unsigned long long frame = ~0ull;
	int mode = 0;
	float x = 0.0f, y = 0.0f;
} g_offsets[8];

// How far our offsets reach. Past half a pixel the first row and column were
// left undrawn, and the jitter given to DLSS left +-0.5, which put black stripes
// across its output. So mode 2 (a whole pixel) reaches no further than mode 1
// until the edges are repaired some other way.
float extra_span()
{
	return 0.5f;
}

// Our viewport offset for a frame: decided once, then the same for every thread
// recording it and for DLSS.
void extra_offset(unsigned long long frame, float &x, float &y)
{
	x = y = 0.0f;
	if (!g_extra || g_map_open || !super_resolution() || g_temporal_seen + 5 < frame)
		return;
	thread_local FrameOffset mine;
	if (mine.frame == frame && mine.mode == g_extra)
	{
		x = mine.x;
		y = mine.y;
		return;
	}
	const std::lock_guard<std::mutex> lock(g_offset_mutex);
	FrameOffset &kept = g_offsets[frame % 8];
	if (kept.frame != frame || kept.mode != g_extra)
	{
		const float ratio = static_cast<float>(g_screen_width) / g_width_render;
		const unsigned phases = static_cast<unsigned>(8.0f * ratio * ratio + 0.999f);
		const unsigned index = static_cast<unsigned>(frame % phases) + 1;
		kept.frame = frame;
		kept.mode = g_extra;
		kept.x = halton(index, 2) * extra_span();
		kept.y = halton(index, 3) * extra_span();
	}
	mine = kept;
	x = kept.x;
	y = kept.y;
}

// The corrected depths are made once and reused by the following passes until
// the scene is drawn into again.
struct Corrected
{
	ID3D11DeviceContext *context = nullptr;
	unsigned long long frame = ~0ull;
	ID3D11Resource *source[2] = {};
};
thread_local Corrected t_corrected;
std::atomic<unsigned> g_corrections{ 0 };

// Before each draw, on whichever context records it.
void apply_extra_jitter(ID3D11DeviceContext *context, unsigned long long frame)
{
	if (g_width_render == 0)
		return;
	D3D11_VIEWPORT viewport = {};
	UINT count = 1;
	context->RSGetViewports(&count, &viewport);
	// only the single full frame viewport, possibly already shifted by us
	if (count != 1 || viewport.Width != static_cast<float>(g_width_render) ||
		std::fabs(viewport.TopLeftX) >= 1.0f || std::fabs(viewport.TopLeftY) >= 1.0f)
		return;
	float x = 0.0f, y = 0.0f;
	ID3D11DepthStencilView *view = nullptr;
	context->OMGetRenderTargets(0, nullptr, &view);
	if (view != nullptr)
	{
		ID3D11Resource *depth = nullptr;
		view->GetResource(&depth);
		if (depth == g_scene_depth.load())
		{
			ID3D11DepthStencilState *state = nullptr;
			UINT reference = 0;
			context->OMGetDepthStencilState(&state, &reference);
			D3D11_DEPTH_STENCIL_DESC desc = {};
			desc.DepthEnable = TRUE;
			if (state != nullptr)
				state->GetDesc(&desc);
			release(state);
			if (desc.DepthEnable)
				extra_offset(frame, x, y);
			if (desc.DepthEnable && desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL)
				t_corrected = Corrected();
		}
		release(depth);
		view->Release();
	}
	if (viewport.TopLeftX != x || viewport.TopLeftY != y)
	{
		viewport.TopLeftX = x;
		viewport.TopLeftY = y;
		context->RSSetViewports(1, &viewport);
	}
}

// Motion vectors, DLSS and sharpening, from the colour texture at render size to
// the returned texture at output size. Runs in the clean state.
#ifdef ACS_DEV
ID3D11Texture2D *upscale_timed(
#else
ID3D11Texture2D *upscale(
#endif
	ID3D11DeviceContext *context, ID3D11Resource *color, ID3D11Buffer *temporal,
	UINT out_width, UINT out_height, ID3D11ShaderResourceView **view)
{
	D3D11_TEXTURE2D_DESC color_desc;
	static_cast<ID3D11Texture2D *>(color)->GetDesc(&color_desc);
	if (!create(context, color_desc, out_width, out_height))
	{
		g_failed = true;
		return nullptr;
	}
	ID3D11Resource *depth = nullptr;
	{
		const std::lock_guard<std::mutex> lock(g_depth_mutex);
		g_depth_srv->GetResource(&depth);
	}
	bool done = false;
#ifdef ACS_DEV
	static bool f3_down = false;
	const bool f3 = (GetAsyncKeyState(VK_F3) & 0x8000) != 0;
	if (f3 && !f3_down)
	{
		g_estimate = !g_estimate;
		log_line("motion estimate %d", g_estimate);
		Beep(g_estimate ? 1200 : 500, 120);
	}
	f3_down = f3;
#endif
	if (g_estimate && keep_history(color_desc))
	{
		float shift[2] = {};
		extra_offset(g_frame, shift[0], shift[1]);
		const float middle = shift[0] != 0.0f || shift[1] != 0.0f ? extra_span() / 2 : 0.0f;
		const float jitter_now[2] = { g_jitter[0][0] + shift[0] - middle, g_jitter[0][1] + shift[1] - middle };
		const bool usable = g_estimate && g_history_frame != 0 && g_frame <= g_history_frame + 2;
		const float flow[8] = { g_history_extra[0] - shift[0], g_history_extra[1] - shift[1],
			jitter_now[0] - g_history_jitter[0], jitter_now[1] - g_history_jitter[1], usable ? 1.0f : 0.0f };
		context->UpdateSubresource(g_flow_constants, 0, nullptr, flow, 0, 0);
		g_history_now ^= 1;
		context->CopySubresourceRegion(g_history[g_history_now], 0, 0, 0, 0, color, 0, nullptr);
		ID3D11ShaderResourceView *const pictures[2] = { g_history_srv[g_history_now ^ 1], g_history_srv[g_history_now] };
		context->CSSetShaderResources(2, 2, pictures);
		context->CSSetConstantBuffers(3, 1, &g_flow_constants);
		context->CSSetSamplers(0, 1, &g_linear);
		g_history_frame = g_frame;
		for (int i = 0; i < 2; ++i)
		{
			g_history_jitter[i] = jitter_now[i];
			g_history_extra[i] = shift[i];
		}
	}
	const float correction[4] = { g_jitter[0][0], g_jitter[0][1], g_bias_strength, 0 };
	context->UpdateSubresource(g_constants, 0, nullptr, correction, 0, 0);
	context->CSSetShader(g_decode, nullptr, 0);
	context->CSSetConstantBuffers(0, 1, &g_constants);
	{
		const std::lock_guard<std::mutex> lock(g_depth_mutex);
		ID3D11Buffer *const matrices[2] = { g_pass_copy, temporal };
		context->CSSetConstantBuffers(1, 2, matrices);
		context->CSSetShaderResources(0, 1, &g_depth_srv);
	}
	{
		ID3D11UnorderedAccessView *const outputs[2] = { g_motion_uav, g_bias_uav };
		context->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
		context->CSSetShaderResources(1, 1, &g_marks);
	}
	context->Dispatch((g_width + 7) / 8, (g_height + 7) / 8, 1);
	context->ClearState();

#ifdef ACS_DEV
	static bool f6_down = false;
	const bool f6 = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
	if (f6 && !f6_down)
	{
		g_bias_strength = g_bias_strength >= 1.0f ? 0.0f : g_bias_strength + 0.5f;
		log_line("moving object bias %.1f", g_bias_strength);
		Beep(g_bias_strength >= 1.0f ? 1200 : g_bias_strength > 0.0f ? 900 : 500, 120);
	}
	f6_down = f6;
#endif
	static bool f7_down = false;
	const bool f7 = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
	if (f7 && !f7_down)
	{
		g_extra = g_extra_choice = g_extra ? 0 : 2;
#ifdef ACS_DEV
		Beep(g_extra == 2 ? 1200 : g_extra == 1 ? 900 : 500, 120);
#else
#endif
		log_line("extra jitter %d", g_extra);
	}
	f7_down = f7;
	float extra_x = 0.0f, extra_y = 0.0f;
	extra_offset(g_frame, extra_x, extra_y);
	// the middle of our offsets is not part of the jitter (nothing when there are none)
	const float middle = extra_x != 0.0f || extra_y != 0.0f ? extra_span() / 2 : 0.0f;
	const float jitter[2] = { g_jitter[0][0] + extra_x - middle, g_jitter[0][1] + extra_y - middle };
	NVSDK_NGX_D3D11_DLSS_Eval_Params eval = {};
	eval.Feature.pInColor = color;
	eval.Feature.pInOutput = g_output;
	eval.pInDepth = depth;
	eval.pInMotionVectors = g_motion;
	eval.pInBiasCurrentColorMask = g_marks != nullptr && g_bias_strength > 0.0f ? g_bias_mask : nullptr;
	eval.InRenderSubrectDimensions.Width = g_width;
	eval.InRenderSubrectDimensions.Height = g_height;
	eval.InMVScaleX = eval.InMVScaleY = 1.0f;
	eval.InJitterOffsetX = g_sign == 4 ? 0 : (g_sign & 1) ? -jitter[0] : jitter[0];
	eval.InJitterOffsetY = g_sign == 4 ? 0 : (g_sign & 2) ? -jitter[1] : jitter[1];
	eval.InReset = g_frame > g_last_eval + 1;
	const NVSDK_NGX_Result result = g_perf_step == 5 ? NVSDK_NGX_Result_Success : NGX_D3D11_EVALUATE_DLSS_EXT(context, g_feature, g_params, &eval);
	done = NVSDK_NGX_SUCCEED(result);
#ifdef ACS_DEV
	const bool f10 = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
	if (f10 && !g_f10_down && g_capture == 0)
		g_capture = kCaptureFrames;
	g_f10_down = f10;
	if (g_capture > 0)
	{
		context->ClearState();
		const int frame = kCaptureFrames - g_capture--;
		capture_texture(context, color, frame, L"color");
		capture_texture(context, g_output, frame, L"output");
		if (frame == 0)
		{
			capture_texture(context, depth, frame, L"depth");
			capture_texture(context, g_motion, frame, L"motion");
			if (g_game_motion != nullptr)
				capture_texture(context, g_game_motion, frame, L"marks");
		}
		log_line("capture %d: jitter %.3f %.3f reset %d", frame, eval.InJitterOffsetX, eval.InJitterOffsetY, eval.InReset);
			log_line("parts %d: game %.4f %.4f extra %.4f %.4f present %llu pass %llu", frame, g_jitter[0][0], g_jitter[0][1], extra_x, extra_y, g_frame, g_pass_count);
		if (g_capture == 0)
			capture_write(context);
	}
	if (g_variant >= 0 && g_frame >= g_variant_since + (g_variant_reference ? 30 : 120))
	{
		context->ClearState();
		wchar_t name[64];
		if (g_variant_reference)
			swprintf(name, 64, L"ref_output");
		else
			swprintf(name, 64, L"v%d_output", g_variant);
		capture_texture(context, g_output, g_variant_taken, name);
		if (!g_variant_reference)
		{
			swprintf(name, 64, L"v%d_color", g_variant);
			capture_texture(context, color, g_variant_taken, name);
		}
		if (++g_variant_taken == 3)
		{
			capture_write(context);
			g_variant_taken = 0;
			g_variant_since = g_frame;
			if (g_variant_reference || ++g_variant == static_cast<int>(g_variants.size()))
			{
				g_variant = -1;
				g_mip_offset = 0.0f;
				g_extra = g_extra_choice;
			}
			else
			{
				g_mip_offset = g_variants[g_variant].mip;
				g_extra = g_variants[g_variant].extra;
			}
		}
	}
#endif
	{
		const std::lock_guard<std::mutex> lock(g_exposure_mutex);
		if (g_exposure != nullptr)
		{
			if (g_exposure_staging == nullptr)
			{
				D3D11_TEXTURE2D_DESC desc;
				g_exposure->GetDesc(&desc);
				desc.Usage = D3D11_USAGE_STAGING;
				desc.BindFlags = desc.MiscFlags = 0;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				g_device->CreateTexture2D(&desc, nullptr, &g_exposure_staging);
			}
			D3D11_MAPPED_SUBRESOURCE mapped;
			if (g_exposure_pending && SUCCEEDED(context->Map(g_exposure_staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped)))
			{
				g_exposure_value = *static_cast<const float *>(mapped.pData);
				context->Unmap(g_exposure_staging, 0);
				g_exposure_pending = false;
				const bool after_switch = g_switched_ms != 0 && GetTickCount64() < g_switched_ms + 12000;
				// normal values are well under 1; broken ones went past 100000
				const bool broken = !std::isfinite(g_exposure_value) || g_exposure_value <= 0.0f || g_exposure_value > 1000.0f ||
					(g_exposure_good > 0.0f && (g_exposure_value > g_exposure_good * 4 || g_exposure_value < g_exposure_good / 4));
				if (!broken && (!after_switch || g_exposure_good == 0.0f))
					g_exposure_good = g_exposure_value;
				// writing the value back does not help (the game keeps its state
				// elsewhere and stays wrong until the next resize): count instead
				g_exposure_bad = after_switch && broken ? g_exposure_bad + 1 : 0;
				static unsigned long long logged = 0;
				if (GetTickCount64() >= logged + 5000)
				{
					logged = GetTickCount64();
					log_line("exposure %g (good %g)%s", g_exposure_value, g_exposure_good, after_switch ? " after switch" : "");
				}
			}
			if (!g_exposure_pending && g_exposure_staging != nullptr)
			{
				context->CopyResource(g_exposure_staging, g_exposure);
				g_exposure_pending = true;
			}
		}
	}
#ifdef ACS_DEV
	if (g_switch_shot)
	{
		g_switch_shot = false;
		log_line("switch test: step %d picture, exposure %g", g_switch_step, g_exposure_value);
		context->ClearState();
		wchar_t name[64];
		swprintf(name, 64, L"sw%02d_%d", g_switch_step, color_desc.Width);
		capture_texture(context, color, 0, name);
		capture_write(context);
	}
	static uint64_t ghost_looked = 0;
	if (g_ghost < 0 && g_frame >= ghost_looked + 60)
	{
		ghost_looked = g_frame;
		if (DeleteFileW((g_dir + L"\\run_ghost").c_str()))
		{
			g_ghost = 0;
			g_ghost_taken = 0;
			g_ghost_since = g_frame;
			g_ghost_previous_bias = g_bias_strength;
			g_bias_strength = kGhost[0].bias;
			log_line("ghost test started at %ux%u", g_width, g_height);
		}
	}
	if (g_ghost >= 0 && g_frame >= g_ghost_since + 120 && g_model_created == kGhost[g_ghost].model)
	{
		context->ClearState();
		wchar_t name[64];
		swprintf(name, 64, L"g%d_color", g_ghost);
		capture_texture(context, color, g_ghost_taken, name);
		swprintf(name, 64, L"g%d_output", g_ghost);
		capture_texture(context, g_output, g_ghost_taken, name);
		if (g_game_motion != nullptr)
		{
			swprintf(name, 64, L"g%d_marks", g_ghost);
			capture_texture(context, g_game_motion, g_ghost_taken, name);
		}
		if (++g_ghost_taken == kGhostFrames)
		{
			capture_write(context);
			g_ghost_taken = 0;
			g_ghost_since = g_frame;
			if (++g_ghost == static_cast<int>(sizeof(kGhost) / sizeof(kGhost[0])))
			{
				g_ghost = -1;
				g_bias_strength = g_ghost_previous_bias;
				log_line("ghost test done");
			}
			else
				g_bias_strength = kGhost[g_ghost].bias;
		}
	}
	static bool sweep_down = false;
	const bool sweep_key = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
	if (sweep_key && !sweep_down && g_sweep < 0 && g_capture == 0)
	{
		g_sweep = 0;
		g_sweep_count = 6;
		g_sweep_since = g_frame;
		log_line("sweep started at %ux%u", g_width, g_height);
	}
	sweep_down = sweep_key;
	if (g_sweep >= 0 && g_frame >= g_sweep_since + 90 && g_model_created == kSweepModels[g_sweep])
	{
		context->ClearState();
		wchar_t name[64];
		swprintf(name, 64, L"%u_model%u", g_width, kSweepModels[g_sweep]);
		capture_texture(context, g_output, 0, name);
		if (g_sweep == 0)
		{
			swprintf(name, 64, L"%u_input", g_width);
			capture_texture(context, color, 0, name);
		}
		capture_write(context);
		g_sweep_since = g_frame;
		if (++g_sweep >= g_sweep_count)
		{
			g_sweep = -1;
			log_line("sweep done");
		}
	}
#endif
	if (++g_evaluations <= 6 || g_evaluations % 600 == 0)
		log_line("evaluate result=0x%08x jitter=(%.3f, %.3f) out %ux%u", result,
			eval.InJitterOffsetX, eval.InJitterOffsetY, g_out_width, g_out_height);
	release(depth);
	if (!done)
		return nullptr;
	g_last_eval = g_frame;
	context->ClearState();
	if (g_sharpness <= 0.0f)
	{
		*view = g_output_srv;
		return g_output;
	}
	const float values[4] = { g_sharpness, 0, 0, 0 };
	context->UpdateSubresource(g_constants, 0, nullptr, values, 0, 0);
	context->CSSetShader(g_sharpen, nullptr, 0);
	context->CSSetConstantBuffers(0, 1, &g_constants);
	context->CSSetShaderResources(0, 1, &g_output_srv);
	context->CSSetUnorderedAccessViews(0, 1, &g_sharp_uav, nullptr);
	context->Dispatch((out_width + 7) / 8, (out_height + 7) / 8, 1);
	context->ClearState();
	*view = g_sharp_srv;
	return g_sharp;
}

#ifdef ACS_DEV
struct GpuTimer
{
	ID3D11Query *disjoint = nullptr, *begin = nullptr, *end = nullptr;
	bool pending = false;
} g_timers[4];

ID3D11Texture2D *upscale(ID3D11DeviceContext *context, ID3D11Resource *color, ID3D11Buffer *temporal,
	UINT out_width, UINT out_height, ID3D11ShaderResourceView **view)
{
	static int next = 0;
	for (auto &timer : g_timers)
	{
		if (!timer.pending)
			continue;
		D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock;
		UINT64 a = 0, b = 0;
		if (context->GetData(timer.disjoint, &clock, sizeof(clock), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
			context->GetData(timer.begin, &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
			context->GetData(timer.end, &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
			continue;
		timer.pending = false;
		if (!clock.Disjoint && clock.Frequency != 0)
		{
			g_gpu_ms += 1000.0 * (b - a) / clock.Frequency;
			++g_gpu_samples;
		}
	}
	GpuTimer &timer = g_timers[next];
	const bool measure = g_perf_step >= 0 && !timer.pending;
	if (measure)
	{
		if (timer.disjoint == nullptr)
		{
			ID3D11Device *device = nullptr;
			context->GetDevice(&device);
			D3D11_QUERY_DESC desc = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
			device->CreateQuery(&desc, &timer.disjoint);
			desc.Query = D3D11_QUERY_TIMESTAMP;
			device->CreateQuery(&desc, &timer.begin);
			device->CreateQuery(&desc, &timer.end);
			device->Release();
		}
		context->Begin(timer.disjoint);
		context->End(timer.begin);
	}
	LARGE_INTEGER from, to;
	QueryPerformanceCounter(&from);
	ID3D11Texture2D *result = upscale_timed(context, color, temporal, out_width, out_height, view);
	QueryPerformanceCounter(&to);
	g_upscale_ticks += to.QuadPart - from.QuadPart;
	if (measure)
	{
		context->End(timer.end);
		context->End(timer.disjoint);
		timer.pending = true;
		next = (next + 1) % 4;
	}
	return result;
}

#endif
struct CleanState
{
	ID3D11DeviceContext1 *context = nullptr;
	ID3DDeviceContextState *previous = nullptr;
	explicit CleanState(ID3D11DeviceContext *from)
	{
		if (g_clean_state == nullptr || FAILED(from->QueryInterface(&context)))
			return;
		context->SwapDeviceContextState(g_clean_state, &previous);
		context->ClearState();
	}
	~CleanState()
	{
		if (context == nullptr)
			return;
		context->ClearState();
		context->SwapDeviceContextState(previous, nullptr);
		release(previous);
		context->Release();
	}
};

bool super_resolution() { return g_screen_width > g_width_render + 8; }

// The temporal draw. DLAA: DLSS writes its target. Super resolution: the frame
// passes through for the game's post processing, DLSS runs before the HUD.
bool run(ID3D11DeviceContext *context)
{
	if (g_depth_srv == nullptr || g_depth_frame + 2 < g_frame || g_fxaa_frame != g_frame || g_pass_copy == nullptr || !init(context))
		return false;
	ID3D11ShaderResourceView *color_srv = nullptr;
	ID3D11RenderTargetView *target_view = nullptr;
	ID3D11Buffer *temporal = nullptr;
	context->PSGetShaderResources(0, 1, &color_srv);
	context->PSGetConstantBuffers(7, 1, &temporal);
	{
		ID3D11ShaderResourceView *marks = nullptr;
		context->PSGetShaderResources(2, 1, &marks);
		release(g_marks);
		g_marks = marks;
		if (marks != nullptr)
			marks->AddRef();
		release(g_game_motion);
		if (marks != nullptr)
		{
			marks->GetResource(&g_game_motion);
			marks->Release();
		}
	}
	context->OMGetRenderTargets(1, &target_view, nullptr);
	ID3D11Resource *color = nullptr, *target = nullptr;
	bool done = false;
	if (color_srv && temporal && target_view)
	{
		color_srv->GetResource(&color);
		target_view->GetResource(&target);
		D3D11_TEXTURE2D_DESC color_desc, target_desc;
		static_cast<ID3D11Texture2D *>(color)->GetDesc(&color_desc);
		static_cast<ID3D11Texture2D *>(target)->GetDesc(&target_desc);
		if (target_desc.Width == color_desc.Width)
		{
			g_width_render = color_desc.Width;
			read_jitter(context, color_desc.Width, color_desc.Height);
			if (super_resolution())
			{
				if (g_temporal_copy == nullptr)
				{
					D3D11_BUFFER_DESC desc;
					temporal->GetDesc(&desc);
					desc.Usage = D3D11_USAGE_DEFAULT;
					desc.CPUAccessFlags = 0;
					desc.MiscFlags = 0;
					g_device->CreateBuffer(&desc, nullptr, &g_temporal_copy);
				}
				if (g_temporal_copy != nullptr && color_desc.Format == target_desc.Format && color != target)
				{
					context->CopyResource(g_temporal_copy, temporal);
					context->CopyResource(target, color);
					g_temporal_frame = g_frame;
					done = true;
				}
			}
			else
			{
				CleanState clean(context);
				ID3D11ShaderResourceView *view = nullptr;
				ID3D11Texture2D *result = clean.context == nullptr ? nullptr :
					upscale(context, color, temporal, color_desc.Width, color_desc.Height, &view);
				if (result != nullptr)
				{
					context->CopyResource(target, result);
					done = true;
				}
			}
		}
	}
	release(color);
	release(target);
	release(color_srv);
	release(temporal);
	release(target_view);
	return done;
}

// When upscaling, the game's HUD draws (into its 2 sample layer at render size)
// go into a layer of ours at screen size instead. State is put back before the
// next draw, only where it is still what we set.
struct HudRedirect
{
	ID3D11Texture2D *layer = nullptr, *depth = nullptr;
	ID3D11RenderTargetView *rtv = nullptr;
	ID3D11ShaderResourceView *srv = nullptr;
	ID3D11DepthStencilView *dsv = nullptr;
	UINT width = 0, height = 0;
	bool bound = false;
	ID3D11RenderTargetView *game_rtv = nullptr;
	ID3D11DepthStencilView *game_dsv = nullptr;
	D3D11_VIEWPORT game_viewport = {}, viewport = {};
	D3D11_RECT game_scissor = {}, scissor = {};
	bool scissored = false;
	uint64_t frame = 0;
} g_hud;

void release_hud()
{
	release(g_hud.rtv);
	release(g_hud.srv);
	release(g_hud.dsv);
	release(g_hud.layer);
	release(g_hud.depth);
	release(g_hud.game_rtv);
	release(g_hud.game_dsv);
	g_hud.width = g_hud.height = 0;
	g_hud.bound = false;
}

void restore_hud(ID3D11DeviceContext *context)
{
	if (!g_hud.bound)
		return;
	g_hud.bound = false;
	ID3D11RenderTargetView *current = nullptr;
	context->OMGetRenderTargets(1, &current, nullptr);
	if (current == g_hud.rtv)
		context->OMSetRenderTargets(1, &g_hud.game_rtv, g_hud.game_dsv);
	release(current);
	D3D11_VIEWPORT viewport = {};
	UINT count = 1;
	context->RSGetViewports(&count, &viewport);
	if (count != 0 && memcmp(&viewport, &g_hud.viewport, sizeof(viewport)) == 0)
		context->RSSetViewports(1, &g_hud.game_viewport);
	if (g_hud.scissored)
	{
		D3D11_RECT scissor = {};
		count = 1;
		context->RSGetScissorRects(&count, &scissor);
		if (count != 0 && memcmp(&scissor, &g_hud.scissor, sizeof(scissor)) == 0)
			context->RSSetScissorRects(1, &g_hud.game_scissor);
	}
	release(g_hud.game_rtv);
	release(g_hud.game_dsv);
}

bool create_hud(ID3D11Device *device, const D3D11_TEXTURE2D_DESC &color, const D3D11_RENDER_TARGET_VIEW_DESC &view,
	ID3D11DepthStencilView *game_depth)
{
	if (g_hud.layer != nullptr && g_hud.width == g_screen_width && g_hud.height == g_screen_height)
		return true;
	release_hud();
	D3D11_TEXTURE2D_DESC desc = color;
	desc.Width = g_screen_width;
	desc.Height = g_screen_height;
	D3D11_SHADER_RESOURCE_VIEW_DESC read = {};
	read.Format = view.Format;
	read.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
	if (FAILED(device->CreateTexture2D(&desc, nullptr, &g_hud.layer)) ||
		FAILED(device->CreateRenderTargetView(g_hud.layer, &view, &g_hud.rtv)) ||
		FAILED(device->CreateShaderResourceView(g_hud.layer, &read, &g_hud.srv)))
		return false;
	if (game_depth != nullptr)
	{
		ID3D11Resource *resource = nullptr;
		game_depth->GetResource(&resource);
		D3D11_TEXTURE2D_DESC depth;
		static_cast<ID3D11Texture2D *>(resource)->GetDesc(&depth);
		resource->Release();
		D3D11_DEPTH_STENCIL_VIEW_DESC depth_view;
		game_depth->GetDesc(&depth_view);
		depth.Width = g_screen_width;
		depth.Height = g_screen_height;
		if (FAILED(device->CreateTexture2D(&depth, nullptr, &g_hud.depth)) ||
			FAILED(device->CreateDepthStencilView(g_hud.depth, &depth_view, &g_hud.dsv)))
			return false;
	}
	g_hud.width = g_screen_width;
	g_hud.height = g_screen_height;
	log_line("HUD layer %ux%u, %u samples, format %d, depth %d", g_hud.width, g_hud.height, color.SampleDesc.Count,
		view.Format, game_depth != nullptr);
	return true;
}

bool redirect_hud(ID3D11DeviceContext *context)
{
	// before the blend of the HUD, in super resolution (menus have no temporal pass)
	if (g_final_frame == g_frame || !super_resolution() || g_final == nullptr)
		return false;
	ID3D11RenderTargetView *rtv = nullptr;
	ID3D11DepthStencilView *dsv = nullptr;
	context->OMGetRenderTargets(1, &rtv, &dsv);
	bool done = false;
	if (rtv != nullptr)
	{
		ID3D11Resource *resource = nullptr;
		rtv->GetResource(&resource);
		D3D11_RESOURCE_DIMENSION dimension;
		resource->GetType(&dimension);
		D3D11_TEXTURE2D_DESC color = {};
		if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
			static_cast<ID3D11Texture2D *>(resource)->GetDesc(&color);
		resource->Release();
		D3D11_RENDER_TARGET_VIEW_DESC view;
		rtv->GetDesc(&view);
		D3D11_VIEWPORT viewport = {};
		UINT count = 1;
		context->RSGetViewports(&count, &viewport);
		ID3D11Device *device = nullptr;
		context->GetDevice(&device);
		if (color.SampleDesc.Count == 2 && color.Width == g_width_render && count != 0 && create_hud(device, color, view, dsv))
		{
			if (g_hud.frame != g_frame)
			{
				g_hud.frame = g_frame;
				const float nothing[4] = {};
				context->ClearRenderTargetView(g_hud.rtv, nothing);
				if (g_hud.dsv != nullptr)
				{
					ID3D11DepthStencilState *state = nullptr;
					UINT reference = 0;
					context->OMGetDepthStencilState(&state, &reference);
					D3D11_DEPTH_STENCIL_DESC test = {};
					if (state != nullptr)
						state->GetDesc(&test);
					release(state);
					const bool reversed = test.DepthFunc == D3D11_COMPARISON_GREATER || test.DepthFunc == D3D11_COMPARISON_GREATER_EQUAL;
					context->ClearDepthStencilView(g_hud.dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, reversed ? 0.0f : 1.0f, 0);
				}
			}
			const float x = static_cast<float>(g_screen_width) / color.Width;
			const float y = static_cast<float>(g_screen_height) / color.Height;
			g_hud.game_viewport = viewport;
			g_hud.viewport = { viewport.TopLeftX * x, viewport.TopLeftY * y, viewport.Width * x, viewport.Height * y,
				viewport.MinDepth, viewport.MaxDepth };
			count = 1;
			D3D11_RECT scissor = {};
			context->RSGetScissorRects(&count, &scissor);
			g_hud.scissored = count != 0;
			g_hud.game_scissor = scissor;
			g_hud.scissor = { static_cast<LONG>(scissor.left * x), static_cast<LONG>(scissor.top * y),
				static_cast<LONG>(scissor.right * x + 0.5f), static_cast<LONG>(scissor.bottom * y + 0.5f) };
			g_hud.game_rtv = rtv;
			g_hud.game_dsv = dsv;
			rtv = nullptr; // kept for the restore
			dsv = nullptr;
			context->OMSetRenderTargets(1, &g_hud.rtv, g_hud.dsv);
			context->RSSetViewports(1, &g_hud.viewport);
			if (g_hud.scissored)
				context->RSSetScissorRects(1, &g_hud.scissor);
			g_hud.bound = true;
			done = true;
		}
		release(device);
	}
	release(rtv);
	release(dsv);
	return done;
}

// Before the game blends its HUD onto the frame: upscale the frame as it is now
// and blend the HUD over that. The game's own draw still runs, unused.
void before_hud(ID3D11DeviceContext *context)
{
	if (!super_resolution() || g_final == nullptr)
		return;
	const bool scene_drawn = g_temporal_frame == g_frame;
	ID3D11ShaderResourceView *hud = nullptr;
	ID3D11RenderTargetView *target_view = nullptr;
	context->PSGetShaderResources(0, 1, &hud);
	context->OMGetRenderTargets(1, &target_view, nullptr);
	if (hud != nullptr && target_view != nullptr)
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC hud_desc;
		hud->GetDesc(&hud_desc);
		ID3D11Resource *color = nullptr;
		target_view->GetResource(&color);
		D3D11_TEXTURE2D_DESC color_desc;
		static_cast<ID3D11Texture2D *>(color)->GetDesc(&color_desc);
		if (hud_desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DMS && color_desc.Width == g_width_render)
		{
			CleanState clean(context);
			ID3D11ShaderResourceView *view = nullptr, *plain = nullptr;
			bool ready = false;
			if (clean.context != nullptr && scene_drawn)
				ready = upscale(context, color, g_temporal_copy, g_screen_width, g_screen_height, &view) != nullptr;
			else if (clean.context != nullptr && g_out_width == g_screen_width)
			{
				// a menu: nothing for DLSS to work on, only the HUD gets screen size
				D3D11_SHADER_RESOURCE_VIEW_DESC read = {};
				read.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
				read.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
				read.Texture2D.MipLevels = 1;
				ready = SUCCEEDED(g_device->CreateShaderResourceView(color, &read, &plain));
				view = plain;
			}
			if (ready)
			{
				// the HUD drawn at screen size, when its draws were redirected this frame
				ID3D11ShaderResourceView *const inputs[2] = { view, g_hud.frame == g_frame && g_hud.srv ? g_hud.srv : hud };
				context->CSSetShader(g_compose, nullptr, 0);
				context->CSSetSamplers(0, 1, &g_linear);
				context->CSSetShaderResources(0, 2, inputs);
				context->CSSetUnorderedAccessViews(0, 1, &g_final_uav, nullptr);
				context->Dispatch((g_out_width + 7) / 8, (g_out_height + 7) / 8, 1);
				g_final_frame = g_frame;
				context->ClearState();
			}
			release(plain);
		}
		release(color);
	}
	release(hud);
	release(target_view);
}

// The stretch to the screen: learns the screen size, and in super resolution
// puts the upscaled frame there instead.
bool at_stretch(ID3D11DeviceContext *context)
{
	ID3D11ShaderResourceView *input = nullptr;
	ID3D11RenderTargetView *view = nullptr;
	context->PSGetShaderResources(0, 1, &input);
	context->OMGetRenderTargets(1, &view, nullptr);
	bool replaced = false;
	if (input != nullptr && view != nullptr && g_width_render != 0)
	{
		ID3D11Resource *from = nullptr, *to = nullptr;
		input->GetResource(&from);
		view->GetResource(&to);
		D3D11_RESOURCE_DIMENSION a_kind, b_kind;
		from->GetType(&a_kind);
		to->GetType(&b_kind);
		D3D11_TEXTURE2D_DESC a = {}, b = {};
		if (a_kind == D3D11_RESOURCE_DIMENSION_TEXTURE2D && b_kind == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
		{
			static_cast<ID3D11Texture2D *>(from)->GetDesc(&a);
			static_cast<ID3D11Texture2D *>(to)->GetDesc(&b);
		}
		if (a.Width == g_width_render && b.Width > a.Width && std::abs(static_cast<int>(b.Width * a.Height) - static_cast<int>(a.Width * b.Height)) <= static_cast<int>(b.Width))
		{
			if (b.Width != g_screen_width)
				log_line("screen %ux%u, game renders %ux%u", b.Width, b.Height, a.Width, a.Height);
			g_screen_width = b.Width;
			g_screen_height = b.Height;
			// no HUD layer was blended this frame: upscale what is being stretched
			if (g_final_frame != g_frame && g_temporal_frame == g_frame && super_resolution() &&
				g_temporal_copy != nullptr && b.Format == DXGI_FORMAT_R8G8B8A8_UNORM)
			{
				CleanState clean(context);
				ID3D11ShaderResourceView *upscaled = nullptr;
				ID3D11Texture2D *result = clean.context == nullptr ? nullptr :
					upscale(context, from, g_temporal_copy, b.Width, b.Height, &upscaled);
				if (result != nullptr)
				{
					context->CopyResource(to, result);
					replaced = true;
				}
			}
			if (g_final_frame == g_frame && b.Width == g_out_width && b.Format == DXGI_FORMAT_R8G8B8A8_UNORM)
			{
				context->CopyResource(to, g_final);
				replaced = true;
			}
		}
		release(from);
		release(to);
	}
	release(input);
	release(view);
	return replaced;
}

// Which of the passes have been met, and when.
void note(int what, const char *name)
{
	static unsigned seen = 0;
	if ((seen & (1u << what)) == 0)
	{
		seen |= 1u << what;
		log_line("seen: %s at frame %llu (depth known %d)", name, g_frame, g_depth_known);
	}
}

bool handle(ID3D11DeviceContext *context, uint32_t hash)
{
	if (hash == kExposureHash)
	{
		ID3D11RenderTargetView *target = nullptr;
		context->OMGetRenderTargets(1, &target, nullptr);
		if (target != nullptr)
		{
			ID3D11Resource *resource = nullptr;
			target->GetResource(&resource);
			ID3D11Texture2D *texture = static_cast<ID3D11Texture2D *>(resource);
			D3D11_TEXTURE2D_DESC desc;
			texture->GetDesc(&desc);
			const std::lock_guard<std::mutex> lock(g_exposure_mutex);
			if (desc.Width == 1 && desc.Height == 1 && texture != g_exposure)
			{
				release(g_exposure);
				g_exposure = texture;
				g_exposure->AddRef();
				log_line("exposure texture found, format %d", desc.Format);
			}
			resource->Release();
			target->Release();
		}
	}
	for (uint32_t motion : kMotionHashes)
		if (hash == motion)
		{
			note(0, "motion pass");
			ID3D11DepthStencilView *bound = nullptr;
			context->OMGetRenderTargets(0, nullptr, &bound);
			const std::lock_guard<std::mutex> lock(g_depth_mutex);
			release(g_depth_srv);
			context->PSGetShaderResources(0, 1, &g_depth_srv);
			g_depth_frame = g_frame;
			ID3D11Buffer *constants = nullptr;
			context->PSGetConstantBuffers(2, 1, &constants);
			if (constants != nullptr)
			{
				D3D11_BUFFER_DESC desc;
				constants->GetDesc(&desc);
				if (g_pass_copy == nullptr && desc.ByteWidth >= 31 * 16)
				{
					desc.Usage = D3D11_USAGE_DEFAULT;
					desc.CPUAccessFlags = 0;
					desc.MiscFlags = 0;
					ID3D11Device *device = nullptr;
					context->GetDevice(&device);
					device->CreateBuffer(&desc, nullptr, &g_pass_copy);
					device->Release();
				}
				if (g_pass_copy != nullptr)
					context->CopyResource(g_pass_copy, constants);
				constants->Release();
			}
			if (bound != nullptr)
			{
				ID3D11Resource *scene = nullptr;
				bound->GetResource(&scene);
				g_scene_depth = scene;
				const auto it = g_cleared.find(reinterpret_cast<uint64_t>(scene));
				if (it != g_cleared.end())
				{
					if (!g_depth_known || it->second != g_inverted)
						log_line("scene depth inverted=%d", it->second);
					g_inverted = it->second;
					g_depth_known = true;
				}
				else if (!g_depth_known)
				{
					// The loader reports no clears for targets under 1280 wide (Ultra
					// Performance here), so a core loaded then would wait for ever.
					// This game's depth is reversed.
					log_line("scene depth clear not seen, assuming inverted");
					g_inverted = true;
					g_depth_known = true;
				}
				release(scene);
				release(bound);
			}
			return false;
		}
	if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
		return false;
	if (hash == kFxaaHash)
	{
		note(1, "FXAA pass");
		g_fxaa_seen = g_frame;
	}
	for (uint32_t taa : kTaaHashes)
		if (hash == taa)
		{
			note(2, "temporal pass");
			g_temporal_seen = g_frame;
		}
	if (!g_enabled || g_failed || !g_depth_known)
		return false;
	if (hash == kHudHash)
	{
		before_hud(context);
		return false;
	}
	if (hash == kStretchHash)
		return at_stretch(context);
	if (hash == kFxaaHash && g_depth_srv != nullptr && g_depth_frame + 2 >= g_frame)
	{
		ID3D11ShaderResourceView *input = nullptr;
		ID3D11RenderTargetView *view = nullptr;
		context->PSGetShaderResources(0, 1, &input);
		context->OMGetRenderTargets(1, &view, nullptr);
		bool copied = false;
		if (input != nullptr && view != nullptr)
		{
			ID3D11Resource *from = nullptr, *to = nullptr;
			input->GetResource(&from);
			view->GetResource(&to);
			D3D11_TEXTURE2D_DESC a, b;
			static_cast<ID3D11Texture2D *>(from)->GetDesc(&a);
			static_cast<ID3D11Texture2D *>(to)->GetDesc(&b);
			if (a.Width == b.Width && a.Height == b.Height && a.Format == b.Format && from != to)
			{
				context->CopyResource(to, from);
				g_fxaa_frame = g_frame;
				copied = true;
			}
			release(from);
			release(to);
		}
		release(input);
		release(view);
		return copied;
	}
	for (uint32_t taa : kTaaHashes)
		if (hash == taa)
			return run(context);
	return false;
}

} // namespace

// While upscaling, the scene's anisotropic samplers get a negative mip bias, so
// that textures keep the detail of the screen's resolution. The swapped sampler
// is left bound: only mipmapped textures see the bias.
std::mutex g_sampler_mutex;
std::unordered_map<ID3D11SamplerState *, ID3D11SamplerState *> g_biased;   // game's -> ours (or null), for the current bias
std::unordered_map<ID3D11SamplerState *, ID3D11SamplerState *> g_original; // ours -> game's, every bias ever made
float g_biased_for = 0.0f;
unsigned g_bias_swaps = 0;

// The sampler to use in place of a bound one, or null to leave it.
ID3D11SamplerState *biased_sampler(ID3D11DeviceContext *context, ID3D11SamplerState *bound, float bias)
{
	const std::lock_guard<std::mutex> lock(g_sampler_mutex);
	if (bias != g_biased_for)
	{
		g_biased.clear();
		g_biased_for = bias;
		log_line("texture mip bias %.2f", bias);
	}
	// one of ours, still bound from before: start again from the game's
	const auto back = g_original.find(bound);
	ID3D11SamplerState *original = back != g_original.end() ? back->second : bound;
	auto it = g_biased.find(original);
	if (it == g_biased.end())
	{
		D3D11_SAMPLER_DESC desc;
		original->GetDesc(&desc);
		ID3D11SamplerState *ours = nullptr;
		if (D3D11_DECODE_IS_ANISOTROPIC_FILTER(desc.Filter) && desc.MaxLOD > 0.0f)
		{
			desc.MipLODBias += bias;
			ID3D11Device *device = nullptr;
			context->GetDevice(&device);
			device->CreateSamplerState(&desc, &ours);
			device->Release();
			if (ours != nullptr && ours != original)
				g_original[ours] = original;
		}
		it = g_biased.emplace(original, ours).first;
	}
	return it->second;
}

std::atomic<bool> g_bind_hooked{ false }; // the loader reports sampler binds

void apply_mip_bias(ID3D11DeviceContext *context)
{
	if (g_bind_hooked.load(std::memory_order_relaxed))
		return; // done as samplers are bound, far cheaper than at every draw
	if (g_map_open || g_screen_width <= g_width_render + 8 || g_width_render == 0)
		return;
	ID3D11DepthStencilView *depth = nullptr;
	context->OMGetRenderTargets(0, nullptr, &depth);
	if (depth == nullptr)
		return; // not scene geometry
	depth->Release();
	const float bias = std::log2(static_cast<float>(g_width_render) / g_screen_width) + g_mip_offset;

	ID3D11SamplerState *samplers[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] = {};
	context->PSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
	thread_local ID3D11SamplerState *seen[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] = {};
	thread_local float seen_for = 0.0f;
	if (seen_for == bias && memcmp(seen, samplers, sizeof(samplers)) == 0)
	{
		for (auto *sampler : samplers)
			if (sampler != nullptr)
				sampler->Release();
		return;
	}
	memcpy(seen, samplers, sizeof(samplers));
	seen_for = bias;
	// what to bind for what is bound, as far as this thread has asked before:
	// without this every recording thread queued on one lock at nearly every draw
	thread_local std::unordered_map<ID3D11SamplerState *, ID3D11SamplerState *> known;
	thread_local float known_for = 0.0f;
	if (known_for != bias)
	{
		known.clear();
		known_for = bias;
	}
	for (UINT slot = 0; slot < D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT; ++slot)
	{
		ID3D11SamplerState *bound = samplers[slot];
		if (bound == nullptr)
			continue;
		auto it = known.find(bound);
		if (it == known.end())
			it = known.emplace(bound, biased_sampler(context, bound, bias)).first;
		if (it->second != nullptr && it->second != bound)
		{
			context->PSSetSamplers(slot, 1, &it->second);
			seen[slot] = it->second;
		}
		bound->Release();
	}
}

// The game's graphics settings hold the render resolution as two int32; it
// rebuilds its render targets when they change. Found in the retail build with
// this header timestamp; the adapter vendor sits 32 bytes before.
constexpr DWORD kExeTimestamp = 0x57b2e43b;
constexpr uintptr_t kResolutionOffset = 0x716283c;

int *game_resolution()
{
	static int *known = nullptr;
	if (known != nullptr)
		return known[-8] == 0x10de && known[0] >= 640 && known[0] <= 7680 ? known : nullptr;
	const auto base = reinterpret_cast<const uint8_t *>(GetModuleHandleW(nullptr));
	const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
	if (nt->FileHeader.TimeDateStamp != kExeTimestamp)
		return nullptr;
	int *value = reinterpret_cast<int *>(const_cast<uint8_t *>(base) + kResolutionOffset);
	MEMORY_BASIC_INFORMATION info;
	if (VirtualQuery(value - 8, &info, sizeof(info)) == 0 || info.State != MEM_COMMIT ||
		(info.Protect & PAGE_READWRITE) == 0)
		return nullptr;
	if (value[-8] != 0x10de || value[0] < 640 || value[0] > 7680 || value[1] < 360 || value[1] > 4320)
		return nullptr; // not the NVIDIA settings block, or not loaded yet
	known = value;
	return value;
}

float g_choices_applied = 0.0f;
// Writing the size straight from some sizes left the game without its ambient
// light; going from the half size never did. So every change goes through it.
int g_next_width = 0, g_next_height = 0;
unsigned long long g_rebuilt_at = 0, g_next_since = 0, g_rebuilt_since = 0; // since: ms

// Changes the game's resolution, through the half size when needed. The second
// step follows once the game has drawn at the half size for a while: 75 frames
// were too short at high frame rates and the light was lost again.
void switch_to(Host *host, int *value, int width, int height, int patience)
{
	g_next_width = 0;
	if (value[0] == width && value[1] == height)
		return;
	const int screen = static_cast<int>(host->extra[2]);
	const int half = preset_width(screen, 3);
	if (value[0] != half && width != half)
	{
		g_next_width = width;
		g_next_height = height;
		g_next_since = GetTickCount64();
		g_rebuilt_at = 0;
		value[0] = half;
		value[1] = static_cast<int>(half * host->extra[3] / screen + 0.5f);
		return;
	}
	value[0] = width;
	value[1] = height;
}

// The map draws its 3D city without the temporal pass, so DLSS cannot upscale
// it: it runs at full resolution instead. It is told from other frames without
// that pass (pause menu, loading) by its very many draws.
bool g_map = false;
int g_before_map[2] = {};

void watch_map(Host *host, int *value)
{
	static unsigned long long frame = 0;
	static unsigned draws = 0, map_frames = 0, game_frames = 0;
	if (g_frame == frame)
	{
		++draws;
		return;
	}
	const bool temporal = g_temporal_seen == frame;
	// the map (very many draws), the title and the loading room (FXAA only)
	map_frames = !temporal && (draws > 1500 || g_fxaa_seen == frame) ? map_frames + 1 : 0;
	game_frames = temporal ? game_frames + 1 : 0;
	frame = g_frame;
	draws = 1;
	if (value == nullptr || host->extra[2] < 1280.0f)
		return;
	const int screen = static_cast<int>(host->extra[2]);
	if (!g_map && map_frames >= 10 && value[0] < screen && g_next_width == 0 && g_enabled)
	{
		g_map = g_map_open = true;
		g_before_map[0] = value[0];
		g_before_map[1] = value[1];
		log_line("no temporal pass: %dx%d -> full resolution", value[0], value[1]);
		g_switched_ms = GetTickCount64();
		g_exposure_heals = 0;
		switch_to(host, value, screen, static_cast<int>(host->extra[3]), 20);
	}
	else if (g_map && game_frames >= 10)
	{
		g_map = g_map_open = false;
		log_line("temporal pass again: back to %dx%d", g_before_map[0], g_before_map[1]);
		g_switched_ms = GetTickCount64();
		g_exposure_heals = 0;
		switch_to(host, value, g_before_map[0], g_before_map[1], 90);
	}
}

#ifdef ACS_DEV
// Hands off quality test, started by a file named run_test next to the log:
// native resolution as the reference, then half resolution with every model,
// then back to what it was. Needs the scene running and the camera left alone.
int g_auto = 0;
uint64_t g_auto_since = 0;
int g_auto_original[2] = {};

bool auto_test(Host *host, int *value)
{
	if (value == nullptr || host->extra[2] < 1280.0f || g_temporal_seen + 2 < g_frame)
		return g_auto != 0;
	const int screen = static_cast<int>(host->extra[2]), screen_height = static_cast<int>(host->extra[3]);
	const int half = preset_width(screen, 3);
	if (g_auto == 0)
	{
		static uint64_t looked = 0;
		if (g_frame < looked + 60)
			return false;
		looked = g_frame;
		const std::wstring request = g_dir + L"\\run_variants";
		FILE *file = _wfopen(request.c_str(), L"r");
		if (file == nullptr)
			return false;
		g_variants.clear();
		Variant variant;
		while (fscanf(file, "%f %d", &variant.mip, &variant.extra) == 2)
			g_variants.push_back(variant);
		fclose(file);
		DeleteFileW(request.c_str());
		if (g_variants.empty())
			return false;
		g_auto_original[0] = value[0];
		g_auto_original[1] = value[1];
		log_line("test: started at %dx%d", value[0], value[1]);
		switch_to(host, value, screen, screen_height, 90);
		g_auto = 1;
		g_auto_since = g_frame;
		return true;
	}
	const int wanted = g_auto <= 2 ? screen : half;
	const bool there = g_next_width == 0 && value[0] == wanted && g_width_render == static_cast<UINT>(wanted);
	if (!there && (g_auto == 1 || g_auto == 3))
		g_auto_since = g_frame;
	if ((g_auto == 1 || g_auto == 3) && there && g_frame >= g_auto_since + 300)
	{
		g_variant = 0;
		g_variant_reference = g_auto == 1;
		g_variant_taken = 0;
		g_variant_since = g_frame;
		if (!g_variant_reference)
		{
			g_mip_offset = g_variants[0].mip;
			g_extra = g_variants[0].extra;
		}
		log_line("test: pictures at %dx%d", value[0], value[1]);
		++g_auto;
	}
	else if (g_auto == 2 && g_variant < 0)
	{
		switch_to(host, value, half, static_cast<int>(half * host->extra[3] / screen + 0.5f), 90);
		g_auto = 3;
		g_auto_since = g_frame;
	}
	else if (g_auto == 4 && g_variant < 0)
	{
		switch_to(host, value, g_auto_original[0], g_auto_original[1], 90);
		g_auto = 0;
		log_line("test: done");
	}
	return true;
}

bool switch_test(Host *host, int *value)
{
	static uint64_t looked = 0, settled = 0, started = 0;
	if (value == nullptr || host->extra[2] < 1280.0f || g_temporal_seen + 2 < g_frame)
		return false;
	const int screen = static_cast<int>(host->extra[2]), screen_height = static_cast<int>(host->extra[3]);
	if (g_switch_step < 0)
	{
		if (g_frame < looked + 60)
			return false;
		looked = g_frame;
		const std::wstring request = g_dir + L"\\run_switch";
		FILE *file = _wfopen(request.c_str(), L"r");
		if (file == nullptr)
			return false;
		g_switches.clear();
		int width;
		while (fscanf(file, "%d", &width) == 1)
			g_switches.push_back(width);
		fclose(file);
		DeleteFileW(request.c_str());
		if (g_switches.empty())
			return false;
		g_switch_step = 0;
		started = 0;
		log_line("switch test: %zu steps", g_switches.size());
	}
	const int width = std::abs(g_switches[g_switch_step]);
	const int height = static_cast<int>(static_cast<float>(width) * screen_height / screen + 0.5f);
	if (started == 0)
	{
		log_line("switch test: step %d, %d -> %d%s", g_switch_step, value[0], width, g_switches[g_switch_step] < 0 ? " direct" : "");
		if (g_switches[g_switch_step] < 0)
		{
			value[0] = width;
			value[1] = height;
		}
		else
			switch_to(host, value, width, height, 90);
		started = GetTickCount64();
		settled = 0;
		g_exposure_heals = 0;
		g_switched_ms = GetTickCount64();
		return true;
	}
	if (g_next_width != 0)
		return false; // the second step is still to come
	if (g_width_render != static_cast<UINT>(width) && GetTickCount64() < started + 20000)
		return true;
	if (settled == 0)
		settled = GetTickCount64();
	if (GetTickCount64() < settled + 5000)
		return true;
	if (settled != 1)
	{
		g_switch_shot = true;
		settled = 1; // taken at the next upscale
		return true;
	}
	if (g_switch_shot)
		return true;
	started = 0;
	if (++g_switch_step == static_cast<int>(g_switches.size()))
	{
		g_switch_step = -1;
		log_line("switch test: done");
		Beep(1500, 300);
	}
	return true;
}

void perf_test(Host *host)
{
	static unsigned long long since = 0, looked = 0, first_frame = 0;
	static bool counting = false;
	const unsigned long long now = GetTickCount64();
	if (g_perf_step < 0)
	{
		if (now < looked + 1000)
			return;
		looked = now;
		if (!DeleteFileW((g_dir + L"\\run_perf").c_str()))
			return;
		g_perf_step = 0;
		since = now;
		counting = false;
		log_line("perf test: started, %ux%u, jitter choice %d", g_width_render, g_screen_width, g_extra_choice);
	}
	g_extra = g_extra_choice;
	if (!counting && now >= since + 3000)
	{
		counting = true;
		since = now;
		first_frame = host->frame;
		g_cpu_ticks = 0;
		g_corrections = 0;
		g_main_ticks = g_upscale_ticks = 0;
		g_gpu_ms = 0.0;
		g_gpu_samples = 0;
	}
	else if (counting && now >= since + 6000)
	{
		LARGE_INTEGER frequency;
		QueryPerformanceFrequency(&frequency);
		const double frames = static_cast<double>(host->frame - first_frame);
		const char *const names[] = { "everything", "model E", "no sharpening", "no texture bias", "HUD at game size", "DLSS skipped", "everything again", "add-on off" };
		log_line("perf test: %-16s %.1f fps (%.2f ms) | upscale gpu %.2f ms | %.1f depth corrections | add-on cpu in draws %.2f ms, main thread %.2f ms, upscale %.2f ms",
			names[g_perf_step], frames * 1000.0 / (now - since), (now - since) / frames,
			g_gpu_samples != 0 ? g_gpu_ms / g_gpu_samples : 0.0, g_corrections.exchange(0) / frames, 1000.0 * g_cpu_ticks.load() / frequency.QuadPart / frames,
			1000.0 * g_main_ticks / frequency.QuadPart / frames, 1000.0 * g_upscale_ticks / frequency.QuadPart / frames);
		counting = false;
		since = now;
		if (++g_perf_step == 8)
		{
			g_perf_step = -1;
			g_extra = g_extra_choice;
			log_line("perf test: done");
			Beep(1500, 300);
		}
	}
}

#endif
void apply_preset(Host *host)
{
	int *value = game_resolution();
	host->extra[4] = value != nullptr ? static_cast<float>(value[0]) : 0.0f;
	// negative while a switch is under way (and a moment after): the overlay
	// then holds its resolution list
	if (g_next_width != 0 || (host->extra[1] != g_choices_applied && g_temporal_seen + 2 >= g_frame))
		g_switched_ms = GetTickCount64();
	const bool switching = g_switched_ms != 0 && GetTickCount64() < g_switched_ms + 1500;
	host->extra[5] = value == nullptr ? 0.0f : static_cast<float>(switching ? -value[1] : value[1]);
	watch_map(host, value);
	// second step once the game has drawn a few frames at the half size
	if (g_next_width != 0 && g_rebuilt_at == 0 && value != nullptr && g_width_render == static_cast<UINT>(value[0]) &&
		g_temporal_seen + 1 >= g_frame)
	{
		g_rebuilt_at = g_frame;
		g_rebuilt_since = GetTickCount64();
	}
	if (value != nullptr && g_next_width != 0 && ((g_rebuilt_at != 0 && g_frame >= g_rebuilt_at + 75 && GetTickCount64() >= g_rebuilt_since + 2500) ||
		GetTickCount64() >= g_next_since + 12000))
	{
		log_line("preset: second step -> %dx%d", g_next_width, g_next_height);
		value[0] = g_next_width;
		value[1] = g_next_height;
		g_next_width = 0;
		return;
	}
	if (g_exposure_bad > 60 && g_next_width == 0 && value != nullptr && g_exposure_heals < 3 && host->extra[2] >= 1280.0f)
	{
		++g_exposure_heals;
		g_exposure_bad = 0;
		const int screen = static_cast<int>(host->extra[2]);
		const int half = preset_width(screen, 3);
		const int other = value[0] == half ? screen : half;
		log_line("exposure %g (was %g) after a switch: resizing again, try %d", g_exposure_value, g_exposure_good, g_exposure_heals);
		g_next_width = value[0];
		g_next_height = value[1];
		g_next_since = GetTickCount64();
		g_rebuilt_at = 0;
		value[0] = other;
		value[1] = static_cast<int>(other * host->extra[3] / screen + 0.5f);
		return;
	}
#ifdef ACS_DEV
	if (switch_test(host, value) || auto_test(host, value))
		return;
#else
#endif
	// only while the scene runs, and once per choice: the game's menu stays in charge
	if (g_map || g_next_width != 0 || value == nullptr || host->extra[1] == g_choices_applied || g_temporal_seen + 2 < g_frame)
		return;
	const int preset = static_cast<int>(host->extra[0]) - 1;
	if (preset < 0 || preset > 4 || host->extra[2] < 1280.0f)
		return;
	g_choices_applied = host->extra[1];
	g_exposure_heals = 0;
	const int screen = static_cast<int>(host->extra[2]);
	const int width = preset_width(screen, preset);
	const int height = static_cast<int>(width * host->extra[3] / screen + 0.5f);
	if (value[0] == width && value[1] == height)
		return;
	log_line("preset %d: resolution %dx%d -> %dx%d", preset, value[0], value[1], width, height);
	switch_to(host, value, width, height, 90);
}

// The passes that rebuild a pixel's position from depth to look it up in the sun
// shadow maps. The game's matrices know its own jitter but not our viewport
// offset, so shadows flickered with a large one. These passes get a depth with
// the offset taken out again; everything else keeps the real one.
const uint32_t kShadowPasses[] = { 0x4b32df80, 0xa078f0e9, 0x65f0db24, 0x3b398cc9, 0x820825e8, 0x51f0a29e, 0x7294c633, 0x2c9ab6f4 };
constexpr UINT kShadowSlots = 16;

// Each pixel keeps its own surface (the one its colour and normal are of): its
// depth only moves along that surface's slope. Device depth is linear across the
// screen on a flat surface, so this is exact there. Of the two one-sided slopes
// the smaller is the one that does not cross an edge. Taking the depth from the
// neighbouring pixel instead put dark rims on edges.
const char kUnshiftSource[] = R"(
cbuffer Constants : register(b0) { float2 Move; float2 Unused; };
Texture2D<float> Depth : register(t0);
RWTexture2D<float> Target : register(u0);
float Slope(float here, float before, float after)
{
	const float back = here - before, ahead = after - here;
	const float slope = abs(back) < abs(ahead) ? back : ahead;
	return abs(slope) > 0.03 * here ? 0.0 : slope; // too thin to have a slope
}
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	uint width, height;
	Target.GetDimensions(width, height);
	if (id.x >= width || id.y >= height)
		return;
	const int2 limit = int2(width, height) - 1, p = int2(id.xy);
	const float z = Depth.Load(int3(p, 0));
	const float dx = Slope(z, Depth.Load(int3(clamp(p - int2(1, 0), 0, limit), 0)), Depth.Load(int3(clamp(p + int2(1, 0), 0, limit), 0)));
	const float dy = Slope(z, Depth.Load(int3(clamp(p - int2(0, 1), 0, limit), 0)), Depth.Load(int3(clamp(p + int2(0, 1), 0, limit), 0)));
	Target[id.xy] = z + dx * Move.x + dy * Move.y;
}
)";

std::mutex g_unshift_mutex;
ID3D11ComputeShader *g_unshift = nullptr;
ID3D11Buffer *g_unshift_constants = nullptr;
struct Unshifted
{
	ID3D11Resource *source = nullptr; // address only
	ID3D11Texture2D *texture = nullptr;
	ID3D11ShaderResourceView *srv = nullptr;
	ID3D11UnorderedAccessView *uav = nullptr;
	UINT width = 0, height = 0;
	void drop()
	{
		release(srv);
		release(uav);
		release(texture);
		width = height = 0;
	}
} g_unshifted[2]; // one per depth: the readable copy and the depth buffer itself

// Slots to give back at the next draw on the same context.
struct Replaced
{
	ID3D11DeviceContext *context = nullptr;
	int count = 0;
	UINT slot[4] = {};
	ID3D11ShaderResourceView *original[4] = {}, *ours[4] = {};
};
thread_local Replaced t_replaced;

void restore_depth(ID3D11DeviceContext *context)
{
	Replaced &r = t_replaced;
	if (r.count == 0)
		return;
	for (int i = 0; i < r.count; ++i)
	{
		if (r.context == context)
		{
			ID3D11ShaderResourceView *bound = nullptr;
			context->PSGetShaderResources(r.slot[i], 1, &bound);
			// ours still there, or unbound by the runtime: the game's again
			if (bound == r.ours[i] || bound == nullptr)
				context->PSSetShaderResources(r.slot[i], 1, &r.original[i]);
			release(bound);
		}
		release(r.original[i]);
		release(r.ours[i]);
	}
	r.count = 0;
}

bool make_unshifted(ID3D11DeviceContext *context, Unshifted &u, ID3D11Resource *source, UINT width, UINT height)
{
	ID3D11Device *device = nullptr;
	context->GetDevice(&device);
	if (g_unshift == nullptr)
	{
		ID3DBlob *code = nullptr, *errors = nullptr;
		if (SUCCEEDED(D3DCompile(kUnshiftSource, sizeof(kUnshiftSource) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
			device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_unshift);
		release(code);
		release(errors);
		D3D11_BUFFER_DESC constants = {};
		constants.ByteWidth = 16;
		constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		device->CreateBuffer(&constants, nullptr, &g_unshift_constants);
		if (g_unshift == nullptr)
			log_line("depth correction: shader failed");
	}
	if (u.width != width || u.height != height)
	{
		u.drop();
		D3D11_TEXTURE2D_DESC desc = {};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R32_FLOAT;
		desc.SampleDesc.Count = 1;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &u.texture)))
		{
			device->CreateShaderResourceView(u.texture, nullptr, &u.srv);
			device->CreateUnorderedAccessView(u.texture, nullptr, &u.uav);
			u.width = width;
			u.height = height;
		}
	}
	u.source = source;
	device->Release();
	return g_unshift != nullptr && g_unshift_constants != nullptr && u.srv != nullptr && u.uav != nullptr;
}

void correct_depth(ID3D11DeviceContext *context, uint32_t hash, unsigned long long frame)
{
	bool wanted = false;
	for (const uint32_t pass : kShadowPasses)
		wanted |= pass == hash;
	if (!wanted)
		return;
	float x = 0.0f, y = 0.0f;
	extra_offset(frame, x, y);
	if (x == 0.0f && y == 0.0f)
		return;
	ID3D11Resource *readable = nullptr; // address only
	{
		const std::lock_guard<std::mutex> lock(g_depth_mutex);
		if (g_depth_srv != nullptr)
		{
			g_depth_srv->GetResource(&readable);
			readable->Release();
		}
	}

	ID3D11ShaderResourceView *bound[kShadowSlots] = {};
	context->PSGetShaderResources(0, kShadowSlots, bound);
	const std::lock_guard<std::mutex> lock(g_unshift_mutex);
	Replaced &r = t_replaced;
	for (UINT slot = 0; slot < kShadowSlots; ++slot)
	{
		if (bound[slot] == nullptr || r.count == 4)
			continue;
		ID3D11Resource *resource = nullptr;
		bound[slot]->GetResource(&resource);
		const int which = resource == readable ? 0 : resource == g_scene_depth.load() ? 1 : -1;
		resource->Release();
		if (which < 0)
			continue;
		D3D11_TEXTURE2D_DESC desc;
		static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
		Unshifted &u = g_unshifted[which];
		if (desc.Width != g_width_render || desc.SampleDesc.Count != 1 || !make_unshifted(context, u, resource, desc.Width, desc.Height))
			continue;

		Corrected &made = t_corrected;
		if (made.context != context || made.frame != frame)
			made = { context, frame, {} };
		if (made.source[which] != resource)
		{
			ID3D11ComputeShader *shader = nullptr;
			ID3D11ShaderResourceView *source = nullptr;
			ID3D11UnorderedAccessView *target = nullptr;
			ID3D11Buffer *constants = nullptr;
			context->CSGetShader(&shader, nullptr, nullptr);
			context->CSGetShaderResources(0, 1, &source);
			context->CSGetUnorderedAccessViews(0, 1, &target);
			context->CSGetConstantBuffers(0, 1, &constants);
			const float move[4] = { x, y, 0, 0 };
			context->UpdateSubresource(g_unshift_constants, 0, nullptr, move, 0, 0);
			context->CSSetShader(g_unshift, nullptr, 0);
			context->CSSetConstantBuffers(0, 1, &g_unshift_constants);
			context->CSSetShaderResources(0, 1, &bound[slot]);
			context->CSSetUnorderedAccessViews(0, 1, &u.uav, nullptr);
			context->Dispatch((desc.Width + 7) / 8, (desc.Height + 7) / 8, 1);
			context->CSSetShader(shader, nullptr, 0);
			context->CSSetConstantBuffers(0, 1, &constants);
			context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
			context->CSSetShaderResources(0, 1, &source);
			release(shader);
			release(source);
			release(target);
			release(constants);
			made.source[which] = resource;
			++g_corrections;
		}

		context->PSSetShaderResources(slot, 1, &u.srv);
		r.context = context;
		r.slot[r.count] = slot;
		r.original[r.count] = bound[slot];
		r.original[r.count]->AddRef();
		r.ours[r.count] = u.srv;
		u.srv->AddRef();
		++r.count;

		static std::unordered_map<uint32_t, bool> logged;
		if (!logged[hash])
		{
			logged[hash] = true;
			log_line("depth correction: pass %08x slot %u %ux%u", hash, slot, desc.Width, desc.Height);
		}
	}
	for (auto *view : bound)
		if (view != nullptr)
			view->Release();
}

CORE_EXPORT bool core_draw(ID3D11DeviceContext *context, uint32_t hash, Host *host)
{
	// only the immediate context's thread writes the per frame state below
	if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE)
	{
#ifdef ACS_DEV
		perf_test(host);
#else
#endif
		g_enabled = host->enabled != 0 && g_perf_step != 7;
		g_sign = host->sign;
		g_sharpness = g_perf_step == 2 ? 0.0f : host->sharpness;
#ifdef ACS_DEV
		g_model = g_perf_step == 1 ? 5u : g_ghost >= 0 ? kGhost[g_ghost].model : g_sweep >= 0 ? kSweepModels[g_sweep] : static_cast<unsigned>(host->extra[6]);
#else
		g_model = static_cast<unsigned>(host->extra[6]);
#endif
	}
	g_frame = host->frame;
	if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && g_variant < 0)
	{
		// extra[7]: the overlay's jitter choice + 1; F7 writes back to it
		static float seen = -1.0f;
		if (host->extra[7] < 1.0f)
			host->extra[7] = static_cast<float>(g_extra_choice + 1);
		if (host->extra[7] != seen)
		{
			seen = host->extra[7];
			g_extra = g_extra_choice = static_cast<int>(seen) - 1;
			log_line("extra jitter %d", g_extra);
		}
		else if (g_extra_choice != static_cast<int>(seen) - 1)
			host->extra[7] = seen = static_cast<float>(g_extra_choice + 1);
	}
	if (g_log == nullptr)
	{
		const std::lock_guard<std::mutex> lock(g_depth_mutex);
		if (g_log == nullptr)
		{
			g_dir = host->dir;
			g_log = _wfopen((g_dir + L"\\acsdlss.log").c_str(), L"a");
			log_line("core built " __DATE__ " " __TIME__ " loaded at frame %llu", g_frame);
		}
	}
	if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE)
		restore_hud(context);
#ifdef ACS_DEV
	struct CpuTime
	{
		bool immediate = false;
		LARGE_INTEGER begin;
		CpuTime() { QueryPerformanceCounter(&begin); }
		~CpuTime()
		{
			LARGE_INTEGER end;
			QueryPerformanceCounter(&end);
			g_cpu_ticks += end.QuadPart - begin.QuadPart;
			if (immediate)
				g_main_ticks += end.QuadPart - begin.QuadPart;
		}
	} cpu_time;
	cpu_time.immediate = context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
#endif
	restore_depth(context);
	if (g_enabled && !g_failed)
	{
		apply_extra_jitter(context, host->frame);
		correct_depth(context, hash, host->frame);
	}
	const bool hud = g_enabled && !g_failed && g_perf_step != 4 && hash != kHudHash && context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE &&
		redirect_hud(context);
	if (g_enabled && !g_failed && !hud)
		apply_mip_bias(context);
	const bool handled = handle(context, hash);
	if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE)
		apply_preset(host);
	if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE)
	{
		host->last_eval = g_last_eval;
		host->width = g_width;
		host->height = g_height;
		host->failed = g_failed;
	}
	return handled;
}

// Called when the game binds pixel shader samplers: sharper texture mips while
// upscaling.
CORE_EXPORT void core_samplers(ID3D11DeviceContext *context, uint32_t first, uint32_t count,
	ID3D11SamplerState *const *samplers)
{
	if (!g_bind_hooked.exchange(true, std::memory_order_relaxed))
		log_line("sampler binds reported by the loader");
	if (!g_enabled || g_failed || g_perf_step == 3 || g_map_open || g_width_render == 0 ||
		g_screen_width <= g_width_render + 8 || first + count > D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT)
		return;
	const float bias = std::log2(static_cast<float>(g_width_render) / g_screen_width) + g_mip_offset;
	thread_local std::unordered_map<ID3D11SamplerState *, ID3D11SamplerState *> known;
	thread_local float known_for = 0.0f;
	if (known_for != bias)
	{
		known.clear();
		known_for = bias;
	}
	ID3D11SamplerState *replaced[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];
	bool changed = false;
	for (uint32_t i = 0; i < count; ++i)
	{
		ID3D11SamplerState *bound = samplers[i];
		replaced[i] = bound;
		if (bound == nullptr)
			continue;
		auto it = known.find(bound);
		if (it == known.end())
			it = known.emplace(bound, biased_sampler(context, bound, bias)).first;
		if (it->second != nullptr && it->second != bound)
		{
			replaced[i] = it->second;
			changed = true;
		}
	}
	if (changed)
		context->PSSetSamplers(first, count, replaced);
}

CORE_EXPORT void core_clear_depth(ID3D11Resource *depth, int inverted)
{
	const std::lock_guard<std::mutex> lock(g_depth_mutex);
	g_cleared[reinterpret_cast<uint64_t>(depth)] = inverted != 0;
}

// Another copy of the core takes over: give everything back.
CORE_EXPORT void core_stop()
{
	if (g_feature != nullptr)
		NVSDK_NGX_D3D11_ReleaseFeature(g_feature);
	g_feature = nullptr;
	if (g_params != nullptr)
		NVSDK_NGX_D3D11_DestroyParameters(g_params);
	g_params = nullptr;
	if (g_device != nullptr)
		NVSDK_NGX_D3D11_Shutdown1(g_device);
	release(g_motion_uav);
	release(g_motion);
	release(g_output);
	release(g_output_srv);
	release(g_sharp_uav);
	release(g_sharp);
	release(g_sharpen);
	release(g_constants);
	release(g_depth_srv);
	release(g_pass_copy);
	release(g_compose);
	release(g_game_motion);
	release(g_marks);
	release(g_bias_uav);
	release(g_bias_mask);
	g_unshifted[0].drop();
	g_unshifted[1].drop();
	release(g_unshift);
	release(g_unshift_constants);
	release(g_exposure);
	release(g_exposure_staging);
	drop_history();
	release(g_flow_constants);
	release(g_linear);
	release_hud();
	release(g_final_uav);
	release(g_final);
	release(g_sharp_srv);
	release(g_temporal_copy);
	for (auto *&buffer : g_readback)
		release(buffer);
	release(g_decode);
	release(g_clean_state);
	release(g_device);
	log_line("core stopped");
	if (g_log != nullptr)
		fclose(g_log);
	g_log = nullptr;
}
