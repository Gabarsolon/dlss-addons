// NFS 2015 DLSS (ReShade add-on, D3D11).
// At native render scale it replaces the game's temporal AA resolve with DLAA.
// Below native (user.cfg Render.ResolutionScale) DLSS upscales at the same point,
// the full-resolution post passes are repeated at display size, and the engine's
// final upscale draw is replaced with that result.
// Requires the in-game anti-aliasing option set to TAA.
// F8: DLSS on/off. F9: cycle the jitter sign mode. Same settings and a sharpness
// slider are in the ReShade overlay, Add-ons tab. Log: nfs16dlss.log.

#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include <d3d11_1.h>
#include <d3dcompiler.h>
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
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace reshade::api;

namespace {

constexpr uint32_t kTaaShaderHash = 0x71d3ee44;
// The garage uses a second resolve that also handles depth of field, with the
// same inputs and colour output in the same slots, and extra outputs after them.
constexpr uint32_t kTaaDofShaderHash = 0x54e3805e;
constexpr uint32_t kDofCompositeShaderHash = 0x32101f98;  // loads texels by pixel position
constexpr uint32_t kMotionBlurShaderHash = 0xd33dc254;  // addresses pixels through invPixelSize
constexpr uint32_t kUpscaleXShaderHash = 0xc1a6a424;    // the engine's two-pass upscale
constexpr uint32_t kUpscaleYShaderHash = 0xdac5d6ef;
constexpr UINT kTaaConstantsSize = 384;
constexpr int kReadbackSlots = 8;

// Two locks. g_mutex covers the D3D work and is only taken on the rendering
// thread; it is recursive because releasing an object there calls back in.
// g_events covers what resource and pipeline callbacks touch. Those arrive on
// loading threads while D3D holds its own lock, so g_events must never be held
// across a D3D call, and those callbacks must never take g_mutex: either would
// deadlock against DLSS evaluation.
std::recursive_mutex g_mutex;
std::mutex g_events;
std::vector<uint64_t> g_destroyed;  // resources whose stand-ins are due for release
std::atomic<bool> g_have_destroyed = false;
uint64_t g_dump_frame = 0, g_missed_since = 0;
int g_dumps = 0;
std::unordered_set<uint64_t> g_taa_shaders;
std::unordered_set<uint64_t> g_taa_dof_shaders;
ID3D11ComputeShader *g_enlarge_shader = nullptr;
std::unordered_map<uint64_t, uint32_t> g_pixel_shaders;  // bytecode hash of every pixel shader
std::unordered_set<uint32_t> g_repeated;                 // hashes already described in the log

// A display-sized stand-in for a render-sized game texture.
struct Clone
{
	ID3D11Texture2D *texture;
	ID3D11ShaderResourceView *srv;
	ID3D11RenderTargetView *rtv;
	ID3D11UnorderedAccessView *uav;
	uint64_t frame;  // last present index it was written in
};
std::unordered_map<ID3D11Resource *, Clone> g_clones;
std::atomic<bool> g_chain_active = false;
ID3D11Resource *g_final_source = nullptr;  // composite the engine is about to upscale
ID3D11Buffer *g_patched_constants = nullptr;
DXGI_FORMAT g_final_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
UINT g_display_width = 0, g_display_height = 0;
UINT g_out_width = 0, g_out_height = 0;
uint64_t g_last_upscaled_frame = 0;
float g_mip_bias = 0.0f;
float g_running_scale = 1.0f;  // what the game started with
float g_chosen_scale = 1.0f;   // what user.cfg holds now
float g_startup_scale = 1.0f;  // texture samplers were built for this one

// The engine's render settings object and the offset of its resolution scale,
// found for the current NFS16.exe. A write only happens if the value there is
// the scale the game is known to be running at.
constexpr uintptr_t kRenderSettingsPointerRva = 0x289CDE8;
constexpr uintptr_t kResolutionScaleOffset = 0x14;

struct Mode { const char *name; float scale; };
constexpr Mode kModes[] = { { "DLAA (native)", 1.0f }, { "Quality (67%)", 0.67f }, { "Balanced (58%)", 0.58f }, { "Performance (50%)", 0.5f }, { "Ultra Performance (33%)", 0.33f } };
int g_biased_samplers = 0;
std::wstring g_dir;
FILE *g_log = nullptr;

ID3D11Device *g_device = nullptr;
NVSDK_NGX_Parameter *g_params = nullptr;
NVSDK_NGX_Handle *g_feature = nullptr;
ID3DDeviceContextState *g_clean_state = nullptr;
UINT g_width = 0, g_height = 0;
bool g_ngx_failed = false;

bool g_enabled = true;
int g_jitter_mode = 0;
float g_sharpness = 0.0f;
bool g_hotkeys = true;
constexpr int kJitterModes = 5;
const char *const kJitterModeNames[kJitterModes] = { "Normal", "Flip X", "Flip Y", "Flip X and Y", "Off" };
uint64_t g_last_taa_frame = 0;
float g_jitter_x = 0.0f, g_jitter_y = 0.0f;  // last values given to DLSS, pixels

ID3D11ComputeShader *g_sharpen_shader = nullptr;
ID3D11Buffer *g_sharpen_constants = nullptr;
ID3D11Texture2D *g_unsharpened = nullptr;
ID3D11ShaderResourceView *g_unsharpened_srv = nullptr;
bool g_sharpen_failed = false;
bool g_reset = true;
uint64_t g_frame = 0;          // presents
uint64_t g_last_eval_frame = 0;
uint64_t g_taa_index = 0;      // TAA dispatches seen
int g_logged_constants = 0;

struct Readback { ID3D11Buffer *buffer; uint64_t index; bool busy; };
Readback g_readbacks[kReadbackSlots] = {};

// Jitter read from CPU memory for the dispatch being replaced, in NDC units. The
// GPU copy of the same constants arrives frames later and is used to check it.
struct Jitter { float x, y; uint64_t index; bool valid; };
Jitter g_current = {};
Jitter g_history[256] = {};
std::unordered_map<uint64_t, const uint8_t *> g_mapped;  // buffer -> last mapped pointer
uint64_t g_checked = 0, g_mismatched = 0;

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

// Crash tracing. First-chance exceptions are logged with module offsets, because
// the game's own handler leaves no dump or event behind.
thread_local bool t_expected_fault = false;
void *g_handler = nullptr;
std::atomic<int> g_faults = 0;
std::atomic<int> g_trace = 0;

void describe_address(const void *address, char *text, size_t size)
{
	HMODULE module = nullptr;
	char path[MAX_PATH] = "?";
	if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(address), &module))
		GetModuleFileNameA(module, path, MAX_PATH);
	const char *name = strrchr(path, '\\');
	snprintf(text, size, "%s+0x%llx", name != nullptr ? name + 1 : path,
		static_cast<unsigned long long>(reinterpret_cast<const char *>(address) - reinterpret_cast<const char *>(module)));
}

