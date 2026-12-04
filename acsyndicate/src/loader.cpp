// AC Syndicate DLSS: the part ReShade loads. It keeps the shader hashes, the
// settings and the hooks. In a development build it runs acsdlss_core.dll from a
// copy, loading a new copy whenever that file changes (old copies stay loaded
// until the game exits, so nothing can be left pointing into unmapped code). In
// the release (ACS_SINGLE) core.cpp is built into the same DLL.

#include <imgui.h>
#include <reshade.hpp>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <memory>
#include <vector>
#include <atomic>
#include "host.h"

using namespace reshade::api;

namespace {

Host g_host = {};
std::atomic<bool> g_game_draw_since_present{ false };
bool g_hotkeys_enabled = true;
bool g_character_vectors_enabled = true;
bool g_vehicle_vectors_enabled = false;
bool g_video_vsr_enabled = true;
unsigned g_video_vsr_quality = 2;
std::mutex g_shader_mutex;
std::unordered_map<uint64_t, uint32_t> g_shaders;

using core_shader_fn = void (*)(uint64_t, uint32_t, const void *, size_t);
using core_character_setting_fn = void (*)(bool);
using core_video_setting_fn = void (*)(bool, unsigned);

#ifdef ACS_SINGLE
core_draw_fn g_draw = core_draw;
core_clear_depth_fn g_clear = core_clear_depth;
core_samplers_fn g_samplers = core_samplers;
core_stop_fn g_stop = core_stop;
core_set_hotkeys_fn g_set_hotkeys = core_set_hotkeys;
core_character_setting_fn g_set_character_motion = core_set_character_motion;
core_character_setting_fn g_set_vehicle_motion = core_set_vehicle_motion;
core_video_setting_fn g_set_video_vsr = core_set_video_vsr;
int g_generation = 0;
void try_load() {}
#define CORE_READ_LOCK // nothing to swap, so nothing to guard
#else
// Keep original vertex/compute bytecode for development cores loaded later.
// GPU shader objects expose no supported API to retrieve it after creation.
core_shader_fn g_shader_update = nullptr;
core_character_setting_fn g_set_character_motion = nullptr;
core_character_setting_fn g_set_vehicle_motion = nullptr;
core_video_setting_fn g_set_video_vsr = nullptr;
struct CachedShader { uint32_t stage; std::vector<uint8_t> bytes; };
std::unordered_map<uint64_t, std::shared_ptr<CachedShader>> g_shader_blobs;
std::vector<std::pair<uint64_t, std::shared_ptr<CachedShader>>> g_shader_updates;
std::shared_mutex g_core_mutex;
core_draw_fn g_draw = nullptr;
core_clear_depth_fn g_clear = nullptr;
core_samplers_fn g_samplers = nullptr;
core_stop_fn g_stop = nullptr;
core_set_hotkeys_fn g_set_hotkeys = nullptr;
FILETIME g_core_time = {};
int g_generation = 0;

void try_load()
{
	const std::wstring dir = g_host.dir;
	const std::wstring source = dir + L"\\acsdlss_core.dll";
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &data) ||
		CompareFileTime(&data.ftLastWriteTime, &g_core_time) == 0)
		return;
	CreateDirectoryW((dir + L"\\acsdlss_loaded").c_str(), nullptr);
	const std::wstring copy = dir + L"\\acsdlss_loaded\\core" + std::to_wstring(GetCurrentProcessId()) + L"_" +
		std::to_wstring(g_generation) + L".dll";
	if (!CopyFileW(source.c_str(), copy.c_str(), FALSE))
		return; // still being written
	const HMODULE module = LoadLibraryW(copy.c_str());
	if (module == nullptr)
		return;
	const auto draw = reinterpret_cast<core_draw_fn>(GetProcAddress(module, "core_draw"));
	const auto clear = reinterpret_cast<core_clear_depth_fn>(GetProcAddress(module, "core_clear_depth"));
	const auto stop = reinterpret_cast<core_stop_fn>(GetProcAddress(module, "core_stop"));
	if (!draw || !clear || !stop)
		return;

	const std::unique_lock<std::shared_mutex> lock(g_core_mutex);
	if (g_stop != nullptr)
		g_stop();
	g_draw = draw;
	g_clear = clear;
	g_samplers = reinterpret_cast<core_samplers_fn>(GetProcAddress(module, "core_samplers"));
	g_stop = stop;
	g_set_hotkeys = reinterpret_cast<core_set_hotkeys_fn>(GetProcAddress(module, "core_set_hotkeys"));
	g_shader_update = reinterpret_cast<core_shader_fn>(GetProcAddress(module, "core_shader"));
	g_set_character_motion = reinterpret_cast<core_character_setting_fn>(GetProcAddress(module, "core_set_character_motion"));
	g_set_vehicle_motion = reinterpret_cast<core_character_setting_fn>(GetProcAddress(module, "core_set_vehicle_motion"));
	g_set_video_vsr = reinterpret_cast<core_video_setting_fn>(GetProcAddress(module, "core_set_video_vsr"));
	const auto has_video = reinterpret_cast<bool (*)()>(GetProcAddress(module, "core_has_video_vsr"));
	if (!has_video || !has_video()) g_set_video_vsr = nullptr;
	if (g_set_character_motion != nullptr) g_set_character_motion(g_character_vectors_enabled);
	if (g_set_vehicle_motion != nullptr) g_set_vehicle_motion(g_vehicle_vectors_enabled);
	if (g_set_video_vsr != nullptr) g_set_video_vsr(g_video_vsr_enabled, g_video_vsr_quality);
	if (g_shader_update != nullptr)
	{
		const std::lock_guard<std::mutex> shaders(g_shader_mutex);
		for (const auto &[handle, shader] : g_shader_blobs)
			g_shader_update(handle, shader->stage, shader->bytes.data(), shader->bytes.size());
		g_shader_updates.clear();
	}
	if (g_set_hotkeys != nullptr)
		g_set_hotkeys(g_hotkeys_enabled);
	g_core_time = data.ftLastWriteTime;
	g_host.failed = 0;
	g_host.last_eval = 0;
	++g_generation;
}
#define CORE_READ_LOCK const std::shared_lock<std::shared_mutex> core_lock(g_core_mutex)
#endif

