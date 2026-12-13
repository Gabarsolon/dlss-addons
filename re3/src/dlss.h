// Included by core.cpp after its logging/COM helpers. Owns only add-on resources.
namespace dlss {

// The game's velocity is previous minus current in NDC, stored in G and B, and
// current is the jittered pixel position. DLSS wants unjittered motion in pixels.
constexpr char kPrepare[] = R"(
cbuffer Constants : register(b0) { float2 ProjectionJitter; float Limit; float PackColor; };
Texture2D<float4> Color : register(t0);
Texture2D<float4> Velocity : register(t1);
Texture2D<float> Depth : register(t2);
RWTexture2D<float4> ColorOut : register(u0);
RWTexture2D<float2> MotionOut : register(u1);
RWTexture2D<float> DepthOut : register(u2);
[numthreads(8,8,1)] void main(uint3 p : SV_DispatchThreadID) {
    uint width,height; MotionOut.GetDimensions(width,height);
    if (p.x >= width || p.y >= height) return;
    if (PackColor > 0) {
        float3 c = min(max(Color.Load(int3(p.xy,0)).rgb,0),65000);
        if (Limit > 0) c *= min(1,Limit / max(dot(c,float3(.2126,.7152,.0722)),1e-4));
        ColorOut[p.xy] = float4(c,1);
    }
    MotionOut[p.xy] = (Velocity.Load(int3(p.xy,0)).gb - ProjectionJitter) * float2(width,height) * float2(0.5,-0.5);
    DepthOut[p.xy] = Depth.Load(int3(p.xy,0));
}
)";
// Match the exposure used by the native TAA resolve, without a CPU readback.
constexpr char kExposure[] = R"(
cbuffer Constants : register(b0) { float Adjustment; uint UseAuto; float2 Padding; };
ByteAddressBuffer WhitePoint : register(t0);
RWTexture2D<float> Exposure : register(u0);
[numthreads(1,1,1)] void main(uint3 p : SV_DispatchThreadID) {
    float white = UseAuto != 0 ? asfloat(WhitePoint.Load(0)) : 1;
    float value = white * Adjustment;
    Exposure[uint2(0,0)] = isfinite(value) && value > 0 ? value : 1;
}
)";
constexpr char kSharpen[] = R"(
cbuffer Constants : register(b0) { float Strength; float Glow; float GlowRange; float Padding; };
Texture2D<float4> Source : register(t0);
Texture2D<float> Exposure : register(t1);
SamplerState Linear : register(s0);
RWTexture2D<float4> Target : register(u0);
float3 load_color(int2 p,int2 size) { return max(Source.Load(int3(clamp(p,0,size-1),0)).rgb,0); }
float3 emitter(float3 rgb,float exposure) {
    float peak = max(rgb.r,max(rgb.g,rgb.b))*exposure;
    return rgb * (smoothstep(.10,.45,peak) / max(1,peak/GlowRange));
}
// A bilinear tap for spill reaches three texels beyond the group. Cover
// the whole footprint so dark groups can skip both glow loops exactly.
groupshared uint lightFlags;
float peak_at(int2 p) {
    float3 c = Source.Load(int3(p,0)).rgb;
    return max(c.r,max(c.g,c.b));
}
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID,uint lane : SV_GroupIndex) {
    uint width,height; Target.GetDimensions(width,height);
    int2 p = id.xy,size = int2(width,height);
    float exposure = 1;
    uint lights = 0;
    if (Glow > 0) {
        exposure = Exposure.Load(int3(0,0,0));
        if (lane == 0) lightFlags = 0;
        float m = max(max(peak_at(p+int2(-3,-3)),peak_at(p+int2(3,-3))),
                      max(peak_at(p+int2(-3,3)),peak_at(p+int2(3,3))));
        GroupMemoryBarrierWithGroupSync();
        if (m*exposure >= .099 || (GlowRange > 1 && m >= .649))
            InterlockedOr(lightFlags, m >= .649 ? 3 : 1);
        GroupMemoryBarrierWithGroupSync();
        lights = lightFlags;
    }
    if (id.x >= width || id.y >= height) return;
    float4 center = Source.Load(int3(p,0));
    float3 c = max(center.rgb,0);
    float3 n = load_color(p+int2(0,-1),size),s = load_color(p+int2(0,1),size);
    float3 w = load_color(p+int2(-1,0),size),e = load_color(p+int2(1,0),size);
    const float3 weights = float3(.2126,.7152,.0722);
    float l = dot(c,weights),ln = dot(n,weights),ls = dot(s,weights),lw = dot(w,weights),le = dot(e,weights);
    float lo = min(l,min(ln,min(ls,min(lw,le))));
    float hi = max(l,max(ln,max(ls,max(lw,le))));
    float3 peak = max(c,max(n,max(s,max(w,e))));
    float hdr = max(peak.r,max(peak.g,peak.b));
    // Keep hue and protect HDR emitters. A small luminance overshoot makes the
    // control effective at texture extrema without the old RGB colour fringes.
    float detail = l - .25*(ln+ls+lw+le);
    float protection = rcp(1+hdr*hdr);
    float headroom = .25*Strength*(hi-lo)*protection;
    float sharpened = clamp(l + 4*Strength*detail*protection,max(0,lo-headroom),hi+headroom);
    float3 result = Strength > 0 && l > 1e-6 ? c*(sharpened/l) : center.rgb;
    // Restore the narrow fringe lost at reconstructed emissive edges. Gather
    // only bounded highlights at output resolution, outside the DLSS history.
    [branch] if (lights != 0) {
        float receiver = 1-smoothstep(.03,.25*GlowRange,max(c.r,max(c.g,c.b))*exposure);
        float3 fringe = emitter(n,exposure)+emitter(s,exposure)+emitter(w,exposure)+emitter(e,exposure);
        [unroll] for (int y=-1;y<=1;y+=2) [unroll] for (int x=-1;x<=1;x+=2) {
            float2 uv = (p+.5+float2(x,y)*1.25)/size;
            fringe += emitter(max(Source.SampleLevel(Linear,uv,0).rgb,0),exposure);
        }
        result += fringe * (Glow * receiver / 8);
        // In SR the game's bloom already ran at render resolution. Carry
        // just the brightest spill across the remaining output-pixel gap.
        [branch] if (GlowRange > 1 && (lights & 2)) {
            float3 spill = 0;
            [unroll] for (int axis=0;axis<2;++axis) [unroll] for (int side=-1;side<=1;side+=2) {
                float2 offset = axis ? float2(0,side) : float2(side,0);
                float3 light = max(Source.SampleLevel(Linear,(p+.5+offset*2.5)/size,0).rgb,0);
                float peak = max(light.r,max(light.g,light.b));
                spill += light * (smoothstep(.65,1.5,peak) / max(1,peak));
            }
            result += .045 * spill * (1-smoothstep(.05,.70,max(c.r,max(c.g,c.b))));
        }
    }
    Target[p] = float4(result,center.a);
}
)";
// Pixels the transparent pass changed: the frame before the first particle draw against the TAA input.
// DLSS reads it as "count the history for less here", which keeps sparks and embers from being averaged away.
constexpr char kParticleMask[] = R"(
Texture2D<float4> Before : register(t0);
Texture2D<float4> After : register(t1);
RWTexture2D<float> Mask : register(u0);
[numthreads(8,8,1)] void main(uint3 p : SV_DispatchThreadID) {
    uint width,height; Mask.GetDimensions(width,height);
    if (p.x >= width || p.y >= height) return;
    float3 a = max(Before.Load(int3(p.xy,0)).rgb,0), b = max(After.Load(int3(p.xy,0)).rgb,0);
    float la = dot(a,float3(.2126,.7152,.0722)), lb = dot(b,float3(.2126,.7152,.0722));
    float d = abs(lb - la) / (max(la,lb) + .05);
    Mask[p.xy] = saturate((d - .1) * 5);
}
)";
constexpr char kBlitVertex[] = R"(
float4 vs(uint id : SV_VertexID) : SV_Position {
    return float4(id == 2 ? 3 : -1,id == 1 ? 3 : -1,0,1);
}
)";
constexpr char kBlitPixel[] = R"(
Texture2D<float4> Source : register(t0);
float4 ps(float4 p : SV_Position) : SV_Target { return Source.Load(int3(p.xy,0)); }
)";

