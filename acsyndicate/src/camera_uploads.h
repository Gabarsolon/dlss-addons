// Camera-constant correction through supported ReShade map/unmap callbacks.
// Included inside core.cpp's anonymous namespace.
int camera_mode()
{
#ifdef ACS_DEV
	return g_camera_mode.load(std::memory_order_relaxed);
#else
	return 2;
#endif
}
bool camera_correction_disabled()
{
#ifdef ACS_DEV
	return g_profile_shadow_off.load(std::memory_order_relaxed);
#else
	return false;
#endif
}
bool observe_original_camera()
{
#ifdef ACS_DEV
	return g_picture_original.load(std::memory_order_relaxed);
#else
	return false;
#endif
}
constexpr float kProjectionJitterStrength = 1.0f;
#ifdef ACS_DEV
std::mutex g_jitter_strength_mutex;
float g_jitter_strength_before = kProjectionJitterStrength, g_jitter_strength_target = kProjectionJitterStrength;
uint64_t g_jitter_strength_from = ~0ull;
float projection_jitter_strength(uint64_t frame)
{
	const std::lock_guard<std::mutex> lock(g_jitter_strength_mutex);
	return frame >= g_jitter_strength_from ? g_jitter_strength_target : g_jitter_strength_before;
}
void set_projection_jitter_strength(uint64_t frame, float strength)
{
	const std::lock_guard<std::mutex> lock(g_jitter_strength_mutex);
	g_jitter_strength_before = frame - 1 >= g_jitter_strength_from ? g_jitter_strength_target : g_jitter_strength_before;
	g_jitter_strength_target = strength;
	g_jitter_strength_from = frame;
}
#endif
void extra_offset(unsigned long long frame, float &x, float &y);
float halton(unsigned index, unsigned base);
std::shared_mutex g_upload_callbacks;
std::atomic<bool> g_upload_stopping{ false };
HMODULE g_upload_module = nullptr;
bool g_upload_registered = false;
std::atomic<unsigned> g_upload_width{ 0 }, g_upload_height{ 0 };
std::atomic<unsigned> g_upload_screen_width{ 0 };
std::atomic<bool> g_upload_patch_active{ false };
std::atomic<uint64_t> g_upload_frame{ 0 };
// Present can run on a different driver thread under Smooth Motion. Its thread
// local g_frame is not the scene frame published by immediate-context draws.
std::atomic<uint64_t> g_immediate_scene_frame{ 0 };
std::atomic<int> g_native_camera_parity{ -1 };
std::atomic<uint64_t> g_full_camera_from{ 0 }, g_camera_reset_frame{ ~0ull };
std::atomic<HWND> g_upload_window{ nullptr };
struct MappedUpload { float *data; UINT bytes; };
thread_local std::unordered_map<uint64_t, MappedUpload> t_uploads;
struct CameraUpload
{
	uint64_t frame;
	unsigned width = 0, height = 0;
	uint64_t revision = 0;
	float x, y;
	float extra_x = 0, extra_y = 0;
	bool corrected = false;
	bool projection = false, native_valid = false;
	float native_x = 0, native_y = 0;
	float original[164] = {};
#ifdef ACS_DEV
	float eye[3] = {}, direction[3] = {};
#endif
};
std::mutex g_camera_uploads_mutex;
std::unordered_map<uint64_t, CameraUpload> g_camera_uploads;
uint64_t g_camera_upload_revision = 0; // protected by g_camera_uploads_mutex
struct SunShadowUpload { uint64_t frame; float cascades; };
std::unordered_map<uint64_t, SunShadowUpload> g_sun_shadow_uploads;
struct AoUpload { uint64_t frame, revision; float values[36]; };
std::unordered_map<uint64_t, AoUpload> g_ao_uploads;
struct TemporalUpload { uint64_t frame = ~0ull; float x = 0, y = 0; };
TemporalUpload g_temporal_upload;

