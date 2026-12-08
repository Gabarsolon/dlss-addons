#pragma once
#include <imgui.h>
#include <reshade.hpp>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace re2 {
struct Shader { uint32_t hash = 0, stage = 0; std::vector<uint8_t> bytes; };
struct Binding { uint64_t vs = 0, ps = 0, cs = 0; };
struct Buffer {
    std::vector<uint8_t> bytes;
    const uint8_t *mapped = nullptr;
    uint64_t offset = 0, size = 0;
};
// CPU data only. No D3D calls or calls into a core while mutex is held.
struct Metadata {
    std::mutex mutex;
    std::unordered_map<uint64_t, Shader> shaders;
    std::unordered_map<uint64_t, Binding> bindings;
    std::unordered_map<uint64_t, Buffer> buffers;
};
struct Persistent {
    std::atomic<uint64_t> frame{0};
    bool enabled = false, hotkeys = true;
};
struct Host {
    HMODULE owner, reshade;
    const wchar_t *dir;
    const imgui_function_table *imgui;
    Metadata *metadata;
    Persistent *settings;
};
template <reshade::addon_event Event>
using Callback = typename reshade::addon_event_traits<Event>::decl;
constexpr uint32_t kVersion = 3;
struct Core {
    uint32_t version, size;
    bool (*start)(const Host *);
    void (*stop)();
    Callback<reshade::addon_event::destroy_device> destroy_device;
    Callback<reshade::addon_event::draw> draw;
    Callback<reshade::addon_event::draw_indexed> draw_indexed;
    Callback<reshade::addon_event::draw_or_dispatch_indirect> indirect;
    Callback<reshade::addon_event::dispatch> dispatch;
    Callback<reshade::addon_event::clear_depth_stencil_view> clear_depth;
    Callback<reshade::addon_event::reshade_present> present;
    void (*overlay)(reshade::api::effect_runtime *);
    // A constant buffer upload, before it reaches the GPU. True if data was changed.
    bool (*constants)(uint64_t buffer, void *data, size_t size);
    // Sampler binds only, after the game's own call.
    Callback<reshade::addon_event::push_descriptors> samplers;
};
using GetCore = const Core *(*)(uint32_t, uint32_t);
}
#ifdef RE2_SINGLE
extern "C" const re2::Core *re2_get_core_api(uint32_t,uint32_t);
#endif
