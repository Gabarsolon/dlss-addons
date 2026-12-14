// Hot-swappable core: DLAA for The Evil Within.
// - At the game's camera motion pass: build motion vectors and depth.
// - At the final post-processing pass: run DLAA on its colour input, before grain and grading.
// - The game's FXAA pass is skipped in a frame DLAA ran in.
// - Optional jitter shifts the viewport of scene geometry by less than a pixel.
#define ImTextureID ImU64
#include "host.h"
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <psapi.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

using namespace reshade::api;

#include "mip_bias.h"

namespace {
const tew::Host *g_host = nullptr;

template <typename T> void release(T *&object)
{
	if (object != nullptr)
		object->Release();
	object = nullptr;
}

void log(const char *format, ...)
{
	if (FILE *f = _wfopen((std::wstring(g_host->dir) + L"\\tewdlss.log").c_str(), L"a"))
	{
		va_list args;
		va_start(args, format);
		vfprintf(f, format, args);
		va_end(args);
		fputc('\n', f);
		fclose(f);
	}
}
}

#ifndef TEW_RELEASE
#include "capture.h"
#endif
#include "dlss.h"
#include "cvar.h"
#include "camera_fallback.h"

namespace {

constexpr uint32_t kMotionShaderHash = 0x8a6aaa58;
constexpr uint32_t kLightingCameraHash = 0x72a43206;
constexpr uint32_t kFogCameraHash = 0x654b240e;
constexpr uint32_t kCompositeShaderHash = 0x11e93968;
constexpr uint32_t kFxaaShaderHash = 0x8757b6da;
constexpr uint32_t kFinalShaderHash = 0xb95da120; // stretches the finished image to the screen

std::mutex g_mutex; // engine and shader cache; draws arrive from deferred contexts too
dlss::Engine g_engine;
camera_fallback::Camera g_fallback_camera;
unsigned g_motion_source = 0; // 1 native blur pass, 2 lighting/fog camera history
std::wstring g_ini;
bool g_enabled = true, g_jitter = true, g_hotkeys = true;
#ifdef TEW_RELEASE
constexpr bool g_invert_x = false, g_invert_y = false, g_benchmark_running = false;
#else
bool g_invert_x = false, g_invert_y = false;
bool g_benchmark_running = false;
#endif
float g_strength = 1.0f, g_sharpness = 0.0f, g_clarity = 0.0f;
ID3D11Resource *g_scene_color = nullptr; // held from the first effect draw to the motion pass
std::atomic<uint64_t> g_before_frame{ 0 }, g_mask_frame{ 0 };
std::unordered_map<uint32_t, bool> g_effect_shader;
// Engine resolution scaling (experimental): the engine's own dynamic resolution variables.
cvar::Variable g_rs_enable, g_rs_x, g_rs_y, g_swap;
bool g_unlock = false; // write r_swapInterval 0 (vsync off) every frame
cvar::Variable g_glare;
bool g_post_off = false, g_glare_written = false; // write r_skipGlare 1: the game's post effects off
float g_swap_original = -2;
bool g_swap_written = false;
bool g_rs_found = false, g_rs_control = false;
float g_orig_enable = 0, g_orig_x = 0, g_orig_y = 0;
mip::Cache g_mip;
bool g_borderless = false, g_borderless_applied = false;
HWND g_window = nullptr;
LONG_PTR g_window_style = 0, g_window_exstyle = 0;
RECT g_window_rect = {};
bool g_mip_enabled = true;
float g_mip_offset = -0.5f;
int g_mip_target = 0;
int g_mip_log = 0;
float g_rs_scale = 1.0f; // custom scale
int g_quality = 0;       // index into kQualityModes; 0 leaves the engine alone
unsigned g_model = 0;    // DLSS render preset hint: 0 default
struct QualityMode { const char *name; float scale; };
constexpr QualityMode kQualityModes[] = {
	{ "Engine's own scale", 1.0f }, { "DLAA (100%)", 1.0f }, { "Quality (67%)", 0.667f }, { "Balanced (58%)", 0.58f },
	{ "Performance (50%)", 0.5f }, { "Ultra performance (33%)", 0.333f }, { "Custom", 1.0f },
};
constexpr float kMinScale = 0.33f;
constexpr int kCustom = 6;
constexpr unsigned kModels[] = { 0, 5, 6, 10, 11, 12, 13 };
constexpr int kModelCount = sizeof(kModels) / sizeof(kModels[0]);
constexpr char kModelNames[] = "Default (DLSS decides)\0E (deprecated)\0F (deprecated)\0J\0K\0L\0M\0";
float render_scale() { return (std::max)(kMinScale, g_quality == kCustom ? g_rs_scale : kQualityModes[g_quality].scale); }
bool g_key_down = true;
uint64_t g_frame = 1;
std::atomic<uint64_t> g_motion_frame{ 0 }, g_done_frame{ 0 };
std::atomic<float> g_shift_x{ 0 }, g_shift_y{ 0 };
std::atomic<ID3D11Resource *> g_scene_depth{ nullptr }; // compared only, never dereferenced
std::atomic<uint32_t> g_scene_width{ 0 }, g_scene_height{ 0 };
// With post effects off (r_skipGlare) the composite pass is absent and nothing binds the scene depth near
// the final pass. The game copies it into the depth the camera passes read, so the copy names it.
std::atomic<ID3D11Resource *> g_camera_depth{ nullptr }, g_depth_origin{ nullptr }; // compared only
std::atomic<uint64_t> g_composite_frame{ 0 };
std::atomic<uint32_t> g_out_width{ 0 }, g_out_height{ 0 }; // screen size
std::unordered_map<uint32_t, bool> g_uses_mvp;
std::atomic<uint32_t> g_jittered{ 0 };
uint32_t g_last_jittered = 0;
// Time spent in this add-on's draw, indirect and sampler callbacks, summed over all threads.
std::atomic<long long> g_hook_ticks = 0;
std::atomic<unsigned> g_hook_calls = 0;
std::atomic<long long> g_kind_ticks[4] = {};
std::atomic<unsigned> g_kind_calls[4] = {};
double g_kind_ms[4] = {};
unsigned g_kind_count[4] = {};
double sum_kind_ms[4] = {};
unsigned sum_kind_calls[4] = {};
double g_hook_ms = 0;
unsigned g_hook_count = 0;
// Set true to time the callbacks (costs CPU itself): one line per 300 frames in the log and one in the overlay.
constexpr bool kProfile = false;
struct HookTimer
{
	LARGE_INTEGER start;
	int kind;
	explicit HookTimer(int which) : kind(which)
	{
		if (kProfile)
			QueryPerformanceCounter(&start);
	}
	~HookTimer()
	{
		if (!kProfile)
			return;
		LARGE_INTEGER end;
		QueryPerformanceCounter(&end);
		g_hook_ticks += end.QuadPart - start.QuadPart;
		++g_hook_calls;
		g_kind_ticks[kind] += end.QuadPart - start.QuadPart;
		++g_kind_calls[kind];
	}
};
// Diagnostics: scene-sized draws the jitter left alone, by vertex shader and reason.
#ifndef TEW_RELEASE
std::mutex g_skip_mutex;
std::map<std::pair<uint32_t, char>, uint32_t> g_skipped;
std::map<std::pair<int, int>, uint32_t> g_applied; // shift in 1/1000 px actually used by draws since the last evaluate
std::atomic<int> g_log_skipped{ 0 }; // frames still to count
#endif

uint32_t shader_hash(ID3D11DeviceChild *shader)
{
	if (shader == nullptr)
		return 0;
	const std::lock_guard<std::mutex> lock(g_host->metadata->mutex);
	const auto it = g_host->metadata->shaders.find(reinterpret_cast<uint64_t>(shader));
	return it != g_host->metadata->shaders.end() ? it->second.hash : 0;
}

// Geometry placed with the camera matrix, told apart by the constant name in the shader.
bool uses_mvp(ID3D11VertexShader *shader)
{
	if (shader == nullptr)
		return false;
	const std::lock_guard<std::mutex> lock(g_host->metadata->mutex);
	const auto it = g_host->metadata->shaders.find(reinterpret_cast<uint64_t>(shader));
	if (it == g_host->metadata->shaders.end())
		return false;
	const auto cached = g_uses_mvp.find(it->second.hash);
	if (cached != g_uses_mvp.end())
		return cached->second;
	static constexpr char name[] = "mvpmatrixx";
	const auto &bytes = it->second.bytes;
	return g_uses_mvp[it->second.hash] =
		std::search(bytes.begin(), bytes.end(), name, name + sizeof(name) - 1) != bytes.end();
}

// Called for every draw: shift the viewport for scene geometry, put it back for everything else.
// The game's own viewports start at whole pixels, so a fraction below one pixel is ours.
void apply_jitter(ID3D11DeviceContext *ctx)
{
	ID3D11Resource *const scene = g_scene_depth;
	if (scene == nullptr)
		return;
	D3D11_VIEWPORT viewport[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
	UINT count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	ctx->RSGetViewports(&count, viewport);
	if (count != 1 || viewport[0].Width != g_scene_width || viewport[0].Height != g_scene_height ||
		std::fabs(viewport[0].TopLeftX) >= 1 || std::fabs(viewport[0].TopLeftY) >= 1)
		return;

	float x = 0, y = 0;
	// What the game draws after DLAA has run is not resolved by it, so it must not move.
	const bool resolved = ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && g_done_frame == g_frame;
	if (!resolved && (g_shift_x != 0 || g_shift_y != 0))
	{
		// Per-thread caches (flushed every 300 frames) keep the common draw free of locks and COM calls:
		// a view always has the same resource and a shader the same bytecode.
		struct Local
		{
			uint64_t epoch = ~0ull;
			std::unordered_map<ID3D11DepthStencilView *, ID3D11Resource *> depth_of;
			std::unordered_map<ID3D11VertexShader *, bool> mvp_of;
		};
		thread_local Local local;
		if (local.epoch != g_frame / 300)
		{
			local.epoch = g_frame / 300;
			local.depth_of.clear();
			local.mvp_of.clear();
		}
		ID3D11DepthStencilView *dsv = nullptr;
		ctx->OMGetRenderTargets(0, nullptr, &dsv);
		ID3D11Resource *depth = nullptr;
		if (dsv != nullptr)
		{
			const auto known = local.depth_of.find(dsv);
			if (known != local.depth_of.end())
				depth = known->second;
			else
			{
				ID3D11Resource *resource = nullptr;
				dsv->GetResource(&resource);
				depth = local.depth_of[dsv] = resource;
				release(resource); // only compared, never dereferenced; the view keeps it alive
			}
		}
		ID3D11VertexShader *vs = nullptr;
		ctx->VSGetShader(&vs, nullptr, nullptr);
		char reason = 0;
		if (depth != scene)
			reason = 'd';
		else
		{
			bool mvp;
			const auto cached = local.mvp_of.find(vs);
			if (cached != local.mvp_of.end())
				mvp = cached->second;
			else
			{
				const std::lock_guard<std::mutex> lock(g_mutex);
				mvp = local.mvp_of[vs] = uses_mvp(vs);
			}
			if (mvp)
			{
				x = g_shift_x;
				y = g_shift_y;
				++g_jittered;
#ifndef TEW_RELEASE
				if (g_log_skipped > 0)
				{
					const std::lock_guard<std::mutex> skip_lock(g_skip_mutex);
					++g_applied[{ static_cast<int>(std::lround(x * 1000)), static_cast<int>(std::lround(y * 1000)) }];
				}
#endif
			}
			else
				reason = 'm';
		}
#ifndef TEW_RELEASE
		if (reason != 0 && g_log_skipped > 0)
		{
			const uint32_t hash = shader_hash(vs);
			const std::lock_guard<std::mutex> lock(g_skip_mutex);
			++g_skipped[{ hash, reason }];
		}
#endif
		release(vs);
		release(dsv);
	}
	if (viewport[0].TopLeftX != x || viewport[0].TopLeftY != y)
	{
		viewport[0].TopLeftX = x;
		viewport[0].TopLeftY = y;
		ctx->RSSetViewports(1, viewport);
	}
}

// Particle and effect pixel shaders, told apart by the names in them.
bool is_effect(ID3D11PixelShader *shader)
{
	if (shader == nullptr)
		return false;
	const std::lock_guard<std::mutex> lock(g_host->metadata->mutex);
	const auto it = g_host->metadata->shaders.find(reinterpret_cast<uint64_t>(shader));
	if (it == g_host->metadata->shaders.end())
		return false;
	const auto cached = g_effect_shader.find(it->second.hash);
	if (cached != g_effect_shader.end())
		return cached->second;
	const auto &bytes = it->second.bytes;
	const auto has = [&bytes](const char *name) {
		return std::search(bytes.begin(), bytes.end(), name, name + strlen(name)) != bytes.end();
	};
	return g_effect_shader[it->second.hash] = has("vfxtexturemap") || has("gpuparticleemitterpsparm");
}

// Before the first blended effect draws into the scene, keep a copy of the image without it.
void snapshot_before_effects(ID3D11DeviceContext *ctx)
{
	ID3D11PixelShader *ps = nullptr;
	ctx->PSGetShader(&ps, nullptr, nullptr);
	ID3D11RenderTargetView *rtv = nullptr;
	ID3D11DepthStencilView *dsv = nullptr;
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (is_effect(ps))
		ctx->OMGetRenderTargets(1, &rtv, &dsv);
	if (rtv != nullptr && dsv != nullptr)
	{
		ID3D11Resource *color = nullptr, *depth = nullptr;
		rtv->GetResource(&color);
		dsv->GetResource(&depth);
		ID3D11BlendState *blend = nullptr;
		float factor[4];
		UINT sample_mask;
		ctx->OMGetBlendState(&blend, factor, &sample_mask);
		D3D11_BLEND_DESC blending = {};
		if (blend != nullptr)
			blend->GetDesc(&blending);
		D3D11_RESOURCE_DIMENSION dimension;
		color->GetType(&dimension);
		if (depth == g_scene_depth && blending.RenderTarget[0].BlendEnable && dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
		{
			D3D11_TEXTURE2D_DESC desc;
			static_cast<ID3D11Texture2D *>(color)->GetDesc(&desc);
			if (desc.Width == g_engine.width && desc.Height == g_engine.height && desc.SampleDesc.Count == 1 &&
				(desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS))
			{
				ctx->CopySubresourceRegion(g_engine.before.resource, 0, 0, 0, 0, color, 0, nullptr);
				release(g_scene_color);
				g_scene_color = color;
				g_scene_color->AddRef();
				g_before_frame = g_frame;
			}
		}
		release(blend);
		release(depth);
		release(color);
	}
	release(dsv);
	release(rtv);
	release(ps);
}

void prepare_motion(ID3D11DeviceContext *ctx, bool fallback = false)
{
	ID3D11Buffer *camera = nullptr;
	ID3D11ShaderResourceView *depth = nullptr;
	if (fallback)
	{
		if (!g_fallback_camera.ready(g_frame)) return;
		depth = g_fallback_camera.depth;
		depth->AddRef();
	}
	else
	{
		ctx->PSGetConstantBuffers(0, 1, &camera);
		ctx->PSGetShaderResources(0, 1, &depth);
	}
	if ((camera != nullptr || fallback) && depth != nullptr)
	{
		ID3D11Resource *resource = nullptr;
		depth->GetResource(&resource);
		if (g_camera_depth.exchange(resource) != resource)
			g_depth_origin = nullptr;
		D3D11_RESOURCE_DIMENSION dimension;
		resource->GetType(&dimension);
		if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
		{
			D3D11_TEXTURE2D_DESC desc;
			static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
			const std::lock_guard<std::mutex> lock(g_mutex);
			if (desc.SampleDesc.Count == 1 && g_engine.initialize(ctx, g_host->dir))
			{
				const dlss::Guard guard(ctx, g_engine.clean);
				const float shift[2] = { g_shift_x, g_shift_y };
				const bool upscale = g_out_width > desc.Width && g_out_height > desc.Height;
				if (guard && g_engine.ensure(ctx, desc.Width, desc.Height, upscale ? g_out_width.load() : desc.Width,
					upscale ? g_out_height.load() : desc.Height, g_model) &&
					(!fallback || g_fallback_camera.pack(ctx, g_frame)) &&
					g_engine.prepare(ctx, fallback ? g_fallback_camera.packed : camera, depth, shift))
				{
					const unsigned source = fallback ? 2 : 1;
					if (g_motion_source != source || (fallback && !g_fallback_camera.history(g_frame)))
						g_engine.last_eval = ~0ull;
					if (g_motion_source != source)
						log("Motion source: %s", fallback ? "lighting/fog camera history (blur independent)" : "native camera-motion pass");
					g_motion_source = source;
					g_motion_frame = g_frame;
					if (g_before_frame == g_frame && g_scene_color != nullptr && g_clarity > 0)
					{
						g_engine.build_mask(ctx, g_scene_color, g_clarity);
						g_mask_frame = g_frame;
					}
				}
				release(g_scene_color);
			}
		}
		release(resource);
	}
	release(camera);
	release(depth);
}

// The depth buffer bound at the composite pass is the scene's: the one jitter applies to.
void note_scene(ID3D11DepthStencilView *dsv, UINT width, UINT height)
{
	if (dsv == nullptr)
		return;
	ID3D11Resource *scene = nullptr;
	dsv->GetResource(&scene);
	g_scene_width = width;
	g_scene_height = height;
	g_scene_depth = scene;
	release(scene);
}

// At the final pass, whose input is the finished image at render size: Super Resolution, and DLAA too
// when there was no composite pass.
void evaluate_final(ID3D11DeviceContext *ctx)
{
	ID3D11ShaderResourceView *view = nullptr;
	ctx->PSGetShaderResources(0, 1, &view);
	ID3D11Resource *resource = nullptr;
	if (view != nullptr)
		view->GetResource(&resource);
	D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
	if (resource != nullptr)
		resource->GetType(&dimension);
	if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
	{
		D3D11_TEXTURE2D_DESC desc;
		static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
		const std::lock_guard<std::mutex> lock(g_mutex);
		const bool rgba8 = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS;
		if (rgba8 && desc.Width == g_engine.width && desc.Height == g_engine.height)
		{
			ID3D11ShaderResourceView *result = nullptr;
			{
				const dlss::Guard guard(ctx, g_engine.clean);
				if (guard)
				{
					ctx->CopySubresourceRegion(g_engine.color.resource, 0, 0, 0, 0, resource, 0, nullptr);
					const float jitter[2] = { (g_invert_x ? -1.0f : 1.0f) * g_shift_x, (g_invert_y ? -1.0f : 1.0f) * g_shift_y };
					if (g_engine.evaluate(ctx, jitter, g_frame, g_mask_frame == g_frame))
					{
#ifndef TEW_RELEASE
						capture::dump(ctx, g_engine.color.resource, "in");
#endif
						g_engine.finish(ctx, g_sharpness, false);
#ifndef TEW_RELEASE
						capture::dump(ctx, g_engine.result_view == g_engine.output.srv ? g_engine.output.resource : g_engine.sharpened.resource, "out");
#endif
						result = g_engine.result_view;
					}
				}
			}
			if (result != nullptr)
			{
				ctx->PSSetShaderResources(0, 1, &result); // the game's stretch now samples the DLSS image
				g_done_frame = g_frame;
			}
		}
	}
	release(resource);
	release(view);
}

void evaluate(ID3D11DeviceContext *ctx)
{
	ID3D11ShaderResourceView *view = nullptr;
	ctx->PSGetShaderResources(0, 1, &view);
	ID3D11DepthStencilView *dsv = nullptr;
	ctx->OMGetRenderTargets(0, nullptr, &dsv);
	ID3D11Resource *resource = nullptr;
	if (view != nullptr)
		view->GetResource(&resource);
	D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
	if (resource != nullptr)
		resource->GetType(&dimension);
	if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
	{
		D3D11_TEXTURE2D_DESC desc;
		static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
		const std::lock_guard<std::mutex> lock(g_mutex);
		const bool rgba8 = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS;
		if (rgba8 && desc.Width == g_engine.width && desc.Height == g_engine.height && g_engine.sr())
			note_scene(dsv, desc.Width, desc.Height); // DLSS runs later, at the final pass
		else if (rgba8 && desc.Width == g_engine.width && desc.Height == g_engine.height)
		{
			bool done = false;
			{
				const dlss::Guard guard(ctx, g_engine.clean);
				if (guard)
				{
					ctx->CopySubresourceRegion(g_engine.color.resource, 0, 0, 0, 0, resource, 0, nullptr);
					const float jitter[2] = { (g_invert_x ? -1.0f : 1.0f) * g_shift_x, (g_invert_y ? -1.0f : 1.0f) * g_shift_y };
					const bool use_mask = g_mask_frame == g_frame;
					done = g_engine.evaluate(ctx, jitter, g_frame, use_mask);
#ifndef TEW_RELEASE
					if (g_log_skipped > 0)
					{
						const std::lock_guard<std::mutex> skip_lock(g_skip_mutex);
						log("frame %llu: reported shift (%g,%g), draws used:", static_cast<unsigned long long>(g_frame), g_shift_x.load(), g_shift_y.load());
						for (const auto &[key, count] : g_applied)
							log("    (%g,%g) x%u", key.first / 1000.0, key.second / 1000.0, count);
						g_applied.clear();
					}
					if (use_mask)
						capture::dump(ctx, g_engine.mask.resource, "mask");
					capture::dump(ctx, g_engine.color.resource, "in");
					capture::dump(ctx, g_engine.output.resource, "out");
#endif
					if (done)
						ctx->CopySubresourceRegion(resource, 0, 0, 0, 0, g_engine.finish(ctx, g_sharpness, use_mask), 0, nullptr);
				}
			}
			if (done)
			{
				if (desc.MipLevels != 1 && (desc.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS) != 0)
					ctx->GenerateMips(view);
				g_done_frame = g_frame;
				note_scene(dsv, desc.Width, desc.Height);
			}
		}
	}
	release(resource);
	release(view);
	release(dsv);
}

// Returns true when the draw must be skipped.
bool handle_draw(command_list *cmd_list, uint32_t count, uint32_t instances)
{
	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());
#ifndef TEW_NATIVE_MEMORY_DIAGNOSTICS
	apply_jitter(ctx);
	if (g_enabled && g_clarity > 0 && g_scene_depth != nullptr && g_before_frame != g_frame &&
		g_done_frame != g_frame && ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE)
		snapshot_before_effects(ctx);
#endif
	if (count > 6 || instances > 1 || !g_enabled || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
		return false;
	ID3D11PixelShader *ps = nullptr;
	ctx->PSGetShader(&ps, nullptr, nullptr);
	const uint32_t hash = shader_hash(ps);
	release(ps);
	if (hash == kLightingCameraHash || hash == kFogCameraHash)
	{
		const std::lock_guard<std::mutex> lock(g_mutex);
		if (g_fallback_camera.current_frame != g_frame)
		{
			ID3D11Buffer *camera = nullptr;
			ID3D11ShaderResourceView *depth = nullptr;
			ctx->PSGetConstantBuffers(0, 1, &camera);
			ctx->PSGetShaderResources(0, 1, &depth);
			g_fallback_camera.record(ctx, camera, depth, g_frame);
			release(camera); release(depth);
		}
	}
	if (hash == kMotionShaderHash)
		prepare_motion(ctx);
	else if (hash == kCompositeShaderHash && g_done_frame != g_frame)
	{
		g_composite_frame = g_frame;
		if (g_motion_frame != g_frame) prepare_motion(ctx, true);
		if (g_motion_frame == g_frame) evaluate(ctx);
	}
	else if (hash == kFinalShaderHash && g_done_frame != g_frame)
	{
		const bool no_composite = g_composite_frame != g_frame;
		if (g_motion_frame != g_frame)
			prepare_motion(ctx, true);
		if (g_motion_frame == g_frame)
		{
			if (no_composite && g_depth_origin != nullptr)
			{
				g_scene_width = g_engine.width;
				g_scene_height = g_engine.height;
				g_scene_depth = g_depth_origin.load();
			}
			evaluate_final(ctx);
		}
	}
	else if (hash == kFxaaShaderHash && (g_done_frame == g_frame || (g_engine.sr() && g_motion_frame == g_frame)))
		return true; // its target already holds the same image as its input
	return false;
}

bool on_draw(command_list *cmd_list, uint32_t vertices, uint32_t instances, uint32_t first_vertex, uint32_t first_instance)
{
	const HookTimer timer(0);
#ifndef TEW_RELEASE
	capture::on_draw(cmd_list, vertices, instances, first_vertex, first_instance);
#endif
	return handle_draw(cmd_list, vertices, instances);
}

bool on_draw_indexed(command_list *cmd_list, uint32_t indices, uint32_t instances, uint32_t first_index,
	int32_t offset, uint32_t first_instance)
{
	const HookTimer timer(1);
#ifndef TEW_RELEASE
	capture::on_draw_indexed(cmd_list, indices, instances, first_index, offset, first_instance);
#endif
	return handle_draw(cmd_list, indices, instances);
}

bool on_indirect(command_list *cmd_list, indirect_command type, resource buffer, uint64_t offset, uint32_t count, uint32_t stride)
{
	const HookTimer timer(2);
#ifndef TEW_RELEASE
	capture::on_indirect(cmd_list, type, buffer, offset, count, stride);
#endif
#ifndef TEW_NATIVE_MEMORY_DIAGNOSTICS
	apply_jitter(reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native()));
#endif
	return false;
}

void on_samplers(command_list *cmd, shader_stage, pipeline_layout, uint32_t, const descriptor_table_update &update)
{
	const HookTimer timer(3);
#ifndef TEW_NATIVE_MEMORY_DIAGNOSTICS
	g_mip.bound(reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native()), update.binding, update.count,
		static_cast<const sampler *>(update.descriptors));
#endif
}

float halton(uint32_t index, uint32_t base)
{
	float result = 0, fraction = 1;
	for (; index != 0; index /= base)
	{
		fraction /= base;
		result += fraction * (index % base);
	}
	return result;
}

void save_settings()
{
	if (g_benchmark_running)
		return; // temporary benchmark choices must never overwrite the user's settings
	const auto write = [](const wchar_t *key, int value) {
		WritePrivateProfileStringW(L"tewdlss", key, std::to_wstring(value).c_str(), g_ini.c_str());
	};
	write(L"Enabled", g_enabled);
	write(L"Jitter", g_jitter);
	write(L"JitterStrength", static_cast<int>(g_strength * 100 + 0.5f));
	write(L"Mode", g_quality);
	write(L"CustomScale", static_cast<int>(g_rs_scale * 100 + 0.5f));
	write(L"Model", static_cast<int>(g_model));
	write(L"UnlockFps", g_unlock);
	write(L"DisablePostFx", g_post_off);
	write(L"Borderless", g_borderless);
	write(L"MipBias", g_mip_enabled);
	write(L"MipBiasOffset", static_cast<int>(std::lround(g_mip_offset * 100)));
	write(L"MipBiasTarget", g_mip_target);
	write(L"Sharpness", static_cast<int>(g_sharpness * 100 + 0.5f));
	write(L"ParticleClarity", static_cast<int>(g_clarity * 100 + 0.5f));
	write(L"EnableHotkeys", g_hotkeys);
}

constexpr LONG_PTR kFrameStyle = WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU;
constexpr LONG_PTR kFrameExStyle = WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE;

// Borderless window: drop the frame and move the window to the top left of its monitor.
// Only the window style and position change; the client size is kept, so the game's
// swap chain is never resized (set the game's resolution to the desktop's).
// SetWindowLongPtr sends messages to the window's own thread and waits. Calling it on the
// present thread froze the game, so a helper thread does it and the render thread never waits.
std::atomic<bool> g_border_busy = false;

void apply_borderless(HWND hwnd)
{
	if (!hwnd || !IsWindow(hwnd) || g_borderless == g_borderless_applied || g_border_busy.exchange(true))
		return;
	const bool on = g_borderless;
	if (on)
	{
		g_window_style = GetWindowLongPtrW(hwnd, GWL_STYLE);
		g_window_exstyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
		GetWindowRect(hwnd, &g_window_rect);
	}
	const LONG_PTR style = g_window_style, exstyle = g_window_exstyle;
	const RECT rect = g_window_rect;
	g_borderless_applied = on;
	log("borderless %s requested", on ? "on" : "off");
	std::thread([hwnd, on, style, exstyle, rect] {
		if (on)
		{
			MONITORINFO info = { sizeof(info) };
			GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info);
			RECT client;
			GetClientRect(hwnd, &client);
			SetWindowLongPtrW(hwnd, GWL_STYLE, (style & ~kFrameStyle) | WS_POPUP);
			SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exstyle & ~kFrameExStyle);
			SetWindowPos(hwnd, nullptr, info.rcMonitor.left, info.rcMonitor.top, client.right, client.bottom,
				SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
		}
		else
		{
			SetWindowLongPtrW(hwnd, GWL_STYLE, style);
			SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exstyle);
			SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
				SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
		}
		g_border_busy = false;
	}).detach();
}