#ifdef ACS_DEV
struct MotionSubmissionProbe {
	uint64_t camera_frame = ~0ull, camera_revision = 0, record_frame = 0, resource = 0;
	bool adjusted = false;
};
std::mutex g_motion_submission_mutex;
std::unordered_map<uint64_t, MotionSubmissionProbe> g_motion_recording_probe, g_motion_finished_probe;
MotionSubmissionProbe g_motion_submitted_probe;
void remember_motion_submission(ID3D11DeviceContext *context, uint64_t resource, const CameraUpload &upload, bool adjusted)
{
	if (context->GetType() != D3D11_DEVICE_CONTEXT_DEFERRED) return;
	const std::lock_guard<std::mutex> lock(g_motion_submission_mutex);
	g_motion_recording_probe[reinterpret_cast<uint64_t>(context)] =
		{ upload.frame, upload.revision, t_draw_frame, resource, adjusted };
}
void on_motion_submission(reshade::api::command_list *primary, reshade::api::command_list *secondary)
{
	const std::shared_lock<std::shared_mutex> callback(g_upload_callbacks);
	if (g_upload_stopping.load() || primary->get_device()->get_api() != reshade::api::device_api::d3d11) return;
	const std::lock_guard<std::mutex> lock(g_motion_submission_mutex);
	const uint64_t key = secondary->get_native();
	// This event's native handle is not guaranteed to be an ID3D11DeviceContext.
	// Match the recording key we observed on a real draw; do not query COM here.
	// FinishCommandList reports (finished list, recording context), whereas
	// ExecuteCommandList reports (executing context, finished list).
	const auto recording = g_motion_recording_probe.find(key);
	if (recording != g_motion_recording_probe.end())
	{
		g_motion_finished_probe[primary->get_native()] = recording->second;
		g_motion_recording_probe.erase(recording);
	}
	else
	{
		const auto found = g_motion_finished_probe.find(key);
		if (found != g_motion_finished_probe.end()) g_motion_submitted_probe = found->second;
	}
}
void on_motion_list_destroy(reshade::api::command_list *list)
{
	const std::shared_lock<std::shared_mutex> callback(g_upload_callbacks);
	if (g_upload_stopping.load()) return;
	const std::lock_guard<std::mutex> lock(g_motion_submission_mutex);
	g_motion_finished_probe.erase(list->get_native());
	g_motion_recording_probe.erase(list->get_native());
}
void report_motion_submission()
{
	static uint64_t last_report = 0;
	if (g_uploaded_motion_frame == g_frame || GetTickCount64() < last_report + 1000) return;
	last_report = GetTickCount64();
	const std::lock_guard<std::mutex> lock(g_motion_submission_mutex);
	const auto &submitted = g_motion_submitted_probe;
	log_line("motion submission mismatch: scene=%llu global_camera=%llu submitted_camera=%llu submitted_revision=%llu recorded_scene=%llu adjusted=%d resource=%llx lists=%zu",
		g_frame, g_uploaded_motion_frame, submitted.camera_frame, submitted.camera_revision,
		submitted.record_frame, submitted.adjusted, submitted.resource, g_motion_finished_probe.size());
}
#endif

// Read-only snapshots also cover perspective scenes which omit the motion/TAA
// draws. Their bound constant buffers still provide current and previous views.
struct RecordedConstants { uint64_t frame; UINT bytes; float values[164]; };
std::unordered_map<uint64_t, RecordedConstants> g_recorded_constants;
void record_constants(uint64_t resource, UINT bytes, const void *data)
{
	if (bytes != 656 && bytes != 224) return;
	RecordedConstants captured = {};
	captured.frame = g_upload_frame.load(std::memory_order_relaxed);
	captured.bytes = bytes;
	std::memcpy(captured.values, data, bytes);
	const std::lock_guard<std::mutex> metadata(g_camera_uploads_mutex);
	g_recorded_constants[resource] = captured;
}

bool temporal_upload(uint64_t frame, float &x, float &y)
{
	const std::lock_guard<std::mutex> lock(g_camera_uploads_mutex);
	if (g_temporal_upload.frame != frame)
		return false;
	x = g_temporal_upload.x; y = g_temporal_upload.y;
	return true;
}

bool full_camera_jitter(uint64_t frame = ~0ull)
{
	if (frame == ~0ull) frame = g_upload_frame.load(std::memory_order_relaxed);
	return (camera_mode() == 2 || camera_mode() == 3) &&
		g_upload_patch_active.load(std::memory_order_relaxed) && !original_shadows() &&
		!camera_correction_disabled() &&
		(g_native_camera_parity.load(std::memory_order_relaxed) >= 0 || g_cinematic_active.load(std::memory_order_relaxed)) &&
		frame >= g_full_camera_from.load() && (g_temporal_seen + 5 >= frame || g_cinematic_seen + 5 >= frame);
}

