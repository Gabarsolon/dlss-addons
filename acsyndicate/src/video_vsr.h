// Optional VSR then native DLAA on supported Bink video, before UI.
// SDK headers and nvngx_vsr.dll are external NVIDIA dependencies.
// This software contains source code provided by NVIDIA Corporation.
std::atomic<bool> g_video_vsr_enabled{ true };
std::atomic<unsigned> g_video_vsr_quality{ 2 };
CORE_EXPORT void core_set_video_vsr(bool enabled, unsigned quality)
{
    g_video_vsr_enabled.store(enabled);
    g_video_vsr_quality.store(quality >= 1 && quality <= 4 ? quality : 2);
}
CORE_EXPORT bool core_has_video_vsr()
{
#ifdef ACS_VIDEO_SDK
    return true;
#else
    return false;
#endif
}
#ifdef ACS_DEV
void note_video_vsr_draw(ID3D11DeviceContext *context)
{
    static std::atomic<unsigned> seen{0};
    const unsigned kind = context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE ? 1u : 2u;
    if (!(seen.fetch_or(kind) & kind))
        log_line("video VSR: Bink shader observed on %s context, enabled=%d quality=%u",
            kind == 1 ? "immediate" : "deferred",g_video_vsr_enabled.load(),g_video_vsr_quality.load());
}
#endif

#ifdef ACS_VIDEO_SDK
uint32_t g_video_bypass_reported = 0;
bool video_vsr_bypass(unsigned reason, const char *format, ...)
{
    if (!(g_video_bypass_reported & (1u << reason)))
    {
        g_video_bypass_reported |= 1u << reason;
        char message[512] = {}; va_list args; va_start(args,format);
        vsnprintf(message,sizeof(message),format,args); va_end(args);
        log_line("video VSR: bypass %s",message);
    }
    return false;
}
const char kVideoComposeVertexSource[] = R"(
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
Vertex vs(uint id : SV_VertexID) {
    Vertex v; v.uv = float2((id << 1) & 2, id & 2);
    v.position = float4(v.uv * float2(2,-2) + float2(-1,1), 0, 1);
    return v;
}
)";
const char kVideoComposePixelSource[] = R"(
Texture2D<float4> Enhanced : register(t0);
Texture2D<float4> Original : register(t1);
SamplerState Linear : register(s0);
float4 ps(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    // Enhancement owns RGB only. Keep the game's original video alpha/fade.
    return float4(Enhanced.SampleLevel(Linear,uv,0).rgb,
                  Original.SampleLevel(Linear,uv,0).a);
}
)";
// Decode the SDR planes before any HDR shader replacement. Keep the original
// Bink matrix, UV crop and alpha/fade; the SDK accepts SDR color, not HDR output.
const char kVideoSdrPixelSource[] = R"(
cbuffer Bink : register(b5) { float4 RedRow; float4 GreenRow; float4 BlueRow; float4 Settings; };
Texture2D<float4> Y : register(t0);
Texture2D<float4> Cr : register(t1);
Texture2D<float4> Cb : register(t2);
Texture2D<float4> Alpha : register(t3);
SamplerState VideoSampler : register(s12);
float4 ps(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float4 yuv = float4(Y.SampleLevel(VideoSampler,uv,0).r,
                        Cr.SampleLevel(VideoSampler,uv,0).r,
                        Cb.SampleLevel(VideoSampler,uv,0).r,1);
    return float4(saturate(float3(dot(RedRow,yuv),dot(GreenRow,yuv),dot(BlueRow,yuv))),
                  Alpha.SampleLevel(VideoSampler,uv,0).r * Settings.x);
}
)";
// Convert the enhanced SDR RGB back through the inverse of that same matrix.
// The retained game/RenoDX pixel shader then performs its HDR conversion once.
// Full-size float planes retain enhanced chroma detail and out-of-range values.
const char kVideoEncodeSource[] = R"(
cbuffer Bink : register(b0) { float4 RedRow; float4 GreenRow; float4 BlueRow; float4 Settings; };
Texture2D<float4> Enhanced : register(t0);
Texture2D<float4> Original : register(t1);
SamplerState Linear : register(s0);
RWTexture2D<float> Y : register(u0);
RWTexture2D<float> Cr : register(u1);
RWTexture2D<float> Cb : register(u2);
RWTexture2D<float> Alpha : register(u3);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w, h; Y.GetDimensions(w,h);
    if (id.x >= w || id.y >= h) return;
    float3 rgb = Enhanced.Load(int3(id.xy,0)).rgb - float3(RedRow.w,GreenRow.w,BlueRow.w);
    float3 c0 = cross(GreenRow.xyz,BlueRow.xyz);
    float3 c1 = cross(BlueRow.xyz,RedRow.xyz);
    float3 c2 = cross(RedRow.xyz,GreenRow.xyz);
    float determinant = dot(RedRow.xyz,c0);
    float3 yuv = (c0*rgb.r+c1*rgb.g+c2*rgb.b)/determinant;
    Y[id.xy]=yuv.x; Cr[id.xy]=yuv.y; Cb[id.xy]=yuv.z;
    float a = Original.SampleLevel(Linear,(id.xy+0.5)/float2(w,h),0).a;
    Alpha[id.xy]=abs(Settings.x)>0.0000001 ? a/Settings.x : 0;
}
)";
// SRV/UAV-only SDK textures avoid the profile's render-target upgrades.
const char kVideoPackSource[] = R"(
Texture2D<float4> Converted : register(t0);
RWTexture2D<unorm float4> Packed : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w, h; Packed.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    Packed[id.xy] = saturate(Converted.Load(int3(id.xy, 0)));
}
)";
NVSDK_NGX_Parameter *g_video_params = nullptr;
NVSDK_NGX_Handle *g_video_feature = nullptr;
ID3D11Texture2D *g_video_input = nullptr, *g_video_output = nullptr;
ID3D11RenderTargetView *g_video_input_rtv = nullptr;
ID3D11ShaderResourceView *g_video_input_srv = nullptr, *g_video_output_srv = nullptr;
ID3D11Texture2D *g_video_conversion = nullptr;
ID3D11RenderTargetView *g_video_conversion_rtv = nullptr;
ID3D11ShaderResourceView *g_video_conversion_srv = nullptr;
ID3D11UnorderedAccessView *g_video_input_uav = nullptr;
ID3D11ComputeShader *g_video_pack = nullptr;
ID3D11PixelShader *g_video_sdr_ps = nullptr;
ID3D11ComputeShader *g_video_encode = nullptr;
ID3D11Texture2D *g_video_encoded[4] = {};
ID3D11ShaderResourceView *g_video_encoded_srv[4] = {};
ID3D11UnorderedAccessView *g_video_encoded_uav[4] = {};
bool g_video_hdr_target = false;
ID3D11VertexShader *g_video_vs = nullptr;
ID3D11PixelShader *g_video_ps = nullptr;
ID3D11RasterizerState *g_video_raster = nullptr;
UINT g_video_width = 0, g_video_height = 0, g_video_out_width = 0, g_video_out_height = 0;
bool g_video_failed = false;
bool g_video_capture_requested = false;
uint64_t g_video_capture_frame = ~0ull;
NVSDK_NGX_Parameter *g_video_dlaa_params = nullptr;
NVSDK_NGX_Handle *g_video_dlaa_feature = nullptr;
ID3D11Texture2D *g_video_dlaa_output = nullptr, *g_video_dlaa_depth = nullptr, *g_video_dlaa_motion = nullptr;
ID3D11ShaderResourceView *g_video_dlaa_srv = nullptr;
UINT g_video_dlaa_width = 0, g_video_dlaa_height = 0;
unsigned g_video_dlaa_model = ~0u;
uint64_t g_video_dlaa_frame = ~0ull;
bool g_video_dlaa_failed = false;

