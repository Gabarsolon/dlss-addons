#define ImTextureID ImU64
#include "host.h"
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <cmath>
#include <cstdio>
#include <cstdarg>
#include <string>
#include <unordered_set>
#include <algorithm>

using namespace reshade::api;
namespace {
const hunter::Host *g_host = nullptr;
hunter::Host g_host_copy{};
std::wstring g_dir, g_capture_dir;
std::mutex g_render;
FILE *g_log = nullptr, *g_capture = nullptr;
bool g_f8_down = false, g_f11_down = false;
uint64_t g_first = ~0ull, g_last = 0, g_last_taa = 0, g_last_fsr = 0;
uint64_t g_bytes = 0;
unsigned g_event = 0, g_serial = 0, g_render_width = 0, g_render_height = 0;
std::atomic<bool> g_depth_known{false},g_inverted{true},g_capture_active{false};
std::atomic<uint64_t> g_depth_resource{0};
unsigned g_screen_width = 0,g_screen_height = 0;
bool g_force_reset = true;
float g_sharpness = 0;
bool g_sharpness_known = false;
unsigned g_model = 0;
int g_scale_option = 0;
std::unordered_set<uint64_t> g_geometry, g_images_this_frame;
uint64_t g_capture_frame = ~0ull;
struct Readback {
    ID3D11Resource *resource;
    std::wstring name;
    uint64_t frame;
    UINT width, height, format, bytes;
};
std::vector<Readback> g_pending;
template <typename T> void release(T *&value) { if (value) value->Release(); value = nullptr; }
uint64_t frame() { return g_host->settings->frame.load(); }
void log(const char *format, ...) {
    if (!g_log) return;
    va_list args; va_start(args,format); vfprintf(g_log,format,args); va_end(args);
    fputc('\n',g_log); fflush(g_log);
}
#include "dlss.h"
#include "hdr_interop.h"
#include "render_scale.h"
#include "game_sharpening.h"
dlss::Engine g_dlss;
bool g_late_hdr = false;
render_scale::Control g_scale;
game_sharpening::Control g_game_sharpening;
void save_settings() {
    const auto path = g_dir + L"\\hunterdlss.ini";
    WritePrivateProfileStringW(L"DLSS",L"Enabled",g_host->settings->enabled ? L"1" : L"0",path.c_str());
    WritePrivateProfileStringW(L"DLSS",L"EnableHotkeys",g_host->settings->hotkeys ? L"1" : L"0",path.c_str());
    WritePrivateProfileStringW(L"DLSS",L"Model",std::to_wstring(g_model).c_str(),path.c_str());
    WritePrivateProfileStringW(L"DLSS",L"Sharpening",std::to_wstring(g_sharpness).c_str(),path.c_str());
    WritePrivateProfileStringW(L"DLSS",L"RenderScaleOverride",std::to_wstring(g_scale_option).c_str(),path.c_str());
}
bool active_capture() { return g_capture && frame() >= g_first && frame() <= g_last; }
uint32_t shader_hash(uint64_t handle) {
    const std::lock_guard lock(g_host->metadata->mutex);
    const auto it = g_host->metadata->shaders.find(handle);
    return it == g_host->metadata->shaders.end() ? 0 : it->second.hash;
}
hunter::Binding binding(ID3D11DeviceContext *ctx) {
    const std::lock_guard lock(g_host->metadata->mutex);
    const auto it = g_host->metadata->bindings.find(reinterpret_cast<uint64_t>(ctx));
    return it == g_host->metadata->bindings.end() ? hunter::Binding{} : it->second;
}
#ifdef HUNTER_DEV
void begin_capture() {
    if (g_capture || !g_pending.empty()) return;
    const auto base = g_dir + L"\\huntercapture"; CreateDirectoryW(base.c_str(),nullptr);
    g_capture_dir = base + L"\\" + std::to_wstring(GetTickCount64()) + L"_" + std::to_wstring(frame());
    if (!CreateDirectoryW(g_capture_dir.c_str(),nullptr)) return;
    g_capture = _wfopen((g_capture_dir + L"\\passes.txt").c_str(),L"w");
    if (!g_capture) return;
    g_first = frame() + 1; g_last = g_first + 2; g_bytes = 0; g_event = g_serial = 0;
    g_capture_active.store(true);
    g_geometry.clear(); g_images_this_frame.clear();
    fprintf(g_capture,"build=%s %s manual-F11 frames=%llu..%llu enabled=%d\n",__DATE__,__TIME__,g_first,g_last,g_host->settings->enabled);
    fprintf(g_capture,"model_hint=%u sharpening=%g render_scale_override=%d\n",g_model,g_sharpness,g_scale_option);
    const auto shaders_dir = g_capture_dir + L"\\shaders"; CreateDirectoryW(shaders_dir.c_str(),nullptr);
    std::vector<hunter::Shader> shaders;
    {
        const std::lock_guard lock(g_host->metadata->mutex);
        for (const auto &entry : g_host->metadata->shaders) shaders.push_back(entry.second);
    }
    for (const auto &shader : shaders) {
        wchar_t name[64]; swprintf_s(name,L"\\%s_%08x.cso",shader.stage == 1 ? L"vs" : shader.stage == 2 ? L"ps" : L"cs",shader.hash);
        if (FILE *file = _wfopen((shaders_dir + name).c_str(),L"wb")) {
            fwrite(shader.bytes.data(),1,shader.bytes.size(),file); fclose(file);
        }
    }
    log("Manual F11 capture armed: %ls",g_capture_dir.c_str());
}
void capture_resource(ID3D11DeviceContext *ctx, ID3D11Resource *resource, const char *label) {
    if (!active_capture() || !resource || g_pending.size() >= 256) return;
    D3D11_RESOURCE_DIMENSION dimension; resource->GetType(&dimension);
    ID3D11Resource *staging = nullptr;
    UINT width = 0, height = 0, format = 0, bytes = 0;
    ID3D11Device *device = nullptr; ctx->GetDevice(&device);
    if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC desc; static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
        const unsigned pixel_bytes = desc.Format == DXGI_FORMAT_R32G32B32A32_FLOAT ? 16 :
            desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || desc.Format == DXGI_FORMAT_R32G8X24_TYPELESS ? 8 : 4;
        const uint64_t estimate = uint64_t(desc.Width) * desc.Height * pixel_bytes;
        if (desc.ArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1 ||
            estimate > 384ull*1024*1024 || g_bytes + estimate > 384ull*1024*1024) { release(device); return; }
        width = desc.Width; height = desc.Height; format = desc.Format;
        desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D *texture = nullptr; device->CreateTexture2D(&desc,nullptr,&texture); staging = texture;
        if (staging) g_bytes += estimate;
    } else if (dimension == D3D11_RESOURCE_DIMENSION_BUFFER) {
        D3D11_BUFFER_DESC desc; static_cast<ID3D11Buffer *>(resource)->GetDesc(&desc);
        if (desc.ByteWidth > 8192 || g_bytes + desc.ByteWidth > 256ull*1024*1024) { release(device); return; }
        bytes = desc.ByteWidth; desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Buffer *buffer = nullptr; device->CreateBuffer(&desc,nullptr,&buffer); staging = buffer;
        if (staging) g_bytes += bytes;
    }
    release(device); if (!staging) return;
    ctx->CopyResource(staging,resource);
    const std::string text = std::to_string(frame()) + "_" + std::to_string(g_event) + "_" +
        std::to_string(g_serial++) + "_" + label + ".bin";
    g_pending.push_back({staging,std::wstring(text.begin(),text.end()),frame(),width,height,format,bytes});
}
#else
void capture_resource(ID3D11DeviceContext *,ID3D11Resource *,const char *) {}
#endif
#ifdef HUNTER_DEV
void log_view(const char *label, UINT slot, ID3D11View *view) {
    if (!view) return;
    ID3D11Resource *resource = nullptr; view->GetResource(&resource);
    D3D11_RESOURCE_DIMENSION dimension; resource->GetType(&dimension);
    if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC desc; static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
        fprintf(g_capture," %s%u resource=%p %ux%u format=%u samples=%u\n",label,slot,resource,desc.Width,desc.Height,desc.Format,desc.SampleDesc.Count);
    }
    release(resource);
}
void capture_cb(ID3D11DeviceContext *ctx, char stage) {
    ID3D11Buffer *buffers[8]{};
    if (stage == 'p') ctx->PSGetConstantBuffers(0,8,buffers);
    else if (stage == 'v') ctx->VSGetConstantBuffers(0,8,buffers);
    else ctx->CSGetConstantBuffers(0,8,buffers);
    for (unsigned i = 0; i < 8; ++i) if (buffers[i]) {
        D3D11_BUFFER_DESC desc; buffers[i]->GetDesc(&desc);
        fprintf(g_capture," %ccb%u resource=%p bytes=%u\n",stage,i,buffers[i],desc.ByteWidth);
        char label[32]; snprintf(label,sizeof(label),"%ccb%u",stage,i);
        capture_resource(ctx,buffers[i],label); release(buffers[i]);
    }
}
void record(ID3D11DeviceContext *ctx, uint32_t hash, unsigned vertices, bool compute) {
    if (!active_capture()) return;
    if (g_capture_frame != frame()) {
        g_capture_frame = frame(); g_geometry.clear(); g_images_this_frame.clear();
        fprintf(g_capture,"=== FRAME %llu ===\n",frame());
    }
    ++g_event;
    const bool temporal = hash == 0x04bebc56 || hash == 0x3af861fb;
    bool detailed = compute || vertices <= 6 || temporal;
    ID3D11RenderTargetView *targets[8]{}; ID3D11DepthStencilView *depth = nullptr;
    ctx->OMGetRenderTargets(8,targets,&depth);
    uint64_t key = reinterpret_cast<uint64_t>(depth);
    for (auto *target : targets) key = key * 1099511628211ull ^ reinterpret_cast<uint64_t>(target);
    if (!detailed && !g_geometry.insert(key).second) {
        for (auto *target : targets) if (target) target->Release(); release(depth); return;
    }
    const auto bound = binding(ctx);
    fprintf(g_capture,"[%u] %s context=%p type=%u count=%u vs=%08x ps=%08x cs=%08x\n",g_event,
        compute ? "COMPUTE" : detailed ? "FULLSCREEN" : "GEOMETRY",ctx,ctx->GetType(),vertices,
        shader_hash(bound.vs),shader_hash(bound.ps),shader_hash(bound.cs));
    D3D11_VIEWPORT viewports[16]{}; UINT viewport_count = 16; ctx->RSGetViewports(&viewport_count,viewports);
    if (viewport_count) fprintf(g_capture," viewport=%g,%g %gx%g\n",viewports[0].TopLeftX,viewports[0].TopLeftY,viewports[0].Width,viewports[0].Height);
    for (unsigned i = 0; i < 8; ++i) if (targets[i]) { log_view("rt",i,targets[i]); release(targets[i]); }
    log_view("depth",0,depth); release(depth);
    if (detailed) {
        ID3D11ShaderResourceView *views[24]{};
        if (compute) ctx->CSGetShaderResources(0,24,views); else ctx->PSGetShaderResources(0,24,views);
        for (unsigned i = 0; i < 24; ++i) if (views[i]) {
            log_view("t",i,views[i]);
            if (temporal && i < 4 && (i != 1 || frame() == g_first)) {
                ID3D11Resource *resource = nullptr; views[i]->GetResource(&resource);
                const uint64_t image_key = reinterpret_cast<uint64_t>(resource) ^ (uint64_t(i) << 48);
                if (g_images_this_frame.insert(image_key).second) {
                    char label[32]; snprintf(label,sizeof(label),"taa_t%u",i); capture_resource(ctx,resource,label);
                }
                release(resource);
            }
            release(views[i]);
        }
        if (compute) {
            ID3D11UnorderedAccessView *uavs[8]{}; ctx->CSGetUnorderedAccessViews(0,8,uavs);
            for (unsigned i = 0; i < 8; ++i) if (uavs[i]) { log_view("u",i,uavs[i]); release(uavs[i]); }
        }
    }
    // Reserve all readback slots for the TAA constants/images. UI and general
    // post-processing still get a complete resource inventory above.
    if (temporal) { capture_cb(ctx,'v'); capture_cb(ctx,'p'); }
    fflush(g_capture);
}
void poll_captures(ID3D11DeviceContext *immediate) {
    for (auto it = g_pending.begin(); it != g_pending.end();) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT result = immediate->Map(it->resource,0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&mapped);
        if (result == DXGI_ERROR_WAS_STILL_DRAWING) { ++it; continue; }
        if (SUCCEEDED(result)) {
            if (FILE *file = _wfopen((g_capture_dir + L"\\" + it->name).c_str(),L"wb")) {
                if (it->bytes) fwrite(mapped.pData,1,it->bytes,file);
                else {
                    UINT header[]{it->width,it->height,it->format,mapped.RowPitch};
                    fwrite(header,sizeof(header),1,file); fwrite(&it->frame,sizeof(it->frame),1,file);
                    fwrite(mapped.pData,mapped.RowPitch,it->height,file);
                }
                fclose(file);
            }
            immediate->Unmap(it->resource,0);
        }
        release(it->resource); it = g_pending.erase(it);
    }
    if (g_capture && frame() > g_last && g_pending.empty()) {
        fclose(g_capture); g_capture = nullptr; g_capture_active.store(false); log("Manual capture complete: %ls",g_capture_dir.c_str());
    }
}
#endif
bool read_temporal_constants(ID3D11DeviceContext *ctx,float *constants) {
    ID3D11Buffer *buffer = nullptr; ctx->PSGetConstantBuffers(1,1,&buffer);
    if (!buffer) return false;
    bool found = false;
    {
        const std::lock_guard lock(g_host->metadata->mutex);
        const auto it = g_host->metadata->buffers.find(reinterpret_cast<uint64_t>(buffer));
        if (it != g_host->metadata->buffers.end()) {
            // The first resolve with a new buffer only requests it; the game's TAA runs once.
            it->second.wanted = true;
            if (it->second.valid) { memcpy(constants,it->second.bytes,sizeof(it->second.bytes)); found = true; }
        }
    }
    release(buffer);
    return found && std::isfinite(constants[0]) && std::isfinite(constants[1]) &&
        std::fabs(constants[0]) <= 1 && std::fabs(constants[1]) <= 1 &&
        std::fabs(constants[5] - g_render_width) < .5f && std::fabs(constants[6] - g_render_height) < .5f;
}
bool replace_temporal(ID3D11DeviceContext *ctx) {
    if (!g_host->settings->enabled || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE ||
        !g_screen_width || g_dlss.failed) return false;
    float constants[12]{};
    if (!read_temporal_constants(ctx,constants)) {
        static bool warned = false;
        if (!warned) { warned = true; log("Waiting for validated CPU TAA constants"); }
        return false;
    }
    ID3D11ShaderResourceView *views[4]{}; ctx->PSGetShaderResources(0,4,views);
    ID3D11RenderTargetView *target = nullptr; ctx->OMGetRenderTargets(1,&target,nullptr);
    bool result = false;
    if (views[0] && views[2] && views[3] && target && g_dlss.initialize(ctx)) {
        const bool upscaling = g_render_width < g_screen_width && g_render_height < g_screen_height;
        const hdr_interop::Session hdr_session;
        g_late_hdr = upscaling && hdr_session.enabled;
        dlss::Guard state(ctx,g_dlss.clean);
        if (state && g_dlss.ensure(ctx,g_render_width,g_render_height,g_screen_width,g_screen_height,!upscaling || g_late_hdr,g_inverted,g_model)) {
            // Verified: cb1.xy is twice the centered Halton sample in clip
            // axes. Convert to render pixels, including the raster Y flip.
            g_dlss.jitter[0] = constants[0] * .5f;
            g_dlss.jitter[1] = constants[1] * -.5f;
            g_dlss.pack(ctx,views[0],views[2],views[3]);
            if (upscaling) {
                // Preserve the engine's low-resolution post chain. Its final
                // EASU upscale is replaced below, using these saved inputs.
                g_dlss.blit(ctx,views[0],target,g_render_width,g_render_height);
                result = true;
            } else if (g_dlss.evaluate(ctx,g_force_reset || constants[4] != 0)) {
                g_force_reset = false;
                g_dlss.blit(ctx,g_dlss.display(ctx,g_sharpness),target,g_screen_width,g_screen_height);
                capture_resource(ctx,g_dlss.output.resource,"dlss_output"); result = true;
            }
        }
    }
    for (auto *view : views) if (view) view->Release(); release(target);
    return result;
}
bool replace_fsr(ID3D11DeviceContext *ctx,uint32_t hash) {
    if (!g_host->settings->enabled || g_dlss.failed || !g_dlss.feature ||
        (g_dlss.width == g_dlss.out_width && g_dlss.height == g_dlss.out_height) ||
        g_dlss.prepared != frame() || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
    ID3D11ShaderResourceView *source = nullptr; ctx->PSGetShaderResources(0,1,&source);
    ID3D11RenderTargetView *target = nullptr; ctx->OMGetRenderTargets(1,&target,nullptr);
    bool result = false;
    if (source && target) {
        const hdr_interop::Session hdr_session;
        if (g_late_hdr) {
            D3D11_SHADER_RESOURCE_VIEW_DESC source_desc{}; source->GetDesc(&source_desc);
            if (source_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || !hdr_session.target(&target)) {
                static bool warned = false;
                if (!warned) { warned = true; log("HDR SR waiting for float post color/target from RenoDX"); }
                release(source); release(target); return false;
            }
        }
        D3D11_VIEWPORT viewport{}; UINT count = 1; ctx->RSGetViewports(&count,&viewport);
        if (count && viewport.Width == g_dlss.out_width && viewport.Height == g_dlss.out_height) {
            dlss::Guard state(ctx,g_dlss.clean);
            if (state) {
                if (hash == 0xe37b3c6f) {
                    capture_resource(ctx,g_dlss.depth.resource,"dlss_depth");
                    capture_resource(ctx,g_dlss.motion.resource,"dlss_motion");
                    g_dlss.convert(ctx,source,g_late_hdr);
                    capture_resource(ctx,g_dlss.color.resource,"dlss_color");
                    if (g_dlss.evaluate(ctx,g_force_reset)) {
                        g_force_reset = false;
                        g_dlss.blit(ctx,g_dlss.display(ctx,g_sharpness),target,g_dlss.out_width,g_dlss.out_height,g_late_hdr);
                        capture_resource(ctx,g_dlss.output.resource,"dlss_output"); result = true;
                    }
                } else if (hash == 0x140f74bf && g_dlss.last_eval == frame()) {
                    // RCAS would sharpen the reconstructed image a second time.
                    g_dlss.blit(ctx,g_dlss.display(ctx,g_sharpness),target,g_dlss.out_width,g_dlss.out_height,g_late_hdr); result = true;
                }
            }
        }
    }
    release(source); release(target); return result;
}
bool handle(command_list *cmd, unsigned count, bool compute) {
    auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native());
    const auto bound = binding(ctx);
    const uint32_t hash = shader_hash(compute ? bound.cs : bound.ps);
    const bool temporal = hash == 0x04bebc56;
    const bool fsr = hash == 0xe37b3c6f || hash == 0x140f74bf || hash == 0x4ad453a8 || hash == 0x7181dfbf;
    if (!g_capture_active.load() && !temporal && !fsr) return false;
    const std::lock_guard lock(g_render);
    if (!g_log) {
        g_log = _wfopen((g_dir + L"\\hunterdlss.log").c_str(),L"a");
        log("Core built %s %s",__DATE__,__TIME__);
    }
    if (temporal) {
        if (!g_last_taa) log("TAA resolve found at frame %llu, context type %u",frame(),ctx->GetType());
        g_last_taa = frame();
        ID3D11ShaderResourceView *views[4]{}; ctx->PSGetShaderResources(0,4,views);
        if (views[0]) {
            ID3D11Resource *resource = nullptr; views[0]->GetResource(&resource);
            D3D11_RESOURCE_DIMENSION dimension; resource->GetType(&dimension);
            if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
                D3D11_TEXTURE2D_DESC desc; static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
                g_render_width = desc.Width; g_render_height = desc.Height;
            }
            release(resource);
        }
        if (views[3]) {
            ID3D11Resource *resource = nullptr; views[3]->GetResource(&resource);
            g_depth_resource = reinterpret_cast<uint64_t>(resource); release(resource);
        }
        for (auto *view : views) if (view) view->Release();
    }
    if (fsr) { if (!g_last_fsr) log("FSR found at frame %llu hash=%08x",frame(),hash); g_last_fsr = frame(); }
