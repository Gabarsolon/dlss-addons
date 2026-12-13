// Included after host.h, mip_split.h and mip_bias.h by the rendering core.
namespace mip {
struct ShaderEdits {
    struct Entry {
        ID3D11PixelShader *original=nullptr, *edited=nullptr;
        Split split;
    };
    std::mutex mutex;
    std::unordered_map<ID3D11PixelShader *, Entry> entries;
    std::unordered_map<ID3D11PixelShader *, Entry *> reverse;
    std::unordered_set<ID3D11DeviceContext *> contexts;
    std::atomic<bool> active{false};
    re3::Metadata *owner=nullptr;

    Plan select(ID3D11DeviceContext *ctx, re3::Metadata &metadata, Cache &cache, bool enabled) {
        if (!enabled && !active.load(std::memory_order_relaxed)) return {};
        const std::lock_guard lock(mutex);
        owner=&metadata;
        std::array<int,16> empty; empty.fill(-1);
        ID3D11PixelShader *current=nullptr;
        ctx->PSGetShader(&current,nullptr,nullptr);
        Entry *entry=nullptr;
        const auto edited=reverse.find(current);
        if (edited!=reverse.end()) entry=edited->second;
        else if (const auto found=entries.find(current); found!=entries.end()) entry=&found->second;
        if (!enabled) {
            if (edited!=reverse.end()) ctx->PSSetShader(entry->original,nullptr,0);
            if (current) current->Release();
            cache.set_aliases(ctx,empty); return {};
        }
        if (!entry && current) {
            std::vector<uint8_t> bytes;
            uint32_t hash=0;
            {
                const std::lock_guard metadata_lock(metadata.mutex);
                const auto found=metadata.shaders.find(reinterpret_cast<uint64_t>(current));
                if (found!=metadata.shaders.end()) bytes=found->second.bytes, hash=found->second.hash;
            }
            auto [found,inserted]=entries.try_emplace(current);
            entry=&found->second; entry->original=current; current->AddRef();
            if (!bytes.empty()) {
                entry->split=split_material_reads(bytes.data(),bytes.size());
                if (!entry->split.bytes.empty()) {
                    ID3D11Device *device=nullptr; ctx->GetDevice(&device);
                    device->CreatePixelShader(entry->split.bytes.data(),entry->split.bytes.size()*4,nullptr,&entry->edited);
                    device->Release();
                    // Retain only classification and aliases after driver validation.
                    std::vector<uint32_t>().swap(entry->split.bytes);
                }
            }
            if (entry->edited) {
                reverse[entry->edited]=entry;
                // Existing pass identification must still see the game's hash.
                re3::Shader identity; identity.hash=hash; identity.stage=2;
                const std::lock_guard metadata_lock(metadata.mutex);
                metadata.shaders[reinterpret_cast<uint64_t>(entry->edited)]=std::move(identity);
            }
        }
        if (current) current->Release();
        if (!entry || !entry->edited) { cache.set_aliases(ctx,empty); return {}; }
        ctx->PSSetShader(entry->edited,nullptr,0);
        contexts.insert(ctx); active=true;
        cache.set_aliases(ctx,entry->split.source);
        return entry->split.plan;
    }
    void forget(ID3D11DeviceContext *ctx) { const std::lock_guard lock(mutex); contexts.erase(ctx); }
    void clear() {
        const std::lock_guard lock(mutex);
        for (auto *ctx:contexts) {
            ID3D11PixelShader *current=nullptr; ctx->PSGetShader(&current,nullptr,nullptr);
            const auto found=reverse.find(current);
            if (found!=reverse.end()) ctx->PSSetShader(found->second->original,nullptr,0);
            if (current) current->Release();
        }
        contexts.clear(); reverse.clear(); active=false;
        if (owner) {
            const std::lock_guard metadata_lock(owner->mutex);
            for (auto &[key,entry]:entries) if (entry.edited) owner->shaders.erase(reinterpret_cast<uint64_t>(entry.edited));
        }
        for (auto &[key,entry]:entries) {
            if (entry.edited) entry.edited->Release();
            if (entry.original) entry.original->Release();
        }
        entries.clear();
        owner=nullptr;
    }
};
}
