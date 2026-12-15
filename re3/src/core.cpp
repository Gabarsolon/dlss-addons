// RE3 DLSS core, hot-swappable. At 100% Image Quality DLAA replaces the game's
// TAA resolve; below it DLSS Super Resolution takes over the game's upscale.
// F11 records the draws, dispatches, bound resources and constant buffers of
// three frames, plus the shaders, to re3dlaa_capture next to the game. The
// shader files are game bytecode and must stay out of git.
#define ImTextureID ImU64
#include "host.h"
#include <d3d11_1.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>

using namespace reshade::api;

namespace {

re3::Host g_host;
std::mutex g_mutex;
std::wstring g_dir, g_ini;
FILE *g_log = nullptr;
int g_frames_left = 0;
int g_index = 0;
unsigned g_completed = 0;
uint32_t g_event = 0;
bool g_key_down = false;
bool g_toggle_down = false;
bool g_flip_jitter = false;
bool g_keep_taa = false; // development: let the game's TAA run while upscaling
bool g_remove_jitter = true;
bool g_bloom = true;
bool g_fix_distortion = true;
bool g_skip_sharpening = true;
uint64_t g_sharpen_skipped_frame = ~0ull;
float g_sharpness = 0;
float g_highlight_limit = 1000; // luminance ceiling of the game's TAA input while upscaling; 0 is off
unsigned g_model = 0;
// The game's effect mask (its TAA input t0, written by particle shaders): DLSS bias mask, so particles keep their detail.
bool g_particle_mask = false;
ID3D11Resource *g_mask_resource = nullptr; // for Super Resolution, which evaluates later in the frame
// The HDR frame as it was before the first particle draw, to find what the particles changed.
ID3D11Texture2D *g_snapshot = nullptr;
ID3D11ShaderResourceView *g_snapshot_srv = nullptr;
D3D11_TEXTURE2D_DESC g_snapshot_desc{};
uint64_t g_snapshot_frame = ~0ull;
// Pixel shaders of the transparent pass (billboards, polygons, meshes with dynamic transparency).
constexpr uint32_t kParticleShaders[] = { 0xd606e87f, 0x74ea6dec, 0xd423fcb3, 0xbd2e7ef9, 0x2593d6f2, 0xd297178e };
constexpr unsigned kModels[] = { 0, 5, 6, 10, 11, 12, 13 };
// Render scale presets, applied by reframework/autorun/re3dlaa.lua. 0 keeps the game's setting.
constexpr float kScales[] = { 0.0f, 1.0f, 0.6667f, 0.58f, 0.5f, 0.3333f };
int g_scale = 0;
// The game computes SSAO at half the render resolution; below 100% Image Quality the
// REFramework script turns that off so AO keeps the detail it has at 100%.
bool g_full_res_ao = true;
// The game skips SSR when the render height is below 512 px; while upscaling the script
// raises Image Quality just enough to stay at 512 (Ultra Performance at 1440p and below).
bool g_keep_ssr = true;
// Set by the DirectX 12 path: the SSAO and SSR changes are tested in DirectX 11 only.
bool g_d3d12 = false;
// Extra jitter: the game's own offset times (1 + strength), in its camera constants.
std::atomic<uint64_t> g_camera_buffer{0};
std::atomic<uint64_t> g_dlss_frame{~0ull};
std::atomic<uint64_t> g_patched{0};
float g_jitter_max[2]{}; // largest jitter seen by DLSS since the last log line, pixels
std::atomic<uint64_t> g_uploads{0}, g_camera_uploads{0}, g_rejected_values{0};
bool g_extra_jitter = false;
float g_extra_strength = 1.0f;
unsigned g_scale_frames = 0;
bool g_script_alive = false;
bool g_cutscene_native = true; // no TAA draw (cutscene, menu): ask the game for 100% Image Quality
bool g_cutscene = false;
uint64_t g_last_taa = ~0ull;
uint64_t g_upscale_seen = ~0ull;
uint64_t g_sr_prepared = ~0ull;
UINT g_screen_width = 0;
float g_jitter[2]{};
const char *g_status = "waiting for the game's TAA pass (set Anti-Aliasing to TAA)";

struct Pending { ID3D11Buffer *staging; UINT size; uint32_t event; char stage; UINT slot; };
std::vector<Pending> g_pending;
std::unordered_set<uint64_t> g_seen_geometry;
// Every graphics draw of the frame, by vertex and pixel shader: the capture lists only one per target set.
struct DrawCount { unsigned draws = 0; unsigned long long instances = 0, vertices = 0; unsigned width = 0; };
std::map<std::pair<uint32_t, uint32_t>, DrawCount> g_draw_counts;

constexpr uint32_t kTaaShader = 0xddfad309;
// Below 100% Image Quality: a bilinear copy of the finished frame to screen size, before the HUD.
// Adds the upsampled bloom (1280x720, t0) onto the frame; skipping this draw removes bloom.
constexpr uint32_t kBloomShader = 0x629a5b35;
constexpr uint32_t kUpscaleShader = 0xaff99b25;
// When the game's own Image Quality option sets the scale (no REFramework script) the upscale is this later,
// final pass instead (after tone mapping and HUD); its source is slot t0 instead of t1.
constexpr uint32_t kUpscaleShaderFinal = 0x42caa465;

void log(const char *format, ...)
{
	if (FILE *f = _wfopen((std::wstring(g_host.dir) + L"\\re3dlaa.log").c_str(), L"a"))
	{
		va_list args;
		va_start(args, format);
		vfprintf(f, format, args);
		va_end(args);
		fputc('\n', f);
		fclose(f);
	}
}

template <typename T> void release(T *&object)
{
	if (object != nullptr)
		object->Release();
	object = nullptr;
}

uint32_t hash_of(ID3D11DeviceChild *shader)
{
	const std::lock_guard lock(g_host.metadata->mutex);
	const auto it = g_host.metadata->shaders.find(reinterpret_cast<uint64_t>(shader));
	return it != g_host.metadata->shaders.end() ? it->second.hash : 0;
}

void dump_shaders()
{
	std::vector<re3::Shader> shaders;
	{
		const std::lock_guard lock(g_host.metadata->mutex);
		for (const auto &entry : g_host.metadata->shaders)
			shaders.push_back(entry.second);
	}
	const std::wstring dir = g_dir + L"\\shaders";
	CreateDirectoryW(dir.c_str(), nullptr);
	for (const re3::Shader &shader : shaders)
	{
		const wchar_t *prefix = shader.stage == 1 ? L"vs" : shader.stage == 2 ? L"ps" : L"cs";
		wchar_t name[64];
		swprintf_s(name, L"\\%s_%08x.cso", prefix, shader.hash);
		const std::wstring path = dir + name;
		if (shader.bytes.empty() || GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
			continue;
		if (FILE *f = _wfopen(path.c_str(), L"wb"))
		{
			fwrite(shader.bytes.data(), 1, shader.bytes.size(), f);
			fclose(f);
		}
	}
}

void log_view(const char *label, UINT slot, ID3D11View *view)
{
	ID3D11Resource *resource = nullptr;
	view->GetResource(&resource);
	if (resource == nullptr)
		return;

	D3D11_RESOURCE_DIMENSION dimension;
	resource->GetType(&dimension);
	if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
	{
		D3D11_TEXTURE2D_DESC d;
		static_cast<ID3D11Texture2D *>(resource)->GetDesc(&d);
		fprintf(g_log, "    %s%u res=%p %ux%u fmt=%d mips=%u array=%u samples=%u bind=0x%x usage=%u misc=0x%x\n",
			label, slot, resource, d.Width, d.Height, static_cast<int>(d.Format), d.MipLevels, d.ArraySize, d.SampleDesc.Count,
			d.BindFlags, static_cast<unsigned>(d.Usage), d.MiscFlags);
	}
	else
	{
		fprintf(g_log, "    %s%u res=%p dimension=%d\n", label, slot, resource, static_cast<int>(dimension));
	}
	resource->Release();
}

void queue_constant_buffers(ID3D11DeviceContext *ctx, char stage)
{
	ID3D11Buffer *buffers[14] = {};
	if (stage == 'v') ctx->VSGetConstantBuffers(0, 14, buffers);
	else if (stage == 'p') ctx->PSGetConstantBuffers(0, 14, buffers);
	else ctx->CSGetConstantBuffers(0, 14, buffers);

	ID3D11Device *dev = nullptr;
	ctx->GetDevice(&dev);

	for (UINT slot = 0; slot < 14; ++slot)
	{
		if (buffers[slot] == nullptr)
			continue;

		D3D11_BUFFER_DESC desc;
		buffers[slot]->GetDesc(&desc);
		D3D11_BUFFER_DESC staging_desc = {};
		staging_desc.ByteWidth = desc.ByteWidth;
		staging_desc.Usage = D3D11_USAGE_STAGING;
		staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

		ID3D11Buffer *staging = nullptr;
		if (desc.ByteWidth <= 65536 && g_pending.size() < 2048 && SUCCEEDED(dev->CreateBuffer(&staging_desc, nullptr, &staging)))
		{
			ctx->CopyResource(staging, buffers[slot]);
			g_pending.push_back({ staging, desc.ByteWidth, g_event, stage, slot });
		}
		fprintf(g_log, "    %ccb%u res=%p size=%u\n", stage, slot, buffers[slot], desc.ByteWidth);
		buffers[slot]->Release();
	}
	dev->Release();
}

}

#include "dlss.h"
#include "dlss_d3d12.h"
#include "mip_bias.h"
#include "mip_split.h"
#include "mip_runtime.h"

namespace {

dlss::Engine g_dlss;
mip::Cache g_mip;
mip::ShaderEdits g_mip_edits;
bool g_mip_enabled = true;
float g_mip_offset = -0.5f;
constexpr int kDefaultMipTarget = 3; // Selective material textures
int g_mip_target = kDefaultMipTarget;
float g_render_ratio = 1.0f; // render width over screen width while DLSS upscales
std::atomic<uint64_t> g_ratio_frame{0};
#ifdef RE3_DEV
std::atomic<unsigned> g_mip_test_samplers{0xffff};
#endif

#ifdef RE3_DEV
// Render-thread time inside the mip bias callbacks, summed over all threads.
std::atomic<uint64_t> g_hook_ticks{0}, g_hook_calls{0};
thread_local int g_hook_depth = 0;
struct HookTimer {
	LARGE_INTEGER from{};
	HookTimer() { if (g_hook_depth++ == 0) QueryPerformanceCounter(&from); }
	~HookTimer() {
		if (--g_hook_depth != 0) return;
		LARGE_INTEGER to; QueryPerformanceCounter(&to);
		g_hook_ticks += to.QuadPart - from.QuadPart; ++g_hook_calls;
	}
};
#define TIME_MIP_HOOK HookTimer hook_timer
#else
#define TIME_MIP_HOOK
#endif

mip::Plan mip_plan(command_list *cmd)
{
	auto plan = g_mip_edits.select(reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native()),
		*g_host.metadata, g_mip, g_mip.wants_plan());
#ifdef RE3_DEV
	plan.blocked |= std::bitset<16>(g_mip_test_samplers.load() ^ 0xffffu);
#endif
	return plan;
}

void pipeline(command_list *cmd, pipeline_stage, reshade::api::pipeline)
{
	TIME_MIP_HOOK;
	if (!g_mip.needs_refresh()) return;
	g_mip.changed(reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native()), mip_plan(cmd));
}

void forget_context(command_list *cmd)
{
	g_mip_edits.forget(reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native()));
	g_mip.forget(reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native()));
}

namespace core12 { void camera_bound(const descriptor_table_update &update); }

