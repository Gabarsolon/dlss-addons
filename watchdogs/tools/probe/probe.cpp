// Watch Dogs render probe (ReShade add-on, D3D11, read-only).
// F10 records 3 frames: fullscreen draws and dispatches with shaders, textures and
// constant buffers, plus one geometry draw per render target set.
// Output: wdprobe\ next to the add-on.

#include <reshade.hpp>
#include <d3d11.h>
#include <cstdio>
#include <cstdint>
#include <mutex>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>

using namespace reshade::api;

namespace {

std::mutex g_mutex;
std::unordered_map<uint64_t, uint32_t> g_shader_hash;
std::string g_dir;
FILE *g_log = nullptr;
int g_frames_left = 0;
int g_capture_index = 0;
bool g_key_down = false;
uint32_t g_event = 0;

struct PendingBuffer { ID3D11Buffer *staging; UINT size; uint32_t event; char stage; UINT slot; };
std::vector<PendingBuffer> g_pending;
std::unordered_set<uint64_t> g_seen_geometry;
std::unordered_set<std::string> g_seen_offsets;

uint32_t fnv1a(const void *data, size_t size)
{
	const uint8_t *p = static_cast<const uint8_t *>(data);
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < size; ++i)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

// Which engine code creates each screen sized render target (module+offset stack).
void on_init_resource(device *, const resource_desc &desc, const subresource_data *, resource_usage, resource handle)
{
	if (desc.type != resource_type::texture_2d || desc.texture.width < 640 ||
		(desc.usage & (resource_usage::render_target | resource_usage::depth_stencil | resource_usage::unordered_access)) == resource_usage::undefined)
		return;
	void *frames[40];
	const USHORT count = RtlCaptureStackBackTrace(0, 40, frames, nullptr);

	const std::lock_guard<std::mutex> lock(g_mutex);
	FILE *f = fopen((g_dir + "\\targets.txt").c_str(), "a");
	if (f == nullptr)
		return;
	fprintf(f, "res=%p %ux%u fmt=%u samples=%u stack:", reinterpret_cast<void *>(handle.handle),
		desc.texture.width, desc.texture.height, static_cast<unsigned>(desc.texture.format), desc.texture.samples);
	for (USHORT i = 0; i < count; ++i)
	{
		HMODULE module = nullptr;
		char name[MAX_PATH] = "?";
		if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				static_cast<LPCSTR>(frames[i]), &module))
			GetModuleFileNameA(module, name, MAX_PATH);
		const char *base = strrchr(name, '\\');
		fprintf(f, " %s+%llx", base != nullptr ? base + 1 : name,
			static_cast<unsigned long long>(static_cast<char *>(frames[i]) - reinterpret_cast<char *>(module)));
	}
	fputc('\n', f);
	fclose(f);
}

// Experiment: the engine's frame setup renders at size * 2.0 when supersampling.
// Point that load at our own factor and force the branch. Offsets are for the
// current Disrupt_b64.dll and are verified before writing.
void on_init_pipeline(device *, pipeline_layout,uint32_t count, const pipeline_subobject *subobjects, pipeline handle)
{
	for (uint32_t i = 0; i < count; ++i)
	{
		const char *prefix = nullptr;
		switch (subobjects[i].type)
		{
		case pipeline_subobject_type::vertex_shader: prefix = "vs"; break;
		case pipeline_subobject_type::pixel_shader: prefix = "ps"; break;
		case pipeline_subobject_type::compute_shader: prefix = "cs"; break;
		default: continue;
		}

		const auto *desc = static_cast<const shader_desc *>(subobjects[i].data);
		if (desc == nullptr || desc->code_size == 0)
			continue;

		const uint32_t hash = fnv1a(desc->code, desc->code_size);
		const std::lock_guard<std::mutex> lock(g_mutex);
		g_shader_hash[handle.handle] = hash;

		char path[MAX_PATH];
		snprintf(path, sizeof(path), "%s\\shaders\\%s_%08x.cso", g_dir.c_str(), prefix, hash);
		if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES)
			continue;
		if (FILE *f = fopen(path, "wb"))
		{
			fwrite(desc->code, 1, desc->code_size, f);
			fclose(f);
		}
	}
}

