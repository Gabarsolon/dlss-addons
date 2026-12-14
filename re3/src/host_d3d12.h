// D3D12 state the loader tracks for the core. Included by host.h.
// The loader writes, the core only reads (it never allocates or frees any of it).
#pragma once

namespace re3::dx12 {
constexpr uint32_t kRootParams = 64, kRootConstants = 64, kTargets = 8, kViewports = 16;

struct RootParam {
    enum Kind : uint8_t { none, table, descriptor, constants };
    Kind kind = none;
    reshade::api::descriptor_type type{}; // root descriptor
    uint64_t handle = 0;                  // GPU table handle, or buffer view
    reshade::api::buffer_range buffer{};  // root constant buffer
    uint32_t count = 0;                   // root constants set
    uint32_t values[kRootConstants]{};
};
struct Root {
    uint64_t layout = 0; // ID3D12RootSignature
    RootParam params[kRootParams];
};
// Private data of a command list: what is bound on it right now.
struct __declspec(uuid("7e0c9a52-3b1d-4b8e-9c0f-5a2d64f1b8a3")) List {
    uint64_t pipeline = 0;
    uint32_t pixel_hash = 0; // of the bound pipeline, 0 if it has no pixel shader
    uint32_t compute_hash = 0; // of the last compute pipeline bound
    Root graphics, compute;
    reshade::api::resource_view targets[kTargets]{}, depth{};
    uint32_t target_count = 0, viewport_count = 0, scissor_count = 0, topology = 0;
    reshade::api::viewport viewports[kViewports]{};
    reshade::api::rect scissors[kViewports]{};
};
struct Mapped { const uint8_t *data = nullptr; uint64_t offset = 0; };
struct Shared {
    std::mutex mutex;
    // Root signature to its ranges, per root parameter.
    std::unordered_map<uint64_t, std::vector<std::vector<reshade::api::descriptor_range>>> layouts;
    // Descriptor heap to the shader resource view at each offset.
    std::unordered_map<uint64_t, std::vector<uint64_t>> heaps;
    std::unordered_map<uint64_t, Mapped> mapped; // buffer to its CPU address
};
}