void samplers(command_list *cmd, shader_stage stages, pipeline_layout, uint32_t, const descriptor_table_update &update)
{
	if (cmd->get_device()->get_api() == device_api::d3d12)
		return core12::camera_bound(update);
	if ((stages & shader_stage::pixel) == shader_stage{} || update.descriptors == nullptr || update.count == 0)
		return;
	TIME_MIP_HOOK;
	if (update.type == descriptor_type::shader_resource_view) {
		if (g_mip.wants_plan()) pipeline(cmd, {}, {});
		return;
	}
	if (update.type != descriptor_type::sampler) return;
	g_mip.bound(reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native()), update.binding, update.count,
		static_cast<const sampler *>(update.descriptors), mip_plan(cmd));
}

uint64_t frame() { return g_host.settings->frame.load(); }

bool widen_jitter(float (&v)[72], float strength);
#include "hdr_borderless.h"
#include "core_d3d12.h"

// SceneInfo.projElement[0] of the TAA draw, from the loader's CPU copy: P00, P11, P20, P21.
bool read_projection(ID3D11DeviceContext *ctx, float projection[4])
{
	ID3D11Buffer *buffer = nullptr;
	ctx->PSGetConstantBuffers(0, 1, &buffer);
	if (buffer == nullptr)
		return false;
	g_camera_buffer = reinterpret_cast<uint64_t>(buffer);
	bool ok = false;
	{
		const std::lock_guard lock(g_host.metadata->mutex);
		const auto it = g_host.metadata->buffers.find(reinterpret_cast<uint64_t>(buffer));
		if (it != g_host.metadata->buffers.end() && it->second.bytes.size() >= 176)
		{
			memcpy(projection, it->second.bytes.data() + 160, 16);
			ok = std::isfinite(projection[2]) && std::isfinite(projection[3]) && projection[0] > 0.1f &&
				std::fabs(projection[2]) < 0.01f && std::fabs(projection[3]) < 0.01f;
		}
	}
	buffer->Release();
	return ok;
}

// Hands the chosen scale to the script, with a heartbeat, and checks that it answers.
void exchange_scale()
{
	const std::wstring data = std::wstring(g_host.dir) + L"\\reframework\\data";
	const unsigned long long now = GetTickCount64();
	if (FILE *f = _wfopen((data + L"\\re3dlaa_scale.txt").c_str(), L"w"))
	{
		fprintf(f, "%.4f %llu %d %d", g_cutscene ? 1.0f : kScales[g_scale], now,
			g_full_res_ao && !g_d3d12 ? 1 : 0, g_keep_ssr && !g_d3d12 ? 1 : 0);
		fclose(f);
	}
	unsigned long long echo = 0;
	if (FILE *f = _wfopen((data + L"\\re3dlaa_status.txt").c_str(), L"r"))
	{
		if (fscanf_s(f, "%llu", &echo) != 1)
			echo = 0;
		fclose(f);
	}
	g_script_alive = echo != 0 && now >= echo && now - echo < 5000;
}

// SceneInfo upload. Scales the projection jitter in every value that holds it, so
// geometry, depth reconstruction, velocity and DLSS all see the same offset.
// Widens the camera's own jitter inside SceneInfo (the first 72 floats). False if this is not the main camera.
bool widen_jitter(float (&v)[72], float strength)
{
	const float jx = v[42], jy = v[43];
	const float aspect = v[40] != 0 ? v[41] / v[40] : 0;
	// The main perspective camera only.
	if (!(v[40] > 0.2f && v[40] < 20.0f && aspect > 1.3f && aspect < 2.5f && std::fabs(jx) < 0.002f && std::fabs(jy) < 0.002f))
		return false;
	const float dx = -jx * strength, dy = -jy * strength;
	for (int row = 0; row < 4; ++row) // viewProjMat
	{
		v[row * 4 + 0] += dx * v[row * 4 + 3];
		v[row * 4 + 1] += dy * v[row * 4 + 3];
	}
	for (int i = 0; i < 4; ++i) // viewProjInvMat, rows at 56, 60 and 68
		v[68 + i] -= dx * v[56 + i] + dy * v[60 + i];
	v[42] *= 1 + strength; // projElement[0].zw
	v[43] *= 1 + strength;
	v[52] *= 1 + strength; // projInvElements[1].xy
	v[53] *= 1 + strength;
	return true;
}

bool constants(uint64_t buffer, void *data, size_t size)
{
	++g_uploads;
	if (buffer == g_camera_buffer.load())
		++g_camera_uploads;
	if (buffer != g_camera_buffer.load() || size < 512 || !g_extra_jitter || !g_host.settings->enabled)
		return false;
	const float strength = std::clamp(g_extra_strength, 0.0f, 1.0f);
	const uint64_t last = g_dlss_frame.load();
	// Only while DLSS is resolving: the game's own TAA must not get a wider jitter.
	if (strength <= 0 || last == ~0ull || g_host.settings->frame.load() > last + 2)
		return false;
	float v[72];
	memcpy(v, data, sizeof(v));
	if (!widen_jitter(v, strength))
		return ++g_rejected_values, false;
	memcpy(data, v, sizeof(v));
	++g_patched;
	return true;
}

// Lens distortion, moved from before DLSS to after it (Super Resolution only).
ID3D11Buffer *g_control = nullptr;          // our copy of CBControl with distortion off
ID3D11Buffer *g_control_original = nullptr; // referenced while ours is bound
uint64_t g_distortion_frame = ~0ull;
float g_distortion[4]{};                    // coefficient, refraction, aberration, unused

bool shadow_bytes(ID3D11Buffer *buffer, void *out, size_t size)
{
	const std::lock_guard lock(g_host.metadata->mutex);
	const auto it = g_host.metadata->buffers.find(reinterpret_cast<uint64_t>(buffer));
	if (it == g_host.metadata->buffers.end() || it->second.bytes.size() < size)
		return false;
	memcpy(out, it->second.bytes.data(), size);
	return true;
}

// At the draw after the tone mapping one: give the slot back if it still holds our copy.
void restore_control(ID3D11DeviceContext *ctx)
{
	if (g_control_original == nullptr)
		return;
	ID3D11Buffer *bound = nullptr;
	ctx->PSGetConstantBuffers(9, 1, &bound);
	if (bound == g_control)
		ctx->PSSetConstantBuffers(9, 1, &g_control_original);
	if (bound != nullptr)
		bound->Release();
	g_control_original->Release();
	g_control_original = nullptr;
}

bool texture_desc(ID3D11View *view, D3D11_TEXTURE2D_DESC &desc);

// The game's sharpening pass (or RenoDX's replacement of it) reads the tone mapped
// frame. While upscaling it would sharpen the aliased picture DLSS is about to
// get, so it becomes a plain copy.
ID3D11Resource *g_tonemapped = nullptr; // compared only, never used
uint64_t g_tonemap_frame = ~0ull;

bool skip_sharpening(ID3D11DeviceContext *ctx)
{
	if (g_tonemapped == nullptr)
		return false;
	const ID3D11Resource *tonemapped = g_tonemapped;
	g_tonemapped = nullptr; // only the draw right after tone mapping
	if (!g_skip_sharpening || g_tonemap_frame != frame() || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
		return false;

	ID3D11ShaderResourceView *source = nullptr;
	ctx->PSGetShaderResources(0, 1, &source);
	ID3D11RenderTargetView *target = nullptr;
	ctx->OMGetRenderTargets(1, &target, nullptr);
	bool skipped = false;
	if (source != nullptr && target != nullptr)
	{
		ID3D11Resource *input = nullptr;
		source->GetResource(&input);
		D3D11_TEXTURE2D_DESC in{}, out{};
		if (input == tonemapped && texture_desc(source, in) && texture_desc(target, out) &&
			in.Width == g_dlss.width && out.Width == in.Width && out.Height == in.Height)
		{
			const dlss::Guard state(ctx, g_dlss.clean);
			if (state)
			{
				g_dlss.blit(ctx, source, target, out.Width, out.Height);
				g_sharpen_skipped_frame = frame();
				skipped = true;
			}
		}
		release(input);
	}
	release(source);
	release(target);
	return skipped;
}

// The tone mapping draw: the only one with 3D lookup tables, LensDistortionParam in
// b3 and CBControl in b9. Not found by shader hash, because RenoDX replaces it.
void on_tonemap(ID3D11DeviceContext *ctx)
{
	ID3D11ShaderResourceView *lut = nullptr;
	ctx->PSGetShaderResources(2, 1, &lut);
	D3D11_SHADER_RESOURCE_VIEW_DESC view{};
	if (lut != nullptr)
	{
		lut->GetDesc(&view);
		lut->Release();
	}
	if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE3D)
		return;

	ID3D11RenderTargetView *target = nullptr;
	ctx->OMGetRenderTargets(1, &target, nullptr);
	if (target != nullptr)
	{
		target->GetResource(&g_tonemapped);
		if (g_tonemapped != nullptr)
			g_tonemapped->Release();
		g_tonemap_frame = frame();
		target->Release();
	}
	if (!g_fix_distortion)
		return;

	ID3D11Buffer *lens = nullptr, *control = nullptr;
	ctx->PSGetConstantBuffers(3, 1, &lens);
	ctx->PSGetConstantBuffers(9, 1, &control);
	float parameters[4]{};
	uint32_t enabled[4]{};
	if (lens != nullptr && control != nullptr && shadow_bytes(lens, parameters, 16) && shadow_bytes(control, enabled, 16) &&
		(enabled[0] & 1) != 0 && std::isfinite(parameters[0]) && std::fabs(parameters[0]) < 4)
	{
		if (g_control == nullptr)
		{
			ID3D11Device *device = nullptr;
			ctx->GetDevice(&device);
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = 16;
			desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			if (FAILED(device->CreateBuffer(&desc, nullptr, &g_control)))
				g_control = nullptr;
			device->Release();
		}
		if (g_control != nullptr)
		{
			uint32_t changed[4];
			memcpy(changed, enabled, sizeof(changed));
			changed[0] &= ~1u;
			ctx->UpdateSubresource(g_control, 0, nullptr, changed, 0, 0);
			uint32_t aberration;
			memcpy(&aberration, &parameters[2], 4);
			g_distortion[0] = parameters[0];
			g_distortion[1] = parameters[1];
			g_distortion[2] = aberration != 0 ? 1.0f : 0.0f;
			g_distortion_frame = frame();
			g_control_original = control;
			control->AddRef();
			ctx->PSSetConstantBuffers(9, 1, &g_control);
		}
	}
	release(lens);
	release(control);
}

bool texture_desc(ID3D11View *view, D3D11_TEXTURE2D_DESC &desc)
{
	ID3D11Resource *resource = nullptr;
	view->GetResource(&resource);
	ID3D11Texture2D *texture = nullptr;
	const bool ok = resource != nullptr && SUCCEEDED(resource->QueryInterface(&texture));
	if (ok)
		texture->GetDesc(&desc);
	release(texture);
	release(resource);
	return ok;
}

// CPU copy of one texture, for the capture's motion check only (stalls).
bool read_back(ID3D11DeviceContext *ctx, ID3D11Resource *source, std::vector<uint8_t> &bytes, UINT &pitch)
{
	ID3D11Texture2D *texture = nullptr, *staging = nullptr;
	ID3D11Device *device = nullptr;
	if (FAILED(source->QueryInterface(&texture)))
		return false;
	D3D11_TEXTURE2D_DESC desc;
	texture->GetDesc(&desc);
	desc.Usage = D3D11_USAGE_STAGING;
	desc.BindFlags = desc.MiscFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ctx->GetDevice(&device);
	bool ok = false;
	D3D11_MAPPED_SUBRESOURCE mapped;
	if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)))
	{
		ctx->CopyResource(staging, texture);
		if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
		{
			pitch = mapped.RowPitch;
			bytes.assign(static_cast<uint8_t *>(mapped.pData), static_cast<uint8_t *>(mapped.pData) + size_t(pitch) * desc.Height);
			ctx->Unmap(staging, 0);
			ok = true;
		}
	}
	release(staging);
	release(device);
	release(texture);
	return ok;
}