void apply_scale()
{
	if (!g_rs_found)
	{
		g_rs_found = true;
		g_rs_enable = cvar::find("rs_enable", "0", 0x0a);
		g_rs_x = cvar::find("rs_forceFractionX", "0", 0x0c);
		g_rs_y = cvar::find("rs_forceFractionY", "0", 0x0c);
		g_swap = cvar::find("r_swapInterval", "-2", 0x12);
		g_glare = cvar::find("r_skipGlare", "0", 0x12);
		if (g_swap.valid())
			g_swap_original = g_unlock ? -2.0f : g_swap.read(); // already 0 if an earlier core wrote it
		log("engine scale variables: enable=%d x=%d y=%d", g_rs_enable.valid(), g_rs_x.valid(), g_rs_y.valid());
		// Remember the engine's own values while we have not written anything yet
		// (Mode 0 at start). Otherwise the cvar defaults (all "0") stand in.
		if (g_quality == 0 && g_rs_enable.valid() && g_rs_x.valid() && g_rs_y.valid())
		{
			g_orig_enable = g_rs_enable.read();
			g_orig_x = g_rs_x.read();
			g_orig_y = g_rs_y.read();
			log("engine scale originals: enable=%.2f x=%.2f y=%.2f", g_orig_enable, g_orig_x, g_orig_y);
		}
	}
	if (g_swap.valid())
	{
		if (g_unlock)
		{
			g_swap.write(0.0f);
			g_swap_written = true;
		}
		else if (g_swap_written)
		{
			g_swap.write(g_swap_original);
			g_swap_written = false;
		}
	}
	// Unticked and never written leaves the game's own config value alone.
	if (g_post_off)
	{
		g_glare.write(1.0f);
		g_glare_written = true;
	}
	else if (g_glare_written)
	{
		g_glare.write(0.0f);
		g_glare_written = false;
	}
	const bool was_control = g_rs_control;
	g_rs_control = g_quality != 0;
	if (!g_rs_enable.valid() || !g_rs_x.valid() || !g_rs_y.valid())
		return;
	if (!g_rs_control)
	{
		if (was_control)
		{
			g_rs_enable.write(g_orig_enable);
			g_rs_x.write(g_orig_x);
			g_rs_y.write(g_orig_y);
			log("engine scale restored: enable=%.2f x=%.2f y=%.2f", g_orig_enable, g_orig_x, g_orig_y);
		}
		return;
	}
	g_rs_enable.write(1.0f);
	g_rs_x.write(render_scale());
	g_rs_y.write(render_scale());
}