void desired_camera_jitter(uint64_t frame, unsigned width, float &x, float &y)
{
	// DLSS phase count scales with the area ratio (32 phases at Performance).
	const float ratio = static_cast<float>(g_upload_screen_width.load()) / width;
	const unsigned phases = static_cast<unsigned>(8.0f * ratio * ratio + 0.999f);
	const unsigned index = static_cast<unsigned>(frame % (phases != 0 ? phases : 1)) + 1;
	float strength = kProjectionJitterStrength;
#ifdef ACS_DEV
	strength = projection_jitter_strength(frame);
#endif
	x = (halton(index, 2) - 0.5f) * strength;
	y = (halton(index, 3) - 0.5f) * strength;
}

bool camera_upload(uint64_t resource, CameraUpload &upload)
{
	const std::lock_guard<std::mutex> lock(g_camera_uploads_mutex);
	const auto found = g_camera_uploads.find(resource);
	if (found == g_camera_uploads.end())
		return false;
	upload = found->second;
	return true;
}

#include "camera_math.h"

void publish_upload_frame(uint64_t frame)
{
	uint64_t known = g_upload_frame.load(std::memory_order_relaxed);
	while (known < frame && !g_upload_frame.compare_exchange_weak(known, frame, std::memory_order_relaxed)) {}
}

void on_upload_present(reshade::api::command_queue *queue, reshade::api::swapchain *swapchain,
	const reshade::api::rect *, const reshade::api::rect *, uint32_t, const reshade::api::rect *)
{
	const std::shared_lock<std::shared_mutex> lock(g_upload_callbacks);
	if (g_upload_stopping.load(std::memory_order_acquire) ||
		queue->get_device()->get_api() != reshade::api::device_api::d3d11)
		return;
	const HWND window = static_cast<HWND>(swapchain->get_hwnd());
	if (g_upload_window.load() == nullptr)
	{
		wchar_t title[128] = {};
		GetWindowTextW(window, title, 128);
		if (wcscmp(title, L"Assassin's Creed Syndicate") != 0)
			return;
		g_upload_window.store(window);
	}
	if (window == g_upload_window.load())
	{
		commit_game_resolution();
		const uint64_t scene = g_immediate_scene_frame.load(std::memory_order_acquire);
#ifdef ACS_DEV
		static unsigned thread_reports = 0;
		if (scene != g_frame && thread_reports < 5)
		{
			++thread_reports;
			log_line("camera Present clock: callback_local=%llu immediate_scene=%llu next_upload=%llu thread=%lu",
				g_frame, scene, scene + 1, GetCurrentThreadId());
		}
#endif
		if (g_upload_width.load() != 0)
			// Generated presentations may repeat without new game draws. Keep
			// uploads on the next scene frame instead of advancing a second clock.
			publish_upload_frame(scene + 1);
	}
}

void on_upload_map(reshade::api::device *device, reshade::api::resource resource,
	uint64_t offset, uint64_t, reshade::api::map_access access, void **data)
{
	if (t_video_replay) return;
	const std::shared_lock<std::shared_mutex> lock(g_upload_callbacks);
	if (g_upload_stopping.load(std::memory_order_acquire) || access == reshade::api::map_access::read_only ||
		(original_shadows() && !observe_original_camera()) || camera_correction_disabled() ||
		offset != 0 || data == nullptr || *data == nullptr || device->get_api() != reshade::api::device_api::d3d11)
		return;
	const auto desc = device->get_resource_desc(resource);
	if ((desc.usage & reshade::api::resource_usage::constant_buffer) == reshade::api::resource_usage::undefined ||
		(desc.buffer.size != 656 && desc.buffer.size != 224 && desc.buffer.size != 1328 && desc.buffer.size != 144))
		return;
	t_uploads[resource.handle] = { static_cast<float *>(*data), static_cast<UINT>(desc.buffer.size) };
}

