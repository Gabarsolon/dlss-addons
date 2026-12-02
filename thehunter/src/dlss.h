// Included by core.cpp after its logging/COM helpers. Owns only add-on resources.
namespace dlss {
constexpr char kPrepare[] = R"(
Texture2D<float4> Color : register(t0);
Texture2D<float2> Velocity : register(t1);
Texture2D<float> Depth : register(t2);
RWTexture2D<float4> ColorOut : register(u0);
RWTexture2D<float2> MotionOut : register(u1);
RWTexture2D<float> DepthOut : register(u2);
[numthreads(8,8,1)] void main(uint3 p : SV_DispatchThreadID) {
    uint width,height; ColorOut.GetDimensions(width,height);
    if (p.x >= width || p.y >= height) return;
    ColorOut[p.xy] = float4(max(Color.Load(int3(p.xy,0)).rgb,0),1);
    MotionOut[p.xy] = -Velocity.Load(int3(p.xy,0)) * float2(width,height);
    DepthOut[p.xy] = Depth.Load(int3(p.xy,0));
}
)";
constexpr char kConvert[] = R"(
Texture2D<float4> Source : register(t0);
RWTexture2D<float4> Target : register(u0);
[numthreads(8,8,1)] void main(uint3 p : SV_DispatchThreadID) {
    uint width,height; Target.GetDimensions(width,height);
    if (p.x < width && p.y < height) Target[p.xy] = float4(Source.Load(int3(p.xy,0)).rgb,1);
}
)";
constexpr char kBlitVertex[] = R"(
float4 vs(uint id : SV_VertexID) : SV_Position {
    return float4(id == 2 ? 3 : -1,id == 1 ? 3 : -1,0,1);
}
)";
constexpr char kConvertHDR[] = R"(
Texture2D<float4> Source : register(t0);
RWTexture2D<float4> Target : register(u0);
[numthreads(8,8,1)] void main(uint3 p : SV_DispatchThreadID) {
    uint width,height; Target.GetDimensions(width,height);
    if (p.x >= width || p.y >= height) return;
    float3 c = max(Source.Load(int3(p.xy,0)).rgb,0);
    c = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055,2.4);
    Target[p.xy] = float4(c,1);
}
)";
constexpr char kBlitPixel[] = R"(
Texture2D<float4> Source : register(t0);
float4 ps(float4 p : SV_Position) : SV_Target { return Source.Load(int3(p.xy,0)); }
)";
constexpr char kBlitHDR[] = R"(
Texture2D<float4> Source : register(t0);
float4 ps(float4 p : SV_Position) : SV_Target {
    float3 c = max(Source.Load(int3(p.xy,0)).rgb,0);
    c = c <= 0.0031308 ? 12.92 * c : 1.055 * pow(c,1.0 / 2.4) - 0.055;
    return float4(c,1);
}
)";
constexpr char kSharpen[] = R"(
cbuffer SharpenConstants : register(b0) { float Strength; float3 Padding; };
Texture2D<float4> Source : register(t0);
RWTexture2D<float4> Target : register(u0);
float3 load_color(int2 p,int2 size) { return Source.Load(int3(clamp(p,0,size-1),0)).rgb; }
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
    uint width,height; Target.GetDimensions(width,height);
    if (id.x >= width || id.y >= height) return;
    int2 p = id.xy,size = int2(width,height);
    float4 center = Source.Load(int3(p,0));
    float3 n = load_color(p+int2(0,-1),size),s = load_color(p+int2(0,1),size);
    float3 w = load_color(p+int2(-1,0),size),e = load_color(p+int2(1,0),size);
    float3 lo = min(center.rgb,min(n,min(s,min(w,e))));
    float3 hi = max(center.rgb,max(n,max(s,max(w,e))));
    float3 detail = center.rgb - .25*(n+s+w+e);
    // A strict neighbourhood clamp cancels sharpening at local extrema.
    // Allow bounded overshoot, retaining HDR range and nonnegative colour.
    float3 headroom = .25*Strength*(hi-lo);
    Target[p] = float4(max(0,clamp(center.rgb + 2*Strength*detail,lo-headroom,hi+headroom)),center.a);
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
struct Guard {
    ID3D11DeviceContext1 *context = nullptr;
    ID3DDeviceContextState *previous = nullptr;
    Guard(ID3D11DeviceContext *ctx,ID3DDeviceContextState *clean) {
        if (ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && SUCCEEDED(ctx->QueryInterface(&context)))
            context->SwapDeviceContextState(clean,&previous);
        if (context && previous) context->ClearState();
    }
    ~Guard() {
        if (context) context->SwapDeviceContextState(previous,nullptr);
        release(previous); release(context);
    }
    explicit operator bool() const { return context && previous; }
};
struct Engine {
    ID3D11Device *device = nullptr;
    ID3DDeviceContextState *clean = nullptr;
    ID3D11ComputeShader *prepare_shader = nullptr, *convert_shader = nullptr,*sharpen_shader = nullptr,*convert_hdr_shader = nullptr;
    ID3D11Buffer *sharpen_constants = nullptr;
    ID3D11VertexShader *vertex = nullptr;
    ID3D11PixelShader *pixel = nullptr,*pixel_hdr = nullptr;
    NVSDK_NGX_Parameter *parameters = nullptr;
    NVSDK_NGX_Handle *feature = nullptr;
    Texture color, motion, depth, output,sharpened;
    UINT width = 0,height = 0,out_width = 0,out_height = 0;
    bool initialized = false,failed = false,hdr = true,inverted = true;
    uint32_t last_error = 0;
    uint64_t last_eval = ~0ull,prepared = ~0ull;
    unsigned evaluations = 0;
    unsigned model = 0;
    uint64_t sharpen_frame = ~0ull;
    float jitter[2]{};

