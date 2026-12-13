// Hot-swappable DLAA prototype; preserve the native combined pass's auxiliary outputs.
#define ImTextureID ImU64
#include "host.h"
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <string>
#include <unordered_set>

using namespace reshade::api;
namespace {
template<class T> void release(T *&object) { if (object) object->Release(); object = nullptr; }
std::wstring g_ini;
bool g_hotkeys = true;
bool g_enabled = true, g_f8_down = true;
bool g_extra_jitter = true, g_reset_sampling = true;
bool g_capture_temporal_inputs = false;
float g_strength = 1,g_sharpness = 0;
bool g_keep_sparks = true;
unsigned g_model = 0;
int g_quality = 0;
UINT g_output_width=0,g_output_height=0;
constexpr float kScales[]{1,2.f/3,.58f,.5f,1.f/3};
constexpr unsigned kModels[]{0,5,6,10,11,12,13};
std::atomic<uint64_t> g_frame{1}, g_update_count{0}, g_candidate_count{0};
double g_frame_ms = 16.666667;
LARGE_INTEGER g_present_tick{}, g_tick_frequency{};
struct Jitter {
    uint64_t frame; float x, y, phase;
    // Checked TAA camera fields are only a history-validity signal. Rendering
    // still uses the GPU copies made in the draw's own command stream.
    float camera[16]{};
    bool camera_valid=false;
};
std::mutex g_jitter_mutex;
std::unordered_map<uint64_t, Jitter> g_jitter_candidates;
Jitter g_jitter{};
ID3D11Texture2D *g_pending_motion = nullptr;
ID3D11ShaderResourceView *g_pending_color = nullptr, *g_pending_depth = nullptr, *g_pending_transparent = nullptr;
ID3D11RenderTargetView *g_pending_target = nullptr;
uint64_t g_done_frame = 0, g_taa_frame = 0;
UINT g_taa_width=0,g_taa_height=0;
uint64_t g_last_shifted = 0, g_last_reconstructed = 0, g_last_missed = 0;
std::mutex g_engine_mutex;
std::wstring g_dir;
void log(const char *format, ...) {
    if (FILE *file = _wfopen((g_dir + L"\\tew2dlss.log").c_str(),L"a")) {
        va_list args; va_start(args,format); vfprintf(file,format,args); va_end(args);
        fputc('\n',file); fclose(file);
    }
}
void save_settings() {
    WritePrivateProfileStringW(L"tew2dlss",L"Enabled",g_enabled ? L"1" : L"0",g_ini.c_str());
    WritePrivateProfileStringW(L"tew2dlss",L"EnableHotkeys",g_hotkeys ? L"1" : L"0",g_ini.c_str());
    WritePrivateProfileStringW(L"tew2dlss",L"KeepSparks",g_keep_sparks?L"1":L"0",g_ini.c_str());
    WritePrivateProfileStringW(L"tew2dlss",L"Quality",std::to_wstring(g_quality).c_str(),g_ini.c_str());
    WritePrivateProfileStringW(L"tew2dlss",L"Model",std::to_wstring(g_model).c_str(),g_ini.c_str());
    WritePrivateProfileStringW(L"tew2dlss",L"Sharpness",std::to_wstring(int(g_sharpness*100+.5f)).c_str(),g_ini.c_str());
    WritePrivateProfileStringW(L"tew2dlss",L"CaptureTemporalInputs",g_capture_temporal_inputs ? L"1" : L"0",g_ini.c_str());
    WritePrivateProfileStringW(L"tew2dlss",L"ExtraJitter",g_extra_jitter ? L"1" : L"0",g_ini.c_str());
    WritePrivateProfileStringW(L"tew2dlss",L"JitterStrength",std::to_wstring(int(g_strength*100+.5f)).c_str(),g_ini.c_str());
}
}

#include "gpu_timer.h"
#include "capture.h"
#include "dlss.h"
#include "sampling.h"
#include "render_scale.h"
#include "postprocess.h"
#ifndef TEW2_RELEASE
#include "perf_test.h"
#endif
#ifndef TEW2_RELEASE
#include "flicker_test.h"
#endif

