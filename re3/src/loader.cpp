// Stable D3D11 and D3D12 development loader. No game code is modified.
#define ImTextureID ImU64
#include "host.h"
#include <d3d11.h>
#include <cstdio>
#include <shared_mutex>
#include <string>
#include <algorithm>

using namespace reshade::api;
namespace {
HMODULE g_module;
std::wstring g_dir;
re3::Metadata g_metadata;
re3::Persistent g_settings;
std::shared_mutex g_gate;
std::mutex g_reload;
const re3::Core *g_core = nullptr;
FILETIME g_stamp{};
unsigned g_attempt = 0, g_generation = 0;
thread_local bool g_inside = false;
struct Inside { Inside() { g_inside = true; } ~Inside() { g_inside = false; } };

void log(const char *text, unsigned value = 0) {
    if (FILE *f = _wfopen((g_dir + L"\\re3dlaa-loader.log").c_str(), L"a")) {
        fprintf(f, "%s %u\n", text, value); fclose(f);
    }
}
void try_load() {
#ifdef RE3_SINGLE
    if (g_core) return;
    const std::unique_lock gate(g_gate);
    const Inside inside;
    const re3::Host host{g_module,reshade::internal::get_reshade_module_handle(),g_dir.c_str(),
        imgui_function_table_instance(),&g_metadata,&g_settings};
    const auto *core = re3_get_core_api(re3::kVersion,sizeof(re3::Core));
    if (core && core->start(&host)) { g_core = core; log("Single-file release initialized",100); }
#else
    const std::unique_lock reload(g_reload, std::try_to_lock);
    if (!reload.owns_lock()) return;
    const auto source = g_dir + L"\\re3dlaa_core.dll";
    WIN32_FILE_ATTRIBUTE_DATA before{}, after{};
    if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &before) ||
        !CompareFileTime(&before.ftLastWriteTime, &g_stamp)) return;
    CreateDirectoryW((g_dir + L"\\re3dlaa_loaded").c_str(), nullptr);
    const auto copy = g_dir + L"\\re3dlaa_loaded\\core_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(++g_attempt) + L".dll";
    if (!CopyFileW(source.c_str(), copy.c_str(), FALSE)) return;
    if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &after) ||
        CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime) ||
        before.nFileSizeHigh != after.nFileSizeHigh || before.nFileSizeLow != after.nFileSizeLow) {
        DeleteFileW(copy.c_str()); return;
    }
    HMODULE module = LoadLibraryW(copy.c_str());
    if (!module) { log("Core load error", GetLastError()); return; }
    const auto get = reinterpret_cast<re3::GetCore>(GetProcAddress(module, "re3_get_core_api"));
    const auto *next = get ? get(re3::kVersion, sizeof(re3::Core)) : nullptr;
    if (!next || next->version != re3::kVersion || next->size != sizeof(re3::Core) ||
        !next->start || !next->stop || !next->draw || !next->draw_indexed || !next->dispatch ||
        !next->indirect || !next->constants || !next->samplers || !next->pipeline || !next->forget_context || !next->clear_depth || !next->destroy_device || !next->present || !next->overlay) {
        FreeLibrary(module); DeleteFileW(copy.c_str()); log("Incompatible core"); return;
    }
    const std::unique_lock gate(g_gate);
    const Inside inside;
    const re3::Host host{g_module, reshade::internal::get_reshade_module_handle(), g_dir.c_str(),
        imgui_function_table_instance(), &g_metadata, &g_settings};
    // start connects only CPU state; NGX initializes lazily after the old stop.
    if (!next->start(&host)) { next->stop(); FreeLibrary(module); log("Core start failed"); return; }
    if (g_core) g_core->stop();
    g_core = next; g_stamp = before.ftLastWriteTime;
    log("Loaded core generation", ++g_generation);
    // Accepted DLLs remain mapped until exit; stop releases all GPU ownership.