void drop_video_dlaa()
{
    if (g_video_dlaa_feature) NVSDK_NGX_D3D11_ReleaseFeature(g_video_dlaa_feature);
    g_video_dlaa_feature = nullptr;
    if (g_video_dlaa_params) NVSDK_NGX_D3D11_DestroyParameters(g_video_dlaa_params);
    g_video_dlaa_params = nullptr;
    release(g_video_dlaa_srv); release(g_video_dlaa_output);
    release(g_video_dlaa_depth); release(g_video_dlaa_motion);
    g_video_dlaa_width = g_video_dlaa_height = 0; g_video_dlaa_model = ~0u;
}

// Encoded videos have no engine depth, animation vectors or camera jitter.
// Reset every evaluation, using neutral inputs, so unrelated video frames never
// accumulate as static geometry. This still makes an ordinary native DLAA call.
bool run_video_dlaa(ID3D11DeviceContext *context, ID3D11Resource *color, UINT width, UINT height)
{
    if (g_video_dlaa_failed) return false;
    if (!g_video_dlaa_feature || g_video_dlaa_width != width || g_video_dlaa_height != height || g_video_dlaa_model != g_model)
    {
        drop_video_dlaa();
        auto result = NVSDK_NGX_D3D11_AllocateParameters(&g_video_dlaa_params);
        if (NVSDK_NGX_FAILED(result)) { g_video_dlaa_failed = true; return false; }
        g_video_dlaa_params->Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,g_model);
        NVSDK_NGX_DLSS_Create_Params create = {};
        create.Feature.InWidth = create.Feature.InTargetWidth = width;
        create.Feature.InHeight = create.Feature.InTargetHeight = height;
        create.Feature.InPerfQualityValue = NVSDK_NGX_PerfQuality_Value_DLAA;
        create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
        result = NGX_D3D11_CREATE_DLSS_EXT(context,&g_video_dlaa_feature,g_video_dlaa_params,&create);
        log_line("video DLAA: create %ux%u model=%u result=0x%08x",width,height,g_model,result);
        if (NVSDK_NGX_FAILED(result)) { g_video_dlaa_failed = true; return false; }
        D3D11_TEXTURE2D_DESC desc = {}; desc.Width=width; desc.Height=height;
        desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1; desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(g_device->CreateTexture2D(&desc,nullptr,&g_video_dlaa_output)) ||
            FAILED(g_device->CreateShaderResourceView(g_video_dlaa_output,nullptr,&g_video_dlaa_srv))) { g_video_dlaa_failed=true; return false; }
        desc.Format=DXGI_FORMAT_R32_FLOAT; desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        ID3D11RenderTargetView *depth = nullptr;
        if (FAILED(g_device->CreateTexture2D(&desc,nullptr,&g_video_dlaa_depth)) ||
            FAILED(g_device->CreateRenderTargetView(g_video_dlaa_depth,nullptr,&depth))) { g_video_dlaa_failed=true; return false; }
        const float neutral_depth[4]={1,1,1,1}; context->ClearRenderTargetView(depth,neutral_depth); release(depth);
        desc.Format=DXGI_FORMAT_R16G16_FLOAT; desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
        ID3D11UnorderedAccessView *motion = nullptr;
        if (FAILED(g_device->CreateTexture2D(&desc,nullptr,&g_video_dlaa_motion)) ||
            FAILED(g_device->CreateUnorderedAccessView(g_video_dlaa_motion,nullptr,&motion))) { g_video_dlaa_failed=true; return false; }
        const float zero[4]={}; context->ClearUnorderedAccessViewFloat(motion,zero); release(motion);
        g_video_dlaa_width=width; g_video_dlaa_height=height; g_video_dlaa_model=g_model;
    }
    NVSDK_NGX_D3D11_DLSS_Eval_Params eval = {};
    eval.Feature.pInColor=color; eval.Feature.pInOutput=g_video_dlaa_output;
    eval.pInDepth=g_video_dlaa_depth; eval.pInMotionVectors=g_video_dlaa_motion;
    eval.InRenderSubrectDimensions={width,height}; eval.InMVScaleX=eval.InMVScaleY=1;
    eval.InPreExposure=eval.InExposureScale=1; eval.InReset=1;
    eval.InFrameTimeDeltaInMsec=1000.f/30.f;
    const auto result=NGX_D3D11_EVALUATE_DLSS_EXT(context,g_video_dlaa_feature,g_video_dlaa_params,&eval);
    if (NVSDK_NGX_FAILED(result))
    {
        g_video_dlaa_failed=true;
        log_line("video DLAA: evaluation failed 0x%08x; retaining the video picture",result);
        return false;
    }
    if (g_video_dlaa_frame==~0ull)
        log_line("video DLAA: active %ux%u, native scale, zero jitter/motion, reset per frame",width,height);
    g_video_dlaa_frame=g_frame;
    return true;
}

