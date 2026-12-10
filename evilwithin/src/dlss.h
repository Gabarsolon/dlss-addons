// Included by core.cpp after its logging and release helpers. Owns only add-on resources.
namespace dlss {

// The game's own camera motion pass (reprojection of depth into the previous frame), without its
// blur length clamp. Camera is a copy of that pass's constant buffer: c1..c4 inverse view
// projection (camera relative), c5 camera origin, c6..c8 rows x, y, w of the previous matrix.
// Output is previous minus current position in pixels. The jitter is a viewport shift, which the
// game's matrices do not contain, so the current position is the pixel centre minus the shift.
constexpr char kMotion[] = R"(
cbuffer Camera : register(b0) { float4 C[10]; };
cbuffer Jitter : register(b1) { float2 Shift; float2 Padding; };
Texture2D<float> Depth : register(t0);
RWTexture2D<float2> MotionOut : register(u0);
RWTexture2D<float> DepthOut : register(u1);
[numthreads(8,8,1)] void main(uint3 p : SV_DispatchThreadID) {
    uint width,height; MotionOut.GetDimensions(width,height);
    if (p.x >= width || p.y >= height) return;
    float d = Depth.Load(int3(p.xy,0));
    float2 size = float2(width,height), uv = (p.xy + 0.5 - Shift) / size;
    float4 clip = float4(uv.x * 2 - 1, 1 - uv.y * 2, min(d, 0.99999), 1);
    float4 world = float4(dot(clip,C[1]), dot(clip,C[2]), dot(clip,C[3]), dot(clip,C[4]));
    world /= world.w;
    world.xyz += C[5].xyz;
    float3 previous = float3(dot(world,C[6]), dot(world,C[7]), dot(world,C[8]));
    float2 motion = 0;
    if (previous.z > 0.0001)
        motion = (previous.xy / previous.z * float2(0.5,-0.5) + 0.5 - uv) * size;
    MotionOut[p.xy] = motion;
    DepthOut[p.xy] = d;
}
)";

// Where transparent effects drew thin detail (rain, splashes, sparks), tell DLSS to count its
// history for less. Only the part of the change that differs from the pixels around it is
// marked, so a wide even veil such as fog keeps its history.
constexpr char kMask[] = R"(
cbuffer Constants : register(b0) { float Strength; float3 Padding; };
Texture2D<float4> Before : register(t0);
Texture2D<float4> After : register(t1);
RWTexture2D<float> Mask : register(u0);
float3 change(int2 p, int2 size) {
    p = clamp(p, 0, size - 1);
    return After.Load(int3(p,0)).rgb - Before.Load(int3(p,0)).rgb;
}
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
    uint width,height; Mask.GetDimensions(width,height);
    if (id.x >= width || id.y >= height) return;
    int2 p = id.xy, size = int2(width,height);
    float3 around = 0.25 * (change(p + int2(4,0),size) + change(p - int2(4,0),size) +
        change(p + int2(0,4),size) + change(p - int2(0,4),size));
    float3 thin = abs(change(p,size) - around);
    Mask[p] = Strength * saturate((max(thin.r, max(thin.g, thin.b)) - 0.008) * 30);
}
)";

// Last step on the DLSS output: sharpening, then the current frame put back where the mask says
// thin effects are. The DLSS model may give the mask little weight, so the blend does it here.
constexpr char kFinish[] = R"(
cbuffer Constants : register(b0) { float Strength; float3 Padding; };
Texture2D<float4> Source : register(t0);
Texture2D<float4> Current : register(t1);
Texture2D<float> Mask : register(t2);
RWTexture2D<unorm float4> Target : register(u0);
float3 load_color(int2 p, int2 size) { return Source.Load(int3(clamp(p,0,size-1),0)).rgb; }
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
    uint width,height; Target.GetDimensions(width,height);
    if (id.x >= width || id.y >= height) return;
    int2 p = id.xy, size = int2(width,height);
    float4 center = Source.Load(int3(p,0));
    float3 n = load_color(p+int2(0,-1),size), s = load_color(p+int2(0,1),size);
    float3 w = load_color(p+int2(-1,0),size), e = load_color(p+int2(1,0),size);
    float3 lo = min(center.rgb,min(n,min(s,min(w,e))));
    float3 hi = max(center.rgb,max(n,max(s,max(w,e))));
    float3 detail = center.rgb - 0.25*(n+s+w+e);
    // Bounded overshoot, so edges do not ring.
    float3 headroom = 0.25*Strength*(hi-lo);
    float3 result = saturate(clamp(center.rgb + 2*Strength*detail, lo-headroom, hi+headroom));
    // An unbound mask reads as zero.
    result = lerp(result, Current.Load(int3(p,0)).rgb, Mask.Load(int3(p,0)));
    Target[p] = float4(result, center.a);
}
)";

