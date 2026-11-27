// NFS 2015 DLAA (ReShade add-on, D3D11).
// Replaces the game's temporal AA resolve compute shader with DLSS in DLAA mode.
// Requires the in-game anti-aliasing option set to TAA.
// F8: DLSS on/off. F9: cycle the jitter sign mode. Same settings and a sharpness
// slider are in the ReShade overlay, Add-ons tab. Log: nfs16dlaa.log.

#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

using namespace reshade::api;

namespace {

constexpr uint32_t kTaaShaderHash = 0x71d3ee44;
constexpr UINT kTaaConstantsSize = 384;
constexpr int kReadbackSlots = 8;
constexpr int kMaxPeriod = 64;

std::mutex g_mutex;
std::unordered_set<uint64_t> g_taa_shaders;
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
constexpr int kJitterModes = 5;
const char *const kJitterModeNames[kJitterModes] = { "Normal", "Flip X", "Flip Y", "Flip X and Y", "Off" };
uint64_t g_last_taa_frame = 0;
float g_jitter_x = 0.0f, g_jitter_y = 0.0f;  // last values given to DLSS, pixels
int g_logged_period = 0;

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

struct Jitter { float x, y; uint64_t index; bool valid; };
Jitter g_history[256] = {};    // measured jitter in NDC units, by TAA index
uint64_t g_newest_measured = 0;
int g_period = 0;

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

bool same_jitter(const Jitter &a, const Jitter &b)
{
	return std::fabs(a.x - b.x) < 1e-5f && std::fabs(a.y - b.y) < 1e-5f;
}

void find_period()
{
	for (int period = 1; period <= kMaxPeriod; ++period)
	{
		if (g_newest_measured < static_cast<uint64_t>(period * 3))
			break;
		bool match = true;
		for (int i = 0; i < period * 2 && match; ++i)
		{
			const uint64_t index = g_newest_measured - i;
			const Jitter &a = g_history[index % 256];
			const Jitter &b = g_history[(index - period) % 256];
			match = a.valid && b.valid && a.index == index && b.index == index - period && same_jitter(a, b);
		}
		if (match)
		{
			if (period != g_logged_period)
				log_line("jitter period locked: %d", period);
			g_logged_period = period;
			g_period = period;
			return;
		}
	}
	g_period = 0;
}

// Reading the current frame's constants would stall the GPU. The jitter sequence
// repeats, so measurements are read back late and the current value is predicted.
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

		Jitter value = { 0, 0, slot.index, false };
		value.valid = jitter_from_matrices(constants + 48, constants + 32, value.x, value.y);
		g_history[slot.index % 256] = value;
		if (slot.index > g_newest_measured)
			g_newest_measured = slot.index;