bool handle(command_list *cmd_list)
{
	if (cmd_list->get_device()->get_api() != device_api::d3d11)
		return false;
	auto *context = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());
	ID3D11PixelShader *shader = nullptr;
	context->PSGetShader(&shader, nullptr, nullptr);
	uint32_t hash = 0; // 0: no pixel shader, or one never seen being created
	if (shader != nullptr)
	{
		const std::lock_guard<std::mutex> lock(g_shader_mutex);
		const auto it = g_shaders.find(reinterpret_cast<uint64_t>(shader));
		if (it != g_shaders.end())
			hash = it->second;
		shader->Release();
	}
	// Count only known game screen passes. Smooth Motion may submit its own
	// immediate-context draws between game frames; those are not scene activity.
	if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE &&
		(hash == 0x05551a09 || hash == 0x48f1ac4e || hash == 0xc3b53fc5 ||
		 hash == 0x06a98a66 || hash == 0x3fc07d53 || hash == 0x6fc3dae7))
		g_game_draw_since_present.store(true, std::memory_order_relaxed);
	CORE_READ_LOCK;
	return g_draw != nullptr && g_draw(context, hash, &g_host);
}

bool on_draw(command_list *cmd_list, uint32_t, uint32_t, uint32_t, uint32_t) { return handle(cmd_list); }
bool on_draw_indexed(command_list *cmd_list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) { return handle(cmd_list); }

void on_push_descriptors(command_list *cmd_list, shader_stage stages, pipeline_layout, uint32_t, const descriptor_table_update &update)
{
	if (update.type != descriptor_type::sampler || (stages & shader_stage::pixel) != shader_stage::pixel ||
		cmd_list->get_device()->get_api() != device_api::d3d11)
		return;
	CORE_READ_LOCK;
	if (g_samplers != nullptr)
		g_samplers(reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native()), update.binding, update.count,
			static_cast<ID3D11SamplerState *const *>(update.descriptors));
}

bool on_clear_depth(command_list *cmd_list, resource_view dsv, const float *depth, const uint8_t *, uint32_t, const rect *)
{
	if (depth == nullptr || cmd_list->get_device()->get_api() != device_api::d3d11)
		return false;
	device *owner = cmd_list->get_device();
	const resource target = owner->get_resource_from_view(dsv);
	const resource_desc desc = owner->get_resource_desc(target);
	if (desc.texture.width < 1280 || desc.texture.width == desc.texture.height)
		return false; // shadow maps and small buffers
	CORE_READ_LOCK;
	if (g_clear != nullptr)
		g_clear(reinterpret_cast<ID3D11Resource *>(target.handle), *depth < 0.5f);
	return false;
}