struct Texture {
    ID3D11Texture2D *resource = nullptr;
    ID3D11ShaderResourceView *srv = nullptr;
    ID3D11UnorderedAccessView *uav = nullptr;
    void clear() { release(srv); release(uav); release(resource); }
    bool create(ID3D11Device *device, UINT width, UINT height, DXGI_FORMAT format) {
        clear();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width; desc.Height = height; desc.Format = format;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        const bool ok = SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &resource)) &&
            SUCCEEDED(device->CreateShaderResourceView(resource, nullptr, &srv)) &&
            SUCCEEDED(device->CreateUnorderedAccessView(resource, nullptr, &uav));
        if (!ok) clear();
        return ok;
    }
};

// Gives the add-on a clean state and puts every game binding back afterwards.
struct Guard {
    ID3D11DeviceContext1 *context = nullptr;
    ID3DDeviceContextState *previous = nullptr;
    Guard(ID3D11DeviceContext *ctx, ID3DDeviceContextState *clean) {
        if (ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && SUCCEEDED(ctx->QueryInterface(&context)))
            context->SwapDeviceContextState(clean, &previous);
        if (context && previous) context->ClearState();
    }
    ~Guard() {
        if (context && previous) context->SwapDeviceContextState(previous, nullptr);
        release(previous); release(context);
    }
    explicit operator bool() const { return context && previous; }
};

struct Engine {
    ID3D11Device *device = nullptr;
    ID3DDeviceContextState *clean = nullptr;
    ID3D11ComputeShader *motion_shader = nullptr, *mask_shader = nullptr, *finish_shader = nullptr;
    ID3D11Buffer *camera = nullptr, *jitter_constants = nullptr, *constants = nullptr;
    NVSDK_NGX_Parameter *parameters = nullptr;
    NVSDK_NGX_Handle *feature = nullptr;
    Texture color, motion, depth, output, before, after, mask, sharpened;
    UINT width = 0, height = 0, out_width = 0, out_height = 0, camera_size = 0; // render size, output size
    ID3D11ShaderResourceView *result_view = nullptr; // what finish() last produced
    unsigned model = 0; // render preset hint; 0 leaves the choice to DLSS
    bool sr() const { return out_width != width || out_height != height; }
    bool initialized = false, failed = false;
    uint32_t last_error = 0;
    uint64_t last_eval = ~0ull;
    uint64_t feature_creations = 0, feature_releases = 0, feature_release_failures = 0, evaluations = 0, camera_creations = 0;
    const wchar_t *dir = nullptr;