namespace {
dlss::Engine g_engine;
render_scale::Control g_render_scale;
void clear_pending() {
    release(g_pending_motion); release(g_pending_color); release(g_pending_depth);
    release(g_pending_transparent); release(g_pending_target);
}
bool update_buffer(device *, const void *data, resource buffer, uint64_t offset, uint64_t size) {
    ++g_update_count;
    if (!data || offset || size < 176) return false;
    // ReShade represents full-buffer uploads with UINT64_MAX, including small
    // buffers. Check the real extent before reading the TAA parameter offsets.
    D3D11_BUFFER_DESC desc{};
    reinterpret_cast<ID3D11Buffer *>(buffer.handle)->GetDesc(&desc);
    if (!(desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) || desc.ByteWidth < 176) return false;
    float tail[8], head[4];
    memcpy(tail, static_cast<const uint8_t *>(data) + 144, sizeof(tail));
    memcpy(head, data, sizeof(head));
    if (!std::isfinite(tail[0]) || !std::isfinite(tail[1]) || tail[0] < 32 || tail[1] < 32 ||
        tail[0] > 16384 || tail[1] > 16384 || std::fabs(head[2] * tail[0] - 1) > 0.0001f ||
        std::fabs(head[3] * tail[1] - 1) > 0.0001f || !std::isfinite(tail[4]) ||
        tail[4] < 0 || tail[4] > 127 || tail[4] != std::floor(tail[4]) ||
        !std::isfinite(tail[5]) || !std::isfinite(tail[6]) ||
        std::fabs(tail[5]) > 0.501f || std::fabs(tail[6]) > 0.501f) return false;
    const std::lock_guard lock(g_jitter_mutex);
    if (g_jitter_candidates.size() >= 64 && !g_jitter_candidates.count(buffer.handle))
        g_jitter_candidates.clear();
    Jitter candidate{g_frame.load(), tail[6], tail[5], tail[4]};
    memcpy(candidate.camera,static_cast<const uint8_t *>(data)+32,sizeof(candidate.camera));
    candidate.camera_valid=true;
    for(float value:candidate.camera)candidate.camera_valid&=std::isfinite(value);
    // Previous projection rows include sampling jitter as a multiple of the
    // homogeneous row. Remove only that component from this confidence signal;
    // otherwise a stationary camera invalidates every jitter phase in gameplay.
    // These values never replace the game's rendering constants.
    double ww=0;for(unsigned i=0;i<4;i++)ww+=double(candidate.camera[12+i])*candidate.camera[12+i];
    candidate.camera_valid&=std::isfinite(ww)&&ww>1e-8;
    if(candidate.camera_valid)for(unsigned row:{4u,8u}){
        double projection=0;for(unsigned i=0;i<4;i++)projection+=double(candidate.camera[row+i])*candidate.camera[12+i];
        for(unsigned i=0;i<4;i++)candidate.camera[row+i]-=float(projection/ww*candidate.camera[12+i]);
    }
    g_jitter_candidates[buffer.handle] = candidate;
    ++g_candidate_count;
    return false;
}
void finish_motion(ID3D11DeviceContext *ctx) {
    if (!g_pending_motion) { clear_pending(); return; }
    {
        const std::lock_guard lock(capture::g_mutex);
        if (capture::g_log && capture::g_frames_left == 3 && !capture::g_motion_bytes) {
            capture::g_hdr_capture = !g_capture_temporal_inputs;
            capture::g_color_capture = capture::g_hdr_capture || g_enabled;
            capture::g_temporal_capture = g_capture_temporal_inputs && g_enabled;
            D3D11_TEXTURE2D_DESC input{};g_pending_motion->GetDesc(&input);
            // Full render inputs + full resolved outputs fit at low SR sizes.
            // Include the complete scene so right-edge foliage is not cropped.
            const size_t animation_bytes=3*(37ull*input.Width*input.Height+4ull*g_output_width*g_output_height)+size_t(g_output_width)*g_output_height/4;
            capture::g_temporal_full=capture::g_temporal_capture&&animation_bytes<=capture::kMotionBudget;
            fprintf(capture::g_log,"ANIMATION_CAPTURE full_scene=%d estimated_bytes=%zu\n",capture::g_temporal_full,animation_bytes);
            fprintf(capture::g_log,"CAPTURE_MODE focus=%s dlaa=%d extra_jitter=%d strength=%g quality=%d model=%u sharpness=%g\n",
                capture::g_hdr_capture ? "hdr_bloom" : "temporal_inputs",g_enabled,g_extra_jitter,g_strength,g_quality,g_model,g_sharpness);
        }
        if (capture::g_color_capture) {
            if(!capture::g_temporal_capture)capture::queue_color(ctx,g_pending_color,1,"opaque");
            if (!capture::g_temporal_capture) {
                capture::queue_color(ctx,g_pending_transparent,2,"layer");
                capture::queue_color(ctx,g_pending_target,4,"native");
            }
        }
        capture::queue_native_motion(ctx, g_pending_motion);
    }
    if (g_enabled && g_pending_color && g_pending_depth && g_pending_transparent && g_pending_target) {
        float sample[2]{}; sampling::current(sample);
        postprocess::render_jitter[0]=sample[0];postprocess::render_jitter[1]=sample[1];
        const std::lock_guard lock(g_engine_mutex);
        ID3D11RenderTargetView *visible_target=g_pending_target;
        if(g_quality>0&&g_output_width&&g_output_height){
            D3D11_TEXTURE2D_DESC input{};g_pending_motion->GetDesc(&input);
            if(input.Width<=g_output_width&&input.Height<=g_output_height)
                visible_target=postprocess::begin(ctx,g_pending_target,input.Width,input.Height,g_output_width,g_output_height,g_frame.load());
        }
        g_engine.model = g_model;g_engine.sharpness = g_sharpness;g_engine.keep_sparks = g_keep_sparks;
        g_engine.frame_ms=float(g_frame_ms);
        const bool resolved = visible_target && g_engine.resolve(ctx,g_pending_color,g_pending_motion,g_pending_depth,
                g_pending_transparent,visible_target,g_frame.load(),g_dir.c_str(),sample,g_reset_sampling);
        if (resolved) {
            g_done_frame = g_frame.load();
            g_reset_sampling = false;
            const std::lock_guard capture_lock(capture::g_mutex);
            if(capture::g_log)fprintf(capture::g_log,"DLSS_EXTENTS frame=%llu input_width=%u input_height=%u output_width=%u output_height=%u\n",g_frame.load(),g_engine.width,g_engine.height,g_engine.output_width,g_engine.output_height);
            if (capture::g_hdr_capture) {
                capture::queue_color(ctx,g_engine.output.srv,32,"resolved_hdr");
                if (g_engine.feature_native_exposure)
                    capture::queue_color(ctx,g_engine.exposure.srv,512,"dlss_exposure");
                if (capture::g_log) fprintf(capture::g_log,"DLAA_EXPOSURE frame=%llu source=%s native_frame=%llu\n",
                    g_frame.load(),g_engine.feature_native_exposure ? "game" : "automatic_fallback",g_engine.native_exposure_frame);
            }
            if (capture::g_temporal_capture) {
                // Legacy label; metadata identifies opaque-only or combined input.
                capture::queue_color(ctx,g_engine.color.srv,1,"opaque");
                capture::queue_color(ctx,g_engine.native_motion,8,"motion");
                if(capture::g_temporal_full){
                    capture::queue_color(ctx,visible_target,32,"resolved_anim");
                    capture::queue_color(ctx,g_engine.motion.srv,1024,"flow_vectors");
                    capture::queue_color(ctx,g_pending_transparent,2048,"effect_layer");
                    capture::queue_color(ctx,g_pending_color,8192,"scene_color");
                }
                if(capture::g_log)fprintf(capture::g_log,"TEMPORAL_COLOR includes_transparency=1\n");
            }
            if(capture::g_color_capture && !capture::g_temporal_capture)
                capture::queue_color(ctx,visible_target,8,"dlaa");
        }
    }
    clear_pending();
}
void observe(command_list *cmd, uint32_t count, uint32_t instances) {
    auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native());
    if (ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
    finish_motion(ctx);
    if (count > 6 || instances != 1) return;
    ID3D11PixelShader *shader = nullptr;
    ctx->PSGetShader(&shader, nullptr, nullptr);
    uint32_t hash = 0;
    {
        const std::lock_guard lock(capture::g_host->metadata->mutex);
        const auto it = capture::g_host->metadata->shaders.find(reinterpret_cast<uint64_t>(shader));
        if (it != capture::g_host->metadata->shaders.end()) hash = it->second.hash;
    }
    release(shader);
    if (hash == 0x92f9235e) {
        ID3D11ShaderResourceView *exposure = nullptr;
        ctx->PSGetShaderResources(1,1,&exposure);
        {
            const std::lock_guard lock(g_engine_mutex);
            g_engine.track_native_exposure(exposure,g_frame.load());
        }
        release(exposure);
    }
    if (hash == 0xec3e551a) sampling::identify_depth_copy(ctx);
    if (hash != 0xb5059b1a) return;
    ID3D11Buffer *constants = nullptr;
    ctx->PSGetConstantBuffers(0, 1, &constants);
    {
        const std::lock_guard lock(g_jitter_mutex);
        const auto it = g_jitter_candidates.find(reinterpret_cast<uint64_t>(constants));
        if (it != g_jitter_candidates.end() && it->second.frame == g_frame.load()) g_jitter = it->second;
    }
    release(constants);
    float rendered_jitter[2]{}; sampling::current(rendered_jitter);
    const std::lock_guard lock(capture::g_mutex);
    if (capture::g_log) {
        const std::lock_guard jitter_lock(g_jitter_mutex);
        fprintf(capture::g_log, "NATIVE_JITTER frame=%llu matched=%d x=%.9g y=%.9g phase=%.0f updates=%llu candidates=%llu\n",
            g_frame.load(), g_jitter.frame == g_frame.load(), g_jitter.x, g_jitter.y, g_jitter.phase,
            g_update_count.load(), g_candidate_count.load());
        fprintf(capture::g_log,"RENDERED_JITTER frame=%llu x=%.9g y=%.9g strength=%.9g projection_previous=%llu camera_previous=%llu missing_previous=%llu\n",
            g_frame.load(),rendered_jitter[0],rendered_jitter[1],g_strength,g_last_shifted,g_last_reconstructed,g_last_missed);
        fprintf(capture::g_log,"REPLAY_INPUTS frame=%llu frame_ms=%.9g full_width=%u full_height=%u motion=current_minus_previous_uv depth_w=linear_depth near=4\n",
            g_frame.load(),g_frame_ms,capture::g_width,capture::g_height);
    }
    g_taa_frame=g_frame.load();
    D3D11_VIEWPORT taa_viewport{};UINT viewport_count=1;ctx->RSGetViewports(&viewport_count,&taa_viewport);
    g_taa_width=UINT(taa_viewport.Width);g_taa_height=UINT(taa_viewport.Height);
    if (!capture::g_log && !g_enabled) return;
    ID3D11RenderTargetView *targets[3]{};
    ctx->OMGetRenderTargets(3, targets, nullptr);
    if (targets[2]) {
        ID3D11Resource *resource = nullptr;
        targets[2]->GetResource(&resource);
        resource->QueryInterface(&g_pending_motion);
        resource->Release();
    }
    if ((g_enabled || capture::g_log) && targets[1]) {
        g_pending_target = targets[1]; targets[1] = nullptr;
        ctx->PSGetShaderResources(0,1,&g_pending_depth);
        ctx->PSGetShaderResources(2,1,&g_pending_color);
        ctx->PSGetShaderResources(3,1,&g_pending_transparent);
        if (g_enabled) sampling::identify(ctx,g_pending_depth);
    }
    for (auto *target : targets) if (target) target->Release();
}
// Runs after the SR colour/depth bindings are in place, so captures record
// the inputs actually consumed by bloom/tone mapping rather than stale low-res RTs.
void capture_post_colour(ID3D11DeviceContext *ctx) {
    if(!capture::g_open.load(std::memory_order_acquire)||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
    const std::lock_guard lock(capture::g_mutex);
    if(!capture::g_log||!capture::g_color_capture||capture::g_frames_left!=3)return;
    ID3D11PixelShader *shader=nullptr;ctx->PSGetShader(&shader,nullptr,nullptr);
    const auto hash=capture::hash_of(shader);release(shader);
    if(hash==0x92f9235e&&capture::g_hdr_capture){
        ID3D11ShaderResourceView *color=nullptr,*exposure=nullptr;ctx->PSGetShaderResources(0,1,&color);ctx->PSGetShaderResources(1,1,&exposure);
        capture::queue_color(ctx,color,64,"highlight_input");capture::queue_color(ctx,exposure,128,"game_exposure");release(color);release(exposure);
    }
    if(hash==0x6003b880){
        ID3D11ShaderResourceView *bloom=nullptr;ctx->PSGetShaderResources(2,1,&bloom);capture::queue_color(ctx,bloom,16,"bloom");release(bloom);
        if(capture::g_hdr_capture){ID3D11ShaderResourceView *color=nullptr;ctx->PSGetShaderResources(0,1,&color);capture::queue_color(ctx,color,256,"tonemap_input");release(color);}
    }
}
bool draw(command_list *cmd, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance) {
    const gpu_timer::Hook timed;
    observe(cmd, count, instances);
    auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native());
    postprocess::Guard post(ctx,g_enabled && g_quality>0 && g_done_frame==g_frame.load() ? g_frame.load() : 0,g_engine.clean);
    sampling::Guard sampling(ctx,ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && g_done_frame == g_frame.load());
    capture_post_colour(ctx);
    const bool skip = capture::on_draw(cmd, count, instances, first, first_instance);
    if (sampling || post) {
        if (!skip) {
            ctx->DrawInstanced(count,instances,first,first_instance);
        }
        return true;
    }
    return skip;
}
bool draw_indexed(command_list *cmd, uint32_t count, uint32_t instances, uint32_t first, int32_t base, uint32_t first_instance) {
    const gpu_timer::Hook timed;
    observe(cmd, count, instances);
    auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd->get_native());
#ifndef TEW2_RELEASE
    if (flicker::running) flicker::probe(ctx);
#endif
    postprocess::Guard post(ctx,g_enabled && g_quality>0 && g_done_frame==g_frame.load() ? g_frame.load() : 0,g_engine.clean);
    sampling::Guard sampling(ctx,ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && g_done_frame == g_frame.load());
    capture_post_colour(ctx);
    const bool skip = capture::on_draw_indexed(cmd, count, instances, first, base, first_instance);
    if (sampling || post) {
        if (!skip) {
            ctx->DrawIndexedInstanced(count,instances,first,base,first_instance);
        }
        return true;
    }
    return skip;
}

