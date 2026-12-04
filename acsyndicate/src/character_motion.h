// Runtime prototype: retain the original VS's final animated positions,
// then rasterize their previous-to-current displacement. No optical flow.
constexpr UINT kCharacterVertices = 65536, kCharacterLargeVertices = 131072, kCharacterStride = 16;
const char kCharacterMotionVertexSource[] = R"(
cbuffer Settings : register(b0) { float2 Size; float2 JitterChange; float4 CaptureData; };
ByteAddressBuffer Current : register(t0);
ByteAddressBuffer Previous : register(t1);
Buffer<uint> CurrentArgs : register(t2);
Buffer<uint> PreviousArgs : register(t3);
struct Vertex {
    float4 position : SV_Position;
    float4 before : TEXCOORD0;
    nointerpolation uint valid : TEXCOORD1;
    float4 original : TEXCOORD2;
};
Vertex vs(uint id : SV_VertexID) {
    Vertex v;
    v.position = asfloat(Current.Load4(id * 16));
    v.before = asfloat(Previous.Load4(id * 16));
    v.original = v.position;
    uint flags = uint(CaptureData.x);
    uint capacity = (flags & 2) != 0 ? 131072 : 65536;
    bool good = (CurrentArgs[1] == 1 || (flags & 1) != 0) && CurrentArgs[1] > 0 &&
        CurrentArgs[1] <= 64 && CurrentArgs[0] <= capacity / max(CurrentArgs[1], 1);
    // FirstInstance and the VS's InstanceID are compacted frame-local indices.
    // Mesh topology must match; world-space correspondence is checked below.
    [unroll] for (uint i = 0; i < 4; ++i) good = good && CurrentArgs[i] == PreviousArgs[i];
    v.valid = good;
    return v;
}
)";
const char kCharacterMotionPixelSource[] = R"(
cbuffer Settings : register(b0) { float2 Size; float2 JitterChange; float4 CaptureData; };
cbuffer CurrentCamera : register(b1) { float4 Now[31]; };
cbuffer PreviousCamera : register(b2) { float4 Last[31]; };
Texture2D<float> SceneDepth : register(t0);
Texture2D<float4> MovingMarks : register(t1);
#ifdef CHARACTER_MOTION_DEBUG
RWStructuredBuffer<uint> Counts : register(u1);
void note(uint reason) { uint ignored; InterlockedAdd(Counts[uint(CaptureData.y) * 8 + reason], 1, ignored); }
#else
void note(uint reason) { }
#endif
struct Result { float4 velocity : SV_Target; float errorDepth : SV_Depth; };
Result ps(float4 position : SV_Position, float4 before : TEXCOORD0,
          nointerpolation uint valid : TEXCOORD1, float4 original : TEXCOORD2) {
    if (!valid || !all(isfinite(before)) || before.w <= 0) { note(1); discard; }
    if (MovingMarks.Load(int3(position.xy, 0)).a <= 0.5) { note(6); discard; }
    float scene = SceneDepth.Load(int3(position.xy, 0));
    if (!isfinite(scene)) { note(2); discard; }
    if (!all(isfinite(original)) || abs(original.w) < 0.000001) { note(3); discard; }
    float4 currentClip = original / original.w;
    float4 oldClip = before / before.w;
    float4 currentWorld = float4(dot(currentClip, Now[27]), dot(currentClip, Now[28]), dot(currentClip, Now[29]), dot(currentClip, Now[30]));
    float4 oldWorld = float4(dot(oldClip, Last[27]), dot(oldClip, Last[28]), dot(oldClip, Last[29]), dot(oldClip, Last[30]));
    if (!all(isfinite(currentWorld)) || !all(isfinite(oldWorld)) || abs(currentWorld.w) < 0.000001 || abs(oldWorld.w) < 0.000001) { note(3); discard; }
    float distance = length(currentWorld.xyz / currentWorld.w - oldWorld.xyz / oldWorld.w);
    if (!isfinite(distance) || distance > 1.0) { note(4); discard; }
    // Rigid carts at rest inherit correct camera motion already. Reconstructed
    // positions can differ by sub-millimetre float noise; do not override those
    // pixels or alternate between two nearly identical vector sources.
    if ((uint(CaptureData.x) & 4) != 0 && distance <= 0.001) { note(4); discard; }
    float4 sceneClip = float4(currentClip.xy, (scene - CaptureData.z) * CaptureData.w, 1);
    float4 sceneWorld = float4(dot(sceneClip, Now[27]), dot(sceneClip, Now[28]), dot(sceneClip, Now[29]), dot(sceneClip, Now[30]));
    if (!all(isfinite(sceneWorld)) || abs(sceneWorld.w) < 0.000001) { note(3); discard; }
    // Skin/depth geometry differ slightly. Restrict tolerance to marked moving
    // pixels and use the smallest error across candidates via our private DSV.
    float error = length(sceneWorld.xyz / sceneWorld.w - currentWorld.xyz / currentWorld.w);
    if (!isfinite(error) || error > 0.02) { note(2); discard; }
    if (abs(scene - position.z) > max(0.000002, abs(scene) * 0.00005)) note(7);
    float2 oldPixel = (before.xy / before.w * float2(0.5, -0.5) + 0.5) * Size;
    float2 motion = oldPixel - position.xy + JitterChange;
    if (!all(isfinite(motion)) || any(abs(motion) > Size * 0.25)) { note(5); discard; }
    note(0);
    Result r; r.velocity = float4(motion, 1, distance); r.errorDepth = saturate(error / 0.02); return r;
}
)";
const char kCharacterMotionMergeSource[] = R"(
Texture2D<float4> Characters : register(t0);
RWTexture2D<float2> Motion : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w, h; Motion.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    float4 value = Characters.Load(int3(id.xy, 0));
    if (value.z > 0.5) Motion[id.xy] = value.xy;
}
)";

