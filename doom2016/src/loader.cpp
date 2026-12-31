// Permanent development loader for both renderers (OpenGL and Vulkan): forwards ReShade events to doomdlss_core.dll and
// swaps the core when that file changes. No game code is modified.
// D16_STANDALONE (build_release.bat): the core is linked in and started once; nothing is swapped.
#define ImTextureID ImU64
#include "host.h"
#include <atomic>
#include <cstdio>
#include <memory>
#include <shared_mutex>
#include <string>

#ifdef D16_STANDALONE
extern "C" const d16::Core *d16_get_core_api(uint32_t version, uint32_t size, reshade::api::device_api api);
#endif
extern "C" const d16::LayerInfo *d16_layer_info();
extern "C" const uint8_t *d16_mapped(uint64_t buffer);
extern "C" void d16_layer_start(HMODULE reshade);
extern "C" void d16_layer_stop();

using namespace reshade::api;
namespace {
HMODULE g_module;
std::wstring g_dir;
std::shared_ptr<d16::Metadata> g_metadata = std::make_shared<d16::Metadata>();
std::shared_mutex g_gate;
std::mutex g_reload;
// This thread holds g_gate for a swap. The cores' start and stop make GL calls, ReShade turns those
// into events on the same thread, and waiting for the gate there would hang the game.
thread_local bool t_swapping = false;
const d16::Core *g_core = nullptr;
// The renderer this process uses, known once the game has created its device.
std::atomic<device_api> g_api{};
FILETIME g_stamp{};
unsigned g_attempt = 0, g_generation = 0, g_frame = 0;
// The standalone core lives as long as this DLL: there is no replacement to synchronize with.
struct CallbackGate {
#ifndef D16_STANDALONE
    std::shared_lock<std::shared_mutex> lock{g_gate};
#endif
};

void log(const char *text, unsigned value = 0) {
    if (FILE *f = _wfopen((g_dir + L"\\doomdlss-loader.log").c_str(), L"a")) {
        fprintf(f, "%s %u\n", text, value); fclose(f);
    }
}
void try_load() {
#ifdef D16_STANDALONE
    if (g_core) return;
    const auto *next = d16_get_core_api(d16::kVersion, sizeof(d16::Core), g_api);
    const d16::Host host{g_module, reshade::internal::get_reshade_module_handle(), g_dir.c_str(),
        imgui_function_table_instance(), g_metadata.get(), d16_layer_info, d16_mapped};
    if (next && next->start(&host)) g_core = next;
    else log("Core start failed");
#else
    const std::unique_lock reload(g_reload, std::try_to_lock);
    if (!reload.owns_lock()) return;
    const auto source = g_dir + L"\\doomdlss_core.dll";
    WIN32_FILE_ATTRIBUTE_DATA before{}, after{};
    if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &before) ||
        !CompareFileTime(&before.ftLastWriteTime, &g_stamp)) return;
    CreateDirectoryW((g_dir + L"\\doomdlss_loaded").c_str(), nullptr);
    const auto copy = g_dir + L"\\doomdlss_loaded\\core_" + std::to_wstring(GetCurrentProcessId()) +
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
    const auto get = reinterpret_cast<d16::GetCore>(GetProcAddress(module, "d16_get_core_api"));
    const auto *next = get ? get(d16::kVersion, sizeof(d16::Core), g_api) : nullptr;
    if (!next || next->version != d16::kVersion || next->size != sizeof(d16::Core) ||
        !next->start || !next->stop || !next->present || !next->overlay) {
        FreeLibrary(module); DeleteFileW(copy.c_str()); log("Incompatible core"); return;
    }
    const std::unique_lock gate(g_gate);
    t_swapping = true;
    struct Done { ~Done() { t_swapping = false; } } done;
    const d16::Host host{g_module, reshade::internal::get_reshade_module_handle(), g_dir.c_str(),
        imgui_function_table_instance(), g_metadata.get(), d16_layer_info, d16_mapped};
    if (!next->start(&host)) { FreeLibrary(module); log("Core start failed"); return; }
    if (g_core) g_core->stop();
    g_core = next; g_stamp = before.ftLastWriteTime;
    log("Loaded core generation", ++g_generation);
    // Accepted DLLs stay mapped until exit; stop releases everything the core owns.