		if (g_logged_constants < 24)
		{
			++g_logged_constants;
			log_line("constants #%llu exposure=%g jitter_ndc=(%.7f, %.7f) valid=%d", slot.index, constants[8], value.x, value.y, value.valid);
			if (g_logged_constants <= 2)
				for (int row = 0; row < static_cast<int>(kTaaConstantsSize / 16); ++row)
					log_line("  c%d %.9g %.9g %.9g %.9g", row, constants[row * 4], constants[row * 4 + 1], constants[row * 4 + 2], constants[row * 4 + 3]);
		}
	}
	find_period();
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
void predicted_jitter(float &x, float &y)
{
	x = y = 0.0f;
	if (g_period == 0 || g_jitter_mode == 4)
		return;
	const uint64_t back = (g_taa_index - g_newest_measured + g_period - 1) / g_period * g_period;
	const Jitter &value = g_history[(g_taa_index - back) % 256];
	if (!value.valid)
		return;
	x = value.x * g_width * 0.5f;
	y = -value.y * g_height * 0.5f;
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
	context->Dispatch((g_width + 7) / 8, (g_height + 7) / 8, 1);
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

bool create_feature(ID3D11DeviceContext *context, UINT width, UINT height)
{
	if (g_feature != nullptr)
		NVSDK_NGX_D3D11_ReleaseFeature(g_feature);
	g_feature = nullptr;

	NVSDK_NGX_DLSS_Create_Params create = {};
	create.Feature.InWidth = create.Feature.InTargetWidth = width;
	create.Feature.InHeight = create.Feature.InTargetHeight = height;
	create.Feature.InPerfQualityValue = NVSDK_NGX_PerfQuality_Value_DLAA;
	create.InFeatureCreateFlags =
		NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
		NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
		NVSDK_NGX_DLSS_Feature_Flags_DepthInverted |
		NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;

	const NVSDK_NGX_Result result = NGX_D3D11_CREATE_DLSS_EXT(context, &g_feature, g_params, &create);
	log_line("DLAA create %ux%u result=0x%08x", width, height, result);
	g_width = width;
	g_height = height;
	g_reset = true;
	g_ngx_failed = NVSDK_NGX_FAILED(result);
	return !g_ngx_failed;
}

// Returns true when DLSS wrote the output and the game's dispatch must be skipped.
bool run_dlaa(ID3D11DeviceContext1 *context)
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

		ID3DDeviceContextState *previous = nullptr;
		context->SwapDeviceContextState(g_clean_state, &previous);

		if ((g_feature != nullptr && desc.Width == g_width && desc.Height == g_height) ||
			create_feature(context, desc.Width, desc.Height))
		{
			NVSDK_NGX_D3D11_DLSS_Eval_Params eval = {};
			eval.Feature.pInColor = color;
			D3D11_TEXTURE2D_DESC output_desc;
			static_cast<ID3D11Texture2D *>(output)->GetDesc(&output_desc);
			const bool sharpening = g_sharpness > 0.0f && prepare_sharpen(output_desc);
			eval.Feature.pInOutput = sharpening ? g_unsharpened : output;
			eval.pInDepth = depth;
			eval.pInMotionVectors = velocity;
			eval.InRenderSubrectDimensions.Width = g_width;
			eval.InRenderSubrectDimensions.Height = g_height;
			eval.InMVScaleX = -0.5f * g_width;
			eval.InMVScaleY = 0.5f * g_height;
			predicted_jitter(eval.InJitterOffsetX, eval.InJitterOffsetY);
			eval.InReset = g_reset || g_frame > g_last_eval_frame + 1;

			const NVSDK_NGX_Result result = NGX_D3D11_EVALUATE_DLSS_EXT(context, g_feature, g_params, &eval);
			done = NVSDK_NGX_SUCCEED(result);
			if (done && sharpening)
				sharpen(context, uavs[2]);
			g_jitter_x = eval.InJitterOffsetX;
			g_jitter_y = eval.InJitterOffsetY;
			static int logged = 0;
			if (logged < 5 || (!done && logged < 20))
			{
				++logged;
				log_line("evaluate result=0x%08x jitter=(%.3f, %.3f) reset=%d", result, eval.InJitterOffsetX, eval.InJitterOffsetY, eval.InReset);
			}
			g_reset = false;
			g_last_eval_frame = g_frame;
		}

		context->SwapDeviceContextState(previous, nullptr);
		release(previous);
	}

	release(depth);
	release(velocity);
	release(color);
	release(output);
	for (auto *&view : srvs) release(view);
	for (auto *&view : uavs) release(view);
	return done;
}

bool on_dispatch(command_list *cmd_list, uint32_t, uint32_t, uint32_t)
{
	auto *context = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());

	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_taa_shaders.empty())
		return false;

	ID3D11ComputeShader *shader = nullptr;
	context->CSGetShader(&shader, nullptr, nullptr);
	if (shader == nullptr)
		return false;
	const bool is_taa = g_taa_shaders.count(reinterpret_cast<uint64_t>(shader)) != 0;
	shader->Release();
	if (!is_taa)
		return false;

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
		collect_readbacks(context);
		queue_readback(context1);
		if (g_enabled)
			skip = run_dlaa(context1);
	}
	context1->Release();
	return skip;
}

