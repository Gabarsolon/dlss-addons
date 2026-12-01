// Runtime shader cache and geometry callbacks shared by both builds.
// Original shader bytecode is supplied by ReShade in memory, never packaged.
thread_local uint32_t t_character_ps_hash = 0;
thread_local bool t_character_replay = false;
extern std::atomic<bool> g_character_motion_enabled;
void capture_character_motion(ID3D11DeviceContext *, uint32_t, ID3D11Buffer *, uint64_t);
void character_motion_control();
#ifdef ACS_DEV
extern std::atomic<uint64_t> g_character_probe_first;
bool character_probe_draw(reshade::api::command_list *, UINT, UINT, UINT, INT, UINT, bool, ID3D11Buffer *, uint64_t);
#endif
struct CharacterShader { uint32_t hash, stage; std::vector<uint8_t> bytes; };
std::mutex g_character_shaders_mutex;
std::unordered_map<uint64_t, CharacterShader> g_character_shaders;

void character_shader_update(uint64_t handle, uint32_t stage, const void *code, size_t bytes)
{
	const std::lock_guard<std::mutex> lock(g_character_shaders_mutex);
	if (stage == 0 || code == nullptr || bytes == 0) { g_character_shaders.erase(handle); return; }
	const auto *data = static_cast<const uint8_t *>(code);
	uint32_t hash = 2166136261u;
	for (size_t i = 0; i < bytes; ++i) hash = (hash ^ data[i]) * 16777619u;
	g_character_shaders[handle] = { hash, stage, std::vector<uint8_t>(data, data + bytes) };
}

struct MotionStencil { uint64_t frame = ~0ull; UINT reference = 0; };
thread_local std::unordered_map<uint64_t, MotionStencil> t_motion_stencils;
void on_motion_stencil(reshade::api::command_list *commands, uint32_t count,
	const reshade::api::dynamic_state *states, const uint32_t *values)
{
	if (t_video_replay) return;
	const std::shared_lock<std::shared_mutex> callback(g_upload_callbacks);
	if (g_upload_stopping.load() || !g_character_motion_enabled.load() ||
		commands->get_device()->get_api() != reshade::api::device_api::d3d11) return;
	for (uint32_t i = 0; i < count; ++i)
		if (states[i] == reshade::api::dynamic_state::front_stencil_reference_value)
			t_motion_stencils[commands->get_native()] = { g_upload_frame.load(), values[i] };
}
bool moving_geometry_stencil(ID3D11DeviceContext *context)
{
	const auto found = t_motion_stencils.find(reinterpret_cast<uint64_t>(context));
	// Captured depth stencil bit 0x40 agrees with the game's moving mask;
	// 0x42 is used by skinned subjects and 0x40 by rigid moving geometry.
	return found != t_motion_stencils.end() && found->second.frame == g_upload_frame.load() &&
		(found->second.reference & 0x40) != 0;
}

bool character_motion_material(uint32_t hash)
{
	return hash == 0xf2c3b9ae || hash == 0xcdb1eb27 || hash == 0xff1ade90 || hash == 0x34fd42c3 || hash == 0x4c079658 ||
		hash == 0xd5c7895e || hash == 0x7fd39c58 || hash == 0x47122277 || hash == 0x96a7b45d || hash == 0x8abce980;
}

bool on_character_probe_indirect(reshade::api::command_list *commands, reshade::api::indirect_command type,
	reshade::api::resource arguments, uint64_t offset, uint32_t count, uint32_t stride)
{
	if ((type != reshade::api::indirect_command::draw && type != reshade::api::indirect_command::draw_indexed) || arguments.handle == 0) return false;
	if (t_character_replay || t_video_replay || g_upload_stopping.load(std::memory_order_acquire)) return false;
#ifdef ACS_DEV
	const bool probe = g_character_probe_first.load(std::memory_order_relaxed) != 0;
#else
	constexpr bool probe = false;
#endif
	const bool motion = type == reshade::api::indirect_command::draw_indexed &&
		g_character_motion_enabled.load(std::memory_order_relaxed) &&
		(character_motion_material(t_character_ps_hash) || moving_geometry_stencil(reinterpret_cast<ID3D11DeviceContext *>(commands->get_native())));
	if (!probe && !motion) return false;
	for (uint32_t i = 0; i < count; ++i)
	{
		if (motion && commands->get_device()->get_api() == reshade::api::device_api::d3d11)
			capture_character_motion(reinterpret_cast<ID3D11DeviceContext *>(commands->get_native()), t_character_ps_hash,
				reinterpret_cast<ID3D11Buffer *>(arguments.handle), offset + uint64_t(i) * stride);
#ifdef ACS_DEV
		if (probe) character_probe_draw(commands, 0, 0, 0, 0, 0, type == reshade::api::indirect_command::draw_indexed,
			reinterpret_cast<ID3D11Buffer *>(arguments.handle), offset + uint64_t(i) * stride);
#endif
	}
	return false;
}

void character_motion_present(reshade::api::effect_runtime *)
{
    const std::shared_lock<std::shared_mutex> callback(g_upload_callbacks);
    if (g_upload_stopping.load() || g_dir.empty()) return;
    character_motion_control();
}
void start_character_runtime()
{
    reshade::register_event<reshade::addon_event::bind_pipeline_states>(on_motion_stencil);
    reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(on_character_probe_indirect);
    reshade::register_event<reshade::addon_event::reshade_present>(character_motion_present);
}
void unregister_character_runtime()
{
    reshade::unregister_event<reshade::addon_event::bind_pipeline_states>(on_motion_stencil);
    reshade::unregister_event<reshade::addon_event::draw_or_dispatch_indirect>(on_character_probe_indirect);
    reshade::unregister_event<reshade::addon_event::reshade_present>(character_motion_present);
}
void stop_character_shader_cache()
{
    const std::lock_guard<std::mutex> shaders(g_character_shaders_mutex);
    g_character_shaders.clear();
}