// Copy with a ceiling on luminance, hue kept: one-pixel glints that the jitter makes pop in and out
// otherwise drive the game's bloom, which then flickers.
constexpr char kBlitLimited[] = R"(
cbuffer Constants : register(b0) { float Limit; float Shoulder; uint Resolved; float Padding; };
Texture2D<float4> Source : register(t0);
Texture2D<float> Exposure : register(t1);
// Estimate the brightness supported by adjacent samples of a light. Use
// the result only as a ceiling, never as the output colour.
float supported_peak(int2 p,float exposure) {
    float3 sum = 0;
    [unroll] for (int y=-1;y<=1;++y) [unroll] for (int x=-1;x<=1;++x) {
        float3 rgb = max(Source.Load(int3(p+int2(x,y),0)).rgb,0) * exposure;
        float peak = max(rgb.r,max(rgb.g,rgb.b));
        // A thin stroke covers fewer raw SR samples. Weight the centre
        // more, but discount extreme glints before they can feed bloom.
        float weight = (!Resolved && x==0 && y==0 ? 3 : 1) * min(1,8/max(peak,1e-4));
        sum += rgb * (weight / (1 + peak));
    }
    float mean = max(sum.r,max(sum.g,sum.b)) / (Resolved ? 9 : 11);
    return smoothstep(.38,.66,mean) * 1.8 * mean / max(1-mean,.001);
}
float4 ps(float4 p : SV_Position) : SV_Target {
    float4 c = Source.Load(int3(p.xy,0));
    float luma = dot(c.rgb,float3(.2126,.7152,.0722));
    float gain = Limit > 0 ? min(1,Limit / max(luma,1e-4)) : 1;
    // Preserve the jittered sample and its surroundings. Roll off only the
    // upper end of exposed HDR before a subpixel spike can drive bloom.
    if (Shoulder > 0) {
        // A saturated red or blue emitter can have a large peak at low luma.
        // Use the peak to calculate a single scale for all three channels.
        float exposure = Exposure.Load(int3(0,0,0));
        float exposed = max(c.r,max(c.g,c.b)) * exposure / Shoulder;
        float excess = max(exposed - .5,0);
        float mapped = .5 + excess / (1 + excess / 1.5);
        [branch] if (excess > 0)
            mapped = max(mapped,supported_peak(int2(p.xy),exposure) / Shoulder);
        gain = min(gain,mapped / max(exposed,1e-4));
    }
    return float4(c.rgb * gain,c.a);
}
)";