void drop_video_textures()
{
    for (auto *&view : g_video_encoded_uav) release(view);
    for (auto *&view : g_video_encoded_srv) release(view);
    for (auto *&texture : g_video_encoded) release(texture);
    release(g_video_input_uav); release(g_video_conversion_rtv); release(g_video_conversion_srv);
    release(g_video_conversion);
    release(g_video_input_rtv); release(g_video_input_srv); release(g_video_output_srv);
    release(g_video_input); release(g_video_output);
}
bool prepare_video_vsr(ID3D11DeviceContext *context, UINT width, UINT height, UINT out_width, UINT out_height, bool use_vsr, bool hdr_target)
{
    if ((!g_params && !init(context)) || (use_vsr && g_video_failed)) return false;
    if (use_vsr && !g_video_feature)
    {
        int available = 0;
        g_params->Get(NVSDK_NGX_Parameter_VSR_Available, &available);
        NVSDK_NGX_Result result = NVSDK_NGX_Result_FAIL_FeatureNotSupported;
        if (available)
        {
            CleanState clean(context);
            if (!clean.context) return false;
            result = NVSDK_NGX_D3D11_AllocateParameters(&g_video_params);
            if (NVSDK_NGX_SUCCEED(result))
            {
                NVSDK_NGX_Feature_Create_Params create = {};
                result = NGX_D3D11_CREATE_VSR_EXT(context, &g_video_feature, g_video_params, &create);
            }
        }
        log_line("video VSR: available=%d create=0x%08x", available, result);
        if (NVSDK_NGX_FAILED(result)) { g_video_failed = true; return false; }
    }
    if (!g_video_vs || !g_video_ps || !g_video_raster)
    {
        ID3DBlob *code = nullptr;
        if (!g_video_vs)
        {
            if (FAILED(D3DCompile(kVideoComposeVertexSource, sizeof(kVideoComposeVertexSource), nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &code, nullptr))) return false;
            const auto result = g_device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_video_vs);
            release(code); if (FAILED(result)) return false;
        }
        if (!g_video_ps)
        {
            if (FAILED(D3DCompile(kVideoComposePixelSource, sizeof(kVideoComposePixelSource), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &code, nullptr))) return false;
            const auto result = g_device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_video_ps);
            release(code); if (FAILED(result)) return false;
        }
        if (!g_video_raster)
        {
            D3D11_RASTERIZER_DESC raster = {}; raster.FillMode = D3D11_FILL_SOLID;
            raster.CullMode = D3D11_CULL_NONE; raster.DepthClipEnable = TRUE;
            if (FAILED(g_device->CreateRasterizerState(&raster, &g_video_raster))) return false;
        }
    }
    if (hdr_target && !g_video_pack)
    {
        ID3DBlob *code = nullptr;
        if (FAILED(D3DCompile(kVideoPackSource,sizeof(kVideoPackSource),nullptr,nullptr,nullptr,"main","cs_5_0",0,0,&code,nullptr))) return false;
        const HRESULT result = g_device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&g_video_pack);
        release(code); if (FAILED(result)) return false;
    }
    if (hdr_target && !g_video_sdr_ps)
    {
        ID3DBlob *code = nullptr;
        if (FAILED(D3DCompile(kVideoSdrPixelSource,sizeof(kVideoSdrPixelSource),nullptr,nullptr,nullptr,"ps","ps_5_0",0,0,&code,nullptr))) return false;
        const HRESULT result = g_device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&g_video_sdr_ps);
        release(code); if (FAILED(result)) return false;
    }
    if (hdr_target && !g_video_encode)
    {
        ID3DBlob *code = nullptr;
        if (FAILED(D3DCompile(kVideoEncodeSource,sizeof(kVideoEncodeSource),nullptr,nullptr,nullptr,"main","cs_5_0",0,0,&code,nullptr))) return false;
        const HRESULT result = g_device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&g_video_encode);
        release(code); if (FAILED(result)) return false;
    }
    if (g_video_input && width == g_video_width && height == g_video_height &&
        out_width == g_video_out_width && out_height == g_video_out_height && hdr_target == g_video_hdr_target) return true;
    drop_video_textures();
    D3D11_TEXTURE2D_DESC desc = {}; desc.Width = width; desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (hdr_target ? D3D11_BIND_UNORDERED_ACCESS : D3D11_BIND_RENDER_TARGET);
    if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_video_input)) ||
        FAILED(g_device->CreateShaderResourceView(g_video_input, nullptr, &g_video_input_srv))) { drop_video_textures(); return false; }
    if (hdr_target)
    {
        if (FAILED(g_device->CreateUnorderedAccessView(g_video_input,nullptr,&g_video_input_uav))) { drop_video_textures(); return false; }
        desc.Format=DXGI_FORMAT_R32G32B32A32_FLOAT; desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(g_device->CreateTexture2D(&desc,nullptr,&g_video_conversion)) ||
            FAILED(g_device->CreateRenderTargetView(g_video_conversion,nullptr,&g_video_conversion_rtv)) ||
            FAILED(g_device->CreateShaderResourceView(g_video_conversion,nullptr,&g_video_conversion_srv))) { drop_video_textures(); return false; }
    }
    else if (FAILED(g_device->CreateRenderTargetView(g_video_input,nullptr,&g_video_input_rtv))) { drop_video_textures(); return false; }
    desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Width = out_width; desc.Height = out_height;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_video_output)) ||
        FAILED(g_device->CreateShaderResourceView(g_video_output, nullptr, &g_video_output_srv))) { drop_video_textures(); return false; }
    D3D11_TEXTURE2D_DESC actual = {}; g_video_input->GetDesc(&actual);
    if (actual.Format != DXGI_FORMAT_R8G8B8A8_UNORM) { drop_video_textures(); return false; }
    g_video_output->GetDesc(&actual);
    if (actual.Format != DXGI_FORMAT_R8G8B8A8_UNORM) { drop_video_textures(); return false; }
    if (hdr_target)
    {
        desc.Format=DXGI_FORMAT_R32_FLOAT;
        for (unsigned i=0;i<4;++i)
            if (FAILED(g_device->CreateTexture2D(&desc,nullptr,&g_video_encoded[i])) ||
                FAILED(g_device->CreateShaderResourceView(g_video_encoded[i],nullptr,&g_video_encoded_srv[i])) ||
                FAILED(g_device->CreateUnorderedAccessView(g_video_encoded[i],nullptr,&g_video_encoded_uav[i]))) { drop_video_textures(); return false; }
    }
    g_video_width = width; g_video_height = height; g_video_out_width = out_width; g_video_out_height = out_height;
    g_video_hdr_target = hdr_target;
    if (hdr_target) log_line("video VSR: SDR enhancement before original HDR conversion, %ux%u -> %ux%u",width,height,out_width,out_height);
    return true;
}

