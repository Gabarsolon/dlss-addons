// F10: automated flicker comparison. Each pass changes one setting from the
// player's own, lets the history settle and saves the brightness of 16 final
// frames to <game>\flicker\. Nothing is written to the ini, and the player's
// settings come back afterwards. tools\flicker.py reads the result.
#pragma once
#include <vector>

namespace flicker {
constexpr unsigned kSettle = 240, kFrames = 16;
constexpr const char *kNames[]{"base", "clamp_edge", "no_ao_patch", "jitter_off"};
// The ambient occlusion buffers, taken as inputs of the passes that read them.
constexpr const char *kAoNames[]{"ao_raw", "ao_up"};
constexpr uint32_t kAoReaders[]{0x50a80002, 0x4a25c384};
ID3D11Texture2D *ao_staging[2][kFrames]{};
bool saved_jitter = false;
bool running = false, key_down = false;
unsigned pass = 0, waited = 0, taken = 0;
ID3D11Texture2D *staging[kFrames]{};

void apply(unsigned which) {
    g_extra_jitter = saved_jitter;
    if (which == 3) g_extra_jitter = false;
    sampling::skip_ao_edge = which == 1;
    sampling::skip_ao_patch = which == 2;
    g_reset_sampling = true;
    waited = taken = 0;
}
void finish(const char *why) {
    apply(0);
    for (auto &texture : staging) release(texture);
    for (auto &buffers : ao_staging) for (auto &texture : buffers) release(texture);
    running = false;
    log("Flicker test %s", why);
    MessageBeep(MB_ICONASTERISK);
}
// Call before a draw: keeps the occlusion buffer of the frame being sampled.
void probe(ID3D11DeviceContext *ctx) {
    if (!running || waited < kSettle || taken >= kFrames || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
    ID3D11PixelShader *shader = nullptr;
    ctx->PSGetShader(&shader, nullptr, nullptr);
    uint32_t hash = 0;
    {
        const std::lock_guard lock(sampling::mutex);
        hash = sampling::layout(shader).hash;
    }
    release(shader);
    for (unsigned i = 0; i < std::size(kAoReaders); ++i) {
        if (hash != kAoReaders[i] || ao_staging[i][taken]) continue;
        ID3D11ShaderResourceView *view = nullptr;
        ID3D11Resource *resource = nullptr;
        ID3D11Texture2D *source = nullptr;
        ctx->PSGetShaderResources(0, 1, &view);
        if (view) view->GetResource(&resource);
        if (resource) resource->QueryInterface(&source);
        if (source) {
            D3D11_TEXTURE2D_DESC desc{};
            source->GetDesc(&desc);
            if (desc.MipLevels == 1 && desc.ArraySize == 1 && desc.SampleDesc.Count == 1) {
                desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                ID3D11Device *device = nullptr;
                ctx->GetDevice(&device);
                if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &ao_staging[i][taken]))) ctx->CopyResource(ao_staging[i][taken], source);
                device->Release();
            }
        }
        release(source); release(resource); release(view);
    }
}
// Header: width, height, format, row pitch; then the mapped rows.
void write_ao(ID3D11DeviceContext *ctx, const std::wstring &folder) {
    for (unsigned i = 0; i < std::size(kAoReaders); ++i) for (unsigned n = 0; n < kFrames; ++n) {
        auto *texture = ao_staging[i][n];
        if (!texture) continue;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(texture, 0, D3D11_MAP_READ, 0, &mapped))) {
            wchar_t name[64];
            swprintf_s(name, L"\\%hs_%hs_%02u.raw", kNames[pass], kAoNames[i], n);
            if (FILE *file = _wfopen((folder + name).c_str(), L"wb")) {
                const uint32_t header[4]{desc.Width, desc.Height, uint32_t(desc.Format), mapped.RowPitch};
                fwrite(header, sizeof(header), 1, file);
                fwrite(mapped.pData, mapped.RowPitch, desc.Height, file);
                fclose(file);
            }
            ctx->Unmap(texture, 0);
        }
        release(ao_staging[i][n]);
    }
}
void write(ID3D11DeviceContext *ctx, const D3D11_TEXTURE2D_DESC &desc) {
    const std::wstring folder = g_dir + L"\\flicker";
    write_ao(ctx, folder);
    std::vector<uint8_t> row(desc.Width);
    for (unsigned n = 0; n < kFrames; ++n) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(staging[n], 0, D3D11_MAP_READ, 0, &mapped))) continue;
        wchar_t name[64];
        swprintf_s(name, L"\\%hs_%02u.luma", kNames[pass], n);
        if (FILE *file = _wfopen((folder + name).c_str(), L"wb")) {
            const uint32_t header[2]{desc.Width, desc.Height};
            fwrite(header, sizeof(header), 1, file);
            for (unsigned y = 0; y < desc.Height; ++y) {
                const auto *pixels = reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(mapped.pData) + size_t(y) * mapped.RowPitch);
                for (unsigned x = 0; x < desc.Width; ++x) {
                    const uint32_t v = pixels[x];
                    unsigned r, g, b;
                    if (desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM) r = (v >> 2) & 255, g = (v >> 12) & 255, b = (v >> 22) & 255;
                    else if (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) b = v & 255, g = (v >> 8) & 255, r = (v >> 16) & 255;
                    else r = v & 255, g = (v >> 8) & 255, b = (v >> 16) & 255;
                    row[x] = uint8_t((54 * r + 183 * g + 19 * b) >> 8);
                }
                fwrite(row.data(), 1, row.size(), file);
            }
            fclose(file);
        }
        ctx->Unmap(staging[n], 0);
    }
}
void step(reshade::api::effect_runtime *runtime) {
    const bool down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    const bool pressed = g_hotkeys && down && !key_down;
    key_down = down;
    DWORD owner = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &owner);
    const bool focused = owner == GetCurrentProcessId();
    if (!running) {
        if (!pressed || !focused || !g_enabled) return;
        saved_jitter = g_extra_jitter;
        CreateDirectoryW((g_dir + L"\\flicker").c_str(), nullptr);
        running = true; pass = 0; apply(0);
        log("Flicker test started: jitter=%d model=%u", g_extra_jitter, g_model);
        return;
    }
    if (pressed || !focused || !g_enabled) { finish("stopped"); return; }
    // Consecutive frames: the occlusion noise repeats every 16.
    if (++waited <= kSettle) return;
    auto *back = reinterpret_cast<ID3D11Resource *>(runtime->get_current_back_buffer().handle);
    ID3D11Texture2D *source = nullptr;
    if (FAILED(back->QueryInterface(&source))) { finish("failed: no back buffer"); return; }
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    const bool readable = desc.SampleDesc.Count == 1 && (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
        desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
        desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM);
    auto *device = reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native());
    ID3D11DeviceContext *ctx = nullptr;
    device->GetImmediateContext(&ctx);
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!readable || (!staging[taken] && FAILED(device->CreateTexture2D(&desc, nullptr, &staging[taken])))) {
        log("Flicker test cannot read back buffer format=%u samples=%u", desc.Format, desc.SampleDesc.Count);
        finish("failed");
    } else {
        ctx->CopyResource(staging[taken], source);
        if (++taken == kFrames) {
            write(ctx, desc);
            log("Flicker test saved %s", kNames[pass]);
            if (++pass == std::size(kNames)) finish("finished"); else apply(pass);
        }
    }
    ctx->Release(); source->Release();
}
}
