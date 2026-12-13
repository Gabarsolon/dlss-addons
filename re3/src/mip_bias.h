// Included by core.cpp. Gives the game's material samplers a negative mip bias
// while DLSS upscales, by swapping them right after the game binds them.
namespace mip {

struct Cache {
    std::mutex mutex;
    float bias = 0;                 // 0 leaves the game's samplers alone
    int target = 0;                 // 0 both kinds, 1 anisotropic, 2 repeating trilinear, 3 selective
    uint64_t generation = 1;
    std::atomic<bool> selective{false};
    std::atomic<unsigned> dirty_contexts{0};
    struct Context {
        ID3D11SamplerState *original[16]{}, *current[16]{};
        std::array<int,16> aliases;
        uint64_t generation = 0;
        Context() { aliases.fill(-1); }
    };
    std::unordered_map<ID3D11DeviceContext *, Context> contexts;
    struct Entry {
        D3D11_SAMPLER_DESC desc{};
        std::map<float, ID3D11SamplerState *> variants;
#ifdef RE3_DEV
        // std::map nodes stay valid. Reset counts in place when logging.
        unsigned *kind_count = nullptr, *bias_count = nullptr;
#endif
    };
    std::unordered_map<ID3D11SamplerState *, Entry> replaced; // both referenced, including unchanged originals
    std::unordered_map<ID3D11SamplerState *, std::vector<ID3D11SamplerState *>> originals;
    bool wants_plan() const { return selective.load(std::memory_order_relaxed); }
    bool needs_refresh() const { return wants_plan() || dirty_contexts.load(std::memory_order_relaxed) != 0; }
#ifdef RE3_DEV
    std::map<uint32_t, unsigned> kinds;
    std::map<float, unsigned> seen; // the game's own bias on material samplers
    uint64_t swaps = 0;
#endif