LONG CALLBACK on_exception(EXCEPTION_POINTERS *info)
{
	const DWORD code = info->ExceptionRecord->ExceptionCode;
	if (t_expected_fault || (code != EXCEPTION_ACCESS_VIOLATION && code != 0xE06D7363 && code != 0xC0000374 && code != EXCEPTION_ILLEGAL_INSTRUCTION))
		return EXCEPTION_CONTINUE_SEARCH;
	if (g_faults.fetch_add(1) >= 30)
		return EXCEPTION_CONTINUE_SEARCH;

	char text[300];
	describe_address(info->ExceptionRecord->ExceptionAddress, text, sizeof(text));
	log_line("exception 0x%08lx at %s thread %lu target %p", code, text, GetCurrentThreadId(),
		info->ExceptionRecord->NumberParameters > 1 ? reinterpret_cast<void *>(info->ExceptionRecord->ExceptionInformation[1]) : nullptr);
	void *frames[24];
	const USHORT count = RtlCaptureStackBackTrace(0, 24, frames, nullptr);
	for (USHORT i = 0; i < count; ++i)
	{
		describe_address(frames[i], text, sizeof(text));
		log_line("    %s", text);
	}
	return EXCEPTION_CONTINUE_SEARCH;
}

template <typename T> void release(T *&object)
{
	if (object != nullptr)
		object->Release();
	object = nullptr;
}

bool invert(const double (&m)[4][4], double (&out)[4][4])
{
	double a[4][8] = {};
	for (int r = 0; r < 4; ++r)
	{
		for (int c = 0; c < 4; ++c)
			a[r][c] = m[r][c];
		a[r][4 + r] = 1.0;
	}
	for (int col = 0; col < 4; ++col)
	{
		int pivot = col;
		for (int r = col + 1; r < 4; ++r)
			if (std::fabs(a[r][col]) > std::fabs(a[pivot][col]))
				pivot = r;
		if (std::fabs(a[pivot][col]) < 1e-30)
			return false;
		for (int c = 0; c < 8; ++c)
			std::swap(a[col][c], a[pivot][c]);
		const double scale = a[col][col];
		for (int c = 0; c < 8; ++c)
			a[col][c] /= scale;
		for (int r = 0; r < 4; ++r)
		{
			if (r == col)
				continue;
			const double factor = a[r][col];
			for (int c = 0; c < 8; ++c)
				a[r][c] -= factor * a[col][c];
		}
	}
	for (int r = 0; r < 4; ++r)
		for (int c = 0; c < 4; ++c)
			out[r][c] = a[r][4 + c];
	return true;
}

// NDC jitter from the two inverse view-projection matrices in the TAA constants.
// Each constant register is one matrix row, applied to column vectors.
bool jitter_from_matrices(const float *inv_jittered, const float *inv_unjittered, float &x, float &y)
{
	double j[4][4], u[4][4], u_inv[4][4];
	for (int r = 0; r < 4; ++r)
		for (int c = 0; c < 4; ++c)
		{
			j[r][c] = inv_jittered[r * 4 + c];
			u[r][c] = inv_unjittered[r * 4 + c];
		}
	if (!invert(u, u_inv))
		return false;

	const double point[4] = { 0.0, 0.0, 0.5, 1.0 };
	double world[4] = {}, clip[4] = {};
	for (int r = 0; r < 4; ++r)
		for (int c = 0; c < 4; ++c)
			world[r] += j[r][c] * point[c];
	for (int r = 0; r < 4; ++r)
		for (int c = 0; c < 4; ++c)
			clip[r] += u_inv[r][c] * world[c];
	if (std::fabs(clip[3]) < 1e-30)
		return false;

	x = static_cast<float>(point[0] - clip[0] / clip[3]);
	y = static_cast<float>(point[1] - clip[1] / clip[3]);
	return std::fabs(x) < 0.02f && std::fabs(y) < 0.02f;
}

// A constant buffer stays at the address it was last mapped to. Reading after
// Unmap is not guaranteed by D3D11, hence the exception guard and the GPU check.
bool guarded_copy(void *target, const void *source, size_t size)
{
	t_expected_fault = true;
	bool copied = true;
	__try
	{
		memcpy(target, source, size);
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		copied = false;
	}
	t_expected_fault = false;
	return copied;
}

Jitter parse_jitter(const float *constants, uint64_t index)
{
	Jitter value = { 0, 0, index, false };
	value.valid = jitter_from_matrices(constants + 48, constants + 32, value.x, value.y);
	return value;
}

const uint8_t *mapped_pointer(ID3D11Buffer *buffer)
{
	const std::lock_guard<std::mutex> lock(g_events);
	const auto it = g_mapped.find(reinterpret_cast<uint64_t>(buffer));
	return it != g_mapped.end() ? it->second : nullptr;
}

void read_current_jitter(ID3D11DeviceContext1 *context)
{
	g_current = { 0, 0, g_taa_index, false };

	ID3D11Buffer *buffer = nullptr;
	UINT first = 0, count = 0;
	context->CSGetConstantBuffers1(0, 1, &buffer, &first, &count);
	if (buffer == nullptr)
		return;

	const uint8_t *mapped = mapped_pointer(buffer);
	float constants[kTaaConstantsSize / 4];
	if (mapped != nullptr && guarded_copy(constants, mapped + first * 16, sizeof(constants)))
		g_current = parse_jitter(constants, g_taa_index);
	g_history[g_taa_index % 256] = g_current;
	buffer->Release();
}

