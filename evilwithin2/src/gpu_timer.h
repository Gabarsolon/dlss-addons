// Per-pass GPU timestamps for the performance measurement. Idle unless a test
// runs: every entry point then costs one flag load.
#pragma once
namespace gpu_timer {
enum Part { dlss_eval, final_pass, haze, depth, post, parts };
constexpr const char *kParts[]{"dlss", "final", "haze", "depth", "post_fullres"};
constexpr unsigned kMarks = 96;
struct Mark { ID3D11Query *begin = nullptr, *end = nullptr; int part = 0; bool closed = false; };
struct Frame { ID3D11Query *disjoint = nullptr, *first = nullptr, *last = nullptr; Mark marks[kMarks]; unsigned used = 0; bool pending = false; } frames[6];
std::atomic<bool> active{false};
std::atomic<long long> hook_ticks{0};
unsigned current = 0;
bool open = false, counting = false;
double total_ms = 0, part_ms[parts]{};
unsigned samples = 0;

// CPU time spent in the draw hooks, on every recording thread.
struct Hook {
    LARGE_INTEGER start{};
    Hook() { if (active.load(std::memory_order_relaxed)) QueryPerformanceCounter(&start); }
    ~Hook() {
        if (!start.QuadPart) return;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        hook_ticks += now.QuadPart - start.QuadPart;
    }
};
void clear_totals() {
    total_ms = 0;
    for (auto &value : part_ms) value = 0;
    samples = 0;
    hook_ticks = 0;
}
ID3D11Query *make(ID3D11DeviceContext *ctx, D3D11_QUERY type) {
    ID3D11Device *device = nullptr;
    ctx->GetDevice(&device);
    const D3D11_QUERY_DESC desc{type, 0};
    ID3D11Query *query = nullptr;
    device->CreateQuery(&desc, &query);
    device->Release();
    return query;
}
int begin(ID3D11DeviceContext *ctx, Part part) {
    if (!active.load(std::memory_order_relaxed) || !open || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return -1;
    auto &frame = frames[current];
    if (frame.used >= kMarks) return -1;
    auto &mark = frame.marks[frame.used];
    if (!mark.begin) mark.begin = make(ctx, D3D11_QUERY_TIMESTAMP);
    if (!mark.end) mark.end = make(ctx, D3D11_QUERY_TIMESTAMP);
    if (!mark.begin || !mark.end) return -1;
    mark.part = part;
    mark.closed = false;
    ctx->End(mark.begin);
    return int(frame.used++);
}
void end(ID3D11DeviceContext *ctx, int index) {
    if (index < 0 || !open) return;
    auto &mark = frames[current].marks[index];
    ctx->End(mark.end);
    mark.closed = true;
}
struct Scope {
    ID3D11DeviceContext *ctx;
    int index;
    Scope(ID3D11DeviceContext *context, Part part) : ctx(context), index(begin(context, part)) {}
    ~Scope() { end(ctx, index); }
};
bool read(ID3D11DeviceContext *ctx, ID3D11Query *query, void *value, UINT size) {
    return ctx->GetData(query, value, size, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
}
void collect(ID3D11DeviceContext *ctx) {
    for (auto &frame : frames) {
        if (!frame.pending) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
        UINT64 first = 0, last = 0;
        if (!read(ctx, frame.disjoint, &clock, sizeof(clock)) || !read(ctx, frame.first, &first, sizeof(first)) ||
            !read(ctx, frame.last, &last, sizeof(last))) continue;
        frame.pending = false;
        if (clock.Disjoint || !clock.Frequency || !counting) continue;
        const double scale = 1000.0 / double(clock.Frequency);
        total_ms += double(last - first) * scale;
        for (unsigned i = 0; i < frame.used; ++i) {
            auto &mark = frame.marks[i];
            UINT64 a = 0, b = 0;
            if (mark.closed && read(ctx, mark.begin, &a, sizeof(a)) && read(ctx, mark.end, &b, sizeof(b)))
                part_ms[mark.part] += double(b - a) * scale;
        }
        ++samples;
    }
}
// Call once per present while active: closes the frame and opens the next.
void next_frame(ID3D11DeviceContext *ctx) {
    if (open) {
        auto &frame = frames[current];
        ctx->End(frame.last);
        ctx->End(frame.disjoint);
        frame.pending = true;
        open = false;
        current = (current + 1) % std::size(frames);
    }
    collect(ctx);
    auto &frame = frames[current];
    if (!active.load(std::memory_order_relaxed) || frame.pending) return;
    if (!frame.disjoint) frame.disjoint = make(ctx, D3D11_QUERY_TIMESTAMP_DISJOINT);
    if (!frame.first) frame.first = make(ctx, D3D11_QUERY_TIMESTAMP);
    if (!frame.last) frame.last = make(ctx, D3D11_QUERY_TIMESTAMP);
    if (!frame.disjoint || !frame.first || !frame.last) return;
    frame.used = 0;
    ctx->Begin(frame.disjoint);
    ctx->End(frame.first);
    open = true;
}
void release_queries() {
    for (auto &frame : frames) {
        release(frame.disjoint); release(frame.first); release(frame.last);
        for (auto &mark : frame.marks) { release(mark.begin); release(mark.end); }
        frame.pending = false;
        frame.used = 0;
    }
    open = false;
}
}