// The game's lens distortion, applied after DLSS instead of before it.
constexpr char kBlitDistorted[] = R"(
cbuffer Constants : register(b0) { float Coefficient; float Refraction; float Aberration; float Direct; };
Texture2D<float4> Source : register(t0);
SamplerState Linear : register(s0);
float2 warp(float2 centred,float radius) {
    return centred * (Coefficient * radius + 1) * rcp(max(1,Coefficient * 0.5 + 1)) + 0.5;
}
float4 ps(float4 p : SV_Position) : SV_Target {
    if (Direct != 0) return Source.Load(int3(p.xy,0));
    uint width,height; Source.GetDimensions(width,height);
    float2 centred = p.xy / float2(width,height) - 0.5;
    float radius = dot(centred,centred);
    if (Aberration == 0) return float4(Source.SampleLevel(Linear,warp(centred,radius),0).rgb,1);
    return float4(Source.SampleLevel(Linear,warp(centred,radius),0).r,
        Source.SampleLevel(Linear,warp(centred,radius + Refraction),0).g,
        Source.SampleLevel(Linear,warp(centred,radius + 2 * Refraction),0).b,1);
}
// The pre-HUD upscale also writes unwarped depth. Keep the game's own
// screen transform and sampler so the two outputs can share one draw.
cbuffer Scene : register(b1) { float4 Screen : packoffset(c23); };
Texture2D<float> SceneDepth : register(t1);
SamplerState DepthSampler : register(s1);
float4 psDepth(float4 p : SV_Position, out float z : SV_Depth) : SV_Target {
    z = SceneDepth.SampleLevel(DepthSampler,p.xy * Screen.zw,0);
    return ps(p);
}
)";

