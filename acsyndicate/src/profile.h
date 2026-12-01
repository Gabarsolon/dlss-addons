// Development only. Included inside core.cpp's anonymous namespace.
// Timestamp disjoint queries enclose immediate-context frame intervals. Shadow
// work recorded on deferred contexts is measured by an on/off/on frame-time test.
enum class ProfileStage : unsigned { Inputs, Ngx, Sharpen, Hud, Copy, Specular, Count };
constexpr unsigned kProfileStages = static_cast<unsigned>(ProfileStage::Count);
constexpr unsigned kProfileSpans = 24;

struct ProfileSpan
{
	ID3D11Query *begin = nullptr, *end = nullptr;
	ProfileStage stage = ProfileStage::Inputs;
};
struct ProfileFrame
{
	ID3D11Query *disjoint = nullptr;
	ProfileSpan spans[kProfileSpans];
	unsigned used = 0, round = 0, evaluations = 0, successes = 0, overflow = 0;
	bool pending = false, sampled = false;
};
struct ProfileResult
{
	double milliseconds[kProfileStages] = {};
	uint64_t calls[kProfileStages] = {}, gpu_frames = 0, evaluations = 0,
		successes = 0, repeated_frames = 0, overflow = 0, rejected = 0;
	double fps = 0.0, frame_ms = 0.0;
	uint64_t presented_frames = 0;
	bool complete = false, reported = false;
};
ProfileFrame g_profile_frames[8];
ProfileFrame *g_profile_current = nullptr;
ProfileResult g_profile_results[3];
std::atomic<bool> g_profile_shadow_off{ false };
std::atomic<bool> g_profile_shadow_legacy{ false };
std::atomic<bool> g_picture_original{ false };
std::atomic<int> g_camera_mode{ 2 }; // 0 original, 1 inverse upload, 2 projection jitter
std::atomic<int> g_profile_counted_round{ -1 };
std::atomic<uint64_t> g_profile_corrections[3] = {};
bool g_profile_compare_shadow = false;
bool g_profile_compare_character = false;
int g_profile_saved_character = -1;
float g_profile_start_eye[3] = {}, g_profile_start_direction[3] = {};
int g_profile_round = -1;
bool g_profile_counting = false, g_profile_draining = false;
unsigned long long g_profile_since = 0, g_profile_first_frame = 0,
	g_profile_seen_frame = ~0ull, g_profile_looked = 0;

bool original_shadows()
{
	return g_camera_mode.load(std::memory_order_relaxed) == 0 ||
		g_profile_shadow_legacy.load(std::memory_order_relaxed) || g_picture_original.load(std::memory_order_relaxed);
}

void profile_correction()
{
	const int round = g_profile_counted_round.load(std::memory_order_relaxed);
	if (round >= 0)
		g_profile_corrections[round].fetch_add(1, std::memory_order_relaxed);
}

void profile_poll(ID3D11DeviceContext *context)
{
	for (auto &frame : g_profile_frames)
	{
		if (!frame.pending)
			continue;
		D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock = {};
		const HRESULT status = context->GetData(frame.disjoint, &clock, sizeof(clock), D3D11_ASYNC_GETDATA_DONOTFLUSH);
		if (status == S_FALSE)
			continue;
		double elapsed[kProfileStages] = {};
		uint64_t calls[kProfileStages] = {};
		bool ready = true, valid = status == S_OK && !clock.Disjoint && clock.Frequency != 0;
		for (unsigned i = 0; valid && i < frame.used; ++i)
		{
			UINT64 begin = 0, end = 0;
			const HRESULT a = context->GetData(frame.spans[i].begin, &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH);
			const HRESULT b = context->GetData(frame.spans[i].end, &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH);
			if (a == S_FALSE || b == S_FALSE)
			{
				ready = false;
				break;
			}
			valid = a == S_OK && b == S_OK && end >= begin;
			if (valid)
			{
				const auto stage = static_cast<unsigned>(frame.spans[i].stage);
				elapsed[stage] += 1000.0 * (end - begin) / clock.Frequency;
				++calls[stage];
			}
		}
		if (!ready)
			continue;
		frame.pending = false;
		if (!frame.sampled)
			continue;
		auto &result = g_profile_results[frame.round];
		if (!valid)
		{
			++result.rejected;
			continue;
		}
		++result.gpu_frames;
		result.evaluations += frame.evaluations;
		result.successes += frame.successes;
		result.repeated_frames += frame.evaluations > 1;
		result.overflow += frame.overflow;
		for (unsigned i = 0; i < kProfileStages; ++i)
		{
			result.milliseconds[i] += elapsed[i];
			result.calls[i] += calls[i];
		}
	}
}