// One picture of the capture, as raw pixels behind a width, height, format, pitch header.
void dump_image(ID3D11DeviceContext *ctx, ID3D11Resource *resource, const wchar_t *name)
{
	std::vector<uint8_t> bytes;
	UINT pitch = 0;
	ID3D11Texture2D *texture = nullptr;
	if (g_log == nullptr || resource == nullptr || FAILED(resource->QueryInterface(&texture)))
		return;
	D3D11_TEXTURE2D_DESC desc;
	texture->GetDesc(&desc);
	release(texture);
	if (!read_back(ctx, resource, bytes, pitch))
		return;
	wchar_t file[64];
	swprintf_s(file, L"\\img_%04d_f%d_%s.bin", g_index - 1, 3 - g_frames_left, name);
	if (FILE *f = _wfopen((g_dir + file).c_str(), L"wb"))
	{
		const uint32_t header[4] = { desc.Width, desc.Height, static_cast<uint32_t>(desc.Format), pitch };
		fwrite(header, sizeof(header), 1, f);
		fwrite(bytes.data(), 1, bytes.size(), f);
		fclose(f);
	}
}

void dump_view(ID3D11DeviceContext *ctx, ID3D11View *view, const wchar_t *name)
{
	ID3D11Resource *resource = nullptr;
	view->GetResource(&resource);
	dump_image(ctx, resource, name);
	release(resource);
}

// Diagnostic only: the native TAA vertex shader reads its exposure multiplier
// from a raw buffer in VS t0. Keep it with the frame inputs for offline replay.
void dump_taa_exposure(ID3D11DeviceContext *ctx)
{
	if (g_log == nullptr)
		return;
	ID3D11ShaderResourceView *view = nullptr;
	ctx->VSGetShaderResources(0, 1, &view);
	ID3D11Resource *resource = nullptr;
	if (view != nullptr)
		view->GetResource(&resource);
	ID3D11Buffer *buffer = nullptr, *staging = nullptr;
	ID3D11Device *device = nullptr;
	if (resource != nullptr && SUCCEEDED(resource->QueryInterface(&buffer)))
	{
		D3D11_BUFFER_DESC desc{};
		buffer->GetDesc(&desc);
		if (desc.ByteWidth >= 4 && desc.ByteWidth <= 65536)
		{
			desc.Usage = D3D11_USAGE_STAGING;
			desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			ctx->GetDevice(&device);
			if (SUCCEEDED(device->CreateBuffer(&desc, nullptr, &staging)))
			{
				ctx->CopyResource(staging, buffer);
				D3D11_MAPPED_SUBRESOURCE mapped{};
				if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
				{
					wchar_t file[64];
					swprintf_s(file, L"\\exposure_%04d_f%d.bin", g_index - 1, 3 - g_frames_left);
					if (FILE *f = _wfopen((g_dir + file).c_str(), L"wb"))
					{
						fwrite(mapped.pData, 1, desc.ByteWidth, f);
						fclose(f);
					}
					float exposure = 0;
					memcpy(&exposure, mapped.pData, sizeof(exposure));
					fprintf(g_log, "EXPOSURE white_pt=%g bytes=%u\n", exposure, desc.ByteWidth);
					ctx->Unmap(staging, 0);
				}
			}
		}
	}
	release(device);
	release(staging);
	release(buffer);
	release(resource);
	release(view);
}

// Median of the game's stored velocity, in pixels, for sky and geometry apart.
// With a still camera it shows whether the velocity carries the jitter.
void log_motion(ID3D11DeviceContext *ctx, ID3D11ShaderResourceView *velocity, const float projection[4])
{
	ID3D11Resource *resource = nullptr;
	velocity->GetResource(&resource);
	std::vector<uint8_t> motion, depth;
	UINT motion_pitch = 0, depth_pitch = 0;
	D3D11_TEXTURE2D_DESC desc;
	if (texture_desc(velocity, desc) && desc.Format == DXGI_FORMAT_R16G16B16A16_SNORM &&
		read_back(ctx, resource, motion, motion_pitch) && read_back(ctx, g_dlss.depth.resource, depth, depth_pitch))
	{
		std::vector<float> x[2], y[2];
		for (UINT row = 8; row < desc.Height; row += 16)
			for (UINT column = 8; column < desc.Width; column += 16)
			{
				const int16_t *v = reinterpret_cast<const int16_t *>(motion.data() + size_t(row) * motion_pitch) + column * 4;
				const float z = reinterpret_cast<const float *>(depth.data() + size_t(row) * depth_pitch)[column];
				const int kind = z > 0 ? 1 : 0;
				x[kind].push_back(v[1] / 32767.0f * desc.Width * 0.5f);
				y[kind].push_back(v[2] / 32767.0f * desc.Height * -0.5f);
			}
		fprintf(g_log, "MOTION jitter_px=%g,%g\n", projection[2] * desc.Width * -0.5f, projection[3] * desc.Height * 0.5f);
		for (int kind = 0; kind < 2; ++kind)
			if (!x[kind].empty())
			{
				const size_t middle = x[kind].size() / 2;
				std::nth_element(x[kind].begin(), x[kind].begin() + middle, x[kind].end());
				std::nth_element(y[kind].begin(), y[kind].begin() + middle, y[kind].end());
				fprintf(g_log, "MOTION %s samples=%zu median_px=%g,%g\n", kind ? "geometry" : "sky", x[kind].size(), x[kind][middle], y[kind][middle]);
			}
	}
	release(resource);
}

// Copies the colour target once per frame, right before the first particle draw.
void snapshot_before_particles(command_list *cmd)
{
	if (!g_particle_mask || !g_host.settings->enabled || g_snapshot_frame == frame())
		return;
	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native());
	if (ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
		return;
	ID3D11PixelShader *ps = nullptr;
	ctx->PSGetShader(&ps, nullptr, nullptr);
	const uint32_t hash = ps != nullptr ? hash_of(ps) : 0;
	release(ps);
	bool particle = false;
	for (const uint32_t known : kParticleShaders)
		particle = particle || hash == known;
	if (!particle)
		return;
	ID3D11RenderTargetView *rtv = nullptr;
	ctx->OMGetRenderTargets(1, &rtv, nullptr);
	ID3D11Resource *resource = nullptr;
	if (rtv != nullptr)
		rtv->GetResource(&resource);
	release(rtv);
	ID3D11Texture2D *texture = nullptr;
	if (resource != nullptr && SUCCEEDED(resource->QueryInterface(&texture)))
	{
		D3D11_TEXTURE2D_DESC desc;
		texture->GetDesc(&desc);
		if (desc.SampleDesc.Count == 1 && desc.Width >= 640)
		{
			if (g_snapshot == nullptr || g_snapshot_desc.Width != desc.Width || g_snapshot_desc.Height != desc.Height ||
				g_snapshot_desc.Format != desc.Format)
			{
				release(g_snapshot_srv);
				release(g_snapshot);
				D3D11_TEXTURE2D_DESC copy = desc;
				copy.Usage = D3D11_USAGE_DEFAULT;
				copy.BindFlags = D3D11_BIND_SHADER_RESOURCE;
				copy.MiscFlags = copy.CPUAccessFlags = 0;
				ID3D11Device *device = nullptr;
				ctx->GetDevice(&device);
				if (SUCCEEDED(device->CreateTexture2D(&copy, nullptr, &g_snapshot)) &&
					SUCCEEDED(device->CreateShaderResourceView(g_snapshot, nullptr, &g_snapshot_srv)))
					g_snapshot_desc = desc;
				else
				{
					release(g_snapshot_srv);
					release(g_snapshot);
				}
				release(device);
			}
			if (g_snapshot != nullptr)
			{
				ctx->CopyResource(g_snapshot, resource);
				g_snapshot_frame = frame();
			}
		}
	}
	release(texture);
	release(resource);
}

// Bloom switch: the game's bloom chain still runs, only its final add is left out.
bool skip_bloom(command_list *cmd)
{
	if (g_bloom)
		return false;
	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native());
	ID3D11PixelShader *ps = nullptr;
	ctx->PSGetShader(&ps, nullptr, nullptr);
	const bool bloom = ps != nullptr && hash_of(ps) == kBloomShader;
	release(ps);
	return bloom;
}

// Runs DLAA in place of the TAA draw. False leaves the game's own TAA to run.
bool read_taa_exposure(ID3D11DeviceContext *ctx,float &adjustment,bool &use_auto,ID3D11ShaderResourceView **white_point)
{
	ID3D11VertexShader *vertex = nullptr;
	ctx->VSGetShader(&vertex,nullptr,nullptr);
	const bool known_vertex = vertex != nullptr && hash_of(vertex) == 0x3f48df32;
	release(vertex);
	if (!known_vertex)
		return false;
	ID3D11Buffer *buffer = nullptr;
	ctx->VSGetConstantBuffers(1,1,&buffer);
	struct { float adjustment,range,sharpness,pre_range; uint32_t use_auto; } values{};
	const bool valid = buffer != nullptr && shadow_bytes(buffer,&values,sizeof(values)) &&
		std::isfinite(values.adjustment) && values.adjustment > 0 && values.adjustment <= 100 && values.use_auto <= 1;
	release(buffer);
	if (!valid)
		return false;
	adjustment = values.adjustment;
	use_auto = values.use_auto != 0;
	if (!use_auto)
		return true;
	ctx->VSGetShaderResources(0,1,white_point);
	if (*white_point == nullptr)
		return false;
	D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
	(*white_point)->GetDesc(&desc);
	if (desc.ViewDimension != D3D11_SRV_DIMENSION_BUFFEREX ||
		(desc.BufferEx.Flags & D3D11_BUFFEREX_SRV_FLAG_RAW) == 0 || desc.BufferEx.NumElements < 1)
	{
		release(*white_point);
		return false;
	}
	return true;
}