struct Texture {
    ID3D11Texture2D *resource = nullptr;
    ID3D11ShaderResourceView *srv = nullptr;
    ID3D11UnorderedAccessView *uav = nullptr;
    void clear() { release(srv); release(uav); release(resource); }
    bool create(ID3D11Device *device,UINT width,UINT height,DXGI_FORMAT format) {
        clear(); D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width; desc.Height = height; desc.Format = format;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        const bool ok = SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&resource)) &&
            SUCCEEDED(device->CreateShaderResourceView(resource,nullptr,&srv)) &&
            SUCCEEDED(device->CreateUnorderedAccessView(resource,nullptr,&uav));
        if (!ok) clear();
        return ok;
    }
};
// Gives the add-on a clean state and puts every game binding back afterwards.
struct Guard {
    ID3D11DeviceContext1 *context = nullptr;
    ID3DDeviceContextState *previous = nullptr;
    Guard(ID3D11DeviceContext *ctx,ID3DDeviceContextState *clean) {
        if (ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && SUCCEEDED(ctx->QueryInterface(&context)))
            context->SwapDeviceContextState(clean,&previous);
        if (context && previous) context->ClearState();
    }
    ~Guard() {
        if (context && previous) context->SwapDeviceContextState(previous,nullptr);
        release(previous); release(context);
    }
    explicit operator bool() const { return context && previous; }
};
struct UpscaleDepth {
    ID3D11DepthStencilView *target = nullptr;
    ID3D11DepthStencilState *state = nullptr;
    ID3D11ShaderResourceView *source = nullptr;
    ID3D11SamplerState *sampler = nullptr;
    ID3D11Buffer *scene = nullptr;
    bool capture(ID3D11DeviceContext *ctx) {
        ctx->OMGetDepthStencilState(&state,nullptr);
        if (!state) return false;
        D3D11_DEPTH_STENCIL_DESC d{};
        state->GetDesc(&d);
        if (!d.DepthEnable || d.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ALL ||
            d.DepthFunc != D3D11_COMPARISON_ALWAYS || d.StencilEnable) return false;
        ctx->OMGetRenderTargets(0,nullptr,&target);
        ctx->PSGetShaderResources(0,1,&source);
        ctx->PSGetSamplers(0,1,&sampler);
        ctx->PSGetConstantBuffers(0,1,&scene);
        return target && source && sampler && scene;
    }
    ~UpscaleDepth() { release(target); release(state); release(source); release(sampler); release(scene); }
};
struct Engine {
    ID3D11Device *device = nullptr;
    ID3DDeviceContextState *clean = nullptr;
    ID3D11ComputeShader *prepare_shader = nullptr, *exposure_shader = nullptr, *sharpen_shader = nullptr, *mask_shader = nullptr;
    Texture particle_mask;
    ID3D11Buffer *constants = nullptr;
    ID3D11VertexShader *vertex = nullptr;
    ID3D11PixelShader *pixel = nullptr, *pixel_distorted = nullptr, *pixel_limited = nullptr, *pixel_depth = nullptr;
    ID3D11SamplerState *linear = nullptr;
    NVSDK_NGX_Parameter *parameters = nullptr;
    NVSDK_NGX_Handle *feature = nullptr;
    Texture color, motion, depth, output, sharpened, exposure;
    UINT width = 0,height = 0,out_width = 0,out_height = 0;
    unsigned model = 0;
    bool initialized = false,failed = false;
    bool external_exposure = false;
    uint32_t last_error = 0;
    uint64_t last_eval = ~0ull;
    unsigned evaluations = 0, resets = 0;

