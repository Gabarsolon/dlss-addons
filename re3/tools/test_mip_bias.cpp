// Offline D3D11 checks. Uses generated shaders and textures, never game assets.
#define ImTextureID ImU64
#include "../src/host.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <reshade.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "../src/mip_policy.h"
#include "../src/mip_split.h"
#include "../src/mip_bias.h"
#include "../src/mip_runtime.h"

void check(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
template<class T> void drop(T *&p) { if (p) p->Release(); p = nullptr; }
std::string disassemble(const void *data, size_t size) {
    ID3DBlob *blob = nullptr;
    check(SUCCEEDED(D3DDisassemble(data, size, 0, nullptr, &blob)), "disassemble");
    std::string text(static_cast<const char *>(blob->GetBufferPointer()), blob->GetBufferSize());
    drop(blob); return text;
}
mip::Plan compile(const char *source) {
    ID3DBlob *code = nullptr, *errors = nullptr;
    const auto hr = D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &code, &errors);
    if (FAILED(hr) && errors) fprintf(stderr, "%s\n", static_cast<const char *>(errors->GetBufferPointer()));
    drop(errors); check(SUCCEEDED(hr), "compile");
    const auto plan = mip::analyze(disassemble(code->GetBufferPointer(), code->GetBufferSize()));
    std::vector<uint32_t> hashed(code->GetBufferSize()/4);
    std::memcpy(hashed.data(),code->GetBufferPointer(),code->GetBufferSize());
    check(mip::rehash(hashed) && !std::memcmp(hashed.data(),code->GetBufferPointer(),code->GetBufferSize()), "DXBC retail checksum");
    drop(code); return plan;
}
int main(int argc, char **argv) try {
    if (argc == 2) {
        unsigned total = 0, valid = 0, eligible = 0, mixed = 0;
        unsigned split_count=0;
        ID3D11Device *validation_device=nullptr;
        check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&validation_device,nullptr,nullptr)), "shader validation device");
        const auto start = std::chrono::steady_clock::now();
        for (const auto &file : std::filesystem::directory_iterator(argv[1])) {
            const auto name = file.path().filename().string();
            if (name.rfind("ps_", 0) || file.path().extension() != ".cso") continue;
            std::ifstream input(file.path(), std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(input)), {});
            const auto plan = mip::analyze(disassemble(bytes.data(), bytes.size()));
            std::vector<uint32_t> hashed(bytes.size()/4); std::memcpy(hashed.data(),bytes.data(),bytes.size());
            check(mip::rehash(hashed) && !std::memcmp(hashed.data(),bytes.data(),bytes.size()), "captured checksum");
            const auto split=mip::split_material_reads(bytes.data(),bytes.size());
            if (!split.bytes.empty()) {
                ID3D11PixelShader *rewritten=nullptr;
                check(SUCCEEDED(validation_device->CreatePixelShader(split.bytes.data(),split.bytes.size()*4,nullptr,&rewritten)), "captured rewritten shader validation");
                rewritten->Release(); ++split_count;
            }
            ++total; valid += plan.valid;
            std::bitset<128> all; all.set();
            bool safe = false, shared = false;
            for (unsigned s = 0; s < 16; ++s) {
                safe |= plan.allows(s, all);
                shared |= plan.blocked[s] && plan.textures[s].count() > 1;
            }
            eligible += safe; mixed += shared;
        }
        printf("Captured pixel shaders %u, parsed %u, with eligible samplers %u, with shared excluded samplers %u, %.1f ms\n",
            total, valid, eligible, mixed, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()-start).count());
        printf("Rewritten and driver-validated %u named material shaders\n",split_count);
        validation_device->Release();
        return 0;
    }
    const auto material = compile("Texture2D t:register(t0); SamplerState s:register(s0); float4 main(float2 uv:TEXCOORD):SV_Target{return t.Sample(s,uv);}");
    const auto lod = compile("Texture2D t:register(t0); SamplerState s:register(s0); float4 main(float2 uv:TEXCOORD):SV_Target{return t.SampleLevel(s,uv,2);}");
    const auto mixed = compile("Texture2D t:register(t0); TextureCube c:register(t1); SamplerState s:register(s0); float4 main(float2 uv:TEXCOORD):SV_Target{return t.Sample(s,uv)+c.SampleLevel(s,float3(uv,1),2);}");
    const auto separate = compile("Texture2D t:register(t0); TextureCube c:register(t1); SamplerState s:register(s0); SamplerState r:register(s1); float4 main(float2 uv:TEXCOORD):SV_Target{return t.Sample(s,uv)+c.SampleLevel(r,float3(uv,1),2);}");
    std::bitset<128> all; all.set();
    check(material.allows(0, all), "implicit material sample");
    check(!lod.allows(0, all), "explicit LOD excluded");
    check(!mixed.allows(0, all), "shared cube sampler excluded");
    check(separate.allows(0, all) && !separate.allows(1, all), "independent material and reflection samplers");
    check(!mip::Plan{}.allows(0, all), "unknown shader excluded");
    check(!mip::analyze("ps_5_0\nsample r0, r1, t[r2.x], s0\n").valid, "dynamic indexing excluded");
    check(!mip::analyze("ps_5_0\nsample r0, r1, t128, s0\n").valid, "invalid resource excluded");
    check(!mip::analyze("ps_5_0\nsample r0, r1, t0, s16\n").valid, "invalid sampler excluded");
    check(!mip::analyze("cs_5_0").valid, "non-pixel stage excluded");
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &ctx)), "WARP device");
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_ANISOTROPIC; sd.MaxAnisotropy = 16;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11SamplerState *original = nullptr;
    check(SUCCEEDED(device->CreateSamplerState(&sd, &original)), "anisotropic sampler");
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = 8; td.MipLevels = 4; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D *texture = nullptr, *render = nullptr;
    ID3D11ShaderResourceView *view = nullptr, *screen = nullptr;
    check(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &texture)), "material texture");
    check(SUCCEEDED(device->CreateShaderResourceView(texture, nullptr, &view)), "material SRV");
    td.BindFlags |= D3D11_BIND_RENDER_TARGET;
    check(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &render)), "render texture");
    check(SUCCEEDED(device->CreateShaderResourceView(render, nullptr, &screen)), "render SRV");
    check(mip::Cache::material_view(view) && !mip::Cache::material_view(screen), "render targets excluded");
    mip::Cache cache;
    cache.set(-1.5f, 3);
    auto expect = [&](float bias, const char *why) {
        ID3D11SamplerState *actual = nullptr;
        ctx->PSGetSamplers(0, 1, &actual);
        D3D11_SAMPLER_DESC desc{};
        check(actual != nullptr, why); actual->GetDesc(&desc); drop(actual);
        check(std::fabs(desc.MipLODBias - bias) < 0.0001f, why);
    };
    const reshade::api::sampler binding{reinterpret_cast<uint64_t>(original)};
    ctx->PSSetShaderResources(0, 1, &view);
    ctx->PSSetSamplers(0, 1, &original);
    cache.bound(ctx, 0, 1, &binding, material);
    expect(-1.5f, "material gets bias");
    cache.changed(ctx, mixed);
    expect(0, "shader transition restores sampler without sampler rebind");
    cache.changed(ctx, separate);
    expect(-1.5f, "material restored beside separate reflection sampler");
    ctx->PSSetShaderResources(0, 1, &screen);
    cache.changed(ctx, material);
    expect(0, "resource transition restores sampler without shader rebind");
    ctx->PSSetShaderResources(0, 1, &view);
    cache.changed(ctx, material); expect(-1.5f, "material resource restored");
    cache.set(0, 3); cache.changed(ctx, material); expect(0, "disabled restores sampler");
    cache.set(-0.75f, 3); cache.changed(ctx, material); expect(-0.75f, "bias change updates existing bindings");
    cache.set(-1.5f, 2); cache.changed(ctx, material); expect(0, "legacy trilinear excludes anisotropic");
    cache.set(-1.5f, 0); cache.changed(ctx, mixed); expect(-1.5f, "legacy all remains available");
    cache.set(-1.5f, 3); cache.changed(ctx, mixed); expect(0, "switching from all restores reflection sampler");
    cache.changed(ctx, material); expect(-1.5f, "selective active before unload");
    cache.clear(); expect(0, "unload restores original sampler");
    cache.changed(ctx, material); expect(-1.5f, "new core can recover game samplers");
    ID3D11SamplerState *retained_variant = nullptr;
    ctx->PSGetSamplers(0, 1, &retained_variant);
    cache.set(0, 3); cache.changed(ctx, material); expect(0, "bias disabled before cached state returns");
    ctx->PSSetSamplers(0, 1, &retained_variant);
    cache.changed(ctx, material); expect(0, "cached biased sampler restored after disable");
    ctx->PSSetSamplers(0, 1, &retained_variant);
    reshade::api::sampler retained_binding{reinterpret_cast<uint64_t>(retained_variant)};
    cache.bound(ctx, 0, 1, &retained_binding, material);
    expect(0, "cached biased sampler passed through descriptor callback");
    cache.set(-0.75f, 3);
    cache.changed(ctx, material); expect(-0.75f, "new strength after cached variant returns");
    ctx->PSSetSamplers(0, 1, &retained_variant);
    cache.changed(ctx, material); expect(-0.75f, "old strength cannot accumulate bias");
    drop(retained_variant);
    cache.set(-1.5f, 3); cache.changed(ctx, material);
    // Render both kinds of texture in one pixel. Distinct mip colours expose
    // the selected level without relying on sampler descriptors alone.
    for (UINT mip = 0; mip < 4; ++mip) {
        const UINT edge = 8 >> mip;
        std::vector<unsigned char> colour(edge * edge * 4, static_cast<unsigned char>(mip * 64));
        ctx->UpdateSubresource(texture, mip, nullptr, colour.data(), edge * 4, 0);
        ctx->UpdateSubresource(render, mip, nullptr, colour.data(), edge * 4, 0);
    }
    auto program = [](const char *source, const char *profile) {
        ID3DBlob *code = nullptr;
        check(SUCCEEDED(D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, "main", profile, 0, 0, &code, nullptr)), "render test shader");
        return code;
    };
    auto *vs_code = program("struct O{float4 p:SV_Position;float2 uv:TEXCOORD;};O main(uint id:SV_VertexID){O o;float2 p=float2((id<<1)&2,id&2);o.p=float4(p*float2(2,-2)+float2(-1,1),0,1);o.uv=p;return o;}", "vs_5_0");
    auto *ps_code = program("Texture2D AlphaTranslucentOcclusionSSSMap:register(t0);Texture2D SpecularMap:register(t1);SamplerState s:register(s0);float4 main(float4 p:SV_Position,float2 uv:TEXCOORD):SV_Target{float2 coord=uv+float2(.01,.02);float4 c=AlphaTranslucentOcclusionSSSMap.Sample(s,coord);[branch]if(c.r>.3){discard;}return float4(c.r,c.a,SpecularMap.Sample(s,coord).r,1);}", "ps_5_0");
    check(disassemble(ps_code->GetBufferPointer(),ps_code->GetBufferSize()).find("if_nz")!=std::string::npos, "branch-based discard regression");
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11PixelShader *unmodified_ps=nullptr;
    check(SUCCEEDED(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), nullptr, &vs)), "test vertex shader");
    const auto split=mip::split_material_reads(ps_code->GetBufferPointer(),ps_code->GetBufferSize());
    check(!split.bytes.empty() && split.source[15]==0 && split.plan.textures[15][0] && !split.plan.textures[15][1], "split shared material and normal sampler");
    check(SUCCEEDED(device->CreatePixelShader(split.bytes.data(), split.bytes.size()*4, nullptr, &ps)), "rewritten pixel shader validation");
    {
        // Opaque material (no discard): colour maps take a biased fork in place, the normal map only in its red/green; BaseMetalMap and other maps stay native.
        auto *opaque_code = program("Texture2D BaseColorMap:register(t0);Texture2D NormalRoughnessMap:register(t1);Texture2D BaseMetalMap:register(t2);SamplerState s:register(s0);float4 main(float4 p:SV_Position,float2 uv:TEXCOORD):SV_Target{return BaseColorMap.Sample(s,uv)+NormalRoughnessMap.Sample(s,uv)+BaseMetalMap.Sample(s,uv);}", "ps_5_0");
        const auto opaque=mip::split_material_reads(opaque_code->GetBufferPointer(),opaque_code->GetBufferSize());
        check(!opaque.bytes.empty() && opaque.source[15]==0 && opaque.plan.textures[15][0] && opaque.plan.textures[15][1] &&
            !opaque.plan.textures[15][2] && opaque.plan.blocked[0], "opaque colour and normal maps use biased fork");
        ID3D11PixelShader *opaque_ps=nullptr;
        check(SUCCEEDED(device->CreatePixelShader(opaque.bytes.data(),opaque.bytes.size()*4,nullptr,&opaque_ps)), "opaque rewritten shader validation");
        const auto text=disassemble(opaque.bytes.data(),opaque.bytes.size()*4);
        check(text.find("t0.xyzw, s15")!=std::string::npos && text.find("t1.xyzw, s15")!=std::string::npos &&
            text.find("t1.xyzw, s0")!=std::string::npos && text.find("t2.xyzw, s0")!=std::string::npos && text.find("t2.xyzw, s15")==std::string::npos,
            "opaque colour redirected in place, normal map sampled native and biased");
        check(text.find("mov r")!=std::string::npos && text.find(".xy, r")!=std::string::npos, "normal channels copied from the biased sample");
        // World material: the shader starts by normalising the world normal, so the biased
        // normal is blended in by orientation (walls take it, floors keep native normals).
        auto *wall_code = program("Texture2D NormalRoughnessMap:register(t0);Texture2D BaseMetalMap:register(t1);SamplerState s:register(s0);float4 main(float4 p:SV_Position,float3 n:INTERPOLATOR0,float2 uv:TEXCOORD):SV_Target{float3 m=normalize(n);float4 t=NormalRoughnessMap.Sample(s,uv);float4 b=BaseMetalMap.Sample(s,uv);return float4(m*t.xyz+b.xyz,t.w*b.w);}", "ps_5_0");
        const auto wall=mip::split_material_reads(wall_code->GetBufferPointer(),wall_code->GetBufferSize());
        ID3D11PixelShader *wall_ps=nullptr;
        check(!wall.bytes.empty() && SUCCEEDED(device->CreatePixelShader(wall.bytes.data(),wall.bytes.size()*4,nullptr,&wall_ps)), "orientation-gated shader validation");
        const auto wall_text=disassemble(wall.bytes.data(),wall.bytes.size()*4);
        check(wall_text.find("mad_sat r")!=std::string::npos && wall_text.find("|v1.y|")!=std::string::npos && wall_text.find(", -r")!=std::string::npos && wall_text.find("t1.xyzw, s15")==std::string::npos,
            "biased normal blended in by orientation; BaseMetalMap stays native");
        if (wall_ps) wall_ps->Release();
        wall_code->Release();
        opaque_ps->Release(); opaque_code->Release();
        // Rain-wet surface: its normals stay native so wet reflections are not broken up.
        auto *wet_code = program("Texture2D NormalRoughnessMap:register(t0);Texture2D WetFloor_Mask:register(t1);SamplerState s:register(s0);float4 main(float4 p:SV_Position,float2 uv:TEXCOORD):SV_Target{return NormalRoughnessMap.Sample(s,uv)+WetFloor_Mask.Sample(s,uv);}", "ps_5_0");
        check(mip::split_material_reads(wet_code->GetBufferPointer(),wet_code->GetBufferSize()).bytes.empty(), "wet surface normals stay native");
        wet_code->Release();
    }
    const auto both = split.plan;
    check(SUCCEEDED(device->CreatePixelShader(ps_code->GetBufferPointer(),ps_code->GetBufferSize(),nullptr,&unmodified_ps)), "original material shader");
    re3::Metadata metadata;
    re3::Shader identity; identity.stage=2; identity.hash=0x12345678;
    const auto *code_bytes=static_cast<const uint8_t *>(ps_code->GetBufferPointer());
    identity.bytes.assign(code_bytes,code_bytes+ps_code->GetBufferSize());
    metadata.shaders[reinterpret_cast<uint64_t>(unmodified_ps)]=std::move(identity);
    drop(vs_code); drop(ps_code);
    D3D11_TEXTURE2D_DESC output_desc{};
    output_desc.Width = output_desc.Height = 2; output_desc.MipLevels = output_desc.ArraySize = 1;
    output_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; output_desc.SampleDesc.Count = 1;
    output_desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *output = nullptr, *readback = nullptr;
    ID3D11RenderTargetView *rt = nullptr;
    check(SUCCEEDED(device->CreateTexture2D(&output_desc, nullptr, &output)), "test output");
    check(SUCCEEDED(device->CreateRenderTargetView(output, nullptr, &rt)), "test output view");
    output_desc.BindFlags = 0; output_desc.Usage = D3D11_USAGE_STAGING; output_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(SUCCEEDED(device->CreateTexture2D(&output_desc, nullptr, &readback)), "test readback");
    ID3D11ShaderResourceView *inputs[] = {view, view};
    ID3D11SamplerState *alpha_bilinear=nullptr;
    auto alpha_desc=sd; alpha_desc.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT; alpha_desc.MaxAnisotropy=1;
    check(SUCCEEDED(device->CreateSamplerState(&alpha_desc,&alpha_bilinear)), "bilinear alpha sampler");
    ID3D11SamplerState *sampler_states[] = {alpha_bilinear, alpha_bilinear};
    const reshade::api::sampler alpha_binding{reinterpret_cast<uint64_t>(alpha_bilinear)};
    reshade::api::sampler bindings[] = {alpha_binding, alpha_binding};
    ctx->PSSetShaderResources(0, 2, inputs);
    ctx->PSSetSamplers(0, 2, sampler_states);
    cache.set_aliases(ctx,split.source);
    cache.bound(ctx, 0, 2, bindings, both);
    ctx->VSSetShader(vs, nullptr, 0); ctx->PSSetShader(ps, nullptr, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D11_VIEWPORT viewport{0, 0, 2, 2, 0, 1};
    ctx->RSSetViewports(1, &viewport); ctx->OMSetRenderTargets(1, &rt, nullptr);
    const float clear[4]{};
    ctx->ClearRenderTargetView(rt,clear);
    ctx->PSSetShader(unmodified_ps,nullptr,0); ctx->Draw(3,0); ctx->CopyResource(readback,output);
    D3D11_MAPPED_SUBRESOURCE native{};
    check(SUCCEEDED(ctx->Map(readback,0,D3D11_MAP_READ,0,&native)), "native coverage map");
    const float native_pixel=static_cast<float *>(native.pData)[0];ctx->Unmap(readback,0);
    check(native_pixel==0, "native mip fails alpha threshold");
    ctx->PSSetShader(ps,nullptr,0);
    ctx->Draw(3, 0); ctx->CopyResource(readback, output);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check(SUCCEEDED(ctx->Map(readback, 0, D3D11_MAP_READ, 0, &mapped)), "render test map");
    const float material_value = static_cast<float *>(mapped.pData)[0];
    const float reflection_value = static_cast<float *>(mapped.pData)[1];
    const float normal_value = static_cast<float *>(mapped.pData)[2];
    ctx->Unmap(readback, 0);
    printf("Finer alpha test retained a pixel with native material %.4f and lighting %.4f\n", material_value, reflection_value);
    check(std::fabs(material_value-reflection_value)<0.0001f && std::fabs(reflection_value - 128.0f / 255.0f) < 0.02f, "finer alpha coverage retains native material shading");
    check(std::fabs(normal_value-reflection_value)<0.0001f && mip::detail_channels("BaseMetalMap")==0, "packed lighting and normal sampling preserved");
    const auto refresh_start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < 10000; ++i) cache.changed(ctx, both);
    printf("Selective refresh CPU %.3f us per call in this two-texture WARP test\n",
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - refresh_start).count() / 10000);
    cache.clear();
    mip::ShaderEdits edits;
    ctx->PSSetShader(unmodified_ps,nullptr,0);
    const auto runtime_plan=edits.select(ctx,metadata,cache,true);
    check(runtime_plan.valid && runtime_plan.textures[15][0], "runtime shader selection");
    cache.changed(ctx,runtime_plan);
    ID3D11PixelShader *selected=nullptr;
    ctx->PSGetShader(&selected,nullptr,nullptr);
    check(selected && selected!=unmodified_ps && metadata.shaders.at(reinterpret_cast<uint64_t>(selected)).hash==0x12345678, "edited shader preserves pass identity");
    drop(selected);
    edits.select(ctx,metadata,cache,false);
    ctx->PSGetShader(&selected,nullptr,nullptr);
    check(selected==unmodified_ps, "runtime disable restores original shader"); drop(selected);
    edits.select(ctx,metadata,cache,true);
    edits.clear(); cache.clear();
    ctx->PSGetShader(&selected,nullptr,nullptr);
    check(selected==unmodified_ps, "runtime unload restores original shader"); drop(selected);
    cache.changed(ctx, material);
    ctx->ClearState();
    cache.changed(ctx, material);
    ID3D11SamplerState *after_reset = nullptr;
    ctx->PSGetSamplers(0, 1, &after_reset);
    check(after_reset == nullptr, "ClearState does not resurrect old samplers");
    cache.forget(ctx);
    cache.clear(); check(cache.contexts.empty(), "context reset discards tracked state");
    ID3D11DeviceContext *deferred = nullptr;
    check(SUCCEEDED(device->CreateDeferredContext(0, &deferred)), "deferred context");
    deferred->PSSetShaderResources(0, 1, &view);
    deferred->PSSetSamplers(0, 1, &original);
    cache.bound(deferred, 0, 1, &binding, material);
    ID3D11SamplerState *deferred_sampler = nullptr;
    deferred->PSGetSamplers(0, 1, &deferred_sampler);
    D3D11_SAMPLER_DESC deferred_desc{};
    check(deferred_sampler != nullptr, "deferred sampler query");
    deferred_sampler->GetDesc(&deferred_desc); drop(deferred_sampler);
    check(std::fabs(deferred_desc.MipLODBias + 1.5f) < 0.0001f, "deferred material bias");
    ID3D11CommandList *commands = nullptr;
    check(SUCCEEDED(deferred->FinishCommandList(TRUE, &commands)), "finish retaining deferred state");
    cache.changed(deferred, material);
    deferred->PSGetSamplers(0, 1, &deferred_sampler);
    check(deferred_sampler != nullptr, "FinishCommandList TRUE retains sampler");
    deferred_sampler->GetDesc(&deferred_desc); drop(deferred_sampler);
    check(std::fabs(deferred_desc.MipLODBias + 1.5f) < 0.0001f, "retained deferred bias");
    ctx->ExecuteCommandList(commands, FALSE); drop(commands);
    cache.changed(ctx, material);
    ctx->PSGetSamplers(0, 1, &after_reset);
    check(after_reset == nullptr, "command playback reset does not resurrect samplers");
    check(SUCCEEDED(deferred->FinishCommandList(FALSE, &commands)), "finish resetting deferred state");
    drop(commands);
    cache.changed(deferred, material);
    deferred->PSGetSamplers(0, 1, &deferred_sampler);
    check(deferred_sampler == nullptr, "FinishCommandList FALSE resets sampler");
    cache.forget(deferred); deferred->ClearState(); drop(deferred);
    cache.clear();
    drop(vs); drop(ps); drop(unmodified_ps); drop(alpha_bilinear); drop(rt); drop(output); drop(readback);
    drop(view); drop(screen); drop(texture); drop(render); drop(original); drop(ctx);
    const auto references = device->Release();
    check(references == 0, "COM references released");
    puts("PASS shader policy, resource exclusions, binding order, mode changes, disable, unload, reset, deferred command lists and COM lifetime");
    return 0;
} catch (const std::exception &error) { fprintf(stderr, "FAIL %s\n", error.what()); return 1; }