bool replace_taa(command_list *cmd)
{
	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native());
	ID3D11PixelShader *ps = nullptr;
	ctx->PSGetShader(&ps, nullptr, nullptr);
	const bool taa = ps != nullptr && hash_of(ps) == kTaaShader;
	release(ps);
	if (!taa)
		return false;

	g_last_taa = frame();
	if (!g_host.settings->enabled)
	{
		g_status = "off, the game's TAA is running";
		if (g_log != nullptr && ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE)
		{
			ID3D11ShaderResourceView *source = nullptr;
			ID3D11RenderTargetView *target = nullptr;
			ctx->PSGetShaderResources(2, 1, &source);
			ctx->OMGetRenderTargets(1, &target, nullptr);
			if (source != nullptr && target != nullptr)
			{
				dump_taa_exposure(ctx);
				dump_view(ctx, source, L"taa_in");
				ctx->Draw(3, 0);
				dump_view(ctx, target, L"game_taa");
				release(source);
				release(target);
				return true; // the original draw was issued exactly once
			}
			release(source);
			release(target);
		}
		return false;
	}
	if (ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
		return g_status = "TAA is on a deferred context, not supported yet", false;
	if (g_dlss.failed)
		return g_status = "failed, see re3dlaa.log", false;

	// t1 depth, t2 colour, t4 velocity; rt0 the resolved frame.
	ID3D11ShaderResourceView *views[5]{};
	ctx->PSGetShaderResources(0, 5, views);
	ID3D11RenderTargetView *target = nullptr;
	ctx->OMGetRenderTargets(1, &target, nullptr);
	float projection[4]{};
	D3D11_TEXTURE2D_DESC color{}, velocity{}, depth{};
	bool result = false;
	ID3D11Resource *mask = nullptr;
	ID3D11ShaderResourceView *white_point = nullptr;
	if (!views[1] || !views[2] || !views[4] || !target || !texture_desc(views[2], color) ||
		!texture_desc(views[4], velocity) || !texture_desc(views[1], depth) || velocity.Width != color.Width ||
		velocity.Height != color.Height || depth.Width != color.Width || depth.Height != color.Height)
		g_status = "no motion vectors in this frame, the game's TAA is running";
	else if (!read_projection(ctx, projection))
		g_status = "could not read the camera jitter, the game's TAA is running";
	else if (color.Width < g_screen_width && (g_upscale_seen == ~0ull || frame() - g_upscale_seen > 2))
		g_status = "waiting for the upscale pass, the game's TAA is running";
	else if (g_dlss.initialize(ctx))
	{
		float exposure_adjustment = 1;
		bool exposure_auto = false;
		const bool native_exposure = read_taa_exposure(ctx,exposure_adjustment,exposure_auto,&white_point);
		if (g_log != nullptr)
			dump_taa_exposure(ctx);
		const dlss::Guard state(ctx, g_dlss.clean);
		// SR reads the later, tone-mapped scene. Its early pass only needs motion and depth.
		const bool pack_color = color.Width >= g_screen_width || g_log != nullptr;
		if (state && g_dlss.inputs(color.Width, color.Height, pack_color))
		{
			const float sign = g_flip_jitter ? -1.0f : 1.0f;
			g_jitter[0] = projection[2] * color.Width * -0.5f * sign;
			g_jitter[1] = projection[3] * color.Height * 0.5f * sign;
			const float none[2]{};
			for (int i = 0; i < 2; ++i)
				g_jitter_max[i] = (std::max)(g_jitter_max[i], std::fabs(g_jitter[i]));
			g_dlss.pack(ctx, pack_color ? views[2] : nullptr, views[4], views[1], g_remove_jitter ? projection + 2 : none, g_highlight_limit);
			const bool exposure_ready = native_exposure &&
				g_dlss.prepare_exposure(ctx,white_point,exposure_adjustment,exposure_auto);
			if (g_particle_mask && g_snapshot_frame == frame() && g_snapshot != nullptr && g_snapshot_desc.Width == color.Width &&
				g_snapshot_desc.Height == color.Height)
			{
				mask = g_dlss.build_mask(ctx, g_snapshot_srv, views[2]);
				if (mask != nullptr)
					mask->AddRef();
			}
			if (g_log != nullptr)
			{
				log_motion(ctx, views[4], projection);
				dump_image(ctx, g_dlss.color.resource, L"dlss_color");
				dump_image(ctx, g_dlss.motion.resource, L"dlss_motion");
				dump_image(ctx, g_dlss.depth.resource, L"dlss_depth");
				if (views[0] != nullptr)
					dump_view(ctx, views[0], L"effect_mask");
			}
			if (color.Width < g_screen_width)
			{
				// Keep the raw spatial samples for SR. Only compress bright outliers before bloom.
				dump_view(ctx, views[2], L"taa_in");
				if (!g_keep_taa)
				{
					g_dlss.blit(ctx, views[2], target, color.Width, color.Height, nullptr, g_highlight_limit, exposure_ready ? 1.0f : 0.0f);
					if (g_log) dump_view(ctx,target,L"sr_prepost");
				}
				g_sr_prepared = frame();
				g_dlss_frame = frame();
				// Against the game's output (the DLSS target), not the back buffer: a window smaller
				// than the game's resolution (streaming, windowed) would weaken the mip bias.
				g_render_ratio = static_cast<float>(color.Width) / (g_dlss.out_width > color.Width ? g_dlss.out_width : g_screen_width);
				g_ratio_frame = frame();
				result = !g_keep_taa;
				release(g_mask_resource);
				g_mask_resource = mask; // evaluated at the upscale pass
				mask = nullptr;
			}
			else if (g_dlss.ensure(ctx, color.Width, color.Height, g_model, exposure_ready) &&
				g_dlss.evaluate(ctx, g_dlss.color.resource, g_jitter, frame(), mask))
			{
				dump_view(ctx, views[2], L"taa_in");
				dump_image(ctx, g_dlss.output.resource, L"dlss_out");
				if (g_log != nullptr && views[0] != nullptr)
				{
					dump_image(ctx, mask != nullptr ? mask : nullptr, L"mask");
					fprintf(g_log, "MASK used=%d\n", mask != nullptr ? 1 : 0);
				}
				const float glow = g_bloom && exposure_ready ? 0.20f : 0.0f;
				ID3D11ShaderResourceView *display = g_dlss.display(ctx,g_sharpness,glow);
				// Resolved DLAA highlights cover more pixels than the sparse raw SR
				// samples. Roll them off earlier, without filtering their edges.
				if (g_log) dump_view(ctx,display,L"display_out");
				g_dlss.blit(ctx, display, target, color.Width, color.Height, nullptr, 0, exposure_ready ? 0.5f : 0.0f, true);
				dump_view(ctx,target,L"matched_out");
				g_status = "DLAA running";
				g_dlss_frame = frame();
				result = true;
			}
		}
	}
	for (auto *&view : views)
		release(view);
	release(target);
	release(mask);
	release(white_point);
	return result;
}

// Combine colour and depth on the known pre-HUD upscale. Other states keep
// the original draw, including its depth writes, before replacing colour.
bool replace_upscale(command_list *cmd)
{
	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native());
	ID3D11PixelShader *ps = nullptr;
	ctx->PSGetShader(&ps, nullptr, nullptr);
	const uint32_t upscale_hash = ps != nullptr ? hash_of(ps) : 0;
	const bool upscale = upscale_hash == kUpscaleShader || upscale_hash == kUpscaleShaderFinal;
	release(ps);
	if (!upscale)
		return false;
	g_upscale_seen = frame();
	if (g_sr_prepared != frame() || g_dlss.failed || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
		return false;

	ID3D11ShaderResourceView *source = nullptr;
	ctx->PSGetShaderResources(upscale_hash == kUpscaleShaderFinal ? 0 : 1, 1, &source);
	ID3D11RenderTargetView *target = nullptr;
	ctx->OMGetRenderTargets(1, &target, nullptr);
	D3D11_TEXTURE2D_DESC color{}, screen{};
	bool drawn = false;
	if (source != nullptr && target != nullptr && texture_desc(source, color) && texture_desc(target, screen) &&
		color.Width == g_dlss.width && color.Height == g_dlss.height)
	{
		dlss::UpscaleDepth depth;
		const bool combined = upscale_hash == kUpscaleShader && depth.capture(ctx);
		if (!combined)
		{
			ctx->Draw(3, 0);
			drawn = true;
		}
		ID3D11Resource *input = nullptr;
		source->GetResource(&input);
		const dlss::Guard state(ctx, g_dlss.clean);
		// Both upscale paths see colour after the game has applied exposure.
		// Supply identity exposure; do not apply the raw scene multiplier again
		// or let NGX independently normalize away the processed highlights.
		const bool exposure_ready = state && g_dlss.prepare_exposure(ctx,nullptr,1.0f,false);
		if (state && g_dlss.ensure(ctx, screen.Width, screen.Height, g_model, exposure_ready) &&
			g_dlss.evaluate(ctx, input, g_jitter, frame(), g_mask_resource))
		{
			dump_image(ctx, input, L"dlss_in");
			dump_image(ctx, g_dlss.output.resource, L"dlss_out");
			// The alternate upscale path includes the HUD and encoded colour.
			const float glow = g_bloom && exposure_ready && upscale_hash == kUpscaleShader ? 0.44f : 0.0f;
			ID3D11ShaderResourceView *display = g_dlss.display(ctx,g_sharpness,glow);
			// SR keeps the reconstructed image: never replace it with an upscaled
			// native-TAA reference, which would resolve bright edges a second time.
			if(g_log) {
				dump_view(ctx,display,L"display_out");
				const bool warped=g_distortion_frame==frame();
				fprintf(g_log,"SR_DISPLAY sharpness=%g warped=%d distortion=%g,%g,%g\n",g_sharpness,warped?1:0,g_distortion[0],g_distortion[1],g_distortion[2]);
			}
			g_dlss.blit(ctx, display, target, screen.Width, screen.Height,
				g_distortion_frame == frame() ? g_distortion : nullptr, 0, 0, false, combined ? &depth : nullptr);
			drawn = true;
			dump_view(ctx,target,L"matched_out");
			g_status = "DLSS Super Resolution running";
		}
		release(input);
	}
	release(g_mask_resource);
	release(source);
	release(target);
	return drawn;
}

#ifdef RE3_DEV
// Pass dump (F12): while the second frame of a capture records, the outputs of every
// pass wide enough to matter are saved as small images, one frame later than they are
// written, so that two render scales can be compared pass by pass.
bool g_dump_passes = false;
bool g_dump_key_down = false;
struct PendingDump { ID3D11Resource *resource; uint32_t event; uint32_t hash; char kind; UINT slot; };
std::vector<PendingDump> g_dump_pending;

float half_to_float(uint16_t h)
{
	const uint32_t sign = h >> 15, exponent = (h >> 10) & 31, mantissa = h & 1023;
	float value;
	if (exponent == 0) value = std::ldexp(static_cast<float>(mantissa), -24);
	else if (exponent == 31) value = mantissa ? 0.0f : 65504.0f;
	else value = std::ldexp(static_cast<float>(mantissa + 1024), static_cast<int>(exponent) - 25);
	return sign ? -value : value;
}

float small_float(uint32_t bits, int mantissa_bits)
{
	const uint32_t exponent = bits >> mantissa_bits, mantissa = bits & ((1u << mantissa_bits) - 1);
	if (exponent == 0) return std::ldexp(static_cast<float>(mantissa), -14 - mantissa_bits);
	if (exponent == 31) return 65000.0f;
	return std::ldexp(1.0f + static_cast<float>(mantissa) / static_cast<float>(1u << mantissa_bits), static_cast<int>(exponent) - 15);
}

UINT format_bytes(DXGI_FORMAT f)
{
	switch (f)
	{
	case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_SNORM: return 8;
	case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R11G11B10_FLOAT: case DXGI_FORMAT_R8G8B8A8_UNORM:
	case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_SNORM: case DXGI_FORMAT_R16G16_FLOAT:
	case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R32_TYPELESS: return 4;
	case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R8G8_UNORM: return 2;
	case DXGI_FORMAT_R8_UNORM: return 1;
	default: return 0;
	}
}

bool single_channel(DXGI_FORMAT f)
{
	return f == DXGI_FORMAT_R32_FLOAT || f == DXGI_FORMAT_R32_TYPELESS || f == DXGI_FORMAT_R16_FLOAT || f == DXGI_FORMAT_R8_UNORM;
}