    bool compile(const char *source,const char *entry,const char *profile,ID3DBlob **code) {
        ID3DBlob *errors = nullptr;
        const HRESULT result = D3DCompile(source,strlen(source),nullptr,nullptr,nullptr,entry,profile,
            D3DCOMPILE_OPTIMIZATION_LEVEL3,0,code,&errors);
        if (FAILED(result)) log("Shader compile failed: %s",errors ? static_cast<char *>(errors->GetBufferPointer()) : profile);
        release(errors); return SUCCEEDED(result);
    }
    bool shaders() {
        ID3DBlob *code = nullptr;
        if (!compile(kPrepare,"main","cs_5_0",&code)) return false;
        HRESULT result = device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&prepare_shader); release(code);
        if (FAILED(result) || !compile(kExposure,"main","cs_5_0",&code)) return false;
        result = device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&exposure_shader); release(code);
        if (FAILED(result) || !compile(kSharpen,"main","cs_5_0",&code)) return false;
        result = device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&sharpen_shader); release(code);
        if (FAILED(result) || !compile(kParticleMask,"main","cs_5_0",&code)) return false;
        result = device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&mask_shader); release(code);
        if (FAILED(result) || !compile(kBlitVertex,"vs","vs_5_0",&code)) return false;
        result = device->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&vertex); release(code);
        if (FAILED(result) || !compile(kBlitPixel,"ps","ps_5_0",&code)) return false;
        result = device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&pixel); release(code);
        if (FAILED(result) || !compile(kBlitDistorted,"ps","ps_5_0",&code)) return false;
        result = device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&pixel_distorted); release(code);
        if (FAILED(result) || !compile(kBlitDistorted,"psDepth","ps_5_0",&code)) return false;
        result = device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&pixel_depth); release(code);
        if (FAILED(result) || !compile(kBlitLimited,"ps","ps_5_0",&code)) return false;
        result = device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&pixel_limited); release(code);
        D3D11_SAMPLER_DESC sampler{}; sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(result) || FAILED(device->CreateSamplerState(&sampler,&linear))) return false;
        D3D11_BUFFER_DESC cb{}; cb.ByteWidth = 16; cb.Usage = D3D11_USAGE_DEFAULT; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(result) && SUCCEEDED(device->CreateBuffer(&cb,nullptr,&constants));
    }
    bool initialize(ID3D11DeviceContext *ctx) {
        if (initialized) return !failed;
        if (failed || device) return false;
        ctx->GetDevice(&device);
        ID3D11Device1 *device1 = nullptr;
        if (FAILED(device->QueryInterface(&device1))) { failed = true; return false; }
        const D3D_FEATURE_LEVEL level = device->GetFeatureLevel();
        const HRESULT result = device1->CreateDeviceContextState(0,&level,1,D3D11_SDK_VERSION,
            __uuidof(ID3D11Device1),nullptr,&clean);
        release(device1);
        if (FAILED(result) || !shaders()) { failed = true; return false; }
        const wchar_t *paths[]{g_host.dir};
        NVSDK_NGX_FeatureCommonInfo info{}; info.PathListInfo.Path = paths; info.PathListInfo.Length = 1;
        const auto init = NVSDK_NGX_D3D11_Init_with_ProjectID("6f0d4c1a-3b52-4f0e-9a77-2c1f8d5e9b34",
            NVSDK_NGX_ENGINE_TYPE_CUSTOM,"1.0",g_host.dir,device,&info);
        log("NGX init=0x%08x, local nvngx_dlss.dll present=%d",init,
            GetFileAttributesW((std::wstring(g_host.dir) + L"\\nvngx_dlss.dll").c_str()) != INVALID_FILE_ATTRIBUTES);
        initialized = NVSDK_NGX_SUCCEED(init);
        const auto capability = initialized ? NVSDK_NGX_D3D11_GetCapabilityParameters(&parameters) : init;
        int available = 0;
        if (parameters) parameters->Get(NVSDK_NGX_Parameter_SuperSampling_Available,&available);
        log("NGX capability=0x%08x DLSS available=%d",capability,available);
        failed = !initialized || NVSDK_NGX_FAILED(capability) || !available;
        last_error = failed ? capability : 0;
        return !failed;
    }
    void release_feature() {
        if (feature) NVSDK_NGX_D3D11_ReleaseFeature(feature);
        feature = nullptr; last_eval = ~0ull;
        output.clear(); sharpened.clear(); out_width = out_height = 0;
    }
    // Render size textures, filled at the TAA draw.
    bool inputs(UINT w,UINT h,bool pack_color = true) {
        if (failed) return false;
        if (width != w || height != h) {
            release_feature();
            color.clear();
            width = w; height = h;
            if (!motion.create(device,w,h,DXGI_FORMAT_R16G16_FLOAT) ||
                !depth.create(device,w,h,DXGI_FORMAT_R32_FLOAT)) { failed = true; return false; }
        }
        if (pack_color && !color.resource && !color.create(device,w,h,DXGI_FORMAT_R16G16B16A16_FLOAT))
            return false;
        return true;
    }
    // Equal sizes give DLAA, a larger output Super Resolution. Model 0 leaves the choice to DLSS.
    bool ensure(ID3D11DeviceContext *ctx,UINT ow,UINT oh,unsigned requested_model,bool use_external_exposure = false) {
        if (feature && out_width == ow && out_height == oh && model == requested_model && external_exposure == use_external_exposure) return true;
        if (failed) return false;
        release_feature();
        out_width = ow; out_height = oh; model = requested_model;
        external_exposure = use_external_exposure;
        if (!output.create(device,ow,oh,DXGI_FORMAT_R16G16B16A16_FLOAT)) { failed = true; return false; }
        NVSDK_NGX_DLSS_Create_Params params{};
        params.Feature.InWidth = width; params.Feature.InHeight = height;
        params.Feature.InTargetWidth = ow; params.Feature.InTargetHeight = oh;
        const float ratio = float(ow)/width;
        params.Feature.InPerfQualityValue = width == ow && height == oh ? NVSDK_NGX_PerfQuality_Value_DLAA :
            ratio < 1.6f ? NVSDK_NGX_PerfQuality_Value_MaxQuality : ratio < 1.85f ? NVSDK_NGX_PerfQuality_Value_Balanced :
            ratio < 2.5f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
        params.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
            NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
        if (!external_exposure) params.InFeatureCreateFlags |= NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
        for (const char *key : { NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
            NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
            NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance }) parameters->Set(key,model);
        const auto result = NGX_D3D11_CREATE_DLSS_EXT(ctx,&feature,parameters,&params);
        const char *exposure_name = !external_exposure ? "automatic" : width == ow && height == oh ? "game" : "unit (post-tonemap)";
        log("DLSS create %ux%u -> %ux%u model=%u exposure=%s result=0x%08x",width,height,ow,oh,model,exposure_name,result);
        failed = NVSDK_NGX_FAILED(result); last_error = failed ? result : 0;
        return !failed;
    }
    void pack(ID3D11DeviceContext *ctx,ID3D11ShaderResourceView *source,ID3D11ShaderResourceView *velocity,
        ID3D11ShaderResourceView *device_depth,const float projection_jitter[2],float limit = 0) {
        const float values[]{projection_jitter[0],projection_jitter[1],limit,source ? 1.0f : 0.0f};
        ctx->UpdateSubresource(constants,0,nullptr,values,0,0);
        ID3D11ShaderResourceView *inputs[]{source,velocity,device_depth};
        ID3D11UnorderedAccessView *outputs[]{source ? color.uav : nullptr,motion.uav,depth.uav};
        ctx->CSSetShader(prepare_shader,nullptr,0); ctx->CSSetConstantBuffers(0,1,&constants);
        ctx->CSSetShaderResources(0,3,inputs); ctx->CSSetUnorderedAccessViews(0,3,outputs,nullptr);
        ctx->Dispatch((width+7)/8,(height+7)/8,1);
        ID3D11ShaderResourceView *empty_inputs[3]{}; ID3D11UnorderedAccessView *empty_outputs[3]{};
        ctx->CSSetShaderResources(0,3,empty_inputs); ctx->CSSetUnorderedAccessViews(0,3,empty_outputs,nullptr);
    }
    bool prepare_exposure(ID3D11DeviceContext *ctx,ID3D11ShaderResourceView *white_point,float adjustment,bool use_auto) {
        if (!exposure_shader || (use_auto && !white_point)) return false;
        if (!exposure.resource && !exposure.create(device,1,1,DXGI_FORMAT_R32_FLOAT)) return false;
        const struct { float adjustment; uint32_t use_auto, padding[2]; } values{adjustment,use_auto ? 1u : 0u,{0,0}};
        ctx->UpdateSubresource(constants,0,nullptr,&values,0,0);
        ctx->CSSetShader(exposure_shader,nullptr,0); ctx->CSSetConstantBuffers(0,1,&constants);
        ctx->CSSetShaderResources(0,1,&white_point); ctx->CSSetUnorderedAccessViews(0,1,&exposure.uav,nullptr);
        ctx->Dispatch(1,1,1);
        ID3D11ShaderResourceView *empty_input = nullptr; ID3D11UnorderedAccessView *empty_output = nullptr;
        ctx->CSSetShaderResources(0,1,&empty_input); ctx->CSSetUnorderedAccessViews(0,1,&empty_output,nullptr);
        return true;
    }
    // Fills particle_mask (render size, R8) and returns it, or null.
    ID3D11Resource *build_mask(ID3D11DeviceContext *ctx,ID3D11ShaderResourceView *before,ID3D11ShaderResourceView *after) {
        if (!mask_shader || !width || !height) return nullptr;
        D3D11_TEXTURE2D_DESC desc{};
        if (particle_mask.resource) particle_mask.resource->GetDesc(&desc);
        if ((!particle_mask.resource || desc.Width != width || desc.Height != height) &&
            !particle_mask.create(device,width,height,DXGI_FORMAT_R8_UNORM)) return nullptr;
        ID3D11ShaderResourceView *inputs[]{before,after};
        ctx->CSSetShader(mask_shader,nullptr,0); ctx->CSSetShaderResources(0,2,inputs);
        ctx->CSSetUnorderedAccessViews(0,1,&particle_mask.uav,nullptr);
        ctx->Dispatch((width+7)/8,(height+7)/8,1);
        ID3D11ShaderResourceView *empty_inputs[2]{}; ID3D11UnorderedAccessView *empty_output = nullptr;
        ctx->CSSetShaderResources(0,2,empty_inputs); ctx->CSSetUnorderedAccessViews(0,1,&empty_output,nullptr);
        return particle_mask.resource;
    }
    bool evaluate(ID3D11DeviceContext *ctx,ID3D11Resource *source,const float jitter[2],uint64_t frame,ID3D11Resource *bias_mask = nullptr) {
        NVSDK_NGX_D3D11_DLSS_Eval_Params params{};
        params.Feature.pInColor = source; params.Feature.pInOutput = output.resource;
        params.pInDepth = depth.resource; params.pInMotionVectors = motion.resource;
        params.pInExposureTexture = external_exposure ? exposure.resource : nullptr;
        params.pInBiasCurrentColorMask = bias_mask; // where the history should count for less (particles)
        params.InRenderSubrectDimensions.Width = width; params.InRenderSubrectDimensions.Height = height;
        params.InMVScaleX = params.InMVScaleY = 1;
        params.InJitterOffsetX = jitter[0]; params.InJitterOffsetY = jitter[1];
        params.InReset = last_eval == ~0ull || last_eval + 1 != frame;
        params.InPreExposure = params.InExposureScale = 1;
        ++evaluations; if (params.InReset) ++resets;
        const auto result = NGX_D3D11_EVALUATE_DLSS_EXT(ctx,feature,parameters,&params);
        if (NVSDK_NGX_FAILED(result)) { failed = true; last_error = result; log("DLSS eval failed=0x%08x",result); return false; }
        if (last_eval == ~0ull) log("First DLSS eval success, jitter=(%g,%g)",jitter[0],jitter[1]);
        last_eval = frame; return true;
    }
    // The DLAA output, sharpened if asked. DLSS keeps its own unsharpened history.
    ID3D11ShaderResourceView *display(ID3D11DeviceContext *ctx,float strength,float glow = 0) {
        if (strength <= 0 && glow <= 0) return output.srv;
        if (!sharpened.resource && !sharpened.create(device,out_width,out_height,DXGI_FORMAT_R16G16B16A16_FLOAT)) return output.srv;
        ctx->ClearState();
        // SR is already tone mapped. Leave headroom for spill onto lit surfaces.
        const float values[]{strength,glow,width < out_width ? 1.75f : 1.0f,0};
        ctx->UpdateSubresource(constants,0,nullptr,values,0,0);
        ctx->CSSetShader(sharpen_shader,nullptr,0); ctx->CSSetConstantBuffers(0,1,&constants);
        if (glow > 0) {
            ctx->CSSetShaderResources(1,1,&exposure.srv);
            ctx->CSSetSamplers(0,1,&linear);
        }
        ctx->CSSetShaderResources(0,1,&output.srv); ctx->CSSetUnorderedAccessViews(0,1,&sharpened.uav,nullptr);
        ctx->Dispatch((out_width+7)/8,(out_height+7)/8,1);
        ctx->ClearState();
        return sharpened.srv;
    }
    // A draw, not a copy, so a target RenoDX has widened still works.
    void blit(ID3D11DeviceContext *ctx,ID3D11ShaderResourceView *source,ID3D11RenderTargetView *target,UINT w,UINT h,
        const float *distortion = nullptr,float limit = 0,float shoulder = 0,bool resolved = false,
        const UpscaleDepth *upscale = nullptr) {
        // NGX is free to change bindings. Guard restores every game binding afterward.
        ctx->ClearState();
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const bool limited = limit > 0 || shoulder > 0;
        ctx->VSSetShader(vertex,nullptr,0);
        ctx->PSSetShader(upscale ? pixel_depth : distortion ? pixel_distorted : limited ? pixel_limited : pixel,nullptr,0);
        if (upscale) {
            ctx->OMSetDepthStencilState(upscale->state,0);
            ctx->PSSetConstantBuffers(1,1,&upscale->scene);
            ctx->PSSetSamplers(1,1,&upscale->sampler);
            ctx->PSSetShaderResources(1,1,&upscale->source);
        }
        if (distortion || upscale) {
            const float direct[]{0,0,0,1};
            ctx->UpdateSubresource(constants,0,nullptr,distortion ? distortion : direct,0,0);
            ctx->PSSetConstantBuffers(0,1,&constants); ctx->PSSetSamplers(0,1,&linear);
        } else if (limited) {
            const struct { float limit,shoulder; uint32_t resolved,padding; } values{limit,shoulder,resolved?1u:0u,0};
            ctx->UpdateSubresource(constants,0,nullptr,&values,0,0);
            ctx->PSSetConstantBuffers(0,1,&constants);
            if (shoulder > 0) ctx->PSSetShaderResources(1,1,&exposure.srv);
        }
        ctx->PSSetShaderResources(0,1,&source); ctx->OMSetRenderTargets(1,&target,upscale ? upscale->target : nullptr);
        const D3D11_VIEWPORT viewport{0,0,float(w),float(h),0,1}; ctx->RSSetViewports(1,&viewport);
        ctx->Draw(3,0);
        ID3D11ShaderResourceView *empty[2]{}; ctx->PSSetShaderResources(0,2,empty);
        ctx->OMSetRenderTargets(0,nullptr,nullptr);
    }
    void stop() {
        release(pixel_depth);
        if (feature) NVSDK_NGX_D3D11_ReleaseFeature(feature);
        feature = nullptr;
        if (parameters) NVSDK_NGX_D3D11_DestroyParameters(parameters);
        parameters = nullptr;
        if (initialized && device) NVSDK_NGX_D3D11_Shutdown1(device);
        color.clear(); motion.clear(); depth.clear(); output.clear(); sharpened.clear(); particle_mask.clear(); exposure.clear();
        release(prepare_shader); release(exposure_shader); release(sharpen_shader); release(mask_shader); release(constants); release(vertex); release(pixel); release(pixel_distorted); release(pixel_limited); release(linear); release(clean); release(device);
        external_exposure = false;
        initialized = failed = false; width = height = out_width = out_height = 0; last_error = 0; last_eval = ~0ull;
    }
};
}