#endif
}
bool ours(device *owner) { return owner->get_api() == g_api; }

void init_pipeline(device *owner, pipeline_layout, uint32_t count, const pipeline_subobject *objects, pipeline handle) {
    const bool vulkan = owner->get_api() == device_api::vulkan;
    if (!vulkan && owner->get_api() != device_api::opengl) return;
    d16::Program program;
    for (uint32_t i = 0; i < count; ++i) {
        const auto type = static_cast<uint32_t>(objects[i].type);
        if (type < 1 || type > 7 || !objects[i].count) continue;
        const auto *desc = static_cast<const shader_desc *>(objects[i].data);
        if (!desc || !desc->code || !desc->code_size) continue;
        const auto *bytes = static_cast<const uint8_t *>(desc->code);
        uint32_t hash = 2166136261u;
        for (size_t j = 0; j < desc->code_size; ++j) hash = (hash ^ bytes[j]) * 16777619u;
        program.hash[type] = hash;
        if (vulkan) {
            const std::lock_guard lock(g_metadata->mutex);
            auto &code = g_metadata->modules[hash];
            if (code.empty()) code.assign(reinterpret_cast<const char *>(bytes), desc->code_size);
        } else program.source[type].assign(reinterpret_cast<const char *>(bytes), desc->code_size);
    }
    const std::lock_guard lock(g_metadata->mutex);
    g_metadata->programs[handle.handle] = std::move(program);
}
device *g_presenting = nullptr;
void init_device(device *owner) {
    const auto api = owner->get_api();
    if (api != device_api::opengl && api != device_api::vulkan) return;
    g_api = api;
    try_load();
}

// DLSS must be shut down while its device still exists. A later device starts the core again.
// OpenGL: a game may drop a helper context while the one it draws with lives on.
void destroy_device(device *owner) {
    if (!ours(owner)) return;
    if (owner->get_api() == device_api::opengl && g_presenting && g_presenting != owner) return;
    g_presenting = nullptr;
    const std::lock_guard reload(g_reload);
    const std::unique_lock gate(g_gate);
    t_swapping = true;
    if (g_core) g_core->stop();
    g_core = nullptr; g_stamp = {};
    t_swapping = false;
}

#define ENTER(dev, result) \
    if (t_swapping || !ours(dev)) return result; \
    [[maybe_unused]] const CallbackGate gate

