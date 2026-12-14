// Permanent D3D11 development loader: forwards ReShade events to tewdlss_core.dll and
// swaps the core when that file changes. No game code is modified.
#define ImTextureID ImU64
#include "host.h"
#include "shader_lifetime.h"
#include <cstdio>
#include <shared_mutex>
#include <string>

#ifdef TEW_STANDALONE
extern "C" const tew::Core *tew_get_core_api(uint32_t version, uint32_t size);
#endif

using namespace reshade::api;
namespace {
HMODULE g_module;
std::wstring g_dir;
std::shared_ptr<tew::Metadata> g_metadata = std::make_shared<tew::Metadata>();
std::shared_mutex g_gate;
std::mutex g_reload;
const tew::Core *g_core = nullptr;
FILETIME g_stamp{};
unsigned g_attempt = 0, g_generation = 0, g_frame = 0;
// Set while inside the core, so the core's own D3D calls are not fed back to it.
thread_local bool g_inside = false;
struct Inside { Inside() { g_inside = true; } ~Inside() { g_inside = false; } };
// The standalone core lives as long as this DLL: there is no replacement to synchronize with.
struct CallbackGate {
#ifndef TEW_STANDALONE
    std::shared_lock<std::shared_mutex> lock{g_gate};
#endif
};

void log(const char *text, unsigned value = 0) {
    if (FILE *f = _wfopen((g_dir + L"\\tewdlss-loader.log").c_str(), L"a")) {
        fprintf(f, "%s %u\n", text, value); fclose(f);
    }
}
void try_load() {
#ifdef TEW_STANDALONE
    if (g_core) return;
    const auto *next = tew_get_core_api(tew::kVersion, sizeof(tew::Core));
    const Inside inside;
    const tew::Host host{g_module, reshade::internal::get_reshade_module_handle(), g_dir.c_str(),
        imgui_function_table_instance(), g_metadata.get()};
    if (next && next->start(&host)) {
        g_core = next;
        log("Started standalone core");
    }
#else
    const std::unique_lock reload(g_reload, std::try_to_lock);
    if (!reload.owns_lock()) return;
    const auto source = g_dir + L"\\tewdlss_core.dll";
    WIN32_FILE_ATTRIBUTE_DATA before{}, after{};
    if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &before) ||
        !CompareFileTime(&before.ftLastWriteTime, &g_stamp)) return;
    CreateDirectoryW((g_dir + L"\\tewdlss_loaded").c_str(), nullptr);
    const auto copy = g_dir + L"\\tewdlss_loaded\\core_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(++g_attempt) + L".dll";
    if (!CopyFileW(source.c_str(), copy.c_str(), FALSE)) return;
    // Reject a copy of a file that was still being written.
    if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &after) ||
        CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime) ||
        before.nFileSizeHigh != after.nFileSizeHigh || before.nFileSizeLow != after.nFileSizeLow) {
        DeleteFileW(copy.c_str()); return;
    }
    HMODULE module = LoadLibraryW(copy.c_str());
    if (!module) { log("Core load error", GetLastError()); return; }
    const auto get = reinterpret_cast<tew::GetCore>(GetProcAddress(module, "tew_get_core_api"));
    const auto *next = get ? get(tew::kVersion, sizeof(tew::Core)) : nullptr;
    if (!next || next->version != tew::kVersion || next->size != sizeof(tew::Core) ||
        !next->start || !next->stop || !next->present || !next->overlay) {
        FreeLibrary(module); DeleteFileW(copy.c_str()); log("Incompatible core"); return;
    }
    const std::unique_lock gate(g_gate);
    const Inside inside;
    const tew::Host host{g_module, reshade::internal::get_reshade_module_handle(), g_dir.c_str(),
        imgui_function_table_instance(), g_metadata.get()};
    // start connects only CPU state; GPU objects are created lazily after the old stop.
    if (!next->start(&host)) { FreeLibrary(module); log("Core start failed"); return; }
    if (g_core) g_core->stop();
    g_core = next; g_stamp = before.ftLastWriteTime;
    log("Loaded core generation", ++g_generation);
    // Accepted DLLs stay mapped until exit; stop releases all GPU ownership.
