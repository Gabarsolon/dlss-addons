// Resolution recovery: pulse the recognized adaptation pass's reset flag.
// Included inside core.cpp's anonymous namespace, after CleanState is defined.
// The game's pass updates its own persistent exposure/velocity state afterward.
const char kExposureResetSource[] = R"(
cbuffer Original : register(b0) { float4 Values[36]; };
cbuffer Recovery : register(b1) { uint ForceReset; uint3 Padding; };
struct ExposureHistory {
    float exposure, velocity, target, luminance, histogram, centerEV, averageEV, unused0, unused1;
};
Texture2D<float4> Meter : register(t0);
StructuredBuffer<ExposureHistory> History : register(t1);
SamplerState MeterSampler : register(s0);
RWStructuredBuffer<float4> Copy : register(u0);
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint count, stride; Copy.GetDimensions(count, stride);
    if (id.x >= count) return;
    float4 value = Values[id.x];
    if (id.x == 0) {
        ExposureHistory history = History[0];
        bool bad = !isfinite(history.exposure) || history.exposure <= 0 ||
                   !isfinite(history.velocity) || !isfinite(history.target) || history.target <= 0;
        float4 meter = Meter.SampleLevel(MeterSampler, float2(0.5, 0.5), 10);
        float logLuminance = meter.x / meter.w;
        bool validMeter = isfinite(meter.x) && isfinite(meter.w) && meter.w > 0 && isfinite(logLuminance) &&
                          all(isfinite(Values[0].zw)) && Values[0].z <= Values[0].w;
        // Keep the game's target calculation and all healthy feedback. An
        // invalid/missing meter is not a reason to reset adaptation to it.
        if (validMeter && (ForceReset != 0 || bad)) value.y = 0;
    }
    Copy[id.x] = value;
}
)";

ID3D11ComputeShader *g_exposure_reset_shader = nullptr;
ID3D11Buffer *g_exposure_reset_copy = nullptr, *g_exposure_reset_constants = nullptr;
ID3D11UnorderedAccessView *g_exposure_reset_uav = nullptr;
ID3D11Buffer *g_exposure_reset_original = nullptr;
ID3D11Buffer *g_exposure_reset_options = nullptr;
ID3D11ShaderResourceView *g_exposure_history_view = nullptr;
uint64_t g_exposure_history_resource = 0;
std::atomic<unsigned long long> g_exposure_guard_until{0};
UINT g_exposure_reset_bytes = 0;
bool g_exposure_reset_requested = false;
unsigned long long g_exposure_reset_at = 0;
ID3D11Buffer *g_exposure_state_staging = nullptr;
bool g_exposure_state_pending = false;
unsigned long long g_exposure_probe_until = 0, g_exposure_probe_sample = 0;
uint64_t g_exposure_probe_frame = 0;
struct ExposureTransition
{
	int width = 0, height = 0;
	unsigned long long committed_ms = 0;
	bool pending = false;
	uint64_t observed_frame = ~0ull;
	unsigned long long observed_ms = 0;
	uint64_t last_observed_frame = ~0ull;
	unsigned observed_frames = 0;
};
ExposureTransition g_exposure_transition;

void observe_exposure_targets(ExposureTransition &transition, unsigned long long now,
	uint64_t frame, uint64_t observed_frame, UINT width, UINT height)
{
	if (observed_frame == ~0ull || observed_frame > frame ||
		frame - observed_frame > 1 || transition.width != static_cast<int>(width) ||
		transition.height != static_cast<int>(height)) return;
	if (transition.last_observed_frame != ~0ull && observed_frame <= transition.last_observed_frame) return;
	if (transition.observed_frame == ~0ull || observed_frame - transition.last_observed_frame > 2)
	{
		transition.observed_frame = observed_frame;
		transition.observed_ms = now;
		transition.observed_frames = 0;
	}
	transition.last_observed_frame = observed_frame;
	if (transition.observed_frames < 75) ++transition.observed_frames;
}

bool lighting_warmup_ready(const ExposureTransition &transition, unsigned long long now,
	uint64_t frame, int width, int height)
{
	return transition.width == width && transition.height == height && transition.observed_frame != ~0ull &&
		transition.observed_frames >= 75 && frame >= transition.last_observed_frame && frame - transition.last_observed_frame <= 1 &&
		now >= transition.observed_ms && now - transition.observed_ms >= 2500;
}

bool exposure_transition_ready(const ExposureTransition &transition, unsigned long long now,
	uint64_t frame, uint64_t observed_frame, UINT observed_width, UINT observed_height, int width, int height)
{
	return transition.pending && now >= transition.committed_ms + 500 && observed_frame != ~0ull &&
		observed_frame <= frame && frame - observed_frame <= 1 &&
		transition.width == width && transition.height == height &&
		observed_width == static_cast<UINT>(width) && observed_height == static_cast<UINT>(height);
}