#ifndef TEW_RELEASE
#include "benchmark.h"
#endif
#ifdef TEW_MEMORY_DIAGNOSTICS
#include "memory_diagnostics.h"
#endif

void on_present(effect_runtime *runtime)
{
#ifdef TEW_MEMORY_DIAGNOSTICS
	memory_diagnostics::tick();
#endif
#ifndef TEW_RELEASE
	benchmark::tick(runtime);
#endif
#ifndef TEW_NATIVE_MEMORY_DIAGNOSTICS
	apply_scale();
	g_window = static_cast<HWND>(runtime->get_hwnd());
	apply_borderless(g_window);
#endif
	const bool down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
	const bool allow_hotkeys = g_hotkeys;
	if (allow_hotkeys && !g_benchmark_running && down && !g_key_down)
	{
		g_enabled = !g_enabled;
		save_settings();
	}
	g_key_down = down;
#ifndef TEW_RELEASE
	capture::g_hotkeys = allow_hotkeys;
#endif
	{
		unsigned w = 0, h = 0;
		runtime->get_screenshot_width_and_height(&w, &h);
		g_out_width = w;
		g_out_height = h;
	}
#ifndef TEW_RELEASE
	capture::on_present(runtime);
#endif

	const bool active = g_enabled && g_done_frame == g_frame;
	{
		const std::lock_guard<std::mutex> lock(g_mutex);
		g_fallback_camera.finish_frame(g_frame);
	}
	++g_frame;
	{
		// Bias only while Super Resolution renders below the output size.
		const float ratio = g_rs_control ? std::clamp(render_scale(), kMinScale, 1.0f) : 1.0f;
		g_mip.purge();
		const float before = g_mip.bias;
		g_mip.set(g_enabled && g_mip_enabled && ratio < 0.999f ? std::log2(ratio) + g_mip_offset : 0.0f, g_mip_target);
		if (g_mip.bias != before && g_mip.bias != 0)
			g_mip_log = 120;
		if (g_mip_log > 0 && --g_mip_log == 0)
		{
			const std::lock_guard lock(g_mip.mutex);
			std::string kinds;
			for (const auto &[key, count] : g_mip.kinds)
				kinds += " f" + std::to_string(key >> 16) + "/a" + std::to_string((key >> 8) & 255) + "/n" + std::to_string(key & 255) + "x" + std::to_string(count);
			log("mip: bias %.2f target %d swaps %llu; samplers (filter/address/aniso):%s", g_mip.bias, g_mip_target,
				static_cast<unsigned long long>(g_mip.swaps), kinds.c_str());
			for (const auto &[bias, count] : g_mip.seen)
				log("  game bias %.2f x%u", bias, count);
			g_mip.kinds.clear();
		}
	}
	float x = 0, y = 0;
#ifndef TEW_NATIVE_MEMORY_DIAGNOSTICS
	if (active && g_jitter)
	{
		// 8 phases at full resolution, 8 / scale^2 when rendering smaller (DLSS programming guide).
		const float scale = g_rs_control ? std::clamp(render_scale(), kMinScale, 1.0f) : 1.0f;
		const uint32_t phases = std::clamp(static_cast<uint32_t>(std::lround(8.0f / (scale * scale))), 8u, 72u);
		const uint32_t index = static_cast<uint32_t>(g_frame % phases) + 1;
		x = (halton(index, 2) - 0.5f) * g_strength;
		y = (halton(index, 3) - 0.5f) * g_strength;
	}
#endif
	g_shift_x = x;
	g_shift_y = y;
	{
		const std::lock_guard<std::mutex> lock(g_mutex);
		release(g_scene_color);
	}
	g_last_jittered = g_jittered.exchange(0);
	if (kProfile)
	{
		LARGE_INTEGER frequency;
		QueryPerformanceFrequency(&frequency);
		g_hook_ms = g_hook_ticks.exchange(0) * 1000.0 / frequency.QuadPart;
		g_hook_count = g_hook_calls.exchange(0);
		for (int k = 0; k < 4; ++k)
		{
			g_kind_ms[k] = g_kind_ticks[k].exchange(0) * 1000.0 / frequency.QuadPart;
			g_kind_count[k] = g_kind_calls[k].exchange(0);
			sum_kind_ms[k] += g_kind_ms[k];
			sum_kind_calls[k] += g_kind_count[k];
		}
		static double sum_ms = 0;
		static unsigned sum_calls = 0, frames = 0;
		static LARGE_INTEGER window_start = {};
		sum_ms += g_hook_ms;
		sum_calls += g_hook_count;
		if (frames == 0)
			QueryPerformanceCounter(&window_start);
		if (++frames == 300)
		{
			log("  per frame (ms/calls): draw %.2f/%u, indexed %.2f/%u, indirect %.2f/%u, samplers %.2f/%u", sum_kind_ms[0] / 300, sum_kind_calls[0] / 300,
				sum_kind_ms[1] / 300, sum_kind_calls[1] / 300, sum_kind_ms[2] / 300, sum_kind_calls[2] / 300, sum_kind_ms[3] / 300, sum_kind_calls[3] / 300);
			for (int k = 0; k < 4; ++k)
				sum_kind_ms[k] = 0, sum_kind_calls[k] = 0;
			LARGE_INTEGER now;
			QueryPerformanceCounter(&now);
			log("hook cost per frame over 300 frames: %.3f ms CPU (all threads), %u calls, fps %.0f, mip bias %.2f, enabled %d", sum_ms / 300, sum_calls / 300,
				300.0 * frequency.QuadPart / static_cast<double>(now.QuadPart - window_start.QuadPart), g_mip.bias, g_enabled);
			sum_ms = 0;
			sum_calls = 0;
			frames = 0;
		}
	}
#ifndef TEW_RELEASE
	if (g_log_skipped > 0 && --g_log_skipped == 0)
	{
		const std::lock_guard<std::mutex> lock(g_skip_mutex);
		log("jitter skipped draws (vs hash, d=other depth buffer, m=no mvpmatrix): %zu kinds", g_skipped.size());
		for (const auto &[key, count] : g_skipped)
			log("  vs=%08x %c x%u", key.first, key.second, count);
		g_skipped.clear();
	}
#endif
}