#endif
}
bool d3d(device *owner) { return owner->get_api() == device_api::d3d11; }
void init_pipeline(device *owner, pipeline_layout, uint32_t count,
    const pipeline_subobject *objects, pipeline handle) {
    if (g_inside || !d3d(owner)) return;
    if (!handle.handle || (handle.handle & 1)) return; // native D3D11 shader, not a compound API pipeline
    for (uint32_t i = 0; i < count; ++i) {
        const auto type = objects[i].type;
        const char stage = type == pipeline_subobject_type::vertex_shader ? 'v' :
            type == pipeline_subobject_type::pixel_shader ? 'p' :
            type == pipeline_subobject_type::compute_shader ? 'c' : 0;
        if (!stage) continue;
        const auto *desc = static_cast<const shader_desc *>(objects[i].data);
        if (!desc || !desc->code || !desc->code_size) continue;
        if (!tew::track_shader_lifetime(reinterpret_cast<ID3D11DeviceChild *>(handle.handle), g_metadata, handle.handle)) {
            log("Shader lifetime tracking failed");
            continue;
        }
        const auto *bytes = static_cast<const uint8_t *>(desc->code);
        tew::Shader shader; shader.stage = stage; shader.hash = 2166136261u;
        for (size_t j = 0; j < desc->code_size; ++j) shader.hash = (shader.hash ^ bytes[j]) * 16777619u;
        shader.bytes.assign(bytes, bytes + desc->code_size);
        const std::lock_guard lock(g_metadata->mutex);
        g_metadata->shaders[handle.handle] = std::move(shader);
    }
}
void init_device(device *owner) { if (d3d(owner)) try_load(); }

#define ENTER(dev, result) \
    if (g_inside || !d3d(dev)) return result; \
    [[maybe_unused]] const CallbackGate gate; const Inside inside

