// Metadata/constant-buffer capture prototype, included by core.cpp. F11 records three frames to tew2capture\<n>\ next to the
// add-on: every draw and dispatch, bindings and constant buffers once per target set and pixel
// shader, the shaders used, and the screen sized inputs of the first frame's fullscreen passes.
namespace capture {

const tew2::Host *g_host = nullptr;
std::mutex g_mutex;
std::wstring g_capture_dir;
FILE *g_log = nullptr;
// Set while g_log is open, so idle hooks cost one load instead of a global lock.
std::atomic<bool> g_open{false};
size_t g_pending_bytes = 0;
constexpr size_t kPendingBudget = 64ull * 1024 * 1024;
size_t g_motion_bytes = 0;
uint32_t g_color_labels = 0;
bool g_color_capture = false;
bool g_hdr_capture = false;
bool g_temporal_capture = false;
bool g_temporal_full = false;
int g_color_frame_left = 0;
int g_motion_captured_left = 0;
constexpr size_t kMotionBudget = 96ull * 1024 * 1024;
int g_frames_left = 0;
bool g_key_down = true; // a key held across a reload is not a new press
bool g_hotkeys = true, g_requested = false;
uint32_t g_event = 0;
unsigned g_width = 0, g_height = 0;
std::string g_status = "No capture yet.";

struct PendingBuffer { ID3D11Buffer *staging; UINT size; uint32_t event; char stage; UINT slot; };
struct PendingTexture { ID3D11Texture2D *staging; uint32_t event; char label[24]; void *source; };
std::vector<PendingBuffer> g_buffers;
std::vector<PendingTexture> g_textures;
std::unordered_set<uint64_t> g_seen;
std::unordered_set<void *> g_dumped;
std::unordered_set<uint64_t> g_used_shaders;

uint32_t hash_of(ID3D11DeviceChild *shader)
{
	if (shader == nullptr)
		return 0;
	const std::lock_guard<std::mutex> lock(g_host->metadata->mutex);
	const auto it = g_host->metadata->shaders.find(reinterpret_cast<uint64_t>(shader));
	if (it == g_host->metadata->shaders.end())
		return 0;
	g_used_shaders.insert(it->first);
	return it->second.hash;
}

void queue_texture(ID3D11DeviceContext *ctx, ID3D11Resource *resource, const char *label, UINT slot)
{
	return; // First-pass mapping needs shaders and constants, not large texture readbacks.
	D3D11_RESOURCE_DIMENSION dimension;
	resource->GetType(&dimension);
	if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D || g_textures.size() >= 64)
		return;
	auto *texture = static_cast<ID3D11Texture2D *>(resource);
	D3D11_TEXTURE2D_DESC desc;
	texture->GetDesc(&desc);
	if (desc.Width < g_width / 2 || desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || !g_dumped.insert(resource).second)
		return;

	desc.MipLevels = 1;
	desc.Usage = D3D11_USAGE_STAGING;
	desc.BindFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	desc.MiscFlags = 0;
	ID3D11Device *device = nullptr;
	ctx->GetDevice(&device);
	PendingTexture pending = { nullptr, g_event, {}, resource };
	snprintf(pending.label, sizeof(pending.label), "%s%u", label, slot);
	if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &pending.staging)))
	{
		ctx->CopySubresourceRegion(pending.staging, 0, 0, 0, 0, texture, 0, nullptr);
		g_textures.push_back(pending);
	}
	device->Release();
}

// The add-on's own images in the first captured frame (its calls are not seen as game events).
void dump(ID3D11DeviceContext *ctx, ID3D11Resource *resource, const char *label)
{
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_log != nullptr && g_frames_left == 3)
		queue_texture(ctx, resource, label, 0);
}

void log_view(ID3D11DeviceContext *ctx, const char *label, UINT slot, ID3D11View *view, bool dump)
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
		fprintf(g_log, "    %s%u res=%p %ux%u fmt=%d mips=%u array=%u samples=%u\n",
			label, slot, resource, d.Width, d.Height, static_cast<int>(d.Format), d.MipLevels, d.ArraySize, d.SampleDesc.Count);
		if (dump)
			queue_texture(ctx, resource, label, slot);
	}
	else
		fprintf(g_log, "    %s%u res=%p dimension=%d\n", label, slot, resource, static_cast<int>(dimension));
	resource->Release();
}