void on_upload_unmap(reshade::api::device *, reshade::api::resource resource)
{
	if (t_video_replay) return;
	const std::shared_lock<std::shared_mutex> lock(g_upload_callbacks);
	if (g_upload_stopping.load(std::memory_order_acquire))
		return;
	const auto found = t_uploads.find(resource.handle);
	if (found == t_uploads.end())
		return;
	const MappedUpload upload = found->second;
	t_uploads.erase(found);
	struct RecordAfterCorrection
	{
		uint64_t resource;
		MappedUpload upload;
		~RecordAfterCorrection() { record_constants(resource, upload.bytes, upload.data); }
	} recorded = { resource.handle, upload };
	if ((original_shadows() && !observe_original_camera()) || camera_correction_disabled())
		return;
	float copy[164];
	const float *v = upload.data;

	if (upload.bytes == 144)
	{
		AoUpload ao = {};
		ao.frame = g_upload_frame.load();
		std::memcpy(ao.values, v, sizeof(ao.values));
		const std::lock_guard<std::mutex> metadata(g_camera_uploads_mutex);
		ao.revision = ++g_camera_upload_revision;
		g_ao_uploads[resource.handle] = ao;
		return;
	}
	if (upload.bytes == 1328)
	{
		const SunShadowUpload shadow = { g_upload_frame.load(), v[136] };
		const std::lock_guard<std::mutex> metadata(g_camera_uploads_mutex);
		g_sun_shadow_uploads[resource.handle] = shadow;
		return;
	}
	if (upload.bytes == 656)
	{
		// Read write-combined upload memory once, then calculate in normal RAM.
		std::memcpy(copy, upload.data, sizeof(copy));
		v = copy;
	}
	const unsigned width = g_upload_width.load(std::memory_order_relaxed);
	const unsigned height = g_upload_height.load(std::memory_order_relaxed);
	if (width == 0 || height == 0)
		return;
	if (upload.bytes == 656 && std::fabs(v[128] * width - 1.0f) < 0.01f && std::fabs(v[129] * height - 1.0f) < 0.01f)
	{
		CameraUpload current = {};
		current.frame = g_upload_frame.load();
		current.width = width; current.height = height;
		current.x = v[42] * width;
		current.y = v[46] * height;
#ifdef ACS_DEV
		std::memcpy(current.eye, v, sizeof(current.eye));
		std::memcpy(current.direction, v + 4, sizeof(current.direction));
#endif
		const bool native = std::fabs(current.x + current.y - 1.0f) < 0.01f &&
			(std::fabs(current.x) < 0.01f || std::fabs(current.x - 1.0f) < 0.01f) &&
			(std::fabs(current.y) < 0.01f || std::fabs(current.y - 1.0f) < 0.01f);
		if (native)
		{
			// These two projection positions contain a fixed screen-centre offset.
			// Learn their frame parity before replacing them with full 2D sampling.
			current.native_valid = true;
			current.native_x = 0.25f - current.x * 0.5f;
			current.native_y = current.y * 0.5f - 0.25f;
			const int parity = (current.x > 0.5f ? 1 : 0) ^ static_cast<int>(current.frame & 1);
			const int old = g_native_camera_parity.exchange(parity);
			if (old < 0 && camera_mode() >= 2 && g_upload_patch_active.load())
			{
				g_full_camera_from.store(current.frame + 1);
				g_camera_reset_frame.store(current.frame + 1);
			}
			else if (old >= 0 && old != parity && g_upload_patch_active.load())
				g_camera_reset_frame.store(current.frame);
		}
		const bool cinematic_zero = g_cinematic_active.load(std::memory_order_relaxed) &&
			std::fabs(current.x) < 0.01f && std::fabs(current.y) < 0.01f;
		if (cinematic_zero)
		{
			current.native_valid = true;
			current.native_x = current.native_y = 0;
		}
		if (g_upload_patch_active.load(std::memory_order_relaxed) &&
			!original_shadows() && !camera_correction_disabled() &&
			std::fabs(v[54] + 1.0f) < 0.001f && std::fabs(v[55]) < 0.001f)
		{
			if (full_camera_jitter(current.frame) && (native || (std::fabs(current.x) < 0.01f && std::fabs(current.y) < 0.01f)))
			{
				float x = 0, y = 0;
				desired_camera_jitter(current.frame, width, x, y);
				// Keep the native mean image centre, for both geometry and lights.
				current.extra_x = cinematic_zero ? x : x - 0.25f + current.x * 0.5f;
				current.extra_y = cinematic_zero ? y : y + 0.25f - current.y * 0.5f;
				current.projection = true;
			}
			else if (!full_camera_jitter(current.frame))
				extra_offset(current.frame, current.extra_x, current.extra_y);
			if (current.extra_x != 0.0f || current.extra_y != 0.0f)
			{
				// The same pass buffer also feeds HUD shaders. Keep its unmodified
				// contents so those draws can bind a private, unjittered copy.
				std::memcpy(current.original, copy, sizeof(copy));
				if (current.projection)
				{
					shift_camera_projection(copy, current.extra_x, current.extra_y);
					std::memcpy(upload.data + 10 * 4, copy + 10 * 4, 21 * 16);
				}
				else
				{
					shift_camera_inverse(copy, current.extra_x, current.extra_y);
					std::memcpy(upload.data + 23 * 4, copy + 23 * 4, 8 * 16);
				}
				current.corrected = true;
			}
		}
		{
			const std::lock_guard<std::mutex> metadata(g_camera_uploads_mutex);
			current.revision = ++g_camera_upload_revision;
			g_camera_uploads[resource.handle] = current;

		}

	}
	else if (upload.bytes == 224 && resource.handle == g_temporal_cb_id.load(std::memory_order_relaxed))
	{
		// Preserve the game's motion-blur input when changing the camera inverse.
		// DLSS removes the remaining jitter separately at full precision.
		if (g_upload_patch_active.load(std::memory_order_relaxed) && !original_shadows() &&
			std::fabs(std::fabs(v[49] * width * 0.5f) - 0.25f) < 0.01f &&
			std::fabs(std::fabs(v[50] * height * 0.5f) - 0.25f) < 0.01f)
		{
			float temporal[56];
			std::memcpy(temporal, upload.data, sizeof(temporal));
			float x = 0, y = 0;
			const uint64_t frame = g_upload_frame.load(std::memory_order_relaxed);
			extra_offset(frame, x, y);
			shift_temporal_motion(temporal, x, y, width, height);
			std::memcpy(upload.data + 32, temporal + 32, 8 * sizeof(float));
			{
				const std::lock_guard<std::mutex> metadata(g_camera_uploads_mutex);
				g_temporal_upload = { frame, x, y };
			}
		}

	}
}

