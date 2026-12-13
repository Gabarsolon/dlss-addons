// Optional scene sampling. Geometry moves through the viewport. Camera constants
// are copied and corrected on the GPU in the same command stream as their draw.
// Game buffers are never changed and every overridden binding is restored.
#pragma once
#include <d3d11shader.h>
#include <algorithm>
#include <array>
namespace sampling {
enum class Kind { mvp, forward, inverse, previous };
struct Patch { Kind kind; UINT offset; UINT w_offset = 0; };
struct Layout { std::vector<Patch> patches; uint32_t hash = 0; };
struct Buffer {
    ID3D11Buffer *raw = nullptr, *copy = nullptr;
    ID3D11UnorderedAccessView *view = nullptr;
    UINT bytes = 0;
    void clear() { release(view); release(raw); release(copy); bytes = 0; }
    bool ensure(ID3D11Device *device, UINT size) {
        if (bytes == size && raw && copy && view) return true;
        clear();
        D3D11_BUFFER_DESC desc{}; desc.ByteWidth = size; desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS; desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        if (FAILED(device->CreateBuffer(&desc,nullptr,&raw))) return false;
        D3D11_UNORDERED_ACCESS_VIEW_DESC vd{}; vd.Format = DXGI_FORMAT_R32_TYPELESS;
        vd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; vd.Buffer.NumElements = size/4;
        vd.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (FAILED(device->CreateUnorderedAccessView(raw,&vd,&view))) return false;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER; desc.MiscFlags = 0;
        if (FAILED(device->CreateBuffer(&desc,nullptr,&copy))) return false;
        bytes = size; return true;
    }
};
struct Context { Buffer buffers[2]; ID3D11Buffer *parameters = nullptr; };
std::mutex mutex;
std::unordered_map<uint32_t,Layout> layouts;
std::unordered_map<ID3D11DeviceContext *,Context> contexts; // keys only; no retained game context/state
ID3D11Resource *scene_depth = nullptr, *sample_depth = nullptr;
ID3D11Device *device = nullptr;
ID3D11ComputeShader *shader = nullptr;
// HBAO clamps off-screen neighbours to the outermost depth texels, which jitter
// flips between surfaces. Keep that native sampling and average only those texels.
constexpr char kStableEdge[] = R"(
Texture2D<float> Current:register(t0);
RWTexture2D<float> Stable:register(u0);
[numthreads(8,8,1)] void main(uint3 p:SV_DispatchThreadID){
 uint w,h;Stable.GetDimensions(w,h);
 if(p.x>=w||p.y>=h)return;
 float value=Current.Load(int3(p.xy,0));
 if(p.x==0||p.y==0||p.x==w-1||p.y==h-1)value=lerp(value,Stable[p.xy],.9);
 Stable[p.xy]=value;
})";
ID3D11ComputeShader *ao_shader = nullptr;
ID3D11Texture2D *ao_stable = nullptr;
ID3D11ShaderResourceView *ao_view = nullptr;
ID3D11UnorderedAccessView *ao_uav = nullptr;
UINT ao_width = 0, ao_height = 0;
void release_ao() {
    release(ao_shader); release(ao_view); release(ao_uav); release(ao_stable);
    ao_width = ao_height = 0;
}
UINT width = 0, height = 0;
// Rendered screen-space projection offset, in pixels (same direction as NGX).
// A pixel samples the scene at the opposite displacement.
float sample[2]{}, previous[2]{};
struct RecordedSample { uint64_t frame; float x,y; bool mixed = false; uint32_t draws = 0; };
std::unordered_map<uint64_t,RecordedSample> recording, finished;
uint64_t sample_frame = 0, submissions = 0, delayed_submissions = 0, mixed_submissions = 0, max_submission_age = 0;
unsigned submission_logs = 0;
std::atomic<uint64_t> shifted{0}, reconstructed{0}, missed{0}, ao_edges{0};
constexpr UINT kBufferSize = 65536;
constexpr size_t kLayoutCount = 1024, kContextCount = 32;

