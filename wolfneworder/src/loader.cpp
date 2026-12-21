// Permanent OpenGL development loader: forwards ReShade events to wnodlss_core.dll and
// swaps the core when that file changes. No game code is modified.
// WNO_STANDALONE (build_release.bat): the core is linked in and started once; nothing is swapped.
#define ImTextureID ImU64
#include "host.h"
#include <cstdio>
#include <memory>
#include <shared_mutex>
#include <string>

#ifdef WNO_STANDALONE
extern "C" const wno::Core *wno_get_core_api(uint32_t version, uint32_t size);
#endif

using namespace reshade::api;
namespace {
HMODULE g_module;
std::wstring g_dir;
std::shared_ptr<wno::Metadata> g_metadata = std::make_shared<wno::Metadata>();
std::shared_mutex g_gate;
std::mutex g_reload;
// This thread holds g_gate for a swap. The cores' start and stop make GL calls, ReShade turns those
// into events on the same thread, and waiting for the gate there would hang the game.
thread_local bool t_swapping = false;
const wno::Core *g_core = nullptr;
FILETIME g_stamp{};
unsigned g_attempt = 0, g_generation = 0, g_frame = 0;
// The standalone core lives as long as this DLL: there is no replacement to synchronize with.
struct CallbackGate {
#ifndef WNO_STANDALONE
    std::shared_lock<std::shared_mutex> lock{g_gate};
#endif
};

void log(const char *text, unsigned value = 0) {
    if (FILE *f = _wfopen((g_dir + L"\\wnodlss-loader.log").c_str(), L"a")) {
        fprintf(f, "%s %u\n", text, value); fclose(f);
    }
}
void try_load() {
#ifdef WNO_STANDALONE
    if (g_core) return;
    const auto *next = wno_get_core_api(wno::kVersion, sizeof(wno::Core));
    const wno::Host host{g_module, reshade::internal::get_reshade_module_handle(), g_dir.c_str(),
        imgui_function_table_instance(), g_metadata.get()};
    if (next && next->start(&host)) g_core = next;
    else log("Core start failed");
#else
    const std::unique_lock reload(g_reload, std::try_to_lock);
    if (!reload.owns_lock()) return;
    const auto source = g_dir + L"\\wnodlss_core.dll";
    WIN32_FILE_ATTRIBUTE_DATA before{}, after{};
    if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &before) ||
        !CompareFileTime(&before.ftLastWriteTime, &g_stamp)) return;
    CreateDirectoryW((g_dir + L"\\wnodlss_loaded").c_str(), nullptr);
    const auto copy = g_dir + L"\\wnodlss_loaded\\core_" + std::to_wstring(GetCurrentProcessId()) +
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
    const auto get = reinterpret_cast<wno::GetCore>(GetProcAddress(module, "wno_get_core_api"));
    const auto *next = get ? get(wno::kVersion, sizeof(wno::Core)) : nullptr;
    if (!next || next->version != wno::kVersion || next->size != sizeof(wno::Core) ||
        !next->start || !next->stop || !next->present || !next->overlay) {
        FreeLibrary(module); DeleteFileW(copy.c_str()); log("Incompatible core"); return;
    }
    const std::unique_lock gate(g_gate);
    t_swapping = true;
    struct Done { ~Done() { t_swapping = false; } } done;
    const wno::Host host{g_module, reshade::internal::get_reshade_module_handle(), g_dir.c_str(),
        imgui_function_table_instance(), g_metadata.get()};
    if (!next->start(&host)) { FreeLibrary(module); log("Core start failed"); return; }
    if (g_core) g_core->stop();
    g_core = next; g_stamp = before.ftLastWriteTime;
    log("Loaded core generation", ++g_generation);
    // Accepted DLLs stay mapped until exit; stop releases everything the core owns.
#endif
}
bool gl(device *owner) { return owner->get_api() == device_api::opengl; }

void init_pipeline(device *owner, pipeline_layout, uint32_t count, const pipeline_subobject *objects, pipeline handle) {
    if (!gl(owner)) return;
    wno::Program program;
    for (uint32_t i = 0; i < count; ++i) {
        const auto type = static_cast<uint32_t>(objects[i].type);
        if (type < 1 || type > 7 || !objects[i].count) continue;
        const auto *desc = static_cast<const shader_desc *>(objects[i].data);
        if (!desc || !desc->code || !desc->code_size) continue;
        const auto *bytes = static_cast<const uint8_t *>(desc->code);
        uint32_t hash = 2166136261u;
        for (size_t j = 0; j < desc->code_size; ++j) hash = (hash ^ bytes[j]) * 16777619u;
        program.hash[type] = hash;
        program.source[type].assign(reinterpret_cast<const char *>(bytes), desc->code_size);
    }
    const std::lock_guard lock(g_metadata->mutex);
    g_metadata->programs[handle.handle] = std::move(program);
}
void init_device(device *owner) { if (gl(owner)) try_load(); }

#define ENTER(dev, result) \
    if (t_swapping || !gl(dev)) return result; \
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
void present(effect_runtime *runtime) {
    if (!gl(runtime->get_device())) return;
#ifdef WNO_STANDALONE
    if (!g_core) try_load();
#else
    if (++g_frame % 30 == 1) try_load();
#endif
    [[maybe_unused]] const CallbackGate gate;
    if (g_core) g_core->present(runtime);
}
void overlay(effect_runtime *runtime) {
    ENTER(runtime->get_device(), );
#ifndef WNO_STANDALONE
    ImGui::Text("Development core: %u", g_generation);
#endif
    if (g_core) g_core->overlay(runtime);
    else ImGui::TextUnformatted("Waiting for the core.");
}
}
extern "C" __declspec(dllexport) const char *NAME = "Wolfenstein TNO DLSS";
#ifdef WNO_STANDALONE
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA and DLSS Super Resolution for Wolfenstein: The New Order.";
#else
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA development loader for Wolfenstein: The New Order.";
#endif
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        if (!reshade::register_addon(module)) return FALSE;
        g_module = module;
        wchar_t path[MAX_PATH]; GetModuleFileNameW(module, path, MAX_PATH);
        g_dir = path; g_dir.resize(g_dir.find_last_of(L'\\'));
        reshade::register_event<reshade::addon_event::init_device>(init_device);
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
        reshade::register_event<reshade::addon_event::reshade_present>(present);
        reshade::register_overlay("Wolfenstein TNO DLSS", overlay);
    } else if (reason == DLL_PROCESS_DETACH) reshade::unregister_addon(module);
    return TRUE;
}