bool on_shadow_upload(reshade::api::device *device, const void *data, reshade::api::resource resource, uint64_t offset, uint64_t size)
{
	if (t_video_replay) return false;
	const std::shared_lock<std::shared_mutex> lock(g_upload_callbacks);
	if (g_upload_stopping.load(std::memory_order_acquire) || data == nullptr || offset != 0 || size < 144 ||
		device->get_api() != reshade::api::device_api::d3d11)
		return false;
	const auto desc = device->get_resource_desc(resource);
	if (desc.type != reshade::api::resource_type::buffer ||
		(desc.buffer.size != 1328 && desc.buffer.size != 144 && desc.buffer.size != 656 && desc.buffer.size != 224) ||
		(desc.usage & reshade::api::resource_usage::constant_buffer) == reshade::api::resource_usage::undefined)
		return false;
	if ((desc.buffer.size == 656 || desc.buffer.size == 224) && size >= desc.buffer.size)
	{
		record_constants(resource.handle, static_cast<UINT>(desc.buffer.size), data);
		return false;
	}

	if (desc.buffer.size == 144)
	{
		AoUpload ao = {};
		ao.frame = g_upload_frame.load();
		std::memcpy(ao.values, data, sizeof(ao.values));
		const std::lock_guard<std::mutex> metadata(g_camera_uploads_mutex);
		ao.revision = ++g_camera_upload_revision;
		g_ao_uploads[resource.handle] = ao;
		return false;
	}
	if (size < 137 * sizeof(float)) return false;
	const SunShadowUpload shadow = { g_upload_frame.load(), static_cast<const float *>(data)[136] };
	const std::lock_guard<std::mutex> metadata(g_camera_uploads_mutex);
	g_sun_shadow_uploads[resource.handle] = shadow;
	return false; // Observe; let the game perform its original upload.
}