struct VideoDrawState
{
    ID3D11RenderTargetView *targets[8] = {};
    ID3D11DepthStencilView *depth = nullptr;
    ID3D11DepthStencilState *depth_state = nullptr;
    ID3D11BlendState *blend = nullptr;
    ID3D11RasterizerState *raster = nullptr;
    UINT reference = 0, mask = 0, count = 16;
    FLOAT factor[4] = {};
    D3D11_VIEWPORT viewports[16] = {};
    ID3D11PixelShader *pixel = nullptr;
    ID3D11VertexShader *vertex = nullptr;
    ID3D11Buffer *bink = nullptr;
    ID3D11InputLayout *layout = nullptr;
    ID3D11ShaderResourceView *planes[4] = {};
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    explicit VideoDrawState(ID3D11DeviceContext *context)
    {
        context->OMGetRenderTargets(8, targets, &depth);
        context->OMGetDepthStencilState(&depth_state, &reference);
        context->OMGetBlendState(&blend, factor, &mask);
        context->RSGetState(&raster); context->RSGetViewports(&count, viewports);
    }
    void restore(ID3D11DeviceContext *context)
    {
        context->OMSetRenderTargets(8, targets, depth);
        context->OMSetDepthStencilState(depth_state, reference);
        context->OMSetBlendState(blend, factor, mask);
        context->RSSetState(raster); context->RSSetViewports(count, viewports);
        if (pixel)
        {
            context->PSSetShader(pixel,nullptr,0); context->VSSetShader(vertex,nullptr,0);
            context->PSSetShaderResources(0,4,planes);
            context->IASetInputLayout(layout); context->IASetPrimitiveTopology(topology);
        }
    }
    bool retain_video_color(ID3D11DeviceContext *context)
    {
        context->PSGetConstantBuffers(5,1,&bink);
        if (!bink) return false;
        D3D11_BUFFER_DESC desc={}; bink->GetDesc(&desc);
        if (desc.ByteWidth!=64) return false;
        context->PSGetShader(&pixel,nullptr,nullptr); context->VSGetShader(&vertex,nullptr,nullptr);
        context->IAGetInputLayout(&layout); context->IAGetPrimitiveTopology(&topology);
        context->PSGetShaderResources(0,4,planes);
        return pixel && vertex && planes[0] && planes[1] && planes[2] && planes[3];
    }
    ~VideoDrawState()
    {
        for (auto *&target : targets) release(target);
        release(depth); release(depth_state); release(blend); release(raster);
        release(pixel); release(vertex); release(bink); release(layout);
        for (auto *&view : planes) release(view);
    }
};

