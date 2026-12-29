#pragma once
#include <imgui.h>
#include <reshade.hpp>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace hunter {
struct Shader { uint32_t hash = 0, stage = 0; std::vector<uint8_t> bytes; };
struct Binding { uint64_t vs = 0, ps = 0, cs = 0; };
// The TAA constants the core reads: the first 48 bytes of pixel cb1.
constexpr size_t kSnapshotBytes = 48;
struct Buffer {
    uint8_t bytes[kSnapshotBytes]{};
    const uint8_t *mapped = nullptr;
    // wanted: the core saw this buffer bound at the TAA resolve. Only these are read
    // back on Unmap: AMD maps dynamic buffers write-combined, where reads are very slow.
    // valid: bytes hold the buffer's current contents.
    bool wanted = false, valid = false;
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
constexpr uint32_t kVersion = 2;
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
};
using GetCore = const Core *(*)(uint32_t, uint32_t);
}
#ifdef HUNTER_SINGLE
extern "C" const hunter::Core *hunter_get_core_api(uint32_t,uint32_t);
#endif