void collect_readbacks(ID3D11DeviceContext *immediate)
{
	for (Readback &slot : g_readbacks)
	{
		if (!slot.busy)
			continue;
		D3D11_MAPPED_SUBRESOURCE mapped;
		const HRESULT hr = immediate->Map(slot.buffer, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
		if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
			continue;
		slot.busy = false;
		if (FAILED(hr))
			continue;

		float constants[kTaaConstantsSize / 4];
		memcpy(constants, mapped.pData, sizeof(constants));
		immediate->Unmap(slot.buffer, 0);

		const Jitter gpu = parse_jitter(constants, slot.index);
		const Jitter &cpu = g_history[slot.index % 256];
		if (cpu.index != slot.index || !gpu.valid)
			continue;
		++g_checked;
		if (!cpu.valid || std::fabs(cpu.x - gpu.x) > 1e-5f || std::fabs(cpu.y - gpu.y) > 1e-5f)
			++g_mismatched;

		if (g_checked <= 24 || g_checked % 600 == 0)
			log_line("jitter check #%llu cpu=(%.7f, %.7f) valid=%d gpu=(%.7f, %.7f) mismatched=%llu of %llu",
				slot.index, cpu.x, cpu.y, cpu.valid, gpu.x, gpu.y, g_mismatched, g_checked);
	}
}

void queue_readback(ID3D11DeviceContext1 *context)
{
	ID3D11Buffer *buffer = nullptr;
	UINT first = 0, count = 0;
	context->CSGetConstantBuffers1(0, 1, &buffer, &first, &count);
	if (buffer == nullptr)
		return;

	for (Readback &slot : g_readbacks)
	{
		if (slot.busy)
			continue;
		if (slot.buffer == nullptr)
		{
			D3D11_BUFFER_DESC desc = {};
			desc.ByteWidth = kTaaConstantsSize;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			if (FAILED(g_device->CreateBuffer(&desc, nullptr, &slot.buffer)))
				break;
		}
		const D3D11_BOX box = { first * 16, 0, 0, first * 16 + kTaaConstantsSize, 1, 1 };
		context->CopySubresourceRegion(slot.buffer, 0, 0, 0, 0, buffer, 0, &box);
		slot.index = g_taa_index;
		slot.busy = true;
		break;
	}
	buffer->Release();
}

// Jitter for the current dispatch as a screen shift in pixels, y down.
void current_jitter(float &x, float &y)
{
	x = y = 0.0f;
	if (!g_current.valid || g_jitter_mode == 4)
		return;
	x = g_current.x * g_width * 0.5f;
	y = -g_current.y * g_height * 0.5f;
	if (g_jitter_mode == 1 || g_jitter_mode == 3) x = -x;
	if (g_jitter_mode == 2 || g_jitter_mode == 3) y = -y;
}

// DLSS has no sharpening of its own any more, so this is AMD's RCAS filter run on
// the DLSS output, in a reversibly tonemapped space because the image is HDR.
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

bool prepare_sharpen(const D3D11_TEXTURE2D_DESC &output_desc)
{
	if (g_sharpen_failed)
		return false;
	if (g_sharpen_shader == nullptr)
	{
		ID3DBlob *code = nullptr, *errors = nullptr;
		HRESULT hr = D3DCompile(kSharpenSource, sizeof(kSharpenSource) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
		if (SUCCEEDED(hr))
			hr = g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_sharpen_shader);
		if (errors != nullptr)
			log_line("sharpen compile: %s", static_cast<const char *>(errors->GetBufferPointer()));
		release(code);
		release(errors);

		D3D11_BUFFER_DESC buffer = {};
		buffer.ByteWidth = 16;
		buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		if (SUCCEEDED(hr))
			hr = g_device->CreateBuffer(&buffer, nullptr, &g_sharpen_constants);
		if (FAILED(hr))
		{
			log_line("sharpen setup failed 0x%08lx", hr);
			g_sharpen_failed = true;
			return false;
		}
	}

	if (g_unsharpened != nullptr)
	{
		D3D11_TEXTURE2D_DESC current;
		g_unsharpened->GetDesc(&current);
		if (current.Width == output_desc.Width && current.Height == output_desc.Height)
			return true;
		release(g_unsharpened_srv);
		release(g_unsharpened);
	}

	D3D11_TEXTURE2D_DESC desc = {};
	desc.Width = output_desc.Width;
	desc.Height = output_desc.Height;
	desc.MipLevels = desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	desc.SampleDesc.Count = 1;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_unsharpened)) ||
		FAILED(g_device->CreateShaderResourceView(g_unsharpened, nullptr, &g_unsharpened_srv)))
	{
		log_line("sharpen texture creation failed");
		release(g_unsharpened);
		g_sharpen_failed = true;
		return false;
	}
	return true;
}

void sharpen(ID3D11DeviceContext *context, ID3D11UnorderedAccessView *target)
{
	const float constants[4] = { g_sharpness, 0, 0, 0 };
	context->ClearState();
	context->UpdateSubresource(g_sharpen_constants, 0, nullptr, constants, 0, 0);
	context->CSSetShader(g_sharpen_shader, nullptr, 0);
	context->CSSetConstantBuffers(0, 1, &g_sharpen_constants);
	context->CSSetShaderResources(0, 1, &g_unsharpened_srv);
	context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
	context->Dispatch((g_out_width + 7) / 8, (g_out_height + 7) / 8, 1);
	context->ClearState();
}

bool init_ngx()
{
	if (g_params != nullptr)
		return true;
	if (g_ngx_failed)
		return false;

	const wchar_t *paths[] = { g_dir.c_str() };
	NVSDK_NGX_FeatureCommonInfo info = {};
	info.PathListInfo.Path = paths;
	info.PathListInfo.Length = 1;

	NVSDK_NGX_Result result = NVSDK_NGX_D3D11_Init_with_ProjectID(
		"7c1e0d52-93a4-4f0e-9d1a-2b6f8c3a5e17", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0",
		g_dir.c_str(), g_device, &info);
	if (NVSDK_NGX_SUCCEED(result))
		result = NVSDK_NGX_D3D11_GetCapabilityParameters(&g_params);

	int available = 0;
	if (g_params != nullptr)
		g_params->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
	log_line("NGX init result=0x%08x dlss_available=%d", result, available);

	ID3D11Device1 *device1 = nullptr;
	if (SUCCEEDED(g_device->QueryInterface(&device1)))
	{
		const D3D_FEATURE_LEVEL level = g_device->GetFeatureLevel();
		device1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device1), nullptr, &g_clean_state);
		device1->Release();
	}

	g_ngx_failed = g_params == nullptr || !available || g_clean_state == nullptr;
	return !g_ngx_failed;
}

void release_clone(Clone &clone)
{
	release(clone.uav);
	release(clone.rtv);
	release(clone.srv);
	release(clone.texture);
}

void release_clones()
{
	for (auto &entry : g_clones)
		release_clone(entry.second);
	g_clones.clear();
	g_final_source = nullptr;
}

// Call with g_mutex held.
void release_destroyed()
{
	if (!g_have_destroyed)
		return;
	std::vector<uint64_t> destroyed;
	{
		const std::lock_guard<std::mutex> lock(g_events);
		destroyed.swap(g_destroyed);
		g_have_destroyed = false;
	}
	for (const uint64_t handle : destroyed)
	{
		const auto it = g_clones.find(reinterpret_cast<ID3D11Resource *>(handle));
		if (it == g_clones.end())
			continue;
		Clone clone = it->second;
		g_clones.erase(it);
		release_clone(clone);
	}
}

// Returns the stand-in for a game texture, creating it on first use.
Clone *clone_for(ID3D11Resource *resource, bool unordered)
{
	const auto it = g_clones.find(resource);
	if (it != g_clones.end())
		return &it->second;

	D3D11_TEXTURE2D_DESC desc;
	static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
	desc.Width = g_out_width;
	desc.Height = g_out_height;
	desc.MipLevels = desc.ArraySize = 1;
	// An HDR mod upgrades only display-sized targets, so the game's 8-bit
	// composite would clip. Match what the final target uses instead.
	if (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM)
		desc.Format = g_final_format;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.CPUAccessFlags = 0;
	desc.MiscFlags = 0;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | (unordered ? D3D11_BIND_UNORDERED_ACCESS : 0);

	Clone clone = {};
	if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &clone.texture)) ||
		FAILED(g_device->CreateShaderResourceView(clone.texture, nullptr, &clone.srv)) ||
		FAILED(g_device->CreateRenderTargetView(clone.texture, nullptr, &clone.rtv)) ||
		(unordered && FAILED(g_device->CreateUnorderedAccessView(clone.texture, nullptr, &clone.uav))))
	{
		log_line("could not create a %ux%u stand-in, format %d", g_out_width, g_out_height, static_cast<int>(desc.Format));
		release_clone(clone);
		return nullptr;
	}
	log_line("stand-in %ux%u format %d for %p", g_out_width, g_out_height, static_cast<int>(desc.Format), resource);
	return &(g_clones[resource] = clone);
}