void on_init_pipeline(device *, pipeline_layout, uint32_t count, const pipeline_subobject *subobjects, pipeline handle)
{
	for (uint32_t i = 0; i < count; ++i)
	{
		if (subobjects[i].type != pipeline_subobject_type::compute_shader)
			continue;
		const auto *desc = static_cast<const shader_desc *>(subobjects[i].data);
		const uint8_t *bytes = static_cast<const uint8_t *>(desc->code);
		uint32_t hash = 2166136261u;
		for (size_t k = 0; k < desc->code_size; ++k)
			hash = (hash ^ bytes[k]) * 16777619u;
		if (hash == kTaaShaderHash)
		{
			const std::lock_guard<std::mutex> lock(g_mutex);
			g_taa_shaders.insert(handle.handle);
		}
	}
}

void on_destroy_pipeline(device *, pipeline handle)
{
	const std::lock_guard<std::mutex> lock(g_mutex);
	g_taa_shaders.erase(handle.handle);
}

void save_settings()
{
	reshade::set_config_value(nullptr, "NFS16DLAA", "Enabled", g_enabled);
	reshade::set_config_value(nullptr, "NFS16DLAA", "JitterMode", g_jitter_mode);
	reshade::set_config_value(nullptr, "NFS16DLAA", "Sharpness", g_sharpness);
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

void on_present(effect_runtime *)
{
	static bool f8_down = false, f9_down = false;
	const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
	const bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;

	const std::lock_guard<std::mutex> lock(g_mutex);
	++g_frame;
	if (f8 && !f8_down)
	{
		set_enabled(!g_enabled);
		save_settings();
		Beep(g_enabled ? 1200 : 500, 120);
	}
	if (f9 && !f9_down)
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
	const std::lock_guard<std::mutex> lock(g_mutex);

	bool enabled = g_enabled;
	if (ImGui::Checkbox("DLAA (F8), off = game TAA", &enabled))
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
	if (ImGui::SliderFloat("Sharpness", &g_sharpness, 0.0f, 1.0f, "%.2f"))
		save_settings();

	ImGui::Separator();
	if (g_frame > g_last_taa_frame + 5)
		ImGui::TextUnformatted("TAA pass not running. Set the game's anti-aliasing to TAA.");
	else if (g_ngx_failed)
		ImGui::TextUnformatted("DLSS failed to start, see nfs16dlaa.log.");
	else
	{
		ImGui::Text("Resolution: %u x %u", g_width, g_height);
		if (g_period != 0)
			ImGui::Text("Jitter: %+.3f, %+.3f px (sequence of %d)", g_jitter_x, g_jitter_y, g_period);
		else
			ImGui::TextUnformatted("Jitter: sequence not locked yet");
	}
}

void on_destroy_device(device *device)
{
	const std::lock_guard<std::mutex> lock(g_mutex);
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

extern "C" __declspec(dllexport) const char *NAME = "NFS16 DLAA";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "Replaces the in-game TAA with DLAA. F8 on/off, F9 jitter mode.";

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
		g_log = _wfopen((g_dir + L"\\nfs16dlaa.log").c_str(), L"w");

		reshade::get_config_value(nullptr, "NFS16DLAA", "Enabled", g_enabled);
		reshade::get_config_value(nullptr, "NFS16DLAA", "JitterMode", g_jitter_mode);
		reshade::get_config_value(nullptr, "NFS16DLAA", "Sharpness", g_sharpness);
		if (g_jitter_mode < 0 || g_jitter_mode >= kJitterModes)
			g_jitter_mode = 0;

		reshade::register_overlay("NFS16 DLAA", draw_settings);
		reshade::register_event<reshade::addon_event::init_pipeline>(on_init_pipeline);
		reshade::register_event<reshade::addon_event::destroy_pipeline>(on_destroy_pipeline);
		reshade::register_event<reshade::addon_event::dispatch>(on_dispatch);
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