uint32_t hash_of(ID3D11DeviceChild *shader)
{
	const auto it = g_shader_hash.find(reinterpret_cast<uint64_t>(shader));
	return it != g_shader_hash.end() ? it->second : 0;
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
		fprintf(g_log, "    %s%u res=%p %ux%u fmt=%d mips=%u array=%u samples=%u\n",
			label, slot, resource, d.Width, d.Height, static_cast<int>(d.Format), d.MipLevels, d.ArraySize, d.SampleDesc.Count);
	}
	else
	{
		fprintf(g_log, "    %s%u res=%p dimension=%d\n", label, slot, resource, static_cast<int>(dimension));
	}
	resource->Release();
}

void queue_constant_buffers(ID3D11DeviceContext *ctx, char stage)
{
	ID3D11Buffer *buffers[8] = {};
	if (stage == 'v') ctx->VSGetConstantBuffers(0, 8, buffers);
	else if (stage == 'p') ctx->PSGetConstantBuffers(0, 8, buffers);
	else ctx->CSGetConstantBuffers(0, 8, buffers);

	ID3D11Device *dev = nullptr;
	ctx->GetDevice(&dev);

	for (UINT slot = 0; slot < 8; ++slot)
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
		if (desc.ByteWidth <= 4096 && SUCCEEDED(dev->CreateBuffer(&staging_desc, nullptr, &staging)))
		{
			ctx->CopyResource(staging, buffers[slot]);
			g_pending.push_back({ staging, desc.ByteWidth, g_event, stage, slot });
		}
		fprintf(g_log, "    %ccb%u res=%p size=%u\n", stage, slot, buffers[slot], desc.ByteWidth);
		buffers[slot]->Release();
	}
	dev->Release();
}

void record_graphics(command_list *cmd_list, uint32_t vertices, uint32_t instances)
{
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_frames_left == 0 || g_log == nullptr)
		return;
	++g_event;

	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());
	const bool fullscreen = vertices <= 6 && instances <= 1;

	ID3D11RenderTargetView *rtvs[8] = {};
	ID3D11DepthStencilView *dsv = nullptr;
	ctx->OMGetRenderTargets(8, rtvs, &dsv);

	uint64_t key = reinterpret_cast<uint64_t>(dsv);
	for (ID3D11RenderTargetView *rtv : rtvs)
		key = key * 1099511628211ull ^ reinterpret_cast<uint64_t>(rtv);

	{
		D3D11_VIEWPORT v[8] = {}; UINT n = 8;
		ctx->RSGetViewports(&n, v);
		if (n != 0 && v[0].Width >= 1280 && g_seen_offsets.insert(std::to_string(v[0].TopLeftX) + " " + std::to_string(v[0].TopLeftY) + " " + std::to_string(v[0].Width)).second)
			fprintf(g_log, "VIEWPORT event=%u topleft=%.4f,%.4f size=%.4fx%.4f\n", g_event, v[0].TopLeftX, v[0].TopLeftY, v[0].Width, v[0].Height);
	}

	// one geometry draw per render target set and pixel shader
	ID3D11PixelShader *key_ps = nullptr;
	ctx->PSGetShader(&key_ps, nullptr, nullptr);
	if (rtvs[3] != nullptr)
		key = key * 1099511628211ull ^ hash_of(key_ps);
	if (key_ps != nullptr)
		key_ps->Release();

	if (fullscreen || g_seen_geometry.insert(key).second)
	{
		ID3D11VertexShader *vs = nullptr;
		ID3D11PixelShader *ps = nullptr;
		ctx->VSGetShader(&vs, nullptr, nullptr);
		ctx->PSGetShader(&ps, nullptr, nullptr);
		D3D11_VIEWPORT vp = {};
		UINT vp_count = 1;
		ctx->RSGetViewports(&vp_count, &vp);

		fprintf(g_log, "[%u] %s ctx=%p vertices=%u instances=%u vs=%08x ps=%08x viewport=%gx%g\n",
			g_event, fullscreen ? "FULLSCREEN" : "GEOMETRY", ctx, vertices, instances,
			hash_of(vs), hash_of(ps), vp.Width, vp.Height);

		for (UINT i = 0; i < 8; ++i)
			if (rtvs[i] != nullptr)
				log_view("rt", i, rtvs[i]);
		if (dsv != nullptr)
			log_view("depth", 0, dsv);

		ID3D11ShaderResourceView *srvs[24] = {};
		ctx->PSGetShaderResources(0, 24, srvs);
		for (UINT i = 0; i < 24; ++i)
		{
			if (srvs[i] == nullptr)
				continue;
			if (fullscreen)
				log_view("t", i, srvs[i]);
			srvs[i]->Release();
		}

		queue_constant_buffers(ctx, 'v');
		if (fullscreen)
			queue_constant_buffers(ctx, 'p');

		if (vs != nullptr) vs->Release();
		if (ps != nullptr) ps->Release();
	}

	for (ID3D11RenderTargetView *rtv : rtvs)
		if (rtv != nullptr)
			rtv->Release();
	if (dsv != nullptr)
		dsv->Release();
}