    HRESULT compile(const char *source, ID3D11ComputeShader **shader) {
        ID3DBlob *code = nullptr, *errors = nullptr;
        HRESULT result = D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, "main", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
        if (SUCCEEDED(result))
            result = device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader);
        else if (errors)
            log("Shader compile failed: %s", static_cast<const char *>(errors->GetBufferPointer()));
        release(code); release(errors);
        return result;
    }

    bool initialize(ID3D11DeviceContext *ctx, const wchar_t *folder) {
        if (initialized) return !failed;
        if (failed || device) return false;
        dir = folder;
        ctx->GetDevice(&device);
        ID3D11Device1 *device1 = nullptr;
        if (FAILED(device->QueryInterface(&device1))) { failed = true; return false; }
        const D3D_FEATURE_LEVEL level = device->GetFeatureLevel();
        HRESULT result = device1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION,
            __uuidof(ID3D11Device1), nullptr, &clean);
        release(device1);
        if (SUCCEEDED(result)) result = compile(kMotion, &motion_shader);
        if (SUCCEEDED(result)) result = compile(kMask, &mask_shader);
        if (SUCCEEDED(result)) result = compile(kFinish, &finish_shader);
        D3D11_BUFFER_DESC cb{}; cb.ByteWidth = 16; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (SUCCEEDED(result)) result = device->CreateBuffer(&cb, nullptr, &jitter_constants);
        if (SUCCEEDED(result)) result = device->CreateBuffer(&cb, nullptr, &constants);
        if (FAILED(result)) { failed = true; last_error = result; return false; }

        const wchar_t *paths[]{dir};
        NVSDK_NGX_FeatureCommonInfo info{};
        info.PathListInfo.Path = paths; info.PathListInfo.Length = 1;
        const auto init = NVSDK_NGX_D3D11_Init_with_ProjectID("b7e2a4c9-51d8-4a3f-8c06-9f1d2e7a6b45",
            NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", dir, device, &info);
        initialized = NVSDK_NGX_SUCCEED(init);
        const auto capability = initialized ? NVSDK_NGX_D3D11_GetCapabilityParameters(&parameters) : init;
        int available = 0;
        if (parameters) parameters->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
        log("NGX init=0x%08x capability=0x%08x DLSS available=%d", init, capability, available);
        failed = !initialized || NVSDK_NGX_FAILED(capability) || !available;
        last_error = failed ? capability : 0;
        return !failed;
    }

    void release_feature() {
        if (feature) {
            const auto result = NVSDK_NGX_D3D11_ReleaseFeature(feature);
            ++feature_releases;
            if (NVSDK_NGX_FAILED(result)) { ++feature_release_failures; log("DLSS release failed: 0x%08x", result); }
        }
        feature = nullptr;
        color.clear(); motion.clear(); depth.clear(); output.clear();
        before.clear(); after.clear(); mask.clear(); sharpened.clear();
        width = height = out_width = out_height = 0; last_eval = ~0ull;
    }

    // DLAA when the output equals the render size, Super Resolution otherwise, on the game's 8-bit
    // display-referred image.
    bool ensure(ID3D11DeviceContext *ctx, UINT w, UINT h, UINT ow, UINT oh, unsigned requested_model) {
        if (feature && width == w && height == h && out_width == ow && out_height == oh && model == requested_model) return true;
        if (failed) return false;
        release_feature();
        if (!color.create(device, w, h, DXGI_FORMAT_R8G8B8A8_UNORM) ||
            !output.create(device, ow, oh, DXGI_FORMAT_R8G8B8A8_UNORM) ||
            !motion.create(device, w, h, DXGI_FORMAT_R16G16_FLOAT) ||
            !depth.create(device, w, h, DXGI_FORMAT_R32_FLOAT) ||
            !before.create(device, w, h, DXGI_FORMAT_R8G8B8A8_UNORM) ||
            !after.create(device, w, h, DXGI_FORMAT_R8G8B8A8_UNORM) ||
            !mask.create(device, w, h, DXGI_FORMAT_R8_UNORM) ||
            !sharpened.create(device, ow, oh, DXGI_FORMAT_R8G8B8A8_UNORM)) { failed = true; return false; }
        width = w; height = h; out_width = ow; out_height = oh; model = requested_model;
        NVSDK_NGX_DLSS_Create_Params params{};
        params.Feature.InWidth = w; params.Feature.InHeight = h;
        params.Feature.InTargetWidth = ow; params.Feature.InTargetHeight = oh;
        const float ratio = float(ow) / w;
        params.Feature.InPerfQualityValue = !sr() ? NVSDK_NGX_PerfQuality_Value_DLAA :
            ratio < 1.6f ? NVSDK_NGX_PerfQuality_Value_MaxQuality : ratio < 1.85f ? NVSDK_NGX_PerfQuality_Value_Balanced :
            ratio < 2.5f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
        params.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
        for (const char *key : { NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
            NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
            NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance }) parameters->Set(key, model);
        const auto result = NGX_D3D11_CREATE_DLSS_EXT(ctx, &feature, parameters, &params);
        if (NVSDK_NGX_SUCCEED(result)) ++feature_creations;
        log("DLSS create %ux%u -> %ux%u preset=%u result=0x%08x", w, h, ow, oh, model, result);
        failed = NVSDK_NGX_FAILED(result); last_error = failed ? result : 0;
        return !failed;
    }

    // Fills motion and depth from the bound inputs of the game's camera motion pass.
    bool prepare(ID3D11DeviceContext *ctx, ID3D11Buffer *game_camera, ID3D11ShaderResourceView *game_depth,
        const float shift[2]) {
        D3D11_BUFFER_DESC source{};
        game_camera->GetDesc(&source);
        if (source.ByteWidth < 144) return false;
        if (!camera || camera_size != source.ByteWidth) {
            release(camera);
            D3D11_BUFFER_DESC cb{}; cb.ByteWidth = source.ByteWidth; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            if (FAILED(device->CreateBuffer(&cb, nullptr, &camera))) return false;
            ++camera_creations;
            camera_size = source.ByteWidth;
        }
        ctx->CopyResource(camera, game_camera);
        const float values[]{shift[0], shift[1], 0, 0};
        ctx->UpdateSubresource(jitter_constants, 0, nullptr, values, 0, 0);
        ID3D11Buffer *buffers[]{camera, jitter_constants};
        ID3D11UnorderedAccessView *outputs[]{motion.uav, depth.uav};
        ctx->CSSetShader(motion_shader, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 2, buffers);
        ctx->CSSetShaderResources(0, 1, &game_depth);
        ctx->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
        ctx->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        ctx->ClearState();
        return true;
    }

    void pass(ID3D11DeviceContext *ctx, ID3D11ComputeShader *shader, ID3D11ShaderResourceView *first,
        ID3D11ShaderResourceView *second, ID3D11UnorderedAccessView *target, float strength,
        ID3D11ShaderResourceView *third, UINT w, UINT h) {
        const float values[]{strength, 0, 0, 0};
        ctx->UpdateSubresource(constants, 0, nullptr, values, 0, 0);
        ID3D11ShaderResourceView *inputs[]{first, second, third};
        ctx->CSSetShader(shader, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &constants);
        ctx->CSSetShaderResources(0, 3, inputs);
        ctx->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
        ctx->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
        ctx->ClearState();
    }

    // `before` was copied ahead of the first transparent effect; `scene` is the image now.
    void build_mask(ID3D11DeviceContext *ctx, ID3D11Resource *scene, float strength) {
        ctx->CopySubresourceRegion(after.resource, 0, 0, 0, 0, scene, 0, nullptr);
        pass(ctx, mask_shader, before.srv, after.srv, mask.uav, strength, nullptr, width, height);
    }

    // What the game gets back. DLSS keeps its own unsharpened, unblended history.
    ID3D11Resource *finish(ID3D11DeviceContext *ctx, float sharpness, bool blend_mask) {
        blend_mask = blend_mask && !sr(); // the mask is at render size
        if (sharpness <= 0 && !blend_mask) { result_view = output.srv; return output.resource; }
        ctx->ClearState();
        pass(ctx, finish_shader, output.srv, color.srv, sharpened.uav, sharpness, blend_mask ? mask.srv : nullptr,
            out_width, out_height);
        result_view = sharpened.srv;
        return sharpened.resource;
    }

    bool evaluate(ID3D11DeviceContext *ctx, const float jitter[2], uint64_t frame, bool use_mask) {
        NVSDK_NGX_D3D11_DLSS_Eval_Params params{};
        params.Feature.pInColor = color.resource; params.Feature.pInOutput = output.resource;
        params.pInDepth = depth.resource; params.pInMotionVectors = motion.resource;
        params.pInBiasCurrentColorMask = use_mask ? mask.resource : nullptr;
        params.InRenderSubrectDimensions.Width = width; params.InRenderSubrectDimensions.Height = height;
        params.InMVScaleX = params.InMVScaleY = 1;
        params.InJitterOffsetX = jitter[0]; params.InJitterOffsetY = jitter[1];
        params.InReset = last_eval == ~0ull || last_eval + 1 != frame;
        const auto result = NGX_D3D11_EVALUATE_DLSS_EXT(ctx, feature, parameters, &params);
        if (NVSDK_NGX_FAILED(result)) {
            failed = true; last_error = result; log("DLAA evaluate failed=0x%08x", result); return false;
        }
        if (last_eval == ~0ull) log("DLAA evaluate ok, jitter=(%g,%g)", jitter[0], jitter[1]);
        last_eval = frame;
        ++evaluations;
        return true;
    }

    void stop() {
        release_feature();
        if (parameters) NVSDK_NGX_D3D11_DestroyParameters(parameters);
        parameters = nullptr;
        if (initialized && device) NVSDK_NGX_D3D11_Shutdown1(device);
        release(motion_shader); release(mask_shader); release(finish_shader);
        release(camera); release(jitter_constants); release(constants); release(clean); release(device);
        camera_size = 0; initialized = failed = false; last_error = 0;
    }
};
}