bool on_draw_indirect(command_list *cmd_list, indirect_command type, resource, uint64_t, uint32_t, uint32_t)
{
	return type != indirect_command::dispatch && handle(cmd_list);
}

void on_init_pipeline(device *device, pipeline_layout, uint32_t count, const pipeline_subobject *subobjects, pipeline handle)
{
	if (device->get_api() != device_api::d3d11)
		return;
	for (uint32_t i = 0; i < count; ++i)
	{
		if (subobjects[i].type == pipeline_subobject_type::vertex_shader ||
			subobjects[i].type == pipeline_subobject_type::compute_shader)
		{
			const auto *desc = static_cast<const shader_desc *>(subobjects[i].data);
			if (desc->code == nullptr || desc->code_size == 0) continue;
#ifdef ACS_SINGLE
            core_shader(handle.handle, subobjects[i].type == pipeline_subobject_type::vertex_shader ? 1 : 2, desc->code, desc->code_size);
#else
			auto shader = std::make_shared<CachedShader>();
			shader->stage = subobjects[i].type == pipeline_subobject_type::vertex_shader ? 1 : 2;
			const auto *bytes = static_cast<const uint8_t *>(desc->code);
			shader->bytes.assign(bytes, bytes + desc->code_size);
			const std::lock_guard<std::mutex> lock(g_shader_mutex);
			g_shader_blobs[handle.handle] = shader;
			g_shader_updates.emplace_back(handle.handle, std::move(shader));
#endif
			continue;
		}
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
#ifdef ACS_SINGLE
	core_shader(handle.handle,0,nullptr,0);
#else
	if (g_shader_blobs.erase(handle.handle) != 0)
		g_shader_updates.emplace_back(handle.handle, nullptr);
#endif
}

void save_settings()
{
	reshade::set_config_value(nullptr, "ACSDLSS", "CharacterMotion", g_character_vectors_enabled);
	reshade::set_config_value(nullptr, "ACSDLSS", "VehicleMotion", g_vehicle_vectors_enabled);
	reshade::set_config_value(nullptr, "ACSDLSS", "VideoVSR", g_video_vsr_enabled);
	reshade::set_config_value(nullptr, "ACSDLSS", "VideoVSRQuality", g_video_vsr_quality);
	reshade::set_config_value(nullptr, "ACSDLSS", "Enabled", g_host.enabled);
	reshade::set_config_value(nullptr, "ACSDLSS", "JitterSign", g_host.sign);
	reshade::set_config_value(nullptr, "ACSDLSS", "Sharpness", g_host.sharpness);
	reshade::set_config_value(nullptr, "ACSDLSS", "HotkeysEnabled", g_hotkeys_enabled);
}

const char *const kPresets[] = { "DLAA (100%)", "Quality (67%)", "Balanced (58%)", "Performance (50%)", "Ultra Performance (33%)" };

void on_present(effect_runtime *runtime)
{
	uint32_t width = 0, height = 0;
	runtime->get_screenshot_width_and_height(&width, &height);
	g_host.extra[2] = static_cast<float>(width);
	g_host.extra[3] = static_cast<float>(height);
	static bool f8_down = false, f9_down = false;
	const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
	const bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
	if (g_hotkeys_enabled && f8 && !f8_down)
		g_host.enabled = !g_host.enabled;
	if (g_hotkeys_enabled && f9 && !f9_down)
		g_host.sign = (g_host.sign + 1) % 5;
	if (g_hotkeys_enabled && ((f8 && !f8_down) || (f9 && !f9_down)))
		save_settings();
	f8_down = f8;
	f9_down = f9;
	// Driver-generated presentations contain no new game draws. Advancing our
	// scene clock for them invalidates DLSS and geometry histories every frame.
	if (g_game_draw_since_present.exchange(false, std::memory_order_relaxed))
		++g_host.frame;
	static uint64_t present_poll = 0;
	if (++present_poll % 30 == 1)
		try_load();
	CORE_READ_LOCK;
	if (g_set_character_motion != nullptr) g_set_character_motion(g_character_vectors_enabled);
	if (g_set_vehicle_motion != nullptr) g_set_vehicle_motion(g_vehicle_vectors_enabled);
	if (g_set_video_vsr != nullptr) g_set_video_vsr(g_video_vsr_enabled, g_video_vsr_quality);
#ifndef ACS_SINGLE
	if (g_shader_update != nullptr)
	{
		std::vector<std::pair<uint64_t, std::shared_ptr<CachedShader>>> updates;
		{
			const std::lock_guard<std::mutex> shaders(g_shader_mutex);
			updates.swap(g_shader_updates);
		}
		for (const auto &[handle, shader] : updates)
			g_shader_update(handle, shader ? shader->stage : 0, shader ? shader->bytes.data() : nullptr, shader ? shader->bytes.size() : 0);
	}
#endif
	if (g_set_hotkeys != nullptr)
		g_set_hotkeys(g_hotkeys_enabled);
}

void draw_overlay(effect_runtime *)
{
	bool enabled = g_host.enabled != 0;
	if (ImGui::Checkbox("DLSS (F8)", &enabled))
	{
		g_host.enabled = enabled;
		save_settings();
	}
	const char *const signs[] = { "Normal", "Flip X", "Flip Y", "Flip both", "No jitter" };
	if (ImGui::Combo("Jitter (F9)", &g_host.sign, signs, 5))
		save_settings();
	// show whichever preset the game is at, also when set in its own menu
	int preset = -1;
	for (int i = 0; i < 5; ++i)
		if (g_host.extra[4] > 0 && fabsf(preset_width(static_cast<int>(g_host.extra[2]), i) - g_host.extra[4]) < 2.0f)
			preset = i;
	if (g_host.extra[4] <= 0)
		ImGui::TextUnformatted("Quality: game build not recognised, use the game's resolution menu.");
	else
	{
		const bool switching = g_host.extra[5] < 0.0f; // set by the core
		ImGui::BeginDisabled(switching);
		if (ImGui::Combo("Quality", &preset, kPresets, 5) && preset >= 0)
		{
			g_host.extra[0] = static_cast<float>(preset + 1);
			g_host.extra[1] += 1.0f;
			reshade::set_config_value(nullptr, "ACSDLSS", "Quality", preset + 1);
		}
		ImGui::EndDisabled();
		if (switching)
			ImGui::TextUnformatted("Switching, please wait...");
	}
	ImGui::Text("Game resolution %.0fx%.0f", g_host.extra[4], fabsf(g_host.extra[5]));
	const char *const models[] = { "Default", "J (transformer)", "K (transformer)", "L", "M", "E (older CNN)" };
	const int numbers[] = { 0, 10, 11, 12, 13, 5 };
	int model = 0;
	for (int i = 0; i < 6; ++i)
		if (numbers[i] == static_cast<int>(g_host.extra[6]))
			model = i;
	if (ImGui::Combo("DLSS model", &model, models, 6))
	{
		g_host.extra[6] = static_cast<float>(numbers[model]);
		reshade::set_config_value(nullptr, "ACSDLSS", "Model", numbers[model]);
	}
	// the core reads this as jitter mode + 1; both "on" modes (2 and 3, saved by
	// earlier builds) are the same now
	const char *const jitters[] = { "Off", "On" };
	int jitter = g_host.extra[7] > 1.5f ? 1 : 0;
	if (ImGui::Combo("Extra jitter (F7)", &jitter, jitters, 2))
	{
		g_host.extra[7] = jitter ? 3.0f : 1.0f;
		reshade::set_config_value(nullptr, "ACSDLSS", "ExtraJitter", jitter ? 3 : 1);
	}
	if (ImGui::SliderFloat("Sharpness", &g_host.sharpness, 0.0f, 1.0f, "%.2f"))
		save_settings();
	if (g_set_character_motion != nullptr && ImGui::Checkbox("Character motion vectors (experimental)", &g_character_vectors_enabled))
	{
		save_settings();
		g_set_character_motion(g_character_vectors_enabled);
	}
	if (g_set_vehicle_motion != nullptr && ImGui::Checkbox("Vehicle motion vectors (experimental)", &g_vehicle_vectors_enabled))
	{
		save_settings();
		g_set_vehicle_motion(g_vehicle_vectors_enabled);
	}
	if (g_set_video_vsr != nullptr)
	{
		if (ImGui::Checkbox("Video Super Resolution (experimental)", &g_video_vsr_enabled))
		{
			save_settings();
			g_set_video_vsr(g_video_vsr_enabled, g_video_vsr_quality);
		}
		const char *const qualities[] = { "Low", "Medium", "High", "Ultra" };
		int quality = static_cast<int>(g_video_vsr_quality) - 1;
		if (ImGui::Combo("VSR quality", &quality, qualities, 4))
		{
			g_video_vsr_quality = static_cast<unsigned>(quality + 1);
			save_settings();
			g_set_video_vsr(g_video_vsr_enabled, g_video_vsr_quality);
		}
		ImGui::TextDisabled("VSR enhances supported pre-rendered videos and uses extra GPU time.");
	}
	if (ImGui::Checkbox("Enable hotkeys", &g_hotkeys_enabled))
		save_settings();
	if (!g_hotkeys_enabled)
		ImGui::TextDisabled("Keyboard shortcuts are off. Overlay controls remain available.");
	if (g_host.failed)
		ImGui::TextUnformatted("DLSS failed to start, see acsdlss.log.");
	else if (g_host.enabled && g_host.last_eval != 0 && g_host.frame <= g_host.last_eval + 2)
		ImGui::Text("Running at %ux%u", g_host.width, g_host.height);
	else
		ImGui::TextUnformatted("Not running. Set anti-aliasing to FXAA.");
#ifndef ACS_SINGLE
	ImGui::Text("Code version loaded: %d", g_generation);
#endif
}

} // namespace