void reset_targets()
{
	const std::lock_guard<std::mutex> lock(g_mutex);
	g_scene_depth = nullptr;
	g_camera_depth = nullptr;
	g_depth_origin = nullptr;
	g_shift_x = 0;
	g_shift_y = 0;
	g_fallback_camera.clear();
	g_motion_source = 0;
	release(g_scene_color);
	g_engine.release_feature();
}

void on_destroy_swapchain(swapchain *, bool) { reset_targets(); }

void on_destroy_device(device *owner)
{
#ifndef TEW_RELEASE
	capture::on_destroy_device(owner);
#endif
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_engine.device == reinterpret_cast<ID3D11Device *>(owner->get_native()))
	{
		g_fallback_camera.clear();
		g_motion_source = 0;
		release(g_scene_color);
		g_engine.stop();
	}
}

#ifndef TEW_RELEASE
// Trial switches for the game's other effect variables: written on click only, never saved.
void draw_effect_tests()
{
	struct Test { const char *label, *name, *fallback; uint16_t type; float ticked, unticked; cvar::Variable variable; };
	static Test tests[] = {
		{ "Test: skip lens flare surfaces", "r_skipLensFlareSurfaces", "0", 0x09, 1, 0 },
		{ "Test: skip emissive glare", "r_skipEmissiveGlare", "0", 0x12, 1, 0 },
		{ "Test: skip post-process noise", "r_skipPostProcessNoise", "0", 0x09, 1, 0 },
		{ "Test: film grain off", "r_screenGrainAmount", "1.0", 0x14, 0, 1 },
	};
	static bool found = false;
	for (auto &test : tests)
	{
		if (!found)
			test.variable = cvar::find(test.name, test.fallback, test.type, test.type == 0x14);
		if (!test.variable.valid())
			continue;
		bool ticked = test.variable.read() == test.ticked;
		if (ImGui::Checkbox(test.label, &ticked))
		{
			test.variable.write(ticked ? test.ticked : test.unticked);
			log("%s = %g", test.name, test.variable.read());
		}
	}
	found = true;
}
#endif