#ifdef HUNTER_DEV
    record(ctx,hash,count,compute);
#endif
    if (temporal) return replace_temporal(ctx);
    if (!compute && fsr) return replace_fsr(ctx,hash);
    return false;
}
bool draw(command_list *cmd,uint32_t count,uint32_t,uint32_t,uint32_t) { return handle(cmd,count,false); }
bool draw_indexed(command_list *cmd,uint32_t count,uint32_t,uint32_t,int32_t,uint32_t) { return handle(cmd,count,false); }
bool dispatch(command_list *cmd,uint32_t x,uint32_t,uint32_t) { return handle(cmd,x,true); }
bool indirect(command_list *cmd,indirect_command type,resource,uint64_t,uint32_t,uint32_t) {
    return handle(cmd,~0u,type == indirect_command::dispatch);
}
bool clear_depth(command_list *cmd,resource_view view,const float *depth,const uint8_t *,uint32_t,const rect *) {
    if (!depth) return false;
    const auto resource = cmd->get_device()->get_resource_from_view(view);
    if (resource.handle == g_depth_resource) {
        g_inverted = *depth < .5f; g_depth_known = true;
    }
    return false;
}
void present(effect_runtime *runtime) {
    const std::lock_guard lock(g_render);
    DWORD foreground_process = 0; GetWindowThreadProcessId(GetForegroundWindow(),&foreground_process);
    const bool focused = foreground_process == GetCurrentProcessId();
    const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    const bool f11 = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    if (focused && g_host->settings->hotkeys) {
        if (f8 && !g_f8_down) { g_host->settings->enabled = !g_host->settings->enabled; g_force_reset = true; save_settings(); }
#ifdef HUNTER_DEV
        if (f11 && !g_f11_down) begin_capture();
#endif
    }
    g_f8_down = f8; g_f11_down = f11;
    g_scale.apply(g_host->settings->enabled ? g_scale_option : 0);
    g_game_sharpening.apply(g_sharpness,g_sharpness_known);
    ID3D11Device *device = reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native());
    const auto back_buffer = runtime->get_current_back_buffer();
    if (back_buffer.handle) {
        const auto desc = runtime->get_device()->get_resource_desc(back_buffer);
        g_screen_width = desc.texture.width; g_screen_height = desc.texture.height;
    }
    ID3D11DeviceContext *immediate = nullptr; device->GetImmediateContext(&immediate);