std::mutex g_character_motion_mutex;
struct CharacterMotionKey {
    uint64_t arguments, vertex_buffer, indices;
    UINT offset, shader, vertex_offset, index_offset, vertex_stride, index_format, occurrence = 0;
    bool same_batch(const CharacterMotionKey &b) const {
        return arguments == b.arguments && vertex_buffer == b.vertex_buffer && indices == b.indices && offset == b.offset && shader == b.shader &&
            vertex_offset == b.vertex_offset && index_offset == b.index_offset && vertex_stride == b.vertex_stride && index_format == b.index_format;
    }
    bool operator==(const CharacterMotionKey &b) const { return same_batch(b) && occurrence == b.occurrence; }
};
struct CharacterMotionHash {
    size_t operator()(const CharacterMotionKey &v) const {
        return size_t(v.arguments ^ (v.vertex_buffer << 7) ^ (v.indices >> 3) ^ (uint64_t(v.offset) << 32) ^ v.shader ^ (uint64_t(v.occurrence) << 19));
    }
};
struct CharacterMotionDraw {
    ID3D11Buffer *positions[2] = {}, *args[2] = {};
    ID3D11ShaderResourceView *position_views[2] = {}, *argument_views[2] = {};
    ID3D11Buffer *source_args = nullptr, *source_vertices = nullptr, *source_indices = nullptr;
    ID3D11Buffer *vertex_ring[3] = {};
    uint64_t ring_frames[3] = { ~0ull, ~0ull, ~0ull };
    ID3D11Buffer *ring_order[3] = {};
    unsigned ring_size = 0, ring_matches = 0;
    bool ring_ready = true;
    ID3D11GeometryShader *stream = nullptr;
    ID3D11RasterizerState *rasterizer = nullptr;
    D3D11_RECT scissors[16] = {};
    UINT scissor_count = 0;
    float min_depth = 0, max_depth = 1;
    D3D11_DEPTH_STENCIL_DESC source_depth = {};
    UINT source_stencil = 0;
    uint64_t frame[2] = { ~0ull, ~0ull };
    float jitter[2][2] = {};
    UINT width = 0, height = 0;
    UINT capacity = kCharacterVertices;
    void drop() {
        for (auto *&v : position_views) release(v);
        for (auto *&v : argument_views) release(v);
        for (auto *&v : vertex_ring) release(v);
        for (auto *&v : positions) release(v);
        for (auto *&v : args) release(v);
        release(source_args); release(source_vertices); release(source_indices); release(stream); release(rasterizer);
    }
};

void observe_character_ring(CharacterMotionDraw &draw, ID3D11Buffer *buffer, uint64_t frame)
{
    bool known = false;
    for (unsigned i = 0; i < draw.ring_size; ++i) known |= draw.vertex_ring[i] == buffer;
    if (!known && draw.ring_size == 3)
    {
        for (auto *&v : draw.vertex_ring) release(v);
        draw.ring_size = draw.ring_matches = 0;
        for (auto &v : draw.ring_frames) v = ~0ull;
        draw.frame[0] = draw.frame[1] = ~0ull;
    }
    if (!known) { draw.vertex_ring[draw.ring_size++] = buffer; buffer->AddRef(); }
    const unsigned at = unsigned(frame % 3);
    if (draw.ring_frames[at] != ~0ull && draw.ring_frames[at] + 3 == frame && draw.ring_order[at] == buffer)
        ++draw.ring_matches;
    else draw.ring_matches = 0;
    draw.ring_frames[at] = frame; draw.ring_order[at] = buffer;
    draw.ring_ready = draw.ring_size == 3 && draw.ring_matches >= 3;
}
std::unordered_map<CharacterMotionKey, CharacterMotionDraw, CharacterMotionHash> g_character_motion_draws;
std::atomic<bool> g_character_motion_enabled{ false };
std::atomic<bool> g_character_motion_user_enabled{ true };
std::atomic<bool> g_vehicle_motion_user_enabled{ false };
std::atomic<bool> g_vehicle_motion_separate{ false };
std::atomic<bool> g_character_motion_setting_changed{ false };
#ifdef ACS_DEV
int g_character_motion_override = -1;
#else
constexpr int g_character_motion_override = -1;
#endif
bool g_character_motion_capture = false;
ID3D11VertexShader *g_character_motion_vs = nullptr;
ID3D11PixelShader *g_character_motion_ps = nullptr;
ID3D11PixelShader *g_character_motion_debug_ps = nullptr;
ID3D11Buffer *g_character_motion_counts = nullptr, *g_character_motion_counts_read = nullptr;
ID3D11UnorderedAccessView *g_character_motion_counts_uav = nullptr;
ID3D11ComputeShader *g_character_motion_merge = nullptr;
ID3D11Buffer *g_character_motion_constants = nullptr;
ID3D11Buffer *g_character_motion_cameras[2] = {};
uint64_t g_character_camera_frames[2] = { ~0ull, ~0ull };
ID3D11RasterizerState *g_character_motion_raster = nullptr;
ID3D11DepthStencilState *g_character_surface_test = nullptr;
ID3D11Texture2D *g_character_surface_depth = nullptr;
ID3D11DepthStencilView *g_character_surface_dsv = nullptr;
ID3D11Texture2D *g_character_motion_texture = nullptr;
ID3D11RenderTargetView *g_character_motion_rtv = nullptr;
ID3D11ShaderResourceView *g_character_motion_view = nullptr;
UINT g_character_motion_width = 0, g_character_motion_height = 0;
uint64_t g_character_motion_rendered = ~0ull;
ID3D11Resource *g_character_geometry_depth = nullptr;
uint64_t g_character_geometry_depth_frame = ~0ull;
ID3D11Texture2D *g_character_geometry_snapshot = nullptr;
uint64_t g_character_geometry_snapshot_frame = ~0ull;