bool create_feature(ID3D11DeviceContext *context, UINT width, UINT height, UINT out_width, UINT out_height)
{
	if (g_feature != nullptr)
		NVSDK_NGX_D3D11_ReleaseFeature(g_feature);
	g_feature = nullptr;

	NVSDK_NGX_DLSS_Create_Params create = {};
	create.Feature.InWidth = width;
	create.Feature.InHeight = height;
	create.Feature.InTargetWidth = out_width;
	create.Feature.InTargetHeight = out_height;
	const float ratio = static_cast<float>(width) / out_width;
	create.Feature.InPerfQualityValue =
		ratio > 0.9f ? NVSDK_NGX_PerfQuality_Value_DLAA :
		ratio > 0.62f ? NVSDK_NGX_PerfQuality_Value_MaxQuality :
		ratio > 0.55f ? NVSDK_NGX_PerfQuality_Value_Balanced :
		ratio > 0.4f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
	create.InFeatureCreateFlags =
		NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
		NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
		NVSDK_NGX_DLSS_Feature_Flags_DepthInverted |
		NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;

	const NVSDK_NGX_Result result = NGX_D3D11_CREATE_DLSS_EXT(context, &g_feature, g_params, &create);
	log_line("DLSS create %ux%u -> %ux%u quality=%d result=0x%08x", width, height, out_width, out_height, create.Feature.InPerfQualityValue, result);
	release_clones();
	g_width = width;
	g_height = height;
	g_out_width = out_width;
	g_out_height = out_height;
	g_reset = true;
	g_ngx_failed = NVSDK_NGX_FAILED(result);
	return !g_ngx_failed;
}

// Returns true when DLSS wrote the output and the game's dispatch must be skipped.
// dof_groups is set for the depth of field resolve, whose extra outputs are needed.
bool run_dlaa(ID3D11DeviceContext1 *context, const UINT *dof_groups)
{
	ID3D11ShaderResourceView *srvs[5] = {};
	ID3D11UnorderedAccessView *uavs[3] = {};
	context->CSGetShaderResources(0, 5, srvs);
	context->CSGetUnorderedAccessViews(0, 3, uavs);

	ID3D11Resource *depth = nullptr, *velocity = nullptr, *color = nullptr, *output = nullptr;
	if (srvs[0] != nullptr) srvs[0]->GetResource(&depth);
	if (srvs[1] != nullptr) srvs[1]->GetResource(&velocity);
	if (srvs[3] != nullptr) srvs[3]->GetResource(&color);
	if (uavs[2] != nullptr) uavs[2]->GetResource(&output);

	bool done = false;
	if (depth != nullptr && velocity != nullptr && color != nullptr && output != nullptr && init_ngx())
	{
		D3D11_TEXTURE2D_DESC desc;
		static_cast<ID3D11Texture2D *>(color)->GetDesc(&desc);

		const bool upscaling = g_display_width > desc.Width + desc.Width / 20;
		const UINT out_width = upscaling ? g_display_width : desc.Width;
		const UINT out_height = upscaling ? g_display_height : desc.Height;

		// At native size DLSS normally replaces the dispatch. The depth of field
		// variant runs first and DLSS then overwrites its colour output.
		bool ran_game = false;
		if (!upscaling && dof_groups != nullptr)
		{
			context->Dispatch(dof_groups[0], dof_groups[1], dof_groups[2]);
			ran_game = true;
		}

		ID3DDeviceContextState *previous = nullptr;
		context->SwapDeviceContextState(g_clean_state, &previous);

		if ((g_feature != nullptr && desc.Width == g_width && desc.Height == g_height && out_width == g_out_width && out_height == g_out_height) ||
			create_feature(context, desc.Width, desc.Height, out_width, out_height))
		{
			NVSDK_NGX_D3D11_DLSS_Eval_Params eval = {};
			eval.Feature.pInColor = color;
			// When upscaling, DLSS writes to a stand-in and the game's own TAA still
			// runs, so bloom and exposure keep working on the small image.
			Clone *scene = upscaling ? clone_for(output, true) : nullptr;
			ID3D11Resource *target = scene != nullptr ? scene->texture : output;
			ID3D11UnorderedAccessView *target_uav = scene != nullptr ? scene->uav : uavs[2];
			D3D11_TEXTURE2D_DESC output_desc;
			static_cast<ID3D11Texture2D *>(target)->GetDesc(&output_desc);
			const bool sharpening = g_sharpness > 0.0f && prepare_sharpen(output_desc);
			eval.Feature.pInOutput = sharpening ? g_unsharpened : target;
			eval.pInDepth = depth;
			eval.pInMotionVectors = velocity;
			eval.InRenderSubrectDimensions.Width = g_width;
			eval.InRenderSubrectDimensions.Height = g_height;
			eval.InMVScaleX = -0.5f * g_width;
			eval.InMVScaleY = 0.5f * g_height;
			current_jitter(eval.InJitterOffsetX, eval.InJitterOffsetY);
			eval.InReset = g_reset || g_frame > g_last_eval_frame + 1;

			const bool possible = !upscaling || scene != nullptr;
			const NVSDK_NGX_Result result = possible ? NGX_D3D11_EVALUATE_DLSS_EXT(context, g_feature, g_params, &eval) : NVSDK_NGX_Result_Fail;
			const bool evaluated = NVSDK_NGX_SUCCEED(result);
			if (evaluated && sharpening)
				sharpen(context, target_uav);
			if (evaluated && scene != nullptr)
			{
				scene->frame = g_frame;
				g_chain_active = true;
			}
			done = evaluated && !upscaling;  // only DLAA replaces the game's dispatch
			g_jitter_x = eval.InJitterOffsetX;
			g_jitter_y = eval.InJitterOffsetY;
			static int logged = 0;
			if (logged < 5 || (!evaluated && logged < 20))
			{
				++logged;
				log_line("evaluate result=0x%08x jitter=(%.3f, %.3f) reset=%d", result, eval.InJitterOffsetX, eval.InJitterOffsetY, eval.InReset);
			}
			g_reset = false;
			g_last_eval_frame = g_frame;
		}

		context->SwapDeviceContextState(previous, nullptr);
		release(previous);
		done = done || ran_game;
	}

	release(depth);
	release(velocity);
	release(color);
	release(output);
	for (auto *&view : srvs) release(view);
	for (auto *&view : uavs) release(view);
	return done;
}

bool on_dispatch(command_list *cmd_list, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z)
{
	auto *context = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());

	if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
		return false;

	ID3D11ComputeShader *shader = nullptr;
	context->CSGetShader(&shader, nullptr, nullptr);
	if (shader == nullptr)
		return false;
	bool is_taa, has_dof;
	{
		const std::lock_guard<std::mutex> events(g_events);
		is_taa = g_taa_shaders.count(reinterpret_cast<uint64_t>(shader)) != 0;
		has_dof = g_taa_dof_shaders.count(reinterpret_cast<uint64_t>(shader)) != 0;
	}
	shader->Release();
	if (!is_taa)
		return false;
	const std::lock_guard<std::recursive_mutex> lock(g_mutex);
	release_destroyed();

	ID3D11DeviceContext1 *context1 = nullptr;
	if (FAILED(context->QueryInterface(&context1)))
		return false;
	if (g_device == nullptr)
		context->GetDevice(&g_device);

	static bool first = true;
	if (first)
	{
		first = false;
		log_line("TAA resolve found, context type=%d (0 = immediate)", context->GetType());
	}

	bool skip = false;
	if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE)
	{
		++g_taa_index;
		g_last_taa_frame = g_frame;
		read_current_jitter(context1);
		collect_readbacks(context);
		queue_readback(context1);
		if (g_enabled)
			{
			const UINT groups[3] = { groups_x, groups_y, groups_z };
			skip = run_dlaa(context1, has_dof ? groups : nullptr);
		}
	}
	context1->Release();
	return skip;
}