// Observe the game's persistent adaptation state without replacing its values.
// A frozen screen-level baseline cannot distinguish a camera/light change from
// damaged feedback. These bounded samples expose history, velocity and target.
#ifdef ACS_DEV
void probe_exposure_history(ID3D11DeviceContext *context)
{
	if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE || g_device == nullptr) return;
	const auto now = GetTickCount64();
	static unsigned long long looked = 0;
	if (now >= looked + 250)
	{
		looked = now;
		if (DeleteFileW((g_dir + L"\\run_exposure_probe").c_str()))
		{
			g_exposure_probe_until = now + 15000;
			log_line("exposure probe: observing adaptation history for 15 seconds");
		}
	}
	if (g_exposure_state_pending)
	{
		D3D11_MAPPED_SUBRESOURCE mapped = {};
		if (SUCCEEDED(context->Map(g_exposure_state_staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped)))
		{
			const float *v = static_cast<const float *>(mapped.pData);
			log_line("exposure state: frame=%llu exposure=%g velocity=%g target=%g luminance=%g center_ev=%g average_ev=%g",
				g_exposure_probe_frame, v[0], v[1], v[2], v[3], v[5], v[6]);
			context->Unmap(g_exposure_state_staging, 0);
			g_exposure_state_pending = false;
		}
	}
	if (now >= g_exposure_probe_until || now < g_exposure_probe_sample + 250 || g_exposure_state_pending) return;
	ID3D11UnorderedAccessView *view = nullptr;
	context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 1, 1, &view);
	if (view == nullptr) return;
	ID3D11Resource *resource = nullptr;
	view->GetResource(&resource);
	D3D11_RESOURCE_DIMENSION kind;
	resource->GetType(&kind);
	if (kind == D3D11_RESOURCE_DIMENSION_BUFFER)
	{
		auto *buffer = static_cast<ID3D11Buffer *>(resource);
		D3D11_BUFFER_DESC desc = {};
		buffer->GetDesc(&desc);
		if (desc.ByteWidth == 36 && desc.StructureByteStride == 36)
		{
			if (g_exposure_state_staging == nullptr)
			{
				desc.Usage = D3D11_USAGE_STAGING;
				desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				g_device->CreateBuffer(&desc, nullptr, &g_exposure_state_staging);
			}
			if (g_exposure_state_staging != nullptr)
			{
				context->CopyResource(g_exposure_state_staging, buffer);
				g_exposure_state_pending = true;
				g_exposure_probe_sample = now;
				g_exposure_probe_frame = g_frame;
			}
		}
	}
	release(resource);
	release(view);
}
#endif

void restore_exposure_constants(ID3D11DeviceContext *context)
{
	if (g_exposure_reset_original == nullptr) return;
	ID3D11Buffer *current = nullptr;
	context->PSGetConstantBuffers(5, 1, &current);
	if (current == g_exposure_reset_constants)
		context->PSSetConstantBuffers(5, 1, &g_exposure_reset_original);
	release(current);
	release(g_exposure_reset_original);
}

#ifdef ACS_DEV
void request_exposure_reset()
{
	static unsigned long long looked = 0;
	if (GetTickCount64() < looked + 250) return;
	looked = GetTickCount64();
	if (!DeleteFileW((g_dir + L"\\run_exposure_reset").c_str())) return;
	g_exposure_reset_requested = true;
	log_line("exposure reset: requested; waiting for the recognized adaptation pass");
}
#endif

