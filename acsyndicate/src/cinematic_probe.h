// Development-only capture of the FXAA-stage inputs, even without a TAA resolve.
struct CinematicBuffer { ID3D11Buffer *staging; std::wstring name; UINT bytes; };
std::vector<CinematicBuffer> g_cinematic_buffers;
std::wstring g_cinematic_label;
bool g_cinematic_requested = false;
uint64_t g_cinematic_frame = 0;

void cinematic_buffer(ID3D11DeviceContext *context, ID3D11Device *device, ID3D11Buffer *source, const wchar_t *name)
{
	if (source == nullptr) return;
	D3D11_BUFFER_DESC desc;
	source->GetDesc(&desc);
	if (desc.ByteWidth == 0 || desc.ByteWidth > 65536) return;
	desc.Usage = D3D11_USAGE_STAGING;
	desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Buffer *staging = nullptr;
	if (FAILED(device->CreateBuffer(&desc, nullptr, &staging))) return;
	context->CopyResource(staging, source);
	g_cinematic_buffers.push_back({ staging, g_cinematic_label + L"_" + name, desc.ByteWidth });
}

void cinematic_texture(ID3D11DeviceContext *context, ID3D11Device *device, ID3D11Resource *source, const wchar_t *name)
{
	if (source == nullptr) return;
	D3D11_RESOURCE_DIMENSION kind;
	source->GetType(&kind);
	if (kind != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return;
	D3D11_TEXTURE2D_DESC desc;
	static_cast<ID3D11Texture2D *>(source)->GetDesc(&desc);
	if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.Width > 7680 || desc.Height > 4320) return;
	desc.Usage = D3D11_USAGE_STAGING;
	desc.BindFlags = desc.MiscFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Texture2D *staging = nullptr;
	if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return;
	context->CopyResource(staging, source);
	g_captured.push_back({ staging, g_cinematic_label + L"_" + name });
}

void stop_cinematic_probe()
{
	for (auto &entry : g_cinematic_buffers) release(entry.staging);
	g_cinematic_buffers.clear();
}

void cinematic_probe(ID3D11DeviceContext *context, uint32_t hash)
{
	static unsigned long long looked = 0;
	if (GetTickCount64() >= looked + 250)
	{
		looked = GetTickCount64();
		if (DeleteFileW((g_dir + L"\\run_cinematic_probe").c_str()))
		{
			g_cinematic_requested = true;
			log_line("cinematic probe: armed; waiting for FXAA-stage inputs");
		}
	}
	if (g_cinematic_frame != 0 && g_frame >= g_cinematic_frame + 2)
	{
		CreateDirectoryW((g_dir + L"\\capture").c_str(), nullptr);
		for (const auto &entry : g_cinematic_buffers)
		{
			D3D11_MAPPED_SUBRESOURCE mapped;
			if (FAILED(context->Map(entry.staging, 0, D3D11_MAP_READ, 0, &mapped))) continue;
			FILE *file = _wfopen((g_dir + L"\\capture\\" + entry.name + L".cb").c_str(), L"wb");
			if (file != nullptr) { fwrite(mapped.pData, 1, entry.bytes, file); fclose(file); }
			context->Unmap(entry.staging, 0);
		}
		stop_cinematic_probe();
		capture_write(context);
		log_line("cinematic probe: done %ls", g_cinematic_label.c_str());
		g_cinematic_frame = 0;
	}
	if (!g_cinematic_requested || g_cinematic_frame != 0 || hash != kFxaaHash || g_capture != 0 || g_picture_count != 0) return;
	g_cinematic_label = L"cinematic_" + std::to_wstring(GetTickCount64());
	g_cinematic_requested = false;
	g_cinematic_frame = g_frame;
	ID3D11Device *device = nullptr;
	context->GetDevice(&device);
	for (UINT slot = 0; slot < 14; ++slot)
	{
		ID3D11Buffer *buffer = nullptr;
		context->PSGetConstantBuffers(slot, 1, &buffer);
		const std::wstring name = L"ps_b" + std::to_wstring(slot);
		cinematic_buffer(context, device, buffer, name.c_str());
		release(buffer);
	}
	ID3D11Buffer *camera = nullptr;
	context->VSGetConstantBuffers(2, 1, &camera);
	cinematic_buffer(context, device, camera, L"vs_b2");
	release(camera);
	for (UINT slot = 0; slot < 8; ++slot)
	{
		ID3D11ShaderResourceView *view = nullptr;
		context->PSGetShaderResources(slot, 1, &view);
		if (view == nullptr) continue;
		ID3D11Resource *source = nullptr;
		view->GetResource(&source);
		const std::wstring name = L"ps_t" + std::to_wstring(slot);
		cinematic_texture(context, device, source, name.c_str());
		release(source);
		release(view);
	}
	{
		const std::lock_guard<std::mutex> lock(g_depth_mutex);
		cinematic_buffer(context, device, g_pass_copy, L"motion_camera");
		if (g_depth_srv != nullptr)
		{
			ID3D11Resource *depth = nullptr;
			g_depth_srv->GetResource(&depth);
			cinematic_texture(context, device, depth, L"depth");
			release(depth);
		}
	}
	release(device);
	log_line("cinematic probe: frame=%llu temporal=%llu depth=%llu evaluated=%llu, %ls",
		g_frame, g_temporal_seen.load(), g_depth_frame, g_last_eval, g_cinematic_label.c_str());
}