bool make_character_motion_draw(ID3D11Device *device, CharacterMotionDraw &draw,
    const CharacterShader &shader, ID3D11Buffer *arguments, ID3D11Buffer *vertices, ID3D11Buffer *indices)
{
    const D3D11_SO_DECLARATION_ENTRY outputs[] = { { 0, "SV_Position", 0, 0, 4, 0 } };
    const UINT stride = kCharacterStride;
    if (FAILED(device->CreateGeometryShaderWithStreamOutput(shader.bytes.data(), shader.bytes.size(), outputs, 1,
        &stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &draw.stream))) return false;
    D3D11_BUFFER_DESC desc = {};
    draw.capacity = shader.hash == 0x6ce3b66e ? kCharacterLargeVertices : kCharacterVertices;
    desc.ByteWidth = draw.capacity * kCharacterStride;
    desc.BindFlags = D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    D3D11_SHADER_RESOURCE_VIEW_DESC view = {};
    view.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    view.Format = DXGI_FORMAT_R32_TYPELESS;
    view.BufferEx.NumElements = desc.ByteWidth / 4;
    view.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    for (unsigned i = 0; i < 2; ++i)
        if (FAILED(device->CreateBuffer(&desc, nullptr, &draw.positions[i])) ||
            FAILED(device->CreateShaderResourceView(draw.positions[i], &view, &draw.position_views[i]))) return false;
    desc.ByteWidth = 20;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = 0;
    view = {};
    view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    view.Format = DXGI_FORMAT_R32_UINT;
    view.Buffer.NumElements = 5;
    for (unsigned i = 0; i < 2; ++i)
        if (FAILED(device->CreateBuffer(&desc, nullptr, &draw.args[i])) ||
            FAILED(device->CreateShaderResourceView(draw.args[i], &view, &draw.argument_views[i]))) return false;
    draw.source_args = arguments; arguments->AddRef();
    draw.source_vertices = vertices; if (vertices) vertices->AddRef();
    draw.source_indices = indices; if (indices) indices->AddRef();
    return true;
}

