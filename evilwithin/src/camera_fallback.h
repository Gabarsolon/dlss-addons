// Included by core.cpp. Camera history from the lighting/fog passes, independent of blur.
// GPU copies only: retain two bounded constant buffers and one depth SRV for this frame.
namespace camera_fallback {

// Convert the previous camera-relative inverse matrix into projection rows once per frame.
// Pack the existing motion shader's layout, using the origin delta to avoid large-world
// cancellation: current relative position + current origin - previous origin.
constexpr char kPackCamera[] = R"(
cbuffer Current : register(b0) { float4 C[6]; };
cbuffer Previous : register(b1) { float4 P[6]; };
RWStructuredBuffer<float4> Packed : register(u0);
float4 cofactors(float4 a, float4 b, float4 c) {
    return float4(dot(a.yzw, cross(b.yzw,c.yzw)), -dot(a.xzw, cross(b.xzw,c.xzw)),
        dot(a.xyw, cross(b.xyw,c.xyw)), -dot(a.xyz, cross(b.xyz,c.xyz)));
}
[numthreads(1,1,1)] void main(uint3 id : SV_DispatchThreadID) {
    float4 a = cofactors(P[2],P[3],P[4]), b = -cofactors(P[1],P[3],P[4]);
    float4 c = cofactors(P[1],P[2],P[4]), d = -cofactors(P[1],P[2],P[3]);
    float determinant = dot(P[1],a);
    bool valid = isfinite(determinant) && abs(determinant) > 1e-8;
    float scale = valid ? rcp(determinant) : 0;
    Packed[0] = 0;
    Packed[1] = C[1]; Packed[2] = C[2]; Packed[3] = C[3]; Packed[4] = C[4];
    Packed[5] = float4(C[5].xyz - P[5].xyz, 0);
    Packed[6] = valid ? float4(a.x,b.x,c.x,d.x) * scale : float4(0,0,0,0);
    Packed[7] = valid ? float4(a.y,b.y,c.y,d.y) * scale : float4(0,0,0,0);
    Packed[8] = valid ? float4(a.w,b.w,c.w,d.w) * scale : float4(0,0,0,0);
    Packed[9] = float4(valid ? 1 : 0, 0, 0, 0);
}
)";

struct Buffer {
    ID3D11Buffer *object = nullptr;
    UINT bytes = 0;
    void clear() { release(object); bytes = 0; }
    bool copy(ID3D11DeviceContext *ctx, ID3D11Buffer *source) {
        D3D11_BUFFER_DESC desc{};
        source->GetDesc(&desc);
        if (desc.ByteWidth < 96 || desc.ByteWidth > 65536) return false;
        if (!object || bytes != desc.ByteWidth) {
            ID3D11Device *device = nullptr;
            ctx->GetDevice(&device);
            D3D11_BUFFER_DESC target{};
            target.ByteWidth = desc.ByteWidth; target.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            ID3D11Buffer *next = nullptr;
            const HRESULT result = device->CreateBuffer(&target, nullptr, &next);
            device->Release();
            if (FAILED(result)) return false;
            clear(); object = next; bytes = desc.ByteWidth;
        }
        ctx->CopyResource(object, source);
        return true;
    }
};

struct Camera {
    Buffer current, previous;
    ID3D11ShaderResourceView *depth = nullptr;
    ID3D11ComputeShader *shader = nullptr;
    ID3D11Buffer *packed = nullptr;
    ID3D11UnorderedAccessView *packed_uav = nullptr;
    uint64_t current_frame = ~0ull, previous_frame = ~0ull;
    UINT width = 0, height = 0, previous_width = 0, previous_height = 0;
    bool failed = false;

    void clear() {
        current.clear(); previous.clear(); release(depth);
        release(shader); release(packed_uav); release(packed);
        current_frame = previous_frame = ~0ull;
        width = height = previous_width = previous_height = 0;
        failed = false;
    }
    bool history(uint64_t frame) const {
        return previous_frame != ~0ull && previous_frame + 1 == frame &&
            previous.object && width == previous_width && height == previous_height;
    }
    bool ready(uint64_t frame) const { return current_frame == frame && current.object && depth; }
    bool record(ID3D11DeviceContext *ctx, ID3D11Buffer *camera, ID3D11ShaderResourceView *view, uint64_t frame) {
        if (current_frame == frame) return true;
        if (!camera || !view || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
        ID3D11Resource *resource = nullptr;
        view->GetResource(&resource);
        D3D11_RESOURCE_DIMENSION dimension{};
        resource->GetType(&dimension);
        D3D11_TEXTURE2D_DESC desc{};
        if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
            static_cast<ID3D11Texture2D *>(resource)->GetDesc(&desc);
        resource->Release();
        if (desc.Width < 32 || desc.Height < 32 || desc.SampleDesc.Count != 1 ||
            desc.ArraySize != 1 || desc.MipLevels != 1 || desc.Format != DXGI_FORMAT_R24G8_TYPELESS)
            return false;
        if (!current.copy(ctx, camera)) return false;
        view->AddRef(); release(depth); depth = view;
        width = desc.Width; height = desc.Height; current_frame = frame;
        return true;
    }
    void finish_frame(uint64_t frame) {
        release(depth);
        if (current_frame == frame) {
            std::swap(current, previous);
            previous_width = width; previous_height = height; previous_frame = frame;
        } else previous_frame = ~0ull;
        current_frame = ~0ull;
    }
    // Caller owns the clean context guard. Never modifies the game's buffers or textures.
    bool pack(ID3D11DeviceContext *ctx, uint64_t frame) {
        if (failed || !ready(frame)) return false;
        if (!shader) {
            ID3D11Device *device = nullptr;
            ctx->GetDevice(&device);
            ID3DBlob *code = nullptr, *errors = nullptr;
            HRESULT result = D3DCompile(kPackCamera, strlen(kPackCamera), nullptr, nullptr, nullptr,
                "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
            if (FAILED(result) && errors)
                log("Fallback camera shader failed: %s", static_cast<const char *>(errors->GetBufferPointer()));
            if (SUCCEEDED(result)) result = device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader);
            release(code); release(errors);
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = 160; desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; desc.StructureByteStride = 16;
            if (SUCCEEDED(result)) result = device->CreateBuffer(&desc, nullptr, &packed);
            D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
            view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; view.Buffer.NumElements = 10;
            if (SUCCEEDED(result)) result = device->CreateUnorderedAccessView(packed, &view, &packed_uav);
            device->Release();
            if (FAILED(result)) { failed = true; return false; }
        }
        ID3D11Buffer *inputs[]{current.object, history(frame) ? previous.object : current.object};
        ctx->CSSetShader(shader, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 2, inputs);
        ctx->CSSetUnorderedAccessViews(0, 1, &packed_uav, nullptr);
        ctx->Dispatch(1, 1, 1);
        ctx->ClearState();
        return true;
    }
};
}