void queue_constant_buffers(ID3D11DeviceContext *ctx, char stage)
{
	ID3D11Buffer *buffers[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT] = {};
	const UINT count = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
	if (stage == 'v') ctx->VSGetConstantBuffers(0, count, buffers);
	else if (stage == 'p') ctx->PSGetConstantBuffers(0, count, buffers);
	else ctx->CSGetConstantBuffers(0, count, buffers);

	ID3D11Device *device = nullptr;
	ctx->GetDevice(&device);
	for (UINT slot = 0; slot < count; ++slot)
	{
		if (buffers[slot] == nullptr)
			continue;
		D3D11_BUFFER_DESC desc;
		buffers[slot]->GetDesc(&desc);
		fprintf(g_log, "    %ccb%u res=%p size=%u usage=%d\n", stage, slot, buffers[slot], desc.ByteWidth, static_cast<int>(desc.Usage));
		D3D11_BUFFER_DESC staging_desc = {};
		staging_desc.ByteWidth = desc.ByteWidth;
		staging_desc.Usage = D3D11_USAGE_STAGING;
		staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ID3D11Buffer *staging = nullptr;
		if (desc.ByteWidth <= 65536 && g_buffers.size() < 4096 && g_pending_bytes + desc.ByteWidth <= kPendingBudget && SUCCEEDED(device->CreateBuffer(&staging_desc, nullptr, &staging)))
		{
			ctx->CopyResource(staging, buffers[slot]);
			g_buffers.push_back({ staging, desc.ByteWidth, g_event, stage, slot });
			g_pending_bytes += desc.ByteWidth;
		}
		buffers[slot]->Release();
	}
	device->Release();
}

void record_graphics(command_list *cmd_list, const char *kind, uint32_t vertices, uint32_t instances)
{
	if (!g_open.load(std::memory_order_acquire))
		return;
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_log == nullptr)
		return;
	++g_event;
	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());

	ID3D11RenderTargetView *rtvs[8] = {};
	ID3D11DepthStencilView *dsv = nullptr;
	ctx->OMGetRenderTargets(8, rtvs, &dsv);
	ID3D11VertexShader *vs = nullptr;
	ID3D11PixelShader *ps = nullptr;
	ctx->VSGetShader(&vs, nullptr, nullptr);
	ctx->PSGetShader(&ps, nullptr, nullptr);
	D3D11_VIEWPORT vp = {};
	UINT vp_count = 1;
	ctx->RSGetViewports(&vp_count, &vp);

	uint64_t targets = reinterpret_cast<uint64_t>(dsv);
	for (ID3D11RenderTargetView *rtv : rtvs)
		targets = targets * 1099511628211ull ^ reinterpret_cast<uint64_t>(rtv);
	const uint32_t vs_hash = hash_of(vs), ps_hash = hash_of(ps);
	const bool fullscreen = vertices <= 6 && instances <= 1;

	fprintf(g_log, "[%u] %s%s ctx=%p%s n=%u inst=%u vs=%08x ps=%08x targets=%08x vp=%g,%g,%gx%g\n",
		g_event, kind, fullscreen ? " FULLSCREEN" : "", ctx,
		ctx->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED ? " deferred" : "",
		vertices, instances, vs_hash, ps_hash, static_cast<uint32_t>(targets ^ targets >> 32),
		vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height);

	if (fullscreen || g_seen.insert(targets * 1099511628211ull ^ ps_hash).second)
	{
		const bool dump = fullscreen && g_frames_left == 3;
		for (UINT i = 0; i < 8; ++i)
			if (rtvs[i] != nullptr)
				log_view(ctx, "rt", i, rtvs[i], false);
		if (dsv != nullptr)
			log_view(ctx, "depth", 0, dsv, false);

		ID3D11ShaderResourceView *srvs[24] = {};
		ctx->PSGetShaderResources(0, 24, srvs);
		for (UINT i = 0; i < 24; ++i)
			if (srvs[i] != nullptr)
			{
				log_view(ctx, "t", i, srvs[i], dump);
				srvs[i]->Release();
			}

		ID3D11BlendState *blend = nullptr;
		float factor[4];
		UINT mask;
		ctx->OMGetBlendState(&blend, factor, &mask);
		if (blend != nullptr)
		{
			D3D11_BLEND_DESC d;
			blend->GetDesc(&d);
			fprintf(g_log, "    blend=%d src=%d dst=%d write=%x\n", d.RenderTarget[0].BlendEnable,
				d.RenderTarget[0].SrcBlend, d.RenderTarget[0].DestBlend, d.RenderTarget[0].RenderTargetWriteMask);
			blend->Release();
		}

		queue_constant_buffers(ctx, 'v');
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

bool on_draw(command_list *cmd_list, uint32_t vertices, uint32_t instances, uint32_t, uint32_t)
{
	record_graphics(cmd_list, "DRAW", vertices, instances);
	return false;
}

bool on_draw_indexed(command_list *cmd_list, uint32_t indices, uint32_t instances, uint32_t, int32_t, uint32_t)
{
	record_graphics(cmd_list, "INDEXED", indices, instances);
	return false;
}

bool on_indirect(command_list *cmd_list, indirect_command, resource, uint64_t, uint32_t, uint32_t)
{
	record_graphics(cmd_list, "INDIRECT", 0, 0);
	return false;
}

bool on_dispatch(command_list *cmd_list, uint32_t x, uint32_t y, uint32_t z)
{
	if (!g_open.load(std::memory_order_acquire))
		return false;
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_log == nullptr)
		return false;
	++g_event;
	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());
	ID3D11ComputeShader *cs = nullptr;
	ctx->CSGetShader(&cs, nullptr, nullptr);
	fprintf(g_log, "[%u] DISPATCH ctx=%p groups=%ux%ux%u cs=%08x\n", g_event, ctx, x, y, z, hash_of(cs));
	if (cs != nullptr)
		cs->Release();

	ID3D11ShaderResourceView *srvs[24] = {};
	ctx->CSGetShaderResources(0, 24, srvs);
	for (UINT i = 0; i < 24; ++i)
		if (srvs[i] != nullptr)
		{
			log_view(ctx, "t", i, srvs[i], g_frames_left == 3);
			srvs[i]->Release();
		}
	ID3D11UnorderedAccessView *uavs[8] = {};
	ctx->CSGetUnorderedAccessViews(0, 8, uavs);
	for (UINT i = 0; i < 8; ++i)
		if (uavs[i] != nullptr)
		{
			log_view(ctx, "u", i, uavs[i], false);
			uavs[i]->Release();
		}
	queue_constant_buffers(ctx, 'c');
	return false;
}

