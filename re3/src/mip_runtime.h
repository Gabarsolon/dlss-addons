// Included after host.h, mip_split.h and mip_bias.h by the rendering core.
namespace mip {
struct ShaderEdits {
    struct Entry {
        ID3D11PixelShader *original=nullptr, *edited=nullptr;
        Split split;
        uint32_t hash=0;
    };
    std::mutex mutex;
    std::unordered_map<ID3D11PixelShader *, Entry> entries;
    std::unordered_map<ID3D11PixelShader *, Entry *> reverse;
    std::unordered_set<ID3D11DeviceContext *> contexts;
    std::atomic<bool> active{false};
    re3::Metadata *owner=nullptr;
#ifdef RE3_DEV
    // Dev: pixel shaders (by game hash) replaced by a magenta marker, to see what they draw.
    std::unordered_set<uint32_t> hide;
    ID3D11PixelShader *marker=nullptr;
    ID3D11PixelShader *get_marker(ID3D11DeviceContext *ctx) {
        if (marker) return marker;
        static const char source[]="struct O{float4 a:SV_Target0;float4 b:SV_Target1;float4 c:SV_Target2;float4 d:SV_Target3;};"
            "O main(float4 p:SV_Position){O o;o.a=o.b=o.c=o.d=float4(1,0,1,1);return o;}";
        ID3DBlob *code=nullptr;
        if (SUCCEEDED(D3DCompile(source,sizeof(source)-1,nullptr,nullptr,nullptr,"main","ps_5_0",0,0,&code,nullptr))) {
            ID3D11Device *device=nullptr; ctx->GetDevice(&device);
            device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&marker);
            device->Release(); code->Release();
        }
        return marker;
    }
#endif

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
            entry=&found->second; entry->original=current; current->AddRef(); entry->hash=hash;
            if (!bytes.empty()) {
                entry->split=split_material_reads(bytes.data(),bytes.size());
                if (!entry->split.bytes.empty()) {
                    ID3D11Device *device=nullptr; ctx->GetDevice(&device);
                    device->CreatePixelShader(entry->split.bytes.data(),entry->split.bytes.size()*4,nullptr,&entry->edited);
                    device->Release();
                    // Retain only classification and aliases after driver validation.
                    std::vector<uint32_t>().swap(entry->split.bytes);
                }
#ifdef RE3_DEV
                // Texture names per analysed pixel shader, to see why a material is not selected.
                ID3D11ShaderReflection *reflection=nullptr;
                std::string names;
                if (SUCCEEDED(D3DReflect(bytes.data(),bytes.size(),__uuidof(ID3D11ShaderReflection),reinterpret_cast<void **>(&reflection)))) {
                    D3D11_SHADER_DESC desc{}; reflection->GetDesc(&desc);
                    for (UINT i=0;i<desc.BoundResources;++i) {
                        D3D11_SHADER_INPUT_BIND_DESC binding{};
                        if (SUCCEEDED(reflection->GetResourceBindingDesc(i,&binding)) && binding.Type==D3D_SIT_TEXTURE)
                            names+=std::string(binding.Name)+"@t"+std::to_string(binding.BindPoint)+" ";
                    }
                    reflection->Release();
                }
                log("mipshader %08x edited=%d %s",hash,entry->edited!=nullptr,names.c_str());
#endif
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
#ifdef RE3_DEV
        if (entry && hide.count(entry->hash)) { ctx->PSSetShader(get_marker(ctx),nullptr,0); contexts.insert(ctx); active=true; cache.set_aliases(ctx,empty); return {}; }
#endif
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
#ifdef RE3_DEV
        if (marker) { marker->Release(); marker=nullptr; }
#endif
    }
};
}