void capture_character_motion(ID3D11DeviceContext *context, uint32_t pixel, ID3D11Buffer *arguments, uint64_t offset)
{
    const bool moving_stencil = moving_geometry_stencil(context);
    if (!g_character_motion_enabled.load(std::memory_order_relaxed) || t_character_replay || (!character_motion_material(pixel) && !moving_stencil) ||
        offset > UINT_MAX || g_upload_width.load() == 0 || g_upload_screen_width.load() == 0 ||
        g_upload_width.load() > g_upload_screen_width.load()) return;
    const std::shared_lock<std::shared_mutex> callback(g_upload_callbacks);
    if (g_upload_stopping.load(std::memory_order_acquire)) return;
    D3D11_VIEWPORT viewport = {}; UINT n = 1;
    context->RSGetViewports(&n, &viewport);
    if (n != 1 || viewport.TopLeftX != 0 || viewport.TopLeftY != 0 || viewport.MaxDepth <= viewport.MinDepth ||
        viewport.Width != float(g_upload_width.load()) || viewport.Height != float(g_upload_height.load())) return;
    D3D11_PRIMITIVE_TOPOLOGY topology;
    context->IAGetPrimitiveTopology(&topology);
    if (topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) return;
    ID3D11RenderTargetView *targets[4] = {};
    context->OMGetRenderTargets(4, targets, nullptr);
    bool geometry = true;
    for (auto *&target : targets) { geometry &= target != nullptr; release(target); }
    if (!geometry) return;
    ID3D11GeometryShader *gs = nullptr; ID3D11HullShader *hs = nullptr; ID3D11DomainShader *ds = nullptr;
    context->GSGetShader(&gs, nullptr, nullptr); context->HSGetShader(&hs, nullptr, nullptr); context->DSGetShader(&ds, nullptr, nullptr);
    bool supported = gs == nullptr && hs == nullptr && ds == nullptr;
    release(gs); release(hs); release(ds);
    ID3D11Buffer *streams[4] = {};
    context->SOGetTargets(4, streams);
    for (auto *&stream : streams) { supported &= stream == nullptr; release(stream); }
    if (!supported) return;
    D3D11_BUFFER_DESC source = {}; arguments->GetDesc(&source);
    if (offset > source.ByteWidth || 20 > source.ByteWidth - offset) return;
    ID3D11VertexShader *vertex = nullptr;
    context->VSGetShader(&vertex, nullptr, nullptr);
    const uint64_t vertex_id = reinterpret_cast<uint64_t>(vertex);
    CharacterShader shader = {};
    {
        const std::lock_guard<std::mutex> shaders(g_character_shaders_mutex);
        const auto found = g_character_shaders.find(reinterpret_cast<uint64_t>(vertex));
        if (found != g_character_shaders.end() && (found->second.hash == 0x38ea9a50 || found->second.hash == 0xe559b64f ||
            found->second.hash == 0xacfbb943 || found->second.hash == 0x87b7d6f7 || found->second.hash == 0x765d34e8 ||
            found->second.hash == 0xfc0c0beb || found->second.hash == 0x6ac9b637 || found->second.hash == 0x6ce3b66e ||
            found->second.hash == 0xb2aae8b6 || found->second.hash == 0x402ae144 || found->second.hash == 0xb1550286 ||
            found->second.hash == 0xf0dd0af9 || (found->second.hash == 0x66cdc958 && moving_stencil)))
            { shader.hash = found->second.hash; shader.stage = found->second.stage; }
    }
    release(vertex);
    if (shader.hash == 0) return;
    const bool is_vehicle = shader.hash == 0x66cdc958 || shader.hash == 0x6ac9b637;
    if (is_vehicle ? (!g_vehicle_motion_user_enabled.load() || g_upload_width.load() + 8 >= g_upload_screen_width.load()) : !g_character_motion_user_enabled.load()) return;
    const auto frame = g_upload_frame.load();
    ID3D11Buffer *camera = nullptr;
    context->VSGetConstantBuffers(2, 1, &camera);
    CameraUpload upload = {};
    const bool fresh = camera != nullptr && camera_upload(reinterpret_cast<uint64_t>(camera), upload) &&
        upload.frame == frame && upload.native_valid && (!upload.corrected || upload.projection);
    release(camera);
    if (!fresh) return;
    ID3D11Buffer *vb = nullptr, *ib = nullptr; UINT stride = 0, vb_offset = 0, ib_offset = 0; DXGI_FORMAT index_format;
    context->IAGetVertexBuffers(0, 1, &vb, &stride, &vb_offset);
    context->IAGetIndexBuffer(&ib, &index_format, &ib_offset);
    D3D11_BUFFER_DESC vertex_desc = {}; if (vb) vb->GetDesc(&vertex_desc);
    const uint64_t vertex_key = shader.hash == 0xe559b64f ? vertex_desc.ByteWidth : reinterpret_cast<uint64_t>(vb);
    CharacterMotionKey key = { reinterpret_cast<uint64_t>(arguments), vertex_key, reinterpret_cast<uint64_t>(ib), UINT(offset), shader.hash, vb_offset, ib_offset, stride, UINT(index_format) };
    const std::lock_guard<std::mutex> lock(g_character_motion_mutex);
    const bool vehicle = shader.hash == 0x66cdc958 || shader.hash == 0x6ac9b637;
    auto vehicle_key = [](const CharacterMotionKey &k) { return k.shader == 0x66cdc958 || k.shader == 0x6ac9b637; };
    size_t family_count = 0;
    for (const auto &[existing, draw] : g_character_motion_draws) family_count += vehicle_key(existing) == vehicle;
    const size_t family_limit = vehicle ? 40 : 32;
    auto it = g_character_motion_draws.find(key);
    // Separate command lists reuse argument slots within one frame. Preserve
    // every occurrence; recording order is not a persistent mesh identity.
    while (it != g_character_motion_draws.end() && it->second.frame[frame & 1] == frame && key.occurrence < 4)
    { ++key.occurrence; it = g_character_motion_draws.find(key); }
    if (key.occurrence >= 4) { release(vb); release(ib); return; }
    if (it == g_character_motion_draws.end() && family_count >= family_limit)
    {
        auto oldest = g_character_motion_draws.end(); uint64_t oldest_frame = frame;
        for (auto candidate = g_character_motion_draws.begin(); candidate != g_character_motion_draws.end(); ++candidate)
        {
            if (vehicle_key(candidate->first) != vehicle) continue;
            const auto &f = candidate->second.frame;
            const uint64_t latest = f[0] == ~0ull ? f[1] : f[1] == ~0ull ? f[0] : (f[0] > f[1] ? f[0] : f[1]);
            if (latest != ~0ull && latest + 2 < frame && latest < oldest_frame) { oldest_frame = latest; oldest = candidate; }
        }
        // Keep this and the previous frame intact; retire only inactive batches.
        if (oldest != g_character_motion_draws.end()) { oldest->second.drop(); g_character_motion_draws.erase(oldest); --family_count; }
    }
    if (it == g_character_motion_draws.end() && family_count < family_limit)
    {
        CharacterMotionDraw made;
        ID3D11Device *device = nullptr; context->GetDevice(&device);
        bool ok = false;
        {
            const std::lock_guard<std::mutex> shaders(g_character_shaders_mutex);
            const auto found = g_character_shaders.find(vertex_id);
            if (found != g_character_shaders.end() && found->second.hash == shader.hash)
                ok = make_character_motion_draw(device, made, found->second, arguments, vb, ib);
        }
        release(device);
        if (ok) it = g_character_motion_draws.emplace(key, made).first;
        else made.drop();
    }
    if (it != g_character_motion_draws.end() && shader.hash == 0xe559b64f && it->second.frame[frame & 1] != frame && vb)
        observe_character_ring(it->second, vb, frame);
    release(vb); release(ib);
    if (it == g_character_motion_draws.end()) return;
    auto &draw = it->second;
    const unsigned at = unsigned(frame & 1);
    if (draw.frame[at] == frame) return;
#ifdef ACS_DEV
    if (g_character_geometry_depth_frame != frame)
    {
        ID3D11DepthStencilView *scene_depth = nullptr; context->OMGetRenderTargets(0, nullptr, &scene_depth);
        if (scene_depth)
        {
            ID3D11Resource *resource = nullptr; scene_depth->GetResource(&resource); release(scene_depth);
            release(g_character_geometry_depth); g_character_geometry_depth = resource;
            g_character_geometry_depth_frame = frame;
            if (g_character_motion_capture)
            {
                ID3D11Texture2D *texture = nullptr;
                if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&texture))))
                {
                    D3D11_TEXTURE2D_DESC desc = {}, old = {}; texture->GetDesc(&desc);
                    if (g_character_geometry_snapshot) g_character_geometry_snapshot->GetDesc(&old);
                    if (!g_character_geometry_snapshot || old.Width != desc.Width || old.Height != desc.Height || old.Format != desc.Format)
                    {
                        release(g_character_geometry_snapshot);
                        desc.Usage = D3D11_USAGE_DEFAULT; desc.CPUAccessFlags = desc.MiscFlags = desc.BindFlags = 0;
                        ID3D11Device *device = nullptr; context->GetDevice(&device);
                        device->CreateTexture2D(&desc, nullptr, &g_character_geometry_snapshot); release(device);
                    }
                    if (g_character_geometry_snapshot)
                    {
                        context->CopyResource(g_character_geometry_snapshot, texture);
                        g_character_geometry_snapshot_frame = frame;
                    }
                    release(texture);
                }
            }
        }
    }
