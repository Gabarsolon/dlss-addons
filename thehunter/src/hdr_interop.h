// Optional RenoDX theHunter interface v1. Uses copied flags and COM references;
// the two add-ons share no C++ containers, allocators or ReShade class ABI.
namespace hdr_interop {
struct Session {
    using State = uint32_t (WINAPI *)();
    using Prepare = HRESULT (WINAPI *)(ID3D11RenderTargetView *,ID3D11RenderTargetView **);
    HMODULE module = nullptr;
    Prepare prepare = nullptr;
    bool enabled = false;
    Session() {
        if (!GetModuleHandleExW(0,L"renodx-thehunter.addon64",&module)) return;
        const auto state = reinterpret_cast<State>(GetProcAddress(module,"HunterHDRGetState"));
        prepare = reinterpret_cast<Prepare>(GetProcAddress(module,"HunterHDRPrepareTarget"));
        const uint32_t flags = state ? state() : 0;
        enabled = prepare && (flags >> 16) == 1 && (flags & 3) == 3;
    }
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;
    ~Session() { if (module) FreeLibrary(module); }
    bool target(ID3D11RenderTargetView **view) const {
        if (!enabled || !view || !*view) return false;
        ID3D11RenderTargetView *replacement = nullptr;
        const auto result = prepare(*view,&replacement);
        if (FAILED(result) || !replacement) { release(replacement); return false; }
        release(*view); *view = replacement; return true;
    }
};
}