void on_init_pipeline(device *, pipeline_layout, uint32_t count, const pipeline_subobject *subobjects, pipeline handle)
{
	for (uint32_t i = 0; i < count; ++i)
	{
		const bool pixel = subobjects[i].type == pipeline_subobject_type::pixel_shader;
		if (!pixel && subobjects[i].type != pipeline_subobject_type::compute_shader)
			continue;
		const auto *desc = static_cast<const shader_desc *>(subobjects[i].data);
		const uint8_t *bytes = static_cast<const uint8_t *>(desc->code);
		uint32_t hash = 2166136261u;
		for (size_t k = 0; k < desc->code_size; ++k)
			hash = (hash ^ bytes[k]) * 16777619u;
		if (pixel)
		{
			const std::lock_guard<std::mutex> lock(g_events);
			g_pixel_shaders[handle.handle] = hash;
		}
		else if (!pixel && (hash == kTaaShaderHash || hash == kTaaDofShaderHash))
		{
			const std::lock_guard<std::mutex> lock(g_events);
			g_taa_shaders.insert(handle.handle);
			if (hash == kTaaDofShaderHash)
				g_taa_dof_shaders.insert(handle.handle);
		}
	}
}

// invPixelSize is the first constant of the motion blur shader; give it the
// display size for the repeated draw.
bool bind_patched_constants(ID3D11DeviceContext1 *context, int pixel_size_index)
{
	ID3D11Buffer *buffer = nullptr;
	UINT first = 0, count = 0;
	context->PSGetConstantBuffers1(0, 1, &buffer, &first, &count);
	if (buffer == nullptr)
		return false;

	bool bound = false;
	static float constants[1024];
	const size_t size = count != 0 && count < 256 ? count * 16 : sizeof(constants);
	const uint8_t *source = mapped_pointer(buffer);
	if (source != nullptr && guarded_copy(constants, source + first * 16, size))
	{
		constants[pixel_size_index] = 1.0f / g_out_width;
		constants[pixel_size_index + 1] = 1.0f / g_out_height;
		if (g_patched_constants == nullptr)
		{
			D3D11_BUFFER_DESC desc = {};
			desc.ByteWidth = sizeof(constants);
			desc.Usage = D3D11_USAGE_DYNAMIC;
			desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			g_device->CreateBuffer(&desc, nullptr, &g_patched_constants);
		}
		D3D11_MAPPED_SUBRESOURCE mapped;
		if (g_patched_constants != nullptr && SUCCEEDED(context->Map(g_patched_constants, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		{
			memcpy(mapped.pData, constants, size);
			context->Unmap(g_patched_constants, 0);
			context->PSSetConstantBuffers(0, 1, &g_patched_constants);
			bound = true;
		}
	}
	buffer->Release();
	return bound;
}

Clone *current_clone(ID3D11Resource *resource)
{
	const auto it = g_clones.find(resource);
	return it != g_clones.end() && it->second.frame == g_frame ? &it->second : nullptr;
}

// The repeated draws have no depth buffer. A pass that relied on depth or
// stencil testing will look wrong, so record each pass's state once.
void describe_repeated_pass(ID3D11DeviceContext *context, uint32_t hash, bool has_depth)
{
	if (!g_repeated.insert(hash).second)
		return;
	ID3D11DepthStencilState *state = nullptr;
	UINT reference = 0;
	context->OMGetDepthStencilState(&state, &reference);
	D3D11_DEPTH_STENCIL_DESC desc = {};
	if (state != nullptr)
		state->GetDesc(&desc);
	ID3D11BlendState *blend = nullptr;
	context->OMGetBlendState(&blend, nullptr, nullptr);
	D3D11_BLEND_DESC blend_desc = {};
	if (blend != nullptr)
		blend->GetDesc(&blend_desc);
	log_line("repeating ps=%08x depth_bound=%d depth_test=%d func=%d stencil=%d func=%d ref=%u read_mask=%u blend=%d",
		hash, has_depth, desc.DepthEnable, desc.DepthFunc, desc.StencilEnable, desc.FrontFace.StencilFunc,
		reference, desc.StencilReadMask, blend_desc.RenderTarget[0].BlendEnable);
	release(state);
	release(blend);
}

ID3D11Resource *resource_of(ID3D11View *view)
{
	ID3D11Resource *resource = nullptr;
	if (view != nullptr)
	{
		view->GetResource(&resource);
		resource->Release();  // only used as an identity or while the view is held
	}
	return resource;
}

// Logs what a draw of an unexpected frame layout looks like.
void dump_draw(ID3D11DeviceContext *context, uint32_t hash)
{
	D3D11_VIEWPORT viewport = {};
	UINT count = 1;
	context->RSGetViewports(&count, &viewport);
	ID3D11RenderTargetView *target = nullptr;
	ID3D11DepthStencilView *depth = nullptr;
	context->OMGetRenderTargets(1, &target, &depth);
	ID3D11ShaderResourceView *inputs[4] = {};
	context->PSGetShaderResources(0, 4, inputs);

	char text[512];
	int length = snprintf(text, sizeof(text), "dump ps=%08x viewport=%.0fx%.0f depth=%d", hash, viewport.Width, viewport.Height, depth != nullptr);
	const auto describe = [&](const char *label, ID3D11View *view) {
		if (view == nullptr || length >= static_cast<int>(sizeof(text)) - 1)
			return;
		ID3D11Resource *resource = nullptr;
		view->GetResource(&resource);
		D3D11_RESOURCE_DIMENSION dimension;
		resource->GetType(&dimension);
		if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
		{
			D3D11_TEXTURE2D_DESC desc;
			static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
			const auto clone = g_clones.find(resource);
			length += snprintf(text + length, sizeof(text) - length, " %s=%p:%ux%u/%d%s", label, resource, desc.Width, desc.Height,
				static_cast<int>(desc.Format), clone != g_clones.end() && clone->second.frame == g_frame ? "*" : "");
		}
		resource->Release();
	};
	describe("rt", target);
	const char *labels[4] = { "t0", "t1", "t2", "t3" };
	for (int i = 0; i < 4; ++i)
		describe(labels[i], inputs[i]);
	log_line("%s", text);

	release(target);
	release(depth);
	for (auto *&view : inputs) release(view);
}

const char kEnlargeSource[] = R"(
Texture2D<float4> Source : register(t0);
RWTexture2D<float4> Target : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	uint2 from, to;
	Source.GetDimensions(from.x, from.y);
	Target.GetDimensions(to.x, to.y);
	if (all(id.xy < to))
		Target[id.xy] = Source.Load(int3((id.xy * from) / to, 0));
}
)";

// A display-sized point-sampled copy of a render-sized texture.
ID3D11ShaderResourceView *enlarged(ID3D11DeviceContext1 *context, ID3D11ShaderResourceView *source)
{
	ID3D11Resource *resource = resource_of(source);
	if (resource == nullptr)
		return source;
	if (g_enlarge_shader == nullptr)
	{
		ID3DBlob *code = nullptr;
		if (SUCCEEDED(D3DCompile(kEnlargeSource, sizeof(kEnlargeSource) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr)))
			g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_enlarge_shader);
		release(code);
		if (g_enlarge_shader == nullptr)
			return source;
	}
	Clone *clone = clone_for(resource, true);
	if (clone == nullptr)
		return source;
	if (clone->frame != g_frame)
	{
		ID3DDeviceContextState *previous = nullptr;
		context->SwapDeviceContextState(g_clean_state, &previous);
		context->CSSetShader(g_enlarge_shader, nullptr, 0);
		context->CSSetShaderResources(0, 1, &source);
		context->CSSetUnorderedAccessViews(0, 1, &clone->uav, nullptr);
		context->Dispatch((g_out_width + 7) / 8, (g_out_height + 7) / 8, 1);
		context->ClearState();
		context->SwapDeviceContextState(previous, nullptr);
		release(previous);
		clone->frame = g_frame;
	}
	return clone->srv;
}

