// Included by core.cpp after its log and COM helpers. Owns only add-on resources.
#include <algorithm>
namespace dlss {
// The native combined pass exports current-minus-previous motion in UV units.
// Its remaining channels contain blur/depth data and must not enter DLSS motion.
constexpr char kPrepare[] = R"(
Texture2D<float4> Color : register(t0);
Texture2D<float4> Motion : register(t1);
Texture2D<float> Depth : register(t2);
Texture2D<float2> NativeExposure : register(t3);
Texture2D<float4> Transparent : register(t4);
RWTexture2D<float4> ColorOut : register(u0);
RWTexture2D<float2> MotionOut : register(u1);
RWTexture2D<float> DepthOut : register(u2);
RWTexture2D<float> ExposureOut : register(u3);
[numthreads(8,8,1)] void main(uint3 p : SV_DispatchThreadID) {
    uint width,height; ColorOut.GetDimensions(width,height);
    if (p.x >= width || p.y >= height) return;
    float3 c = Color.Load(int3(p.xy,0)).rgb;
    float2 native_velocity=Motion.Load(int3(p.xy,0)).xy;
    native_velocity=all(isfinite(native_velocity))?native_velocity:0;
    // Both layers share the rendered sample and opaque depth testing, so
    // reconstruct their composition together.
    float4 layer = Transparent.Load(int3(p.xy,0));
    c = c * layer.a + layer.rgb;
    c = all(isfinite(c)) ? clamp(c,0,65000) : 0;
    float2 motion = -native_velocity * float2(width,height);
    ColorOut[p.xy] = float4(c,1);
    MotionOut[p.xy] = motion;
    DepthOut[p.xy] = saturate(Depth.Load(int3(p.xy,0)));
    if (all(p.xy == 0)) {
        // The native RG16F exposure pass stores log luminance in x and the
        // final linear exposure multiplier in y. Never use x as exposure.
        float value = NativeExposure.Load(int3(0,0,0)).y;
        ExposureOut[uint2(0,0)] = isfinite(value) && value > 0 ? value : 1;
    }
}
)";
constexpr char kVertex[] = R"(
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2,-2) + float2(-1,1),0,1);
}
)";
// Small numeric diagnostic, not an image export. Reports opaque HDR energy so
// successful evaluation/coverage cannot conceal a broken scene-lighting path.
// The one full-size pass after DLSS, straight into the target: give sparks back,
// sharpen, and copy. DLSS already resolved the composition; never add it again.
// Sparks have no motion vectors, so DLSS dims them. Restore what it removed only
// where the transparent layer holds a small bright feature: broad flames match
// their surroundings and are left alone.
constexpr char kComposite[] = R"(
cbuffer Constants : register(b0) { float2 Jitter; float Strength; float Sparks; };
Texture2D<float4> Resolved : register(t0);
Texture2D<float4> Current : register(t1);
Texture2D<float4> Layer : register(t2);
float luma(float3 c) { return dot(c,float3(.2126,.7152,.0722)); }
float3 tap(Texture2D<float4> source,float2 pos,int2 size) {
    float2 t=pos-.5;int2 c=int2(floor(t));float2 f=t-c;
    float3 a=source.Load(int3(clamp(c,0,size-1),0)).rgb,b=source.Load(int3(clamp(c+int2(1,0),0,size-1),0)).rgb;
    float3 d=source.Load(int3(clamp(c+int2(0,1),0,size-1),0)).rgb,e=source.Load(int3(clamp(c+int2(1,1),0,size-1),0)).rgb;
    return lerp(lerp(a,b,f.x),lerp(d,e,f.x),f.y);
}
float4 main(float4 position : SV_Position) : SV_Target {
    int2 p=int2(position.xy);
    uint width,height; Resolved.GetDimensions(width,height);
    int2 size=int2(width,height);
    float3 color=Resolved.Load(int3(p,0)).rgb;
    if(Sparks>.5) {
        uint iw,ih; Current.GetDimensions(iw,ih);
        int2 input=int2(iw,ih);
        float2 pos=position.xy/float2(size)*float2(input)+Jitter;
        float center=luma(tap(Layer,pos,input));
        // Most pixels have no transparency: skip the neighbour samples there.
        if(center>1e-4) {
            float ring=0;
            const float2 around[8]={float2(5,0),float2(-5,0),float2(0,5),float2(0,-5),float2(3.5,3.5),float2(-3.5,3.5),float2(3.5,-3.5),float2(-3.5,-3.5)};
            [unroll]for(int i=0;i<8;i++)ring+=luma(tap(Layer,pos+around[i],input));
            float spark=max(0,center-ring*(1.5/8));
            if(spark>0) {
                float3 current=tap(Current,pos,input);
                color+=max(current-color,0)*saturate(2*spark/(luma(current)+1e-4));
            }
        }
    }
    if(Strength>0) {
        float3 n=Resolved.Load(int3(clamp(p+int2(0,-1),0,size-1),0)).rgb,s=Resolved.Load(int3(clamp(p+int2(0,1),0,size-1),0)).rgb;
        float3 w=Resolved.Load(int3(clamp(p+int2(-1,0),0,size-1),0)).rgb,e=Resolved.Load(int3(clamp(p+int2(1,0),0,size-1),0)).rgb;
        float3 lo=min(color,min(n,min(s,min(w,e)))),hi=max(color,max(n,max(s,max(w,e))));
        float3 detail=color-.25*(n+s+w+e);
        // Bounded overshoot, keeping the HDR range and nonnegative colour.
        float3 headroom=.25*Strength*(hi-lo);
        color=clamp(clamp(color+2*Strength*detail,lo-headroom,hi+headroom),0,65000);
    }
    return float4(all(isfinite(color)) ? clamp(color,0,1024) : 0,1);
}
)";
struct Texture {
    ID3D11Texture2D *resource = nullptr;
    ID3D11ShaderResourceView *srv = nullptr;
    ID3D11UnorderedAccessView *uav = nullptr;
    void clear() { release(srv); release(uav); release(resource); }
    bool create(ID3D11Device *device, UINT width, UINT height, DXGI_FORMAT format) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width; desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = format; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        return SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&resource)) &&
            SUCCEEDED(device->CreateShaderResourceView(resource,nullptr,&srv)) &&
            SUCCEEDED(device->CreateUnorderedAccessView(resource,nullptr,&uav));
    }
};
struct Guard {
    ID3D11DeviceContext1 *context = nullptr;
    ID3DDeviceContextState *previous = nullptr;
    Guard(ID3D11DeviceContext *ctx, ID3DDeviceContextState *clean) {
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
struct Engine {
    ID3D11Device *device = nullptr;
    ID3DDeviceContextState *clean = nullptr;
    ID3D11ComputeShader *prepare_shader = nullptr;
    bool keep_sparks = true;
    ID3D11VertexShader *vertex = nullptr;
    ID3D11PixelShader *composite = nullptr;
    ID3D11Buffer *composite_parameters = nullptr;
    ID3D11ShaderResourceView *native_motion = nullptr;
    ID3D11Texture2D *motion_key = nullptr; // kept alive by native_motion
    NVSDK_NGX_Parameter *parameters = nullptr;
    NVSDK_NGX_Handle *feature = nullptr;
    Texture color, motion, depth, output, exposure;
    float frame_ms=16.666667f;
    unsigned model = 0,feature_model = 0;
    float sharpness = 0;
    ID3D11ShaderResourceView *native_exposure_source = nullptr;
    uint64_t native_exposure_frame = ~0ull;
    bool feature_native_exposure = false;

    void track_native_exposure(ID3D11ShaderResourceView *view, uint64_t frame) {
        if (!view) return;
        ID3D11Device *owner = nullptr; view->GetDevice(&owner);
        const bool same_device = !device || device == owner;
        release(owner);
        if (!same_device) return;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd{}; view->GetDesc(&vd);
        ID3D11Resource *resource = nullptr; ID3D11Texture2D *texture = nullptr;
        view->GetResource(&resource); resource->QueryInterface(&texture); release(resource);
        D3D11_TEXTURE2D_DESC desc{}; if (texture) texture->GetDesc(&desc); release(texture);
        if (vd.Format != DXGI_FORMAT_R16G16_FLOAT || vd.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D ||
            desc.Format != DXGI_FORMAT_R16G16_FLOAT || desc.Width != 1 || desc.Height != 1 ||
            desc.MipLevels != 1 || desc.ArraySize != 1 || desc.SampleDesc.Count != 1) return;
        if (native_exposure_source != view) {
            view->AddRef(); release(native_exposure_source); native_exposure_source = view;
        }
        native_exposure_frame = frame;
    }
    void forget_native_exposure(ID3D11Device *owner = nullptr) {
        if (owner && native_exposure_source) {
            ID3D11Device *source_owner = nullptr; native_exposure_source->GetDevice(&source_owner);
            const bool same = source_owner == owner; release(source_owner);
            if (!same) return;
        }
        release(native_exposure_source); native_exposure_frame = ~0ull;
    }
    UINT width = 0, height = 0, output_width = 0, output_height = 0;
    uint64_t last_eval = ~0ull, evaluations = 0;
    bool initialized = false, failed = false;
    uint32_t last_error = 0;

    bool compile(const char *source, const char *entry, const char *profile, ID3DBlob **code) {
        ID3DBlob *errors = nullptr;
        HRESULT result = D3DCompile(source,strlen(source),nullptr,nullptr,nullptr,entry,profile,
            D3DCOMPILE_OPTIMIZATION_LEVEL3,0,code,&errors);
        if (FAILED(result)) log("Shader failed: %s",errors ? static_cast<char *>(errors->GetBufferPointer()) : profile);
        release(errors); return SUCCEEDED(result);
    }
    bool initialize(ID3D11DeviceContext *ctx, const wchar_t *dir) {
        if (initialized) return !failed;
        if (failed || device) return false;
        ctx->GetDevice(&device);
        ID3D11Device1 *device1 = nullptr;
        if (FAILED(device->QueryInterface(&device1))) { failed = true; return false; }
        const D3D_FEATURE_LEVEL level = device->GetFeatureLevel();
        HRESULT result = device1->CreateDeviceContextState(0,&level,1,D3D11_SDK_VERSION,
            __uuidof(ID3D11Device1),nullptr,&clean);
        device1->Release();
        ID3DBlob *code = nullptr;
        if (SUCCEEDED(result) && compile(kPrepare,"main","cs_5_0",&code))
            result = device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&prepare_shader);
        release(code);
        if (SUCCEEDED(result) && compile(kVertex,"vs","vs_5_0",&code))
            result = device->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&vertex);
        release(code);
        if (SUCCEEDED(result) && compile(kComposite,"main","ps_5_0",&code))
            result = device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&composite);
        release(code);
        if (SUCCEEDED(result)) {
            D3D11_BUFFER_DESC cb{}; cb.ByteWidth = 16; cb.Usage = D3D11_USAGE_DEFAULT;
            cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            result = device->CreateBuffer(&cb,nullptr,&composite_parameters);
        }
        if (FAILED(result) || !prepare_shader || !vertex || !composite || !clean || !composite_parameters) {
            failed = true; last_error = result; return false;
        }
        const wchar_t *paths[]{dir};
        NVSDK_NGX_FeatureCommonInfo info{};
        info.PathListInfo.Path = paths; info.PathListInfo.Length = 1;
        const auto init = NVSDK_NGX_D3D11_Init_with_ProjectID("921f4c10-88a7-45f2-837b-f7b148c27189",
            NVSDK_NGX_ENGINE_TYPE_CUSTOM,"1.0",dir,device,&info);
        initialized = NVSDK_NGX_SUCCEED(init);
        const auto capability = initialized ? NVSDK_NGX_D3D11_GetCapabilityParameters(&parameters) : init;
        int available = 0;
        if (parameters) parameters->Get(NVSDK_NGX_Parameter_SuperSampling_Available,&available);
        log("NGX init=0x%08x capability=0x%08x available=%d",init,capability,available);
        failed = !initialized || NVSDK_NGX_FAILED(capability) || !available;
        last_error = failed ? capability : 0;
        return !failed;
    }
    void release_feature() {
        if (feature) {
            const auto result = NVSDK_NGX_D3D11_ReleaseFeature(feature);
            if (NVSDK_NGX_FAILED(result)) log("DLSS release failed: 0x%08x",result);
        }
        feature = nullptr;
        release(native_motion); motion_key = nullptr;
        color.clear(); motion.clear(); depth.clear(); output.clear(); exposure.clear();
        feature_native_exposure = false;
        width = height = output_width = output_height = 0; last_eval = ~0ull;
    }
    bool ensure(ID3D11DeviceContext *ctx, UINT w, UINT h, bool native_exposure = false, UINT ow = 0, UINT oh = 0) {
        if (failed) return false;
        if (!ow) ow=w; if (!oh) oh=h;
        if (feature && output_width == ow && output_height == oh && width == w && height == h && feature_native_exposure == native_exposure && feature_model == model) return true;
        release_feature();
        if (!color.create(device,w,h,DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !motion.create(device,w,h,DXGI_FORMAT_R16G16_FLOAT) ||
            !depth.create(device,w,h,DXGI_FORMAT_R32_FLOAT) ||
            !output.create(device,ow,oh,DXGI_FORMAT_R11G11B10_FLOAT) ||
            !exposure.create(device,1,1,DXGI_FORMAT_R32_FLOAT)) {
            release_feature(); failed = true; return false;
        }
        NVSDK_NGX_DLSS_Create_Params params{};
        params.Feature.InWidth = w; params.Feature.InTargetWidth = ow;
        params.Feature.InHeight = h; params.Feature.InTargetHeight = oh;
        const float ratio = float(ow)/w;
        params.Feature.InPerfQualityValue = w==ow && h==oh ? NVSDK_NGX_PerfQuality_Value_DLAA :
            ratio < 1.6f ? NVSDK_NGX_PerfQuality_Value_MaxQuality : ratio < 1.85f ? NVSDK_NGX_PerfQuality_Value_Balanced :
            ratio < 2.5f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
        params.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
            NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
            (native_exposure ? 0 : NVSDK_NGX_DLSS_Feature_Flags_AutoExposure);
        // Default remains the runtime's choice. Only an explicit user model
        // selection supplies a nonzero preset hint; returning to Default clears it.
        for (const char *key : {NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,
                NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,
                NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance})
            parameters->Set(key,model);
        feature_model = model;
        const auto result = NGX_D3D11_CREATE_DLSS_EXT(ctx,&feature,parameters,&params);
        log("DLSS create %ux%u -> %ux%u result=0x%08x exposure=%s model=%u",w,h,ow,oh,result,native_exposure ? "game" : "automatic fallback",model);
        feature_native_exposure = native_exposure;
        failed = NVSDK_NGX_FAILED(result); last_error = failed ? result : 0;
        if (!failed) { width = w; height = h; output_width=ow; output_height=oh; }
        return !failed;
    }
    bool resolve(ID3D11DeviceContext *ctx, ID3D11ShaderResourceView *source,
        ID3D11Texture2D *motion_source, ID3D11ShaderResourceView *source_depth,
        ID3D11ShaderResourceView *transparent, ID3D11RenderTargetView *target,
        uint64_t frame, const wchar_t *dir, const float jitter[2], bool reset) {
        D3D11_TEXTURE2D_DESC desc{};
        motion_source->GetDesc(&desc);
        if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || desc.MipLevels != 1 ||
            desc.ArraySize != 1 || desc.SampleDesc.Count != 1) return false;
        const auto compatible = [&desc](ID3D11View *view, DXGI_FORMAT format, bool output = false) {
            ID3D11Resource *resource = nullptr;
            view->GetResource(&resource);
            D3D11_RESOURCE_DIMENSION dimension{}; resource->GetType(&dimension);
            D3D11_TEXTURE2D_DESC input{};
            if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
                static_cast<ID3D11Texture2D *>(resource)->GetDesc(&input);
            resource->Release();
            const bool dimensions = output ? input.Width >= desc.Width && input.Height >= desc.Height &&
                input.Width <= 16384 && input.Height <= 16384 &&
                std::abs(double(input.Width)*desc.Height-double(input.Height)*desc.Width) <= (std::max)(input.Width,input.Height) :
                input.Width == desc.Width && input.Height == desc.Height;
            return dimensions && input.Format == format && input.SampleDesc.Count == 1 && input.ArraySize == 1;
        };
        if (!compatible(source,DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !compatible(transparent,DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !compatible(source_depth,DXGI_FORMAT_R32G8X24_TYPELESS) ||
            !compatible(target,DXGI_FORMAT_R11G11B10_FLOAT,true) || !initialize(ctx,dir)) return false;
        const Guard guard(ctx,clean);
        const bool history_reset=reset||last_eval==~0ull||last_eval+1!=frame;
        // Bloom/tonemapping writes native exposure later in the frame. Use
        // its latest completed value, with a one-frame age, as the DLAA guide.
        // If that checked pass is absent, retain the automatic fallback.
        const bool game_exposure = native_exposure_source && frame && native_exposure_frame == frame-1;
        ID3D11Resource *target_resource=nullptr;ID3D11Texture2D *target_texture=nullptr;
        target->GetResource(&target_resource);target_resource->QueryInterface(&target_texture);release(target_resource);
        D3D11_TEXTURE2D_DESC target_desc{};if(target_texture)target_texture->GetDesc(&target_desc);release(target_texture);
        if (!guard || !ensure(ctx,desc.Width,desc.Height,game_exposure,target_desc.Width,target_desc.Height)) return false;
        if (motion_key != motion_source) {
            release(native_motion); motion_key = nullptr;
            if (FAILED(device->CreateShaderResourceView(motion_source,nullptr,&native_motion))) return false;
            motion_key = motion_source;
        }
        ID3D11ShaderResourceView *inputs[]{source,native_motion,source_depth,game_exposure ? native_exposure_source : nullptr,transparent};
        ID3D11UnorderedAccessView *outputs[]{color.uav,motion.uav,depth.uav,exposure.uav};
        ctx->CSSetShader(prepare_shader,nullptr,0);
        ctx->CSSetShaderResources(0,5,inputs);
        ctx->CSSetUnorderedAccessViews(0,4,outputs,nullptr);
        ctx->Dispatch((width+7)/8,(height+7)/8,1);
        ctx->ClearState();
        NVSDK_NGX_D3D11_DLSS_Eval_Params params{};
        params.Feature.pInColor = color.resource; params.Feature.pInOutput = output.resource;
        params.pInDepth = depth.resource; params.pInMotionVectors = motion.resource;
        params.pInExposureTexture = game_exposure ? exposure.resource : nullptr;
        params.InFrameTimeDeltaInMsec=std::isfinite(frame_ms)?(std::clamp)(frame_ms,.1f,100.f):16.666667f;
        params.InRenderSubrectDimensions.Width = width; params.InRenderSubrectDimensions.Height = height;
        params.InMVScaleX = params.InMVScaleY = 1;
        // NGX wants the rendered projection offset, not the opposite movement
        // of the sample footprint through the scene.
        params.InJitterOffsetX = jitter[0]; params.InJitterOffsetY = jitter[1];
        params.InReset = history_reset;
        const int timed = gpu_timer::begin(ctx,gpu_timer::dlss_eval);
        const auto result = NGX_D3D11_EVALUATE_DLSS_EXT(ctx,feature,parameters,&params);
        gpu_timer::end(ctx,timed);
        if (NVSDK_NGX_FAILED(result)) {
            failed = true; last_error = result; log("DLAA evaluate failed=0x%08x",result); return false;
        }
        if (last_eval == ~0ull || reset) log("DLAA evaluate ok: HDR, native motion UV -> pixels, sampling jitter=(%g,%g), exposure=%s source_frame=%llu",jitter[0],jitter[1],game_exposure ? "game" : "automatic fallback",native_exposure_frame);
        last_eval = frame; ++evaluations;
        ctx->ClearState();
        ID3D11ShaderResourceView *display = output.srv;
        const float finish[4]{jitter[0],jitter[1],std::isfinite(sharpness)?(std::clamp)(sharpness,0.f,1.f):0.f,keep_sparks?1.f:0.f};
        ctx->UpdateSubresource(composite_parameters,0,nullptr,finish,0,0);
        ctx->OMSetRenderTargets(1,&target,nullptr);
        D3D11_VIEWPORT viewport{0,0,float(output_width),float(output_height),0,1};
        ctx->RSSetViewports(1,&viewport);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vertex,nullptr,0); ctx->PSSetShader(composite,nullptr,0);
        ctx->PSSetConstantBuffers(0,1,&composite_parameters);
        ID3D11ShaderResourceView *sources[]{display,color.srv,transparent};
        ctx->PSSetShaderResources(0,3,sources);
        { const gpu_timer::Scope final_timed(ctx,gpu_timer::final_pass); ctx->Draw(3,0); }
        ctx->ClearState();
        return true;
    }
    void stop() {
        release_feature();
        forget_native_exposure();
        if (parameters) NVSDK_NGX_D3D11_DestroyParameters(parameters);
        parameters = nullptr;
        if (initialized && device) NVSDK_NGX_D3D11_Shutdown1(device);
        release(prepare_shader); ; release(vertex); release(composite); release(clean);
        release(composite_parameters);
        
        release(device);
        initialized = failed = false; last_error = 0;
    }
};
}