#endif
    ID3D11RasterizerState *rasterizer = nullptr;
    context->RSGetState(&rasterizer);
    ID3D11DepthStencilState *depth_state = nullptr;
    context->OMGetDepthStencilState(&depth_state, &draw.source_stencil);
    if (depth_state) { depth_state->GetDesc(&draw.source_depth); release(depth_state); }
    static std::atomic<unsigned> depth_logged{ 0 };
    const unsigned kind = shader.hash == 0x87b7d6f7 ? 0 : shader.hash == 0x765d34e8 ? 1 : shader.hash == 0x66cdc958 ? 2 : shader.hash == 0x6ac9b637 ? 3 : 4;
    if (!(depth_logged.fetch_or(1u << kind) & (1u << kind)))
        log_line("object depth: vs=%08x depth=%d func=%u write=%u stencil=%x cache_moving=%d", shader.hash,
            draw.source_depth.DepthEnable, draw.source_depth.DepthFunc, draw.source_depth.DepthWriteMask, draw.source_stencil, moving_stencil);
    release(draw.rasterizer); draw.rasterizer = rasterizer;
    draw.scissor_count = 16; context->RSGetScissorRects(&draw.scissor_count, draw.scissors);
    draw.min_depth = viewport.MinDepth; draw.max_depth = viewport.MaxDepth;
    if (draw.width != UINT(viewport.Width) || draw.height != UINT(viewport.Height))
    {
        draw.frame[0] = draw.frame[1] = ~0ull;
        draw.width = UINT(viewport.Width); draw.height = UINT(viewport.Height);
    }
    ID3D11PixelShader *ps = nullptr; ID3D11ClassInstance *classes[256] = {}; UINT class_count = 256;
    context->PSGetShader(&ps, classes, &class_count);
    const UINT start = 0;
    t_character_replay = true;
    context->GSSetShader(draw.stream, nullptr, 0);
    context->PSSetShader(nullptr, nullptr, 0);
    context->SOSetTargets(1, &draw.positions[at], &start);
    context->DrawIndexedInstancedIndirect(arguments, UINT(offset));
    context->SOSetTargets(0, nullptr, nullptr);
    context->GSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(ps, classes, class_count);
    t_character_replay = false;
    for (UINT i = 0; i < class_count; ++i) release(classes[i]); release(ps);
    const D3D11_BOX box = { UINT(offset), 0, 0, UINT(offset + 20), 1, 1 };
    context->CopySubresourceRegion(draw.args[at], 0, 0, 0, 0, arguments, 0, &box);
    draw.jitter[at][0] = upload.native_x + (upload.corrected ? upload.extra_x : 0);
    draw.jitter[at][1] = upload.native_y + (upload.corrected ? upload.extra_y : 0);
    draw.frame[at] = frame;
}

bool init_character_motion(ID3D11DeviceContext *context)
{
    if (g_character_motion_vs == nullptr)
    {
        ID3DBlob *code = nullptr;
        if (FAILED(D3DCompile(kCharacterMotionVertexSource, sizeof(kCharacterMotionVertexSource), nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &code, nullptr))) return false;
        HRESULT result = g_device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_character_motion_vs); release(code); if (FAILED(result)) return false;
        if (FAILED(D3DCompile(kCharacterMotionPixelSource, sizeof(kCharacterMotionPixelSource), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &code, nullptr))) return false;
        result = g_device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_character_motion_ps); release(code); if (FAILED(result)) return false;
        if (FAILED(D3DCompile(kCharacterMotionMergeSource, sizeof(kCharacterMotionMergeSource), nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, nullptr))) return false;
        result = g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_character_motion_merge); release(code); if (FAILED(result)) return false;
        D3D11_BUFFER_DESC cb = {}; cb.ByteWidth = 32; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(g_device->CreateBuffer(&cb, nullptr, &g_character_motion_constants))) return false;
        D3D11_RASTERIZER_DESC raster = {}; raster.FillMode = D3D11_FILL_SOLID; raster.CullMode = D3D11_CULL_NONE; raster.DepthClipEnable = TRUE;
        if (FAILED(g_device->CreateRasterizerState(&raster, &g_character_motion_raster))) return false;
        D3D11_DEPTH_STENCIL_DESC depth = {}; depth.DepthEnable = TRUE;
        depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        if (FAILED(g_device->CreateDepthStencilState(&depth, &g_character_surface_test))) return false;
    }
    if (!g_character_motion_ps || !g_character_motion_merge || !g_character_motion_constants || !g_character_motion_raster || !g_character_surface_test) return false;
    if (g_character_motion_cameras[0] == nullptr || g_character_motion_cameras[1] == nullptr)
    {
        const std::lock_guard<std::mutex> camera(g_depth_mutex);
        if (g_pass_copy == nullptr) return false;
        D3D11_BUFFER_DESC desc = {}; g_pass_copy->GetDesc(&desc);
        if (desc.ByteWidth < 496 || desc.ByteWidth > 4096) return false;
        desc.Usage = D3D11_USAGE_DEFAULT; desc.CPUAccessFlags = desc.MiscFlags = 0;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        for (auto *&buffer : g_character_motion_cameras) release(buffer);
        for (auto *&buffer : g_character_motion_cameras)
            if (FAILED(g_device->CreateBuffer(&desc, nullptr, &buffer))) return false;
    }
    if (g_character_motion_width != g_width || g_character_motion_height != g_height)
    {
        release(g_character_motion_rtv); release(g_character_motion_view); release(g_character_motion_texture);
        release(g_character_surface_dsv); release(g_character_surface_depth);
        D3D11_TEXTURE2D_DESC desc = {}; desc.Width = g_width; desc.Height = g_height; desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_character_motion_texture)) ||
            FAILED(g_device->CreateRenderTargetView(g_character_motion_texture, nullptr, &g_character_motion_rtv)) ||
            FAILED(g_device->CreateShaderResourceView(g_character_motion_texture, nullptr, &g_character_motion_view))) return false;
        desc.Format = DXGI_FORMAT_D32_FLOAT; desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_character_surface_depth)) ||
            FAILED(g_device->CreateDepthStencilView(g_character_surface_depth, nullptr, &g_character_surface_dsv))) return false;
        g_character_motion_width = g_width; g_character_motion_height = g_height; g_character_motion_rendered = ~0ull;
    }
    return true;
}