void draw_overlay(effect_runtime *)
{
#ifdef TEW_RELEASE
	ImGui::TextUnformatted("Version 1.0.2");
#endif
#ifdef TEW_MEMORY_DIAGNOSTICS
	ImGui::TextUnformatted("Memory diagnostic build (tewdlss-memory.csv)");
#endif
#ifdef TEW_NATIVE_MEMORY_DIAGNOSTICS
	ImGui::BeginDisabled(g_benchmark_running);
	ImGui::TextWrapped("Native DLAA diagnostic: engine scale/vsync, borderless, mip bias, particles and added jitter are inactive. Saved choices are preserved.");
	bool changed = ImGui::Checkbox("DLAA (F8)", &g_enabled);
	ImGui::Text("%.0f FPS", ImGui::GetIO().Framerate);
	ImGui::Separator();
	changed |= ImGui::Checkbox("Enable hotkeys", &g_hotkeys);
	if (changed) save_settings();
	ImGui::EndDisabled();
	return;
#else
	if (g_benchmark_running)
		ImGui::TextUnformatted("Automated benchmark running; settings restore when it finishes.");
	ImGui::BeginDisabled(g_benchmark_running);
	bool changed = ImGui::Checkbox("DLAA (F8)", &g_enabled);
	{
		const std::lock_guard<std::mutex> lock(g_mutex);
		if (g_engine.failed)
			ImGui::Text("DLSS failed: 0x%08x (see tewdlss.log)", g_engine.last_error);
		else if (!g_enabled)
			ImGui::TextUnformatted("Off: the game's own anti-aliasing runs.");
		else if (g_done_frame + 2 >= g_frame)
			ImGui::Text(g_engine.sr() ? "Super Resolution %ux%u -> %ux%u." : "DLAA at %ux%u.", g_engine.width, g_engine.height,
				g_engine.out_width, g_engine.out_height);
		else if (g_motion_frame + 2 >= g_frame)
			ImGui::TextUnformatted("Waiting: the final post-processing pass was not seen.");
		else
			ImGui::TextUnformatted("Waiting: no supported camera/depth pass. Load a scene.");
	}
	if (g_enabled && g_motion_source == 2 && g_motion_frame + 2 >= g_frame)
		ImGui::TextUnformatted("Motion: lighting/fog camera history (works with blur off)");
	ImGui::TextUnformatted("Set the game's anti-aliasing to FXAA.");
	if (g_rs_enable.valid() && g_rs_x.valid() && g_rs_y.valid())
	{
		std::string modes;
		for (const auto &mode : kQualityModes)
			modes += std::string(mode.name) + '\0';
		changed |= ImGui::Combo("Render scale", &g_quality, modes.c_str());
		if (g_quality == kCustom)
		{
			ImGui::SliderFloat("Custom render scale", &g_rs_scale, kMinScale, 1.0f, "%.2f");
			changed |= ImGui::IsItemDeactivatedAfterEdit();
		}
		if (g_quality == 0)
			ImGui::TextUnformatted("The engine uses its own scale (the values it had before this add-on wrote any are restored).");
		else
			ImGui::Text("Engine renders at %.0f%% of the screen size.", render_scale() * 100);
	}
	else
		ImGui::TextUnformatted("Engine render scale: variables not found in this game build.");
	int model = 0;
	for (int i = 0; i < kModelCount; ++i)
		if (kModels[i] == g_model)
			model = i;
	if (ImGui::Combo("DLSS model", &model, kModelNames))
	{
		g_model = kModels[model];
		changed = true;
	}
	ImGui::TextUnformatted("J and K: transformer, K recommended. L: ultra performance default. M: performance default.");
	ImGui::SliderFloat("Sharpness", &g_sharpness, 0.0f, 1.0f, "%.2f");
	changed |= ImGui::IsItemDeactivatedAfterEdit();
	ImGui::SliderFloat("Particle clarity", &g_clarity, 0.0f, 1.0f, "%.2f");
	changed |= ImGui::IsItemDeactivatedAfterEdit();
	ImGui::TextUnformatted(g_mask_frame + 2 >= g_frame ? "Particle mask: active" : "Particle mask: no effects seen");
	changed |= ImGui::Checkbox("Extra jitter", &g_jitter);
	if (g_jitter)
	{
		ImGui::SliderFloat("Extra jitter strength", &g_strength, 0.0f, 1.0f, "%.2f");
		changed |= ImGui::IsItemDeactivatedAfterEdit();
		ImGui::Text("Jittered draws last frame: %u", g_last_jittered);
	}
	changed |= ImGui::Checkbox("Texture mip bias (upscaling)", &g_mip_enabled);
	if (g_mip_enabled)
	{
		ImGui::SliderFloat("Extra mip bias", &g_mip_offset, -1.5f, 0.5f, "%.2f");
		changed |= ImGui::IsItemDeactivatedAfterEdit();
		changed |= ImGui::Combo("Mip bias applies to", &g_mip_target, "All material samplers\0Anisotropic only\0Repeating trilinear only\0Every sampler with mips (page tables too)\0");
		ImGui::Text("Applied now: %.2f (swaps: %llu)", g_mip.bias, static_cast<unsigned long long>(g_mip.swaps));
	}
	changed |= ImGui::Checkbox("Borderless window", &g_borderless);
	if (g_borderless)
		ImGui::TextUnformatted("Windowed mode only. Set the game's resolution to the desktop's.");
	if (g_swap.valid())
		changed |= ImGui::Checkbox("Disable vsync (r_swapInterval 0)", &g_unlock);
	if (g_glare.valid())
	{
		bool off = g_post_off || g_glare.read() != 0; // the game's config may already have it off
		if (ImGui::Checkbox("Disable game post effects (r_skipGlare)", &off))
		{
			g_post_off = off;
			if (!off)
			{
				g_glare.write(0.0f);
				g_glare_written = false;
			}
			changed = true;
		}
	}
	ImGui::Text("%.0f FPS", ImGui::GetIO().Framerate);
	if (kProfile)
		ImGui::Text("Add-on draw hooks last frame: %.2f ms CPU over %u calls (all threads)", g_hook_ms, g_hook_count);
	if (g_swap.valid() && g_unlock)
		ImGui::Text("r_swapInterval = %g (engine default -2)", g_swap.read());
	ImGui::Separator();
#ifndef TEW_RELEASE
	ImGui::TextUnformatted("Development checks (not saved)");
	draw_effect_tests();
	ImGui::Checkbox("Test: invert reported jitter X", &g_invert_x);
	ImGui::Checkbox("Test: invert reported jitter Y", &g_invert_y);
	if (ImGui::Button("Log draws the jitter skipped"))
		g_log_skipped = 3;
	{
		const std::lock_guard<std::mutex> lock(capture::g_mutex);
		if (ImGui::Button("Capture three frames (F11)"))
			capture::g_requested = true;
		ImGui::TextUnformatted(capture::g_status.c_str());
	}
	ImGui::Separator();
#endif
	changed |= ImGui::Checkbox("Enable hotkeys", &g_hotkeys);
	if (changed)
		save_settings();
	ImGui::EndDisabled();
#endif
}