constexpr char kPatchCamera[] = R"(
RWByteAddressBuffer Camera : register(u0);
cbuffer Parameters : register(b0) { uint4 Header; uint4 Patches[8]; };
[numthreads(1,1,1)] void main(uint3 id : SV_DispatchThreadID) {
    for (uint i=0;i<Header.x;i++) {
        uint kind=Patches[i].x, offset=Patches[i].y;
        float dx=asfloat(Patches[i].z), dy=asfloat(Patches[i].w);
        if (kind==0) {
            for (uint row=0;row<4;row++) {
                float4 value=asfloat(Camera.Load4(offset+row*16));
                value.w-=dx*value.x+dy*value.y;
                Camera.Store4(offset+row*16,asuint(value));
            }
        } else {
            float4 w=asfloat(Camera.Load4(offset+(kind==2 ? 32 : 48)));
            float4 x=asfloat(Camera.Load4(offset)), y=asfloat(Camera.Load4(offset+16));
            Camera.Store4(offset,asuint(x+dx*w));
            Camera.Store4(offset+16,asuint(y+dy*w));
        }
    }
}
)";
float halton(unsigned i, unsigned base) {
    float result = 0, step = 1;
    while (i) { step /= base; result += step * (i % base); i /= base; }
    return result;
}
// Returns the cached entry: a copy would allocate on every jittered draw. The
// map only grows under the sampling mutex, so the reference stays valid.
const Layout &layout(ID3D11DeviceChild *object) {
    static const Layout none;
    Layout result;
    if (!object) return none;
    std::vector<uint8_t> bytes;
    {
        const std::lock_guard lock(capture::g_host->metadata->mutex);
        const auto it = capture::g_host->metadata->shaders.find(reinterpret_cast<uint64_t>(object));
        if (it == capture::g_host->metadata->shaders.end()) return none;
        result.hash = it->second.hash;
        const auto known = layouts.find(result.hash);
        if (known != layouts.end()) return known->second;
        if (layouts.size() >= kLayoutCount) return none;
        bytes = it->second.bytes;
    }
    ID3D11ShaderReflection *reflection = nullptr;
    if (FAILED(D3DReflect(bytes.data(),bytes.size(),__uuidof(ID3D11ShaderReflection),
            reinterpret_cast<void **>(&reflection)))) return none;
    D3D11_SHADER_DESC desc{}; reflection->GetDesc(&desc);
    for (UINT cb = 0; cb < desc.ConstantBuffers; ++cb) {
        auto *block = reflection->GetConstantBufferByIndex(cb);
        D3D11_SHADER_BUFFER_DESC bd{}; block->GetDesc(&bd);
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        if (FAILED(reflection->GetResourceBindingDescByName(bd.Name,&binding)) || binding.BindPoint != 0) continue;
        for (const auto &name : {"mvpmatrix", "inverseviewprojectionmatrix", "inverseprojectionmatrix", "projectionmatrix", "prevviewprojectionmatrixrc"}) {
            const std::string first = std::string(name) + "x";
            D3D11_SHADER_VARIABLE_DESC variable{};
            if (FAILED(block->GetVariableByName(first.c_str())->GetDesc(&variable))) continue;
            // Particle shaders store these rows as x,y,w,z. Viewport jitter only
            // needs to identify a projected draw; no contiguous matrix is read.
            if (!strcmp(name,"mvpmatrix")) {
                bool projected = true, used = false;
                UINT y_offset = 0, w_offset = 0;
                for (const char axis : std::string("xyw")) {
                    const std::string field = std::string(name)+axis;
                    D3D11_SHADER_VARIABLE_DESC value{};
                    projected &= SUCCEEDED(block->GetVariableByName(field.c_str())->GetDesc(&value)) && value.Size == 16;
                    used |= (value.uFlags & D3D_SVF_USED) != 0;
                    if (axis == 'y') y_offset = value.StartOffset;
                    if (axis == 'w') w_offset = value.StartOffset;
                }
                if (projected && used && y_offset == variable.StartOffset+16)
                    result.patches.push_back({Kind::mvp,variable.StartOffset,w_offset});
                continue;
            }
            const bool inverse = !strncmp(name,"inverse",7), prev = !strncmp(name,"prev",4);
            const char *suffix = prev ? "xyw" : "xyzw";
            bool contiguous = true, used = false;
            for (UINT row = 0; suffix[row]; ++row) {
                const std::string field = std::string(name) + suffix[row];
                D3D11_SHADER_VARIABLE_DESC value{};
                contiguous &= SUCCEEDED(block->GetVariableByName(field.c_str())->GetDesc(&value)) &&
                    value.StartOffset == variable.StartOffset + row*16 && value.Size == 16;
                used |= (value.uFlags & D3D_SVF_USED) != 0;
            }
            if (contiguous && used)
                result.patches.push_back({inverse ? Kind::inverse : prev ? Kind::previous : !strcmp(name,"mvpmatrix") ? Kind::mvp : Kind::forward,variable.StartOffset});
        }
    }
    reflection->Release(); const auto &stored = layouts.emplace(result.hash,result).first->second;
    return stored;
}
void identify(ID3D11DeviceContext *ctx, ID3D11ShaderResourceView *depth) {
    const std::lock_guard lock(mutex);
    ID3D11DepthStencilView *dsv = nullptr; ctx->OMGetRenderTargets(0,nullptr,&dsv);
    ID3D11Resource *resource = nullptr;
    if (dsv) dsv->GetResource(&resource);
    release(dsv);
    if (resource != scene_depth) { release(scene_depth); scene_depth = resource; }
    else release(resource);
    resource = nullptr;
    if (depth) depth->GetResource(&resource);
    if (resource != sample_depth) { release(sample_depth); sample_depth = resource; }
    else release(resource);
    ID3D11Texture2D *texture = nullptr;
    if (scene_depth) scene_depth->QueryInterface(&texture);
    if (texture) {
        D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
        // New scene textures were not recognized/jittered during this frame's
        // geometry. Do not report the preceding extent's offset to DLSS.
        if(width!=desc.Width||height!=desc.Height)sample[0]=sample[1]=previous[0]=previous[1]=0;
        width=desc.Width;height=desc.Height;
    }
    release(texture);
}
// The engine alternates two depth-copy destinations. Track the current one at
// its checked copy pass, before AO/lighting consume it, rather than at late TAA.
void identify_depth_copy(ID3D11DeviceContext *ctx) {
    const std::lock_guard lock(mutex);
    if (!scene_depth || !width || !height) return;
    ID3D11ShaderResourceView *source = nullptr;
    ID3D11DepthStencilView *target = nullptr;
    ID3D11Resource *input = nullptr, *output = nullptr;
    ctx->PSGetShaderResources(1,1,&source);
    ctx->OMGetRenderTargets(0,nullptr,&target);
    if (source) source->GetResource(&input);
    if (target) target->GetResource(&output);
    ID3D11Texture2D *texture = nullptr;
    if (output) output->QueryInterface(&texture);
    D3D11_TEXTURE2D_DESC desc{};
    if (texture) texture->GetDesc(&desc);
    if (input == scene_depth && output && desc.Width == width && desc.Height == height &&
        desc.MipLevels == 1 && desc.ArraySize == 1 && desc.SampleDesc.Count == 1 &&
        (desc.Format == DXGI_FORMAT_R32G8X24_TYPELESS || desc.Format == DXGI_FORMAT_R32_TYPELESS)) {
        if (output != sample_depth) { release(sample_depth); sample_depth = output; output = nullptr; }
    }
    release(texture); release(input); release(output); release(source); release(target);
}
std::atomic<bool> jittering{false};
// F10 test only: leave one occlusion correction out.
std::atomic<bool> skip_ao_edge{false}, skip_ao_patch{false};
void publish(bool enabled, float strength, uint64_t frame, unsigned phases = 8) {
    const std::lock_guard lock(mutex);
    sample_frame = frame;
    previous[0] = sample[0]; previous[1] = sample[1];
    phases = (std::clamp)(phases,8u,128u);
    const unsigned phase = unsigned(frame % phases) + 1;
    for (unsigned i = 0; i != 2; ++i)
        sample[i] = enabled && width && height ? strength * (halton(phase,i ? 3 : 2) - .5f) : 0;
    jittering.store(sample[0] || sample[1], std::memory_order_release);
}
void current(float *value) {
    const std::lock_guard lock(mutex); value[0] = sample[0]; value[1] = sample[1];
}
void submission(reshade::api::command_list *primary, reshade::api::command_list *secondary) {
    const std::lock_guard lock(mutex);
    ID3D11CommandList *list = nullptr;
    const bool finishing = SUCCEEDED(reinterpret_cast<IUnknown *>(primary->get_native())->QueryInterface(&list));
    release(list);
    if (finishing) {
        const auto recorded = recording.find(secondary->get_native());
        if (recorded == recording.end()) {
            // A recycled command-list address may now contain only shadows/UI.
            // Do not mistake its previous lifetime's geometry for a submission.
            finished.erase(primary->get_native());
        } else {
            if (finished.size() >= 512) finished.clear();
            finished[primary->get_native()] = recorded->second; recording.erase(recorded);
        }
        return;
    }
    const auto found = finished.find(secondary->get_native());
    if (found == finished.end()) return;
    const auto &s = found->second;
    ++submissions;
    const bool mismatch = std::fabs(s.x-sample[0]) > 1e-6f || std::fabs(s.y-sample[1]) > 1e-6f;
    if (mismatch) ++delayed_submissions;
    if (s.mixed) ++mixed_submissions;
    if (sample_frame >= s.frame) max_submission_age = (std::max)(max_submission_age,sample_frame-s.frame);
    if (submission_logs++ < 10)
        log("Jitter submission current=%llu recorded=%llu applied=(%g,%g) expected=(%g,%g) draws=%u mismatch=%d mixed=%d",
            sample_frame,s.frame,s.x,s.y,sample[0],sample[1],s.draws,mismatch,s.mixed);
}
bool initialize(ID3D11DeviceContext *ctx) {
    ID3D11Device *owner = nullptr; ctx->GetDevice(&owner);
    if (device && device != owner) { owner->Release(); return false; }
    if (!device) device = owner; else owner->Release();
    if (shader) return true;
    ID3DBlob *code = nullptr, *errors = nullptr;
    const HRESULT compiled = D3DCompile(kPatchCamera,strlen(kPatchCamera),nullptr,nullptr,nullptr,"main","cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);
    if (FAILED(compiled)) log("Camera patch compile failed: %s",errors ? static_cast<char *>(errors->GetBufferPointer()) : "no details");
    release(errors);
    if (SUCCEEDED(compiled)) device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&shader);
    release(code); return shader != nullptr;
}
struct Guard {
    std::unique_lock<std::mutex> lock{mutex,std::defer_lock};
    ID3D11DeviceContext *ctx;
    ID3D11DeviceContext1 *ctx1 = nullptr;
    ID3D11Buffer *original[2]{};
    UINT first[2]{}, count[2]{};
    bool changed[2]{}, viewport_changed = false;
    ID3D11ShaderResourceView *original_ao = nullptr;
    bool ao_changed = false;
    D3D11_VIEWPORT viewport{};
    void stabilize_edge() {
        ID3D11Resource *resource = nullptr;
        ID3D11Texture2D *texture = nullptr;
        ctx->PSGetShaderResources(3,1,&original_ao);
        if (original_ao) original_ao->GetResource(&resource);
        if (resource) resource->QueryInterface(&texture);
        D3D11_TEXTURE2D_DESC td{};
        if (texture) texture->GetDesc(&td);
        release(texture);
        if (td.Format != DXGI_FORMAT_R32_FLOAT || td.Width >= width || td.Height >= height || td.MipLevels != 1 ||
            td.ArraySize != 1 || td.SampleDesc.Count != 1 || !initialize(ctx)) { release(resource); return; }
        if (!ao_shader) {
            ID3DBlob *code = nullptr, *errors = nullptr;
            if (SUCCEEDED(D3DCompile(kStableEdge,strlen(kStableEdge),nullptr,nullptr,nullptr,"main","cs_5_0",
                    D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors)))
                device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&ao_shader);
            release(code); release(errors);
        }
        if (td.Width != ao_width || td.Height != ao_height) {
            release(ao_view); release(ao_uav); release(ao_stable);
            ao_width = td.Width; ao_height = td.Height;
            td.Usage = D3D11_USAGE_DEFAULT; td.CPUAccessFlags = td.MiscFlags = 0;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            if (SUCCEEDED(device->CreateTexture2D(&td,nullptr,&ao_stable)) &&
                SUCCEEDED(device->CreateShaderResourceView(ao_stable,nullptr,&ao_view)) &&
                SUCCEEDED(device->CreateUnorderedAccessView(ao_stable,nullptr,&ao_uav)))
                ctx->CopyResource(ao_stable,resource);  // start from the current edge
        }
        release(resource);
        if (!ao_shader || !ao_view || !ao_uav) return;
        ID3D11ComputeShader *old_shader = nullptr;
        ID3D11ClassInstance *classes[256]{}; UINT class_count = 256;
        ID3D11ShaderResourceView *old_view = nullptr;
        ID3D11UnorderedAccessView *old_uav = nullptr, *none = nullptr;
        ctx->CSGetShader(&old_shader,classes,&class_count);
        ctx->CSGetShaderResources(0,1,&old_view);
        ctx->CSGetUnorderedAccessViews(0,1,&old_uav);
        ctx->CSSetShader(ao_shader,nullptr,0);
        ctx->CSSetShaderResources(0,1,&original_ao);
        ctx->CSSetUnorderedAccessViews(0,1,&ao_uav,nullptr);
        ctx->Dispatch((ao_width+7)/8,(ao_height+7)/8,1);
        ctx->CSSetUnorderedAccessViews(0,1,&none,nullptr);
        ctx->CSSetShader(old_shader,classes,class_count);
        ctx->CSSetShaderResources(0,1,&old_view);
        ctx->CSSetUnorderedAccessViews(0,1,&old_uav,nullptr);
        release(old_shader); release(old_view); release(old_uav);
        for (UINT i = 0; i < class_count; ++i) release(classes[i]);
        ctx->PSSetShaderResources(3,1,&ao_view);
        ao_changed = true; ++ao_edges;
    }
    explicit Guard(ID3D11DeviceContext *context, bool resolved = false) : ctx(context) {
        if (!jittering.load(std::memory_order_acquire)) return;
        lock.lock();
        struct Unlock { std::unique_lock<std::mutex> &lock; ~Unlock() { lock.unlock(); } } unlock{lock};
        if ((!sample[0] && !sample[1]) || !scene_depth || !width || !height) return;
        ID3D11DepthStencilView *dsv = nullptr; ctx->OMGetRenderTargets(0,nullptr,&dsv);
        ID3D11Resource *resource = nullptr;
        if (dsv) dsv->GetResource(&resource);
        const bool same_depth = resource == scene_depth;
        release(resource); release(dsv);
        UINT viewport_count = 1; ctx->RSGetViewports(&viewport_count,&viewport);
        bool scene = same_depth;
        if (!scene) {
            // GPU particle collision projects into the scene depth at t9;
            // restricting this test to t0..t3 misses that camera consumer.
            ID3D11ShaderResourceView *views[16]{}; ctx->PSGetShaderResources(0,16,views);
            for (auto *view : views) {
                resource = nullptr; if (view) view->GetResource(&resource);
                scene |= resource && (resource == scene_depth || resource == sample_depth);
                release(resource); if (view) view->Release();
            }
        }
        if (!scene || FAILED(ctx->QueryInterface(&ctx1))) return;
        const bool geometry = !resolved && viewport_count == 1 &&
            viewport.Width == width && viewport.Height == height;
        ID3D11VertexShader *vs = nullptr; ID3D11PixelShader *ps = nullptr;
        ctx->VSGetShader(&vs,nullptr,nullptr); ctx->PSGetShader(&ps,nullptr,nullptr);
        const Layout *stages[2]{&layout(vs),&layout(ps)};
        release(vs); release(ps);
        if (stages[1]->hash == 0xc563eb0a && !skip_ao_edge) stabilize_edge();
        const float dx = 2*sample[0]/width, dy = -2*sample[1]/height;
        const unsigned patched = skip_ao_patch && stages[1]->hash == 0xc563eb0a ? 1u : 2u;
        for (unsigned stage = 0; stage != patched; ++stage) {
            std::array<uint32_t,64> params{};
            for (const auto &patch : stages[stage]->patches) {
                if (patch.kind == Kind::mvp) {
                    if (stage == 0 && geometry && !viewport_changed) {
                        auto adjusted = viewport;
                        adjusted.TopLeftX += sample[0]; adjusted.TopLeftY += sample[1];
                        ctx->RSSetViewports(1,&adjusted); viewport_changed = true; ++shifted;
                        if (ctx->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED) {
                            if (recording.size() >= 32 && !recording.count(reinterpret_cast<uint64_t>(ctx))) recording.clear();
                            auto [record,inserted] = recording.try_emplace(reinterpret_cast<uint64_t>(ctx),RecordedSample{sample_frame,sample[0],sample[1]});
                            auto &s = record->second;
                            s.mixed |= std::fabs(s.x-sample[0]) > 1e-6f || std::fabs(s.y-sample[1]) > 1e-6f;
                            ++s.draws;
                        }
                    }
                    // Pixel shaders also project world positions into scene
                    // depth (particle simulation/collision). Their forward and
                    // inverse projections must use the same rendered offset.
                    if (stage == 0) continue;
                }
                // These depth-blended model shaders derive their ray varyings
                // from the unshifted MVP clip position inside the VS. Moving
                // the viewport already makes those rays follow scene sampling;
                // correcting their inverse again offsets the rays twice.
                if (stage == 0 && viewport_changed && patch.kind == Kind::inverse &&
                    (stages[stage]->hash == 0x811b0f06 || stages[stage]->hash == 0x27e099c6)) continue;
                if (params[0] == 8) { ++missed; continue; }
                const UINT base = 4+params[0]*4;
                const bool short_mvp = patch.kind == Kind::mvp && patch.w_offset == patch.offset+32;
                if (patch.kind == Kind::mvp && !short_mvp && patch.w_offset != patch.offset+48) { ++missed; continue; }
                params[base] = patch.kind == Kind::inverse ? 0 : patch.kind == Kind::previous || short_mvp ? 2 : 1;
                params[base+1] = patch.offset;
                const bool prev = patch.kind == Kind::previous && stages[stage]->hash != 0xb5059b1a;
                const float x = prev ? 2*previous[0]/width : dx, y = prev ? -2*previous[1]/height : dy;
                memcpy(&params[base+2],&x,4); memcpy(&params[base+3],&y,4); ++params[0];
            }
            if (!params[0]) continue;
            if (stage == 0) ctx1->VSGetConstantBuffers1(0,1,&original[stage],&first[stage],&count[stage]);
            else ctx1->PSGetConstantBuffers1(0,1,&original[stage],&first[stage],&count[stage]);
            D3D11_BUFFER_DESC desc{};
            if (original[stage]) original[stage]->GetDesc(&desc);
            bool valid = desc.ByteWidth && desc.ByteWidth <= kBufferSize;
            for (UINT i = 0; i < params[0]; ++i) {
                auto &offset = params[5+i*4]; offset += first[stage]*16;
                const UINT size = params[4+i*4] == 2 ? 48 : 64;
                valid &= offset <= desc.ByteWidth && size <= desc.ByteWidth-offset;
            }
            if (!valid || !initialize(ctx)) { ++missed; continue; }
            auto it = contexts.find(ctx);
            if (it == contexts.end()) {
                if (contexts.size() >= kContextCount) { ++missed; continue; }
                it = contexts.emplace(ctx,Context{}).first;
            }
            auto &state = it->second;
            if (!state.parameters) {
                D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(params); bd.Usage = D3D11_USAGE_DYNAMIC;
                bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                device->CreateBuffer(&bd,nullptr,&state.parameters);
            }
            auto &buffer = state.buffers[stage];
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (!state.parameters || !buffer.ensure(device,desc.ByteWidth) ||
                FAILED(ctx->Map(state.parameters,0,D3D11_MAP_WRITE_DISCARD,0,&mapped))) { ++missed; continue; }
            memcpy(mapped.pData,params.data(),sizeof(params)); ctx->Unmap(state.parameters,0);
            ID3D11ComputeShader *old_shader = nullptr;
            ID3D11ClassInstance *classes[256]{}; UINT class_count = 256;
            ID3D11Buffer *old_cb = nullptr; ID3D11UnorderedAccessView *old_uav = nullptr;
            ctx->CSGetShader(&old_shader,classes,&class_count);
            ctx->CSGetConstantBuffers(0,1,&old_cb); ctx->CSGetUnorderedAccessViews(0,1,&old_uav);
            ctx->CopyResource(buffer.raw,original[stage]);
            ctx->CSSetShader(shader,nullptr,0); ctx->CSSetConstantBuffers(0,1,&state.parameters);
            ctx->CSSetUnorderedAccessViews(0,1,&buffer.view,nullptr); ctx->Dispatch(1,1,1);
            ID3D11UnorderedAccessView *none = nullptr; ctx->CSSetUnorderedAccessViews(0,1,&none,nullptr);
            ctx->CopyResource(buffer.copy,buffer.raw);
            ctx->CSSetShader(old_shader,classes,class_count); ctx->CSSetConstantBuffers(0,1,&old_cb);
            ctx->CSSetUnorderedAccessViews(0,1,&old_uav,nullptr);
            release(old_shader); release(old_cb); release(old_uav);
            for (UINT i = 0; i < class_count; ++i) release(classes[i]);
            if (stage == 0) ctx1->VSSetConstantBuffers1(0,1,&buffer.copy,&first[stage],&count[stage]);
            else ctx1->PSSetConstantBuffers1(0,1,&buffer.copy,&first[stage],&count[stage]);
            changed[stage] = true; ++reconstructed;
        }
    }
    explicit operator bool() const { return viewport_changed || changed[0] || changed[1] || ao_changed; }
    ~Guard() {
        if (viewport_changed) ctx->RSSetViewports(1,&viewport);
        if (changed[0]) ctx1->VSSetConstantBuffers1(0,1,&original[0],&first[0],&count[0]);
        if (changed[1]) ctx1->PSSetConstantBuffers1(0,1,&original[1],&first[1],&count[1]);
        if (ao_changed) ctx->PSSetShaderResources(3,1,&original_ao);
        release(original_ao);
        release(original[0]); release(original[1]); release(ctx1);
    }
};
void reset() {
    const std::lock_guard lock(mutex);
    sample[0] = sample[1] = previous[0] = previous[1] = 0;
    width = height = 0; release(scene_depth); release(sample_depth);
    layouts.clear();
    for (auto &[key,context] : contexts) {
        for (auto &buffer : context.buffers) buffer.clear();
        release(context.parameters);
    }
    contexts.clear(); release_ao(); release(shader); release(device);
    recording.clear(); finished.clear();
}
}
