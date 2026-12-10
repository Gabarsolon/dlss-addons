// Included by core.cpp. Gives the game's material samplers a negative mip bias
// while DLSS upscales, by swapping them right after the game binds them.
// The game binds tens of thousands of samplers per frame from several threads, so the hot path
// takes no lock: every thread keeps its own cache of decisions and asks the shared table (under
// the lock) only for a sampler it has not seen since the bias last changed.
namespace mip {

struct Cache {
    std::mutex mutex;
    float bias = 0;                 // 0 leaves the game's samplers alone
    int target = 0;                 // 0 both kinds, 1 anisotropic only, 2 repeating trilinear only, 3 every sampler with mips
    std::atomic<uint32_t> generation = 1; // changes whenever bias or target changes, flushing the thread caches
    std::map<uint32_t, unsigned> kinds; // filter, address and anisotropy of every distinct sampler seen
    // Key is a sampler the game bound; value is our biased copy, null to leave it alone, or the key itself
    // when the key is one of our copies (a copy bound by us comes back through the same event).
    std::unordered_map<ID3D11SamplerState *, ID3D11SamplerState *> decided;
    // Retired tables are freed later: a thread may still hold a pointer from its cache.
    std::vector<std::pair<ULONGLONG, std::unordered_map<ID3D11SamplerState *, ID3D11SamplerState *>>> retired;
    std::map<float, unsigned> seen; // the game's own bias on material samplers
    std::atomic<uint64_t> swaps = 0;

    static void release_table(std::unordered_map<ID3D11SamplerState *, ID3D11SamplerState *> &table) {
        for (auto &entry : table) {
            if (entry.second == entry.first) continue;
            if (entry.second) entry.second->Release();
            entry.first->Release();
        }
        table.clear();
    }
    void retire_locked() {
        if (!decided.empty()) retired.emplace_back(GetTickCount64(), std::move(decided));
        decided.clear();
    }
    // Free tables retired more than 10 s ago (call from the present callback).
    void purge() {
        const std::lock_guard lock(mutex);
        const ULONGLONG now = GetTickCount64();
        for (auto it = retired.begin(); it != retired.end();) {
            if (now - it->first > 10000) { release_table(it->second); it = retired.erase(it); }
            else ++it;
        }
    }
    // Only while no hook can run (the loader holds its gate when a core stops).
    void clear() {
        const std::lock_guard lock(mutex);
        release_table(decided);
        for (auto &entry : retired) release_table(entry.second);
        retired.clear();
        generation.fetch_add(1, std::memory_order_release);
    }
    void set(float value, int which) {
        const std::lock_guard lock(mutex);
        if (std::fabs(value - bias) < 0.001f && which == target) return;
        retire_locked(); bias = value; target = which;
        generation.fetch_add(1, std::memory_order_release);
    }
    // Material textures: anisotropic, or trilinear that repeats. Not shadow or post samplers.
    static bool material(const D3D11_SAMPLER_DESC &desc, int target) {
        const bool comparison = (desc.Filter & 0x180) != 0;
        if (target == 3) return !comparison && desc.MaxLOD > 0; // also point and clamped samplers (virtual texture page tables)
        const bool anisotropic = desc.Filter == D3D11_FILTER_ANISOTROPIC;
        const bool trilinear = desc.Filter == D3D11_FILTER_MIN_MAG_MIP_LINEAR && desc.AddressU != D3D11_TEXTURE_ADDRESS_CLAMP;
        return !comparison && desc.MaxLOD > 0 && ((anisotropic && target != 2) || (trilinear && target != 1));
    }
    // Slow path, once per sampler per thread per generation.
    ID3D11SamplerState *decide(ID3D11SamplerState *original) {
        const std::lock_guard lock(mutex);
        auto it = decided.find(original);
        if (it == decided.end()) {
            D3D11_SAMPLER_DESC desc;
            original->GetDesc(&desc);
            ++kinds[(uint32_t(desc.Filter) << 16) | (uint32_t(desc.AddressU) << 8) | desc.MaxAnisotropy];
            ID3D11SamplerState *biased = nullptr;
            if (material(desc, target)) {
                ++seen[desc.MipLODBias];
                const float adjusted = std::clamp(desc.MipLODBias + bias, -8.0f, 8.0f);
                // Identical descriptors return the original COM object. Do not insert it as a
                // non-owning "our copy" sentinel: that would hide the references owned below.
                if (adjusted != desc.MipLODBias) {
                    ID3D11Device *device = nullptr;
                    original->GetDevice(&device);
                    desc.MipLODBias = adjusted;
                    if (FAILED(device->CreateSamplerState(&desc, &biased))) biased = nullptr;
                    device->Release();
                }
            }
            if (biased) decided.emplace(biased, biased);
            original->AddRef();
            it = decided.emplace(original, biased).first;
        }
        return it->second;
    }
    void bound(ID3D11DeviceContext *ctx, UINT slot, UINT count, const reshade::api::sampler *samplers) {
        struct Local {
            uint32_t generation = 0;
            bool active = false;
            unsigned pending = 0;
            std::unordered_map<ID3D11SamplerState *, ID3D11SamplerState *> decisions;
        };
        thread_local Local local;
        const uint32_t current = generation.load(std::memory_order_acquire);
        if (local.generation != current) {
            local.decisions.clear();
            const std::lock_guard lock(mutex);
            local.active = bias != 0;
            local.generation = generation.load(std::memory_order_acquire);
        }
        if (!local.active) return;
        for (UINT i = 0; i < count && slot + i < D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT; ++i) {
            auto *original = reinterpret_cast<ID3D11SamplerState *>(samplers[i].handle);
            if (!original) continue;
            auto it = local.decisions.find(original);
            if (it == local.decisions.end())
                it = local.decisions.emplace(original, decide(original)).first;
            if (it->second && it->second != original) {
                ctx->PSSetSamplers(slot + i, 1, &it->second);
                if (++local.pending == 4096) { swaps.fetch_add(local.pending, std::memory_order_relaxed); local.pending = 0; }
            }
        }
    }
};
}