void destroy_device(device *owner) {
    ENTER(owner, ); if (g_core && g_core->destroy_device) g_core->destroy_device(owner);
}
void destroy_swapchain(swapchain *chain, bool resize) {
    ENTER(chain->get_device(), ); if (g_core && g_core->destroy_swapchain) g_core->destroy_swapchain(chain, resize);
}
bool draw(command_list *cmd, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    ENTER(cmd->get_device(), false); return g_core && g_core->draw && g_core->draw(cmd, a, b, c, d);
}
bool draw_indexed(command_list *cmd, uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e) {
    ENTER(cmd->get_device(), false); return g_core && g_core->draw_indexed && g_core->draw_indexed(cmd, a, b, c, d, e);
}
bool indirect(command_list *cmd, indirect_command type, resource buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    ENTER(cmd->get_device(), false); return g_core && g_core->indirect && g_core->indirect(cmd, type, buffer, offset, count, stride);
}
bool dispatch(command_list *cmd, uint32_t x, uint32_t y, uint32_t z) {
    ENTER(cmd->get_device(), false); return g_core && g_core->dispatch && g_core->dispatch(cmd, x, y, z);
}
void bind_targets(command_list *cmd, uint32_t count, const resource_view *rtvs, resource_view dsv) {
    ENTER(cmd->get_device(), ); if (g_core && g_core->bind_targets) g_core->bind_targets(cmd, count, rtvs, dsv);
}
bool clear_target(command_list *cmd, resource_view rtv, const float color[4], uint32_t count, const rect *rects) {
    ENTER(cmd->get_device(), false); return g_core && g_core->clear_target && g_core->clear_target(cmd, rtv, color, count, rects);
}
bool clear_depth(command_list *cmd, resource_view view, const float *depth, const uint8_t *stencil, uint32_t count, const rect *rects) {
    ENTER(cmd->get_device(), false); return g_core && g_core->clear_depth && g_core->clear_depth(cmd, view, depth, stencil, count, rects);
}
bool copy_resource(command_list *cmd, resource source, resource dest) {
    ENTER(cmd->get_device(), false); return g_core && g_core->copy_resource && g_core->copy_resource(cmd, source, dest);
}
bool copy_texture(command_list *cmd, resource source, uint32_t source_sub, const subresource_box *source_box,
    resource dest, uint32_t dest_sub, const subresource_box *dest_box, filter_mode filter) {
    ENTER(cmd->get_device(), false);
    return g_core && g_core->copy_texture && g_core->copy_texture(cmd, source, source_sub, source_box, dest, dest_sub, dest_box, filter);
}
bool resolve(command_list *cmd, resource source, uint32_t source_sub, const subresource_box *source_box,
    resource dest, uint32_t dest_sub, uint32_t x, uint32_t y, uint32_t z, format fmt) {
    ENTER(cmd->get_device(), false);
    return g_core && g_core->resolve && g_core->resolve(cmd, source, source_sub, source_box, dest, dest_sub, x, y, z, fmt);
}
void map_buffer(device *owner, resource res, uint64_t offset, uint64_t size, map_access access, void **data) {
    ENTER(owner, ); if (g_core && g_core->map_buffer) g_core->map_buffer(owner, res, offset, size, access, data);
}
void unmap_buffer(device *owner, resource res) {
    ENTER(owner, ); if (g_core && g_core->unmap_buffer) g_core->unmap_buffer(owner, res);
}
bool update_buffer(device *owner, const void *data, resource res, uint64_t offset, uint64_t size) {
    ENTER(owner, false); return g_core && g_core->update_buffer && g_core->update_buffer(owner, data, res, offset, size);
}
void execute_secondary(command_list *cmd, command_list *secondary) {
    ENTER(cmd->get_device(), ); if (g_core && g_core->execute_secondary) g_core->execute_secondary(cmd, secondary);
}
void present(effect_runtime *runtime) {
    if (g_inside || !d3d(runtime->get_device())) return;
#ifndef TEW_STANDALONE
    if (++g_frame % 30 == 1) try_load();
#endif
    [[maybe_unused]] const CallbackGate gate; const Inside inside;
    if (g_core) g_core->present(runtime);
}
void push_descriptors(command_list *cmd, shader_stage stages, pipeline_layout layout, uint32_t param,
    const descriptor_table_update &update) {
    if (g_inside || update.type != descriptor_type::sampler || !d3d(cmd->get_device())) return;
    [[maybe_unused]] const CallbackGate gate; const Inside inside;
    if (g_core && g_core->samplers) g_core->samplers(cmd, stages, layout, param, update);
}
void overlay(effect_runtime *runtime) {
    ENTER(runtime->get_device(), );
#ifndef TEW_STANDALONE
    ImGui::Text("Development core: %u", g_generation);
#endif
    if (g_core) g_core->overlay(runtime);
    else ImGui::TextUnformatted("Waiting for the rendering core.");
}
}
extern "C" __declspec(dllexport) const char *NAME = "The Evil Within DLSS";
#ifdef TEW_RELEASE
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA and DLSS Super Resolution for The Evil Within (2014), version 1.0.2.";
#else
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA development loader for The Evil Within.";
#endif
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        if (!reshade::register_addon(module)) return FALSE;
        g_module = module;
        wchar_t path[MAX_PATH]; GetModuleFileNameW(module, path, MAX_PATH);
        g_dir = path; g_dir.resize(g_dir.find_last_of(L'\\'));
#define HOOK(event, function) reshade::register_event<reshade::addon_event::event>(function)
        HOOK(init_device, init_device); HOOK(destroy_device, destroy_device);
        HOOK(destroy_swapchain, destroy_swapchain);
        HOOK(init_pipeline, init_pipeline);
        HOOK(draw, draw); HOOK(draw_indexed, draw_indexed); HOOK(draw_or_dispatch_indirect, indirect);
        HOOK(copy_resource, copy_resource); // also names the scene depth, see core.cpp
#ifndef TEW_RELEASE
        HOOK(dispatch, dispatch); HOOK(bind_render_targets_and_depth_stencil, bind_targets);
        HOOK(clear_render_target_view, clear_target); HOOK(clear_depth_stencil_view, clear_depth);
        HOOK(copy_texture_region, copy_texture);
        HOOK(resolve_texture_region, resolve);
        HOOK(map_buffer_region, map_buffer); HOOK(unmap_buffer_region, unmap_buffer);
        HOOK(update_buffer_region, update_buffer);
        HOOK(execute_secondary_command_list, execute_secondary);
#endif
        HOOK(reshade_present, present); HOOK(push_descriptors, push_descriptors);
        reshade::register_overlay("The Evil Within DLSS", overlay);
    } else if (reason == DLL_PROCESS_DETACH) reshade::unregister_addon(module);
    return TRUE;
}
