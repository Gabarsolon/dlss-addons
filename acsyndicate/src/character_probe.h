// Development-only character-draw inventory. No game state is replaced.
// GPU buffer snapshots are copied on the recording context and read later on
// the immediate context after the captured command lists have been submitted.
std::mutex g_character_probe_mutex;
std::atomic<uint64_t> g_character_probe_first{ 0 }, g_character_probe_last{ 0 };
FILE *g_character_probe_log = nullptr;
std::wstring g_character_probe_path;
struct CharacterProbeCopy { ID3D11Buffer *staging; std::wstring name; UINT bytes; };
std::vector<CharacterProbeCopy> g_character_probe_copies;
std::unordered_map<uint64_t, unsigned> g_character_probe_resources;
unsigned g_character_probe_draws = 0;
size_t g_character_probe_bytes = 0;
std::unordered_map<uint64_t, ID3D11GeometryShader *> g_character_stream_shaders;
std::unordered_map<uint32_t, bool> g_character_probe_filters;
std::atomic<bool> g_character_probe_user_requested{ false };
bool g_character_probe_dynamic = false;
std::unordered_map<uint32_t, unsigned> g_character_probe_stages;
extern bool g_character_motion_capture;
extern std::atomic<bool> g_character_motion_enabled;
void arm_motion_probe()
{
	g_character_probe_user_requested.store(true);
	g_character_motion_capture = g_character_motion_enabled.load() && super_resolution() && !g_cinematic_active.load();
}
void record_character_probe_stage(uint32_t hash, uint64_t frame)
{
	const auto first = g_character_probe_first.load(std::memory_order_relaxed);
	if (t_character_replay || first == 0 || frame < first || frame > g_character_probe_last.load()) return;
	const std::lock_guard<std::mutex> lock(g_character_probe_mutex);
	++g_character_probe_stages[hash];
}
extern std::atomic<bool> g_character_motion_enabled;
void capture_character_motion(ID3D11DeviceContext *, uint32_t, ID3D11Buffer *, uint64_t);
void character_motion_control();


void character_probe_buffer(ID3D11DeviceContext *context, ID3D11Buffer *buffer, const wchar_t *label)
{
	if (buffer == nullptr || g_character_probe_copies.size() >= 16384) return;
	D3D11_BUFFER_DESC desc = {};
	buffer->GetDesc(&desc);
	if (desc.ByteWidth == 0 || desc.ByteWidth > 4 * 1024 * 1024 || g_character_probe_bytes + desc.ByteWidth > 128 * 1024 * 1024) return;
	desc.Usage = D3D11_USAGE_STAGING;
	desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Device *device = nullptr;
	context->GetDevice(&device);
	ID3D11Buffer *staging = nullptr;
	const auto result = device->CreateBuffer(&desc, nullptr, &staging);
	release(device);
	if (FAILED(result)) return;
	context->CopyResource(staging, buffer);
	g_character_probe_copies.push_back({ staging, std::to_wstring(g_character_probe_draws) + L"_" + label, desc.ByteWidth });
	g_character_probe_bytes += desc.ByteWidth;
}

