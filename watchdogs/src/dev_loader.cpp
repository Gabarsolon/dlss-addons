// Watch Dogs adaptation of tools/hot-reload. ReShade owns this stable loader;
// every rendering callback belongs to a copy of wddlss_core.dll.
#define ImTextureID ImU64
#include "dev_api.h"
#include <cstdio>
#include <cstdarg>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

using namespace reshade::api;
namespace {
std::wstring g_dir;
HMODULE g_owner;
const wddev::Core *g_core = nullptr;
std::shared_mutex g_gate;
std::mutex g_cache_mutex;
FILETIME g_stamp = {};
unsigned g_attempt = 0, g_generation = 0, g_frames = 0;
thread_local bool g_inside = false;
struct Inside
{
	Inside() { g_inside = true; }
	~Inside() { g_inside = false; }
};
struct Stage
{
	pipeline_subobject_type type;
	std::vector<uint8_t> code;
};
struct Pipeline
{
	device *owner;
	pipeline handle;
	std::vector<Stage> stages;
};
// Keep bytecode, not COM references: native destruction must still reach ReShade.
// Replaying this cache lets new core code recognise shaders created before it.
std::unordered_map<uint64_t, std::shared_ptr<Pipeline>> g_pipelines;

void log(const char *format, ...)
{
	FILE *file = _wfopen((g_dir + L"\\wddlss-loader.log").c_str(), L"a");
	if (!file) return;
	va_list args;
	va_start(args, format);
	vfprintf(file, format, args);
	va_end(args);
	fputc('\n', file);
	fclose(file);
}

void try_load()
{
	const std::wstring source = g_dir + L"\\wddlss_core.dll";
	WIN32_FILE_ATTRIBUTE_DATA before, after;
	if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &before) ||
		CompareFileTime(&before.ftLastWriteTime, &g_stamp) == 0)
		return;
	CreateDirectoryW((g_dir + L"\\wddlss_loaded").c_str(), nullptr);
	const std::wstring copy = g_dir + L"\\wddlss_loaded\\core_" +
		std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(++g_attempt) + L".dll";
	if (!CopyFileW(source.c_str(), copy.c_str(), FALSE))
		return;
	if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &after) ||
		CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime) != 0 ||
		before.nFileSizeHigh != after.nFileSizeHigh || before.nFileSizeLow != after.nFileSizeLow)
	{
		DeleteFileW(copy.c_str());
		return;
	}
	HMODULE module = LoadLibraryW(copy.c_str());
	if (!module) { log("LoadLibrary failed: %lu; keeping current core", GetLastError()); return; }
	const auto get = reinterpret_cast<wddev::GetCore>(GetProcAddress(module, "wd_get_core_api"));
	const wddev::Core *next = get ? get(wddev::kVersion, sizeof(wddev::Core)) : nullptr;
	if (!next || next->version != wddev::kVersion || next->size != sizeof(wddev::Core) ||
		!next->start || !next->stop || !next->init_pipeline || !next->destroy_pipeline ||
		!next->destroy_device || !next->draw || !next->draw_indexed || !next->indirect ||
		!next->dispatch || !next->present || !next->overlay)
	{
		log("Rejected incompatible core; keeping current core");
		FreeLibrary(module);
		DeleteFileW(copy.c_str());
		return;
	}
	const std::unique_lock lock(g_gate);
	const Inside inside;
	const wddev::Host host = { g_owner, reshade::internal::get_reshade_module_handle(),
		g_dir.c_str(), imgui_function_table_instance() };
	if (!next->start(&host))
	{
		log("Core start failed; keeping current core");
		next->stop();
		FreeLibrary(module);
		DeleteFileW(copy.c_str());
		return;
	}
	if (g_core) g_core->stop();
	g_core = next;
	std::vector<std::shared_ptr<Pipeline>> pipelines;
	{
		const std::lock_guard cache(g_cache_mutex);
		for (const auto &entry : g_pipelines) pipelines.push_back(entry.second);
	}
	for (const auto &entry : pipelines)
		for (const Stage &stage : entry->stages)
		{
			shader_desc desc = {};
			desc.code = stage.code.data();
			desc.code_size = stage.code.size();
			const pipeline_subobject subobject = { stage.type, 1, &desc };
			g_core->init_pipeline(entry->owner, {}, 1, &subobject, entry->handle);
		}
	g_stamp = before.ftLastWriteTime;
	++g_generation;
	log("Loaded core generation %u; replayed %zu pipelines", g_generation, pipelines.size());
	// Accepted copies stay mapped until process exit, as in tools/hot-reload.
}