struct ProfileScope
{
	ID3D11DeviceContext *context;
	ProfileSpan *span = nullptr;
	ProfileScope(ID3D11DeviceContext *from, ProfileStage stage) : context(from)
	{
		if (g_profile_current == nullptr || from->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
			return;
		auto &frame = *g_profile_current;
		if (frame.used == kProfileSpans)
		{
			++frame.overflow;
			return;
		}
		auto &next = frame.spans[frame.used];
		D3D11_QUERY_DESC desc = { D3D11_QUERY_TIMESTAMP, 0 };
		if (next.begin == nullptr)
			g_device->CreateQuery(&desc, &next.begin);
		if (next.end == nullptr)
			g_device->CreateQuery(&desc, &next.end);
		if (next.begin == nullptr || next.end == nullptr)
		{
			++frame.overflow;
			return;
		}
		span = &next;
		span->stage = stage;
		++frame.used;
		context->End(span->begin);
	}
	~ProfileScope() { finish(); }
	void finish()
	{
		if (span != nullptr)
			context->End(span->end);
		span = nullptr;
	}
};

void profile_report()
{
	const char *const names[] = { "baseline", "shadow fix off", "baseline repeat" };
	const char *const compare_names[] = { "original shadows", "optimized shadows", "original repeat" };
	const char *const character_names[] = { "character motion off", "character motion on", "character motion off repeat" };
	const char *const stages[] = { "motion inputs", "NGX evaluation", "sharpening", "HUD composition", "copies", "specular AA" };
	for (unsigned round = 0; round < 3; ++round)
	{
		auto &result = g_profile_results[round];
		bool pending = false;
		for (const auto &frame : g_profile_frames)
			pending |= frame.pending && frame.sampled && frame.round == round;
		if (!result.complete || result.reported || pending)
			continue;
		result.reported = true;
		log_line("profile: %s | %.1f fps (%.3f ms) | %llu valid GPU frames, %llu rejected, %llu missing spans",
			g_profile_compare_character ? character_names[round] : g_profile_compare_shadow ? compare_names[round] : names[round], result.fps, result.frame_ms, result.gpu_frames, result.rejected, result.overflow);
		log_line("profile:   recorded depth corrections/frame %.3f", result.presented_frames != 0 ?
			static_cast<double>(g_profile_corrections[round].load(std::memory_order_relaxed)) / result.presented_frames : 0.0);
		if (result.gpu_frames == 0)
			continue;
		const double frames = static_cast<double>(result.gpu_frames);
		for (unsigned i = 0; i < kProfileStages; ++i)
			log_line("profile:   %-16s %.3f GPU ms/frame | %.2f calls/frame",
				stages[i], result.milliseconds[i] / frames, result.calls[i] / frames);
		log_line("profile:   NGX attempts/frame %.3f, successes/frame %.3f, frames with repeated attempts %llu",
			result.evaluations / frames, result.successes / frames, result.repeated_frames);
	}
}

// Called once at the start of each frame's immediate-context draws. Query reads
// never flush or wait; unresolved packets are left pending and cannot be reused.
void profile_tick(ID3D11DeviceContext *context, uint64_t frame, bool available)
{
	if (g_profile_seen_frame == frame)
		return;
	g_profile_seen_frame = frame;
	if (g_profile_current != nullptr)
	{
		context->End(g_profile_current->disjoint);
		g_profile_current->pending = true;
		g_profile_current = nullptr;
	}
	profile_poll(context);
	profile_report();
	if (g_profile_draining)
	{
		bool pending = false;
		for (const auto &entry : g_profile_frames)
			pending |= entry.pending;
		if (!pending)
		{
			g_profile_draining = false;
			log_line("profile: done; settings restored");
		}
		return;
	}
	const auto now = GetTickCount64();
	if (g_profile_round < 0)
	{
		if (!available || g_device == nullptr || now < g_profile_looked + 1000)
			return;
		g_profile_looked = now;
		g_profile_compare_character = DeleteFileW((g_dir + L"\\run_character_profile").c_str()) != FALSE;
		g_profile_compare_shadow = !g_profile_compare_character && DeleteFileW((g_dir + L"\\run_shadow_compare").c_str()) != FALSE;
		if (!g_profile_compare_character && !g_profile_compare_shadow && !DeleteFileW((g_dir + L"\\run_profile").c_str()))
			return;
		for (auto &result : g_profile_results)
			result = {};
		for (auto &corrections : g_profile_corrections)
			corrections.store(0, std::memory_order_relaxed);
		g_profile_round = 0;
		g_profile_shadow_legacy.store(g_profile_compare_shadow, std::memory_order_relaxed);
		g_profile_counting = false;
		g_profile_since = now;
		if (g_profile_compare_character)
		{
			g_profile_saved_character = g_character_motion_override;
			g_character_motion_override = 0;
			std::memcpy(g_profile_start_eye, g_uploaded_eye, sizeof(g_profile_start_eye));
			std::memcpy(g_profile_start_direction, g_uploaded_direction, sizeof(g_profile_start_direction));
		}
		log_line("profile: started; selected model and render size unchanged; 3s warmup + 6s per interval");
		log_line(g_profile_compare_character ? "profile: character motion off / on / off; camera movement cancels the comparison" : g_profile_compare_shadow ?
			"profile: original / optimized / original; shadow correction stays enabled" :
			"profile: shadow correction on / off / on; visual flicker during middle interval is expected");
	}
	DWORD foreground = 0;
	GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
	float moved = 0, rotated = 0;
	for (unsigned i = 0; i < 3; ++i)
	{
		const float a = g_uploaded_eye[i] - g_profile_start_eye[i], b = g_uploaded_direction[i] - g_profile_start_direction[i];
		moved += a * a; rotated += b * b;
	}
	const bool camera_changed = g_profile_compare_character && (moved > 0.01f || rotated > 0.0001f);
	if (!available || foreground != GetCurrentProcessId() || camera_changed)
	{
		g_profile_round = -1;
		g_profile_shadow_off.store(false, std::memory_order_relaxed);
		g_profile_shadow_legacy.store(false, std::memory_order_relaxed);
		if (g_profile_compare_character) g_character_motion_override = g_profile_saved_character;
		g_profile_counted_round.store(-1, std::memory_order_relaxed);
		g_profile_draining = true;
		log_line("profile: cancelled (foreground pid %lu, game pid %lu, available %d); incomplete interval discarded",
			foreground, GetCurrentProcessId(), available);
		if (camera_changed) log_line("profile: camera moved or rotated; character comparison cancelled");
		return;
	}
	if (!g_profile_counting && now >= g_profile_since + 3000)
	{
		g_profile_counting = true;
		g_profile_since = now;
		g_profile_first_frame = frame;
		g_profile_counted_round.store(g_profile_round, std::memory_order_relaxed);
	}
	else if (g_profile_counting && now >= g_profile_since + 6000)
	{
		auto &result = g_profile_results[g_profile_round];
		const double frames = static_cast<double>(frame - g_profile_first_frame);
		result.fps = frames * 1000.0 / (now - g_profile_since);
		result.frame_ms = frames != 0 ? (now - g_profile_since) / frames : 0.0;
		result.complete = true;
		result.presented_frames = frame - g_profile_first_frame;
		g_profile_counted_round.store(-1, std::memory_order_relaxed);
		g_profile_counting = false;
		g_profile_since = now;
		if (++g_profile_round == 3)
		{
			g_profile_round = -1;
			g_profile_draining = true;
		}
		if (g_profile_compare_character)
			g_character_motion_override = g_profile_round < 0 ? g_profile_saved_character : g_profile_round == 1 ? 1 : 0;
		g_profile_shadow_off.store(!g_profile_compare_character && !g_profile_compare_shadow && g_profile_round == 1, std::memory_order_relaxed);
		g_profile_shadow_legacy.store(g_profile_compare_shadow && (g_profile_round == 0 || g_profile_round == 2), std::memory_order_relaxed);
	}
	if (g_profile_round < 0)
		return;
	for (auto &entry : g_profile_frames)
	{
		if (entry.pending)
			continue;
		if (entry.disjoint == nullptr)
		{
			D3D11_QUERY_DESC desc = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
			g_device->CreateQuery(&desc, &entry.disjoint);
		}
		if (entry.disjoint == nullptr)
			continue;
		entry.used = entry.evaluations = entry.successes = entry.overflow = 0;
		entry.round = static_cast<unsigned>(g_profile_round);
		entry.sampled = g_profile_counting;
		g_profile_current = &entry;
		context->Begin(entry.disjoint);
		break;
	}
}

void profile_stop()
{
	if (g_profile_compare_character) g_character_motion_override = g_profile_saved_character;
	g_profile_shadow_off.store(false, std::memory_order_relaxed);
	g_profile_shadow_legacy.store(false, std::memory_order_relaxed);
	g_profile_counted_round.store(-1, std::memory_order_relaxed);
	// The core is unloaded only under the loader's exclusive lock. End a live
	// interval on its immediate context before releasing its query objects.
	if (g_profile_current != nullptr && g_device != nullptr)
	{
		ID3D11DeviceContext *context = nullptr;
		g_device->GetImmediateContext(&context);
		context->End(g_profile_current->disjoint);
		context->Release();
	}
	g_profile_current = nullptr;
	for (auto &frame : g_profile_frames)
	{
		release(frame.disjoint);
		for (auto &span : frame.spans)
		{
			release(span.begin);
			release(span.end);
		}
		frame = {};
	}
}