void bind_pipeline(command_list *cmd, pipeline_stage stages, pipeline handle) {
    ENTER(cmd->get_device(), ); if (g_core && g_core->bind_pipeline) g_core->bind_pipeline(cmd, stages, handle);
}
void bind_viewports(command_list *cmd, uint32_t first, uint32_t count, const viewport *viewports) {
    ENTER(cmd->get_device(), ); if (g_core && g_core->bind_viewports) g_core->bind_viewports(cmd, first, count, viewports);
}
void bind_targets(command_list *cmd, uint32_t count, const resource_view *rtvs, resource_view dsv) {
    ENTER(cmd->get_device(), ); if (g_core && g_core->bind_targets) g_core->bind_targets(cmd, count, rtvs, dsv);
}
bool draw(command_list *cmd, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    ENTER(cmd->get_device(), false); return g_core && g_core->draw && g_core->draw(cmd, a, b, c, d);
}
bool draw_indexed(command_list *cmd, uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e) {
    ENTER(cmd->get_device(), false); return g_core && g_core->draw_indexed && g_core->draw_indexed(cmd, a, b, c, d, e);
}
bool dispatch(command_list *cmd, uint32_t x, uint32_t y, uint32_t z) {
    ENTER(cmd->get_device(), false); return g_core && g_core->dispatch && g_core->dispatch(cmd, x, y, z);
}
void push_constants(command_list *cmd, shader_stage stages, pipeline_layout layout, uint32_t param, uint32_t first, uint32_t count, const void *values) {
    ENTER(cmd->get_device(), ); if (g_core && g_core->push_constants) g_core->push_constants(cmd, stages, layout, param, first, count, values);
}
void bind_index_buffer(command_list *c, resource b, uint64_t o, uint32_t s) {
    ENTER(c->get_device(), ); if (g_core && g_core->bind_index_buffer) g_core->bind_index_buffer(c, b, o, s);
}
void bind_vertex_buffers(command_list *c, uint32_t f, uint32_t n, const resource *b, const uint64_t *o, const uint32_t *s) {
    ENTER(c->get_device(), ); if (g_core && g_core->bind_vertex_buffers) g_core->bind_vertex_buffers(c, f, n, b, o, s);
}
void push_descriptors(command_list *c, shader_stage s, pipeline_layout l, uint32_t p, const descriptor_table_update &u) {
    ENTER(c->get_device(), ); if (g_core && g_core->push_descriptors) g_core->push_descriptors(c, s, l, p, u);
}
void bind_pipeline_states(command_list *c, uint32_t n, const dynamic_state *s, const uint32_t *v) {
    ENTER(c->get_device(), ); if (g_core && g_core->bind_pipeline_states) g_core->bind_pipeline_states(c, n, s, v);
}
bool draw_or_dispatch_indirect(command_list *c, indirect_command t, resource b, uint64_t o, uint32_t n, uint32_t s) {
    ENTER(c->get_device(), false); return g_core && g_core->draw_or_dispatch_indirect && g_core->draw_or_dispatch_indirect(c, t, b, o, n, s);
}
bool clear_depth_stencil_view(command_list *c, resource_view v, const float *d, const uint8_t *s, uint32_t n, const rect *r) {
    ENTER(c->get_device(), false); return g_core && g_core->clear_depth_stencil_view && g_core->clear_depth_stencil_view(c, v, d, s, n, r);
}
void reset_command_list(command_list *c) {
    ENTER(c->get_device(), ); if (g_core && g_core->reset_command_list) g_core->reset_command_list(c);
}
void execute_command_list(command_queue *q, command_list *c) {
    ENTER(c->get_device(), ); if (g_core && g_core->execute_command_list) g_core->execute_command_list(q, c);
}
bool begin_render_pass(command_list *c, uint32_t n, const render_pass_render_target_desc *r, const render_pass_depth_stencil_desc *d, render_pass_flags f) {
    ENTER(c->get_device(), false); return g_core && g_core->begin_render_pass && g_core->begin_render_pass(c, n, r, d, f);
}
bool end_render_pass(command_list *c) {
    ENTER(c->get_device(), false); return g_core && g_core->end_render_pass && g_core->end_render_pass(c);
}
void bind_descriptor_tables(command_list *c, shader_stage s, pipeline_layout l, uint32_t f, uint32_t n, const descriptor_table *t, uint32_t k, const uint32_t *o) {
    ENTER(c->get_device(), ); if (g_core && g_core->bind_descriptor_tables) g_core->bind_descriptor_tables(c, s, l, f, n, t, k, o);
}
bool update_descriptor_tables(device *d, uint32_t n, const descriptor_table_update *u) {
    ENTER(d, false); return g_core && g_core->update_descriptor_tables && g_core->update_descriptor_tables(d, n, u);
}
void bind_scissor_rects(command_list *c, uint32_t f, uint32_t n, const rect *r) {
    ENTER(c->get_device(), ); if (g_core && g_core->bind_scissor_rects) g_core->bind_scissor_rects(c, f, n, r);
}
void barrier(command_list *c, uint32_t n, const resource *r, const resource_usage *a, const resource_usage *b) {
    ENTER(c->get_device(), ); if (g_core && g_core->barrier) g_core->barrier(c, n, r, a, b);
}
void destroy_resource(device *d, resource r) {
    ENTER(d, ); if (g_core && g_core->destroy_resource) g_core->destroy_resource(d, r);
}
void destroy_resource_view(device *d, resource_view v) {
    ENTER(d, ); if (g_core && g_core->destroy_resource_view) g_core->destroy_resource_view(d, v);
}
void present(effect_runtime *runtime) {
    if (!ours(runtime->get_device())) return;
    g_presenting = runtime->get_device();
#ifdef D16_STANDALONE
    if (!g_core) try_load();
#else
    if (++g_frame % 30 == 1) try_load();
#endif
    [[maybe_unused]] const CallbackGate gate;
    if (g_core) g_core->present(runtime);
}
void overlay(effect_runtime *runtime) {
    ENTER(runtime->get_device(), );
#ifndef D16_STANDALONE
    ImGui::Text("Development core: %u", g_generation);
#endif
    if (g_core) g_core->overlay(runtime);
    else ImGui::TextUnformatted("Waiting for the core.");
}
}
extern "C" __declspec(dllexport) const char *NAME = "DOOM 2016 DLSS";
#ifdef D16_STANDALONE
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA and DLSS Super Resolution for DOOM (2016).";
#else
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA development loader for DOOM (2016).";
#endif
// ReShade calls this after loading the add-on; in Vulkan that is inside vkCreateInstance, before the game has a device.
extern "C" __declspec(dllexport) bool AddonInit(HMODULE module, HMODULE reshade_module) {
        if (!reshade::register_addon(module, reshade_module)) return false;
        g_module = module;
        d16_layer_start(reshade_module);
        wchar_t path[MAX_PATH]; GetModuleFileNameW(module, path, MAX_PATH);
        g_dir = path; g_dir.resize(g_dir.find_last_of(L'\\'));
        reshade::register_event<reshade::addon_event::init_device>(init_device);
        reshade::register_event<reshade::addon_event::destroy_device>(destroy_device);
        reshade::register_event<reshade::addon_event::init_pipeline>(init_pipeline);
        reshade::register_event<reshade::addon_event::bind_pipeline>(bind_pipeline);
        reshade::register_event<reshade::addon_event::bind_viewports>(bind_viewports);
        reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(bind_targets);
        reshade::register_event<reshade::addon_event::draw>(draw);
        reshade::register_event<reshade::addon_event::draw_indexed>(draw_indexed);
        reshade::register_event<reshade::addon_event::dispatch>(dispatch);
        reshade::register_event<reshade::addon_event::push_constants>(push_constants);
        reshade::register_event<reshade::addon_event::bind_index_buffer>(bind_index_buffer);
        reshade::register_event<reshade::addon_event::bind_vertex_buffers>(bind_vertex_buffers);
        reshade::register_event<reshade::addon_event::push_descriptors>(push_descriptors);
        reshade::register_event<reshade::addon_event::bind_pipeline_states>(bind_pipeline_states);
        reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(draw_or_dispatch_indirect);
        reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(clear_depth_stencil_view);
        reshade::register_event<reshade::addon_event::reset_command_list>(reset_command_list);
        reshade::register_event<reshade::addon_event::execute_command_list>(execute_command_list);
        reshade::register_event<reshade::addon_event::begin_render_pass>(begin_render_pass);
        reshade::register_event<reshade::addon_event::end_render_pass>(end_render_pass);
        reshade::register_event<reshade::addon_event::bind_descriptor_tables>(bind_descriptor_tables);
        reshade::register_event<reshade::addon_event::update_descriptor_tables>(update_descriptor_tables);
        reshade::register_event<reshade::addon_event::bind_scissor_rects>(bind_scissor_rects);
        reshade::register_event<reshade::addon_event::barrier>(barrier);
        reshade::register_event<reshade::addon_event::destroy_resource>(destroy_resource);
        reshade::register_event<reshade::addon_event::destroy_resource_view>(destroy_resource_view);
        reshade::register_event<reshade::addon_event::reshade_present>(present);
        reshade::register_overlay("DOOM 2016 DLSS", overlay);
        return true;
}
extern "C" __declspec(dllexport) void AddonUninit(HMODULE module, HMODULE reshade_module) {
    d16_layer_stop();
    if (g_core) g_core->stop();
    g_core = nullptr;
    reshade::unregister_addon(module, reshade_module);
}
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(module);
    return TRUE;
}