#ifdef HUNTER_DEV
    if (frame() == g_first) capture_resource(immediate,
        reinterpret_cast<ID3D11Resource *>(runtime->get_current_back_buffer().handle),"screen");
    poll_captures(immediate); release(immediate);
#else
    release(immediate);
#endif
}
void overlay(effect_runtime *) {
    const std::lock_guard lock(g_render);
    if (ImGui::Checkbox("Enable DLSS",&g_host->settings->enabled)) { g_force_reset = true; save_settings(); }
    ImGui::Text("Mode: %s",g_render_width < g_screen_width ? "DLSS Super Resolution" : "DLAA (native)");
    const char *scale_options[]{"Engine default","DLAA (100%)","Quality (66.7%)","Balanced (58%)","Performance (50%)","Ultra Performance (33.3%)"};
    if (ImGui::Combo("Render scale override",&g_scale_option,scale_options,6)) { g_force_reset = true; save_settings(); }
    if (g_scale.unavailable) ImGui::TextWrapped("Render scale override is unavailable for this game version.");
    ImGui::Text("Rendering: %u x %u -> %u x %u",g_render_width,g_render_height,g_screen_width,g_screen_height);
    int sharpness_percent = static_cast<int>(std::lround(100*g_sharpness));
    if (ImGui::SliderInt("Sharpening",&sharpness_percent,0,100,"%d%%")) {
        g_sharpness = sharpness_percent*.01f; g_sharpness_known = true; save_settings();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Controls game TAA/FSR sharpening with DLSS off, and stronger output sharpening with DLSS on. 0 bypasses the DLSS sharpening pass; high values can emphasize noise or edges. Saved by this add-on.");
    if (g_game_sharpening.unavailable) ImGui::TextWrapped("Game sharpening sync unavailable for this version; DLSS output sharpening remains adjustable.");
    constexpr unsigned models[]{0,10,11,12,13,5,6};
    const char *model_names[]{"Default","J","K","L","M","E (legacy)","F (legacy)"};
    int model_index = 0;
    for (int i = 0; i < 7; ++i) if (models[i] == g_model) model_index = i;
    if (ImGui::Combo("DLSS model",&model_index,model_names,7)) {
        g_model = models[model_index]; g_force_reset = true; save_settings();
    }
    ImGui::Text("TAA: %s (%u x %u)",g_last_taa && frame() - g_last_taa < 120 ? "detected" : "waiting",g_render_width,g_render_height);
    ImGui::Text("FSR scaling: %s",g_last_fsr && frame() - g_last_fsr < 120 ? "detected" : "inactive");
    ImGui::Text("DLSS: %s",g_dlss.failed ? "failed; see hunterdlss.log" : g_dlss.last_eval != ~0ull && frame() - g_dlss.last_eval < 120 ? "running" : "waiting");
    ImGui::TextWrapped("Keep FXAA+TAA selected. Use FSR Off for DLAA, or an FSR quality mode for DLSS resolution scaling.");
    if (g_dlss.failed && ImGui::Button("Retry DLSS")) { g_dlss.stop(); g_force_reset = true; }
#ifdef HUNTER_DEV
    if (ImGui::Button("Capture diagnostic frames (F11)")) begin_capture();
    ImGui::Text("Capture: %s",g_capture ? "recording / saving" : "idle");
#endif
    ImGui::Separator();
    if (ImGui::Checkbox("Enable hotkeys",&g_host->settings->hotkeys)) {
        save_settings();
    }
}
void stop() {
    const std::lock_guard lock(g_render);
    for (auto &readback : g_pending) release(readback.resource); g_pending.clear();
    g_dlss.stop();
    g_late_hdr = false;
    g_game_sharpening.restore();
    g_scale.restore(); g_capture_active.store(false);
    if (g_capture) fclose(g_capture); g_capture = nullptr;
    if (g_log) fclose(g_log); g_log = nullptr;
}
void destroy_device(device *owner) {
    if (reinterpret_cast<ID3D11Device *>(owner->get_native()) == g_dlss.device) stop();
}
bool start(const hunter::Host *host) {
    g_host_copy = *host; g_host = &g_host_copy; g_dir = host->dir;
    reshade::internal::get_reshade_module_handle(host->reshade);
    imgui_function_table_instance() = host->imgui;
    g_host->settings->hotkeys = GetPrivateProfileIntW(L"DLSS",L"EnableHotkeys",1,(g_dir + L"\\hunterdlss.ini").c_str()) != 0;
    const auto config = g_dir + L"\\hunterdlss.ini";
    g_host->settings->enabled = GetPrivateProfileIntW(L"DLSS",L"Enabled",1,config.c_str()) != 0;
    g_model = GetPrivateProfileIntW(L"DLSS",L"Model",0,config.c_str());
    if (g_model != 0 && g_model != 5 && g_model != 6 && (g_model < 10 || g_model > 13)) g_model = 0;
    g_scale_option = static_cast<int>(GetPrivateProfileIntW(L"DLSS",L"RenderScaleOverride",0,config.c_str()));
    if (g_scale_option < 0 || g_scale_option > 5) g_scale_option = 0;
    wchar_t sharpening[64]; GetPrivateProfileStringW(L"DLSS",L"Sharpening",L"",sharpening,64,config.c_str());
    g_sharpness_known = sharpening[0] != 0;
    g_sharpness = static_cast<float>(_wtof(sharpening));
    if (!std::isfinite(g_sharpness)) g_sharpness = 0;
    g_sharpness = (std::clamp)(g_sharpness,0.0f,1.0f);
    g_f8_down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    g_f11_down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    // GPU and log initialization wait until the previous core has stopped.
    return true;
}
const hunter::Core g_api{hunter::kVersion,sizeof(hunter::Core),start,stop,destroy_device,
    draw,draw_indexed,indirect,dispatch,clear_depth,present,overlay};
}
#ifdef HUNTER_SINGLE
extern "C" const hunter::Core *hunter_get_core_api(uint32_t version,uint32_t size) {
#else
extern "C" __declspec(dllexport) const hunter::Core *hunter_get_core_api(uint32_t version,uint32_t size) {
#endif
    return version == hunter::kVersion && size == sizeof(hunter::Core) ? &g_api : nullptr;
}
