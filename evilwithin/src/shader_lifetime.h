#pragma once
#include "host.h"
#include <d3d11.h>
#include <atomic>
#include <memory>
#include <new>

namespace tew {
// ReShade 6.8's global destroy_pipeline listener attaches another destruction callback on
// every creation request, including requests returning an already-cached state object.
// Attach one private COM object only to shaders whose bytecode we actually retain instead.
inline constexpr GUID kShaderLifetime = {0x6da793cf, 0x0cc1, 0x4d39, {0xa8, 0xb3, 0x2e, 0x47, 0x91, 0x78, 0x52, 0x6d}};

inline bool pin_shader_lifetime_code() {
    // A shader can outlive add-on unregistration. Its private object's vtable must stay
    // mapped until process exit; shared metadata also outlives the loader's global owner.
    static const bool pinned = [] {
        HMODULE module = nullptr;
        return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&pin_shader_lifetime_code), &module) != FALSE;
    }();
    return pinned;
}

class ShaderLifetime final : public IUnknown {
    std::atomic<ULONG> references{1};
    std::shared_ptr<Metadata> metadata;
    uint64_t handle;
public:
    ShaderLifetime(std::shared_ptr<Metadata> owner, uint64_t key) : metadata(std::move(owner)), handle(key) {}
    ~ShaderLifetime() {
        const std::lock_guard lock(metadata->mutex);
        metadata->shaders.erase(handle); // CPU data only; never call D3D while holding this lock
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid != __uuidof(IUnknown)) return E_NOINTERFACE;
        *object = static_cast<IUnknown *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return references.fetch_add(1, std::memory_order_relaxed) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = references.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (!remaining) delete this;
        return remaining;
    }
};

inline bool track_shader_lifetime(ID3D11DeviceChild *shader, const std::shared_ptr<Metadata> &metadata, uint64_t handle) {
    IUnknown *existing = nullptr;
    UINT bytes = sizeof(existing);
    if (SUCCEEDED(shader->GetPrivateData(kShaderLifetime, &bytes, &existing)) && existing) {
        existing->Release(); // GetPrivateData adds a reference to stored interface pointers
        return true;
    }
    if (!pin_shader_lifetime_code()) return false;
    auto *tracker = new (std::nothrow) ShaderLifetime(metadata, handle);
    if (!tracker) return false;
    const HRESULT attached = shader->SetPrivateDataInterface(kShaderLifetime, tracker);
    tracker->Release(); // shader owns the reference on success; no shader reference is kept by us
    return SUCCEEDED(attached);
}
}