#ifdef ACS_DEV
void note_video_vsr_state(ID3D11DeviceContext *context, const VideoDrawState &saved)
{
    const auto &v = saved.viewports[0];
    static bool noted = false; static float width = 0, height = 0; static UINT count = 0;
    if (noted && width == v.Width && height == v.Height && count == saved.count) return;
    noted = true; width = v.Width; height = v.Height; count = saved.count;
    log_line("video VSR state: viewports=%u first=%g,%g %gx%g target=%p depth=%p",saved.count,v.TopLeftX,v.TopLeftY,v.Width,v.Height,saved.targets[0],saved.depth);
    if (saved.targets[0])
    {
        D3D11_RENDER_TARGET_VIEW_DESC view = {}; saved.targets[0]->GetDesc(&view);
        ID3D11Resource *resource = nullptr; saved.targets[0]->GetResource(&resource);
        ID3D11Texture2D *texture = nullptr;
        if (SUCCEEDED(resource->QueryInterface(&texture)))
        {
            D3D11_TEXTURE2D_DESC desc = {}; texture->GetDesc(&desc);
            log_line("video VSR state: target %ux%u format=%u samples=%u layers=%u view=%u mip=%u first_layer=%u view_layers=%u",desc.Width,desc.Height,view.Format,desc.SampleDesc.Count,desc.ArraySize,view.ViewDimension,view.Texture2DArray.MipSlice,view.Texture2DArray.FirstArraySlice,view.Texture2DArray.ArraySize);
            release(texture);
        }
        release(resource);
    }
    ID3D11ShaderResourceView *planes[4] = {}; context->PSGetShaderResources(0,4,planes);
    for (unsigned i=0;i<4;++i)
    {
        if (!planes[i]) { log_line("video VSR state: plane%u unbound",i); continue; }
        D3D11_SHADER_RESOURCE_VIEW_DESC view = {}; planes[i]->GetDesc(&view);
        ID3D11Resource *resource = nullptr; planes[i]->GetResource(&resource);
        ID3D11Texture2D *texture = nullptr;
        if (SUCCEEDED(resource->QueryInterface(&texture)))
        {
            D3D11_TEXTURE2D_DESC desc = {}; texture->GetDesc(&desc);
            log_line("video VSR state: plane%u %ux%u format=%u samples=%u layers=%u view=%u mip=%u first_layer=%u view_layers=%u",i,desc.Width,desc.Height,view.Format,desc.SampleDesc.Count,desc.ArraySize,view.ViewDimension,view.Texture2DArray.MostDetailedMip,view.Texture2DArray.FirstArraySlice,view.Texture2DArray.ArraySize);
            release(texture);
        }
        release(resource); release(planes[i]);
    }
    if (saved.depth_state)
    {
        D3D11_DEPTH_STENCIL_DESC depth = {}; saved.depth_state->GetDesc(&depth);
        log_line("video VSR state: depth=%d stencil=%d reference=%u",depth.DepthEnable,depth.StencilEnable,saved.reference);
    }
}
#endif

