// D3D12 DLAA, included by core.cpp after dlss.h. Records into the game's own
// command list; core_d3d12.h puts the game's bindings back afterwards.
namespace dlss12 {

// This build's velocity is in R and G (its TAA reads them), not G and B as in DirectX 11.
// As dlss::kPrepare, but a pixel shader: the game's inputs are already readable
// from a pixel shader, so none of its resources needs a state change.
constexpr char kPrepare12[] = R"(
cbuffer Constants : register(b0) { float2 ProjectionJitter; float2 Size; float Limit; };
Texture2D<float4> Color : register(t0);
Texture2D<float4> Velocity : register(t1);
Texture2D<float> Depth : register(t2);
struct Output { float4 color : SV_Target0; float2 motion : SV_Target1; float depth : SV_Target2; };
Output ps(float4 position : SV_Position) {
    int3 p = int3(position.xy,0);
    Output o;
    float3 c = min(max(Color.Load(p).rgb,0),65000);
    if (Limit > 0) c *= min(1,Limit / max(dot(c,float3(.2126,.7152,.0722)),1e-4));
    o.color = float4(c,1);
    o.motion = (Velocity.Load(p).rg - ProjectionJitter) * Size * float2(0.5,-0.5);
    o.depth = Depth.Load(p);
    return o;
}
)";

// The game's TAA vertex shader makes the exposure: WhitePt (raw, t0) times the adjustment in
// Tonemap (b1), as in DirectX 11. Drawn with the game's root signature and arguments still bound.
constexpr char kExposure12[] = R"(
cbuffer Tonemap : register(b1) { float Adjustment; float TonemapRange; float Unused; float PreTonemapRange; int UseAuto; };
ByteAddressBuffer WhitePoint : register(t0);
struct Point { float4 position : SV_Position; nointerpolation float exposure : EXPOSURE; };
Point vs(uint id : SV_VertexID) {
    Point o;
    o.position = float4(float2((id << 1) & 2, id & 2) * float2(2,-2) + float2(-1,1), 0, 1);
    float value = (UseAuto != 0 ? asfloat(WhitePoint.Load(0)) : 1) * Adjustment;
    o.exposure = isfinite(value) && value > 0 ? value : 1;
    return o;
}
float ps(Point i) : SV_Target { return i.exposure; }
)";

constexpr D3D12_RESOURCE_STATES kExposureRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE;

constexpr UINT kSets = 64, kSetSize = 3; // descriptor ring, one set per pass
constexpr uint64_t kRetireFrames = 8;    // before a replaced object may be freed

struct Texture {
    ID3D12Resource *resource = nullptr;
    bool create(ID3D12Device *device, UINT width, UINT height, DXGI_FORMAT format,
        D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; desc.Width = width; desc.Height = height;
        desc.DepthOrArraySize = desc.MipLevels = 1; desc.SampleDesc.Count = 1;
        desc.Format = format; desc.Flags = flags;
        return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&resource)));
    }
};

// A view cannot be typeless, and RenoDX's upgraded textures are.
DXGI_FORMAT typed(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    default: return format;
    }
}