// Returns true when the game's draw must be skipped.
bool handle_draw(command_list *cmd_list, bool indexed, UINT count, UINT instances, UINT first, INT base_vertex, UINT first_instance)
{
	if (!g_chain_active)
		return false;
	auto *context = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());
	if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
		return false;
	const std::lock_guard<std::recursive_mutex> lock(g_mutex);
	if (!g_enabled)
		return false;
	release_destroyed();

	ID3D11PixelShader *shader = nullptr;
	context->PSGetShader(&shader, nullptr, nullptr);
	if (shader == nullptr)
		return false;
	uint32_t hash = 0;
	{
		const std::lock_guard<std::mutex> events(g_events);
		const auto known = g_pixel_shaders.find(reinterpret_cast<uint64_t>(shader));
		if (known != g_pixel_shaders.end())
			hash = known->second;
	}
	shader->Release();
	if (g_frame == g_dump_frame)
		dump_draw(context, hash);

	if (hash == kUpscaleXShaderHash)
	{
		ID3D11ShaderResourceView *input = nullptr;
		context->PSGetShaderResources(0, 1, &input);
		ID3D11Resource *source = resource_of(input);
		g_final_source = current_clone(source) != nullptr ? source : nullptr;
		release(input);
		return false;
	}
	if (hash == kUpscaleYShaderHash)
	{
		ID3D11RenderTargetView *target = nullptr;
		context->OMGetRenderTargets(1, &target, nullptr);
		Clone *composite = current_clone(g_final_source);
		bool replaced = false;
		if (target != nullptr && composite != nullptr)
		{
			ID3D11Resource *destination = resource_of(target);
			D3D11_TEXTURE2D_DESC to, from;
			static_cast<ID3D11Texture2D *>(destination)->GetDesc(&to);
			composite->texture->GetDesc(&from);
			if (to.Width == from.Width && to.Height == from.Height && to.Format == from.Format)
			{
				if (g_trace.fetch_add(1) < 400)
				log_line("frame %llu replace upscale", g_frame);
			context->CopyResource(destination, composite->texture);
				g_last_upscaled_frame = g_frame;
				replaced = true;
			}
			else if (g_final_format != to.Format)
			{
				log_line("final target is %ux%u format %d, stand-in format %d: rebuilding", to.Width, to.Height, static_cast<int>(to.Format), static_cast<int>(from.Format));
				g_final_format = to.Format;
				release_clones();
			}
		}
		release(target);
		g_chain_active = false;
		return replaced;
	}

	D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
	UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	context->RSGetViewports(&viewport_count, viewports);
	if (viewport_count == 0 || viewports[0].Width != g_width || viewports[0].Height != g_height)
		return false;

	ID3D11RenderTargetView *targets[2] = {};
	ID3D11DepthStencilView *depth = nullptr;
	context->OMGetRenderTargets(2, targets, &depth);
	ID3D11ShaderResourceView *inputs[16] = {}, *substituted[16] = {};
	context->PSGetShaderResources(0, 16, inputs);

	bool reads_scene = false;
	for (int i = 0; i < 16; ++i)
	{
		substituted[i] = inputs[i];
		if (Clone *clone = current_clone(resource_of(inputs[i])))
		{
			substituted[i] = clone->srv;
			reads_scene = true;
		}
	}

	ID3D11Resource *destination = resource_of(targets[0]);
	Clone *output = nullptr;
	if (destination != nullptr && targets[1] == nullptr && (reads_scene || current_clone(destination) != nullptr))
	{
		D3D11_RENDER_TARGET_VIEW_DESC view;
		targets[0]->GetDesc(&view);
		if (view.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D && view.Texture2D.MipSlice == 0)
		{
			output = clone_for(destination, false);
		}
	}

	ID3D11DeviceContext1 *context1 = nullptr;
	if (output != nullptr && SUCCEEDED(context->QueryInterface(&context1)))
	{
		D3D11_RECT scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
		UINT scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
		context->RSGetScissorRects(&scissor_count, scissors);
		ID3D11Buffer *constants = nullptr;
		UINT first_constant = 0, constant_count = 0;
		context1->PSGetConstantBuffers1(0, 1, &constants, &first_constant, &constant_count);

		if (hash == kDofCompositeShaderHash && inputs[9] != nullptr && substituted[9] == inputs[9])
			substituted[9] = enlarged(context1, inputs[9]);

		const D3D11_VIEWPORT viewport = { 0, 0, static_cast<float>(g_out_width), static_cast<float>(g_out_height), 0, 1 };
		const D3D11_RECT scissor = { 0, 0, static_cast<LONG>(g_out_width), static_cast<LONG>(g_out_height) };
		describe_repeated_pass(context, hash, depth != nullptr);
		const bool traced = g_trace.fetch_add(1) < 400;
		if (traced)
			log_line("frame %llu repeat ps=%08x dst=%p count=%u indexed=%d", g_frame, hash, destination, count, indexed);
		context->OMSetRenderTargets(1, &output->rtv, nullptr);
		context->PSSetShaderResources(0, 16, substituted);
		context->RSSetViewports(1, &viewport);
		context->RSSetScissorRects(1, &scissor);
		const bool patched =
			(hash == kMotionBlurShaderHash && bind_patched_constants(context1, 0)) ||
			(hash == kDofCompositeShaderHash && bind_patched_constants(context1, 6));

		if (indexed)
			context->DrawIndexedInstanced(count, instances, first, base_vertex, first_instance);
		else
			context->DrawInstanced(count, instances, first, first_instance);
		output->frame = g_frame;
		if (traced)
			log_line("  drawn");

		context->OMSetRenderTargets(2, targets, depth);
		context->PSSetShaderResources(0, 16, inputs);
		context->RSSetViewports(viewport_count, viewports);
		context->RSSetScissorRects(scissor_count, scissors);
		if (patched)
			context1->PSSetConstantBuffers1(0, 1, &constants, constant_count != 0 ? &first_constant : nullptr, constant_count != 0 ? &constant_count : nullptr);
		release(constants);
		context1->Release();
	}

	for (auto *&view : targets) release(view);
	for (auto *&view : inputs) release(view);
	release(depth);
	return false;
}