template<class Draw> bool render_video_vsr(ID3D11DeviceContext *context, Draw draw)
{
    VideoDrawState saved(context);
#ifdef ACS_DEV
    note_video_vsr_state(context,saved);
#endif
    // The game can retain unused viewport entries during Bink playback.
    // The checked vertex/pixel-only draw uses viewport 0; preserve every entry.
    if (!saved.targets[0] || saved.count < 1 || saved.count > 16)
        return video_vsr_bypass(0,"target=%p viewport count=%u",saved.targets[0],saved.count);
    for (unsigned i = 1; i < 8; ++i) if (saved.targets[i]) return video_vsr_bypass(1,"additional render target %u",i);
    ID3D11GeometryShader *gs = nullptr; ID3D11HullShader *hs = nullptr; ID3D11DomainShader *ds = nullptr;
    context->GSGetShader(&gs,nullptr,nullptr); context->HSGetShader(&hs,nullptr,nullptr); context->DSGetShader(&ds,nullptr,nullptr);
    bool simple = gs == nullptr && hs == nullptr && ds == nullptr;
    release(gs); release(hs); release(ds);
    ID3D11UnorderedAccessView *uavs[8] = {};
    context->OMGetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,0,8,uavs);
    for (auto *&view : uavs) { simple &= view == nullptr; release(view); }
    if (!simple) return video_vsr_bypass(2,"additional geometry/tessellation stage or OM UAVs");
    D3D11_DEPTH_STENCIL_DESC depth = {}; if (saved.depth_state) saved.depth_state->GetDesc(&depth);
    if (saved.depth && (!saved.depth_state || depth.DepthEnable || depth.StencilEnable))
        return video_vsr_bypass(3,"bound DSV depth=%d stencil=%d reference=%u",depth.DepthEnable,depth.StencilEnable,saved.reference);
    D3D11_RASTERIZER_DESC raster = {}; if (saved.raster) saved.raster->GetDesc(&raster);
    D3D11_RENDER_TARGET_VIEW_DESC target_view = {}; saved.targets[0]->GetDesc(&target_view);
    const bool target_2d = target_view.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D && target_view.Texture2D.MipSlice == 0;
    const bool target_slice = target_view.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY &&
        target_view.Texture2DArray.MipSlice == 0 && target_view.Texture2DArray.ArraySize == 1;
    const bool hdr_target = target_view.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if ((!target_2d && !target_slice) ||
        (target_view.Format != DXGI_FORMAT_R8G8B8A8_UNORM && target_view.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB &&
         target_view.Format != DXGI_FORMAT_B8G8R8A8_UNORM && target_view.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB && !hdr_target))
        return video_vsr_bypass(4,"target format=%u view=%u mip=%u",target_view.Format,target_view.ViewDimension,target_view.Texture2D.MipSlice);
    ID3D11Resource *resource = nullptr; saved.targets[0]->GetResource(&resource);
    D3D11_TEXTURE2D_DESC output = {}; static_cast<ID3D11Texture2D *>(resource)->GetDesc(&output); release(resource);
    const auto &viewport = saved.viewports[0];
    if ((target_slice && target_view.Texture2DArray.FirstArraySlice >= output.ArraySize) ||
        output.SampleDesc.Count != 1 || viewport.TopLeftX != 0 || viewport.TopLeftY != 0 ||
        viewport.Width != float(output.Width) || viewport.Height != float(output.Height))
        return video_vsr_bypass(5,"target %ux%u samples=%u array=%u viewport=%g,%g %gx%g",output.Width,output.Height,output.SampleDesc.Count,output.ArraySize,viewport.TopLeftX,viewport.TopLeftY,viewport.Width,viewport.Height);
    if (saved.raster && raster.ScissorEnable)
    {
        UINT count = 1; D3D11_RECT scissor = {}; context->RSGetScissorRects(&count, &scissor);
        if (count != 1 || scissor.left > 0 || scissor.top > 0 || scissor.right < LONG(output.Width) || scissor.bottom < LONG(output.Height))
            return video_vsr_bypass(6,"scissor count=%u rectangle=%ld,%ld,%ld,%ld",count,scissor.left,scissor.top,scissor.right,scissor.bottom);
    }
    // Recognized Bink shader uses separate Y/Cr/Cb/A textures. Only accept a
    // large video plane, allowing small decoder padding below the visible image.
    ID3D11ShaderResourceView *planes[4] = {}; context->PSGetShaderResources(0, 4, planes);
    D3D11_TEXTURE2D_DESC plane[4] = {}; DXGI_FORMAT formats[4] = {}; bool valid = true;
    for (unsigned i = 0; i < 4; ++i)
    {
        if (!planes[i]) { valid = false; continue; }
        D3D11_SHADER_RESOURCE_VIEW_DESC view = {}; planes[i]->GetDesc(&view);
        formats[i] = view.Format;
        const bool plane_format = view.Format == DXGI_FORMAT_R8_UNORM || (i == 3 &&
            (view.Format == DXGI_FORMAT_R8G8B8A8_UNORM || view.Format == DXGI_FORMAT_B8G8R8A8_UNORM));
        if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || view.Texture2D.MostDetailedMip != 0 || !plane_format) valid = false;
        planes[i]->GetResource(&resource); ID3D11Texture2D *texture = nullptr;
        if (SUCCEEDED(resource->QueryInterface(&texture))) { texture->GetDesc(&plane[i]); release(texture); } else valid = false;
        release(resource); release(planes[i]);
        valid &= plane[i].SampleDesc.Count == 1 && plane[i].ArraySize == 1;
    }
    const UINT width = plane[0].Width;
    const UINT height = output.Width ? UINT(double(width) * output.Height / output.Width + .5) : 0;
    valid &= width >= 1280 && height >= 720 && width <= 3840 && height <= 2160 &&
        plane[0].Height >= height && plane[0].Height <= height + 64 &&
        plane[1].Width * 2 == width && plane[2].Width == plane[1].Width && plane[2].Height == plane[1].Height &&
        plane[1].Height * 2 == plane[0].Height &&
        ((plane[3].Width == width && plane[3].Height == plane[0].Height && formats[3] == DXGI_FORMAT_R8_UNORM) ||
         (plane[3].Width == plane[3].Height && (plane[3].Width == 1 || plane[3].Width == 4)));
    static bool logged = false;
    if (!logged)
    {
        logged = true;
        log_line("video VSR: Bink candidate Y=%ux%u Cr=%ux%u Cb=%ux%u A=%ux%u target=%ux%u accepted=%d",
            plane[0].Width,plane[0].Height,plane[1].Width,plane[1].Height,plane[2].Width,plane[2].Height,
            plane[3].Width,plane[3].Height,output.Width,output.Height,valid);
    }
    if (!valid) return video_vsr_bypass(7,"plane dimensions/formats: Y=%ux%u/%u Cr=%ux%u/%u Cb=%ux%u/%u A=%ux%u/%u target=%ux%u",plane[0].Width,plane[0].Height,formats[0],plane[1].Width,plane[1].Height,formats[1],plane[2].Width,plane[2].Height,formats[2],plane[3].Width,plane[3].Height,formats[3],output.Width,output.Height);
    if (hdr_target && !saved.retain_video_color(context))
        return video_vsr_bypass(11,"unsupported video conversion constants/pipeline; retaining original draw");
    bool use_vsr=g_video_vsr_enabled.load() && output.Width>width+8 && output.Height>height+8;
    UINT input_width=use_vsr?width:output.Width, input_height=use_vsr?height:output.Height;
    if (!prepare_video_vsr(context,input_width,input_height,output.Width,output.Height,use_vsr,hdr_target))
    {
        if (!use_vsr) return video_vsr_bypass(8,"SDK or resource preparation failed");
        use_vsr=false; input_width=output.Width; input_height=output.Height;
        if (!prepare_video_vsr(context,input_width,input_height,output.Width,output.Height,false,hdr_target)) return false;
    }
    // Retain the original geometry/UV crop and conversion coefficients. HDR
    // targets need SDR decoding here and the retained color shader after DLAA.
    const float clear[4] = {};
    ID3D11RenderTargetView *conversion = hdr_target ? g_video_conversion_rtv : g_video_input_rtv;
    context->OMSetRenderTargets(1, &conversion, nullptr);
    context->OMSetBlendState(nullptr, nullptr, ~0u); context->OMSetDepthStencilState(nullptr, 0);
    context->RSSetState(g_video_raster);
    if (hdr_target) context->PSSetShader(g_video_sdr_ps,nullptr,0);
    D3D11_VIEWPORT native = {0,0,float(input_width),float(input_height),viewport.MinDepth,viewport.MaxDepth};
    context->RSSetViewports(1, &native); context->ClearRenderTargetView(conversion, clear);
    draw(); saved.restore(context);
    NVSDK_NGX_Result result=NVSDK_NGX_Result_Success;
    bool dlaa=false;
    {
        CleanState clean(context); if (!clean.context) return false;
        if (hdr_target)
        {
            context->CSSetShader(g_video_pack,nullptr,0);
            context->CSSetShaderResources(0,1,&g_video_conversion_srv);
            context->CSSetUnorderedAccessViews(0,1,&g_video_input_uav,nullptr);
            context->Dispatch((input_width+7)/8,(input_height+7)/8,1);
            context->ClearState();
        }
        if (use_vsr)
        {
            NVSDK_NGX_D3D11_VSR_Eval_Params eval = {}; eval.pInput = g_video_input; eval.pOutput = g_video_output;
            eval.InputSubrectSize = { width, height }; eval.OutputSubrectSize = { output.Width, output.Height };
            eval.QualityLevel = static_cast<NVSDK_NGX_VSR_QualityLevel>(g_video_vsr_quality.load());
            result = NGX_D3D11_EVALUATE_VSR_EXT(context, g_video_feature, g_video_params, &eval);
        }
        if (NVSDK_NGX_SUCCEED(result))
        {
            context->ClearState();
            dlaa=run_video_dlaa(context,use_vsr?g_video_output:g_video_input,output.Width,output.Height);
            context->ClearState();
            if (hdr_target)
            {
                context->CSSetShader(g_video_encode,nullptr,0);
                context->CSSetConstantBuffers(0,1,&saved.bink);
                ID3D11ShaderResourceView *views[2] = { dlaa?g_video_dlaa_srv:use_vsr?g_video_output_srv:g_video_input_srv, g_video_conversion_srv };
                context->CSSetShaderResources(0,2,views); context->CSSetSamplers(0,1,&g_linear);
                context->CSSetUnorderedAccessViews(0,4,g_video_encoded_uav,nullptr);
                context->Dispatch((output.Width+7)/8,(output.Height+7)/8,1);
                context->ClearState();
            }
            else
            {
                context->OMSetRenderTargets(1, saved.targets, nullptr);
                context->OMSetBlendState(saved.blend, saved.factor, saved.mask);
                context->VSSetShader(g_video_vs, nullptr, 0); context->PSSetShader(g_video_ps, nullptr, 0);
                ID3D11ShaderResourceView *views[2] = { dlaa?g_video_dlaa_srv:use_vsr?g_video_output_srv:g_video_input_srv, g_video_input_srv };
                context->PSSetShaderResources(0, 2, views); context->PSSetSamplers(0, 1, &g_linear);
                context->RSSetState(g_video_raster); context->RSSetViewports(1, &viewport);
                context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                context->Draw(3, 0);
            }
        }
    }
    if (NVSDK_NGX_FAILED(result))
    {
        g_video_failed = true;
        log_line("video VSR: evaluate failed 0x%08x; retrying with DLAA only",result);
        return render_video_vsr(context,draw);
    }
    if (hdr_target)
    {
        // CleanState restored all of the original shader's constants/samplers,
        // including RenoDX's settings. Only its four video planes change.
        context->OMSetRenderTargets(1,saved.targets,nullptr);
        context->OMSetBlendState(saved.blend,saved.factor,saved.mask);
        context->OMSetDepthStencilState(nullptr,0);
        context->VSSetShader(g_video_vs,nullptr,0); context->PSSetShader(saved.pixel,nullptr,0);
        context->PSSetShaderResources(0,4,g_video_encoded_srv);
        context->IASetInputLayout(nullptr); context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->RSSetState(g_video_raster); context->RSSetViewports(1,&viewport);
        context->Draw(3,0);
        saved.restore(context);
    }
    static bool evaluated = false;
    if (use_vsr && !evaluated) { evaluated = true; log_line("video VSR: active %ux%u -> %ux%u quality=%u", width,height,output.Width,output.Height,g_video_vsr_quality.load()); }
