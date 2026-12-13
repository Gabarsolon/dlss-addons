#pragma once
// ABI between the permanent loader and the hot-swappable core. A change here needs a game restart.
#include <imgui.h>
#include <reshade.hpp>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

#define TEW2_VERSION "0.1.0"

namespace tew2 {
struct Shader { uint32_t hash = 0; char stage = 0; std::vector<uint8_t> bytes; };
// CPU data only, kept by the loader so a reloaded core knows shaders created earlier.
// The key is the native shader pointer. No D3D calls or calls into a core while mutex is held.
struct Metadata {
    std::mutex mutex;
    std::unordered_map<uint64_t, Shader> shaders;
};
struct Host {
    HMODULE owner, reshade;
    const wchar_t *dir;
    const imgui_function_table *imgui;
    Metadata *metadata;
};
template <reshade::addon_event Event>
using Callback = typename reshade::addon_event_traits<Event>::decl;
constexpr uint32_t kVersion = 1;
// Event callbacks may be null. start, stop, present and overlay are required.
struct Core {
    uint32_t version, size;
    bool (*start)(const Host *);
    void (*stop)();
    Callback<reshade::addon_event::destroy_device> destroy_device;
    Callback<reshade::addon_event::destroy_swapchain> destroy_swapchain;
    Callback<reshade::addon_event::draw> draw;
    Callback<reshade::addon_event::draw_indexed> draw_indexed;
    Callback<reshade::addon_event::draw_or_dispatch_indirect> indirect;
    Callback<reshade::addon_event::dispatch> dispatch;
    Callback<reshade::addon_event::bind_render_targets_and_depth_stencil> bind_targets;
    Callback<reshade::addon_event::clear_render_target_view> clear_target;
    Callback<reshade::addon_event::clear_depth_stencil_view> clear_depth;
    Callback<reshade::addon_event::copy_resource> copy_resource;
    Callback<reshade::addon_event::copy_texture_region> copy_texture;
    Callback<reshade::addon_event::resolve_texture_region> resolve;
    Callback<reshade::addon_event::map_buffer_region> map_buffer;
    Callback<reshade::addon_event::unmap_buffer_region> unmap_buffer;
    Callback<reshade::addon_event::update_buffer_region> update_buffer;
    Callback<reshade::addon_event::execute_secondary_command_list> execute_secondary;
    Callback<reshade::addon_event::reshade_present> present;
    Callback<reshade::addon_event::push_descriptors> samplers;
    void (*overlay)(reshade::api::effect_runtime *);
};
using GetCore = const Core *(*)(uint32_t, uint32_t);
}