extern "C" __declspec(dllexport) const char *NAME = "AC Syndicate DLSS";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA and DLSS super resolution for Assassin's Creed Syndicate.";

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		if (!reshade::register_addon(module))
			return FALSE;
		GetModuleFileNameW(module, g_host.dir, MAX_PATH);
		*wcsrchr(g_host.dir, L'\\') = 0;
		g_host.enabled = 1;
		g_host.sharpness = 0.5f; // unless saved
		reshade::get_config_value(nullptr, "ACSDLSS", "Enabled", g_host.enabled);
		reshade::get_config_value(nullptr, "ACSDLSS", "JitterSign", g_host.sign);
		reshade::get_config_value(nullptr, "ACSDLSS", "Sharpness", g_host.sharpness);
		reshade::get_config_value(nullptr, "ACSDLSS", "HotkeysEnabled", g_hotkeys_enabled);
		reshade::get_config_value(nullptr, "ACSDLSS", "CharacterMotion", g_character_vectors_enabled);
		// Vehicles default off independently of the former combined checkbox.
		reshade::get_config_value(nullptr, "ACSDLSS", "VehicleMotion", g_vehicle_vectors_enabled);
		reshade::get_config_value(nullptr, "ACSDLSS", "VideoVSR", g_video_vsr_enabled);
		reshade::get_config_value(nullptr, "ACSDLSS", "VideoVSRQuality", g_video_vsr_quality);
		if (g_video_vsr_quality < 1 || g_video_vsr_quality > 4) g_video_vsr_quality = 2;
		if (g_set_hotkeys != nullptr)
			g_set_hotkeys(g_hotkeys_enabled);
		int model = 0;
		reshade::get_config_value(nullptr, "ACSDLSS", "Model", model);
		g_host.extra[6] = static_cast<float>(model);
		int jitter = 0;
		reshade::get_config_value(nullptr, "ACSDLSS", "ExtraJitter", jitter);
		g_host.extra[7] = static_cast<float>(jitter);
		int quality = 0;
		if (reshade::get_config_value(nullptr, "ACSDLSS", "Quality", quality) && quality > 0)
		{
			g_host.extra[0] = static_cast<float>(quality);
			g_host.extra[1] = 1.0f; // apply the saved choice once
		}
		DeleteFileW((std::wstring(g_host.dir) + L"\\acsdlss.log").c_str());
		reshade::register_event<reshade::addon_event::init_pipeline>(on_init_pipeline);
		reshade::register_event<reshade::addon_event::destroy_pipeline>(on_destroy_pipeline);
		reshade::register_event<reshade::addon_event::draw>(on_draw);
		reshade::register_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
		reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(on_draw_indirect);
		reshade::register_event<reshade::addon_event::reshade_present>(on_present);
		reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(on_clear_depth);
		reshade::register_event<reshade::addon_event::push_descriptors>(on_push_descriptors);
		reshade::register_overlay("AC Syndicate DLSS", draw_overlay);
#ifdef ACS_SINGLE
		core_start(module); // Register all runtime hooks before the first game draw.
#endif
	}
	else if (reason == DLL_PROCESS_DETACH)
		reshade::unregister_addon(module);
	return TRUE;
}