    bool compile(const char *source,const char *entry,const char *profile,ID3DBlob **code) {
        ID3DBlob *errors = nullptr;
        HRESULT result = D3DCompile(source,strlen(source),nullptr,nullptr,nullptr,entry,profile,
            D3DCOMPILE_OPTIMIZATION_LEVEL3,0,code,&errors);
        if (FAILED(result)) log("Shader compile failed: %s",errors ? static_cast<char *>(errors->GetBufferPointer()) : profile);
        release(errors); return SUCCEEDED(result);
    }
    bool initialize(ID3D11DeviceContext *ctx) {
        if (initialized) return true;
        if (failed || device) return false;
        ctx->GetDevice(&device);
        ID3D11Device1 *device1 = nullptr;
        if (FAILED(device->QueryInterface(&device1))) { failed = true; return false; }
        const D3D_FEATURE_LEVEL level = device->GetFeatureLevel();
        HRESULT result = device1->CreateDeviceContextState(0,&level,1,D3D11_SDK_VERSION,
            __uuidof(ID3D11Device1),nullptr,&clean);
        release(device1);
        ID3DBlob *code = nullptr;
        if (FAILED(result) || !compile(kPrepare,"main","cs_5_0",&code)) { failed = true; return false; }
        result = device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&prepare_shader); release(code);
        if (FAILED(result) || !compile(kConvert,"main","cs_5_0",&code)) { failed = true; return false; }
        result = device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&convert_shader); release(code);
        if (FAILED(result) || !compile(kConvertHDR,"main","cs_5_0",&code)) { failed = true; return false; }
        result = device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&convert_hdr_shader); release(code);
        if (FAILED(result) || !compile(kSharpen,"main","cs_5_0",&code)) { failed = true; return false; }
        result = device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&sharpen_shader); release(code);
        D3D11_BUFFER_DESC cb{}; cb.ByteWidth = 16; cb.Usage = D3D11_USAGE_DEFAULT; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(result) || FAILED(device->CreateBuffer(&cb,nullptr,&sharpen_constants))) { failed = true; return false; }
        if (FAILED(result) || !compile(kBlitVertex,"vs","vs_5_0",&code)) { failed = true; return false; }
        result = device->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&vertex); release(code);
        if (FAILED(result) || !compile(kBlitPixel,"ps","ps_5_0",&code)) { failed = true; return false; }
        result = device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&pixel); release(code);
        if (FAILED(result) || !compile(kBlitHDR,"ps","ps_5_0",&code)) { failed = true; return false; }
        result = device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&pixel_hdr); release(code);
        if (FAILED(result)) { failed = true; return false; }
        const wchar_t *paths[]{g_dir.c_str()};
        NVSDK_NGX_FeatureCommonInfo info{}; info.PathListInfo.Path = paths; info.PathListInfo.Length = 1;
        const auto init = NVSDK_NGX_D3D11_Init_with_ProjectID("e825d8b8-770d-466e-a344-488379f787dc",
            NVSDK_NGX_ENGINE_TYPE_CUSTOM,"1.0",g_dir.c_str(),device,&info);
        log("NGX init=0x%08x, local nvngx_dlss.dll present=%d",init,
            GetFileAttributesW((g_dir + L"\\nvngx_dlss.dll").c_str()) != INVALID_FILE_ATTRIBUTES);
        initialized = NVSDK_NGX_SUCCEED(init);
        auto capability = initialized ? NVSDK_NGX_D3D11_GetCapabilityParameters(&parameters) : init;
        int available = 0;
        if (parameters) parameters->Get(NVSDK_NGX_Parameter_SuperSampling_Available,&available);
        log("NGX capability=0x%08x DLSS available=%d",capability,available);
        failed = !initialized || NVSDK_NGX_FAILED(capability) || !available;
        last_error = failed ? capability : 0;
        return !failed;
    }
    bool ensure(ID3D11DeviceContext *ctx,UINT w,UINT h,UINT ow,UINT oh,bool is_hdr,bool reverse,unsigned requested_model) {
        if (feature && width == w && height == h && out_width == ow && out_height == oh && hdr == is_hdr && inverted == reverse && model == requested_model) return true;
        if (failed) return false;
        if (feature) NVSDK_NGX_D3D11_ReleaseFeature(feature); feature = nullptr;
        width = w; height = h; out_width = ow; out_height = oh; hdr = is_hdr; inverted = reverse; model = requested_model;
        sharpened.clear(); sharpen_frame = ~0ull;
        if (!color.create(device,w,h,DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !motion.create(device,w,h,DXGI_FORMAT_R16G16_FLOAT) ||
            !depth.create(device,w,h,DXGI_FORMAT_R32_FLOAT) ||
            !output.create(device,ow,oh,DXGI_FORMAT_R16G16B16A16_FLOAT)) { failed = true; return false; }
        NVSDK_NGX_DLSS_Create_Params params{};
        params.Feature.InWidth = w; params.Feature.InHeight = h;
        params.Feature.InTargetWidth = ow; params.Feature.InTargetHeight = oh;
        const float ratio = float(ow)/w;
        params.Feature.InPerfQualityValue = w == ow && h == oh ? NVSDK_NGX_PerfQuality_Value_DLAA :
            ratio < 1.6f ? NVSDK_NGX_PerfQuality_Value_MaxQuality : ratio < 1.85f ?
            NVSDK_NGX_PerfQuality_Value_Balanced : ratio < 2.5f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
        params.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
            NVSDK_NGX_DLSS_Feature_Flags_AutoExposure | (is_hdr ? NVSDK_NGX_DLSS_Feature_Flags_IsHDR : 0) |
            (reverse ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0);
        for (const char *key : { NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,
            NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,
            NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance,
            NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraQuality }) parameters->Set(key,model);
        const auto result = NGX_D3D11_CREATE_DLSS_EXT(ctx,&feature,parameters,&params);
        log("DLSS create %ux%u -> %ux%u HDR=%d reversed=%d model=%u result=0x%08x",w,h,ow,oh,hdr,inverted,model,result);
        failed = NVSDK_NGX_FAILED(result); last_error = failed ? result : 0;
        last_eval = prepared = ~0ull;
        return !failed;
    }
    void pack(ID3D11DeviceContext *ctx,ID3D11ShaderResourceView *source,ID3D11ShaderResourceView *velocity,ID3D11ShaderResourceView *device_depth) {
        ID3D11ShaderResourceView *inputs[]{source,velocity,device_depth};
        ID3D11UnorderedAccessView *outputs[]{color.uav,motion.uav,depth.uav};
        ctx->CSSetShader(prepare_shader,nullptr,0); ctx->CSSetShaderResources(0,3,inputs);
        ctx->CSSetUnorderedAccessViews(0,3,outputs,nullptr); ctx->Dispatch((width+7)/8,(height+7)/8,1);
        ID3D11ShaderResourceView *empty_inputs[3]{}; ID3D11UnorderedAccessView *empty_outputs[3]{};
        ctx->CSSetShaderResources(0,3,empty_inputs); ctx->CSSetUnorderedAccessViews(0,3,empty_outputs,nullptr);
        prepared = frame();
    }
    void convert(ID3D11DeviceContext *ctx,ID3D11ShaderResourceView *source,bool decode_hdr = false) {
        ctx->CSSetShader(decode_hdr ? convert_hdr_shader : convert_shader,nullptr,0); ctx->CSSetShaderResources(0,1,&source);
        ctx->CSSetUnorderedAccessViews(0,1,&color.uav,nullptr); ctx->Dispatch((width+7)/8,(height+7)/8,1);
        ID3D11ShaderResourceView *empty_input = nullptr; ID3D11UnorderedAccessView *empty_output = nullptr;
        ctx->CSSetShaderResources(0,1,&empty_input); ctx->CSSetUnorderedAccessViews(0,1,&empty_output,nullptr);
    }
    void blit(ID3D11DeviceContext *ctx,ID3D11ShaderResourceView *source,ID3D11RenderTargetView *target,UINT w,UINT h,bool encode_hdr = false) {
        // NGX is free to change bindings. Clear only the saved add-on context;
        // Guard restores every game binding afterward.
        ctx->ClearState();
        ctx->IASetInputLayout(nullptr); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vertex,nullptr,0); ctx->PSSetShader(encode_hdr ? pixel_hdr : pixel,nullptr,0);
        ctx->PSSetShaderResources(0,1,&source); ctx->OMSetRenderTargets(1,&target,nullptr);
        const D3D11_VIEWPORT viewport{0,0,float(w),float(h),0,1}; ctx->RSSetViewports(1,&viewport);
        ctx->Draw(3,0);
        ID3D11ShaderResourceView *empty = nullptr; ctx->PSSetShaderResources(0,1,&empty);
        ctx->OMSetRenderTargets(0,nullptr,nullptr);
    }
    bool evaluate(ID3D11DeviceContext *ctx,bool reset) {
        NVSDK_NGX_D3D11_DLSS_Eval_Params params{};
        params.Feature.pInColor = color.resource; params.Feature.pInOutput = output.resource;
        params.pInDepth = depth.resource; params.pInMotionVectors = motion.resource;
        params.InRenderSubrectDimensions.Width = width; params.InRenderSubrectDimensions.Height = height;
        params.InMVScaleX = params.InMVScaleY = 1;
        params.InJitterOffsetX = jitter[0]; params.InJitterOffsetY = jitter[1];
        params.InReset = reset || last_eval == ~0ull || last_eval + 1 != frame();
        params.InPreExposure = params.InExposureScale = 1;
        const auto result = NGX_D3D11_EVALUATE_DLSS_EXT(ctx,feature,parameters,&params);
        if (NVSDK_NGX_FAILED(result)) { failed = true; last_error = result; log("DLSS eval failed=0x%08x",result); return false; }
        if (evaluations++ == 0 || last_eval == ~0ull) log("First DLSS eval success, jitter=(%g,%g), mode=%s",jitter[0],jitter[1],
            width == out_width && height == out_height ? "native HDR DLAA" : hdr ? "late HDR SR" : "late SDR SR");
        last_eval = frame(); sharpen_frame = ~0ull; return true;
    }
    ID3D11ShaderResourceView *display(ID3D11DeviceContext *ctx,float strength) {
        if (strength <= 0) return output.srv;
        if (sharpen_frame == frame()) return sharpened.srv;
        if (!sharpened.resource && !sharpened.create(device,out_width,out_height,DXGI_FORMAT_R16G16B16A16_FLOAT)) return output.srv;
        ctx->ClearState();
        const float values[]{strength,0,0,0}; ctx->UpdateSubresource(sharpen_constants,0,nullptr,values,0,0);
        ctx->CSSetShader(sharpen_shader,nullptr,0); ctx->CSSetConstantBuffers(0,1,&sharpen_constants);
        ctx->CSSetShaderResources(0,1,&output.srv); ctx->CSSetUnorderedAccessViews(0,1,&sharpened.uav,nullptr);
        ctx->Dispatch((out_width+7)/8,(out_height+7)/8,1);
        ctx->ClearState(); sharpen_frame = frame(); return sharpened.srv;
    }
    void stop() {
        if (feature) NVSDK_NGX_D3D11_ReleaseFeature(feature); feature = nullptr;
        if (parameters) NVSDK_NGX_D3D11_DestroyParameters(parameters); parameters = nullptr;
        if (initialized && device) NVSDK_NGX_D3D11_Shutdown1(device);
        color.clear(); motion.clear(); depth.clear(); output.clear(); sharpened.clear();
        release(prepare_shader); release(convert_shader); release(convert_hdr_shader); release(sharpen_shader); release(sharpen_constants);
        release(vertex); release(pixel); release(pixel_hdr); release(clean); release(device);
        initialized = failed = false; width = height = 0; last_error = 0; evaluations = 0;
        last_eval = prepared = ~0ull;
    }
};
}