// Display value 0..1 of one pixel. HDR colour is tone mapped with a fixed curve, the rest is shown as is.
void pixel_rgb(DXGI_FORMAT f, const uint8_t *row, UINT x, float rgb[3])
{
	const uint8_t *p = row + size_t(x) * format_bytes(f);
	float v[3] = {};
	bool hdr = false;
	switch (f)
	{
	case DXGI_FORMAT_R16G16B16A16_FLOAT: for (int i = 0; i < 3; ++i) v[i] = half_to_float(reinterpret_cast<const uint16_t *>(p)[i]); hdr = true; break;
	case DXGI_FORMAT_R16G16B16A16_UNORM: for (int i = 0; i < 3; ++i) v[i] = reinterpret_cast<const uint16_t *>(p)[i] / 65535.0f; break;
	case DXGI_FORMAT_R16G16B16A16_SNORM: for (int i = 0; i < 3; ++i) v[i] = std::fabs(reinterpret_cast<const int16_t *>(p)[i] / 32767.0f); break;
	case DXGI_FORMAT_R10G10B10A2_UNORM:
	{
		const uint32_t bits = *reinterpret_cast<const uint32_t *>(p);
		v[0] = (bits & 1023) / 1023.0f; v[1] = ((bits >> 10) & 1023) / 1023.0f; v[2] = ((bits >> 20) & 1023) / 1023.0f;
		break;
	}
	case DXGI_FORMAT_R11G11B10_FLOAT:
	{
		const uint32_t bits = *reinterpret_cast<const uint32_t *>(p);
		v[0] = small_float(bits & 2047, 6); v[1] = small_float((bits >> 11) & 2047, 6); v[2] = small_float(bits >> 22, 5);
		hdr = true;
		break;
	}
	case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: for (int i = 0; i < 3; ++i) v[i] = p[i] / 255.0f; break;
	case DXGI_FORMAT_R8G8B8A8_SNORM: for (int i = 0; i < 3; ++i) v[i] = std::fabs(static_cast<int8_t>(p[i]) / 127.0f); break;
	case DXGI_FORMAT_R16G16_FLOAT: for (int i = 0; i < 2; ++i) v[i] = std::fabs(half_to_float(reinterpret_cast<const uint16_t *>(p)[i])); break;
	case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R32_TYPELESS: v[0] = v[1] = v[2] = *reinterpret_cast<const float *>(p); break;
	case DXGI_FORMAT_R16_FLOAT: v[0] = v[1] = v[2] = half_to_float(*reinterpret_cast<const uint16_t *>(p)); break;
	case DXGI_FORMAT_R8G8_UNORM: v[0] = p[0] / 255.0f; v[1] = p[1] / 255.0f; break;
	case DXGI_FORMAT_R8_UNORM: v[0] = v[1] = v[2] = p[0] / 255.0f; break;
	default: break;
	}
	for (int i = 0; i < 3; ++i)
	{
		float c = std::isfinite(v[i]) ? v[i] : 0.0f;
		if (hdr) { c = (std::max)(c, 0.0f) * 2.0f; c = c / (1.0f + c); c = std::pow(c, 1.0f / 2.2f); }
		rgb[i] = std::clamp(c, 0.0f, 1.0f);
	}
}

void write_pass_image(ID3D11DeviceContext *ctx, const PendingDump &d)
{
	ID3D11Texture2D *texture = nullptr;
	if (FAILED(d.resource->QueryInterface(&texture)))
		return;
	D3D11_TEXTURE2D_DESC desc;
	texture->GetDesc(&desc);
	release(texture);
	if (desc.SampleDesc.Count > 1 || desc.Width < 400 || format_bytes(desc.Format) == 0)
		return;
	std::vector<uint8_t> bytes;
	UINT pitch = 0;
	if (!read_back(ctx, d.resource, bytes, pitch))
		return;
	const bool gray = single_channel(desc.Format);
	const UINT step = (desc.Width + 1279) / 1280, width = desc.Width / step, height = desc.Height / step;
	std::vector<uint8_t> out(size_t(width) * height * (gray ? 1 : 3));
	for (UINT y = 0; y < height; ++y)
		for (UINT x = 0; x < width; ++x)
		{
			float rgb[3];
			pixel_rgb(desc.Format, bytes.data() + size_t(y * step) * pitch, x * step, rgb);
			uint8_t *dst = out.data() + (size_t(y) * width + x) * (gray ? 1 : 3);
			for (int i = 0; i < (gray ? 1 : 3); ++i)
				dst[i] = static_cast<uint8_t>(rgb[i] * 255.0f + 0.5f);
		}
	wchar_t name[96];
	swprintf_s(name, L"\\pass_%04d_e%04u_%c_%08x_s%u_w%u.%s", g_index - 1, d.event, d.kind, d.hash, d.slot, desc.Width, gray ? L"pgm" : L"ppm");
	if (FILE *f = _wfopen((g_dir + name).c_str(), L"wb"))
	{
		fprintf(f, "%s\n%u %u\n255\n", gray ? "P5" : "P6", width, height);
		fwrite(out.data(), 1, out.size(), f);
		fclose(f);
	}
	fprintf(g_log, "PASSIMG event=%u kind=%c slot=%u hash=%08x size=%ux%u fmt=%d\n", d.event, d.kind, d.slot, d.hash,
		desc.Width, desc.Height, static_cast<int>(desc.Format));
}

void flush_pass_dumps(ID3D11DeviceContext *ctx)
{
	for (PendingDump &d : g_dump_pending)
	{
		if (g_dump_passes && g_frames_left == 2 && ctx != nullptr && ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE)
			write_pass_image(ctx, d);
		d.resource->Release();
	}
	g_dump_pending.clear();
}

void queue_pass_output(ID3D11View *view, uint32_t hash, char kind, UINT slot)
{
	if (!g_dump_passes || g_frames_left != 2 || view == nullptr || g_dump_pending.size() > 6)
		return;
	ID3D11Resource *resource = nullptr;
	view->GetResource(&resource);
	if (resource != nullptr)
		g_dump_pending.push_back({ resource, g_event, hash, kind, slot });
}
#else
inline void flush_pass_dumps(ID3D11DeviceContext *) {}
inline void queue_pass_output(ID3D11View *, uint32_t, char, UINT) {}
#endif

void record_graphics(command_list *cmd, uint32_t vertices, uint32_t instances)
{
	const std::lock_guard lock(g_mutex);
	if (g_log == nullptr)
		return;
	++g_event;

	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native());
	flush_pass_dumps(ctx);
	const bool fullscreen = vertices <= 6 && instances <= 1;

	ID3D11RenderTargetView *rtvs[8] = {};
	ID3D11DepthStencilView *dsv = nullptr;
	ctx->OMGetRenderTargets(8, rtvs, &dsv);
	{
		ID3D11PixelShader *shader = nullptr;
		ctx->PSGetShader(&shader, nullptr, nullptr);
		for (UINT i = 0; i < 2; ++i)
			queue_pass_output(rtvs[i], hash_of(shader), 'g', i);
		if (shader != nullptr)
			shader->Release();
	}
	ID3D11VertexShader *vs = nullptr;
	ID3D11PixelShader *ps = nullptr;
	ctx->VSGetShader(&vs, nullptr, nullptr);
	ctx->PSGetShader(&ps, nullptr, nullptr);

	// One geometry draw per render target set, and per pixel shader for G-buffer passes.
	uint64_t key = reinterpret_cast<uint64_t>(dsv);
	for (ID3D11RenderTargetView *rtv : rtvs)
		key = key * 1099511628211ull ^ reinterpret_cast<uint64_t>(rtv);
	if (rtvs[3] != nullptr)
		key = key * 1099511628211ull ^ hash_of(ps);

	{
		DrawCount &count = g_draw_counts[{ hash_of(vs), hash_of(ps) }];
		++count.draws;
		count.instances += instances;
		count.vertices += vertices;
		if (count.width == 0)
		{
			D3D11_VIEWPORT first = {};
			UINT first_count = 1;
			ctx->RSGetViewports(&first_count, &first);
			count.width = static_cast<unsigned>(first.Width);
		}
	}
	if (fullscreen || g_seen_geometry.insert(key).second)
	{
		D3D11_VIEWPORT vp = {};
		UINT vp_count = 1;
		ctx->RSGetViewports(&vp_count, &vp);

		fprintf(g_log, "[%u] %s ctx=%p type=%d vertices=%u instances=%u vs=%08x ps=%08x viewport=%g,%g %gx%g\n",
			g_event, fullscreen ? "FULLSCREEN" : "GEOMETRY", ctx, static_cast<int>(ctx->GetType()), vertices, instances,
			hash_of(vs), hash_of(ps), vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height);

		for (UINT i = 0; i < 8; ++i)
			if (rtvs[i] != nullptr)
				log_view("rt", i, rtvs[i]);
		if (dsv != nullptr)
			log_view("depth", 0, dsv);

		ID3D11ShaderResourceView *srvs[128] = {};
		ctx->PSGetShaderResources(0, 128, srvs);
		for (UINT i = 0; i < 128; ++i)
		{
			if (srvs[i] == nullptr)
				continue;
			log_view("t", i, srvs[i]);
			D3D11_SHADER_RESOURCE_VIEW_DESC view{};
			srvs[i]->GetDesc(&view);
			fprintf(g_log, "    srv%u dimension=%u selective_material=%u\n", i,
				static_cast<unsigned>(view.ViewDimension), mip::Cache::material_view(srvs[i]) ? 1u : 0u);
			srvs[i]->Release();
		}
		ID3D11SamplerState *samplers[16]{};
		ctx->PSGetSamplers(0, 16, samplers);
		for (UINT i = 0; i < 16; ++i) if (samplers[i]) {
			D3D11_SAMPLER_DESC desc{};
			samplers[i]->GetDesc(&desc);
			fprintf(g_log, "    s%u filter=0x%x address=%u,%u,%u aniso=%u bias=%g minlod=%g maxlod=%g\n",
				i, static_cast<unsigned>(desc.Filter), static_cast<unsigned>(desc.AddressU),
				static_cast<unsigned>(desc.AddressV), static_cast<unsigned>(desc.AddressW), desc.MaxAnisotropy,
				desc.MipLODBias, desc.MinLOD, desc.MaxLOD);
			samplers[i]->Release();
		}

		queue_constant_buffers(ctx, 'v');
		if (fullscreen)
			queue_constant_buffers(ctx, 'p');
	}

	if (vs != nullptr) vs->Release();
	if (ps != nullptr) ps->Release();
	for (ID3D11RenderTargetView *rtv : rtvs)
		if (rtv != nullptr)
			rtv->Release();
	if (dsv != nullptr)
		dsv->Release();
}

bool draw(command_list *cmd, uint32_t vertices, uint32_t instances, uint32_t, uint32_t)
{
	if (cmd->get_device()->get_api() == device_api::d3d12)
	{
		if (core12::g_capture > 0)
			core12::record(cmd, vertices, instances);
		return core12::on_draw(cmd);
	}
	snapshot_before_particles(cmd);
	record_graphics(cmd, vertices, instances);
	if (vertices != 3 || instances != 1)
		return false;
	const std::lock_guard lock(g_mutex);
	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native());
	restore_control(ctx);
	if (skip_bloom(cmd) || replace_taa(cmd) || replace_upscale(cmd))
		return true;
	if (g_sr_prepared == frame() && !g_dlss.failed)
	{
		if (skip_sharpening(ctx))
			return true;
		on_tonemap(ctx);
	}
	return false;
}

bool draw_indexed(command_list *cmd, uint32_t indices, uint32_t instances, uint32_t, int32_t, uint32_t)
{
	if (cmd->get_device()->get_api() == device_api::d3d12)
	{
		if (core12::g_capture > 0)
			core12::record(cmd, indices, instances);
		return false;
	}
	snapshot_before_particles(cmd);
	record_graphics(cmd, indices, instances);
	return false;
}

