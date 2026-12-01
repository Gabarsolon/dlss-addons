// Perspective scenes without the regular motion/TAA draws still bind a current
// camera, previous projection and linear view depth at the FXAA stage.
const char kCinematicDepthSource[] = R"(
cbuffer Projection : register(b0) { float A; float B; float2 Padding; };
Texture2D<float> LinearDepth : register(t0);
RWTexture2D<float> DeviceDepth : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w, h; DeviceDepth.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    float z = LinearDepth.Load(int3(id.xy, 0));
    DeviceDepth[id.xy] = isfinite(z) && z > 0 ? saturate(B / z - A) : 0;
}
)";
ID3D11ComputeShader *g_cine_depth_shader = nullptr;
ID3D11Buffer *g_cine_depth_constants = nullptr;
ID3D11Texture2D *g_cine_depth = nullptr;
ID3D11ShaderResourceView *g_cine_depth_srv = nullptr;
ID3D11UnorderedAccessView *g_cine_depth_uav = nullptr;
UINT g_cine_width = 0, g_cine_height = 0;
float g_cine_previous[164] = {};
uint64_t g_cine_previous_frame = ~0ull;

bool cinematic_resolve(ID3D11DeviceContext *context)
{
	if (g_device == nullptr || g_temporal_seen == 0 || g_temporal_seen + 1 >= g_frame) return false;
	ID3D11Buffer *camera = nullptr, *temporal = nullptr;
	ID3D11ShaderResourceView *linear = nullptr;
	context->PSGetConstantBuffers(2, 1, &camera);
	context->PSGetConstantBuffers(7, 1, &temporal);
	context->PSGetShaderResources(2, 1, &linear);
	bool done = false;
	do
	{
		if (camera == nullptr || temporal == nullptr || linear == nullptr) break;
		RecordedConstants view = {}, previous = {};
		{
			const std::lock_guard<std::mutex> metadata(g_camera_uploads_mutex);
			const auto a = g_recorded_constants.find(reinterpret_cast<uint64_t>(camera));
			const auto b = g_recorded_constants.find(reinterpret_cast<uint64_t>(temporal));
			if (a == g_recorded_constants.end() || b == g_recorded_constants.end()) break;
			view = a->second; previous = b->second;
		}
		if (view.bytes != 656 || previous.bytes != 224 || view.frame != g_frame || previous.frame != g_frame) break;
		CameraUpload adjusted = {};
		const bool corrected = camera_upload(reinterpret_cast<uint64_t>(camera), adjusted) &&
			adjusted.frame == g_frame && adjusted.corrected && adjusted.projection;
		const float *v = corrected ? adjusted.original : view.values;
		bool finite = true;
		for (unsigned i = 40; i < 124; ++i) finite &= std::isfinite(v[i]);
		for (unsigned i = 32; i < 48; ++i) finite &= std::isfinite(previous.values[i]);
		const float previous_forward = previous.values[44] * previous.values[44] +
			previous.values[45] * previous.values[45] + previous.values[46] * previous.values[46];
		if (!finite || !std::isfinite(v[128]) || !std::isfinite(v[129]) ||
			!std::isfinite(previous_forward) || previous_forward < 0.9f || previous_forward > 1.1f ||
			v[40] <= 0 || v[45] <= 0 || std::fabs(v[54] + 1) > 0.001f || std::fabs(v[55]) > 0.001f ||
			std::fabs(v[42]) > 1e-6f || std::fabs(v[46]) > 1e-6f ||
			std::fabs(previous.values[49]) > 1e-6f || std::fabs(previous.values[50]) > 1e-6f ||
			v[50] < 0 || v[50] > 0.01f || v[51] <= 0 || v[51] > 2) break;
		D3D11_SHADER_RESOURCE_VIEW_DESC resource_view;
		linear->GetDesc(&resource_view);
		if (resource_view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || resource_view.Format != DXGI_FORMAT_R32_FLOAT ||
			resource_view.Texture2D.MostDetailedMip != 0) break;
		ID3D11Resource *resource = nullptr;
		linear->GetResource(&resource);
		D3D11_TEXTURE2D_DESC desc;
		static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
		release(resource);
		if (desc.Format != DXGI_FORMAT_R32_FLOAT || desc.SampleDesc.Count != 1 || desc.ArraySize != 1 ||
			(desc.BindFlags & D3D11_BIND_DEPTH_STENCIL) || desc.Width != g_fxaa_width || desc.Height != g_fxaa_height ||
			std::fabs(v[128] * desc.Width - 1) > 0.01f || std::fabs(v[129] * desc.Height - 1) > 0.01f) break;
		if (g_cine_depth_shader == nullptr)
		{
			ID3DBlob *code = nullptr;
			if (FAILED(D3DCompile(kCinematicDepthSource, sizeof(kCinematicDepthSource), nullptr, nullptr, nullptr,
				"main", "cs_5_0", 0, 0, &code, nullptr))) break;
			const HRESULT hr = g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_cine_depth_shader);
			release(code); if (FAILED(hr)) break;
		}
		if (g_cine_depth_constants == nullptr)
		{
			D3D11_BUFFER_DESC cb = {}; cb.ByteWidth = 16; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			if (FAILED(g_device->CreateBuffer(&cb, nullptr, &g_cine_depth_constants))) break;
		}
		if (g_cine_width != desc.Width || g_cine_height != desc.Height || g_cine_depth_uav == nullptr)
		{
			release(g_cine_depth_uav); release(g_cine_depth_srv); release(g_cine_depth);
			desc.MipLevels = 1; desc.Usage = D3D11_USAGE_DEFAULT; desc.CPUAccessFlags = desc.MiscFlags = 0;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_cine_depth)) ||
				FAILED(g_device->CreateShaderResourceView(g_cine_depth, nullptr, &g_cine_depth_srv)) ||
				FAILED(g_device->CreateUnorderedAccessView(g_cine_depth, nullptr, &g_cine_depth_uav))) break;
			g_cine_width = desc.Width; g_cine_height = desc.Height;
		}
		{
			CleanState clean(context); if (clean.context == nullptr) break;
			const float parameters[4] = { v[50], v[51], 0, 0 };
			context->UpdateSubresource(g_cine_depth_constants, 0, nullptr, parameters, 0, 0);
			context->CSSetShader(g_cine_depth_shader, nullptr, 0);
			context->CSSetConstantBuffers(0, 1, &g_cine_depth_constants);
			context->CSSetShaderResources(0, 1, &linear);
			context->CSSetUnorderedAccessViews(0, 1, &g_cine_depth_uav, nullptr);
			context->Dispatch((desc.Width + 7) / 8, (desc.Height + 7) / 8, 1);
		}
		{
			const std::lock_guard<std::mutex> lock(g_depth_mutex);
			if (g_pass_copy == nullptr)
			{
				D3D11_BUFFER_DESC cb = {}; cb.ByteWidth = 656; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				if (FAILED(g_device->CreateBuffer(&cb, nullptr, &g_pass_copy))) break;
			}
			context->CopyResource(g_pass_copy, camera);
			release(g_depth_srv); g_depth_srv = g_cine_depth_srv; g_depth_srv->AddRef();
			g_depth_frame = g_frame;
			g_uploaded_motion_shift[0] = corrected ? adjusted.extra_x : 0;
			g_uploaded_motion_shift[1] = corrected ? adjusted.extra_y : 0;
			g_uploaded_motion_projection = true;
		}
		const bool was_active = g_cinematic_active.exchange(true);
		if (!was_active)
		{
			g_camera_reset_frame.store(g_frame);
			log_line("cinematic resolve: active at %ux%u; linear depth and fresh camera constants", desc.Width, desc.Height);
		}
		if (g_cine_previous_frame + 1 == g_frame)
		{
			float moved = 0, direction = 0;
			for (unsigned i = 0; i < 3; ++i)
			{
				const float delta = v[i] - g_cine_previous[i]; moved += delta * delta;
				direction += v[10 + 4 * i] * g_cine_previous[10 + 4 * i];
			}
			if (moved > 25 || direction < 0.8f || v[45] > g_cine_previous[45] * 1.2f ||
				v[45] < g_cine_previous[45] / 1.2f || v[51] > g_cine_previous[51] * 2 || v[51] < g_cine_previous[51] / 2)
				g_camera_reset_frame.store(g_frame);
		}
		std::memcpy(g_cine_previous, v, sizeof(g_cine_previous));
		g_cine_previous_frame = g_frame;
		g_depth_known = g_inverted = true;
		g_fxaa_frame = g_frame;
		done = run(context, true);
		if (done) g_cinematic_seen.store(g_frame);
		else if (!was_active) g_cinematic_active.store(false);
	} while (false);
	release(linear); release(camera); release(temporal);
	return done;
}

void stop_cinematic_resolve()
{
	release(g_cine_depth_shader); release(g_cine_depth_constants);
	release(g_cine_depth_uav); release(g_cine_depth_srv); release(g_cine_depth);
}