void log_pair(const char *what, resource source, resource dest)
{
	if (!g_open.load(std::memory_order_acquire))
		return;
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_log != nullptr)
		fprintf(g_log, "[%u] %s source=%p dest=%p\n", ++g_event, what,
			reinterpret_cast<void *>(source.handle), reinterpret_cast<void *>(dest.handle));
}

bool on_copy_resource(command_list *, resource source, resource dest) { log_pair("COPY", source, dest); return false; }
bool on_copy_texture(command_list *, resource source, uint32_t, const subresource_box *, resource dest, uint32_t,
	const subresource_box *, filter_mode) { log_pair("COPYREGION", source, dest); return false; }
bool on_resolve(command_list *, resource source, uint32_t, const subresource_box *, resource dest, uint32_t,
	uint32_t, uint32_t, uint32_t, format) { log_pair("RESOLVE", source, dest); return false; }

bool on_clear_target(command_list *, resource_view view, const float color[4], uint32_t, const rect *)
{
	if (!g_open.load(std::memory_order_acquire))
		return false;
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_log != nullptr)
		fprintf(g_log, "[%u] CLEAR rtv=%p %g %g %g %g\n", ++g_event, reinterpret_cast<void *>(view.handle),
			color[0], color[1], color[2], color[3]);
	return false;
}

bool on_clear_depth(command_list *, resource_view view, const float *depth, const uint8_t *, uint32_t, const rect *)
{
	if (!g_open.load(std::memory_order_acquire))
		return false;
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_log != nullptr)
		fprintf(g_log, "[%u] CLEARDEPTH dsv=%p depth=%g\n", ++g_event, reinterpret_cast<void *>(view.handle),
			depth != nullptr ? *depth : -1.0f);
	return false;
}

void release_pending()
{
	for (const PendingBuffer &pending : g_buffers)
		pending.staging->Release();
	g_buffers.clear();
	g_pending_bytes = 0;
	for (const PendingTexture &pending : g_textures)
		pending.staging->Release();
	g_textures.clear();
	g_motion_bytes = 0;
	g_color_labels = 0;
	g_color_capture = false;
	g_hdr_capture = false;
	g_temporal_capture = false;
	g_temporal_full = false;
	g_color_frame_left = 0;
}