void present(effect_runtime *runtime) {
    LARGE_INTEGER tick{}; QueryPerformanceCounter(&tick);
    if (g_present_tick.QuadPart && g_tick_frequency.QuadPart)
        g_frame_ms = (std::clamp)(1000.0*(tick.QuadPart-g_present_tick.QuadPart)/g_tick_frequency.QuadPart,.1,100.0);
    g_present_tick = tick;
    runtime->get_screenshot_width_and_height(&g_output_width,&g_output_height);
    auto *device = reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native());
    ID3D11DeviceContext *ctx = nullptr;
    device->GetImmediateContext(&ctx); finish_motion(ctx);
    ctx->Release();
    const bool down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (g_hotkeys && down && !g_f8_down) { g_enabled = !g_enabled; g_reset_sampling = true; save_settings(); }
    g_f8_down = down;
#ifndef TEW2_RELEASE
    capture::g_hotkeys = g_hotkeys;
    capture::on_present(runtime); // always tracks key releases, including while disabled
    flicker::step(runtime);
#endif
#ifndef TEW2_RELEASE
    {ID3D11DeviceContext *now=nullptr;reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native())->GetImmediateContext(&now);perf::step(now);now->Release();}
#endif
    // The selected preset sets scene resolution for both DLSS and native TAA.
    // F8 only switches reconstruction, making equal-input comparisons possible.
    g_render_scale.apply((!g_enabled||!g_engine.failed) && g_taa_frame && g_taa_frame+2>=g_frame.load() ? kScales[g_quality] : 1.f);
    if(g_render_scale.changed){g_reset_sampling=true;postprocess::reset();}
    if(!g_enabled||!g_quality)postprocess::reset();
    ++g_frame;
    unsigned phases=8;
    if(g_engine.width&&g_engine.height)phases=(std::clamp)(unsigned(std::lround(8.*g_engine.output_width*g_engine.output_height/(double(g_engine.width)*g_engine.height))),8u,128u);
    sampling::publish(!g_render_scale.changed && g_enabled && g_extra_jitter && !g_engine.failed && g_done_frame + 1 == g_frame.load(),g_strength,g_frame.load(),phases);
    g_last_shifted = sampling::shifted.exchange(0);
    g_last_reconstructed = sampling::reconstructed.exchange(0);
    g_last_missed = sampling::missed.exchange(0);
    const auto ao_edges = sampling::ao_edges.exchange(0);
    const auto post_expanded = postprocess::expanded.exchange(0);