#ifdef ACS_DEV
bool init_character_motion_debug()
{
    if (g_character_motion_debug_ps && g_character_motion_counts_uav && g_character_motion_counts_read) return true;
    const D3D_SHADER_MACRO flags[] = { { "CHARACTER_MOTION_DEBUG", "1" }, { nullptr, nullptr } };
    ID3DBlob *code = nullptr;
    if (FAILED(D3DCompile(kCharacterMotionPixelSource, sizeof(kCharacterMotionPixelSource), nullptr, flags, nullptr, "ps", "ps_5_0", 0, 0, &code, nullptr))) return false;
    HRESULT result = g_device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_character_motion_debug_ps); release(code);
    if (FAILED(result)) return false;
    D3D11_BUFFER_DESC desc = {}; desc.ByteWidth = 5 * 8 * 4; desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; desc.StructureByteStride = 4;
    if (FAILED(g_device->CreateBuffer(&desc, nullptr, &g_character_motion_counts)) ||
        FAILED(g_device->CreateUnorderedAccessView(g_character_motion_counts, nullptr, &g_character_motion_counts_uav))) return false;
    desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0; desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(g_device->CreateBuffer(&desc, nullptr, &g_character_motion_counts_read));
}
#endif

#ifdef ACS_DEV
void capture_character_buffer(ID3D11DeviceContext *context, ID3D11Buffer *source, const std::wstring &name)
{
    if (!source) return;
    D3D11_BUFFER_DESC desc = {}; source->GetDesc(&desc);
    if (!desc.ByteWidth || desc.ByteWidth > kCharacterLargeVertices * kCharacterStride) return;
    desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
    ID3D11Buffer *read = nullptr;
    if (FAILED(g_device->CreateBuffer(&desc, nullptr, &read))) return;
    context->CopyResource(read, source);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(context->Map(read, 0, D3D11_MAP_READ, 0, &mapped)))
    {
        if (FILE *file = _wfopen((g_dir + L"\\capture\\" + name + L".bin").c_str(), L"wb"))
        { fwrite(mapped.pData, 1, desc.ByteWidth, file); fclose(file); }
        context->Unmap(read, 0);
    }
    release(read);
}
#endif

#ifdef ACS_DEV
void capture_character_history(ID3D11DeviceContext *context, CharacterMotionDraw &draw,
    const CharacterMotionKey &key, FILE *file)
{
    fprintf(file, "shader=%08x offset=%u vb=%llx frames=%llu,%llu size=%ux%u occurrence=%u capacity=%u\n",
        key.shader, key.offset, key.vertex_buffer, draw.frame[0], draw.frame[1], draw.width, draw.height, key.occurrence, draw.capacity);
    D3D11_RASTERIZER_DESC raster = {}; if (draw.rasterizer) draw.rasterizer->GetDesc(&raster);
    fprintf(file, "  depth_range=%g,%g bias=%d slope=%g clamp=%g cull=%u\n", draw.min_depth,draw.max_depth,raster.DepthBias,raster.SlopeScaledDepthBias,raster.DepthBiasClamp,raster.CullMode);
    fprintf(file, "  depth_enable=%d depth_func=%u depth_write=%u stencil=%x\n", draw.source_depth.DepthEnable,
        draw.source_depth.DepthFunc, draw.source_depth.DepthWriteMask, draw.source_stencil);
    D3D11_BUFFER_DESC desc = {}; desc.ByteWidth = 20; desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Buffer *read = nullptr;
    if (FAILED(g_device->CreateBuffer(&desc, nullptr, &read))) return;
    for (unsigned i = 0; i < 2; ++i)
    {
        if (draw.frame[i] == ~0ull) continue;
        context->CopyResource(read, draw.args[i]);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (SUCCEEDED(context->Map(read, 0, D3D11_MAP_READ, 0, &mapped)))
        {
            const auto *v = static_cast<const uint32_t *>(mapped.pData);
            fprintf(file, "  parity=%u args=%u,%u,%u,%d,%u jitter=%g,%g ring_ready=%d\n",
                i, v[0],v[1],v[2],int(v[3]),v[4],draw.jitter[i][0],draw.jitter[i][1],draw.ring_ready);
            context->Unmap(read, 0);
        }
    }
    release(read);
}
#endif