// Shares the motion staging budget. First-frame colour evidence, or three
// central-half opaque input/output pairs for temporal analysis. HDR focus crops
// every native-sized texture and also runs with DLAA off. A capture chooses
// colour or motion, never both. Caller holds g_mutex.
void queue_color(ID3D11DeviceContext *ctx, ID3D11View *view, uint32_t bit, const char *label)
{
	const bool temporal = g_temporal_capture && (bit == 1 || bit == 8 || (g_temporal_full && (bit == 32 || bit == 1024 || bit == 2048 || bit == 4096 || bit == 8192)));
	if (!g_log || (!temporal && g_frames_left != 3) || !view) return;
	if (temporal && g_color_frame_left != g_frames_left) {
		g_color_labels &= ~(1u|8u|32u|1024u|2048u|4096u|8192u); g_color_frame_left = g_frames_left;
	}
	if (g_color_labels & bit) return;
	ID3D11Resource *resource = nullptr;
	view->GetResource(&resource);
	ID3D11Texture2D *source = nullptr;
	resource->QueryInterface(&source);
	resource->Release();
	if (!source) return;
	D3D11_TEXTURE2D_DESC desc{};
	source->GetDesc(&desc);
	D3D11_BOX region{};
	const bool cropped = (temporal && !g_temporal_full) || (g_hdr_capture && desc.Width == g_width && desc.Height == g_height);
	if (cropped) {
		const UINT cropped = desc.Width/2;
		region.left = (desc.Width-cropped)/2; region.right = region.left+cropped;
		region.bottom = desc.Height; region.back = 1;
		desc.Width = cropped;
	}
	const size_t pixel_size = desc.Format == DXGI_FORMAT_R8_UNORM ? 1 : desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 :
		(desc.Format == DXGI_FORMAT_R11G11B10_FLOAT || desc.Format == DXGI_FORMAT_R16G16_FLOAT || desc.Format == DXGI_FORMAT_R32_FLOAT) ? 4 : 0;
	const size_t bytes = size_t(desc.Width) * desc.Height * pixel_size;
	if (!pixel_size || desc.MipLevels != 1 || desc.ArraySize != 1 || desc.SampleDesc.Count != 1 ||
		bytes > kMotionBudget - g_motion_bytes) { source->Release(); return; }
	desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.MiscFlags = 0;
	ID3D11Device *device = nullptr;
	ctx->GetDevice(&device);
	PendingTexture pending{nullptr, g_event, {}, source};
	snprintf(pending.label, sizeof(pending.label), "%s", label);
	if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &pending.staging)))
	{
		if (cropped) ctx->CopySubresourceRegion(pending.staging,0,0,0,0,source,0,&region);
		else ctx->CopyResource(pending.staging, source);
		g_textures.push_back(pending);
		g_motion_bytes += bytes;
		g_color_labels |= bit;
		fprintf(g_log, "COLOR_CAPTURE label=%s bytes=%zu total=%zu budget=%zu\n", label, bytes, g_motion_bytes, kMotionBudget);
		if (cropped) fprintf(g_log,temporal ? "TEMPORAL_ROI label=%s frames_left=%d x=%u y=0 width=%u height=%u\n" : "HDR_ROI label=%s frames_left=%d x=%u y=0 width=%u height=%u\n",
			label,g_frames_left,region.left,desc.Width,desc.Height);
	}
	device->Release(); source->Release();
}

// Only the identified TAA pass's completed motion target, once per captured frame.
// Caller holds g_mutex. No unrelated texture exports are enabled.
void queue_native_motion(ID3D11DeviceContext *ctx, ID3D11Texture2D *source)
{
	if (!g_log || g_color_capture || g_frames_left == g_motion_captured_left) return;
	D3D11_TEXTURE2D_DESC desc{};
	source->GetDesc(&desc);
	const size_t bytes = size_t(desc.Width) * desc.Height * 8;
	if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || desc.MipLevels != 1 ||
		desc.ArraySize != 1 || desc.SampleDesc.Count != 1 || bytes > kMotionBudget - g_motion_bytes) return;
	desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.MiscFlags = 0;
	ID3D11Device *device = nullptr;
	ctx->GetDevice(&device);
	PendingTexture pending{nullptr, g_event, "motion", source};
	if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &pending.staging)))
	{
		ctx->CopyResource(pending.staging, source);
		g_textures.push_back(pending);
		g_motion_bytes += bytes;
		g_motion_captured_left = g_frames_left;
	}
	device->Release();
}