void character_probe_positions(ID3D11DeviceContext *context, bool indexed, UINT count, UINT instances,
	UINT first, INT base, UINT first_instance, ID3D11Buffer *arguments, uint64_t argument_offset)
{
	if (g_character_probe_bytes + 1024 * 1024 > 128 * 1024 * 1024) return;
	ID3D11GeometryShader *geometry = nullptr;
	ID3D11HullShader *hull = nullptr;
	ID3D11DomainShader *domain = nullptr;
	ID3D11Buffer *streams[4] = {};
	context->GSGetShader(&geometry, nullptr, nullptr);
	context->HSGetShader(&hull, nullptr, nullptr);
	context->DSGetShader(&domain, nullptr, nullptr);
	context->SOGetTargets(4, streams);
	bool supported = geometry == nullptr && hull == nullptr && domain == nullptr;
	for (auto *&stream : streams) { supported &= stream == nullptr; release(stream); }
	release(geometry); release(hull); release(domain);
	D3D11_PRIMITIVE_TOPOLOGY topology;
	context->IAGetPrimitiveTopology(&topology);
	if (!supported || topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST || argument_offset > UINT_MAX) return;
	ID3D11Device *device = nullptr;
	context->GetDevice(&device);
	ID3D11VertexShader *vertex = nullptr;
	context->VSGetShader(&vertex, nullptr, nullptr);
	const auto vertex_id = reinterpret_cast<uint64_t>(vertex);
	ID3D11GeometryShader *stream_shader = nullptr;
	const auto existing = g_character_stream_shaders.find(vertex_id);
	if (existing != g_character_stream_shaders.end()) stream_shader = existing->second;
	else
	{
		const std::lock_guard<std::mutex> shaders(g_character_shaders_mutex);
		const auto original = g_character_shaders.find(vertex_id);
		if (original != g_character_shaders.end() && original->second.stage == 1)
		{
			// Use the original VS output signature so register placement and other
			// output semantics cannot mismatch a hand-written geometry shader.
			const D3D11_SO_DECLARATION_ENTRY output = { 0, "SV_Position", 0, 0, 4, 0 };
			const UINT stride = 16;
			if (SUCCEEDED(device->CreateGeometryShaderWithStreamOutput(original->second.bytes.data(), original->second.bytes.size(),
				&output, 1, &stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &stream_shader)))
				g_character_stream_shaders[vertex_id] = stream_shader;
		}
	}
	release(vertex);
	D3D11_BUFFER_DESC desc = {};
	desc.ByteWidth = 1024 * 1024;
	desc.BindFlags = D3D11_BIND_STREAM_OUTPUT;
	ID3D11Buffer *positions = nullptr;
	if (stream_shader != nullptr && SUCCEEDED(device->CreateBuffer(&desc, nullptr, &positions)))
	{
		ID3D11PixelShader *pixel = nullptr;
		ID3D11ClassInstance *classes[256] = {};
		UINT class_count = 256;
		context->PSGetShader(&pixel, classes, &class_count);
		const UINT offset = 0;
		t_character_replay = true;
		context->GSSetShader(stream_shader, nullptr, 0);
		context->PSSetShader(nullptr, nullptr, 0);
		context->SOSetTargets(1, &positions, &offset);
		if (arguments != nullptr)
		{
			if (indexed) context->DrawIndexedInstancedIndirect(arguments, UINT(argument_offset));
			else context->DrawInstancedIndirect(arguments, UINT(argument_offset));
		}
		else if (indexed) context->DrawIndexedInstanced(count, instances, first, base, first_instance);
		else context->DrawInstanced(count, instances, first, first_instance);
		context->SOSetTargets(0, nullptr, nullptr);
		context->GSSetShader(nullptr, nullptr, 0);
		context->PSSetShader(pixel, classes, class_count);
		t_character_replay = false;
		for (UINT i = 0; i < class_count; ++i) release(classes[i]);
		release(pixel);
		character_probe_buffer(context, positions, L"positions");
		fprintf(g_character_probe_log, " positions_capacity=%u", desc.ByteWidth / 16);
	}
	release(positions);
	release(device);
}

void character_probe_srv(ID3D11DeviceContext *context, UINT slot)
{
	ID3D11ShaderResourceView *view = nullptr;
	context->VSGetShaderResources(slot, 1, &view);
	if (view == nullptr) return;
	ID3D11Resource *resource = nullptr;
	view->GetResource(&resource);
	D3D11_RESOURCE_DIMENSION kind;
	resource->GetType(&kind);
	if (kind == D3D11_RESOURCE_DIMENSION_BUFFER)
	{
		D3D11_BUFFER_DESC buffer = {};
		D3D11_SHADER_RESOURCE_VIEW_DESC desc = {};
		static_cast<ID3D11Buffer *>(resource)->GetDesc(&buffer);
		view->GetDesc(&desc);
		fprintf(g_character_probe_log, " srv%u=%p,%u,%u,fmt%u,first%u,count%u", slot, resource,
			buffer.ByteWidth, buffer.StructureByteStride, desc.Format, desc.Buffer.FirstElement, desc.Buffer.NumElements);
		const uint64_t key = reinterpret_cast<uint64_t>(resource);
		if (g_character_probe_resources.find(key) == g_character_probe_resources.end())
		{
			const UINT limit = slot == 19 ? 32 * 1024 * 1024 : 256 * 1024;
			D3D11_BUFFER_DESC staging_desc = {};
			staging_desc.ByteWidth = (buffer.ByteWidth < limit ? buffer.ByteWidth : limit);
			staging_desc.Usage = D3D11_USAGE_STAGING;
			staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			ID3D11Device *device = nullptr;
			context->GetDevice(&device);
			ID3D11Buffer *copy = nullptr;
			if (g_character_probe_bytes + staging_desc.ByteWidth <= 128 * 1024 * 1024 &&
				SUCCEEDED(device->CreateBuffer(&staging_desc, nullptr, &copy)))
			{
				D3D11_BOX box = { 0, 0, 0, staging_desc.ByteWidth, 1, 1 };
				context->CopySubresourceRegion(copy, 0, 0, 0, 0, resource, 0, &box);
				g_character_probe_copies.push_back({ copy, std::to_wstring(g_character_probe_draws) + L"_vs_t" + std::to_wstring(slot), staging_desc.ByteWidth });
				g_character_probe_bytes += staging_desc.ByteWidth;
				g_character_probe_resources[key] = g_character_probe_draws;
			}
			release(device);
		}
	}
	release(resource);
	release(view);
}

