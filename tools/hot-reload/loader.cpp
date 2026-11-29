// Hot reload loader for D3D11 ReShade add-on development.
//
// This is the add-on ReShade loads. It keeps the hooks, the shader hashes and the
// settings, and runs the code in core.dll from a copy, loading a new copy
// whenever core.dll changes. Old copies stay loaded until the game exits, so
// nothing can be left pointing into unmapped code.

#include <imgui.h>
#include <reshade.hpp>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include "host.h"

using namespace reshade::api;

namespace {

Host g_host = {};
std::mutex g_shader_mutex;
std::unordered_map<uint64_t, uint32_t> g_shaders;

std::shared_mutex g_core_mutex;
core_draw_fn g_draw = nullptr;
core_stop_fn g_stop = nullptr;
FILETIME g_core_time = {};
int g_generation = 0;

void try_load()
{
	const std::wstring dir = g_host.dir;
	const std::wstring source = dir + L"\\core.dll";
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &data) ||
		CompareFileTime(&data.ftLastWriteTime, &g_core_time) == 0)
		return;
	// run a copy, so that core.dll itself can be overwritten
	CreateDirectoryW((dir + L"\\core_loaded").c_str(), nullptr);
	const std::wstring copy = dir + L"\\core_loaded\\core" + std::to_wstring(GetCurrentProcessId()) + L"_" +
		std::to_wstring(g_generation) + L".dll";
	if (!CopyFileW(source.c_str(), copy.c_str(), FALSE))
		return; // still being written
	const HMODULE module = LoadLibraryW(copy.c_str());
	if (module == nullptr)
		return;
	const auto draw = reinterpret_cast<core_draw_fn>(GetProcAddress(module, "core_draw"));
	const auto stop = reinterpret_cast<core_stop_fn>(GetProcAddress(module, "core_stop"));
	if (draw == nullptr || stop == nullptr)
		return;

	const std::unique_lock<std::shared_mutex> lock(g_core_mutex);
	if (g_stop != nullptr)
		g_stop();
	g_draw = draw;
	g_stop = stop;
	g_core_time = data.ftLastWriteTime;
	g_host.status[0] = 0;
	++g_generation;
}

bool handle(command_list *cmd_list)
{
	if (cmd_list->get_device()->get_api() != device_api::d3d11)
		return false;
	auto *context = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());
	ID3D11PixelShader *shader = nullptr;
	context->PSGetShader(&shader, nullptr, nullptr);
	if (shader == nullptr)
		return false;
	uint32_t hash = 0;
	{
		const std::lock_guard<std::mutex> lock(g_shader_mutex);
		const auto it = g_shaders.find(reinterpret_cast<uint64_t>(shader));
		if (it != g_shaders.end())
			hash = it->second;
	}
	shader->Release();
	const std::shared_lock<std::shared_mutex> lock(g_core_mutex);
	return hash != 0 && g_draw != nullptr && g_draw(context, hash, &g_host);
}

bool on_draw(command_list *cmd_list, uint32_t, uint32_t, uint32_t, uint32_t) { return handle(cmd_list); }
bool on_draw_indexed(command_list *cmd_list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) { return handle(cmd_list); }

void on_init_pipeline(device *device, pipeline_layout, uint32_t count, const pipeline_subobject *subobjects, pipeline handle)
{
	if (device->get_api() != device_api::d3d11)
		return;
	for (uint32_t i = 0; i < count; ++i)
	{
		if (subobjects[i].type != pipeline_subobject_type::pixel_shader)
			continue;
		const auto *desc = static_cast<const shader_desc *>(subobjects[i].data);
		const auto *bytes = static_cast<const uint8_t *>(desc->code);
		uint32_t hash = 2166136261u;
		for (size_t k = 0; k < desc->code_size; ++k)
			hash = (hash ^ bytes[k]) * 16777619u;
		const std::lock_guard<std::mutex> lock(g_shader_mutex);
		g_shaders[handle.handle] = hash;
	}
}

void on_destroy_pipeline(device *, pipeline handle)
{
	const std::lock_guard<std::mutex> lock(g_shader_mutex);
	g_shaders.erase(handle.handle);
}

void on_present(effect_runtime *)
{
	if (++g_host.frame % 30 == 1)
		try_load();
}

void draw_overlay(effect_runtime *)
{
	bool enabled = g_host.enabled != 0;
	if (ImGui::Checkbox("Enabled", &enabled))
		g_host.enabled = enabled;
	for (int i = 0; i < 8; ++i)
		ImGui::SliderFloat(("Value " + std::to_string(i)).c_str(), &g_host.value[i], 0.0f, 1.0f);
	ImGui::TextUnformatted(g_host.status);
	ImGui::Text("Code version loaded: %d", g_generation);
}

} // namespace

extern "C" __declspec(dllexport) const char *NAME = "Hot reload loader";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "Reloads core.dll while the game runs (development tool).";

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		if (!reshade::register_addon(module))
			return FALSE;
		GetModuleFileNameW(module, g_host.dir, MAX_PATH);
		*wcsrchr(g_host.dir, L'\\') = 0;
		g_host.enabled = 1;
		reshade::register_event<reshade::addon_event::init_pipeline>(on_init_pipeline);
		reshade::register_event<reshade::addon_event::destroy_pipeline>(on_destroy_pipeline);
		reshade::register_event<reshade::addon_event::draw>(on_draw);
		reshade::register_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
		reshade::register_event<reshade::addon_event::reshade_present>(on_present);
		reshade::register_overlay(nullptr, draw_overlay);
	}
	else if (reason == DLL_PROCESS_DETACH)
		reshade::unregister_addon(module);
	return TRUE;
}