bool on_draw(command_list *cmd_list, uint32_t vertices, uint32_t instances, uint32_t, uint32_t)
{
	record_graphics(cmd_list, vertices, instances);
	return false;
}

bool on_draw_indexed(command_list *cmd_list, uint32_t indices, uint32_t instances, uint32_t, int32_t, uint32_t)
{
	record_graphics(cmd_list, indices, instances);
	return false;
}

bool on_dispatch(command_list *cmd_list, uint32_t x, uint32_t y, uint32_t z)
{
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_frames_left == 0 || g_log == nullptr)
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
			log_view("t", i, srvs[i]);
			srvs[i]->Release();
		}

	ID3D11UnorderedAccessView *uavs[8] = {};
	ctx->CSGetUnorderedAccessViews(0, 8, uavs);
	for (UINT i = 0; i < 8; ++i)
		if (uavs[i] != nullptr)
		{
			log_view("u", i, uavs[i]);
			uavs[i]->Release();
		}

	queue_constant_buffers(ctx, 'c');
	return false;
}

void flush_buffers(ID3D11DeviceContext *immediate)
{
	for (const PendingBuffer &pending : g_pending)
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
		pending.staging->Release();
	}
	g_pending.clear();
}

void on_present(effect_runtime *runtime)
{
	const bool down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
	const bool pressed = down && !g_key_down;
	g_key_down = down;

	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_frames_left > 0)
	{
		if (--g_frames_left > 0)
		{
			fprintf(g_log, "=== PRESENT ===\n");
			g_seen_geometry.clear();
			g_seen_offsets.clear();
			return;
		}

		auto *dev = reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native());
		ID3D11DeviceContext *immediate = nullptr;
		dev->GetImmediateContext(&immediate);
		flush_buffers(immediate);
		immediate->Release();
		fclose(g_log);
		g_log = nullptr;
		reshade::log::message(reshade::log::level::info, "wdprobe: capture written");
	}
	else if (pressed)
	{
		char path[MAX_PATH];
		snprintf(path, sizeof(path), "%s\\capture_%02d.txt", g_dir.c_str(), g_capture_index++);
		g_log = fopen(path, "w");
		if (g_log == nullptr)
			return;
		g_frames_left = 3;
		g_event = 0;
		g_seen_geometry.clear();
			g_seen_offsets.clear();
	}
}

void on_destroy_pipeline(device *, pipeline handle)
{
	const std::lock_guard<std::mutex> lock(g_mutex);
	g_shader_hash.erase(handle.handle);
}

}

extern "C" __declspec(dllexport) const char *NAME = "Watch Dogs Probe";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "F10 records the post-processing passes of three frames.";

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		if (!reshade::register_addon(module))
			return FALSE;

		char path[MAX_PATH];
		GetModuleFileNameA(module, path, MAX_PATH);
		g_dir = path;
		g_dir.resize(g_dir.find_last_of('\\'));
		g_dir += "\\wdprobe";
		CreateDirectoryA(g_dir.c_str(), nullptr);
		CreateDirectoryA((g_dir + "\\shaders").c_str(), nullptr);

		reshade::register_event<reshade::addon_event::init_resource>(on_init_resource);
		reshade::register_event<reshade::addon_event::init_pipeline>(on_init_pipeline);
		reshade::register_event<reshade::addon_event::destroy_pipeline>(on_destroy_pipeline);
		reshade::register_event<reshade::addon_event::draw>(on_draw);
		reshade::register_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
		reshade::register_event<reshade::addon_event::dispatch>(on_dispatch);
		reshade::register_event<reshade::addon_event::reshade_present>(on_present);
	}
	else if (reason == DLL_PROCESS_DETACH)
	{
		reshade::unregister_addon(module);
	}
	return TRUE;
}