bool on_shadow_upload_command(reshade::api::command_list *commands, const void *data, reshade::api::resource resource, uint64_t offset, uint64_t size)
{
	return on_shadow_upload(commands->get_device(), data, resource, offset, size);
}



#ifdef ACS_DEV
void on_scene_state(reshade::api::effect_runtime *runtime)
{
	const std::shared_lock<std::shared_mutex> lock(g_upload_callbacks);
	if (g_upload_stopping.load(std::memory_order_acquire) || g_dir.empty() ||
		!DeleteFileW((g_dir + L"\\run_scene_state").c_str())) return;
	const auto now = GetTickCount64();
	g_screen_trace_until = now + 15000;
	uint32_t width = 0, height = 0;
	runtime->get_screenshot_width_and_height(&width, &height);
	if (width == 0 || height == 0 || uint64_t(width) * height > 7680ull * 4320) return;
	std::vector<uint8_t> pixels(size_t(width) * height * 4);
	if (!runtime->capture_screenshot(pixels.data())) return;
	CreateDirectoryW((g_dir + L"\\capture").c_str(), nullptr);
	const std::wstring name = L"screen_state_" + std::to_wstring(now) + L".bin";
	FILE *file = _wfopen((g_dir + L"\\capture\\" + name).c_str(), L"wb");
	if (file == nullptr) return;
	fwrite(&width, sizeof(width), 1, file);
	fwrite(&height, sizeof(height), 1, file);
	fwrite(pixels.data(), 1, pixels.size(), file);
	fclose(file);
	log_line("screen state: captured %ls, render=%ux%u fxaa_frame=%llu taa_frame=%llu eval_frame=%llu draw_frame=%llu",
		name.c_str(), g_fxaa_width, g_fxaa_height, g_fxaa_size_frame, g_temporal_seen.load(), g_last_eval, g_frame);
}
#endif

void start_upload_observer(HMODULE module)
{
	g_upload_module = module;
#ifdef ACS_DEV
	if (!reshade::register_addon(module))
		return;
#endif
	g_upload_registered = true;
#ifdef ACS_DEV
	reshade::register_event<reshade::addon_event::reshade_present>(on_scene_state);
	reshade::register_event<reshade::addon_event::execute_secondary_command_list>(on_motion_submission);
	reshade::register_event<reshade::addon_event::destroy_command_list>(on_motion_list_destroy);
	start_character_probe();
#else
	start_character_runtime();
#endif
	start_video_vsr();
	reshade::register_event<reshade::addon_event::map_buffer_region>(on_upload_map);
	reshade::register_event<reshade::addon_event::unmap_buffer_region>(on_upload_unmap);
	reshade::register_event<reshade::addon_event::present>(on_upload_present);
	reshade::register_event<reshade::addon_event::update_buffer_region>(on_shadow_upload);
	reshade::register_event<reshade::addon_event::update_buffer_region_command>(on_shadow_upload_command);
}

void stop_upload_observer()
{
	g_upload_stopping.store(true, std::memory_order_release);
	if (g_upload_registered)
	{
#ifdef ACS_DEV
		reshade::unregister_event<reshade::addon_event::reshade_present>(on_scene_state);
		reshade::unregister_event<reshade::addon_event::execute_secondary_command_list>(on_motion_submission);
		reshade::unregister_event<reshade::addon_event::destroy_command_list>(on_motion_list_destroy);
		unregister_character_probe();
#else
		unregister_character_runtime();
#endif
		unregister_video_vsr();
		reshade::unregister_event<reshade::addon_event::map_buffer_region>(on_upload_map);
		reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(on_upload_unmap);
		reshade::unregister_event<reshade::addon_event::present>(on_upload_present);
		reshade::unregister_event<reshade::addon_event::update_buffer_region>(on_shadow_upload);
		reshade::unregister_event<reshade::addon_event::update_buffer_region_command>(on_shadow_upload_command);
		g_upload_registered = false;
#ifdef ACS_DEV
		reshade::unregister_addon(g_upload_module);
#endif
	}
	const std::unique_lock<std::shared_mutex> lock(g_upload_callbacks);
}