void transition(ID3D12GraphicsCommandList *list, ID3D12Resource *const *resources, UINT count,
    D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barriers[4]{};
    for (UINT i = 0; i < count && i < 4; ++i) {
        barriers[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barriers[i].Transition = {resources[i], D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    }
    list->ResourceBarrier((std::min)(count, 4u), barriers);
}

struct Engine {
    ID3D12Device *device = nullptr;
    ID3D12RootSignature *root = nullptr, *display_root = nullptr;
    ID3D12PipelineState *prepare_state = nullptr, *display_state = nullptr;
    std::unordered_map<uint32_t, ID3D12PipelineState *> blits, warps; // by target format
    Texture sharpened, unit; // unit: exposure 1, for Super Resolution
    ID3D12DescriptorHeap *views = nullptr, *targets = nullptr;
    ID3DBlob *vertex = nullptr, *prepare_pixel = nullptr, *blit_pixel = nullptr, *warp_pixel = nullptr;
    NVSDK_NGX_Parameter *parameters = nullptr;
    NVSDK_NGX_Handle *feature = nullptr;
    Texture color, motion, depth, output, exposure;
    ID3D12PipelineState *exposure_state = nullptr;
    ID3D12RootSignature *exposure_root = nullptr; // the game's, the state was built for
    ID3D12DescriptorHeap *exposure_target = nullptr;
    ID3D12Resource *readback = nullptr;
    ID3DBlob *exposure_vertex = nullptr, *exposure_pixel = nullptr;
    uint64_t exposure_copied = 0, exposure_logged = 0;
    bool exposed = false, feature_exposed = false;
    UINT width = 0, height = 0, out_width = 0, out_height = 0, view_size = 0, target_size = 0, set = 0;
    bool unit_ready = false;
    unsigned model = 0;
    bool initialized = false, failed = false;
    uint32_t last_error = 0;
    uint64_t last_eval = ~0ull;

    struct Retired { IUnknown *object; NVSDK_NGX_Handle *feature; uint64_t frame; };
    std::vector<Retired> retired;

    bool compile(const char *source, const char *entry, const char *profile, ID3DBlob **code) {
        ID3DBlob *errors = nullptr;
        const HRESULT result = D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, entry, profile,
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code, &errors);
        if (FAILED(result)) log("Shader compile failed: %s", errors ? static_cast<char *>(errors->GetBufferPointer()) : profile);
        release(errors); return SUCCEEDED(result);
    }
    bool pipeline(ID3DBlob *pixel, const DXGI_FORMAT *formats, UINT count, ID3D12PipelineState **state) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root;
        desc.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
        desc.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
        for (auto &target : desc.BlendState.RenderTarget) target.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.SampleMask = ~0u;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = count;
        for (UINT i = 0; i < count; ++i) desc.RTVFormats[i] = formats[i];
        desc.SampleDesc.Count = 1;
        return SUCCEEDED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(state)));
    }
    bool objects() {
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kSetSize, 0, 0, 0};
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, 8};
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {1, &range};
        D3D12_STATIC_SAMPLER_DESC linear{};
        linear.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        linear.AddressU = linear.AddressV = linear.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        linear.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        linear.MaxLOD = D3D12_FLOAT32_MAX;
        const D3D12_ROOT_SIGNATURE_DESC signature{2, params, 1, &linear, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ID3DBlob *code = nullptr, *errors = nullptr;
        HRESULT result = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &code, &errors);
        if (SUCCEEDED(result)) result = device->CreateRootSignature(0, code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&root));
        release(code); release(errors);
        if (FAILED(result) || !compile(dlss::kBlitVertex, "vs", "vs_5_0", &vertex) ||
            !compile(kPrepare12, "ps", "ps_5_0", &prepare_pixel) || !compile(dlss::kBlitLimited, "ps", "ps_5_0", &blit_pixel) ||
            !compile(dlss::kBlitDistorted, "ps", "ps_5_0", &warp_pixel) ||
            !display_objects())
            return false;
        const DXGI_FORMAT formats[]{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32_FLOAT};
        D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSets * kSetSize, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        if (!pipeline(prepare_pixel, formats, 3, &prepare_state) || FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&views))))
            return false;
        view_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        target_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        return true;
    }
    // The DirectX 11 sharpen and glow shader, run as it is.
    bool display_objects() {
        const D3D12_DESCRIPTOR_RANGE ranges[2]{{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0},
            {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 2}};
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, 4};
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {2, ranges};
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        const D3D12_ROOT_SIGNATURE_DESC signature{2, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ID3DBlob *code = nullptr, *errors = nullptr, *shader = nullptr;
        HRESULT result = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &code, &errors);
        if (SUCCEEDED(result)) result = device->CreateRootSignature(0, code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&display_root));
        release(code); release(errors);
        if (FAILED(result) || !compile(dlss::kSharpen, "main", "cs_5_0", &shader)) return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = display_root;
        desc.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
        result = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&display_state));
        release(shader);
        return SUCCEEDED(result);
    }
    bool initialize(ID3D12Device *owner) {
        if (initialized) return !failed;
        if (failed || device) return false;
        device = owner; device->AddRef();
        if (!objects()) { failed = true; log("D3D12 objects could not be created"); return false; }
        const wchar_t *paths[]{g_host.dir};
        NVSDK_NGX_FeatureCommonInfo info{}; info.PathListInfo.Path = paths; info.PathListInfo.Length = 1;
        const auto init = NVSDK_NGX_D3D12_Init_with_ProjectID("6f0d4c1a-3b52-4f0e-9a77-2c1f8d5e9b34",
            NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", g_host.dir, device, &info);
        initialized = NVSDK_NGX_SUCCEED(init);
        const auto capability = initialized ? NVSDK_NGX_D3D12_GetCapabilityParameters(&parameters) : init;
        int available = 0;
        if (parameters) parameters->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
        log("D3D12 NGX init=0x%08x capability=0x%08x DLSS available=%d", init, capability, available);
        failed = !initialized || NVSDK_NGX_FAILED(capability) || !available;
        last_error = failed ? capability : 0;
        return !failed;
    }
    // The GPU may still be using what is replaced, so it is freed some frames later.
    void retire(IUnknown *object) { if (object) retired.push_back({object, nullptr, g_host.settings->frame.load()}); }
    void retire_size() {
        if (feature) retired.push_back({nullptr, feature, g_host.settings->frame.load()});
        feature = nullptr; last_eval = ~0ull;
        for (Texture *texture : {&color, &motion, &depth, &output, &sharpened}) { retire(texture->resource); texture->resource = nullptr; }
        retire(targets); targets = nullptr;
        width = height = out_width = out_height = 0;
    }
    void collect(bool everything) {
        const uint64_t now = g_host.settings->frame.load();
        for (size_t i = 0; i < retired.size();) {
            if (!everything && now < retired[i].frame + kRetireFrames) { ++i; continue; }
            if (retired[i].feature) NVSDK_NGX_D3D12_ReleaseFeature(retired[i].feature);
            if (retired[i].object) retired[i].object->Release();
            retired.erase(retired.begin() + i);
        }
    }
    // Draws the game's exposure into a 1x1 texture. Call before anything changes the root signature.
    bool prepare_exposure(ID3D12GraphicsCommandList *list, ID3D12RootSignature *game, uint64_t frame) {
        exposed = false;
        if (!exposure.resource) {
            D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
            D3D12_HEAP_PROPERTIES memory{}; memory.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC buffer{};
            buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; buffer.Width = 256;
            buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1; buffer.SampleDesc.Count = 1;
            buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (!compile(kExposure12, "vs", "vs_5_1", &exposure_vertex) || !compile(kExposure12, "ps", "ps_5_1", &exposure_pixel) ||
                !exposure.create(device, 1, 1, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET) ||
                FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&exposure_target))) ||
                FAILED(device->CreateCommittedResource(&memory, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))))
                return false;
            device->CreateRenderTargetView(exposure.resource, nullptr, exposure_target->GetCPUDescriptorHandleForHeapStart());
        }
        if (game != exposure_root) {
            retire(exposure_state); exposure_state = nullptr; exposure_root = game;
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
            desc.pRootSignature = game;
            desc.VS = {exposure_vertex->GetBufferPointer(), exposure_vertex->GetBufferSize()};
            desc.PS = {exposure_pixel->GetBufferPointer(), exposure_pixel->GetBufferSize()};
            desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            desc.SampleMask = ~0u;
            desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            desc.NumRenderTargets = 1; desc.RTVFormats[0] = DXGI_FORMAT_R32_FLOAT;
            desc.SampleDesc.Count = 1;
            const HRESULT result = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&exposure_state));
            log("Game exposure pass: 0x%08x", static_cast<unsigned>(result));
        }
        if (!exposure_state) return false;
        // The value copied a while ago, for the log.
        if (exposure_copied && frame > exposure_copied + kRetireFrames) {
            float *value = nullptr; const D3D12_RANGE read{0, 4}, none{0, 0};
            if (SUCCEEDED(readback->Map(0, &read, reinterpret_cast<void **>(&value)))) {
                log("Game exposure %g", *value); readback->Unmap(0, &none);
            }
            exposure_copied = 0; exposure_logged = frame;
        }
        const D3D12_CPU_DESCRIPTOR_HANDLE target = exposure_target->GetCPUDescriptorHandleForHeapStart();
        const D3D12_VIEWPORT viewport{0, 0, 1, 1, 0, 1};
        const D3D12_RECT scissor{0, 0, 1, 1};
        list->OMSetRenderTargets(1, &target, FALSE, nullptr);
        list->SetPipelineState(exposure_state);
        list->RSSetViewports(1, &viewport); list->RSSetScissorRects(1, &scissor);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(3, 1, 0, 0);
        transition(list, &exposure.resource, 1, D3D12_RESOURCE_STATE_RENDER_TARGET, kExposureRead);
        if (!exposure_copied && (!exposure_logged || frame > exposure_logged + 600)) {
            D3D12_TEXTURE_COPY_LOCATION from{}, to{};
            from.pResource = exposure.resource; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            to.pResource = readback; to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            to.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, 1, 1, 1, 256};
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            exposure_copied = frame;
        }
        return exposed = true;
    }
    // Creating the feature records into the list. Same input and output size is DLAA.
    bool ensure(ID3D12GraphicsCommandList *list, UINT w, UINT h, UINT ow, UINT oh, unsigned requested_model) {
        if (failed) return false;
        if (feature && width == w && height == h && out_width == ow && out_height == oh && model == requested_model && feature_exposed == exposed)
            return true;
        retire_size();
        width = w; height = h; out_width = ow; out_height = oh; model = requested_model; feature_exposed = exposed;
        const D3D12_RESOURCE_FLAGS render = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, storage = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        if (!color.create(device, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, render, D3D12_RESOURCE_STATE_RENDER_TARGET) ||
            !motion.create(device, w, h, DXGI_FORMAT_R16G16_FLOAT, render, D3D12_RESOURCE_STATE_RENDER_TARGET) ||
            !depth.create(device, w, h, DXGI_FORMAT_R32_FLOAT, render, D3D12_RESOURCE_STATE_RENDER_TARGET) ||
            !output.create(device, ow, oh, DXGI_FORMAT_R16G16B16A16_FLOAT, storage, D3D12_RESOURCE_STATE_UNORDERED_ACCESS) ||
            !sharpened.create(device, ow, oh, DXGI_FORMAT_R16G16B16A16_FLOAT, storage, D3D12_RESOURCE_STATE_UNORDERED_ACCESS) ||
            FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&targets)))) { failed = true; log("D3D12 textures could not be created"); return false; }
        D3D12_CPU_DESCRIPTOR_HANDLE handle = targets->GetCPUDescriptorHandleForHeapStart();
        for (Texture *texture : {&color, &motion, &depth}) {
            device->CreateRenderTargetView(texture->resource, nullptr, handle); handle.ptr += target_size;
        }
        const float ratio = static_cast<float>(ow) / w;
        NVSDK_NGX_DLSS_Create_Params params{};
        params.Feature.InWidth = w; params.Feature.InHeight = h;
        params.Feature.InTargetWidth = ow; params.Feature.InTargetHeight = oh;
        params.Feature.InPerfQualityValue = w == ow && h == oh ? NVSDK_NGX_PerfQuality_Value_DLAA :
            ratio < 1.6f ? NVSDK_NGX_PerfQuality_Value_MaxQuality : ratio < 1.85f ? NVSDK_NGX_PerfQuality_Value_Balanced :
            ratio < 2.5f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
        params.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | (exposed ? 0 : NVSDK_NGX_DLSS_Feature_Flags_AutoExposure) |
            NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
        for (const char *hint : {NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
                 NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
                 NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance})
            parameters->Set(hint, model);
        const auto result = NGX_D3D12_CREATE_DLSS_EXT(list, 1, 1, &feature, parameters, &params);
        log("D3D12 DLSS create %ux%u -> %ux%u model=%u result=0x%08x", w, h, ow, oh, model, result);
        failed = NVSDK_NGX_FAILED(result); last_error = failed ? result : 0;
        return !failed;
    }
    ID3D12PipelineState *blit_state(std::unordered_map<uint32_t, ID3D12PipelineState *> &cache, ID3DBlob *pixel, DXGI_FORMAT format) {
        ID3D12PipelineState *&state = cache[format];
        if (!state && !pipeline(pixel, &format, 1, &state)) log("No blit pipeline for format %u", format);
        return state;
    }
    // Points the next descriptor set at the given textures and binds it.
    void bind_views(ID3D12GraphicsCommandList *list, ID3D12Resource *const *resources, const DXGI_FORMAT *formats, UINT count) {
        const UINT first = (set++ % kSets) * kSetSize;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = views->GetCPUDescriptorHandleForHeapStart();
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = views->GetGPUDescriptorHandleForHeapStart();
        cpu.ptr += size_t(first) * view_size; gpu.ptr += uint64_t(first) * view_size;
        for (UINT i = 0; i < kSetSize; ++i) {
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = i < count ? typed(formats[i]) : DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2D.MipLevels = 1;
            D3D12_CPU_DESCRIPTOR_HANDLE target{cpu.ptr + size_t(i) * view_size};
            device->CreateShaderResourceView(i < count ? resources[i] : nullptr, &desc, target);
        }
        list->SetDescriptorHeaps(1, &views);
        list->SetGraphicsRootSignature(root);
        list->SetGraphicsRootDescriptorTable(1, gpu);
    }
    void fullscreen(ID3D12GraphicsCommandList *list, ID3D12PipelineState *state, UINT w, UINT h) {
        const D3D12_VIEWPORT viewport{0, 0, float(w), float(h), 0, 1};
        const D3D12_RECT scissor{0, 0, LONG(w), LONG(h)};
        list->SetPipelineState(state);
        list->RSSetViewports(1, &viewport); list->RSSetScissorRects(1, &scissor);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(3, 1, 0, 0);
    }
    // Exposure 1, for colour the game has already exposed. Binds nothing the callers rely on.
    bool prepare_unit(ID3D12GraphicsCommandList *list) {
        if (unit_ready) return true;
        if (!unit.resource && !unit.create(device, 1, 1, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET))
            return false;
        D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        ID3D12DescriptorHeap *view = nullptr;
        if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&view)))) return false;
        device->CreateRenderTargetView(unit.resource, nullptr, view->GetCPUDescriptorHandleForHeapStart());
        const float one[4]{1, 1, 1, 1};
        list->ClearRenderTargetView(view->GetCPUDescriptorHandleForHeapStart(), one, 0, nullptr);
        transition(list, &unit.resource, 1, D3D12_RESOURCE_STATE_RENDER_TARGET, kExposureRead);
        view->Release(); // the clear has already read the descriptor
        return unit_ready = true;
    }
    // One full-screen copy of source into target. exposure may be null; distortion warps.
    void blit(ID3D12GraphicsCommandList *list, ID3D12Resource *source, DXGI_FORMAT source_format, ID3D12Resource *exposure_texture,
        D3D12_CPU_DESCRIPTOR_HANDLE target, DXGI_FORMAT target_format, UINT w, UINT h,
        float limit = 0, float shoulder = 0, bool resolved = false, const float *distortion = nullptr) {
        ID3D12PipelineState *state = distortion ? blit_state(warps, warp_pixel, target_format) : blit_state(blits, blit_pixel, target_format);
        if (!state) return;
        ID3D12Resource *const sources[]{source, exposure_texture};
        const DXGI_FORMAT formats[]{source_format, DXGI_FORMAT_R32_FLOAT};
        bind_views(list, sources, formats, exposure_texture ? 2 : 1);
        float values[4]{limit, exposure_texture ? shoulder : 0.0f, 0, 0};
        const UINT flag = resolved ? 1u : 0u;
        memcpy(&values[2], &flag, 4);
        if (distortion) values[0] = distortion[0], values[1] = distortion[1], values[2] = distortion[2], values[3] = 0;
        list->SetGraphicsRoot32BitConstants(0, 4, values, 0);
        list->OMSetRenderTargets(1, &target, FALSE, nullptr);
        fullscreen(list, state, w, h);
    }
    // game: colour, velocity, depth, all readable by a pixel shader. Fills color, motion, depth.
    void prepare(ID3D12GraphicsCommandList *list, ID3D12Resource *const game[3], const DXGI_FORMAT formats[3],
        const float projection_jitter[2], float limit) {
        bind_views(list, game, formats, 3);
        const float values[]{projection_jitter[0], projection_jitter[1], float(width), float(height), limit};
        list->SetGraphicsRoot32BitConstants(0, 5, values, 0);
        const D3D12_CPU_DESCRIPTOR_HANDLE first = targets->GetCPUDescriptorHandleForHeapStart();
        list->OMSetRenderTargets(3, &first, TRUE, nullptr);
        fullscreen(list, prepare_state, width, height);
    }
    // Replaces the prepared colour with another render-size picture (Super Resolution).
    void take_color(ID3D12GraphicsCommandList *list, ID3D12Resource *source, DXGI_FORMAT format) {
        blit(list, source, format, nullptr, targets->GetCPUDescriptorHandleForHeapStart(), DXGI_FORMAT_R16G16B16A16_FLOAT, width, height);
    }
    bool evaluate(ID3D12GraphicsCommandList *list, const float jitter[2], uint64_t frame, ID3D12Resource *exposure_texture) {
        ID3D12Resource *const inputs[]{color.resource, motion.resource, depth.resource};
        transition(list, inputs, 3, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        NVSDK_NGX_D3D12_DLSS_Eval_Params params{};
        params.Feature.pInColor = color.resource; params.Feature.pInOutput = output.resource;
        params.pInDepth = depth.resource; params.pInMotionVectors = motion.resource;
        params.InRenderSubrectDimensions.Width = width; params.InRenderSubrectDimensions.Height = height;
        params.InMVScaleX = params.InMVScaleY = 1;
        params.InJitterOffsetX = jitter[0]; params.InJitterOffsetY = jitter[1];
        params.InReset = last_eval == ~0ull || last_eval + 1 != frame;
        params.InPreExposure = params.InExposureScale = 1;
        params.pInExposureTexture = exposure_texture;
        const auto result = NGX_D3D12_EVALUATE_DLSS_EXT(list, feature, parameters, &params);
        transition(list, inputs, 3, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (NVSDK_NGX_FAILED(result)) { failed = true; last_error = result; log("D3D12 DLSS eval failed=0x%08x", result); return false; }
        if (last_eval == ~0ull) log("First D3D12 DLSS eval success, jitter=(%g,%g)", jitter[0], jitter[1]);
        last_eval = frame;
        return true;
    }
    // The DLSS output: sharpen and glow, then into the game's target.
    void show(ID3D12GraphicsCommandList *list, ID3D12Resource *exposure_texture, D3D12_CPU_DESCRIPTOR_HANDLE target,
        DXGI_FORMAT target_format, float sharpness, float glow, float shoulder, const float *distortion) {
        const bool filtered = sharpness > 0 || (glow > 0 && exposure_texture);
        Texture &shown = filtered ? sharpened : output;
        if (filtered) {
            transition(list, &output.resource, 1, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            display(list, exposure_texture, sharpness, glow);
            transition(list, &output.resource, 1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        transition(list, &shown.resource, 1, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        blit(list, shown.resource, DXGI_FORMAT_R16G16B16A16_FLOAT, exposure_texture, target, target_format,
            out_width, out_height, 0, shoulder, true, distortion);
        transition(list, &shown.resource, 1, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    // output (and exposure) into sharpened. Both textures are already readable.
    void display(ID3D12GraphicsCommandList *list, ID3D12Resource *exposure_texture, float sharpness, float glow) {
        const UINT first = (set++ % kSets) * kSetSize;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = views->GetCPUDescriptorHandleForHeapStart();
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = views->GetGPUDescriptorHandleForHeapStart();
        cpu.ptr += size_t(first) * view_size; gpu.ptr += uint64_t(first) * view_size;
        D3D12_SHADER_RESOURCE_VIEW_DESC source{};
        source.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        source.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        source.Texture2D.MipLevels = 1;
        source.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        device->CreateShaderResourceView(output.resource, &source, cpu);
        cpu.ptr += view_size; source.Format = DXGI_FORMAT_R32_FLOAT;
        device->CreateShaderResourceView(exposure_texture, &source, cpu);
        cpu.ptr += view_size;
        D3D12_UNORDERED_ACCESS_VIEW_DESC target{};
        target.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; target.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(sharpened.resource, nullptr, &target, cpu);
        list->SetDescriptorHeaps(1, &views);
        list->SetComputeRootSignature(display_root);
        // Super Resolution is already tone mapped: more headroom for the spill.
        const float values[]{sharpness, exposure_texture ? glow : 0.0f, width < out_width ? 1.75f : 1.0f, 0};
        list->SetComputeRoot32BitConstants(0, 4, values, 0);
        list->SetComputeRootDescriptorTable(1, gpu);
        list->SetPipelineState(display_state);
        list->Dispatch((out_width + 7) / 8, (out_height + 7) / 8, 1);
    }
    // The GPU must be idle.
    void stop() {
        retire_size();
        collect(true);
        if (parameters) NVSDK_NGX_D3D12_DestroyParameters(parameters);
        parameters = nullptr;
        if (initialized && device) NVSDK_NGX_D3D12_Shutdown1(device);
        release(root); release(prepare_state); release(views);
        for (auto *cache : {&blits, &warps}) { for (auto &entry : *cache) release(entry.second); cache->clear(); }
        release(warp_pixel); release(unit.resource); unit_ready = false;
        release(display_root); release(display_state);
        release(exposure.resource); release(exposure_state); release(exposure_target); release(readback);
        release(exposure_vertex); release(exposure_pixel);
        exposure_root = nullptr; exposure_copied = exposure_logged = 0; exposed = feature_exposed = false;
        release(vertex); release(prepare_pixel); release(blit_pixel); release(device);
        initialized = failed = false; last_error = 0; set = 0;
    }
};
}
