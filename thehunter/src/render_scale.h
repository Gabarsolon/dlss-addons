// Version-checked renderer settings data. No executable instructions are changed.
namespace render_scale {
struct Fields {
    float current,unused,requested,mip_bias;
};
struct Control {
    uintptr_t owner = 0;
    float original_scale = 1,original_bias = 0,last_requested = 1;
    bool owns = false,unavailable = false;
    static bool read(uintptr_t address,void *data,size_t size) {
        SIZE_T bytes = 0;
        return ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void *>(address),data,size,&bytes) && bytes == size;
    }
    static bool writable(uintptr_t address,size_t size) {
        MEMORY_BASIC_INFORMATION memory{};
        if (!VirtualQuery(reinterpret_cast<void *>(address),&memory,sizeof(memory)) || memory.State != MEM_COMMIT ||
            memory.Protect & (PAGE_GUARD | PAGE_NOACCESS) ||
            address + size > reinterpret_cast<uintptr_t>(memory.BaseAddress) + memory.RegionSize) return false;
        return memory.Protect == PAGE_READWRITE || memory.Protect == PAGE_WRITECOPY;
    }
    static uintptr_t module_base(uint32_t required_size = 0x2660288) {
        const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        IMAGE_DOS_HEADER dos{}; IMAGE_NT_HEADERS64 nt{};
        if (!read(base,&dos,sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 || dos.e_lfanew > 4096 ||
            !read(base+dos.e_lfanew,&nt,sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE ||
            nt.FileHeader.TimeDateStamp != 0x6ad60d08 || nt.OptionalHeader.SizeOfImage < required_size) return 0;
        return base;
    }
    bool state(Fields &fields) {
        const auto base = module_base();
        if (!base) { unavailable = true; return false; }
        uintptr_t instance = 0;
        if (!read(base+0x2660280,&instance,sizeof(instance)) || !instance ||
            !writable(instance+0x130,0x30) || !read(instance+0x130,&fields,sizeof(fields))) return false;
        if (!std::isfinite(fields.current) || !std::isfinite(fields.requested) || !std::isfinite(fields.mip_bias) ||
            fields.current < .25f || fields.current > 1.01f || fields.requested < .25f || fields.requested > 1.01f ||
            fields.mip_bias < -4 || fields.mip_bias > .1f) return false;
        if (owns && instance != owner) owns = false;
        owner = instance; unavailable = false; return true;
    }
    bool write(float scale,float bias) {
        if (!owner || !writable(owner+0x138,0x20)) return false;
        const float values[]{scale,bias}; SIZE_T bytes = 0;
        if (!WriteProcessMemory(GetCurrentProcess(),reinterpret_cast<void *>(owner+0x138),values,sizeof(values),&bytes) || bytes != sizeof(values)) return false;
        MemoryBarrier();
        const uint8_t dirty = 1;
        return WriteProcessMemory(GetCurrentProcess(),reinterpret_cast<void *>(owner+0x156),&dirty,1,&bytes) && bytes == 1;
    }
    void restore() {
        if (!owns) return;
        const uintptr_t previous_owner = owner; Fields fields{};
        if (state(fields) && owner == previous_owner && std::fabs(fields.requested-last_requested) < .0001f) {
            write(original_scale,original_bias);
            log("Restored engine render scale %g",original_scale);
        }
        owns = false;
    }
    void apply(int option) {
        if (option == 0) { restore(); return; }
        if (unavailable) return;
        Fields fields{}; if (!state(fields)) return;
        constexpr float scales[]{1,1,2.0f/3,.58f,.5f,1.0f/3};
        if (option < 1 || option > 5) return;
        const float desired = scales[option];
        if (!owns || std::fabs(fields.requested-last_requested) > .0001f) {
            original_scale = fields.requested; original_bias = fields.mip_bias;
        }
        if (std::fabs(fields.requested-desired) < .0001f) return;
        // The game's own presets use 2*(scale-1) as their sampling bias.
        // Match that convention while keeping the original for restoration.
        if (write(desired,2*(desired-1))) {
            owns = true; last_requested = desired;
            log("Requested engine render scale=%g (override option %d)",desired,option);
        }
    }
};
}