bool character_probe_draw(reshade::api::command_list *commands, UINT count, UINT instances,
	UINT first, INT base, UINT first_instance, bool indexed, ID3D11Buffer *arguments = nullptr, uint64_t argument_offset = 0)
{
	const auto begin = g_character_probe_first.load(std::memory_order_relaxed);
	if (t_character_replay || begin == 0 || g_upload_stopping.load(std::memory_order_acquire)) return false;
	const auto frame = g_upload_frame.load(std::memory_order_relaxed);
	if (frame < begin || frame > g_character_probe_last.load(std::memory_order_relaxed) ||
		commands->get_device()->get_api() != reshade::api::device_api::d3d11) return false;
	const std::shared_lock<std::shared_mutex> callback(g_upload_callbacks);
	if (g_upload_stopping.load(std::memory_order_acquire)) return false;
	auto *context = reinterpret_cast<ID3D11DeviceContext *>(commands->get_native());
	ID3D11DepthStencilView *depth = nullptr;
	context->OMGetRenderTargets(0, nullptr, &depth);
	if (depth == nullptr) return false;
	ID3D11Resource *resource = nullptr;
	depth->GetResource(&resource);
	D3D11_RESOURCE_DIMENSION kind;
	resource->GetType(&kind);
	D3D11_TEXTURE2D_DESC depth_desc = {};
	if (kind == D3D11_RESOURCE_DIMENSION_TEXTURE2D) static_cast<ID3D11Texture2D *>(resource)->GetDesc(&depth_desc);
	const bool scene = depth_desc.Width >= 640 && depth_desc.Height >= 360;
	const auto depth_id = reinterpret_cast<uint64_t>(resource);
	release(resource);
	release(depth);
	if (!scene) return false;
	D3D11_VIEWPORT viewport = {};
	UINT n = 1;
	context->RSGetViewports(&n, &viewport);
	if (n != 1 || viewport.Width < 640 || viewport.Height < 360) return false;
	ID3D11Buffer *first_vertices = nullptr;
	UINT first_stride = 0, first_offset = 0;
	context->IAGetVertexBuffers(0, 1, &first_vertices, &first_stride, &first_offset);
	release(first_vertices);
	ID3D11RenderTargetView *gbuffer[4] = {};
	context->OMGetRenderTargets(4, gbuffer, nullptr);
	const bool geometry_targets = gbuffer[0] != nullptr && gbuffer[1] != nullptr && gbuffer[2] != nullptr && gbuffer[3] != nullptr;
	for (auto *&view : gbuffer) release(view);
	if (!geometry_targets) return false;
	const std::lock_guard<std::mutex> lock(g_character_probe_mutex);
	if (g_character_probe_log == nullptr || g_character_probe_draws >= 5000) return false;
	if (!g_character_probe_filters.empty() && g_character_probe_filters.find(t_character_ps_hash) == g_character_probe_filters.end()) return false;
	++g_character_probe_draws;
	ID3D11VertexShader *vs = nullptr;
	ID3D11PixelShader *ps = nullptr;
	context->VSGetShader(&vs, nullptr, nullptr);
	context->PSGetShader(&ps, nullptr, nullptr);
	uint32_t vertex_hash = 0;
	{
		const std::lock_guard<std::mutex> shaders(g_character_shaders_mutex);
		const auto found = g_character_shaders.find(reinterpret_cast<uint64_t>(vs));
		if (found != g_character_shaders.end()) vertex_hash = found->second.hash;
	}
	D3D11_PRIMITIVE_TOPOLOGY topology;
	context->IAGetPrimitiveTopology(&topology);
	fprintf(g_character_probe_log, "draw=%u frame=%llu ctx=%p indexed=%d count=%u instances=%u first=%u base=%d first_instance=%u vs=%p ps=%08x psptr=%p topology=%u viewport=%ux%u",
		g_character_probe_draws, frame, context, indexed, count, instances, first, base, first_instance,
		vs, t_character_ps_hash, ps, topology, UINT(viewport.Width), UINT(viewport.Height));
	fprintf(g_character_probe_log, " vs_hash=%08x", vertex_hash);
	fprintf(g_character_probe_log, " depth=%llx", depth_id);
	if (arguments != nullptr)
	{
		const UINT bytes = indexed ? 20 : 16;
		D3D11_BUFFER_DESC source = {};
		arguments->GetDesc(&source);
		if (argument_offset <= source.ByteWidth && bytes <= source.ByteWidth - argument_offset)
		{
			D3D11_BUFFER_DESC desc = {};
			desc.ByteWidth = bytes;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			ID3D11Device *device = nullptr;
			context->GetDevice(&device);
			ID3D11Buffer *copy = nullptr;
			if (g_character_probe_copies.size() < 16384 && SUCCEEDED(device->CreateBuffer(&desc, nullptr, &copy)))
			{
				D3D11_BOX box = { UINT(argument_offset), 0, 0, UINT(argument_offset + bytes), 1, 1 };
				context->CopySubresourceRegion(copy, 0, 0, 0, 0, arguments, 0, &box);
				g_character_probe_copies.push_back({ copy, std::to_wstring(g_character_probe_draws) + L"_args", bytes });
				g_character_probe_bytes += bytes;
			}
			release(device);
		}
		fprintf(g_character_probe_log, " arguments=%p,%llu", arguments, argument_offset);
	}
	ID3D11RenderTargetView *targets[4] = {};
	context->OMGetRenderTargets(4, targets, nullptr);
	for (UINT slot = 0; slot < 4; ++slot)
	{
		if (targets[slot] != nullptr)
		{
			D3D11_RENDER_TARGET_VIEW_DESC desc;
			targets[slot]->GetDesc(&desc);
			fprintf(g_character_probe_log, " rt%u=%u", slot, desc.Format);
		}
		release(targets[slot]);
	}
	release(vs);
	release(ps);
	ID3D11Buffer *vertices[4] = {};
	UINT strides[4] = {}, offsets[4] = {};
	context->IAGetVertexBuffers(0, 4, vertices, strides, offsets);
	for (UINT slot = 0; slot < 4; ++slot)
	{
		if (vertices[slot] != nullptr)
		{
			D3D11_BUFFER_DESC desc = {};
			vertices[slot]->GetDesc(&desc);
			fprintf(g_character_probe_log, " vb%u=%p,%u,%u,%u", slot, vertices[slot], desc.ByteWidth, strides[slot], offsets[slot]);
		}
		release(vertices[slot]);
	}
	ID3D11Buffer *indices = nullptr;
	DXGI_FORMAT format;
	UINT offset;
	context->IAGetIndexBuffer(&indices, &format, &offset);
	fprintf(g_character_probe_log, " ib=%p,%u,%u", indices, format, offset);
	release(indices);
	character_probe_srv(context, 19);
	character_probe_srv(context, 53);
	for (UINT slot : { 3u, 9u })
	{
		ID3D11Buffer *buffer = nullptr;
		context->VSGetConstantBuffers(slot, 1, &buffer);
		if (buffer != nullptr)
		{
			D3D11_BUFFER_DESC desc = {};
			buffer->GetDesc(&desc);
			fprintf(g_character_probe_log, " cb%u=%p,%u", slot, buffer, desc.ByteWidth);
			const std::wstring name = L"vs_b" + std::to_wstring(slot);
			character_probe_buffer(context, buffer, name.c_str());
		}
		release(buffer);
	}
	if (!g_character_probe_filters.empty() || (g_character_probe_dynamic &&
		(moving_geometry_stencil(context) || character_motion_material(t_character_ps_hash))))
		character_probe_positions(context, indexed, count, instances, first, base, first_instance, arguments, argument_offset);
	fputc('\n', g_character_probe_log);
	return false;
}