bool start(const tew::Host *host)
{
	// Bind the ReShade and ImGui tables of this module to the loader's registration.
	reshade::internal::get_reshade_module_handle(host->reshade);
	reshade::internal::get_current_module_handle(host->owner);
	imgui_function_table_instance() = host->imgui;
	static tew::Host copy;
	copy = *host;
	g_host = &copy;
#ifndef TEW_RELEASE
	capture::g_host = &copy;
#else
	log("The Evil Within DLSS 1.0.2 release build, PID %lu", GetCurrentProcessId());
#endif
	g_ini = std::wstring(host->dir) + L"\\tewdlss.ini";
	const auto read = [](const wchar_t *key, int fallback) {
		return static_cast<int>(GetPrivateProfileIntW(L"tewdlss", key, fallback, g_ini.c_str()));
	};
	g_enabled = read(L"Enabled", 1) != 0;
	g_jitter = read(L"Jitter", 1) != 0;
	g_strength = std::clamp(read(L"JitterStrength", 100) / 100.0f, 0.0f, 1.0f);
	g_quality = std::clamp(read(L"Mode", 0), 0, kCustom);
	g_rs_scale = std::clamp(read(L"CustomScale", 100) / 100.0f, kMinScale, 1.0f);
	g_model = static_cast<unsigned>(read(L"Model", 0));
	g_sharpness = std::clamp(read(L"Sharpness", 0) / 100.0f, 0.0f, 1.0f);
	g_clarity = std::clamp(read(L"ParticleClarity", 0) / 100.0f, 0.0f, 1.0f);
	g_hotkeys = read(L"EnableHotkeys", 1) != 0;
	g_unlock = read(L"UnlockFps", 0) != 0;
	g_post_off = read(L"DisablePostFx", 0) != 0;
	g_borderless = read(L"Borderless", 0) != 0;
	g_mip_enabled = read(L"MipBias", 1) != 0;
	g_mip_offset = std::clamp(read(L"MipBiasOffset", -50) / 100.0f, -1.5f, 0.5f);
	g_mip_target = std::clamp(read(L"MipBiasTarget", 3), 0, 3);
#ifdef TEW_NATIVE_MEMORY_DIAGNOSTICS
	log("Native memory diagnostic PID %lu: engine writes, borderless, jitter, sampler bias and particle snapshot inactive", GetCurrentProcessId());
#endif
	return true;
}