void record_compute(command_list *cmd, uint32_t x, uint32_t y, uint32_t z, const char *kind)
{
	const std::lock_guard lock(g_mutex);
	if (g_log == nullptr)
		return;
	++g_event;

	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native());
	flush_pass_dumps(ctx);
	ID3D11ComputeShader *cs = nullptr;
	ctx->CSGetShader(&cs, nullptr, nullptr);
	const uint32_t cs_hash = hash_of(cs);
	fprintf(g_log, "[%u] %s ctx=%p groups=%ux%ux%u cs=%08x\n", g_event, kind, ctx, x, y, z, cs_hash);
	if (cs != nullptr)
		cs->Release();

	ID3D11ShaderResourceView *srvs[32] = {};
	ctx->CSGetShaderResources(0, 32, srvs);
	for (UINT i = 0; i < 32; ++i)
		if (srvs[i] != nullptr)
		{
			log_view("t", i, srvs[i]);
			srvs[i]->Release();
		}

	ID3D11UnorderedAccessView *uavs[8] = {};
	ctx->CSGetUnorderedAccessViews(0, 8, uavs);
	for (UINT i = 0; i < 8; ++i)
		if (uavs[i] != nullptr)
		{
			log_view("u", i, uavs[i]);
			if (i < 2)
				queue_pass_output(uavs[i], cs_hash, 'c', i);
			uavs[i]->Release();
		}

	queue_constant_buffers(ctx, 'c');
}

bool dispatch(command_list *cmd, uint32_t x, uint32_t y, uint32_t z)
{
	if (cmd->get_device()->get_api() == device_api::d3d12)
	{
		if (core12::g_capture > 0)
			core12::record_dispatch(cmd, x, y, z);
		return false;
	}
	record_compute(cmd, x, y, z, "DISPATCH");
	return false;
}

bool indirect(command_list *cmd, indirect_command type, resource, uint64_t, uint32_t, uint32_t)
{
	if (type == indirect_command::dispatch)
		record_compute(cmd, 0, 0, 0, "DISPATCH_INDIRECT");
	else
		record_graphics(cmd, 0xffff, 1);
	return false;
}

bool clear_depth(command_list *, resource_view, const float *depth, const uint8_t *, uint32_t, const rect *)
{
	const std::lock_guard lock(g_mutex);
	if (g_log != nullptr && depth != nullptr)
		fprintf(g_log, "[%u] CLEAR_DEPTH %g\n", g_event, *depth);
	return false;
}

// Reads the queued constant buffers back and closes the capture. Holds g_mutex.
void finish(ID3D11Device *dev)
{
	ID3D11DeviceContext *immediate = nullptr;
	if (dev != nullptr)
		dev->GetImmediateContext(&immediate);
	for (const Pending &pending : g_pending)
	{
		D3D11_MAPPED_SUBRESOURCE mapped;
		if (immediate != nullptr && SUCCEEDED(immediate->Map(pending.staging, 0, D3D11_MAP_READ, 0, &mapped)))
		{
			const float *values = static_cast<const float *>(mapped.pData);
			fprintf(g_log, "CB event=%u stage=%c slot=%u\n", pending.event, pending.stage, pending.slot);
			for (UINT i = 0; i + 4 <= pending.size / 4; i += 4)
				fprintf(g_log, "  c%u %.9g %.9g %.9g %.9g\n", i / 4, values[i], values[i + 1], values[i + 2], values[i + 3]);
			immediate->Unmap(pending.staging, 0);
		}
		pending.staging->Release();
	}
	g_pending.clear();
	if (immediate != nullptr)
		immediate->Release();
#ifdef RE3_DEV
	flush_pass_dumps(nullptr); // releases what is still queued
	g_dump_passes = false;
#endif
	if (g_log != nullptr)
		fclose(g_log);
	g_log = nullptr;
	g_frames_left = 0;
}

#ifdef RE3_DEV
// re3dlaa_perf.txt starts it: each render scale, then mip off / trilinear / selective in turns.
// Frames count only while the game has focus. Results go to re3dlaa_perf.log.
void perf_test()
{
	static constexpr int kScales[] = { 2, 4 }, kRounds = 4, kModes = 3, kFrames = 600;
	static int segment = -1, waited = 0, saved_scale = 0, saved_target = 0;
	static bool saved_enabled = true;
	static std::vector<double> times;
	static LARGE_INTEGER last{}, rate{};
	const std::wstring trigger = std::wstring(g_host.dir) + L"\\re3dlaa_perf.txt";
	const auto report = [](const char *format, auto... values) {
		if (FILE *f = _wfopen((std::wstring(g_host.dir) + L"\\re3dlaa_perf.log").c_str(), L"a")) {
			fprintf(f, format, values...); fputc('\n', f); fclose(f);
		}
	};
	if (segment < 0) {
		if (GetFileAttributesW(trigger.c_str()) == INVALID_FILE_ATTRIBUTES) return;
		_wremove(trigger.c_str());
		saved_scale = g_scale; saved_target = g_mip_target; saved_enabled = g_mip_enabled;
		segment = 0; waited = 0; times.clear();
		QueryPerformanceFrequency(&rate);
		report("start");
	}
	const int per_scale = kRounds * kModes;
	const int scale = segment / per_scale, step = segment % per_scale;
	// Turn the order round every other round so a slow drift does not favour one mode.
	const int round = step / kModes, mode = round % 2 ? kModes - 1 - step % kModes : step % kModes;
	g_scale = kScales[scale];
	g_mip_enabled = mode != 0;
	g_mip_target = mode == 2 ? 3 : 2;

	DWORD owner = 0;
	GetWindowThreadProcessId(GetForegroundWindow(), &owner);
	LARGE_INTEGER now; QueryPerformanceCounter(&now);
	const double ms = (now.QuadPart - last.QuadPart) * 1000.0 / rate.QuadPart;
	last = now;
	if (owner != GetCurrentProcessId()) { waited = 0; times.clear(); return; }

	// A new scale needs longer: DLSS is created again.
	const int settle = step == 0 ? 600 : 150;
	if (++waited <= settle) { g_hook_ticks = 0; g_hook_calls = 0; return; }
	times.push_back(ms);
	if (times.size() < kFrames) return;

	double total = 0;
	for (double value : times) total += value;
	std::sort(times.begin(), times.end());
	report("scale=%d ratio=%.3f round=%d mode=%s mean=%.3f median=%.3f p99=%.3f hook_ms=%.4f hook_calls=%.0f",
		kScales[scale], g_render_ratio, round, mode == 0 ? "off" : mode == 1 ? "trilinear" : "selective",
		total / kFrames, times[kFrames / 2], times[kFrames * 99 / 100],
		g_hook_ticks.load() * 1000.0 / rate.QuadPart / kFrames, double(g_hook_calls.load()) / kFrames);
	times.clear(); waited = 0;
	if (++segment == per_scale * int(std::size(kScales))) {
		segment = -1;
		g_scale = saved_scale; g_mip_target = saved_target; g_mip_enabled = saved_enabled;
		report("done");
	}
}
#endif