    void clear_locked() {
        for (auto &entry : replaced) {
            for (auto &[offset, variant] : entry.second.variants) if (variant) variant->Release();
            entry.first->Release();
        }
        replaced.clear(); originals.clear();
    }
    void clear() {
        const std::lock_guard lock(mutex);
        for (auto &[ctx, state] : contexts) {
            ID3D11SamplerState *actual[16]{};
            ctx->PSGetSamplers(0, 16, actual);
            for (UINT i = 0; i < 16; ++i) {
                if (actual[i] == state.current[i] && actual[i] != state.original[i]) ctx->PSSetSamplers(i, 1, &state.original[i]);
                if (actual[i]) actual[i]->Release();
                if (state.original[i]) state.original[i]->Release();
            }
        }
        contexts.clear(); dirty_contexts = 0; clear_locked();
    }
    void forget(ID3D11DeviceContext *ctx) {
        const std::lock_guard lock(mutex);
        const auto it = contexts.find(ctx);
        if (it == contexts.end()) return;
        if (it->second.generation != generation) --dirty_contexts;
        for (auto *original : it->second.original) if (original) original->Release();
        contexts.erase(it);
    }
    void set(float value, int which) {
        const std::lock_guard lock(mutex);
        if (std::fabs(value - bias) < 0.001f && which == target) return;
        bias = value; target = which; ++generation;
        dirty_contexts = static_cast<unsigned>(contexts.size());
        selective = target == 3 && bias != 0;
    }
    // Material textures: anisotropic, or trilinear that repeats. Not shadow or post samplers.
    bool material(const D3D11_SAMPLER_DESC &desc) const {
        const bool comparison = (desc.Filter & 0x180) != 0;
        const bool anisotropic = desc.Filter == D3D11_FILTER_ANISOTROPIC;
        const bool trilinear = desc.Filter == D3D11_FILTER_MIN_MAG_MIP_LINEAR && desc.AddressU != D3D11_TEXTURE_ADDRESS_CLAMP;
        const bool alpha_bilinear = target == 3 && desc.Filter == D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT &&
            desc.AddressU != D3D11_TEXTURE_ADDRESS_CLAMP;
        return !comparison && desc.MaxLOD > 0 && ((anisotropic && target != 2) || (trilinear && target != 1) || alpha_bilinear);
    }
    Context &context_locked(ID3D11DeviceContext *ctx) {
        auto [it, inserted] = contexts.try_emplace(ctx);
        if (inserted) {
            it->second.generation = generation;
            ctx->PSGetSamplers(0, 16, it->second.original);
            std::copy(std::begin(it->second.original), std::end(it->second.original), it->second.current);
        }
        return it->second;
    }
    void set_aliases(ID3D11DeviceContext *ctx, const std::array<int,16> &sources) {
        const std::lock_guard lock(mutex);
        if (contexts.find(ctx)==contexts.end() && std::all_of(sources.begin(),sources.end(),[](int s){return s<0;})) return;
        context_locked(ctx).aliases=sources;
    }
    static bool material_view(ID3D11ShaderResourceView *view) {
        if (!view) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        view->GetDesc(&srv);
        if (srv.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || srv.Texture2D.MipLevels <= 1) return false;
        ID3D11Resource *resource = nullptr;
        view->GetResource(&resource);
        ID3D11Texture2D *texture = nullptr;
        const bool ok = resource && SUCCEEDED(resource->QueryInterface(&texture));
        if (resource) resource->Release();
        if (!ok) return false;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc); texture->Release();
        return desc.MipLevels > 1 && desc.ArraySize == 1 && desc.SampleDesc.Count == 1 &&
            !(desc.BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_UNORDERED_ACCESS)) &&
            !(desc.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE) && desc.Usage != D3D11_USAGE_STAGING;
    }
    ID3D11SamplerState *replacement_locked(ID3D11SamplerState *original) {
        if (!original || bias == 0) return original;
        auto it = replaced.find(original);
        if (it == replaced.end()) {
            D3D11_SAMPLER_DESC desc;
            original->GetDesc(&desc);
            const bool apply = material(desc);
            // Cache common non-material states too. Bound the extra references.
            if (!apply && replaced.size() >= 128) return original;
            Entry entry;
            entry.desc = desc;
#ifdef RE3_DEV
            entry.kind_count = &kinds[(uint32_t(desc.Filter) << 16) | (uint32_t(desc.AddressU) << 8) | desc.MaxAnisotropy];
            if (apply) entry.bias_count = &seen[desc.MipLODBias];
#endif
            original->AddRef();
            it = replaced.emplace(original, entry).first;
        }
        auto &entry = it->second;
        if (!material(entry.desc)) return original;
        auto variant = entry.variants.find(bias);
        if (variant == entry.variants.end()) {
            auto desc = entry.desc;
            desc.MipLODBias = std::clamp(desc.MipLODBias + bias, -8.0f, 8.0f);
            ID3D11Device *device = nullptr;
            original->GetDevice(&device);
            ID3D11SamplerState *biased = nullptr;
            device->CreateSamplerState(&desc, &biased); device->Release();
            variant = entry.variants.emplace(bias, biased).first;
            if (biased) originals[biased].push_back(original);
        }
#ifdef RE3_DEV
        ++*entry.kind_count;
        if (entry.bias_count) ++*entry.bias_count;
        if (variant->second) ++swaps;
#endif
        return variant->second ? variant->second : original;
    }
    ID3D11SamplerState *original_locked(ID3D11SamplerState *actual, ID3D11SamplerState *preferred) {
        const auto found = originals.find(actual);
        if (found == originals.end() || replaced.count(actual)) return actual;
        if (std::find(found->second.begin(), found->second.end(), preferred) != found->second.end()) return preferred;
        return found->second.front();
    }
    void refresh_locked(ID3D11DeviceContext *ctx, Context &state, const Plan &plan) {
        // ClearState, command-list playback and other add-ons can change state
        // without our sampler callback. Reconcile against the real context.
        ID3D11SamplerState *actual[16]{};
        ctx->PSGetSamplers(0, 16, actual);
        for (unsigned s = 0; s < 16; ++s) {
            if (actual[s] != state.current[s]) {
                auto *original = original_locked(actual[s], state.original[s]);
                if (original) original->AddRef();
                if (state.original[s]) state.original[s]->Release();
                state.original[s] = original; state.current[s] = actual[s];
                if (actual[s]) actual[s]->Release();
            } else if (actual[s]) actual[s]->Release();
        }
        std::bitset<128> materials;
        if (bias != 0 && target == 3 && plan.valid) {
            std::bitset<128> needed;
            for (unsigned s = 0; s < 16; ++s) if (!plan.blocked[s]) needed |= plan.textures[s];
            for (unsigned t = 0; t < 128; ++t) if (needed[t]) {
                ID3D11ShaderResourceView *view = nullptr;
                ctx->PSGetShaderResources(t, 1, &view);
                materials.set(t, material_view(view));
                if (view) view->Release();
            }
        }
        for (UINT slot = 0; slot < 16; ++slot) {
            const int alias=state.aliases[slot];
            auto *desired = state.original[target==3 && bias!=0 && alias>=0 && alias<16 ? unsigned(alias) : slot];
            if (target != 3 || plan.allows(slot, materials)) desired = replacement_locked(desired);
            if (desired != state.current[slot]) {
                ctx->PSSetSamplers(slot, 1, &desired);
                state.current[slot] = desired;
            }
        }
        if (state.generation != generation) --dirty_contexts;
        state.generation = generation;
    }
    void changed(ID3D11DeviceContext *ctx, const Plan &plan) {
        const std::lock_guard lock(mutex);
        const auto it = contexts.find(ctx);
        if (target != 3 && (it == contexts.end() || it->second.generation == generation)) return;
        refresh_locked(ctx, context_locked(ctx), plan);
    }
    void bound(ID3D11DeviceContext *ctx, UINT slot, UINT count, const reshade::api::sampler *samplers, const Plan &plan) {
        const std::lock_guard lock(mutex);
        if (bias == 0 && contexts.find(ctx) == contexts.end()) return;
        auto &state = context_locked(ctx);
        for (UINT i = 0; i < count && slot + i < 16; ++i) {
            auto *original = reinterpret_cast<ID3D11SamplerState *>(samplers[i].handle);
            original = original_locked(original, state.original[slot + i]);
            if (original) original->AddRef();
            if (state.original[slot + i]) state.original[slot + i]->Release();
            state.original[slot + i] = original;
            state.current[slot + i] = original;
        }
        refresh_locked(ctx, state, plan);
    }
};
}