void resolve_character_motion(ID3D11DeviceContext *context)
{
    if (!g_character_motion_enabled.load() || g_cinematic_active.load() || !init_character_motion(context)) return;
    const std::lock_guard<std::mutex> lock(g_character_motion_mutex);
#ifdef ACS_DEV
    const bool capture = g_character_motion_capture && g_picture_count == 0 &&
        (g_capture == 0 || g_capture == kCaptureFrames - 1) && g_profile_round < 0 && !g_profile_draining;
    const auto capture_tick = GetTickCount64();
    if (capture) capture_texture(context, g_motion, 0, (L"character_camera_" + std::to_wstring(capture_tick)).c_str());
    if (capture) CreateDirectoryW((g_dir + L"\\capture").c_str(), nullptr);
    FILE *history_file = capture ? _wfopen((g_dir + L"\\capture\\character_history_" + std::to_wstring(capture_tick) + L".txt").c_str(), L"w") : nullptr;
    const bool debug = capture && init_character_motion_debug();
#else
    constexpr bool debug=false;
#endif
    if (g_character_motion_rendered != g_frame)
    {
        const unsigned at = unsigned(g_frame & 1), before = at ^ 1;
        {
            const std::lock_guard<std::mutex> camera(g_depth_mutex);
            context->CopyResource(g_character_motion_cameras[at], g_pass_copy);
        }
        g_character_camera_frames[at] = g_frame;
        const float clear[4] = {}; context->ClearRenderTargetView(g_character_motion_rtv, clear);
        context->ClearDepthStencilView(g_character_surface_dsv, D3D11_CLEAR_DEPTH, 1, 0);
        context->OMSetDepthStencilState(g_character_surface_test, 0);
        if (debug)
        {
            const UINT zero[4] = {}; context->ClearUnorderedAccessViewUint(g_character_motion_counts_uav, zero);
            context->OMSetRenderTargetsAndUnorderedAccessViews(1, &g_character_motion_rtv, g_character_surface_dsv, 1, 1, &g_character_motion_counts_uav, nullptr);
        }
        else context->OMSetRenderTargets(1, &g_character_motion_rtv, g_character_surface_dsv);
        context->VSSetShader(g_character_motion_vs, nullptr, 0); context->PSSetShader(debug ? g_character_motion_debug_ps : g_character_motion_ps, nullptr, 0);
        context->VSSetConstantBuffers(0, 1, &g_character_motion_constants); context->PSSetConstantBuffers(0, 1, &g_character_motion_constants);
        ID3D11Buffer *cameras[2] = { g_character_motion_cameras[at], g_character_motion_cameras[before] };
        context->PSSetConstantBuffers(1, 2, cameras);
        ID3D11ShaderResourceView *scene_inputs[2] = { g_depth_srv, g_marks };
        context->PSSetShaderResources(0, 2, scene_inputs);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const D3D11_VIEWPORT viewport = { 0, 0, float(g_width), float(g_height), 0, 1 }; context->RSSetViewports(1, &viewport);
        context->RSSetState(g_character_motion_raster);
        unsigned rendered = 0;
        for (auto it = g_character_motion_draws.begin(); it != g_character_motion_draws.end(); )
        {
            auto &draw = it->second;
#ifdef ACS_DEV
            if (history_file)
            {
                capture_character_history(context, draw, it->first, history_file);
                const auto label = L"character_positions_" + std::to_wstring(capture_tick) + L"_" + std::to_wstring(it->first.shader) + L"_" + std::to_wstring(it->first.offset) + L"_" + std::to_wstring(it->first.vertex_buffer) + L"_" + std::to_wstring(it->first.arguments) + L"_" + std::to_wstring(it->first.occurrence);
                fprintf(history_file, "  positions=%ls\n", label.c_str());
                for (unsigned parity = 0; parity < 2; ++parity)
                    capture_character_buffer(context, draw.positions[parity], label + L"_" + std::to_wstring(parity));
            }
#endif
            const uint64_t latest = draw.frame[0] == ~0ull ? draw.frame[1] : draw.frame[1] == ~0ull ? draw.frame[0] : (draw.frame[0] > draw.frame[1] ? draw.frame[0] : draw.frame[1]);
            if (latest != ~0ull && g_frame > latest + 120) { draw.drop(); it = g_character_motion_draws.erase(it); continue; }
            const bool is_vehicle = it->first.shader == 0x66cdc958 || it->first.shader == 0x6ac9b637;
            const bool family_enabled = is_vehicle ? (g_vehicle_motion_user_enabled.load() && super_resolution()) : g_character_motion_user_enabled.load();
            if (family_enabled && draw.ring_ready && g_character_camera_frames[before] != ~0ull && g_character_camera_frames[before] + 1 == g_frame &&
                draw.frame[at] == g_frame &&
                draw.width == g_width && draw.height == g_height && g_frame != g_camera_reset_frame.load())
            {
              // Try previous occurrences of this batch. The VS compares the
              // four topology arguments on the GPU, so reordered recording
              // cannot silently pair the coat with the hat. World-space and
              // depth checks remain active in the PS. No CPU readback needed.
              for (auto &[previous_key, previous] : g_character_motion_draws)
              {
                if (!it->first.same_batch(previous_key) || !previous.ring_ready || previous.frame[before] == ~0ull ||
                    previous.frame[before] + 1 != g_frame || previous.width != g_width || previous.height != g_height) continue;
                const unsigned family = it->first.shader == 0x38ea9a50 ? 0 : it->first.shader == 0xe559b64f ? 1 : it->first.shader == 0xacfbb943 ? 2 : it->first.shader == 0x87b7d6f7 ? 3 : 4;
                const bool vehicle = it->first.shader == 0x66cdc958 || it->first.shader == 0x6ac9b637;
                const float flags = (vehicle ? 1.f : 0.f) + (draw.capacity > kCharacterVertices ? 2.f : 0.f) +
                    (it->first.shader == 0x66cdc958 ? 4.f : 0.f);
                const float values[8] = { float(g_width), float(g_height), draw.jitter[at][0] - previous.jitter[before][0], draw.jitter[at][1] - previous.jitter[before][1], flags, float(family), draw.min_depth, 1.f / (draw.max_depth - draw.min_depth) };
                context->UpdateSubresource(g_character_motion_constants, 0, nullptr, values, 0, 0);
                const D3D11_VIEWPORT original_view = { 0, 0, float(g_width), float(g_height), draw.min_depth, draw.max_depth };
                context->RSSetViewports(1, &original_view);
                context->RSSetState(draw.rasterizer ? draw.rasterizer : g_character_motion_raster);
                context->RSSetScissorRects(draw.scissor_count, draw.scissors);
                ID3D11ShaderResourceView *views[4] = { draw.position_views[at], previous.position_views[before], draw.argument_views[at], previous.argument_views[before] };
                context->VSSetShaderResources(0, 4, views);
                const UINT stride = kCharacterStride, offset = 0;
                context->IASetVertexBuffers(0, 1, &draw.positions[at], &stride, &offset);
                t_character_replay = true; context->DrawAuto(); t_character_replay = false;
                ++rendered;
              }
            }
            ++it;
        }
        context->ClearState();
        g_character_motion_rendered = g_frame;
#ifdef ACS_DEV
        static uint64_t logged = 0;
        if (g_frame > logged + 300) { logged = g_frame; log_line("character motion: %u candidate pairs / %zu retained draw histories at %ux%u", rendered, g_character_motion_draws.size(), g_width, g_height); }
#endif
    }
    context->CSSetShader(g_character_motion_merge, nullptr, 0);
    context->CSSetShaderResources(0, 1, &g_character_motion_view);
    context->CSSetUnorderedAccessViews(0, 1, &g_motion_uav, nullptr);
    context->Dispatch((g_width + 7) / 8, (g_height + 7) / 8, 1);
    context->ClearState();
#ifdef ACS_DEV
    if (capture)
    {
        capture_texture(context, g_character_motion_texture, 0, (L"character_vectors_" + std::to_wstring(capture_tick)).c_str());
        capture_texture(context, g_motion, 0, (L"character_merged_" + std::to_wstring(capture_tick)).c_str());
        if (g_game_motion) capture_texture(context, g_game_motion, 0, (L"character_marks_" + std::to_wstring(capture_tick)).c_str());
        ID3D11Resource *scene_depth = nullptr; g_depth_srv->GetResource(&scene_depth);
        capture_texture(context, scene_depth, 0, (L"character_depth_" + std::to_wstring(capture_tick)).c_str()); release(scene_depth);
        if (g_character_geometry_depth && g_character_geometry_depth_frame == g_frame)
            capture_texture(context, g_character_geometry_depth, 0, (L"character_geometry_depth_" + std::to_wstring(capture_tick)).c_str());
        if (g_character_geometry_snapshot && g_character_geometry_snapshot_frame == g_frame)
            capture_texture(context, g_character_geometry_snapshot, 0, (L"character_geometry_snapshot_" + std::to_wstring(capture_tick)).c_str());
        for (unsigned parity = 0; parity < 2; ++parity)
            capture_character_buffer(context, g_character_motion_cameras[parity], L"character_camera_constants_" + std::to_wstring(capture_tick) + L"_" + std::to_wstring(parity));
        capture_write(context);
        g_character_motion_capture = false;
        log_line("character motion: capture done %llu", capture_tick);
    }
    if (debug && history_file)
    {
        context->CopyResource(g_character_motion_counts_read, g_character_motion_counts);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (SUCCEEDED(context->Map(g_character_motion_counts_read, 0, D3D11_MAP_READ, 0, &mapped)))
        {
            const auto *v = static_cast<const uint32_t *>(mapped.pData);
            for (unsigned family = 0; family < 5; ++family)
                fprintf(history_file, "counter family=%u valid=%u args=%u depth=%u invalid_world=%u distance=%u motion=%u mask=%u relaxed=%u\n",
                    family,v[family*8],v[family*8+1],v[family*8+2],v[family*8+3],v[family*8+4],v[family*8+5],v[family*8+6],v[family*8+7]);
            context->Unmap(g_character_motion_counts_read, 0);
        }
    }
    if (history_file) fclose(history_file);
#endif
}