void init_pipeline(device *owner, pipeline_layout layout, uint32_t count,
	const pipeline_subobject *subobjects, pipeline handle)
{
	if (g_inside || owner->get_api() != device_api::d3d11) return;
	const std::shared_lock lock(g_gate);
	const Inside inside;
	auto entry = std::make_shared<Pipeline>();
	entry->owner = owner;
	entry->handle = handle;
	for (uint32_t i = 0; i < count; ++i)
	{
		const auto type = subobjects[i].type;
		if (type != pipeline_subobject_type::pixel_shader &&
			type != pipeline_subobject_type::vertex_shader &&
			type != pipeline_subobject_type::compute_shader) continue;
		const auto *desc = static_cast<const shader_desc *>(subobjects[i].data);
		if (!desc || !desc->code || !desc->code_size) continue;
		const auto *code = static_cast<const uint8_t *>(desc->code);
		entry->stages.push_back({ type, { code, code + desc->code_size } });
	}
	if (!entry->stages.empty())
	{
		const std::lock_guard cache(g_cache_mutex);
		g_pipelines[handle.handle] = std::move(entry);
	}
	if (g_core) g_core->init_pipeline(owner, layout, count, subobjects, handle);
}
void destroy_pipeline(device *owner, pipeline handle)
{
	if (owner->get_api() != device_api::d3d11) return;
	if (g_inside)
	{
		const std::lock_guard cache(g_cache_mutex);
		g_pipelines.erase(handle.handle);
		return;
	}
	const std::shared_lock lock(g_gate);
	const Inside inside;
	{
		const std::lock_guard cache(g_cache_mutex);
		g_pipelines.erase(handle.handle);
	}
	if (g_core) g_core->destroy_pipeline(owner, handle);
}
void destroy_device(device *owner)
{
	if (g_inside || owner->get_api() != device_api::d3d11) return;
	const std::shared_lock lock(g_gate);
	const Inside inside;
	if (g_core) g_core->destroy_device(owner);
	const std::lock_guard cache(g_cache_mutex);
	for (auto it = g_pipelines.begin(); it != g_pipelines.end(); )
		if (it->second->owner == owner) it = g_pipelines.erase(it); else ++it;
}

// Forward all draws, including unrecognised shaders, plus compute/indirect work.
// Re-entrant events from the core's own D3D calls must not acquire g_gate again.
bool draw(command_list *cmd, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	if (g_inside || cmd->get_device()->get_api() != device_api::d3d11) return false;
	const std::shared_lock lock(g_gate); const Inside inside;
	return g_core && g_core->draw(cmd, a, b, c, d);
}
bool draw_indexed(command_list *cmd, uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e)
{
	if (g_inside || cmd->get_device()->get_api() != device_api::d3d11) return false;
	const std::shared_lock lock(g_gate); const Inside inside;
	return g_core && g_core->draw_indexed(cmd, a, b, c, d, e);
}
bool indirect(command_list *cmd, indirect_command type, resource buffer, uint64_t offset, uint32_t count, uint32_t stride)
{
	if (g_inside || cmd->get_device()->get_api() != device_api::d3d11) return false;
	const std::shared_lock lock(g_gate); const Inside inside;
	return g_core && g_core->indirect(cmd, type, buffer, offset, count, stride);
}
bool dispatch(command_list *cmd, uint32_t x, uint32_t y, uint32_t z)
{
	if (g_inside || cmd->get_device()->get_api() != device_api::d3d11) return false;
	const std::shared_lock lock(g_gate); const Inside inside;
	return g_core && g_core->dispatch(cmd, x, y, z);
}
void present(effect_runtime *runtime)
{
	if (g_inside || runtime->get_device()->get_api() != device_api::d3d11) return;
	if (++g_frames % 30 == 1) try_load();
	const std::shared_lock lock(g_gate); const Inside inside;
	if (g_core) g_core->present(runtime);
}
void overlay(effect_runtime *runtime)
{
	if (g_inside || runtime->get_device()->get_api() != device_api::d3d11) return;
	const std::shared_lock lock(g_gate); const Inside inside;
	ImGui::Text("Development core: version %u", g_generation);
	if (g_core) g_core->overlay(runtime);
	else ImGui::TextUnformatted("Waiting for wddlss_core.dll; see wddlss-loader.log.");
}
}

extern "C" __declspec(dllexport) const char *NAME = "Watch Dogs DLSS";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "Development loader; reloads wddlss_core.dll while the game runs.";
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		if (!reshade::register_addon(module)) return FALSE;
		g_owner = module;
		wchar_t path[MAX_PATH];
		GetModuleFileNameW(module, path, MAX_PATH);
		g_dir = path;
		g_dir.resize(g_dir.find_last_of(L'\\'));
		reshade::register_event<reshade::addon_event::init_pipeline>(init_pipeline);
		reshade::register_event<reshade::addon_event::destroy_pipeline>(destroy_pipeline);
		reshade::register_event<reshade::addon_event::destroy_device>(destroy_device);
		reshade::register_event<reshade::addon_event::draw>(draw);
		reshade::register_event<reshade::addon_event::draw_indexed>(draw_indexed);
		reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(indirect);
		reshade::register_event<reshade::addon_event::dispatch>(dispatch);
		reshade::register_event<reshade::addon_event::reshade_present>(present);
		reshade::register_overlay("Watch Dogs DLAA", overlay);
	}
	else if (reason == DLL_PROCESS_DETACH)
		reshade::unregister_addon(module);
	return TRUE;
}
