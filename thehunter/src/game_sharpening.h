// Same version-checked renderer data used by the game's TAA-sharpening buttons.
// The add-on slider is authoritative while loaded; JSON/save files are untouched.
namespace game_sharpening {
struct Control {
    uintptr_t taa = 0,rcas = 0;
    float original_taa = 0,original_rcas = 0,last = 0;
    bool owns = false,unavailable = false;
    bool state(float &taa_value,float &rcas_value) {
        using Memory = render_scale::Control;
        const auto base = Memory::module_base(0x2712860);
        if (!base) { unavailable = true; return false; }
        uintptr_t renderer = 0,settings = 0,taa_settings = 0,rcas_settings = 0;
        if (!Memory::read(base+0x2712858,&renderer,sizeof(renderer)) || !renderer ||
            !Memory::read(renderer+0x1410,&settings,sizeof(settings)) || !settings ||
            !Memory::read(settings+0x1a8,&taa_settings,sizeof(taa_settings)) || !taa_settings ||
            !Memory::read(settings+0x1b0,&rcas_settings,sizeof(rcas_settings)) || !rcas_settings) return false;
        const auto next_taa = taa_settings+0x3dc,next_rcas = rcas_settings+4;
        if (!Memory::writable(next_taa,sizeof(float)) || !Memory::writable(next_rcas,sizeof(float)) ||
            !Memory::read(next_taa,&taa_value,sizeof(float)) || !Memory::read(next_rcas,&rcas_value,sizeof(float)) ||
            !std::isfinite(taa_value) || !std::isfinite(rcas_value) ||
            taa_value < 0 || taa_value > .751f || rcas_value < 0 || rcas_value > 2.001f) return false;
        if (owns && (taa != next_taa || rcas != next_rcas)) owns = false;
        taa = next_taa; rcas = next_rcas; unavailable = false; return true;
    }
    static bool write(uintptr_t address,float value) {
        if (!render_scale::Control::writable(address,sizeof(value))) return false;
        SIZE_T bytes = 0;
        return WriteProcessMemory(GetCurrentProcess(),reinterpret_cast<void *>(address),&value,sizeof(value),&bytes) && bytes == sizeof(value);
    }
    void apply(float &amount,bool &known) {
        if (unavailable) return;
        float current_taa = 0,current_rcas = 0;
        if (!state(current_taa,current_rcas)) return;
        if (!known) { amount = (std::clamp)(current_taa/.75f,0.0f,1.0f); known = true; }
        const float desired_taa = .75f*amount,desired_rcas = 2-2*amount;
        if (std::fabs(current_taa-desired_taa) < .00001f && std::fabs(current_rcas-desired_rcas) < .00001f) return;
        if (!owns || std::fabs(current_taa-.75f*last) > .00001f || std::fabs(current_rcas-(2-2*last)) > .00001f) {
            original_taa = current_taa; original_rcas = current_rcas;
        }
        if (!write(rcas,desired_rcas)) return;
        if (!write(taa,desired_taa)) { write(rcas,current_rcas); return; }
        owns = true; last = amount;
        log("Sharpening slider=%g%% game TAA=%g FSR parameter=%g",100*amount,desired_taa,desired_rcas);
    }
    void restore() {
        if (!owns) return;
        const auto old_taa = taa,old_rcas = rcas;
        float current_taa = 0,current_rcas = 0;
        if (state(current_taa,current_rcas) && taa == old_taa && rcas == old_rcas &&
            std::fabs(current_taa-.75f*last) < .00001f && std::fabs(current_rcas-(2-2*last)) < .00001f) {
            write(taa,original_taa); write(rcas,original_rcas);
        }
        owns = false;
    }
};
}
