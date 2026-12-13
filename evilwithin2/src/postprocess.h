// Output-resolution colour and bloom after SR; scene/depth/TAA history stay low-res.
// Only the checked post-TAA colour graph is redirected. UI/presentation stay native.
#pragma once
namespace postprocess {
struct Mirror {
    ID3D11Resource *source=nullptr;
    ID3D11Texture2D *texture=nullptr;
    ID3D11RenderTargetView *target=nullptr;
    std::unordered_map<unsigned,ID3D11ShaderResourceView*> views;
    uint64_t frame=0;
    size_t bytes=0;
    UINT original_width=0,original_height=0,width=0,height=0;
    bool bloom=false;
    void clear(){for(auto &[format,view]:views)release(view);views.clear();release(target);release(texture);release(source);}
};
std::mutex mutex;
std::unordered_map<ID3D11Resource*,Mirror> mirrors;
UINT input_width=0,input_height=0,output_width=0,output_height=0;
uint64_t frame=0;
size_t allocated=0;
sampling::Buffer camera;
ID3D11ComputeShader *patch_shader=nullptr;
ID3D11Buffer *parameters=nullptr;
struct Layout {int offset=-1,texsize=-1;unsigned reads=0;uint32_t hash=0;};
std::unordered_map<uint32_t,Layout> offsets;
ID3D11Texture2D *full_depth=nullptr;
ID3D11DepthStencilView *full_depth_view=nullptr;
ID3D11ShaderResourceView *depth_source=nullptr;
ID3D11Resource *depth_key=nullptr; // kept alive by depth_source
ID3D11VertexShader *depth_vertex=nullptr;
ID3D11PixelShader *depth_pixel=nullptr;
ID3D11DepthStencilState *depth_writer=nullptr;
uint64_t depth_frame=~0ull;
std::atomic<uint64_t> expanded{0};
constexpr char kPatchViewport[] = R"(
RWByteAddressBuffer Camera:register(u0);
cbuffer Parameters:register(b0){uint Offset;float ScaleX;float ScaleY;uint SizeOffset;uint2 TextureSize;uint2 Padding;};
[numthreads(1,1,1)]void main(uint3 id:SV_DispatchThreadID){
 if(Offset!=0xffffffff){float4 value=asfloat(Camera.Load4(Offset));value.zw*=float2(ScaleX,ScaleY);Camera.Store4(Offset,asuint(value));}
 if(SizeOffset!=0xffffffff)Camera.Store4(SizeOffset,asuint(float4(float2(TextureSize),1./float2(TextureSize))));
})";
constexpr char kExpandDepth[] = R"(
Texture2D<float> Depth:register(t0);
cbuffer Parameters:register(b0){float2 InverseOutputSize;float2 Padding;};
float main(float4 position:SV_Position):SV_Depth {
 uint w,h;Depth.GetDimensions(w,h);
 uint2 p=min(uint2(position.xy*InverseOutputSize*float2(w,h)),uint2(w-1,h-1));
 return Depth.Load(int3(p,0));
})";
// Volumetric light stays render size and follows the jittered depth, while the
// colour it is added to is reconstructed: upsample it without the jitter and
// average it over time. The history is limited to the nearby current samples,
// so it cannot trail further than one render pixel without motion vectors.
constexpr char kSmoothLight[] = R"(
Texture2D<float3> Light:register(t0);
Texture2D<float3> History:register(t1);
cbuffer Parameters:register(b0){float2 InverseOutputSize;float2 Jitter;float Keep;float3 Padding;};
float3 at(int2 p,int2 size){return Light.Load(int3(clamp(p,0,size-1),0));}
float4 main(float4 position:SV_Position):SV_Target {
 uint w,h;Light.GetDimensions(w,h);
 int2 size=int2(w,h);
 float2 render=position.xy*InverseOutputSize*float2(size)+Jitter;
 float2 t=render-.5;int2 corner=int2(floor(t));float2 f=t-corner;
 float3 current=lerp(lerp(at(corner,size),at(corner+int2(1,0),size),f.x),
  lerp(at(corner+int2(0,1),size),at(corner+int2(1,1),size),f.x),f.y);
 float3 lo=current,hi=current;
 for(int y=-1;y<=1;y++)for(int x=-1;x<=1;x++){float3 s=at(int2(floor(render))+int2(x,y),size);lo=min(lo,s);hi=max(hi,s);}
 float3 history=History.Load(int3(position.xy,0));
 return float4(lerp(current,clamp(history,lo,hi),Keep),1);
})";
// Set by the core each frame: the jitter of the scene, in render pixels.
float render_jitter[2]{};
bool smooth_volume_light=true; // F10 compares with this off.
ID3D11Texture2D *light_texture[2]{};
ID3D11RenderTargetView *light_target[2]{};
ID3D11ShaderResourceView *light_view[2]{};
ID3D11PixelShader *light_pixel=nullptr;
ID3D11SamplerState *light_sampler=nullptr;
unsigned light_index=0;
uint64_t light_frame=~0ull;
void release_light(){for(int i=0;i<2;i++){release(light_view[i]);release(light_target[i]);release(light_texture[i]);}release(light_pixel);release(light_sampler);light_frame=~0ull;}
ID3D11ShaderResourceView *smooth_light(ID3D11DeviceContext *ctx,ID3D11ShaderResourceView *original,ID3DDeviceContextState *clean){
 if(!original)return nullptr;
 ID3D11Resource *resource=nullptr;ID3D11Texture2D *texture=nullptr;
 original->GetResource(&resource);resource->QueryInterface(&texture);release(resource);D3D11_TEXTURE2D_DESC desc{};if(texture)texture->GetDesc(&desc);release(texture);
 if(desc.Width!=input_width||desc.Height!=input_height||desc.Format!=DXGI_FORMAT_R11G11B10_FLOAT||desc.SampleDesc.Count!=1)return nullptr;
 if(light_frame==frame)return light_view[light_index];
 // Haze is soft: half the output size costs a quarter as much.
 const UINT lw=(output_width+1)/2,lh=(output_height+1)/2;
 ID3D11Device *device=nullptr;ctx->GetDevice(&device);
 if(!light_texture[0]){
  const size_t bytes=size_t(lw)*lh*8*2;
  if(bytes<=256ull*1024*1024-allocated){
   D3D11_TEXTURE2D_DESC td{};td.Width=lw;td.Height=lh;td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;td.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;td.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
   bool okay=true;for(int i=0;i<2&&okay;i++)okay=SUCCEEDED(device->CreateTexture2D(&td,nullptr,&light_texture[i]))&&SUCCEEDED(device->CreateRenderTargetView(light_texture[i],nullptr,&light_target[i]))&&SUCCEEDED(device->CreateShaderResourceView(light_texture[i],nullptr,&light_view[i]));
   if(okay)allocated+=bytes;else release_light();
  }
 }
 ID3DBlob *code=nullptr,*errors=nullptr;
 if(!depth_vertex&&SUCCEEDED(D3DCompile(dlss::kVertex,strlen(dlss::kVertex),nullptr,nullptr,nullptr,"vs","vs_5_0",0,0,&code,&errors)))device->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&depth_vertex);release(code);release(errors);
 if(!light_pixel&&SUCCEEDED(D3DCompile(kSmoothLight,strlen(kSmoothLight),nullptr,nullptr,nullptr,"main","ps_5_0",0,0,&code,&errors)))device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&light_pixel);release(code);release(errors);
 if(!parameters){D3D11_BUFFER_DESC bd{};bd.ByteWidth=32;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;device->CreateBuffer(&bd,nullptr,&parameters);}
 release(device);
 if(!light_view[1]||!depth_vertex||!light_pixel||!parameters)return nullptr;
 dlss::Guard state(ctx,clean);if(!state)return nullptr;
 const float values[8]{1.f/lw,1.f/lh,render_jitter[0],render_jitter[1],light_frame+1==frame?.9f:0.f};ctx->UpdateSubresource(parameters,0,nullptr,values,0,0);
 const unsigned next=light_index^1;
 ID3D11ShaderResourceView *inputs[]{original,light_view[light_index]};
 ctx->OMSetRenderTargets(1,&light_target[next],nullptr);
 D3D11_VIEWPORT viewport{0,0,float(lw),float(lh),0,1};ctx->RSSetViewports(1,&viewport);
 ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);ctx->VSSetShader(depth_vertex,nullptr,0);ctx->PSSetShader(light_pixel,nullptr,0);
 ctx->PSSetConstantBuffers(0,1,&parameters);ctx->PSSetShaderResources(0,2,inputs);{const gpu_timer::Scope timed(ctx,gpu_timer::haze);ctx->Draw(3,0);}
 light_index=next;light_frame=frame;
 return light_view[next];
}
ID3D11DepthStencilView *expanded_depth(ID3D11DeviceContext *ctx,ID3D11DepthStencilView *original,ID3DDeviceContextState *clean){
 ID3D11Resource *resource=nullptr;ID3D11Texture2D *texture=nullptr;
 original->GetResource(&resource);resource->QueryInterface(&texture);D3D11_TEXTURE2D_DESC desc{};if(texture)texture->GetDesc(&desc);release(texture);
 if(desc.Width!=input_width||desc.Height!=input_height||desc.SampleDesc.Count!=1||desc.ArraySize!=1||desc.MipLevels!=1||
  (desc.Format!=DXGI_FORMAT_R32G8X24_TYPELESS&&desc.Format!=DXGI_FORMAT_R32_TYPELESS)){release(resource);return nullptr;}
 ID3D11Device *device=nullptr;ctx->GetDevice(&device);
 if(resource!=depth_key){
  release(depth_source);depth_key=nullptr;D3D11_SHADER_RESOURCE_VIEW_DESC vd{};vd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;vd.Texture2D.MipLevels=1;vd.Format=desc.Format==DXGI_FORMAT_R32G8X24_TYPELESS?DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:DXGI_FORMAT_R32_FLOAT;
  if(SUCCEEDED(device->CreateShaderResourceView(resource,&vd,&depth_source))){depth_key=resource;depth_frame=~0ull;}
 }
 release(resource);
 if(!full_depth){
  const size_t bytes=size_t(output_width)*output_height*4;
  if(bytes<=256ull*1024*1024-allocated){
   D3D11_TEXTURE2D_DESC td{};td.Width=output_width;td.Height=output_height;td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;td.Format=DXGI_FORMAT_R32_TYPELESS;td.BindFlags=D3D11_BIND_DEPTH_STENCIL;
   D3D11_DEPTH_STENCIL_VIEW_DESC vd{};vd.Format=DXGI_FORMAT_D32_FLOAT;vd.ViewDimension=D3D11_DSV_DIMENSION_TEXTURE2D;
   if(SUCCEEDED(device->CreateTexture2D(&td,nullptr,&full_depth))&&SUCCEEDED(device->CreateDepthStencilView(full_depth,&vd,&full_depth_view)))allocated+=bytes;
   else{release(full_depth_view);release(full_depth);}
  }
 }
 if(!depth_vertex||!depth_pixel){
  ID3DBlob *code=nullptr,*errors=nullptr;
  if(!depth_vertex&&SUCCEEDED(D3DCompile(dlss::kVertex,strlen(dlss::kVertex),nullptr,nullptr,nullptr,"vs","vs_5_0",0,0,&code,&errors)))device->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&depth_vertex);release(code);release(errors);
  if(!depth_pixel&&SUCCEEDED(D3DCompile(kExpandDepth,strlen(kExpandDepth),nullptr,nullptr,nullptr,"main","ps_5_0",0,0,&code,&errors)))device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&depth_pixel);release(code);release(errors);
 }
 if(!depth_writer){D3D11_DEPTH_STENCIL_DESC sd{};sd.DepthEnable=TRUE;sd.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;sd.DepthFunc=D3D11_COMPARISON_ALWAYS;sd.StencilReadMask=sd.StencilWriteMask=0xff;sd.FrontFace={D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_COMPARISON_ALWAYS};sd.BackFace=sd.FrontFace;device->CreateDepthStencilState(&sd,&depth_writer);}
 if(!parameters){D3D11_BUFFER_DESC bd{};bd.ByteWidth=32;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;device->CreateBuffer(&bd,nullptr,&parameters);}
 release(device);
 if(!depth_source||!full_depth_view||!depth_vertex||!depth_pixel||!depth_writer||!parameters)return nullptr;
 if(depth_frame!=frame){
  dlss::Guard state(ctx,clean);if(!state)return nullptr;
  const float values[]{1.f/output_width,1.f/output_height,0.f,0.f,0.f,0.f,0.f,0.f};ctx->UpdateSubresource(parameters,0,nullptr,values,0,0);
  ctx->OMSetRenderTargets(0,nullptr,full_depth_view);ctx->OMSetDepthStencilState(depth_writer,0);
  D3D11_VIEWPORT viewport{0,0,float(output_width),float(output_height),0,1};ctx->RSSetViewports(1,&viewport);
  ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);ctx->VSSetShader(depth_vertex,nullptr,0);ctx->PSSetShader(depth_pixel,nullptr,0);
  ctx->PSSetConstantBuffers(0,1,&parameters);ctx->PSSetShaderResources(0,1,&depth_source);{const gpu_timer::Scope timed(ctx,gpu_timer::depth);ctx->Draw(3,0);}depth_frame=frame;
 }
 return full_depth_view;
}
void reset_locked(){release(full_depth_view);release(full_depth);release(depth_source);release(depth_vertex);release(depth_pixel);release(depth_writer);release_light();depth_key=nullptr;depth_frame=~0ull;for(auto &[key,value]:mirrors)value.clear();mirrors.clear();allocated=0;camera.clear();release(parameters);release(patch_shader);offsets.clear();input_width=input_height=output_width=output_height=0;frame=0;}
void reset(){const std::lock_guard lock(mutex);reset_locked();}
Mirror *find(ID3D11Resource *resource){auto it=mirrors.find(resource);return it==mirrors.end()?nullptr:&it->second;}
Mirror *make(ID3D11DeviceContext *ctx,ID3D11Resource *resource,bool bloom=false){
 if(auto *known=find(resource))return known;
 ID3D11Texture2D *texture=nullptr;if(FAILED(resource->QueryInterface(&texture)))return nullptr;
 D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);release(texture);
 UINT ow=output_width,oh=output_height;
 // Only checked bloom draws may request the six native pyramid levels.
 if(bloom){
  if(desc.Format!=DXGI_FORMAT_R11G11B10_FLOAT)return nullptr;
  unsigned level=1;for(;level<=6;level++)if(desc.Width==(input_width>>level)&&desc.Height==(input_height>>level))break;
  if(level>6)return nullptr;ow=output_width>>level;oh=output_height>>level;
 }else if(desc.Width!=input_width||desc.Height!=input_height)return nullptr;
 if(!ow||!oh||desc.MipLevels!=1||desc.ArraySize!=1||desc.SampleDesc.Count!=1||
  (desc.Format!=DXGI_FORMAT_R11G11B10_FLOAT&&desc.Format!=DXGI_FORMAT_R16G16B16A16_FLOAT&&desc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM&&desc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB))return nullptr;
 const size_t bytes=size_t(ow)*oh*(desc.Format==DXGI_FORMAT_R16G16B16A16_FLOAT?8:4);
 if(mirrors.size()>=24||bytes>256ull*1024*1024-allocated)return nullptr;
 const UINT iw=desc.Width,ih=desc.Height;
 desc.Width=ow;desc.Height=oh;desc.Usage=D3D11_USAGE_DEFAULT;desc.CPUAccessFlags=desc.MiscFlags=0;desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
 ID3D11Device *device=nullptr;ctx->GetDevice(&device);Mirror value;
 bool okay=SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&value.texture))&&SUCCEEDED(device->CreateRenderTargetView(value.texture,nullptr,&value.target));release(device);
 if(!okay){value.clear();return nullptr;}
 value.original_width=iw;value.original_height=ih;value.width=ow;value.height=oh;value.bloom=bloom;
 resource->AddRef();value.source=resource;value.bytes=bytes;allocated+=bytes;
 return &mirrors.emplace(resource,std::move(value)).first->second;
}
ID3D11ShaderResourceView *view(ID3D11DeviceContext *ctx,Mirror &mirror,ID3D11ShaderResourceView *original){
 D3D11_SHADER_RESOURCE_VIEW_DESC desc{};original->GetDesc(&desc);
 if(desc.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D||desc.Texture2D.MostDetailedMip!=0||desc.Texture2D.MipLevels!=1)return nullptr;
 auto found=mirror.views.find(unsigned(desc.Format));if(found!=mirror.views.end())return found->second;
 ID3D11Device *device=nullptr;ctx->GetDevice(&device);ID3D11ShaderResourceView *result=nullptr;
 const auto hr=device->CreateShaderResourceView(mirror.texture,&desc,&result);release(device);
 if(FAILED(hr))return nullptr;mirror.views.emplace(unsigned(desc.Format),result);return result;
}
ID3D11RenderTargetView *begin(ID3D11DeviceContext *ctx,ID3D11RenderTargetView *original,UINT iw,UINT ih,UINT ow,UINT oh,uint64_t current_frame){
 const std::lock_guard lock(mutex);
 if(iw==ow&&ih==oh)return original;
 if(input_width!=iw||input_height!=ih||output_width!=ow||output_height!=oh){reset_locked();input_width=iw;input_height=ih;output_width=ow;output_height=oh;}
 frame=current_frame;ID3D11Resource *resource=nullptr;original->GetResource(&resource);auto *mirror=make(ctx,resource);release(resource);
 if(!mirror)return nullptr;mirror->frame=frame;return mirror->target;
}
Layout viewport_layout(ID3D11PixelShader *shader){
 std::vector<uint8_t> bytes;uint32_t hash=0;
 {const std::lock_guard lock(capture::g_host->metadata->mutex);auto it=capture::g_host->metadata->shaders.find(reinterpret_cast<uint64_t>(shader));if(it==capture::g_host->metadata->shaders.end())return {};hash=it->second.hash;auto known=offsets.find(hash);if(known!=offsets.end())return known->second;if(offsets.size()>=1024)return {};bytes=it->second.bytes;}
 ID3D11ShaderReflection *reflection=nullptr;Layout result;result.hash=hash;
 if(SUCCEEDED(D3DReflect(bytes.data(),bytes.size(),__uuidof(ID3D11ShaderReflection),reinterpret_cast<void**>(&reflection)))){
  D3D11_SHADER_DESC desc{};reflection->GetDesc(&desc);
  for(UINT i=0;i<desc.BoundResources;i++){D3D11_SHADER_INPUT_BIND_DESC binding{};if(SUCCEEDED(reflection->GetResourceBindingDesc(i,&binding))&&binding.Type==D3D_SIT_TEXTURE)for(UINT slot=binding.BindPoint;slot<16&&slot<binding.BindPoint+binding.BindCount;slot++)result.reads|=1u<<slot;}
  // The final colour/noise pass (7301aac6) calls the same pixel-to-UV
  // transform positiontoviewtexture. Missing it leaves reduced-size UV steps
  // on an expanded viewport, cropping/stretching SR before presentation.
  for(UINT cb=0;cb<desc.ConstantBuffers;cb++){auto *block=reflection->GetConstantBufferByIndex(cb);D3D11_SHADER_BUFFER_DESC bd{};block->GetDesc(&bd);D3D11_SHADER_INPUT_BIND_DESC binding{};if(FAILED(reflection->GetResourceBindingDescByName(bd.Name,&binding))||binding.BindPoint!=0)continue;for(const char *name:{"renderpositiontoviewtexture","positiontoviewtexture"}){D3D11_SHADER_VARIABLE_DESC variable{};if(SUCCEEDED(block->GetVariableByName(name)->GetDesc(&variable))&&variable.Size==16&&(variable.uFlags&D3D_SVF_USED))result.offset=int(variable.StartOffset);}
   if(hash==0x92f9235e||hash==0x443747c6||hash==0xd0f530bf){D3D11_SHADER_VARIABLE_DESC variable{};if(SUCCEEDED(block->GetVariableByName("texsize")->GetDesc(&variable))&&variable.Size==16&&(variable.uFlags&D3D_SVF_USED))result.texsize=int(variable.StartOffset);}}
  release(reflection);
 }
 offsets.emplace(hash,result);return result;
}
struct Guard {
 std::unique_lock<std::mutex> lock{mutex,std::defer_lock};
 ID3D11DeviceContext *ctx=nullptr;ID3D11DeviceContext1 *ctx1=nullptr;
 ID3D11ShaderResourceView *original_views[16]{};bool views_changed=false,target_changed=false,cb_changed=false;
 ID3D11RenderTargetView *original_target=nullptr;ID3D11DepthStencilView *original_depth=nullptr;ID3D11Buffer *original_cb=nullptr;UINT first=0,count=0;
 D3D11_VIEWPORT viewport{};D3D11_RECT scissors[16]{};UINT scissor_count=16;bool scissor_changed=false;
 ID3D11SamplerState *original_sampler=nullptr;bool sampler_changed=false;
 int timed=-1; // GPU time of one full-size post draw
 void use_light_sampler(){
  if(!light_sampler){D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;ID3D11Device *device=nullptr;ctx->GetDevice(&device);device->CreateSamplerState(&sd,&light_sampler);device->Release();}
  if(light_sampler){ctx->PSGetSamplers(5,1,&original_sampler);ctx->PSSetSamplers(5,1,&light_sampler);sampler_changed=true;}
 }
 explicit Guard(ID3D11DeviceContext *context,uint64_t current_frame,ID3DDeviceContextState *clean):ctx(context){
  if(!clean||!current_frame||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
  lock.lock();if(current_frame!=frame||!input_width)return;
  ID3D11PixelShader *ps=nullptr;ctx->PSGetShader(&ps,nullptr,nullptr);const auto layout=viewport_layout(ps);release(ps);
  ctx->PSGetShaderResources(0,16,original_views);ID3D11ShaderResourceView *replacements[16]{};bool consumes_colour=false;
  for(unsigned i=0;i<16;i++){replacements[i]=original_views[i];ID3D11Resource *resource=nullptr;if(original_views[i])original_views[i]->GetResource(&resource);auto *mirror=find(resource);release(resource);if((layout.reads&(1u<<i))&&mirror&&(mirror->frame==frame||(layout.hash==0xd0f530bf&&i==3&&mirror->bloom&&mirror->frame&&mirror->frame+1==frame))){if(auto *replacement=view(ctx,*mirror,original_views[i])){replacements[i]=replacement;consumes_colour=true;}}}
  if(!consumes_colour)return;
  if(smooth_volume_light&&layout.hash==0x6003b880)if(auto *light=smooth_light(ctx,original_views[5],clean)){replacements[5]=light;use_light_sampler();}
  // Bloom history is the sole previous-frame exception above; scene TAA
  // history and unrelated stale bindings must keep their native resources.
  const bool bloom_pass=layout.hash==0x92f9235e||layout.hash==0x443747c6||layout.hash==0xdeacb90d||layout.hash==0xd0f530bf;
  UINT source_width=0,source_height=0;
  if(layout.texsize>=0){ID3D11Resource *source=nullptr;const unsigned slot=layout.hash==0xd0f530bf?2:0;if(original_views[slot])original_views[slot]->GetResource(&source);auto *mirror=find(source);release(source);if(mirror&&mirror->frame==frame){source_width=mirror->width;source_height=mirror->height;}}
  ID3D11RenderTargetView *targets[2]{};ID3D11DepthStencilView *depth=nullptr;ctx->OMGetRenderTargets(2,targets,&depth);
  ID3D11Resource *resource=nullptr;if(targets[0])targets[0]->GetResource(&resource);UINT n=1;ctx->RSGetViewports(&n,&viewport);
  Mirror *destination=nullptr;ID3D11DepthStencilView *replacement_depth=nullptr;
  bool supported_depth=!depth;
  if(depth){ID3D11DepthStencilState *state=nullptr;UINT reference=0;ctx->OMGetDepthStencilState(&state,&reference);D3D11_DEPTH_STENCIL_DESC desc{};if(state)state->GetDesc(&desc);else{desc.DepthEnable=TRUE;desc.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;}release(state);
   supported_depth=!desc.StencilEnable&&(!desc.DepthEnable||desc.DepthWriteMask==D3D11_DEPTH_WRITE_MASK_ZERO);
   if(supported_depth&&desc.DepthEnable&&desc.DepthFunc!=D3D11_COMPARISON_ALWAYS){replacement_depth=expanded_depth(ctx,depth,clean);supported_depth=replacement_depth!=nullptr;}
  }
  if(targets[0]&&!targets[1]&&supported_depth&&n==1&&viewport.TopLeftX==0&&viewport.TopLeftY==0){
   if(viewport.Width>=input_width&&viewport.Width<=input_width+1&&viewport.Height>=input_height&&viewport.Height<=input_height+1)destination=make(ctx,resource);
   else if(bloom_pass&&!depth){auto *candidate=make(ctx,resource,true);if(candidate&&viewport.Width==candidate->original_width&&viewport.Height==candidate->original_height)destination=candidate;}
  }
  release(resource);release(targets[1]);original_depth=depth;depth=nullptr;
  if(destination){
   const int offset=layout.offset,texsize=source_width&&source_height?layout.texsize:-1;
   if(offset>=0||texsize>=0){
    if(FAILED(ctx->QueryInterface(&ctx1))){release(targets[0]);return;}
    ctx1->PSGetConstantBuffers1(0,1,&original_cb,&first,&count);D3D11_BUFFER_DESC desc{};if(original_cb)original_cb->GetDesc(&desc);
    const UINT position=offset>=0?UINT(offset)+first*16:~0u,size_position=texsize>=0?UINT(texsize)+first*16:~0u;
    auto in_range=[&](UINT p){return p==~0u||(p<=desc.ByteWidth&&desc.ByteWidth-p>=16);};
    if(!original_cb||desc.ByteWidth>65536||!in_range(position)||!in_range(size_position)){release(targets[0]);return;}
    ID3D11Device *device=nullptr;ctx->GetDevice(&device);
    if(!patch_shader){ID3DBlob *code=nullptr,*errors=nullptr;const auto hr=D3DCompile(kPatchViewport,strlen(kPatchViewport),nullptr,nullptr,nullptr,"main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);if(SUCCEEDED(hr))device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&patch_shader);release(code);release(errors);}
    if(!parameters){D3D11_BUFFER_DESC bd{};bd.ByteWidth=32;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;device->CreateBuffer(&bd,nullptr,&parameters);}
    bool ready=patch_shader&&parameters&&camera.ensure(device,desc.ByteWidth);release(device);
    if(!ready){release(targets[0]);return;}
    struct Values{UINT offset;float x,y;UINT size_offset,width,height,padding[2];}values{position,float(destination->original_width)/destination->width,float(destination->original_height)/destination->height,size_position,source_width,source_height,{}};
    {dlss::Guard state(ctx,clean);if(!state){release(targets[0]);return;}ctx->UpdateSubresource(parameters,0,nullptr,&values,0,0);ctx->CopyResource(camera.raw,original_cb);ctx->CSSetShader(patch_shader,nullptr,0);ctx->CSSetConstantBuffers(0,1,&parameters);ctx->CSSetUnorderedAccessViews(0,1,&camera.view,nullptr);ctx->Dispatch(1,1,1);ctx->ClearState();ctx->CopyResource(camera.copy,camera.raw);}
    ctx1->PSSetConstantBuffers1(0,1,&camera.copy,&first,&count);cb_changed=true;
   }
   ID3D11RasterizerState *rasterizer=nullptr;ctx->RSGetState(&rasterizer);D3D11_RASTERIZER_DESC raster{};if(rasterizer)rasterizer->GetDesc(&raster);release(rasterizer);
   if(raster.ScissorEnable){ctx->RSGetScissorRects(&scissor_count,scissors);if(scissor_count&&scissor_count<=16){D3D11_RECT adjusted[16]{};for(UINT i=0;i<scissor_count;i++){adjusted[i].left=LONG(std::floor(double(scissors[i].left)*destination->width/destination->original_width));adjusted[i].top=LONG(std::floor(double(scissors[i].top)*destination->height/destination->original_height));adjusted[i].right=LONG(std::ceil(double(scissors[i].right)*destination->width/destination->original_width));adjusted[i].bottom=LONG(std::ceil(double(scissors[i].bottom)*destination->height/destination->original_height));}ctx->RSSetScissorRects(scissor_count,adjusted);scissor_changed=true;}}
   original_target=targets[0];targets[0]=nullptr;auto adjusted=viewport;adjusted.Width=float(destination->width)+(viewport.Width-destination->original_width);adjusted.Height=float(destination->height)+(viewport.Height-destination->original_height);ctx->RSSetViewports(1,&adjusted);ctx->OMSetRenderTargets(1,&destination->target,replacement_depth);destination->frame=frame;target_changed=true;++expanded;timed=gpu_timer::begin(ctx,gpu_timer::post);
  }
  release(targets[0]);ctx->PSSetShaderResources(0,16,replacements);views_changed=true;
 }
 explicit operator bool()const{return views_changed||target_changed||cb_changed;}
 ~Guard(){gpu_timer::end(ctx,timed);if(sampler_changed){ctx->PSSetSamplers(5,1,&original_sampler);release(original_sampler);}if(scissor_changed)ctx->RSSetScissorRects(scissor_count,scissors);if(views_changed)ctx->PSSetShaderResources(0,16,original_views);if(cb_changed)ctx1->PSSetConstantBuffers1(0,1,&original_cb,&first,&count);if(target_changed){ctx->OMSetRenderTargets(1,&original_target,original_depth);ctx->RSSetViewports(1,&viewport);}for(auto *v:original_views)if(v)v->Release();release(original_cb);release(original_target);release(original_depth);release(ctx1);}
};
}