void present(effect_runtime *runtime)
{
	if (runtime->get_device()->get_api() == device_api::d3d12)
	{
		g_d3d12 = true;
		core12::present(runtime);
		// The render scale goes to the REFramework script, as in DirectX 11.
		// No TAA draw (cutscene, menu): DLSS cannot run, so ask for native size.
		const uint64_t idle = core12::g_last_taa == ~0ull ? g_scale_frames : frame() - core12::g_last_taa;
		const bool cutscene = g_cutscene_native && g_host.settings->enabled && idle > 20;
		const bool changed = cutscene != g_cutscene;
		g_cutscene = cutscene;
		if (++g_scale_frames % 30 == 0 || changed)
			exchange_scale();
		return;
	}
	#ifdef RE3_DEV
	const bool down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
	const bool dump_down = (GetAsyncKeyState(VK_F12) & 0x8000) != 0;
	// re3dlaa_dump.txt in the game folder starts the same pass dump as F12.
	const std::wstring dump_file = std::wstring(g_host.dir) + L"\\re3dlaa_dump.txt";
	const bool dump_requested = GetFileAttributesW(dump_file.c_str()) != INVALID_FILE_ATTRIBUTES && g_log == nullptr;
	if (dump_requested) _wremove(dump_file.c_str());
	const bool dump_pressed = (g_host.settings->hotkeys && dump_down && !g_dump_key_down) || dump_requested;
	g_dump_key_down = dump_down;
#else
	const bool down = false; // capture is a development tool
	const bool dump_pressed = false;
#endif
	bool seq_trigger = false;
#ifdef RE3_DEV
	// F10: Performance dump, then DLAA dump, then the previous scale again. The player stands still.
	{
		static bool f10_down = false;
		const bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
		const bool f10_pressed = g_host.settings->hotkeys && f10 && !f10_down;
		f10_down = f10;
		static int step = 0, saved_scale = 0;
		static unsigned started = 0;
		const bool idle = g_log == nullptr;
		if (step == 0 && f10_pressed && idle)
		{
			saved_scale = g_scale; g_scale = 4; step = 1; started = g_scale_frames;
		}
		else if ((step == 1 || step == 3) && g_scale_frames - started > 240 && idle)
		{
			seq_trigger = true; ++step;
		}
		else if (step == 2 && idle && g_scale_frames - started > 250)
		{
			g_scale = 1; step = 3; started = g_scale_frames;
		}
		else if (step == 4 && idle && g_scale_frames - started > 250)
		{
			g_scale = saved_scale; step = 0;
		}
		if (seq_trigger)
			started = g_scale_frames;
	}
#endif
	bool file_trigger = false;
#ifdef RE3_DEV
	{
		const std::wstring capture_file = std::wstring(g_host.dir) + L"\\re3dlaa_capture.txt";
		if (GetFileAttributesW(capture_file.c_str()) != INVALID_FILE_ATTRIBUTES && g_log == nullptr)
		{
			_wremove(capture_file.c_str());
			file_trigger = true;
		}
	}
#endif
	const bool pressed = (g_host.settings->hotkeys && down && !g_key_down) || dump_pressed || seq_trigger || file_trigger;
	g_key_down = down;

	const bool toggle = ((GetAsyncKeyState(VK_F8) | GetAsyncKeyState(VK_F9)) & 0x8000) != 0;
	if (g_host.settings->hotkeys && toggle && !g_toggle_down)
		g_host.settings->enabled = !g_host.settings->enabled;
	g_toggle_down = toggle;

	const std::lock_guard lock(g_mutex);
	g_screen_width = runtime->get_device()->get_resource_desc(runtime->get_current_back_buffer()).texture.width;
#ifdef RE3_DEV
	// Automated tests: a file named shot.txt in the game folder holds a name; the back buffer is saved as shots\name.bin.
	{
		const std::wstring mip_test = std::wstring(g_host.dir) + L"\\re3dlaa_test_mip.txt";
		if (FILE *f = _wfopen(mip_test.c_str(), L"r")) {
			int enabled = -1; unsigned mask = 0;
			if (g_host.settings->hotkeys && fscanf_s(f, "%d %x", &enabled, &mask) == 2 &&
				(enabled == 0 || enabled == 1) && mask <= 0xffff) {
				g_mip_enabled = enabled != 0; g_mip_test_samplers = mask;
				log("mip test enabled=%d sampler_mask=%04x", enabled, mask);
			}
			fclose(f); _wremove(mip_test.c_str());
		}
		const std::wstring scale_file = std::wstring(g_host.dir) + L"\\re3dlaa_setscale.txt";
		const std::wstring test_enabled_file = std::wstring(g_host.dir) + L"\\re3dlaa_test_enabled.txt";
		if(FILE *f=_wfopen(test_enabled_file.c_str(),L"r")) {
			int value=-1;
			if(fscanf_s(f,"%d",&value)==1&&(value==0||value==1))g_host.settings->enabled=value!=0;
			fclose(f);_wremove(test_enabled_file.c_str());
		}
		// re3dlaa_mip_target.txt holds 0..3: switches the mip bias target for A/B shots (not saved).
		const std::wstring mip_target_file = std::wstring(g_host.dir) + L"\\re3dlaa_mip_target.txt";
		if (FILE *f = _wfopen(mip_target_file.c_str(), L"r")) {
			int value = -1;
			if (fscanf_s(f, "%d", &value) == 1 && value >= 0 && value <= 3) {
				g_mip_target = value;
				log("mip target test=%d", value);
			}
			fclose(f); _wremove(mip_target_file.c_str());
		}
		// re3dlaa_mip_offset.txt holds the extra mip bias for A/B shots (not saved).
		const std::wstring offset_file = std::wstring(g_host.dir) + L"\\re3dlaa_mip_offset.txt";
		if (FILE *f = _wfopen(offset_file.c_str(), L"r")) {
			float value = 0.0f;
			if (fscanf_s(f, "%f", &value) == 1 && value >= -3.0f && value <= 1.0f) {
				g_mip_offset = value;
				log("mip offset test=%.2f", value);
			}
			fclose(f); _wremove(offset_file.c_str());
		}
		// re3dlaa_hide_shader.txt holds hex pixel-shader hashes to draw without a pixel
		// shader (empty clears), to see which surfaces a shader draws.
		const std::wstring hide_file = std::wstring(g_host.dir) + L"\\re3dlaa_hide_shader.txt";
		if (FILE *f = _wfopen(hide_file.c_str(), L"r")) {
			std::unordered_set<uint32_t> hide;
			unsigned value = 0;
			while (fscanf_s(f, "%x", &value) == 1) hide.insert(value);
			{ const std::lock_guard lock(g_mip_edits.mutex); g_mip_edits.hide = std::move(hide); }
			log("hide shaders=%zu", g_mip_edits.hide.size());
			fclose(f); _wremove(hide_file.c_str());
		}
		// re3dlaa_gate.txt holds "<scale> <offset> [debug] [component]" for the normal-bias orientation gate; shaders are re-edited.
		const std::wstring gate_file = std::wstring(g_host.dir) + L"\\re3dlaa_gate.txt";
		if (FILE *f = _wfopen(gate_file.c_str(), L"r")) {
			float scale = 0.0f, offset = 0.0f;
			int debug = 0, component = -1;
			if (fscanf_s(f, "%f %f %d %d", &scale, &offset, &debug, &component) >= 2) {
				mip::gate_scale = scale, mip::gate_offset = offset, mip::gate_debug = debug != 0, mip::gate_component = component;
				g_mip_edits.clear();
				log("gate test scale=%.2f offset=%.2f", scale, offset);
			}
			fclose(f); _wremove(gate_file.c_str());
		}
		// re3dlaa_particle.txt holds 0/1: switches the particle mask for A/B shots (not saved).
		const std::wstring particle_file = std::wstring(g_host.dir) + L"\\re3dlaa_particle.txt";
		if (FILE *f = _wfopen(particle_file.c_str(), L"r")) {
			int value = -1;
			if (fscanf_s(f, "%d", &value) == 1 && (value == 0 || value == 1)) {
				g_particle_mask = value != 0;
				log("particle mask test=%d", value);
			}
			fclose(f); _wremove(particle_file.c_str());
		}
		if (FILE *f = _wfopen(scale_file.c_str(), L"r"))
		{
			int value = -1;
			if (fscanf_s(f, "%d", &value) == 1 && value >= 0 && value <= 5)
				g_scale = value;
			fclose(f);
			_wremove(scale_file.c_str());
		}
		const std::wstring trigger = std::wstring(g_host.dir) + L"\\re3dlaa_shot.txt";
		char name[96] = {};
		if (FILE *f = _wfopen(trigger.c_str(), L"r"))
		{
			if (fscanf_s(f, "%95s", name, 96) != 1)
				name[0] = 0;
			fclose(f);
			_wremove(trigger.c_str());
		}
		if (name[0] != 0)
		{
			ID3D11DeviceContext *immediate = nullptr;
			reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native())->GetImmediateContext(&immediate);
			std::vector<uint8_t> bytes;
			UINT pitch = 0;
			ID3D11Resource *back = reinterpret_cast<ID3D11Resource *>(runtime->get_current_back_buffer().handle);
			ID3D11Texture2D *texture = nullptr;
			if (immediate != nullptr && SUCCEEDED(back->QueryInterface(&texture)) && read_back(immediate, back, bytes, pitch))
			{
				D3D11_TEXTURE2D_DESC desc;
				texture->GetDesc(&desc);
				const std::wstring folder = std::wstring(g_host.dir) + L"\\shots";
				CreateDirectoryW(folder.c_str(), nullptr);
				const std::wstring file = folder + L"\\" + std::wstring(name, name + strlen(name)) + L".bin";
				if (FILE *f = _wfopen(file.c_str(), L"wb"))
				{
					const uint32_t header[4] = { desc.Width, desc.Height, static_cast<uint32_t>(desc.Format), pitch };
					fwrite(header, sizeof(header), 1, f);
					fwrite(bytes.data(), 1, bytes.size(), f);
					fclose(f);
				}
			}
			release(texture);
			release(immediate);
		}
	}
#endif
#ifdef RE3_DEV
	perf_test();
#endif
	// Bias only while Super Resolution runs; DLAA keeps the game's samplers.
	const bool upscaling = g_host.settings->enabled && g_mip_enabled && g_render_ratio < 1.0f &&
		g_ratio_frame.load() != 0 && frame() - g_ratio_frame.load() < 30;
	g_mip.set(upscaling ? std::log2(g_render_ratio) + g_mip_offset : 0.0f, g_mip_target);
#ifdef RE3_DEV
	if (g_scale_frames % 300 == 299)
	{
		const std::lock_guard samplers_lock(g_mip.mutex);
		std::string values;
		for (auto &entry : g_mip.seen)
		{
			if (entry.second) values += " " + std::to_string(entry.first) + "x" + std::to_string(entry.second);
			entry.second = 0;
		}
		log("mip: applied %.2f, swaps=%llu, game bias on material samplers:%s", g_mip.bias,
			static_cast<unsigned long long>(g_mip.swaps),
			values.empty() ? " none seen" : values.c_str());
		std::string kinds;
		for (auto &entry : g_mip.kinds)
		{
			if (!entry.second) continue;
			char text[64];
			snprintf(text, sizeof(text), " [filter=0x%x address=%u aniso=%u]x%u", entry.first >> 16, (entry.first >> 8) & 255, entry.first & 255, entry.second);
			kinds += text;
			entry.second = 0;
		}
		log("samplers:%s", kinds.c_str());
	}
#endif
	// Cutscenes have no TAA draw, so neither DLAA nor Super Resolution can run there: render at native
	// size instead of letting the game stretch a low resolution frame.
	const uint64_t no_taa_frames = g_last_taa == ~0ull ? g_scale_frames : frame() - g_last_taa;
	const bool cutscene = g_cutscene_native && g_host.settings->enabled && no_taa_frames > 20;
	const bool changed = cutscene != g_cutscene;
	g_cutscene = cutscene;
	if (++g_scale_frames % 30 == 0 || changed)
		exchange_scale();
#ifdef RE3_DEV
	if (g_scale_frames % 300 == 0)
	{
		log("jitter: extra=%d largest at DLSS %.3f %.3f px (game alone stays within 0.25)", g_extra_jitter, g_jitter_max[0], g_jitter_max[1]);
		g_jitter_max[0] = g_jitter_max[1] = 0;
		log("history: evaluations=%u resets=%u", g_dlss.evaluations, g_dlss.resets);
		log("status: %s%s (screen %u, last TAA %lld frames ago)", g_status, g_cutscene ? " [no TAA pass: native 100%]" : "", g_screen_width,
			static_cast<long long>(frame() - g_last_taa));
		g_dlss.evaluations = g_dlss.resets = 0;
	}
	if (g_extra_jitter && g_scale_frames % 300 == 0)
		log("jitter: uploads=%llu camera=%llu changed=%llu bad_values=%llu camera_buffer=%llx dlss_age=%lld",
			g_uploads.load(), g_camera_uploads.load(), g_patched.load(), g_rejected_values.load(), g_camera_buffer.load(),
			static_cast<long long>(frame() - g_dlss_frame.load()));
#endif
	if (g_log != nullptr)
	{
#ifdef RE3_DEV
		{
			ID3D11DeviceContext *immediate = nullptr;
			reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native())->GetImmediateContext(&immediate);
			flush_pass_dumps(immediate);
			immediate->Release();
		}
#endif
		if (--g_frames_left > 0)
		{
			for (const auto &entry : g_draw_counts)
				fprintf(g_log, "DRAWS vs=%08x ps=%08x draws=%u instances=%llu vertices=%llu width=%u\n", entry.first.first,
					entry.first.second, entry.second.draws, entry.second.instances, entry.second.vertices, entry.second.width);
			g_draw_counts.clear();
			fprintf(g_log, "=== PRESENT ===\n");
			g_seen_geometry.clear();
			return;
		}
		finish(reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native()));
		++g_completed;
		reshade::log::message(reshade::log::level::info, "re3dlaa: capture written");
	}
	else if (pressed)
	{
		CreateDirectoryW(g_dir.c_str(), nullptr);
		dump_shaders();
		wchar_t name[32];
		std::wstring path;
		do
		{
			swprintf_s(name, L"\\capture_%04d.txt", g_index++);
			path = g_dir + name;
		} while (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES);
		g_log = _wfopen(path.c_str(), L"w");
		if (g_log != nullptr)
		{
			const resource back = runtime->get_current_back_buffer();
			const resource_desc desc = runtime->get_device()->get_resource_desc(back);
			fprintf(g_log, "BACKBUFFER res=%p %ux%u\n", reinterpret_cast<void *>(back.handle), desc.texture.width, desc.texture.height);
#ifdef RE3_DEV
			fprintf(g_log, "SETTINGS mip_enabled=%u mip_target=%d mip_offset=%g mip_test_mask=%04x scale=%d model=%u sharpness=%g\n",
				g_mip_enabled ? 1u : 0u, g_mip_target, g_mip_offset, g_mip_test_samplers.load(), g_scale, g_model, g_sharpness);
#endif
		}
		g_frames_left = 3;
#ifdef RE3_DEV
		g_dump_passes = dump_pressed || seq_trigger;
#endif
		g_event = 0;
		g_seen_geometry.clear();
		g_draw_counts.clear();
	}
}

void destroy_device(device *owner)
{
	if (owner->get_api() == device_api::d3d12)
		return core12::destroy_device(owner);
	const std::lock_guard lock(g_mutex);
	if (g_log != nullptr)
		finish(nullptr);
	if (reinterpret_cast<ID3D11Device *>(owner->get_native()) == g_dlss.device)
		g_dlss.stop(), g_mip_edits.clear(), g_mip.clear(), release(g_control_original), release(g_control), release(g_mask_resource), release(g_snapshot_srv), release(g_snapshot);
}