#ifdef ACS_DEV
    if (g_video_capture_requested)
    {
        g_video_capture_requested = false;
        const auto suffix = std::to_wstring(GetTickCount64());
        capture_texture(context, g_video_input, 0, (L"video_input_" + suffix).c_str());
        if (hdr_target && g_video_conversion)
            capture_texture(context,g_video_conversion,0,(L"video_conversion_sdr_"+suffix).c_str());
        if (use_vsr) capture_texture(context, g_video_output, 0, (L"video_output_" + suffix).c_str());
        if (dlaa) capture_texture(context,g_video_dlaa_output,0,(L"video_dlaa_"+suffix).c_str());
        if (hdr_target)
        {
            ID3D11Resource *target = nullptr; saved.targets[0]->GetResource(&target);
            D3D11_TEXTURE2D_DESC desc = output; desc.ArraySize=1; desc.MipLevels=1;
            desc.BindFlags=desc.MiscFlags=desc.CPUAccessFlags=0; desc.Usage=D3D11_USAGE_DEFAULT;
            ID3D11Texture2D *selected = nullptr;
            if (SUCCEEDED(g_device->CreateTexture2D(&desc,nullptr,&selected)))
            {
                const UINT layer = target_slice ? target_view.Texture2DArray.FirstArraySlice : 0;
                context->CopySubresourceRegion(selected,0,0,0,0,target,D3D11CalcSubresource(0,layer,output.MipLevels),nullptr);
                capture_texture(context,selected,0,(L"video_composed_hdr_"+suffix).c_str());
            }
            release(selected); release(target);
        }
        capture_write(context); // Explicit user F11 only.
    }