void reset_exposure_history(ID3D11DeviceContext *context)
{
	if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
#ifdef ACS_DEV
	request_exposure_reset();
#endif
	const auto now = GetTickCount64();
	if ((!g_exposure_reset_requested && now >= g_exposure_guard_until.load()) || g_device == nullptr) return;
	ID3D11Buffer *original = nullptr;
	context->PSGetConstantBuffers(5, 1, &original);
	if (original == nullptr) return;
	ID3D11ShaderResourceView *meter = nullptr;
	ID3D11SamplerState *sampler = nullptr;
	ID3D11UnorderedAccessView *history = nullptr;
	ID3D11Resource *history_resource = nullptr;
	context->PSGetShaderResources(0, 1, &meter);
	context->PSGetSamplers(12, 1, &sampler);
	context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 1, 1, &history);
	do
	{
		if (meter == nullptr || sampler == nullptr || history == nullptr) break;
		D3D11_SHADER_RESOURCE_VIEW_DESC meter_desc = {};
		meter->GetDesc(&meter_desc);
		if (meter_desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) break;
		history->GetResource(&history_resource);
		D3D11_RESOURCE_DIMENSION kind;
		history_resource->GetType(&kind);
		if (kind != D3D11_RESOURCE_DIMENSION_BUFFER) break;
		D3D11_BUFFER_DESC history_desc = {};
		static_cast<ID3D11Buffer *>(history_resource)->GetDesc(&history_desc);
		if (history_desc.ByteWidth != 36 || history_desc.StructureByteStride != 36 ||
			(history_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0) break;
#ifdef ACS_DEV
		if (g_exposure_reset_requested)
		{
			ID3D11Resource *resource = nullptr;
			meter->GetResource(&resource);
			D3D11_TEXTURE2D_DESC source = {};
			static_cast<ID3D11Texture2D *>(resource)->GetDesc(&source);
			log_line("exposure recovery inputs: meter=%ux%u format=%u mips=%u first_mip=%u history=%p stride=%u",
				source.Width, source.Height, meter_desc.Format, source.MipLevels, meter_desc.Texture2D.MostDetailedMip,
				history_resource, history_desc.StructureByteStride);
			release(resource);
		}
#endif
		if (g_exposure_history_view == nullptr || g_exposure_history_resource != reinterpret_cast<uint64_t>(history_resource))
		{
			release(g_exposure_history_view);
			g_exposure_history_resource = 0;
			if (FAILED(g_device->CreateShaderResourceView(history_resource, nullptr, &g_exposure_history_view))) break;
			g_exposure_history_resource = reinterpret_cast<uint64_t>(history_resource);
		}
		D3D11_BUFFER_DESC desc;
		original->GetDesc(&desc);
		if (desc.ByteWidth < 544 || desc.ByteWidth > 576 || desc.ByteWidth % 16 != 0) break;
		if (g_exposure_reset_bytes != desc.ByteWidth || g_exposure_reset_uav == nullptr)
		{
			release(g_exposure_reset_uav);
			release(g_exposure_reset_copy);
			release(g_exposure_reset_constants);
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.CPUAccessFlags = 0;
			desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
			desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			desc.StructureByteStride = 16;
			if (FAILED(g_device->CreateBuffer(&desc, nullptr, &g_exposure_reset_copy)) ||
				FAILED(g_device->CreateUnorderedAccessView(g_exposure_reset_copy, nullptr, &g_exposure_reset_uav))) break;
			desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			desc.MiscFlags = desc.StructureByteStride = 0;
			if (FAILED(g_device->CreateBuffer(&desc, nullptr, &g_exposure_reset_constants))) break;
			g_exposure_reset_bytes = desc.ByteWidth;
		}
		if (g_exposure_reset_options == nullptr)
		{
			D3D11_BUFFER_DESC options = {};
			options.ByteWidth = 16; options.Usage = D3D11_USAGE_DEFAULT; options.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			if (FAILED(g_device->CreateBuffer(&options, nullptr, &g_exposure_reset_options))) break;
		}
		if (g_exposure_reset_shader == nullptr)
		{
			ID3DBlob *code = nullptr;
			if (FAILED(D3DCompile(kExposureResetSource, sizeof(kExposureResetSource), nullptr, nullptr, nullptr,
				"main", "cs_5_0", 0, 0, &code, nullptr))) break;
			const HRESULT result = g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
				&g_exposure_reset_shader);
			release(code);
			if (FAILED(result)) break;
		}
		{
			CleanState clean(context);
			if (clean.context == nullptr) break;
			context->CSSetShader(g_exposure_reset_shader, nullptr, 0);
			context->CSSetConstantBuffers(0, 1, &original);
			const UINT options[4] = { g_exposure_reset_requested ? 1u : 0u, 0, 0, 0 };
			context->UpdateSubresource(g_exposure_reset_options, 0, nullptr, options, 0, 0);
			context->CSSetConstantBuffers(1, 1, &g_exposure_reset_options);
			ID3D11ShaderResourceView *inputs[2] = { meter, g_exposure_history_view };
			context->CSSetShaderResources(0, 2, inputs);
			context->CSSetSamplers(0, 1, &sampler);
			context->CSSetUnorderedAccessViews(0, 1, &g_exposure_reset_uav, nullptr);
			context->Dispatch((desc.ByteWidth / 16 + 7) / 8, 1, 1);
			context->ClearState();
			context->CopyResource(g_exposure_reset_constants, g_exposure_reset_copy);
		}
		g_exposure_reset_original = original;
		original = nullptr; // held until the next immediate draw restores it
		context->PSSetConstantBuffers(5, 1, &g_exposure_reset_constants);
		if (g_exposure_reset_requested)
		{
			g_exposure_reset_requested = false;
			g_exposure_reset_at = now;
			g_exposure_guard_until.store(now + 5000);
#ifdef ACS_DEV
			g_exposure_probe_until = now + 5000;
#endif
			log_line("exposure recovery: valid-meter reset submitted at frame %llu, %u bytes; guarding feedback for 5 seconds",
				g_frame, g_exposure_reset_bytes);
		}
	} while (false);
	release(history_resource);
	release(history);
	release(sampler);
	release(meter);
	release(original);
}

void stop_exposure_reset()
{
	release(g_exposure_state_staging);
	release(g_exposure_history_view);
	g_exposure_history_resource = 0;
	release(g_exposure_reset_options);
	release(g_exposure_reset_original);
	release(g_exposure_reset_constants);
	release(g_exposure_reset_uav);
	release(g_exposure_reset_copy);
	release(g_exposure_reset_shader);
}
