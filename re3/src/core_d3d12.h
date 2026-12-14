// D3D12 TAA replacement, included inside core.cpp's namespace. DLAA only.
namespace core12 {
using re3::dx12::List;
using re3::dx12::Root;
using re3::dx12::RootParam;

// The DirectX 12 build's TAA resolve. Same inputs as the DirectX 11 one, different bytecode (DXIL).
constexpr uint32_t kTaaShader12 = 0x89b84994;
const char *g_logged = "";
dlss12::Engine g_engine;
command_queue *g_queue = nullptr;
uint64_t g_last_taa = ~0ull;
const char *g_status = "";

// What the TAA draw reads: t0 to t4 and SceneInfo in b0.
struct Inputs {
	ID3D12Resource *textures[3]{}; // colour, velocity, depth
	DXGI_FORMAT formats[3]{};
	UINT width = 0, height = 0;
	float projection[4]{};
};

bool pixel_range(const descriptor_range &range, descriptor_type type, uint32_t reg)
{
	return range.type == type && range.dx_register_space == 0 && range.dx_register_index <= reg &&
		reg - range.dx_register_index < range.count && (range.visibility & shader_stage::pixel) != shader_stage{};
}

bool read_inputs(device *owner, const List &list, Inputs &out)
{
	re3::dx12::Shared &shared = g_host.metadata->dx12;
	uint64_t views[3]{};
	{
		const std::lock_guard lock(shared.mutex);
		const auto layout = shared.layouts.find(list.graphics.layout);
		if (layout == shared.layouts.end())
			return false;
		bool textures = false, camera = false;
		for (size_t i = 0; i < layout->second.size() && i < re3::dx12::kRootParams; ++i)
		{
			const RootParam &param = list.graphics.params[i];
			for (const descriptor_range &range : layout->second[i])
			{
				if (!textures && param.kind == RootParam::table && param.handle != 0 && pixel_range(range, descriptor_type::texture_shader_resource_view, 1) &&
					pixel_range(range, descriptor_type::texture_shader_resource_view, 4))
				{
					descriptor_heap heap{};
					uint32_t offset = 0;
					owner->get_descriptor_heap_offset({ param.handle }, range.binding, 0, &heap, &offset);
					const auto found = shared.heaps.find(heap.handle);
					if (found == shared.heaps.end())
						continue;
					const uint32_t registers[3] = { 2, 4, 1 }; // colour, velocity, depth
					textures = true;
					for (int k = 0; k < 3; ++k)
					{
						const size_t at = size_t(offset) + registers[k] - range.dx_register_index;
						views[k] = at < found->second.size() ? found->second[at] : 0;
						textures = textures && views[k] != 0;
					}
				}
				if (!camera && param.kind == RootParam::descriptor && param.type == descriptor_type::constant_buffer &&
					pixel_range(range, descriptor_type::constant_buffer, 0))
				{
					const auto found = shared.mapped.find(param.buffer.buffer.handle);
					if (found != shared.mapped.end() && param.buffer.offset >= found->second.offset)
					{
						// SceneInfo.projElement[0]: P00, P11, P20, P21.
						memcpy(out.projection, found->second.data + (param.buffer.offset - found->second.offset) + 160, 16);
						camera = true;
					}
				}
			}
		}
		if (!textures || !camera)
			return false;
	}
	const float *p = out.projection;
	if (!(std::isfinite(p[2]) && std::isfinite(p[3]) && p[0] > 0.1f && std::fabs(p[2]) < 0.01f && std::fabs(p[3]) < 0.01f))
		return false;
	for (int k = 0; k < 3; ++k)
	{
		const resource target = owner->get_resource_from_view({ views[k] });
		if (target.handle == 0)
			return false;
		out.textures[k] = reinterpret_cast<ID3D12Resource *>(target.handle);
		const D3D12_RESOURCE_DESC desc = out.textures[k]->GetDesc();
		if (k == 0)
			out.width = static_cast<UINT>(desc.Width), out.height = desc.Height;
		else if (desc.Width != out.width || desc.Height != out.height)
			return false;
		out.formats[k] = desc.Format;
	}
	if (out.formats[1] != DXGI_FORMAT_R16G16B16A16_SNORM ||
		(out.formats[2] != DXGI_FORMAT_R32G8X24_TYPELESS && out.formats[2] != DXGI_FORMAT_D32_FLOAT_S8X24_UINT))
		return false;
	out.formats[2] = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
	return true;
}

void restore_root(command_list *cmd, ID3D12GraphicsCommandList *native, const Root &root, bool compute)
{
	if (root.layout == 0)
		return;
	auto *const signature = reinterpret_cast<ID3D12RootSignature *>(root.layout);
	compute ? native->SetComputeRootSignature(signature) : native->SetGraphicsRootSignature(signature);
	for (UINT i = 0; i < re3::dx12::kRootParams; ++i)
	{
		const RootParam &param = root.params[i];
		if (param.kind == RootParam::table && param.handle != 0)
		{
			const D3D12_GPU_DESCRIPTOR_HANDLE handle{ param.handle };
			compute ? native->SetComputeRootDescriptorTable(i, handle) : native->SetGraphicsRootDescriptorTable(i, handle);
		}
		else if (param.kind == RootParam::constants)
		{
			compute ? native->SetComputeRoot32BitConstants(i, param.count, param.values, 0) :
				native->SetGraphicsRoot32BitConstants(i, param.count, param.values, 0);
		}
		else if (param.kind == RootParam::descriptor)
		{
			const resource_view view{ param.handle };
			descriptor_table_update update{};
			update.count = 1;
			update.type = param.type;
			update.descriptors = param.type == descriptor_type::constant_buffer ? static_cast<const void *>(&param.buffer) : &view;
			cmd->push_descriptors(compute ? shader_stage::all_compute : shader_stage::all_graphics, { root.layout }, i, update);
		}
	}
}

// Puts back everything the add-on or DLSS may have changed on the game's list.
void restore(command_list *cmd, const List &list)
{
	auto *native = reinterpret_cast<ID3D12GraphicsCommandList *>(cmd->get_native());
	// There is no event for SetDescriptorHeaps: the heaps are those of the bound tables.
	ID3D12DescriptorHeap *heaps[2]{};
	UINT count = 0;
	for (const Root *root : { &list.graphics, &list.compute })
		for (const RootParam &param : root->params)
		{
			if (root->layout == 0 || param.kind != RootParam::table || param.handle == 0)
				continue;
			descriptor_heap heap{};
			uint32_t offset = 0;
			cmd->get_device()->get_descriptor_heap_offset({ param.handle }, 0, 0, &heap, &offset);
			auto *const found = reinterpret_cast<ID3D12DescriptorHeap *>(heap.handle);
			if (found == nullptr || found == heaps[0] || found == heaps[1])
				continue;
			if (count < 2 && (count == 0 || heaps[0]->GetDesc().Type != found->GetDesc().Type))
				heaps[count++] = found;
		}
	if (count != 0)
		native->SetDescriptorHeaps(count, heaps);
	restore_root(cmd, native, list.compute, true);
	restore_root(cmd, native, list.graphics, false);
	native->SetPipelineState(reinterpret_cast<ID3D12PipelineState *>(list.pipeline));
	D3D12_CPU_DESCRIPTOR_HANDLE targets[re3::dx12::kTargets]{};
	for (UINT i = 0; i < list.target_count; ++i)
		targets[i].ptr = static_cast<SIZE_T>(list.targets[i].handle);
	const D3D12_CPU_DESCRIPTOR_HANDLE depth{ static_cast<SIZE_T>(list.depth.handle) };
	native->OMSetRenderTargets(list.target_count, targets, FALSE, list.depth.handle != 0 ? &depth : nullptr);
	native->RSSetViewports(list.viewport_count, reinterpret_cast<const D3D12_VIEWPORT *>(list.viewports));
	native->RSSetScissorRects(list.scissor_count, reinterpret_cast<const D3D12_RECT *>(list.scissors));
	const dynamic_state state = dynamic_state::primitive_topology;
	cmd->bind_pipeline_states(1, &state, &list.topology);
}

// F11 writes the non-indexed draws of three frames (the full-screen passes) with their pixel shader
// and targets to re3dlaa_capture next to the game. Compute passes and indexed draws do not reach the
// core. The saved shaders are game bytecode and must stay out of git.
std::atomic<int> g_capture{0};
FILE *g_capture_log = nullptr;
std::unordered_set<uint32_t> g_capture_saved;
bool g_capture_down = false, g_capture_request = false;
uint32_t g_captures = 0;

// Writes a shader of the given hash into the capture folder, once. g_mutex held.
void save_shader(uint32_t hash)
{
	if (hash == 0 || !g_capture_saved.insert(hash).second)
		return;
	std::vector<uint8_t> code;
	{
		const std::lock_guard metadata(g_host.metadata->mutex);
		for (const auto &[pipeline, shader] : g_host.metadata->shaders)
			if (shader.hash == hash)
			{
				code = shader.bytes;
				break;
			}
	}
	if (code.empty())
		return;
	wchar_t name[32];
	swprintf(name, 32, L"\\%08x.cso", hash);
	if (FILE *f = _wfopen((g_dir + name).c_str(), L"wb"))
	{
		fwrite(code.data(), 1, code.size(), f);
		fclose(f);
	}
}

void record_dispatch(command_list *cmd, uint32_t x, uint32_t y, uint32_t z)
{
	const List *list = cmd->get_private_data<List>();
	if (list == nullptr)
		return;
	const std::lock_guard lock(g_mutex);
	if (g_capture_log == nullptr)
		return;
	save_shader(list->compute_hash);
	fprintf(g_capture_log, "dispatch list=%p groups=%ux%ux%u cs=%08x\n", static_cast<void *>(cmd), x, y, z, list->compute_hash);
}

void record(command_list *cmd, uint32_t vertices, uint32_t instances)
{
	const List *list = cmd->get_private_data<List>();
	if (list == nullptr)
		return;
	const std::lock_guard lock(g_mutex);
	if (g_capture_log == nullptr)
		return;
	save_shader(list->pixel_hash);
	fprintf(g_capture_log, "draw list=%p vertices=%u instances=%u ps=%08x", static_cast<void *>(cmd), vertices, instances, list->pixel_hash);
	device *const owner = cmd->get_device();
	for (uint32_t i = 0; i < list->target_count; ++i)
	{
		const resource_view view = list->targets[i];
		const resource target = view.handle != 0 ? owner->get_resource_from_view(view) : resource{};
		if (target.handle == 0)
			continue;
		const resource_desc desc = owner->get_resource_desc(target);
		fprintf(g_capture_log, " rt%u=%llx:%ux%u:%u", i, static_cast<unsigned long long>(target.handle),
			desc.texture.width, desc.texture.height, static_cast<unsigned>(owner->get_resource_view_desc(view).format));
	}
	if (list->viewport_count != 0)
		fprintf(g_capture_log, " viewport=%.0fx%.0f", list->viewports[0].width, list->viewports[0].height);
	fputc('\n', g_capture_log);
}

void capture_end()
{
	if (g_capture_log != nullptr)
	{
		fclose(g_capture_log);
		g_capture_log = nullptr;
		++g_captures;
		log("Capture saved in re3dlaa_capture");
	}
	g_capture = 0;
}

// Called at present, with g_mutex held.
void capture_step()
{
	const bool down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
	const bool pressed = (g_host.settings->hotkeys && down && !g_capture_down) || g_capture_request;
	g_capture_down = down;
	g_capture_request = false;
	if (g_capture > 0)
	{
		fputs("present\n", g_capture_log);
		if (--g_capture == 0)
			capture_end();
	}
	else if (pressed)
	{
		CreateDirectoryW(g_dir.c_str(), nullptr);
		wchar_t name[48];
		swprintf(name, 48, L"\\dx12_%llu.txt", static_cast<unsigned long long>(GetTickCount64()));
		g_capture_log = _wfopen((g_dir + name).c_str(), L"w");
		g_capture_saved.clear();
		g_capture = g_capture_log != nullptr ? 3 : 0;
	}
}

// The soft bloom's last pass, adding it onto the frame. Skipping it removes the bloom.
constexpr uint32_t kBloomShader12 = 0xdd975721;

bool skip_bloom(command_list *cmd)
{
	if (g_bloom)
		return false;
	const List *list = cmd->get_private_data<List>();
	return list != nullptr && list->pixel_hash == kBloomShader12;
}

// Extra jitter: widens the game's offset in SceneInfo as it is bound, in the game's upload memory,
// so every pass of the frame and DLSS see the same one.
std::mutex g_camera_mutex;
std::unordered_map<const void *, std::pair<float, float>> g_widened; // address to what was written
std::atomic<UINT> g_render_width{0}, g_render_height{0};
std::atomic<uint32_t> g_widened_count{0};
std::atomic<uint32_t> g_refused_count{0};

float g_jitter_low[2]{}, g_jitter_high[2]{}; // range of the jitter given to DLSS since the last log
uint32_t g_jitter_frames = 0;

// Once in a while: whether the jitter DLSS gets really moves, and whether extra jitter is applied.
void log_jitter()
{
	for (int i = 0; i < 2; ++i)
	{
		g_jitter_low[i] = g_jitter_frames == 0 ? g_jitter[i] : (std::min)(g_jitter_low[i], g_jitter[i]);
		g_jitter_high[i] = g_jitter_frames == 0 ? g_jitter[i] : (std::max)(g_jitter_high[i], g_jitter[i]);
	}
	if (++g_jitter_frames < 300)
		return;
	log("jitter at %ux%u: x %+.3f..%+.3f y %+.3f..%+.3f px, extra=%d strength=%g, camera buffers widened so far %u, refused %u",
		g_engine.width, g_engine.height, g_jitter_low[0], g_jitter_high[0], g_jitter_low[1], g_jitter_high[1],
		g_extra_jitter, g_extra_strength, g_widened_count.load(), g_refused_count.load());
	g_jitter_frames = 0;
}

// Whether the first 72 floats still are one camera: viewProjMat must be transposeViewMat times projElement.
// The game reuses its upload memory, so a small constant buffer can be bound over the start of an old
// SceneInfo. Its screen size is still there, and widening it would change the small buffer instead: the
// soft bloom's texel size, seen as light glow jumping sideways for a frame.
bool whole_camera(const float *v)
{
	const auto close = [](float a, float b) { return std::fabs(a - b) < 0.002f; };
	const float side = v[3] * v[24] + v[7] * v[25] + v[11] * v[26] < 0 ? -1.0f : 1.0f; // clip w is view z or its negative
	for (int i = 0; i < 3; ++i)
		if (!close(v[i * 4 + 3], side * v[24 + i]) ||
			!close(v[i * 4 + 0], v[16 + i] * v[40] + v[24 + i] * v[42]) ||
			!close(v[i * 4 + 1], v[20 + i] * v[41] + v[24 + i] * v[43]))
			return false;
	return std::fabs(v[24] * v[24] + v[25] * v[25] + v[26] * v[26] - 1.0f) < 0.01f;
}


void camera_bound(const descriptor_table_update &update)
{
	if (!g_extra_jitter || !g_host.settings->enabled || update.descriptors == nullptr || update.count == 0)
		return;
	const float strength = std::clamp(g_extra_strength, 0.0f, 1.0f);
	const float width = static_cast<float>(g_render_width.load()), height = static_cast<float>(g_render_height.load());
	if (strength <= 0 || width == 0 || g_last_taa == ~0ull || frame() > g_last_taa + 2)
		return;
	const buffer_range range = *static_cast<const buffer_range *>(update.descriptors);
	float *v = nullptr;
	{
		re3::dx12::Shared &shared = g_host.metadata->dx12;
		const std::lock_guard lock(shared.mutex);
		const auto found = shared.mapped.find(range.buffer.handle);
		if (found == shared.mapped.end() || range.offset < found->second.offset)
			return;
		v = reinterpret_cast<float *>(const_cast<uint8_t *>(found->second.data) + (range.offset - found->second.offset));
	}
	// SceneInfo: 528 bytes, screenSize and its inverse at byte 368.
	const auto *buffer = reinterpret_cast<ID3D12Resource *>(range.buffer.handle);
	if (range.offset + 528 > const_cast<ID3D12Resource *>(buffer)->GetDesc().Width)
		return;
	if (v[92] != width || v[93] != height || std::fabs(v[94] * width - 1.0f) > 0.001f)
		return;
	const std::lock_guard lock(g_camera_mutex);
	float camera[72];
	memcpy(camera, v, sizeof(camera));
	const auto done = g_widened.find(v);
	if (done != g_widened.end() && done->second == std::pair<float, float>(camera[42], camera[43]))
		return;
	if (!whole_camera(camera))
	{
		const uint32_t refused = ++g_refused_count;
#ifdef RE3_DEV
		if (refused <= 12 || refused % 500 == 0)
			log("camera refused %u: starts %g %g %g %g | %g %g %g %g, expected start %g %g . %g", refused, camera[0], camera[1], camera[2], camera[3],
				camera[4], camera[5], camera[6], camera[7], camera[16] * camera[40] + camera[24] * camera[42],
				camera[20] * camera[41] + camera[24] * camera[43], camera[24]);
#else
		(void)refused;
#endif
		return;
	}
	if (!widen_jitter(camera, strength))
		return;
	memcpy(v, camera, sizeof(camera));
	if (g_widened.size() > 4096)
		g_widened.clear();
	g_widened[v] = { camera[42], camera[43] };
	++g_widened_count;
}

// Super Resolution: what the TAA draw leaves for the upscale.
uint64_t g_sr_frame = ~0ull, g_upscaled_frame = ~0ull;
UINT g_screen_height = 0;
UINT g_upscale_width = 0, g_upscale_height = 0; // the upscale's target, once seen
float g_warp[4]{};
uint64_t g_warp_frame = ~0ull;
// The game's upscale of the finished frame to screen size (SrcImage in t2), its sharpening, and
// the tone mapping draw with LensDistortionParam in b3 and CBControl in b10.
constexpr uint32_t kUpscaleShader12 = 0xe254af62, kSharpenShader12 = 0x6fbe0dd2, kTonemapShader12 = 0x0936c4dc;
constexpr uint32_t kTonemapSdrShader12 = 0xd127432d; // the same pass with HDR off; same LensDistortionParam

// The pixel shader's texture in register t<reg> of the bound root signature.
ID3D12Resource *pixel_texture(device *owner, const List &list, uint32_t reg)
{
	re3::dx12::Shared &shared = g_host.metadata->dx12;
	uint64_t view = 0;
	{
		const std::lock_guard lock(shared.mutex);
		const auto layout = shared.layouts.find(list.graphics.layout);
		if (layout == shared.layouts.end())
			return nullptr;
		for (size_t i = 0; i < layout->second.size() && i < re3::dx12::kRootParams && view == 0; ++i)
		{
			const RootParam &param = list.graphics.params[i];
			if (param.kind != RootParam::table || param.handle == 0)
				continue;
			for (const descriptor_range &range : layout->second[i])
			{
				if (!pixel_range(range, descriptor_type::texture_shader_resource_view, reg))
					continue;
				descriptor_heap heap{};
				uint32_t offset = 0;
				owner->get_descriptor_heap_offset({ param.handle }, range.binding, 0, &heap, &offset);
				const auto found = shared.heaps.find(heap.handle);
				const size_t at = size_t(offset) + reg - range.dx_register_index;
				if (found != shared.heaps.end() && at < found->second.size())
					view = found->second[at];
			}
		}
	}
	if (view == 0)
		return nullptr;
	return reinterpret_cast<ID3D12Resource *>(owner->get_resource_from_view({ view }).handle);
}

// CPU address of the pixel shader's constant buffer b<reg>, bound as a root descriptor.
uint8_t *pixel_constants(const List &list, uint32_t reg)
{
	re3::dx12::Shared &shared = g_host.metadata->dx12;
	const std::lock_guard lock(shared.mutex);
	const auto layout = shared.layouts.find(list.graphics.layout);
	if (layout == shared.layouts.end())
		return nullptr;
	for (size_t i = 0; i < layout->second.size() && i < re3::dx12::kRootParams; ++i)
	{
		const RootParam &param = list.graphics.params[i];
		if (param.kind != RootParam::descriptor || param.type != descriptor_type::constant_buffer)
			continue;
		for (const descriptor_range &range : layout->second[i])
		{
			if (!pixel_range(range, descriptor_type::constant_buffer, reg))
				continue;
			const auto found = shared.mapped.find(param.buffer.buffer.handle);
			if (found != shared.mapped.end() && param.buffer.offset >= found->second.offset)
				return const_cast<uint8_t *>(found->second.data) + (param.buffer.offset - found->second.offset);
		}
	}
	return nullptr;
}

DXGI_FORMAT target_format_of(device *owner, const List &list)
{
	return static_cast<DXGI_FORMAT>(owner->get_resource_view_desc(list.targets[0]).format);
}

bool drawable(const List &list)
{
	return list.target_count != 0 && list.targets[0].handle != 0 && list.graphics.layout != 0 && list.pipeline != 0 &&
		list.viewport_count != 0 && list.scissor_count != 0;
}

// Development picture dump of what DLSS gets and returns: re3dlaa_capture\dump.now takes the next
// upscaled frame, dump.play the next one with a moving jitter. Raw files, width height format pitch first.
struct Picture { ID3D12Resource *buffer; D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout; std::wstring name; };
std::vector<Picture> g_pictures;
int g_picture_wait = 0;
bool g_dump_now = false, g_dump_play = false;

void copy_picture(ID3D12GraphicsCommandList *list, ID3D12Resource *texture, D3D12_RESOURCE_STATES state, const std::wstring &name)
{
	const D3D12_RESOURCE_DESC desc = texture->GetDesc();
	Picture picture{ nullptr, {}, name };
	UINT64 bytes = 0;
	g_engine.device->GetCopyableFootprints(&desc, 0, 1, 0, &picture.layout, nullptr, nullptr, &bytes);
	D3D12_HEAP_PROPERTIES heap{ D3D12_HEAP_TYPE_READBACK };
	D3D12_RESOURCE_DESC buffer{};
	buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer.Width = bytes;
	buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
	buffer.SampleDesc.Count = 1;
	buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	if (FAILED(g_engine.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&picture.buffer))))
		return;
	dlss12::transition(list, &texture, 1, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
	D3D12_TEXTURE_COPY_LOCATION to{ picture.buffer, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT }, from{ texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
	to.PlacedFootprint = picture.layout;
	from.SubresourceIndex = 0;
	list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	dlss12::transition(list, &texture, 1, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
	g_pictures.push_back(picture);
}

void take_pictures(ID3D12GraphicsCommandList *list, ID3D12Resource *screen)
{
	// Play pictures wait for a few seconds of unpaused play, so that DLSS has its history.
	static int moving_frames = 0;
	static float previous[2]{};
	const bool moving = std::fabs(g_jitter[0]) + std::fabs(g_jitter[1]) > 0.05f;
	moving_frames = moving ? moving_frames + 1 : 0;
	const float before[2]{ previous[0], previous[1] };
	previous[0] = g_jitter[0];
	previous[1] = g_jitter[1];
	// A burst of consecutive inputs and finished pictures, for jitter checks and to see which side a
	// flicker is on; then the last frame's other pictures. Every burst gets its own number.
	static int burst = -1;
	static std::wstring kind;
	if (burst < 0)
	{
		if (!g_pictures.empty() || !(g_dump_now || (g_dump_play && moving_frames > 240)))
			return;
		static const unsigned long long session = GetTickCount64() / 1000;
		static int number = 0;
		kind = (g_dump_now ? L"now" : L"play") + std::to_wstring(session) + L"_" + std::to_wstring(++number);
		(g_dump_now ? g_dump_now : g_dump_play) = false;
		CreateDirectoryW(g_dir.c_str(), nullptr);
		burst = 0;
	}
	if (burst == 0)
		log("pictures: burst %ls", kind.c_str());
	log("pictures: frame %d jitter %+.5f %+.5f, frame before %+.5f %+.5f", burst, g_jitter[0], g_jitter[1], before[0], before[1]);
	log("pictures: frame %d game frame %llu warp=%d (%g %g) sharpening skipped=%d", burst, static_cast<unsigned long long>(frame()),
		g_warp_frame == frame() ? 1 : 0, g_warp[0], g_warp[1], g_sharpen_skipped_frame == frame() ? 1 : 0);
	g_picture_wait = 0;
	wchar_t index[24];
	swprintf(index, 24, L"_burst%02d.raw", burst);
	copy_picture(list, g_engine.color.resource, D3D12_RESOURCE_STATE_RENDER_TARGET, kind + index);
	swprintf(index, 24, L"_final%02d.raw", burst);
	copy_picture(list, screen, D3D12_RESOURCE_STATE_RENDER_TARGET, kind + index); // what the game gets
	if (++burst < 16)
		return;
	burst = -1;
	copy_picture(list, g_engine.color.resource, D3D12_RESOURCE_STATE_RENDER_TARGET, kind + L"_input.raw");
	copy_picture(list, g_engine.motion.resource, D3D12_RESOURCE_STATE_RENDER_TARGET, kind + L"_motion.raw");
	copy_picture(list, g_engine.output.resource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kind + L"_output.raw");
}

// Called at present, with g_mutex held.
void picture_step()
{
	static unsigned count = 0;
	static bool key_down = false;
	const bool down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
	if (g_host.settings->hotkeys && down && !key_down)
		g_dump_now = true;
	key_down = down;
	if (++count % 30 == 0)
	{
		if (DeleteFileW((g_dir + L"\\dump.now").c_str())) g_dump_now = true;
		if (DeleteFileW((g_dir + L"\\dump.play").c_str())) g_dump_play = true;
	}
	if (g_pictures.empty() || ++g_picture_wait < 30) // long enough for the GPU to finish
		return;
	for (Picture &picture : g_pictures)
	{
		void *data = nullptr;
		FILE *file = _wfopen((g_dir + L"\\" + picture.name).c_str(), L"wb");
		if (file != nullptr && SUCCEEDED(picture.buffer->Map(0, nullptr, &data)))
		{
			const auto &area = picture.layout.Footprint;
			const uint32_t header[]{ area.Width, area.Height, static_cast<uint32_t>(area.Format), area.RowPitch };
			fwrite(header, 1, sizeof(header), file);
			fwrite(data, 1, size_t(area.RowPitch) * (area.Height - 1) + size_t(area.Width) * (area.Format == DXGI_FORMAT_R16G16_FLOAT ? 4 : 8), file);
			picture.buffer->Unmap(0, nullptr);
		}
		if (file != nullptr) fclose(file);
		picture.buffer->Release();
	}
	g_pictures.clear();
	log("Pictures saved in re3dlaa_capture");
}

bool upscaling() { return g_sr_frame != ~0ull && frame() - g_sr_frame < 3; }

// The upscale draw runs, then DLSS writes over its colour: its depth write stays.
bool upscale(command_list *cmd, const List &list)
{
	if (g_sr_frame != frame() || !g_host.settings->enabled || g_engine.failed || !drawable(list))
		return false;
	device *const owner = cmd->get_device();
	ID3D12Resource *const source = pixel_texture(owner, list, 2);
	if (source == nullptr)
		return g_status = "could not read the upscale input", false;
	const D3D12_RESOURCE_DESC desc = source->GetDesc();
	const resource target = owner->get_resource_from_view(list.targets[0]);
	const resource_desc screen = owner->get_resource_desc(target);
	// Not always the back buffer's size: the next frame is built for what the game really writes.
	g_upscale_width = screen.texture.width;
	g_upscale_height = screen.texture.height;
	if (desc.Width != g_engine.width || desc.Height != g_engine.height ||
		screen.texture.width != g_engine.out_width || screen.texture.height != g_engine.out_height)
		return g_status = "the upscale's sizes are not the expected ones", false;
	auto *native = reinterpret_cast<ID3D12GraphicsCommandList *>(cmd->get_native());
	if (!g_engine.prepare_unit(native))
		return false;
	native->DrawInstanced(3, 1, 0, 0); // the game's own, as bound
	const DXGI_FORMAT format = target_format_of(owner, list);
	const D3D12_CPU_DESCRIPTOR_HANDLE output{ static_cast<SIZE_T>(list.targets[0].handle) };
	g_engine.take_color(native, source, desc.Format);
	if (g_engine.evaluate(native, g_jitter, frame(), g_engine.unit.resource))
	{
		g_engine.show(native, g_engine.unit.resource, output, format, g_sharpness, g_bloom ? 0.44f : 0.0f, 0.0f,
			g_warp_frame == frame() ? g_warp : nullptr);
		g_upscaled_frame = frame();
		g_status = "DLSS Super Resolution running (DirectX 12)";
#ifdef RE3_DEV
		take_pictures(native, reinterpret_cast<ID3D12Resource *>(target.handle));
#endif
	}
	restore(cmd, list);
	return true;
}

// While upscaling, the game's sharpening becomes a copy.
bool skip_sharpening(command_list *cmd, const List &list)
{
	if (!g_skip_sharpening || !upscaling() || !drawable(list) || g_engine.device == nullptr || g_engine.failed)
		return false;
	device *const owner = cmd->get_device();
	ID3D12Resource *const source = pixel_texture(owner, list, 0);
	if (source == nullptr)
		return false;
	const D3D12_RESOURCE_DESC desc = source->GetDesc();
	auto *native = reinterpret_cast<ID3D12GraphicsCommandList *>(cmd->get_native());
	g_engine.blit(native, source, desc.Format, nullptr, { static_cast<SIZE_T>(list.targets[0].handle) },
		target_format_of(owner, list), static_cast<UINT>(desc.Width), desc.Height);
	restore(cmd, list);
	g_sharpen_skipped_frame = frame();
	return true;
}

// While upscaling, lens distortion moves from the tone mapping draw to after DLSS: applied at render
// size it blurs the jittered samples and splits their colours. Its switch (CBControl, b10) is in a
// descriptor table in DirectX 12, so the draw is told through LensDistortionParam (b3), which the game
// writes anew for each frame: the shader distorts only for type 0 or 1, any other value is a plain copy.
// Known gap: the switch itself is not read, so the type 0 parameters are taken to be in use.
constexpr uint32_t kDistortionMoved = 0x7e3;
void take_distortion(const List &list)
{
	if (!g_fix_distortion || !upscaling())
		return;
	uint8_t *const lens = pixel_constants(list, 3);
	if (lens == nullptr)
		return;
	float parameters[5];
	uint32_t words[5];
	memcpy(parameters, lens, sizeof(parameters));
	memcpy(words, lens, sizeof(words));
	static float logged[2]{};
	static uint32_t logged_words[2]{ ~0u, ~0u };
	const uint32_t type = words[3] == kDistortionMoved ? 0 : words[3];
	if (logged[0] != parameters[0] || logged[1] != parameters[1] || logged_words[0] != words[2] || logged_words[1] != type)
	{
		log("lens distortion: coefficient=%g refraction=%g aberration=%u type=%u correction=%g", parameters[0], parameters[1], words[2], type, parameters[4]);
		logged[0] = parameters[0];
		logged[1] = parameters[1];
		logged_words[0] = words[2];
		logged_words[1] = type;
	}
	if (type != 0 || !std::isfinite(parameters[0]) || std::fabs(parameters[0]) >= 4)
		return;
	memcpy(lens + 12, &kDistortionMoved, 4);
	g_warp[0] = parameters[0];
	g_warp[1] = parameters[1];
	g_warp[2] = words[2] != 0 ? 1.0f : 0.0f;
	g_warp_frame = frame();
}

// Every non-indexed draw. True if the game's own draw must not run.
bool replace_taa(command_list *cmd);
bool on_draw(command_list *cmd)
{
	const List *list = cmd->get_private_data<List>();
	if (list == nullptr)
		return false;
	switch (list->pixel_hash)
	{
	case kTaaShader12:
		return replace_taa(cmd);
	case kUpscaleShader12:
	{
		const std::lock_guard lock(g_mutex);
		return upscale(cmd, *list);
	}
	case kSharpenShader12:
	{
		const std::lock_guard lock(g_mutex);
		return skip_sharpening(cmd, *list);
	}
	case kTonemapShader12:
	case kTonemapSdrShader12:
	{
		const std::lock_guard lock(g_mutex);
		take_distortion(*list);
		return false;
	}
	}
	return skip_bloom(cmd);
}

// Runs DLAA in place of the TAA draw. False leaves the game's own TAA to run.
bool replace_taa(command_list *cmd)
{
	const List *list = cmd->get_private_data<List>();
	if (list == nullptr || list->pixel_hash != kTaaShader12)
		return false;
	const std::lock_guard lock(g_mutex);
	g_last_taa = frame();
	if (!g_host.settings->enabled)
		return g_status = "off, the game's TAA is running", false;
	if (g_engine.failed)
		return g_status = "failed, see re3dlaa.log", false;
	if (!drawable(*list))
		return g_status = "the TAA draw's state is not known, the game's TAA is running", false;

	device *const owner = cmd->get_device();
	Inputs inputs;
	if (!read_inputs(owner, *list, inputs))
		return g_status = "could not read the TAA inputs, the game's TAA is running", false;
	const bool scaled = inputs.width < g_screen_width;
	g_render_width = inputs.width;
	g_render_height = inputs.height;
	const DXGI_FORMAT target_format = target_format_of(owner, *list);

	if (!g_engine.initialize(reinterpret_cast<ID3D12Device *>(owner->get_native())))
		return g_status = "failed, see re3dlaa.log", false;
	auto *native = reinterpret_cast<ID3D12GraphicsCommandList *>(cmd->get_native());
	const float sign = g_flip_jitter ? -1.0f : 1.0f;
	g_jitter[0] = inputs.projection[2] * inputs.width * -0.5f * sign;
	g_jitter[1] = inputs.projection[3] * inputs.height * 0.5f * sign;
#ifdef RE3_DEV
	log_jitter();
#endif
	const float none[2]{};
	const float *const jitter_in_motion = g_remove_jitter ? inputs.projection + 2 : none;
	const D3D12_CPU_DESCRIPTOR_HANDLE target{ static_cast<SIZE_T>(list->targets[0].handle) };
	// First, while the game's root signature and arguments are still bound.
	const bool game_exposure = g_engine.prepare_exposure(native, reinterpret_cast<ID3D12RootSignature *>(list->graphics.layout), frame());
	ID3D12Resource *const exposure = game_exposure ? g_engine.exposure.resource : nullptr;
	// Super Resolution hands DLSS already-exposed colour, so its feature always has an exposure.
	if (scaled)
		g_engine.exposed = true;
	const UINT out_width = g_upscale_width > inputs.width ? g_upscale_width : g_screen_width;
	const UINT out_height = g_upscale_width > inputs.width ? g_upscale_height : g_screen_height;
	bool done = g_engine.ensure(native, inputs.width, inputs.height, scaled ? out_width : inputs.width,
		scaled ? out_height : inputs.height, g_model);
	if (done)
	{
		g_engine.prepare(native, inputs.textures, inputs.formats, jitter_in_motion, scaled ? 0.0f : g_highlight_limit);
		if (scaled)
		{
			// The raw jittered samples go through: only bright outliers are compressed before bloom.
			g_engine.blit(native, inputs.textures[0], inputs.formats[0], exposure, target, target_format,
				inputs.width, inputs.height, g_highlight_limit, 1.0f);
			g_sr_frame = frame();
			if (g_upscaled_frame == ~0ull || frame() - g_upscaled_frame > 2)
				g_status = "Super Resolution is waiting for the game's upscale";
		}
		else
		{
			g_sr_frame = ~0ull;
			done = g_engine.evaluate(native, g_jitter, frame(), exposure);
			if (done)
			{
				g_engine.show(native, exposure, target, target_format, g_sharpness, g_bloom && exposure ? 0.20f : 0.0f, 0.5f, nullptr);
				g_status = "DLAA running (DirectX 12)";
			}
		}
	}
	if (game_exposure)
		dlss12::transition(native, &g_engine.exposure.resource, 1, dlss12::kExposureRead, D3D12_RESOURCE_STATE_RENDER_TARGET);
	restore(cmd, *list);
	if (!done)
		g_status = "failed, see re3dlaa.log";
	return done;
}

// Waits for the GPU and releases everything.
void stop()
{
	capture_end();
	if (g_engine.device == nullptr)
		return;
	if (g_queue != nullptr)
		g_queue->wait_idle();
	g_engine.stop();
}

void destroy_device(device *owner)
{
	const std::lock_guard lock(g_mutex);
	hdr_borderless::device_gone(owner->get_native());
	if (reinterpret_cast<ID3D12Device *>(owner->get_native()) != g_engine.device)
		return;
	stop();
	g_queue = nullptr;
}

void present(effect_runtime *runtime)
{
	const bool toggle = ((GetAsyncKeyState(VK_F8) | GetAsyncKeyState(VK_F9)) & 0x8000) != 0;
	if (g_host.settings->hotkeys && toggle && !g_toggle_down)
		g_host.settings->enabled = !g_host.settings->enabled;
	g_toggle_down = toggle;
	const std::lock_guard lock(g_mutex);
	g_queue = runtime->get_command_queue();
	hdr_borderless::install(runtime->get_native(), runtime->get_device()->get_native());
	const resource_desc back = runtime->get_device()->get_resource_desc(runtime->get_current_back_buffer());
	g_screen_width = back.texture.width;
	g_screen_height = back.texture.height;
	g_engine.collect(false);
#ifdef RE3_DEV
	capture_step();
	picture_step();
#endif
	if (g_status != g_logged)
		log("DLAA: %s", g_logged = g_status);
}

void overlay()
{
	const std::lock_guard lock(g_mutex);
	// Same order and wording as the DirectX 11 menu.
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
		ImGui::Text("Camera uploads changed: %u", g_widened_count.load());
	}
	if (ImGui::Checkbox("Texture mip bias (upscaling)", &g_mip_enabled))
		WritePrivateProfileStringW(L"DLAA", L"MipBias", g_mip_enabled ? L"1" : L"0", g_ini.c_str());
	if (g_mip_enabled)
	{
		ImGui::SliderFloat("Extra mip bias", &g_mip_offset, -1.5f, 0.5f, "%.2f");
		if (ImGui::IsItemDeactivatedAfterEdit())
			WritePrivateProfileStringW(L"DLAA", L"MipBiasOffset", std::to_wstring(g_mip_offset).c_str(), g_ini.c_str());
		ImGui::TextUnformatted("DirectX 12: mip bias and render scale changes need a game restart for textures.");
	}
	if (ImGui::Checkbox("Apply lens distortion after DLSS", &g_fix_distortion))
		WritePrivateProfileStringW(L"DLAA", L"FixDistortion", g_fix_distortion ? L"1" : L"0", g_ini.c_str());
	if (g_warp_frame != ~0ull && frame() - g_warp_frame < 30)
		ImGui::Text("Lens distortion moved: %.3f", g_warp[0]);
	if (ImGui::Checkbox("Native resolution in cutscenes", &g_cutscene_native))
		WritePrivateProfileStringW(L"DLAA", L"CutsceneNative", g_cutscene_native ? L"1" : L"0", g_ini.c_str());
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Cutscenes have no TAA pass, so DLSS cannot run there. Needs REFramework. While one plays,\nImage Quality goes to 100% and returns to your Render scale when gameplay resumes.");
	if (ImGui::Checkbox("Bloom", &g_bloom))
		WritePrivateProfileStringW(L"DLAA", L"Bloom", g_bloom ? L"1" : L"0", g_ini.c_str());
	if (ImGui::Checkbox("Skip game sharpening while upscaling", &g_skip_sharpening))
		WritePrivateProfileStringW(L"DLAA", L"SkipSharpening", g_skip_sharpening ? L"1" : L"0", g_ini.c_str());
	if (g_sharpen_skipped_frame != ~0ull && frame() - g_sharpen_skipped_frame < 30)
		ImGui::TextUnformatted("Game sharpening skipped.");
	hdr_borderless::overlay();
	const bool seen = g_last_taa != ~0ull && frame() - g_last_taa < 60;
	ImGui::Text("Status: %s", seen ? g_status : "waiting for the game's TAA pass (set Anti-Aliasing to TAA)");
	if (g_engine.failed)
	{
		ImGui::Text("NGX error 0x%08x", g_engine.last_error);
		if (ImGui::Button("Retry"))
			stop();
	}
	if (seen && g_engine.last_eval != ~0ull)
		ImGui::Text("%ux%u -> %ux%u, jitter %+.3f %+.3f px", g_engine.width, g_engine.height, g_engine.out_width, g_engine.out_height, g_jitter[0], g_jitter[1]);
#ifdef RE3_DEV
	ImGui::Separator();
	ImGui::TextUnformatted("Development checks (not saved)");
	ImGui::Checkbox("Flip jitter sign", &g_flip_jitter);
	ImGui::Checkbox("Remove jitter from motion", &g_remove_jitter);
	if (ImGui::Button("Capture 3 frames (F11)"))
		g_capture_request = true;
	ImGui::Text("Captures done: %u", g_captures);
#endif
	ImGui::Separator();
	if (ImGui::Checkbox("Enable hotkeys", &g_host.settings->hotkeys))
		WritePrivateProfileStringW(L"DLAA", L"EnableHotkeys", g_host.settings->hotkeys ? L"1" : L"0", g_ini.c_str());
}
}