#endif
    return true;
}

template<class Draw> bool video_vsr_callback(reshade::api::command_list *commands, uint32_t count, uint32_t instances, Draw draw)
{
    if (t_video_replay || !t_video_draw || g_upload_stopping.load() ||
        commands->get_device()->get_api() != reshade::api::device_api::d3d11) return false;
    auto *context = reinterpret_cast<ID3D11DeviceContext *>(commands->get_native());
    if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
    if (!g_enabled || g_failed) return video_vsr_bypass(9,"DLSS main enabled=%d failed=%d",g_enabled,g_failed);
    if (instances != 1 || (count != 3 && count != 4 && count != 6))
        return video_vsr_bypass(10,"unsupported draw count=%u instances=%u",count,instances);
#ifdef ACS_DEV
    static bool down = false;
    static uint64_t previous_frame = ~0ull;
    const bool pressed = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    if (previous_frame == ~0ull || previous_frame + 1 < g_frame)
    {
        down = pressed; g_video_capture_requested=false;
    }
    if (g_hotkeys_enabled.load() && pressed && !down)
    {
        g_video_capture_requested=true; g_video_capture_frame=g_frame;
    }
    if (g_video_capture_requested && g_frame>g_video_capture_frame+2) g_video_capture_requested=false;
    down = pressed; previous_frame = g_frame;
#endif
    const std::shared_lock<std::shared_mutex> callback(g_upload_callbacks);
    if (g_upload_stopping.load()) return false;
    struct Replay { Replay(){t_video_replay=true;} ~Replay(){t_video_replay=false;} } replay;
    return render_video_vsr(context, [&]{draw(context);});
}
bool on_video_draw(reshade::api::command_list *commands, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance)
{
    return video_vsr_callback(commands,count,instances,[&](ID3D11DeviceContext *context){context->DrawInstanced(count,instances,first,first_instance);});
}
bool on_video_indexed(reshade::api::command_list *commands, uint32_t count, uint32_t instances, uint32_t first, int32_t base, uint32_t first_instance)
{
    return video_vsr_callback(commands,count,instances,[&](ID3D11DeviceContext *context){context->DrawIndexedInstanced(count,instances,first,base,first_instance);});
}
#endif
void start_video_vsr()
{
#ifdef ACS_VIDEO_SDK
    reshade::register_event<reshade::addon_event::draw>(on_video_draw);
    reshade::register_event<reshade::addon_event::draw_indexed>(on_video_indexed);
#endif
}
void unregister_video_vsr()
{
#ifdef ACS_VIDEO_SDK
    reshade::unregister_event<reshade::addon_event::draw>(on_video_draw);
    reshade::unregister_event<reshade::addon_event::draw_indexed>(on_video_indexed);
#endif
}
void stop_video_vsr()
{
#ifdef ACS_VIDEO_SDK
    drop_video_dlaa();
    if (g_video_feature) NVSDK_NGX_D3D11_ReleaseFeature(g_video_feature);
    g_video_feature = nullptr;
    if (g_video_params) NVSDK_NGX_D3D11_DestroyParameters(g_video_params);
    g_video_params = nullptr; drop_video_textures();
    release(g_video_vs); release(g_video_ps); release(g_video_raster); release(g_video_pack);
    release(g_video_sdr_ps); release(g_video_encode);
#endif
}
