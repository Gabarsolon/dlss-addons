// Overlay "Compare on/off": frame, GPU pass and draw-hook CPU time with the
// add-on on and then off. Settings are restored and never saved.
#pragma once
namespace perf {
constexpr unsigned kSettle = 90, kMeasure = 240;
constexpr const char *kNames[]{"dlss", "taa"};
bool saved_enabled = false, running = false;
unsigned pass = 0, frames = 0;
LARGE_INTEGER started{}, frequency{};
double fps[2]{};

void apply(unsigned which) {
    g_enabled = saved_enabled && which == 0;
    g_reset_sampling = true;
    frames = 0;
    gpu_timer::counting = false;
    gpu_timer::clear_totals();
}
void start() {
    if (running) return;
    saved_enabled = g_enabled;
    running = true;
    pass = 0;
    QueryPerformanceFrequency(&frequency);
    log("Perf test started: enabled=%d quality=%u jitter=%d sparks=%d sharpness=%g model=%u", g_enabled, g_quality, g_extra_jitter, g_keep_sparks, g_sharpness, g_model);
    gpu_timer::active = true;
    apply(0);
}
void step(ID3D11DeviceContext *ctx) {
    if (!running) return;
    gpu_timer::next_frame(ctx);
    ++frames;
    if (frames == kSettle) {
        gpu_timer::clear_totals();
        gpu_timer::counting = true;
        QueryPerformanceCounter(&started);
    }
    if (frames < kSettle + kMeasure) return;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const double ms = 1000.0 * double(now.QuadPart - started.QuadPart) / double(frequency.QuadPart) / kMeasure;
    const unsigned n = (std::max)(gpu_timer::samples, 1u);
    fps[pass] = 1000.0 / ms;
    char text[256]{};
    int used = 0;
    for (int i = 0; i < gpu_timer::parts; ++i)
        used += snprintf(text + used, sizeof(text) - used, " %s=%.2f", gpu_timer::kParts[i], gpu_timer::part_ms[i] / n);
    log("Perf %-4s frame=%.2f ms (%.0f fps) gpu_frame=%.2f hook_cpu=%.2f gpu:%s samples=%u", kNames[pass], ms, 1000.0 / ms,
        gpu_timer::total_ms / n, 1000.0 * double(gpu_timer::hook_ticks.load()) / double(frequency.QuadPart) / kMeasure, text, gpu_timer::samples);
    if (++pass < std::size(kNames)) { apply(pass); return; }
    g_enabled = saved_enabled;
    g_reset_sampling = true;
    running = false;
    gpu_timer::active = false;
    gpu_timer::release_queries();
    log("Perf test finished");
    MessageBeep(MB_ICONASTERISK);
}
}
