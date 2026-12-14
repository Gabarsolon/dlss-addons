// D3D12 tracking, included inside loader.cpp's namespace. Only records what the
// game binds; nothing here changes a call.
namespace track {
using re3::dx12::List;
using re3::dx12::RootParam;

bool is(device *owner) { return owner->get_api() == device_api::d3d12; }
bool is(command_list *cmd) { return is(cmd->get_device()); }

List &list(command_list *cmd) {
    List *state = cmd->get_private_data<List>();
    return state != nullptr ? *state : *cmd->create_private_data<List>();
}
void init_command_list(command_list *cmd) { if (is(cmd)) list(cmd); }
void destroy_command_list(command_list *cmd) {
    if (is(cmd) && cmd->get_private_data<List>() != nullptr) cmd->destroy_private_data<List>();
}
void reset_command_list(command_list *cmd) { if (is(cmd)) list(cmd) = List{}; }

void bind_pipeline(command_list *cmd, pipeline_stage stages, pipeline handle) {
    List &state = list(cmd);
    uint32_t hash = 0, stage = 0;
    {
        const std::lock_guard lock(g_metadata.mutex);
        const auto it = g_metadata.shaders.find(handle.handle);
        if (it != g_metadata.shaders.end()) hash = it->second.hash, stage = it->second.stage;
    }
    if (stage == 3) state.compute_hash = hash;
    if ((stages & pipeline_stage::all_graphics) == pipeline_stage{}) return;
    state.pipeline = handle.handle;
    state.pixel_hash = stage == 2 ? hash : 0;
}

// Texture mip bias while upscaling. The samplers are static or written once, so it is decided when
// the game creates them, from the saved render scale: a change applies at the next start.
float mip_bias() {
    static const float value = [] {
        const std::wstring ini = g_dir + L"\\re3dlaa.ini";
        constexpr float scales[] = { 0.0f, 1.0f, 0.6667f, 0.58f, 0.5f, 0.3333f };
        const UINT scale = GetPrivateProfileIntW(L"DLAA", L"Scale", 0, ini.c_str());
        if (!GetPrivateProfileIntW(L"DLAA", L"MipBias", 1, ini.c_str()) || scale >= 6 || scales[scale] <= 0 || scales[scale] >= 1)
            return 0.0f;
        wchar_t text[32];
        GetPrivateProfileStringW(L"DLAA", L"MipBiasOffset", L"-0.5", text, 32, ini.c_str());
        return std::log2(scales[scale]) + static_cast<float>(_wtof(text));
    }();
    return value;
}
// Anisotropic and repeating trilinear samplers: the material ones.
bool bias(sampler_desc &desc) {
    const bool anisotropic = desc.filter == filter_mode::anisotropic;
    const bool repeating = desc.filter == filter_mode::min_mag_mip_linear && desc.address_u == texture_address_mode::wrap;
    if (mip_bias() == 0 || (!anisotropic && !repeating)) return false;
    desc.mip_lod_bias += mip_bias();
    static std::atomic<unsigned> count{0};
    const unsigned n = ++count;
    if (n == 1) log("Mip bias, hundredths below zero:", static_cast<unsigned>(-mip_bias() * 100));
    if (n == 1 || n % 50 == 0) log("Mip bias applied to samplers:", n);
    return true;
}
// Static samplers come through here too; ReShade rebuilds their root signature.
bool create_sampler(device *owner, sampler_desc &desc) { return is(owner) && bias(desc); }
void init_layout(device *owner, uint32_t count, const pipeline_layout_param *params, pipeline_layout layout) {
    if (is(owner) && mip_bias() != 0) { // what was really created, after every add-on
        static std::atomic<unsigned> kept{0};
        for (uint32_t p = 0; p < count; ++p) {
            const auto &param = params[p];
            if (param.type != pipeline_layout_param_type::descriptor_table_with_flags &&
                param.type != pipeline_layout_param_type::push_descriptors_with_ranges_and_flags) continue;
            for (uint32_t k = 0; k < param.descriptor_table_with_flags.count; ++k) {
                const auto &range = param.descriptor_table_with_flags.ranges[k];
                if (range.type != descriptor_type::sampler || range.static_samplers == nullptr || range.count == UINT32_MAX) continue;
                for (uint32_t t = 0; t < range.count; ++t)
                    if (range.static_samplers[t].mip_lod_bias <= mip_bias() + 0.01f) {
                        const unsigned n = ++kept;
                        if (n == 1 || n % 500 == 0) log("Mip bias present in created root signature samplers:", n);
                    }
            }
        }
    }
    if (!is(owner)) return;
    std::vector<std::vector<descriptor_range>> all(count);
    for (uint32_t i = 0; i < count; ++i) {
        const auto &param = params[i];
        if (param.type == pipeline_layout_param_type::push_descriptors) all[i].push_back(param.push_descriptors);
        else if (param.type == pipeline_layout_param_type::descriptor_table ||
                 param.type == pipeline_layout_param_type::push_descriptors_with_ranges)
            all[i].assign(param.descriptor_table.ranges, param.descriptor_table.ranges + param.descriptor_table.count);
        else if (param.type == pipeline_layout_param_type::descriptor_table_with_flags ||
                 param.type == pipeline_layout_param_type::push_descriptors_with_ranges_and_flags)
            for (uint32_t k = 0; k < param.descriptor_table_with_flags.count; ++k)
                all[i].push_back(param.descriptor_table_with_flags.ranges[k]);
    }
    const std::lock_guard lock(g_metadata.dx12.mutex);
    g_metadata.dx12.layouts[layout.handle] = std::move(all);
}
void set_view(uint64_t heap, uint32_t offset, uint64_t view) {
    auto &views = g_metadata.dx12.heaps[heap];
    if (offset >= views.size()) {
        if (!view) return;
        views.resize(size_t(offset) + 256);
    }
    views[offset] = view;
}
bool update_tables(device *owner, uint32_t count, const descriptor_table_update *updates) {
    if (!is(owner)) return false;
    const std::lock_guard lock(g_metadata.dx12.mutex);
    for (uint32_t u = 0; u < count; ++u) {
        descriptor_heap heap{}; uint32_t offset = 0;
        owner->get_descriptor_heap_offset(updates[u].table, updates[u].binding, updates[u].array_offset, &heap, &offset);
        const bool texture = updates[u].type == descriptor_type::texture_shader_resource_view;
        for (uint32_t i = 0; i < updates[u].count; ++i)
            set_view(heap.handle, offset + i, texture ? static_cast<const resource_view *>(updates[u].descriptors)[i].handle : 0);
    }
    return false;
}
bool copy_tables(device *owner, uint32_t count, const descriptor_table_copy *copies) {
    if (!is(owner)) return false;
    const std::lock_guard lock(g_metadata.dx12.mutex);
    for (uint32_t c = 0; c < count; ++c) {
        descriptor_heap from{}, to{}; uint32_t from_offset = 0, to_offset = 0;
        owner->get_descriptor_heap_offset(copies[c].source_table, copies[c].source_binding, copies[c].source_array_offset, &from, &from_offset);
        owner->get_descriptor_heap_offset(copies[c].dest_table, copies[c].dest_binding, copies[c].dest_array_offset, &to, &to_offset);
        for (uint32_t i = 0; i < copies[c].count; ++i) {
            const auto it = g_metadata.dx12.heaps.find(from.handle);
            const uint64_t view = it != g_metadata.dx12.heaps.end() && from_offset + i < it->second.size() ? it->second[from_offset + i] : 0;
            set_view(to.handle, to_offset + i, view);
        }
    }
    return false;
}
// A different root signature drops every argument; setting the same one keeps them.
void set_layout(re3::dx12::Root &root, uint64_t layout) {
    if (root.layout == layout) return;
    root.layout = layout;
    for (RootParam &param : root.params) { param.kind = RootParam::none; param.count = 0; }
}
template <typename F> void each_root(command_list *cmd, shader_stage stages, F &&f) {
    List &state = list(cmd);
    if ((stages & shader_stage::all_graphics) != shader_stage{}) f(state.graphics);
    if ((stages & shader_stage::all_compute) != shader_stage{}) f(state.compute);
}
void bind_tables(command_list *cmd, shader_stage stages, pipeline_layout layout, uint32_t first, uint32_t count,
    const descriptor_table *tables, uint32_t, const uint32_t *) {
    if (!is(cmd)) return;
    each_root(cmd, stages, [&](re3::dx12::Root &root) {
        set_layout(root, layout.handle);
        for (uint32_t i = 0; i < count && first + i < re3::dx12::kRootParams; ++i) {
            root.params[first + i].kind = RootParam::table;
            root.params[first + i].handle = tables[i].handle;
        }
    });
}
void push_descriptors(command_list *cmd, shader_stage stages, pipeline_layout layout, uint32_t index,
    const descriptor_table_update &update) {
    if (index >= re3::dx12::kRootParams || update.count == 0) return;
    each_root(cmd, stages, [&](re3::dx12::Root &root) {
        set_layout(root, layout.handle);
        RootParam &param = root.params[index];
        param.kind = RootParam::descriptor;
        param.type = update.type;
        if (update.type == descriptor_type::constant_buffer) param.buffer = *static_cast<const buffer_range *>(update.descriptors);
        else param.handle = static_cast<const resource_view *>(update.descriptors)->handle;
    });
}
void push_constants(command_list *cmd, shader_stage stages, pipeline_layout layout, uint32_t index,
    uint32_t first, uint32_t count, const void *values) {
    if (!is(cmd) || index >= re3::dx12::kRootParams || first + count > re3::dx12::kRootConstants) return;
    each_root(cmd, stages, [&](re3::dx12::Root &root) {
        set_layout(root, layout.handle);
        RootParam &param = root.params[index];
        if (param.kind != RootParam::constants) param.count = 0;
        param.kind = RootParam::constants;
        memcpy(param.values + first, values, size_t(count) * 4);
        param.count = (std::max)(param.count, first + count);
    });
}
void bind_targets(command_list *cmd, uint32_t count, const resource_view *targets, resource_view depth) {
    if (!is(cmd)) return;
    List &state = list(cmd);
    state.target_count = (std::min)(count, re3::dx12::kTargets);
    for (uint32_t i = 0; i < state.target_count; ++i) state.targets[i] = targets[i];
    state.depth = depth;
}
void bind_viewports(command_list *cmd, uint32_t first, uint32_t count, const viewport *viewports) {
    if (!is(cmd) || first >= re3::dx12::kViewports) return;
    List &state = list(cmd);
    state.viewport_count = (std::min)(first + count, re3::dx12::kViewports);
    for (uint32_t i = first; i < state.viewport_count; ++i) state.viewports[i] = viewports[i - first];
}
void bind_scissors(command_list *cmd, uint32_t first, uint32_t count, const rect *rects) {
    if (!is(cmd) || first >= re3::dx12::kViewports) return;
    List &state = list(cmd);
    state.scissor_count = (std::min)(first + count, re3::dx12::kViewports);
    for (uint32_t i = first; i < state.scissor_count; ++i) state.scissors[i] = rects[i - first];
}
void bind_states(command_list *cmd, uint32_t count, const dynamic_state *states, const uint32_t *values) {
    if (!is(cmd)) return;
    for (uint32_t i = 0; i < count; ++i)
        if (states[i] == dynamic_state::primitive_topology) list(cmd).topology = values[i];
}
void map(resource buffer, uint64_t offset, void *const *data) {
    if (!data || !*data) return;
    const std::lock_guard lock(g_metadata.dx12.mutex);
    g_metadata.dx12.mapped[buffer.handle] = {static_cast<const uint8_t *>(*data), offset};
}
void unmap(resource buffer) {
    const std::lock_guard lock(g_metadata.dx12.mutex);
    g_metadata.dx12.mapped.erase(buffer.handle);
}
// Events only D3D12 tracking needs. The shared ones are routed from loader.cpp.
void install() {
#define HOOK(event, function) reshade::register_event<reshade::addon_event::event>(function)
    HOOK(init_command_list, init_command_list); HOOK(reset_command_list, reset_command_list);
    HOOK(init_pipeline_layout, init_layout);
    HOOK(update_descriptor_tables, update_tables); HOOK(copy_descriptor_tables, copy_tables);
    HOOK(bind_descriptor_tables, bind_tables); HOOK(push_constants, push_constants);
    HOOK(bind_render_targets_and_depth_stencil, bind_targets);
    HOOK(bind_viewports, bind_viewports); HOOK(bind_scissor_rects, bind_scissors);
    HOOK(bind_pipeline_states, bind_states);
    HOOK(create_sampler, create_sampler);
#undef HOOK
}
}