#ifdef TEW2_RELEASE
    constexpr bool periodic_log = false;
#else
    constexpr bool periodic_log = true;
#endif
    if (periodic_log && (g_frame == 120 || (g_extra_jitter && g_frame % 600 == 0))) {
        const std::lock_guard lock(sampling::mutex);
        log("Sampling frame=%llu enabled=%d offset=(%g,%g) projection=%llu camera=%llu missing=%llu contexts=%zu layouts=%zu ao_edges=%llu sr_posts=%llu",
            g_frame.load(),g_extra_jitter,sampling::sample[0],sampling::sample[1],g_last_shifted,g_last_reconstructed,g_last_missed,
            sampling::contexts.size(),sampling::layouts.size(),ao_edges,post_expanded);
        log("Jitter submissions=%llu phase_mismatch=%llu mixed=%llu max_frame_age=%llu",sampling::submissions,
            sampling::delayed_submissions,sampling::mixed_submissions,sampling::max_submission_age);
    }
}
void overlay(effect_runtime *) {
    if (ImGui::Checkbox("DLSS / DLAA (F8)",&g_enabled)) { g_reset_sampling = true; save_settings(); }
    {
        const std::lock_guard lock(g_engine_mutex);
        if (!g_enabled) ImGui::Text("Native TAA %ux%u -> %ux%u",g_taa_width,g_taa_height,g_output_width,g_output_height);
        else if (g_engine.failed) ImGui::Text("DLAA failed: 0x%08x (see tew2dlss.log)",g_engine.last_error);
        else if (g_done_frame + 2 >= g_frame.load() && g_done_frame)
            ImGui::Text("%s %ux%u -> %ux%u",g_engine.width==g_engine.output_width && g_engine.height==g_engine.output_height ? "DLAA" : "DLSS SR",g_engine.width,g_engine.height,g_engine.output_width,g_engine.output_height);
        else ImGui::TextUnformatted("Waiting for the TAA pass. Select TAA and load gameplay.");
    }
    if(ImGui::Combo("Mode",&g_quality,"DLAA (native)\0Quality\0Balanced\0Performance\0Ultra Performance\0")){g_reset_sampling=true;{const std::lock_guard lock(g_engine_mutex);if(g_engine.failed)g_engine.stop();}save_settings();}
    ImGui::TextWrapped("Mode sets render resolution for both native TAA and DLSS. F8 switches reconstruction at the same input resolution.");
    if(g_quality>0 && g_render_scale.unavailable)ImGui::TextUnformatted("Render scaling is unavailable for this executable.");
    int model_index = 0;
    for (unsigned i=0;i<std::size(kModels);++i) if (kModels[i]==g_model) model_index=int(i);
    if (ImGui::Combo("DLSS model",&model_index,"Default\0E (deprecated)\0F (deprecated)\0J\0K\0L\0M\0")) {
        g_model=kModels[model_index];g_reset_sampling=true;{const std::lock_guard lock(g_engine_mutex);if(g_engine.failed)g_engine.stop();}save_settings();
    }
    float sharpening = g_sharpness*100;
    if (ImGui::SliderFloat("Sharpening",&sharpening,0,100,"%.0f%%")) {g_sharpness=sharpening*.01f;save_settings();}
#ifndef TEW2_RELEASE
    if (ImGui::Button(perf::running ? "Measuring..." : "Compare on/off")) perf::start();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Measures FPS with your settings, add-on on and then off. Stand still; it beeps when done.");
    if (!perf::running && perf::fps[1] > 0) ImGui::Text("On: %.0f FPS   Off: %.0f FPS", perf::fps[0], perf::fps[1]);
#endif
    if (ImGui::Checkbox("Keep sparks bright",&g_keep_sparks)) save_settings();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Restores small bright particles that DLSS dims.");
    bool changed = ImGui::Checkbox("Extra jitter",&g_extra_jitter);
    ImGui::BeginDisabled(!g_extra_jitter);
    float strength_percent = g_strength*100;
    if (ImGui::SliderFloat("Jitter strength",&strength_percent,0,100,"%.0f%%")) {
        g_strength = strength_percent/100; changed = true;
    }
    ImGui::EndDisabled();
    if (changed) { g_reset_sampling = true; save_settings(); }
#ifdef TEW2_RELEASE
    ImGui::TextUnformatted("Version " TEW2_VERSION);
#else
    float sample[2]{}; sampling::current(sample);
    ImGui::Text("Rendered jitter: %.3f, %.3f pixels",sample[0],sample[1]);
    ImGui::Text("Projection/camera copies last frame: %llu/%llu; missing inputs: %llu",g_last_shifted,g_last_reconstructed,g_last_missed);
    ImGui::TextWrapped("Extra jitter uses a sequence matched to the render/output ratio, scene viewport offsets and GPU camera copies. Opaque and transparent colour share the same sampling and are reconstructed together.");
    ImGui::TextWrapped("F10 compares flicker across settings: stand still, about 30 seconds, it beeps when done.");
    ImGui::TextWrapped("F11 records three frames of metadata. Default HDR focus saves first-frame colour, native/DLAA outputs, bloom and game exposure in either mode, cropping full-sized textures to the central half. Capture temporal inputs selects the older colour/motion replay focus. Limits: 64 MiB constants, 96 MiB textures.");
    {
        const std::lock_guard lock(g_jitter_mutex);
        ImGui::Text("CPU updates: %llu; TAA candidates: %llu", g_update_count.load(), g_candidate_count.load());
        if (g_jitter.frame + 2 >= g_frame.load())
            ImGui::Text("Native TAA parameters: %.6f, %.6f (phase %.0f)", g_jitter.x, g_jitter.y, g_jitter.phase);
        else ImGui::TextUnformatted("Native TAA parameter shadow: waiting");
    }
    {
        const std::lock_guard lock(capture::g_mutex);
        if (ImGui::Checkbox("Capture temporal inputs",&g_capture_temporal_inputs)) save_settings();
        if (ImGui::Button("Capture three frames (F11)")) capture::g_requested = true;
        ImGui::TextWrapped("%s", capture::g_status.c_str());
    }
#endif
    ImGui::Separator();
    if (ImGui::Checkbox("Enable hotkeys", &g_hotkeys))
        save_settings();
}
bool start(const tew2::Host *host) {
    reshade::internal::get_reshade_module_handle(host->reshade);
    reshade::internal::get_current_module_handle(host->owner);
    imgui_function_table_instance() = host->imgui;
    static tew2::Host copy;
    copy = *host;
    capture::g_host = &copy;
    g_dir = host->dir;
    g_ini = std::wstring(host->dir) + L"\\tew2dlss.ini";
    g_enabled = GetPrivateProfileIntW(L"tew2dlss", L"Enabled", 1, g_ini.c_str()) != 0;
    g_hotkeys = GetPrivateProfileIntW(L"tew2dlss", L"EnableHotkeys", 1, g_ini.c_str()) != 0;
    g_quality=(std::clamp)(int(GetPrivateProfileIntW(L"tew2dlss",L"Quality",0,g_ini.c_str())),0,4);
    const unsigned saved_model = GetPrivateProfileIntW(L"tew2dlss",L"Model",0,g_ini.c_str());
    g_model = 0;for (auto model:kModels) if (model==saved_model) g_model=model;
    g_sharpness = (std::clamp)(int(GetPrivateProfileIntW(L"tew2dlss",L"Sharpness",0,g_ini.c_str()))/100.f,0.f,1.f);
    g_capture_temporal_inputs = GetPrivateProfileIntW(L"tew2dlss",L"CaptureTemporalInputs",0,g_ini.c_str()) != 0;
    g_extra_jitter = GetPrivateProfileIntW(L"tew2dlss", L"ExtraJitter", 1, g_ini.c_str()) != 0;
    g_keep_sparks = GetPrivateProfileIntW(L"tew2dlss",L"KeepSparks",1,g_ini.c_str())!=0;
    g_strength = (std::clamp)(GetPrivateProfileIntW(L"tew2dlss",L"JitterStrength",100,g_ini.c_str())/100.f,0.f,1.f);
    QueryPerformanceFrequency(&g_tick_frequency);
    return true;
}
void reset(swapchain *, bool) {
    clear_pending();
    sampling::reset();
    postprocess::reset();
    const std::lock_guard lock(g_engine_mutex);
    g_engine.release_feature(); g_engine.forget_native_exposure(); g_done_frame = g_taa_frame = 0;g_taa_width=g_taa_height=0;
}
void destroy(device *owner) {
    g_render_scale.restore();
    capture::on_destroy_device(owner); clear_pending();
    sampling::reset();
    postprocess::reset();
    const std::lock_guard lock(g_engine_mutex);
    g_engine.forget_native_exposure(reinterpret_cast<ID3D11Device *>(owner->get_native()));
    if (g_engine.device == reinterpret_cast<ID3D11Device *>(owner->get_native())) g_engine.stop();
    g_done_frame = g_taa_frame = 0;g_taa_width=g_taa_height=0;
}
void stop() {
    g_render_scale.restore();
    capture::drop_capture(); clear_pending();
    sampling::reset();
    postprocess::reset();
    const std::lock_guard lock(g_engine_mutex);
    g_engine.stop();
}
const tew2::Core g_api{
    tew2::kVersion, sizeof(tew2::Core), start, stop,
    destroy, reset, draw, draw_indexed,
    capture::on_indirect, capture::on_dispatch, nullptr,
    capture::on_clear_target, capture::on_clear_depth, capture::on_copy_resource,
    capture::on_copy_texture, capture::on_resolve, nullptr, nullptr, update_buffer, sampling::submission,
    present, nullptr, overlay,
};
}
extern "C" __declspec(dllexport) const tew2::Core *tew2_get_core_api(uint32_t version, uint32_t size) {
    return version == tew2::kVersion && size == sizeof(tew2::Core) ? &g_api : nullptr;
}