bool on_draw(command_list *cmd_list, uint32_t vertices, uint32_t instances, uint32_t first_vertex, uint32_t first_instance)
{
	return handle_draw(cmd_list, false, vertices, instances, first_vertex, 0, first_instance);
}

bool on_draw_indexed(command_list *cmd_list, uint32_t indices, uint32_t instances, uint32_t first_index, int32_t base_vertex, uint32_t first_instance)
{
	return handle_draw(cmd_list, true, indices, instances, first_index, base_vertex, first_instance);
}

// Textures need a sharper mip choice when the scene renders below display size.
bool on_create_sampler(device *, sampler_desc &desc)
{
	if (g_mip_bias == 0.0f || desc.mip_lod_bias != 0.0f || desc.max_lod <= 0.0f ||
		desc.filter == filter_mode::min_mag_mip_point || static_cast<uint32_t>(desc.filter) >= 0x80)
		return false;
	desc.mip_lod_bias = g_mip_bias;
	++g_biased_samplers;
	return true;
}

float scale_in_config(const std::wstring &path)
{
	float scale = 1.0f;
	if (FILE *file = _wfopen(path.c_str(), L"r"))
	{
		char line[256];
		while (fgets(line, sizeof(line), file) != nullptr)
			sscanf(line, "Render.ResolutionScale %f", &scale);
		fclose(file);
	}
	return scale;
}

void read_render_scale()
{
	g_running_scale = g_chosen_scale = g_startup_scale = scale_in_config(g_dir + L"\\user.cfg");
	g_mip_bias = g_running_scale > 0.3f && g_running_scale < 0.99f ? std::log2(g_running_scale) : 0.0f;
	log_line("user.cfg render scale %.3f, texture mip bias %.3f", g_running_scale, g_mip_bias);
}

// Sets Render.ResolutionScale and leaves every other line as it was. The first
// change keeps a copy of the file as user.cfg.bak.
bool write_scale(const std::wstring &path, float scale)
{
	std::string text;
	if (FILE *file = _wfopen(path.c_str(), L"rb"))
	{
		char buffer[4096];
		for (size_t read; (read = fread(buffer, 1, sizeof(buffer), file)) != 0;)
			text.append(buffer, read);
		fclose(file);
		CopyFileW(path.c_str(), (path + L".bak").c_str(), TRUE);
	}
	const char *newline = text.find("\r\n") != std::string::npos || text.empty() ? "\r\n" : "\n";
	char setting[64];
	snprintf(setting, sizeof(setting), "Render.ResolutionScale %.2f", scale);

	std::string result;
	bool replaced = false;
	for (size_t start = 0; start < text.size();)
	{
		size_t end = text.find('\n', start);
		end = end == std::string::npos ? text.size() : end + 1;
		const std::string line = text.substr(start, end - start);
		if (line.rfind("Render.ResolutionScale", 0) == 0)
		{
			result += setting;
			if (line.back() == '\n')
				result += newline;
			replaced = true;
		}
		else
			result += line;
		start = end;
	}
	if (!replaced)
	{
		if (!result.empty() && result.back() != '\n')
			result += newline;
		result += setting;
		result += newline;
	}

	FILE *file = _wfopen(path.c_str(), L"wb");
	if (file == nullptr)
		return false;
	const bool written = fwrite(result.data(), 1, result.size(), file) == result.size();
	return fclose(file) == 0 && written;
}

float *live_scale_address()
{
	const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
	uintptr_t settings = 0;
	if (!guarded_copy(&settings, reinterpret_cast<const void *>(base + kRenderSettingsPointerRva), sizeof(settings)) || settings == 0)
		return nullptr;
	return reinterpret_cast<float *>(settings + kResolutionScaleOffset);
}

// Changes the scale in the running game. False means a restart is needed.
bool apply_live_scale(float scale)
{
	float *address = live_scale_address();
	float current = 0.0f;
	if (address == nullptr || !guarded_copy(&current, address, sizeof(current)) || std::fabs(current - g_running_scale) > 0.006f)
	{
		log_line("live scale not applied: value in game %.3f, expected %.3f", current, g_running_scale);
		return false;
	}
	if (!guarded_copy(address, &scale, sizeof(scale)))
		return false;
	log_line("live scale %.2f -> %.2f", current, scale);
	g_running_scale = scale;
	return true;
}

void choose_scale(float scale)
{
	bool written = write_scale(g_dir + L"\\user.cfg", scale);
	// Mod managers launch from this folder, which has its own copy.
	const std::wstring modded = g_dir + L"\\ModData\\Default\\user.cfg";
	if (GetFileAttributesW(modded.c_str()) != INVALID_FILE_ATTRIBUTES)
		written = write_scale(modded, scale) && written;
	g_chosen_scale = scale_in_config(g_dir + L"\\user.cfg");
	log_line("render scale %.2f written to user.cfg: %s", scale, written ? "ok" : "FAILED");
	apply_live_scale(scale);
}

void on_map_buffer(device *, resource buffer, uint64_t offset, uint64_t, map_access, void **data)
{
	if (data == nullptr || *data == nullptr || offset != 0)
		return;
	const std::lock_guard<std::mutex> lock(g_events);
	g_mapped[buffer.handle] = static_cast<const uint8_t *>(*data);
}

void on_destroy_resource(device *, resource handle)
{
	const std::lock_guard<std::mutex> lock(g_events);
	g_mapped.erase(handle.handle);
	g_destroyed.push_back(handle.handle);
	g_have_destroyed = true;
}

void on_destroy_pipeline(device *, pipeline handle)
{
	const std::lock_guard<std::mutex> lock(g_events);
	g_taa_shaders.erase(handle.handle);
	g_taa_dof_shaders.erase(handle.handle);
	g_pixel_shaders.erase(handle.handle);
}

void save_settings()
{
	reshade::set_config_value(nullptr, "NFS16DLSS", "Enabled", g_enabled);
	reshade::set_config_value(nullptr, "NFS16DLSS", "JitterMode", g_jitter_mode);
	reshade::set_config_value(nullptr, "NFS16DLSS", "Sharpness", g_sharpness);
	reshade::set_config_value(nullptr, "NFS16DLSS", "Hotkeys", g_hotkeys);
}

void set_enabled(bool enabled)
{
	g_enabled = enabled;
	g_reset = true;
	log_line("DLAA %s", g_enabled ? "on" : "off (game TAA)");
}

void set_jitter_mode(int mode)
{
	g_jitter_mode = mode;
	g_reset = true;
	log_line("jitter mode %d (%s)", mode, kJitterModeNames[mode]);
}