void overlay(effect_runtime *runtime)
{
	if (runtime->get_device()->get_api() == device_api::d3d12)
		return core12::overlay();
	const std::lock_guard lock(g_mutex);
	if (ImGui::Checkbox("DLSS (F8 or F9)", &g_host.settings->enabled))
		WritePrivateProfileStringW(L"DLAA", L"Enabled", g_host.settings->enabled ? L"1" : L"0", g_ini.c_str());
	if (ImGui::Combo("Render scale", &g_scale, "Game setting\0DLAA 100%\0Quality 67%\0Balanced 58%\0Performance 50%\0Ultra Performance 33%\0"))
		WritePrivateProfileStringW(L"DLAA", L"Scale", std::to_wstring(g_scale).c_str(), g_ini.c_str());
	if (g_scale != 0 && !g_script_alive)
		ImGui::TextUnformatted("The REFramework script is not answering: Reset scripts in REFramework.");
	int model = 0;
	for (int i = 0; i < 7; ++i)
		if (kModels[i] == g_model)
			model = i;
	if (ImGui::Combo("DLSS model", &model, "Default\0E (deprecated)\0F (deprecated)\0J\0K\0L\0M\0"))
	{
		g_model = kModels[model];
		WritePrivateProfileStringW(L"DLAA", L"Model", std::to_wstring(g_model).c_str(), g_ini.c_str());
	}
	ImGui::SliderFloat("Sharpness", &g_sharpness, 0.0f, 1.0f, "%.2f");
	if (ImGui::IsItemDeactivatedAfterEdit())
		WritePrivateProfileStringW(L"DLAA", L"Sharpness", std::to_wstring(g_sharpness).c_str(), g_ini.c_str());
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Sharpens texture detail: 0 = off, 1 = strong.\nBright lights are protected to preserve their colour and glow.");
	ImGui::SliderFloat("Highlight limit (0 = off)", &g_highlight_limit, 0.0f, 1000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
	if (ImGui::IsItemDeactivatedAfterEdit())
		WritePrivateProfileStringW(L"DLAA", L"HighlightLimit", std::to_wstring(g_highlight_limit).c_str(), g_ini.c_str());
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Adds a manual ceiling for bright glints. Low values can dim lights.\n0 disables this ceiling. Automatic highlight correction stays active.");
	if (ImGui::Checkbox("Extra jitter", &g_extra_jitter))
		WritePrivateProfileStringW(L"DLAA", L"ExtraJitter", g_extra_jitter ? L"1" : L"0", g_ini.c_str());
	if (g_extra_jitter)
	{
		ImGui::SliderFloat("Extra jitter strength", &g_extra_strength, 0.0f, 1.0f, "%.2f");
		if (ImGui::IsItemDeactivatedAfterEdit())
			WritePrivateProfileStringW(L"DLAA", L"ExtraJitterStrength", std::to_wstring(g_extra_strength).c_str(), g_ini.c_str());
		ImGui::Text("Camera uploads changed: %llu", static_cast<unsigned long long>(g_patched.load()));
	}
	if (ImGui::Checkbox("Texture mip bias (upscaling)", &g_mip_enabled))
		WritePrivateProfileStringW(L"DLAA", L"MipBias", g_mip_enabled ? L"1" : L"0", g_ini.c_str());
	if (g_mip_enabled)
	{
		ImGui::SliderFloat("Extra mip bias", &g_mip_offset, -1.5f, 0.5f, "%.2f");
		if (ImGui::IsItemDeactivatedAfterEdit())
			WritePrivateProfileStringW(L"DLAA", L"MipBiasOffset", std::to_wstring(g_mip_offset).c_str(), g_ini.c_str());
		if (ImGui::Combo("Mip bias applies to", &g_mip_target, "All material samplers\0Anisotropic only\0Repeating trilinear only\0Selective material textures\0"))
			WritePrivateProfileStringW(L"DLAA", L"MipBiasTarget", std::to_wstring(g_mip_target).c_str(), g_ini.c_str());
		ImGui::Text("Applied now: %.2f", g_mip.bias);
	}
	if (ImGui::Checkbox("Apply lens distortion after DLSS", &g_fix_distortion))
		WritePrivateProfileStringW(L"DLAA", L"FixDistortion", g_fix_distortion ? L"1" : L"0", g_ini.c_str());
	if (g_distortion_frame != ~0ull && frame() - g_distortion_frame < 30)
		ImGui::Text("Lens distortion moved: %.3f", g_distortion[0]);
	if (ImGui::Checkbox("Native resolution in cutscenes", &g_cutscene_native))
		WritePrivateProfileStringW(L"DLAA", L"CutsceneNative", g_cutscene_native ? L"1" : L"0", g_ini.c_str());
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Cutscenes have no TAA pass, so DLSS cannot run there. Needs REFramework. While one plays,\nImage Quality goes to 100% and returns to your Render scale when gameplay resumes.");
	if (ImGui::Checkbox("Full-resolution SSAO while upscaling", &g_full_res_ao))
		WritePrivateProfileStringW(L"DLAA", L"FullResAO", g_full_res_ao ? L"1" : L"0", g_ini.c_str());
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("The game's SSAO runs at half the render resolution, so below 100%% Image Quality\ndistant ambient occlusion fades. This runs it at the full render resolution instead.\nNeeds REFramework and Ambient Occlusion set to SSAO (not HBAO+).");
	if (ImGui::Checkbox("Keep reflections at low render scale", &g_keep_ssr))
		WritePrivateProfileStringW(L"DLAA", L"KeepSSR", g_keep_ssr ? L"1" : L"0", g_ini.c_str());
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("The game turns screen-space reflections off when it renders fewer than 512 lines.\nWhile upscaling, Image Quality is raised just enough to keep 512 lines\n(Ultra Performance at 1440p and below). Needs REFramework.");
	if (ImGui::Checkbox("Bloom", &g_bloom))
		WritePrivateProfileStringW(L"DLAA", L"Bloom", g_bloom ? L"1" : L"0", g_ini.c_str());
	if (ImGui::Checkbox("Skip game sharpening while upscaling", &g_skip_sharpening))
		WritePrivateProfileStringW(L"DLAA", L"SkipSharpening", g_skip_sharpening ? L"1" : L"0", g_ini.c_str());
	if (g_sharpen_skipped_frame != ~0ull && frame() - g_sharpen_skipped_frame < 30)
		ImGui::TextUnformatted("Game sharpening skipped.");
	const bool seen = g_last_taa != ~0ull && frame() - g_last_taa < 60;
	ImGui::Text("Status: %s", seen ? g_status : "waiting for the game's TAA pass (set Anti-Aliasing to TAA)");
	if (g_dlss.failed)
	{
		ImGui::Text("NGX error 0x%08x", g_dlss.last_error);
		if (ImGui::Button("Retry"))
			g_dlss.stop();
	}
	if (seen && g_dlss.last_eval != ~0ull)
		ImGui::Text("%ux%u -> %ux%u, jitter %+.3f %+.3f px", g_dlss.width, g_dlss.height, g_dlss.out_width, g_dlss.out_height, g_jitter[0], g_jitter[1]);
#ifdef RE3_DEV
	ImGui::Separator();
	ImGui::TextUnformatted("Development checks (not saved)");
	ImGui::Checkbox("Flip jitter sign", &g_flip_jitter);
	ImGui::Checkbox("Keep game TAA before SR", &g_keep_taa);
	ImGui::Checkbox("Remove jitter from motion", &g_remove_jitter);
	ImGui::Text("F11 captures three frames. Done this core: %u", g_completed);
#endif
	ImGui::Separator();
	if (ImGui::Checkbox("Enable hotkeys", &g_host.settings->hotkeys))
		WritePrivateProfileStringW(L"DLAA", L"EnableHotkeys", g_host.settings->hotkeys ? L"1" : L"0", g_ini.c_str());
}

bool start(const re3::Host *host)
{
	g_host = *host;
	reshade::internal::get_reshade_module_handle(host->reshade);
	imgui_function_table_instance() = host->imgui;
	g_ini = std::wstring(host->dir) + L"\\re3dlaa.ini";
	g_dir = std::wstring(host->dir) + L"\\re3dlaa_capture";
	g_host.settings->hotkeys = GetPrivateProfileIntW(L"DLAA", L"EnableHotkeys", 1, g_ini.c_str()) != 0;
	g_host.settings->enabled = GetPrivateProfileIntW(L"DLAA", L"Enabled", 1, g_ini.c_str()) != 0;
	wchar_t sharpness[32];
	GetPrivateProfileStringW(L"DLAA", L"Sharpness", L"0", sharpness, 32, g_ini.c_str());
	g_sharpness = std::clamp(static_cast<float>(_wtof(sharpness)), 0.0f, 1.0f);
	wchar_t limit[32];
	GetPrivateProfileStringW(L"DLAA", L"HighlightLimit", L"1000", limit, 32, g_ini.c_str());
	g_highlight_limit = std::clamp(static_cast<float>(_wtof(limit)), 0.0f, 1000.0f);
	g_model = GetPrivateProfileIntW(L"DLAA", L"Model", 0, g_ini.c_str());
	g_scale = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"DLAA", L"Scale", 0, g_ini.c_str())), 0, 5);
	g_extra_jitter = GetPrivateProfileIntW(L"DLAA", L"ExtraJitter", 0, g_ini.c_str()) != 0;
	wchar_t extra[32];
	GetPrivateProfileStringW(L"DLAA", L"ExtraJitterStrength", L"1", extra, 32, g_ini.c_str());
	g_extra_strength = std::clamp(static_cast<float>(_wtof(extra)), 0.0f, 1.0f);
	g_mip_enabled = GetPrivateProfileIntW(L"DLAA", L"MipBias", 1, g_ini.c_str()) != 0;
	wchar_t offset[32];
	GetPrivateProfileStringW(L"DLAA", L"MipBiasOffset", L"-0.5", offset, 32, g_ini.c_str());
	g_mip_offset = std::clamp(static_cast<float>(_wtof(offset)), -1.5f, 0.5f);
	g_fix_distortion = GetPrivateProfileIntW(L"DLAA", L"FixDistortion", 1, g_ini.c_str()) != 0;
	g_skip_sharpening = GetPrivateProfileIntW(L"DLAA", L"SkipSharpening", 1, g_ini.c_str()) != 0;
	g_bloom = GetPrivateProfileIntW(L"DLAA", L"Bloom", 1, g_ini.c_str()) != 0;
	g_full_res_ao = GetPrivateProfileIntW(L"DLAA", L"FullResAO", 1, g_ini.c_str()) != 0;
	g_keep_ssr = GetPrivateProfileIntW(L"DLAA", L"KeepSSR", 1, g_ini.c_str()) != 0;
	g_cutscene_native = GetPrivateProfileIntW(L"DLAA", L"CutsceneNative", 1, g_ini.c_str()) != 0;
	g_mip_target = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"DLAA", L"MipBiasTarget", kDefaultMipTarget, g_ini.c_str())), 0, 3);
	log("Core started");
	return true;
}

void stop()
{
	// A capture in progress is abandoned; its staging buffers are released.
	const std::lock_guard lock(g_mutex);
	finish(nullptr);
	core12::stop();
	hdr_borderless::remove();
	g_dlss.stop();
	release(g_mask_resource);
	release(g_snapshot_srv);
	release(g_snapshot);
	g_mip_edits.clear();
	g_mip.clear();
	release(g_control_original);
	release(g_control);
}

const re3::Core g_api = { re3::kVersion, sizeof(re3::Core), start, stop, destroy_device,
	draw, draw_indexed, indirect, dispatch, clear_depth, present, overlay, constants, samplers, pipeline, forget_context };

}

#ifdef RE3_SINGLE
#define RE3_EXPORT // the loader calls it directly
#else
#define RE3_EXPORT __declspec(dllexport)
#endif
extern "C" RE3_EXPORT const re3::Core *re3_get_core_api(uint32_t version, uint32_t size)
{
	return version == re3::kVersion && size == sizeof(re3::Core) ? &g_api : nullptr;
}