bool on_character_probe_draw(reshade::api::command_list *commands, uint32_t count, uint32_t instances,
	uint32_t first, uint32_t first_instance)
{
	if (t_video_replay) return false;
	return character_probe_draw(commands, count, instances, first, 0, first_instance, false);
}
bool on_character_probe_indexed(reshade::api::command_list *commands, uint32_t count, uint32_t instances,
	uint32_t first, int32_t base, uint32_t first_instance)
{
	if (t_video_replay) return false;
	return character_probe_draw(commands, count, instances, first, base, first_instance, true);
}


void character_probe_present(reshade::api::effect_runtime *runtime)
{
	const std::shared_lock<std::shared_mutex> callback(g_upload_callbacks);
	if (g_upload_stopping.load(std::memory_order_acquire) || g_dir.empty()) return;
	character_motion_control();
	const auto frame = g_upload_frame.load(std::memory_order_relaxed);
	const std::lock_guard<std::mutex> lock(g_character_probe_mutex);
	if (g_character_probe_first.load() != 0 && frame > g_character_probe_last.load() + 4)
	{
		auto *device = reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native());
		ID3D11DeviceContext *context = nullptr;
		device->GetImmediateContext(&context);
		for (auto it = g_character_probe_copies.begin(); it != g_character_probe_copies.end(); )
		{
			D3D11_MAPPED_SUBRESOURCE mapped = {};
			const auto result = context->Map(it->staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
			if (result == DXGI_ERROR_WAS_STILL_DRAWING) { ++it; continue; }
			if (SUCCEEDED(result))
			{
				FILE *file = _wfopen((g_character_probe_path + L"\\" + it->name + L".bin").c_str(), L"wb");
				if (file != nullptr) { fwrite(mapped.pData, 1, it->bytes, file); fclose(file); }
				context->Unmap(it->staging, 0);
			}
			release(it->staging);
			it = g_character_probe_copies.erase(it);
		}
		release(context);
		if (!g_character_probe_copies.empty()) return;
		if (FILE *stages = _wfopen((g_character_probe_path + L"\\stages.txt").c_str(), L"w"))
		{
			for (const auto &[hash, count] : g_character_probe_stages) fprintf(stages, "%08x %u\n", hash, count);
			fclose(stages);
		}
		fclose(g_character_probe_log);
		g_character_probe_log = nullptr;
		g_character_probe_first.store(0);
		log_line("character probe: done %ls, %u draws, %zu bytes", g_character_probe_path.c_str(), g_character_probe_draws, g_character_probe_bytes);
	}
	static ULONGLONG looked = 0;
	if (g_character_probe_first.load() != 0 || GetTickCount64() < looked + 250) return;
	looked = GetTickCount64();
	const std::wstring request = g_dir + L"\\run_character_probe";
	const bool user_requested = g_character_probe_user_requested.exchange(false);
	FILE *command = user_requested ? nullptr : _wfopen(request.c_str(), L"r");
	if (!user_requested && command == nullptr) return;
	g_character_probe_filters.clear();
	g_character_probe_dynamic = user_requested;
	g_character_probe_stages.clear();
	unsigned hash = 0;
	if (command)
	{
		while (g_character_probe_filters.size() < 16 && fscanf(command, "%x", &hash) == 1)
			g_character_probe_filters[hash] = true;
		fclose(command);
		if (!DeleteFileW(request.c_str())) return;
	}
	CreateDirectoryW((g_dir + L"\\capture").c_str(), nullptr);
	g_character_probe_path = g_dir + L"\\capture\\character_" + std::to_wstring(GetTickCount64());
	CreateDirectoryW(g_character_probe_path.c_str(), nullptr);
	g_character_probe_log = _wfopen((g_character_probe_path + L"\\draws.txt").c_str(), L"w");
	if (g_character_probe_log == nullptr) return;
	g_character_probe_draws = 0;
	g_character_probe_bytes = 0;
	g_character_probe_resources.clear();
	g_character_probe_last.store(frame + 4);
	g_character_probe_first.store(frame + 1);
	log_line("character probe: armed at frame %llu", frame + 1);
}