void write_capture(ID3D11DeviceContext *immediate)
{
	for (const PendingBuffer &pending : g_buffers)
	{
		D3D11_MAPPED_SUBRESOURCE mapped;
		if (SUCCEEDED(immediate->Map(pending.staging, 0, D3D11_MAP_READ, 0, &mapped)))
		{
			const float *values = static_cast<const float *>(mapped.pData);
			fprintf(g_log, "CB event=%u stage=%c slot=%u\n", pending.event, pending.stage, pending.slot);
			for (UINT i = 0; i + 4 <= pending.size / 4; i += 4)
				fprintf(g_log, "  c%u %.9g %.9g %.9g %.9g\n", i / 4, values[i], values[i + 1], values[i + 2], values[i + 3]);
			immediate->Unmap(pending.staging, 0);
		}
	}
	// Raw rows including the pitch padding; the name carries what is needed to read them.
	for (const PendingTexture &pending : g_textures)
	{
		D3D11_TEXTURE2D_DESC d;
		pending.staging->GetDesc(&d);
		D3D11_MAPPED_SUBRESOURCE mapped;
		if (FAILED(immediate->Map(pending.staging, 0, D3D11_MAP_READ, 0, &mapped)))
			continue;
		wchar_t name[160];
		swprintf(name, 160, L"\\%04u_%hs_%p_%ux%u_f%d_p%u.raw", pending.event, pending.label, pending.source,
			d.Width, d.Height, static_cast<int>(d.Format), mapped.RowPitch);
		if (FILE *f = _wfopen((g_capture_dir + name).c_str(), L"wb"))
		{
			fwrite(mapped.pData, 1, static_cast<size_t>(mapped.RowPitch) * d.Height, f);
			fclose(f);
		}
		immediate->Unmap(pending.staging, 0);
	}
	release_pending();

	const std::lock_guard<std::mutex> lock(g_host->metadata->mutex);
	for (const uint64_t handle : g_used_shaders)
	{
		const auto it = g_host->metadata->shaders.find(handle);
		if (it == g_host->metadata->shaders.end())
			continue;
		wchar_t name[64];
		swprintf(name, 64, L"\\%cs_%08x.cso", it->second.stage, it->second.hash);
		if (FILE *f = _wfopen((g_capture_dir + name).c_str(), L"wb"))
		{
			fwrite(it->second.bytes.data(), 1, it->second.bytes.size(), f);
			fclose(f);
		}
	}
}

void start_capture(effect_runtime *runtime)
{
	MEMORYSTATUSEX memory{sizeof(memory)};
	if (!GlobalMemoryStatusEx(&memory) || memory.ullAvailPhys < 2ull * 1024 * 1024 * 1024 ||
		memory.ullAvailPageFile < 2ull * 1024 * 1024 * 1024)
	{
		g_status = "Capture deferred: less than 2 GiB available RAM/commit.";
		return;
	}
	const std::wstring root = std::wstring(g_host->dir) + L"\\tew2capture";
	CreateDirectoryW(root.c_str(), nullptr);
	int index = 0;
	do g_capture_dir = root + L"\\" + std::to_wstring(index++);
	while (!CreateDirectoryW(g_capture_dir.c_str(), nullptr) && GetLastError() == ERROR_ALREADY_EXISTS);
	g_log = _wfopen((g_capture_dir + L"\\events.txt").c_str(), L"w");
	g_open.store(g_log != nullptr, std::memory_order_release);
	if (g_log == nullptr)
	{
		g_status = "Could not create the capture folder.";
		return;
	}
	runtime->get_screenshot_width_and_height(&g_width, &g_height);
	fprintf(g_log, "SCREEN %ux%u\nCAPTURE textures=focused constant_buffer_budget=67108864 texture_budget=100663296\n", g_width, g_height);
	g_frames_left = 3;
	g_motion_captured_left = 0;
	g_event = 0;
	g_seen.clear();
	g_dumped.clear();
	g_used_shaders.clear();
	g_status = "Capturing...";
}

void on_present(effect_runtime *runtime)
{
	const bool down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
	const bool pressed = g_hotkeys && down && !g_key_down;
	g_key_down = down;

	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_log == nullptr)
	{
		if (pressed || g_requested)
			start_capture(runtime);
		g_requested = false;
		return;
	}
	if (--g_frames_left > 0)
	{
		fprintf(g_log, "=== PRESENT ===\n");
		g_seen.clear();
		return;
	}
	auto *device = reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native());
	ID3D11DeviceContext *immediate = nullptr;
	device->GetImmediateContext(&immediate);
	write_capture(immediate);
	immediate->Release();
	fclose(g_log);
	g_log = nullptr;
	g_open.store(false, std::memory_order_release);
	g_status = "Capture written to tew2capture next to the game.";
	reshade::log::message(reshade::log::level::info, "tew2dlss: capture written");
}

void drop_capture()
{
	const std::lock_guard<std::mutex> lock(g_mutex);
	release_pending();
	if (g_log != nullptr)
		fclose(g_log);
	g_log = nullptr;
	g_open.store(false, std::memory_order_release);
}

void on_destroy_device(device *) { drop_capture(); }

}