#endif
}
#include "loader_d3d12.h"
bool d3d(device *owner) { return owner->get_api() == device_api::d3d11; }
bool supported(device *owner) { return d3d(owner) || track::is(owner); }
void init_pipeline(device *owner, pipeline_layout, uint32_t count,
    const pipeline_subobject *objects, pipeline handle) {
    if (g_inside || !supported(owner)) return;
    const bool dx12 = track::is(owner);
    for (uint32_t i = 0; i < count; ++i) {
        const auto type = objects[i].type;
        uint32_t stage = type == pipeline_subobject_type::vertex_shader ? 1 :
            type == pipeline_subobject_type::pixel_shader ? 2 : type == pipeline_subobject_type::compute_shader ? 3 : 0;
        // A D3D12 pipeline holds several shaders; the pixel or compute shader identifies a pass.
        if (!stage || (dx12 && stage == 1)) continue;
        const auto *desc = static_cast<const shader_desc *>(objects[i].data);
        if (!desc || !desc->code || !desc->code_size) continue;
        const auto *bytes = static_cast<const uint8_t *>(desc->code);
        re3::Shader shader; shader.stage = stage; shader.hash = 2166136261u;
        for (size_t j = 0; j < desc->code_size; ++j) shader.hash = (shader.hash ^ bytes[j]) * 16777619u;
#ifdef RE3_DEV
        shader.bytes.assign(bytes, bytes + desc->code_size);
#else
        // The selective mode creates a private shader copy with separate samplers.
        if (stage == 2) shader.bytes.assign(bytes, bytes + desc->code_size);
#endif
        const std::lock_guard lock(g_metadata.mutex);
        g_metadata.shaders[handle.handle] = std::move(shader);
    }
}
void destroy_pipeline(device *owner, pipeline handle) {
    if (!supported(owner)) return;
    const std::lock_guard lock(g_metadata.mutex); g_metadata.shaders.erase(handle.handle);
}
void bind_pipeline(command_list *cmd, pipeline_stage stages, pipeline handle) {
    if (g_inside) return;
    if (track::is(cmd)) return track::bind_pipeline(cmd, stages, handle);
    if (!d3d(cmd->get_device())) return;
    {
        const std::lock_guard lock(g_metadata.mutex);
        auto &binding = g_metadata.bindings[cmd->get_native()];
        if ((stages & pipeline_stage::vertex_shader) != pipeline_stage{}) binding.vs = handle.handle;
        if ((stages & pipeline_stage::pixel_shader) != pipeline_stage{}) binding.ps = handle.handle;
        if ((stages & pipeline_stage::compute_shader) != pipeline_stage{}) binding.cs = handle.handle;
    }
    if ((stages & pipeline_stage::pixel_shader) != pipeline_stage{}) {
        const std::shared_lock gate(g_gate); const Inside inside;
        if (g_core) g_core->pipeline(cmd, stages, handle);
    }
}
void destroy_command_list(command_list *cmd) {
    if (track::is(cmd)) return track::destroy_command_list(cmd);
    if (!d3d(cmd->get_device())) return;
    {
        const std::lock_guard lock(g_metadata.mutex); g_metadata.bindings.erase(cmd->get_native());
    }
    const std::shared_lock gate(g_gate); const Inside inside;
    if (g_core) g_core->forget_context(cmd);
}
void init_resource(device *owner, const resource_desc &desc, const subresource_data *initial,
    resource_usage, resource resource) {
    if (g_inside || !d3d(owner) || desc.type != resource_type::buffer ||
        (desc.usage & resource_usage::constant_buffer) == resource_usage{} || desc.buffer.size > 65536) return;
    re3::Buffer buffer; buffer.bytes.resize(static_cast<size_t>(desc.buffer.size));
    if (initial && initial->data) memcpy(buffer.bytes.data(), initial->data, buffer.bytes.size());
    const std::lock_guard lock(g_metadata.mutex); g_metadata.buffers[resource.handle] = std::move(buffer);
}
void destroy_resource(device *owner, resource resource) {
    if (track::is(owner)) return track::unmap(resource);
    if (!d3d(owner)) return;
    const std::lock_guard lock(g_metadata.mutex); g_metadata.buffers.erase(resource.handle);
}
void map_buffer(device *owner, resource resource, uint64_t offset, uint64_t size, map_access access, void **data) {
    if (g_inside) return;
    if (track::is(owner)) return access == map_access::read_only ? void() : track::map(resource, offset, data);
    if (!d3d(owner) || !data || !*data || access == map_access::read_only) return;
    const std::lock_guard lock(g_metadata.mutex);
    const auto it = g_metadata.buffers.find(resource.handle);
    if (it == g_metadata.buffers.end() || offset >= it->second.bytes.size()) return;
    auto &buffer = it->second; buffer.mapped = static_cast<const uint8_t *>(*data); buffer.offset = offset;
    buffer.size = (std::min)(size, uint64_t(buffer.bytes.size()) - offset);
}
void unmap_buffer(device *owner, resource resource) {
    if (g_inside) return;
    if (track::is(owner)) return track::unmap(resource);
    if (!d3d(owner)) return;
    void *mapped = nullptr; size_t mapped_size = 0;
    {
        const std::lock_guard lock(g_metadata.mutex);
        const auto it = g_metadata.buffers.find(resource.handle);
        if (it == g_metadata.buffers.end() || !it->second.mapped) return;
        if (!it->second.offset) { mapped = const_cast<uint8_t *>(it->second.mapped); mapped_size = static_cast<size_t>(it->second.size); }
    }
    // Still mapped here; the core may change the data. No lock is held.
    if (mapped) {
        const std::shared_lock gate(g_gate); const Inside inside;
        if (g_core) g_core->constants(resource.handle, mapped, mapped_size);
    }
    const std::lock_guard lock(g_metadata.mutex);
    const auto it = g_metadata.buffers.find(resource.handle);
    if (it == g_metadata.buffers.end() || !it->second.mapped) return;
    auto &buffer = it->second;
    memcpy(buffer.bytes.data() + buffer.offset, buffer.mapped, static_cast<size_t>(buffer.size));
    buffer.mapped = nullptr;
}
bool update_buffer(device *owner, const void *data, resource resource, uint64_t offset, uint64_t size) {
    if (g_inside || !d3d(owner) || !data) return false;
    const std::lock_guard lock(g_metadata.mutex);
    const auto it = g_metadata.buffers.find(resource.handle);
    if (it != g_metadata.buffers.end() && offset < it->second.bytes.size())
        memcpy(it->second.bytes.data() + offset, data, static_cast<size_t>((std::min)(size, uint64_t(it->second.bytes.size()) - offset)));
    return false;
}
// Offers a whole constant buffer upload to the core. If it changes the data, the
// changed copy is uploaded here and the game's call must be skipped.
bool replace_upload(ID3D11DeviceContext *ctx, const void *data, resource resource, uint64_t offset, uint64_t size) {
    if (offset) return false;
    {
        const std::lock_guard lock(g_metadata.mutex);
        const auto it = g_metadata.buffers.find(resource.handle);
        if (it == g_metadata.buffers.end()) return false;
        // ReShade passes UINT64_MAX for an upload of the whole buffer.
        const uint64_t full = it->second.bytes.size();
        if (size != UINT64_MAX && size != full) return false;
        // Camera sized buffers only: this runs for every upload of the game.
        if (full < 512 || full > 4096) return false;
        size = full;
    }
    std::vector<uint8_t> copy(static_cast<const uint8_t *>(data), static_cast<const uint8_t *>(data) + size);
    const std::shared_lock gate(g_gate); const Inside inside;
    if (!g_core || !g_core->constants(resource.handle, copy.data(), copy.size())) return false;
    ctx->UpdateSubresource(reinterpret_cast<ID3D11Buffer *>(resource.handle), 0, nullptr, copy.data(), 0, 0);
    const std::lock_guard lock(g_metadata.mutex);
    const auto it = g_metadata.buffers.find(resource.handle);
    if (it != g_metadata.buffers.end()) it->second.bytes = std::move(copy);
    return true;
}
bool update_buffer_command(command_list *cmd, const void *data, resource resource, uint64_t offset, uint64_t size) {
    if (g_inside || !d3d(cmd->get_device()) || !data) return false;
    if (replace_upload(reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native()), data, resource, offset, size)) return true;
    return update_buffer(cmd->get_device(), data, resource, offset, size);
}
// The event the game's own uploads arrive on. It names no context; the game
// renders on the immediate one.
bool update_buffer_device(device *owner, const void *data, resource resource, uint64_t offset, uint64_t size) {
    if (g_inside || !d3d(owner) || !data) return false;
    ID3D11DeviceContext *immediate = nullptr;
    reinterpret_cast<ID3D11Device *>(owner->get_native())->GetImmediateContext(&immediate);
    const bool replaced = replace_upload(immediate, data, resource, offset, size);
    immediate->Release();
    return replaced || update_buffer(owner, data, resource, offset, size);
}void push_descriptors(command_list *cmd, shader_stage stages, pipeline_layout layout, uint32_t param,
    const descriptor_table_update &update) {
    if (g_inside) return;
    if (track::is(cmd)) {
        track::push_descriptors(cmd, stages, layout, param, update);
        // Camera constants, for the extra jitter.
        if (update.type != descriptor_type::constant_buffer) return;
        const std::shared_lock gate(g_gate); const Inside inside;
        if (g_core) g_core->samplers(cmd, stages, layout, param, update);
        return;
    }
    if ((update.type != descriptor_type::sampler && update.type != descriptor_type::shader_resource_view) || !d3d(cmd->get_device())) return;
    const std::shared_lock gate(g_gate); const Inside inside;
    if (g_core) g_core->samplers(cmd, stages, layout, param, update);
}
void init_device(device *owner) { if (supported(owner)) try_load(); }
void destroy_device(device *owner) {
    if (g_inside || !supported(owner)) return;
    const std::shared_lock gate(g_gate, std::try_to_lock); if (!gate.owns_lock()) return;
    const Inside inside; if (g_core) g_core->destroy_device(owner);
}
bool draw(command_list *cmd, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    if (g_inside || !supported(cmd->get_device())) return false;
    const std::shared_lock gate(g_gate); const Inside inside;
    return g_core && g_core->draw(cmd,a,b,c,d);
}
bool draw_indexed(command_list *cmd, uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e) {
    if (g_inside || !supported(cmd->get_device())) return false;
    const std::shared_lock gate(g_gate); const Inside inside;
    return g_core && g_core->draw_indexed(cmd,a,b,c,d,e);
}
bool indirect(command_list *cmd, indirect_command type, resource buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    if (g_inside || !d3d(cmd->get_device())) return false;
    const std::shared_lock gate(g_gate); const Inside inside;
    return g_core && g_core->indirect(cmd,type,buffer,offset,count,stride);
}
bool dispatch(command_list *cmd, uint32_t x, uint32_t y, uint32_t z) {
    if (g_inside || !supported(cmd->get_device())) return false;
    const std::shared_lock gate(g_gate); const Inside inside;
    return g_core && g_core->dispatch(cmd,x,y,z);
}
bool clear_depth(command_list *cmd, resource_view view, const float *depth, const uint8_t *stencil, uint32_t count, const rect *rects) {
    if (g_inside || !d3d(cmd->get_device())) return false;
    const std::shared_lock gate(g_gate); const Inside inside;
    return g_core && g_core->clear_depth(cmd,view,depth,stencil,count,rects);
}
void present(effect_runtime *runtime) {
    if (g_inside || !supported(runtime->get_device())) return;
    if (++g_settings.frame % 30 == 1) try_load();
    const std::shared_lock gate(g_gate); const Inside inside;
    if (g_core) g_core->present(runtime);
}
void overlay(effect_runtime *runtime) {
    if (g_inside || !supported(runtime->get_device())) return;
    const std::shared_lock gate(g_gate); const Inside inside;
#ifndef RE3_SINGLE
    ImGui::Text("Development core: %u", g_generation);
#endif
    if (g_core) g_core->overlay(runtime);
    else ImGui::TextUnformatted("Waiting for the rendering core.");
}
}
extern "C" __declspec(dllexport) const char *NAME = "RE3 DLAA";
#ifdef RE3_SINGLE
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA for Resident Evil 3 (2020), DX11 and DX12 with ray tracing.";
#else
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA development loader with manual F11 diagnostics.";
#endif
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        if (!reshade::register_addon(module)) return FALSE;
        g_module = module;
        wchar_t path[MAX_PATH]; GetModuleFileNameW(module,path,MAX_PATH);
        g_dir = path; g_dir.resize(g_dir.find_last_of(L'\\'));
#define HOOK(event, function) reshade::register_event<reshade::addon_event::event>(function)
        HOOK(init_device,init_device); HOOK(destroy_device,destroy_device);
        HOOK(init_pipeline,init_pipeline); HOOK(destroy_pipeline,destroy_pipeline); HOOK(bind_pipeline,bind_pipeline);
        HOOK(destroy_command_list,destroy_command_list);
        HOOK(init_resource,init_resource); HOOK(destroy_resource,destroy_resource);
        HOOK(map_buffer_region,map_buffer); HOOK(unmap_buffer_region,unmap_buffer);
        HOOK(update_buffer_region,update_buffer_device); HOOK(update_buffer_region_command,update_buffer_command);
        HOOK(draw,draw); HOOK(draw_indexed,draw_indexed); HOOK(draw_or_dispatch_indirect,indirect);
        HOOK(push_descriptors,push_descriptors); HOOK(dispatch,dispatch); HOOK(clear_depth_stencil_view,clear_depth); HOOK(reshade_present,present);
        track::install();
        reshade::register_overlay("RE3 DLAA",overlay);
    } else if (reason == DLL_PROCESS_DETACH) reshade::unregister_addon(module);
    return TRUE;
}
