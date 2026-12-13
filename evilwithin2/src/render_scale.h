// Version-checked native renderer data. No executable instructions are changed.
#pragma once
namespace render_scale {
struct Fields {
    int mode; float x,y,reserved;
    float slow_ms,step_down,fast_ms,step_up;
    int recovery_frames;
};
struct Control {
    Fields original{};
    float requested = 1;
    bool owns = false,unavailable = false,changed = false;
    static bool read(uintptr_t address,void *data,size_t size) {
        SIZE_T bytes=0;return ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(address),data,size,&bytes)&&bytes==size;
    }
    static bool writable(uintptr_t address,size_t size) {
        MEMORY_BASIC_INFORMATION memory{};
        if(!VirtualQuery(reinterpret_cast<void*>(address),&memory,sizeof(memory))||memory.State!=MEM_COMMIT||
            (memory.Protect&(PAGE_GUARD|PAGE_NOACCESS))||address+size>reinterpret_cast<uintptr_t>(memory.BaseAddress)+memory.RegionSize)return false;
        return memory.Protect==PAGE_READWRITE||memory.Protect==PAGE_WRITECOPY;
    }
    static uintptr_t location() {
        const auto base=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        IMAGE_DOS_HEADER dos{};IMAGE_NT_HEADERS64 nt{};
        if(!read(base,&dos,sizeof(dos))||dos.e_magic!=IMAGE_DOS_SIGNATURE||dos.e_lfanew<0||dos.e_lfanew>4096||
            !read(base+dos.e_lfanew,&nt,sizeof(nt))||nt.Signature!=IMAGE_NT_SIGNATURE||nt.FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64||
            nt.FileHeader.TimeDateStamp!=0x5bc06a5b||nt.OptionalHeader.SizeOfImage!=0x472e000)return 0;
        return base+0x3773430;
    }
    bool state(Fields &fields) {
        const auto address=location();
        if(!address||!writable(address,sizeof(fields))||!read(address,&fields,sizeof(fields))){unavailable=true;return false;}
        const bool valid=fields.mode>=0&&fields.mode<=2&&std::isfinite(fields.x)&&std::isfinite(fields.y)&&
            fields.x>=0&&fields.x<=1&&fields.y>=0&&fields.y<=1&&fields.reserved==0&&
            std::fabs(fields.slow_ms-15)<.0001f&&std::fabs(fields.step_down-.11f)<.0001f&&
            std::fabs(fields.fast_ms-13)<.0001f&&std::fabs(fields.step_up-.06f)<.0001f&&fields.recovery_frames==5;
        unavailable=!valid;return valid;
    }
    static bool write(int mode,float x,float y) {
        const auto address=location();if(!address||!writable(address,12))return false;
        SIZE_T bytes=0;
        // Disable first, publish both fixed scales, enable only after they exist.
        const int disabled=0;
        if(!WriteProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(address),&disabled,4,&bytes)||bytes!=4)return false;
        const float values[]{x,y};
        if(!WriteProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(address+4),values,8,&bytes)||bytes!=8)return false;
        MemoryBarrier();
        return WriteProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(address),&mode,4,&bytes)&&bytes==4;
    }
    bool apply(float scale) {
        changed=false;
        if(!std::isfinite(scale)||scale<1.f/3||scale>1)return false;
        if(scale==1){restore();return true;}
        Fields fields{};if(!state(fields))return false;
        if(owns&&(fields.mode!=1||std::fabs(fields.x-requested)>.0001f||std::fabs(fields.y-requested)>.0001f))owns=false;
        if(!owns)original=fields;
        if(fields.mode==1&&std::fabs(fields.x-scale)<.0001f&&std::fabs(fields.y-scale)<.0001f)return true;
        if(!write(1,scale,scale))return false;
        requested=scale;owns=true;changed=true;log("Native render scale requested=%g",scale);return true;
    }
    void restore() {
        if(!owns)return;
        Fields fields{};
        if(state(fields)&&fields.mode==1&&std::fabs(fields.x-requested)<.0001f&&std::fabs(fields.y-requested)<.0001f){
            if(write(original.mode,original.x,original.y)){changed=true;log("Native render scale restored");}
        }
        owns=false;
    }
};
}
