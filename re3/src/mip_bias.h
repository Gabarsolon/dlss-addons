// Included by core.cpp. Gives the game's material samplers a negative mip bias
// while DLSS upscales, by swapping them right after the game binds them.
namespace mip {

struct Cache {
    std::mutex mutex;
    float bias = 0;                 // 0 leaves the game's samplers alone
    int target = 0;                 // 0 both kinds, 1 anisotropic only, 2 repeating trilinear only
    struct Entry {
        ID3D11SamplerState *biased = nullptr;
#ifdef RE3_DEV
        // std::map nodes stay valid. Reset counts in place when logging.
        unsigned *kind_count = nullptr, *bias_count = nullptr;
#endif
    };
    std::unordered_map<ID3D11SamplerState *, Entry> replaced; // both referenced, including unchanged originals
    std::unordered_set<ID3D11SamplerState *> ours;
#ifdef RE3_DEV
    std::map<uint32_t, unsigned> kinds;
    std::map<float, unsigned> seen; // the game's own bias on material samplers
    uint64_t swaps = 0;
#endif

    void clear_locked() {
        for (auto &entry : replaced) {
            if (entry.second.biased) entry.second.biased->Release();
            entry.first->Release();
        }
        replaced.clear(); ours.clear();
    }
    void clear() { const std::lock_guard lock(mutex); clear_locked(); }
    void set(float value, int which) {
        const std::lock_guard lock(mutex);
        if (std::fabs(value - bias) < 0.001f && which == target) return;
        clear_locked(); bias = value; target = which;
    }
    // Material textures: anisotropic, or trilinear that repeats. Not shadow or post samplers.
    bool material(const D3D11_SAMPLER_DESC &desc) const {
        const bool comparison = (desc.Filter & 0x180) != 0;
        const bool anisotropic = desc.Filter == D3D11_FILTER_ANISOTROPIC;
        const bool trilinear = desc.Filter == D3D11_FILTER_MIN_MAG_MIP_LINEAR && desc.AddressU != D3D11_TEXTURE_ADDRESS_CLAMP;
        return !comparison && desc.MaxLOD > 0 && ((anisotropic && target != 2) || (trilinear && target != 1));
    }
    void bound(ID3D11DeviceContext *ctx, UINT slot, UINT count, const reshade::api::sampler *samplers) {
        const std::lock_guard lock(mutex);
        if (bias == 0) return;
        for (UINT i = 0; i < count && slot + i < D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT; ++i) {
            auto *original = reinterpret_cast<ID3D11SamplerState *>(samplers[i].handle);
            if (!original || ours.count(original)) continue;
            auto it = replaced.find(original);
            if (it == replaced.end()) {
                D3D11_SAMPLER_DESC desc;
                original->GetDesc(&desc);
                const bool apply = material(desc);
                // Cache common non-material states too. Bound the extra references.
                if (!apply && replaced.size() >= 128) continue;
                Entry entry;
#ifdef RE3_DEV
                entry.kind_count = &kinds[(uint32_t(desc.Filter) << 16) | (uint32_t(desc.AddressU) << 8) | desc.MaxAnisotropy];
                if (apply) entry.bias_count = &seen[desc.MipLODBias];
#endif
                if (apply) {
                    ID3D11Device *device = nullptr;
                    original->GetDevice(&device);
                    desc.MipLODBias = std::clamp(desc.MipLODBias + bias, -8.0f, 8.0f);
                    if (FAILED(device->CreateSamplerState(&desc, &entry.biased))) entry.biased = nullptr;
                    device->Release();
                    if (entry.biased) ours.insert(entry.biased);
                }
                original->AddRef();
                it = replaced.emplace(original, entry).first;
            }
            const auto &entry = it->second;
#ifdef RE3_DEV
            ++*entry.kind_count;
            if (entry.bias_count) ++*entry.bias_count;
            if (entry.biased) ++swaps;
#endif
            if (entry.biased) ctx->PSSetSamplers(slot + i, 1, &entry.biased);
        }
    }
};
}