void on_present(effect_runtime *runtime)
{
	// ReShade calls add-ons in the order they registered. HDR mods swap shaders in
	// their draw callbacks, and the repeated draws must use the swapped ones, so
	// register ours late, once every add-on has loaded.
	static bool draws_registered = false;
	if (!draws_registered)
	{
		draws_registered = true;
		reshade::register_event<reshade::addon_event::draw>(on_draw);
		reshade::register_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
	}

	static bool f8_down = false, f9_down = false;
	const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
	const bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;

	const std::lock_guard<std::recursive_mutex> lock(g_mutex);
	release_destroyed();
	// Upscaling but the engine's upscale was never replaced: dump one frame.
	const bool missed = g_chain_active && g_out_width != g_width;
	if (!missed)
		g_missed_since = 0;
	else if (g_missed_since == 0)
		g_missed_since = g_frame;
	else if (g_frame == g_missed_since + 90 && g_dumps < 4)
	{
		++g_dumps;
		g_dump_frame = g_frame + 1;
		log_line("dump: upscale not replaced for 90 frames, render %ux%u output %ux%u, frame %llu", g_width, g_height, g_out_width, g_out_height, g_dump_frame);
	}
	++g_frame;
	g_chain_active = false;
	g_final_source = nullptr;
	const UINT old_width = g_display_width;
	runtime->get_screenshot_width_and_height(&g_display_width, &g_display_height);
	if (g_display_width != old_width)
		log_line("frame %llu display %ux%u", g_frame, g_display_width, g_display_height);
	if (g_hotkeys && f8 && !f8_down)
	{
		set_enabled(!g_enabled);
		save_settings();
		Beep(g_enabled ? 1200 : 500, 120);
	}
	if (g_hotkeys && f9 && !f9_down)
	{
		set_jitter_mode((g_jitter_mode + 1) % kJitterModes);
		save_settings();
		Beep(700 + 150 * g_jitter_mode, 120);
	}
	f8_down = f8;
	f9_down = f9;
}

void draw_settings(effect_runtime *)
{
	const std::lock_guard<std::recursive_mutex> lock(g_mutex);

	bool enabled = g_enabled;
	if (ImGui::Checkbox("DLSS, off = game TAA", &enabled))
	{
		set_enabled(enabled);
		save_settings();
	}
	int current = -1;
	for (int i = 0; i < IM_ARRAYSIZE(kModes); ++i)
		if (std::fabs(kModes[i].scale - g_chosen_scale) < 0.006f)
			current = i;
	char custom[32];
	snprintf(custom, sizeof(custom), "Custom (%.0f%%)", g_chosen_scale * 100.0f);
	if (ImGui::BeginCombo("Mode", current >= 0 ? kModes[current].name : custom))
	{
		for (int i = 0; i < IM_ARRAYSIZE(kModes); ++i)
			if (ImGui::Selectable(kModes[i].name, i == current))
				choose_scale(kModes[i].scale);
		ImGui::EndCombo();
	}
	if (std::fabs(g_chosen_scale - g_running_scale) > 0.006f)
		ImGui::TextUnformatted("Restart the game to apply the new mode.");
	else if (std::fabs(g_running_scale - g_startup_scale) > 0.006f)
		ImGui::TextUnformatted("Mode applied. Texture sharpness follows after a restart.");

	int mode = g_jitter_mode;
	if (ImGui::Combo("Jitter", &mode, kJitterModeNames, kJitterModes))
	{
		set_jitter_mode(mode);
		save_settings();
	}
	if (ImGui::SliderFloat("Sharpness", &g_sharpness, 0.0f, 1.0f, "%.2f"))
		save_settings();
	if (ImGui::Checkbox("Shortcuts: F8 on/off, F9 jitter mode", &g_hotkeys))
		save_settings();

	ImGui::Separator();
	if (g_frame > g_last_taa_frame + 5)
		ImGui::TextUnformatted("TAA pass not running. Set the game's anti-aliasing to TAA.");
	else if (g_ngx_failed)
		ImGui::TextUnformatted("DLSS failed to start, see nfs16dlss.log.");
	else
	{
		if (g_out_width == g_width)
			ImGui::Text("DLAA at %u x %u", g_width, g_height);
		else
		{
			ImGui::Text("Upscaling %u x %u to %u x %u", g_width, g_height, g_out_width, g_out_height);
			ImGui::TextUnformatted(g_frame <= g_last_upscaled_frame + 5 ? "Engine upscale replaced: yes" : "Engine upscale replaced: NO");
			ImGui::Text("Texture mip bias %.2f on %d samplers", g_mip_bias, g_biased_samplers);
		}
		if (g_current.valid)
			ImGui::Text("Jitter: %+.3f, %+.3f px", g_jitter_x, g_jitter_y);
		else
			ImGui::TextUnformatted("Jitter: could not be read");
		ImGui::Text("Jitter check: %llu mismatched of %llu", g_mismatched, g_checked);
	}
}

void on_destroy_device(device *device)
{
	const std::lock_guard<std::recursive_mutex> lock(g_mutex);
	if (g_device == nullptr || reinterpret_cast<ID3D11Device *>(device->get_native()) != g_device)
		return;
	for (Readback &slot : g_readbacks)
	{
		release(slot.buffer);
		slot.busy = false;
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
	release_clones();
	release(g_patched_constants);
	release(g_enlarge_shader);
	g_chain_active = false;
	release(g_unsharpened_srv);
	release(g_unsharpened);
	release(g_sharpen_constants);
	release(g_sharpen_shader);
	g_sharpen_failed = false;
	release(g_clean_state);
	release(g_device);
	g_ngx_failed = false;
}

}

extern "C" __declspec(dllexport) const char *NAME = "NFS16 DLSS";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA and DLSS super resolution in place of the in-game TAA.";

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
		g_log = _wfopen((g_dir + L"\\nfs16dlss.log").c_str(), L"w");

		reshade::get_config_value(nullptr, "NFS16DLSS", "Enabled", g_enabled);
		reshade::get_config_value(nullptr, "NFS16DLSS", "JitterMode", g_jitter_mode);
		reshade::get_config_value(nullptr, "NFS16DLSS", "Sharpness", g_sharpness);
		reshade::get_config_value(nullptr, "NFS16DLSS", "Hotkeys", g_hotkeys);
		if (g_jitter_mode < 0 || g_jitter_mode >= kJitterModes)
			g_jitter_mode = 0;

		g_handler = AddVectoredExceptionHandler(0, on_exception);
		reshade::register_overlay("NFS16 DLSS", draw_settings);
		reshade::register_event<reshade::addon_event::init_pipeline>(on_init_pipeline);
		reshade::register_event<reshade::addon_event::destroy_pipeline>(on_destroy_pipeline);
		read_render_scale();
		reshade::register_event<reshade::addon_event::dispatch>(on_dispatch);
		reshade::register_event<reshade::addon_event::create_sampler>(on_create_sampler);
		reshade::register_event<reshade::addon_event::map_buffer_region>(on_map_buffer);
		reshade::register_event<reshade::addon_event::destroy_resource>(on_destroy_resource);
		reshade::register_event<reshade::addon_event::reshade_present>(on_present);
		reshade::register_event<reshade::addon_event::destroy_device>(on_destroy_device);
	}
	else if (reason == DLL_PROCESS_DETACH)
	{
		RemoveVectoredExceptionHandler(g_handler);
		log_line("add-on unloading");
		reshade::unregister_addon(module);
		if (g_log != nullptr)
			fclose(g_log);
	}
	return TRUE;
}