void character_motion_control()
{
    const bool user_changed = g_character_motion_setting_changed.exchange(false);
#ifdef ACS_DEV
    if (user_changed) g_character_motion_override = -1;
#endif
    const bool requested = (g_character_motion_user_enabled.load() || g_vehicle_motion_user_enabled.load()) && g_character_motion_override != 0;
    const bool changed = g_character_motion_enabled.exchange(requested) != requested;
    if (changed || user_changed)
    {
        const std::lock_guard<std::mutex> lock(g_character_motion_mutex);
        for (auto &[key, draw] : g_character_motion_draws) draw.frame[0] = draw.frame[1] = ~0ull;
        g_character_motion_rendered = ~0ull; g_camera_reset_frame.store(g_upload_frame.load() + 1);
        log_line("character motion: prototype %s", requested ? "enabled" : "disabled");
    }
#ifdef ACS_DEV
    static ULONGLONG looked = 0;
    if (g_dir.empty() || GetTickCount64() < looked + 250) return;
    looked = GetTickCount64();
    if (DeleteFileW((g_dir + L"\\run_character_motion_capture").c_str())) g_character_motion_capture = true;
    const auto path = g_dir + L"\\run_character_motion";
    FILE *file = _wfopen(path.c_str(), L"r"); if (!file) return;
    int enabled = -1; const int fields = fscanf(file, "%d", &enabled); fclose(file); DeleteFileW(path.c_str());
    if (fields == 1 && (enabled == 0 || enabled == 1))
    {
        g_character_motion_override = enabled;
        g_character_motion_enabled.store(enabled != 0 && (g_character_motion_user_enabled.load() || g_vehicle_motion_user_enabled.load()));
        const std::lock_guard<std::mutex> lock(g_character_motion_mutex);
        for (auto &[key, draw] : g_character_motion_draws) draw.frame[0] = draw.frame[1] = ~0ull;
        g_character_motion_rendered = ~0ull;
        g_camera_reset_frame.store(g_upload_frame.load() + 1);
        log_line("character motion: prototype %s", enabled ? "enabled" : "disabled");
    }
#endif
}

void stop_character_motion()
{
    for (auto &[key, draw] : g_character_motion_draws) draw.drop();
    g_character_motion_draws.clear();
    release(g_character_motion_vs); release(g_character_motion_ps); release(g_character_motion_merge);
    release(g_character_motion_debug_ps); release(g_character_motion_counts); release(g_character_motion_counts_read); release(g_character_motion_counts_uav);
    for (auto *&buffer : g_character_motion_cameras) release(buffer);
    release(g_character_motion_constants); release(g_character_motion_raster);
    release(g_character_surface_test); release(g_character_surface_dsv); release(g_character_surface_depth);
    release(g_character_motion_rtv); release(g_character_motion_view); release(g_character_motion_texture);
    release(g_character_geometry_depth);
    release(g_character_geometry_snapshot);
}