void start_character_probe()
{
	reshade::register_event<reshade::addon_event::bind_pipeline_states>(on_motion_stencil);
	reshade::register_event<reshade::addon_event::draw>(on_character_probe_draw);
	reshade::register_event<reshade::addon_event::draw_indexed>(on_character_probe_indexed);
	reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(on_character_probe_indirect);
	reshade::register_event<reshade::addon_event::reshade_present>(character_probe_present);
}
void unregister_character_probe()
{
	reshade::unregister_event<reshade::addon_event::bind_pipeline_states>(on_motion_stencil);
	reshade::unregister_event<reshade::addon_event::draw>(on_character_probe_draw);
	reshade::unregister_event<reshade::addon_event::draw_indexed>(on_character_probe_indexed);
	reshade::unregister_event<reshade::addon_event::draw_or_dispatch_indirect>(on_character_probe_indirect);
	reshade::unregister_event<reshade::addon_event::reshade_present>(character_probe_present);
}
void stop_character_probe()
{
	for (auto &[handle, shader] : g_character_stream_shaders) release(shader);
	g_character_stream_shaders.clear();
	{
		const std::lock_guard<std::mutex> shaders(g_character_shaders_mutex);
		g_character_shaders.clear();
	}
	for (auto &copy : g_character_probe_copies) release(copy.staging);
	g_character_probe_copies.clear();
	if (g_character_probe_log != nullptr) fclose(g_character_probe_log);
	g_character_probe_log = nullptr;
}