bool on_copy(command_list *cmd_list, resource source, resource dest)
{
	auto *const target = reinterpret_cast<ID3D11Resource *>(dest.handle);
	if (target != nullptr && target == g_camera_depth)
		g_depth_origin = reinterpret_cast<ID3D11Resource *>(source.handle);
#ifdef TEW_RELEASE
	(void)cmd_list;
	return false;
#else
	return capture::on_copy_resource(cmd_list, source, dest);
#endif
}

void stop()
{
#ifndef TEW_RELEASE
	benchmark::restore();
	capture::drop_capture();
#endif
	g_mip.clear();
	for (int i = 0; i < 200 && g_border_busy; ++i)
		Sleep(10);
	const std::lock_guard<std::mutex> lock(g_mutex);
	g_fallback_camera.clear();
	g_motion_source = 0;
	release(g_scene_color);
	g_engine.stop();
}

const tew::Core g_api = {
	tew::kVersion, sizeof(tew::Core), start, stop,
#ifdef TEW_RELEASE
	on_destroy_device, on_destroy_swapchain, on_draw, on_draw_indexed, on_indirect, nullptr, nullptr,
	nullptr, nullptr, on_copy, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
	on_present, on_samplers, draw_overlay,
#else
	on_destroy_device, on_destroy_swapchain, on_draw, on_draw_indexed, on_indirect, capture::on_dispatch, nullptr,
	capture::on_clear_target, capture::on_clear_depth, on_copy, capture::on_copy_texture,
	capture::on_resolve, nullptr, nullptr, nullptr, nullptr, on_present, on_samplers, draw_overlay,
#endif
};

}

extern "C" __declspec(dllexport) const tew::Core *tew_get_core_api(uint32_t version, uint32_t size)
{
	return version == tew::kVersion && size == sizeof(tew::Core) ? &g_api : nullptr;
}
