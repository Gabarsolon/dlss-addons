// Vulkan backend of the core (DOOMx64vk.exe): DLAA and Super Resolution at the game's TSSAA resolve,
// and in development builds a frame capture with F11. Command lists are recorded on several threads at once.
#define ImTextureID ImU64
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include "host.h"
#include "vk_layer.h"
#include "vk_dlss.h"
#include "vk_replace.h"
#include "vk_profile.h"
#include "engine_vars.h"
#include "jitter.h"
#include "version.h"
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <set>
#include <shared_mutex>
#include <string>
#include <vector>

using namespace reshade::api;
namespace d16::vk {
namespace {

Host g_host;
FILE *g_logfile;
#ifdef D16_RELEASE
const wchar_t *g_log_mode = L"w"; // the last run only; a second device in it adds to the file
#else
constexpr wchar_t g_log_mode[] = L"a";
#endif
std::wstring g_ini;
bool g_hotkeys = true, g_dlaa = true, g_more_jitter = false;
float g_sharpness = 0;
int g_supersample = 100; // size of DLSS's picture in percent of the screen's, each way

Dlss g_dlss;
Replace g_replace;
constexpr uint32_t kResolveHash = 0x43279944, kFullscreenVs = 0xd0d4323f, kAoHash = 0xa4a443fe, kAoReaderHash = 0xad6a3787,
	kBlurHash = 0xbc27c5b0, kDownsampleHash = 0x879dadab, kGradeHash = 0xd7f26d55, kFinalHash = 0xe6d172d9;
struct QualityMode { const char *name; float scale; };
constexpr QualityMode kQualityModes[] = { { "DLAA (100%)", 1.0f }, { "Quality (67%)", 0.667f }, { "Balanced (58%)", 0.58f },
	{ "Performance (50%)", 0.5f }, { "Ultra performance (33%)", 0.333f } };
int g_quality = 0;
bool g_detail = true, g_full_ao = true; // Super Resolution only
bool g_game_sharpening = false; // the game's own, tuned for TSSAA; it brings back the steps DLSS removes

}
void log(const char *fmt, ...) {
	if (!g_logfile) return;
	va_list args; va_start(args, fmt); vfprintf(g_logfile, fmt, args); va_end(args); fputc('\n', g_logfile); fflush(g_logfile);
}
namespace {
void add(std::string &out, const char *fmt, ...) {
	char text[512]; va_list args; va_start(args, fmt); vsnprintf(text, sizeof(text), fmt, args); va_end(args); out += text;
}

// --- What each command list has bound ------------------------------------------------------------
struct Descriptor { descriptor_type type; uint64_t view = 0, sampler = 0, buffer = 0, offset = 0, size = 0; unsigned frame = 0; };
using Table = std::map<uint32_t, Descriptor>; // key: binding << 8 | array element
constexpr size_t kShards = 64;
struct Shard { std::mutex mutex; std::unordered_map<uint64_t, Table> tables; };
// Kept in Host::metadata across reloads. Raise the version when anything in here changes.
struct Descriptors {
	Shard shards[kShards];
	std::shared_mutex mutex;
	std::unordered_map<uint64_t, std::string> views;
	std::unordered_map<uint64_t, uint64_t> buffer_sizes;
} *g_sets;
constexpr uint32_t kDescriptorsVersion = 2;
Shard &shard(uint64_t table) { return g_sets->shards[(table >> 4 ^ table >> 12) % kShards]; }

// A descriptor may outlive the image it names, and asking the driver about a destroyed handle crashes.
// So a view or buffer is looked up only while the game is binding it, and forgotten when it is destroyed.

struct ConstantRef { uint64_t buffer, offset, size; size_t text; };
struct List {
	std::string text;
	uint32_t hash[8] = {};
	std::string targets;
	viewport view{}; rect scissor{};
	uint64_t tables[2][8] = {}; // graphics, compute
	std::vector<uint32_t> offsets[2][8];
	std::vector<ConstantRef> constants;
	unsigned draws = 0;
	bool whole = false; // recorded from its beginning
};
std::mutex g_mutex;
std::unordered_map<command_list *, List> g_lists;
#ifdef D16_RELEASE
constexpr bool g_capturing = false;
#else
std::atomic<bool> g_capturing = false;
#endif
std::atomic<unsigned> g_frame = 0;
unsigned g_frames_left = 0, g_capture_frame = 0, g_submits = 0;
bool g_request = false, g_key_down = false;
unsigned g_auto_capture = 0; // environment variable DOOMDLSS_CAPTURE_FRAME, for the offline test
std::string g_text, g_status;
std::vector<uint8_t> g_blob;
std::set<uint32_t> g_used;

std::string image(device *dev, resource_view view) {
	std::string out;
	if (!view.handle) return "null";
	const auto res = dev->get_resource_from_view(view);
	if (!res.handle) return "?";
	const auto desc = dev->get_resource_desc(res);
	const auto vd = dev->get_resource_view_desc(view);
	add(out, "%llx:%ux%ux%u:f%u:m%u+%u:l%u", res.handle, desc.texture.width, desc.texture.height, desc.texture.depth_or_layers, unsigned(vd.format), vd.texture.first_level, vd.texture.levels, vd.texture.first_layer);
	return out;
}

void know_view(device *dev, uint64_t view) {
	if (!view) return;
	{ const std::shared_lock lock(g_sets->mutex); if (g_sets->views.contains(view)) return; }
	auto text = image(dev, { view });
	const std::lock_guard lock(g_sets->mutex); g_sets->views[view] = std::move(text);
}
void know_buffer(device *dev, uint64_t buffer) {
	if (!buffer) return;
	{ const std::shared_lock lock(g_sets->mutex); if (g_sets->buffer_sizes.contains(buffer)) return; }
	const auto size = dev->get_resource_desc({ buffer }).buffer.size;
	const std::lock_guard lock(g_sets->mutex); g_sets->buffer_sizes[buffer] = size;
}
std::atomic<uint64_t> g_helper_views[3] = {}; // speed, tile velocity, lens flares, as the game sampled them last frame
void destroy_resource_view(device *, resource_view view) {
	g_dlss.forget((VkImageView)view.handle);
	for (auto &h : g_helper_views) { uint64_t old = view.handle; h.compare_exchange_strong(old, 0); }
	 const std::lock_guard lock(g_sets->mutex); g_sets->views.erase(view.handle); }
void destroy_resource(device *, resource res) { const std::lock_guard lock(g_sets->mutex); g_sets->buffer_sizes.erase(res.handle); }

void record(command_list *cmd, const char *what, uint32_t a, uint32_t b, uint32_t c, bool compute) {
	const std::lock_guard lock(g_mutex);
	const auto found = g_lists.find(cmd);
	if (found == g_lists.end()) return;
	List &l = found->second;
	add(l.text, "#%u %s %u %u %u", l.draws++, what, a, b, c);
	if (compute) { add(l.text, " cs=%08x", l.hash[6] ? l.hash[6] : l.hash[7]); g_used.insert(l.hash[6] ? l.hash[6] : l.hash[7]); }
	else {
		add(l.text, " vs=%08x fs=%08x vp=%g,%g,%g,%g sc=%d,%d,%d,%d rt=", l.hash[1], l.hash[5], l.view.x, l.view.y, l.view.width, l.view.height, l.scissor.left, l.scissor.top, l.scissor.right, l.scissor.bottom);
		l.text += l.targets; g_used.insert(l.hash[1]); g_used.insert(l.hash[5]);
	}
	l.text += '\n';
	for (int s = 0; s < 8; ++s) {
		const uint64_t table = l.tables[compute][s];
		if (!table) continue;
		Table copy;
		{ Shard &sh = shard(table); const std::lock_guard inner(sh.mutex); if (const auto t = sh.tables.find(table); t != sh.tables.end()) copy = t->second; }
		add(l.text, "  set%d %llx offsets", s, table);
		for (uint32_t o : l.offsets[compute][s]) add(l.text, " %u", o);
		l.text += '\n';
		// Dynamic offsets are listed in binding order.
		size_t dynamic = 0;
		for (auto &[key, d] : copy) {
			if ((d.type == descriptor_type::constant_buffer_with_dynamic_offset || d.type == descriptor_type::shader_storage_buffer_with_dynamic_offset) &&
				dynamic < l.offsets[compute][s].size()) d.offset += l.offsets[compute][s][dynamic++];
			add(l.text, "    b%u[%u] t%u ", key >> 8, key & 255, unsigned(d.type));
			if (d.buffer) {
				uint64_t whole = 0;
				{ const std::shared_lock known(g_sets->mutex); if (const auto b = g_sets->buffer_sizes.find(d.buffer); b != g_sets->buffer_sizes.end()) whole = b->second; }
				d.size = min(d.size, whole > d.offset ? whole - d.offset : 0);
				add(l.text, "buf %llx+%llu size %llu @", d.buffer, d.offset, d.size);
				l.constants.push_back({ d.buffer, d.offset, d.size, l.text.size() });
				l.text += "          ";
			} else if (d.view) {
				const std::shared_lock known(g_sets->mutex);
				const auto v = g_sets->views.find(d.view); l.text += v == g_sets->views.end() ? "destroyed" : v->second;
			}
			add(l.text, " w%u", d.frame);
			l.text += '\n';
		}
	}
}

// --- DLAA -------------------------------------------------------------------------------------------
// Per command list, always tracked. A list is recorded by one thread at a time, so only the map is locked.
struct AoJob { bool pending = false; VkPipeline pipeline{}; Bound bound; uint32_t count = 0, first = 0; int32_t vertex = 0; };
struct Live {
	uint32_t fs = 0, cs = 0;
	uint64_t pipelines[2] = {}; // graphics, compute
	Bound bound[2];
	bool in_pass = false, pending = false;
	resource_view target{}; uint32_t targets = 0, target_w = 0;
	bool scene = false, fullscreen = false, shifted = false; // scene: the pass draws with the scene's depth
	viewport view{}; rect scissor{};
	bool area_changed = false; // our viewport and scissor are set
	VkRenderPass pass{};
	// After the resolve in Super Resolution: the image the game resolved to, and those that hold a full picture.
	bool scaled = false; uint64_t resolved = 0; std::vector<uint64_t> full; float fraction[2] = {};
	AoJob ao;
	Resolve in{};
};
std::shared_mutex g_live_mutex;
std::unordered_map<command_list *, Live> g_live;
std::atomic<unsigned> g_resolve_frame = 0, g_sr_frame = 0, g_ao_frame = 0;
std::atomic<uint32_t> g_render_w = 0, g_render_h = 0, g_scene_w = 0, g_scene_h = 0;
Profiler g_profile;
Live &live(command_list *cmd) {
	{ const std::shared_lock lock(g_live_mutex); if (const auto l = g_live.find(cmd); l != g_live.end()) return l->second; }
	const std::lock_guard lock(g_live_mutex); return g_live[cmd];
}
void complain(const char *what, float a = 0, float b = 0) {
	static std::atomic<unsigned> said = 0;
	if (said++ % 600 == 0) log("Vulkan DLAA skipped: %s (%g, %g)", what, a, b);
}
// TAA (1TX) has no jitter of its own: every scene draw is moved through the viewport. TSSAA has 8 positions; the
// option adds small steps inside their cell. DLSS is told the sum. See jitter.h and the docs for the pattern.
std::atomic<uint64_t> g_scene_depth = 0;
float g_extra[2] = {};
std::atomic<unsigned> g_still = 0; // frames in a row without jitter from the game
bool g_extra_on = false; std::atomic<unsigned> g_extra_draws = 0; unsigned g_extra_seen = 0;
void next_extra() { // before anything of the frame is recorded
	g_extra_seen = g_extra_draws.exchange(0); g_extra[0] = g_extra[1] = 0;
	g_extra_on = (g_more_jitter || g_still > 1) && g_dlaa && g_dlss.evaluations && !g_dlss.failed && g_dlss.last_eval + 2 >= g_frame;
	if (!g_extra_on) return;
	jitter::shift(g_frame, g_still > 1, g_more_jitter, g_extra);
}
void shift_draw(command_list *cmd, Live &l) {
	const bool want = g_extra_on && l.scene && !l.fullscreen && l.view.width > 0;
	if (want) ++g_extra_draws;
	if (want == l.shifted || !g_dlss.CmdSetViewport || l.area_changed) return;
	const float x = want ? g_extra[0] : 0, y = want ? g_extra[1] : 0;
	const VkViewport v{ l.view.x + x, l.view.y + y, l.view.width, l.view.height, l.view.min_depth, l.view.max_depth };
	g_dlss.CmdSetViewport((VkCommandBuffer)cmd->get_native(), 0, 1, &v);
	l.shifted = want;
}
// At the resolve draw: which images and constants it uses.
void note_resolve(command_list *cmd, Live &l) {
	g_resolve_frame = g_frame.load();
	const Bound &bound = l.bound[0];
	if (!g_dlss.available || g_dlss.failed || !l.target.handle) return;
	Descriptor d[5];
	{
		Shard &sh = shard(bound.table); const std::lock_guard lock(sh.mutex);
		const auto t = sh.tables.find(bound.table);
		if (t == sh.tables.end()) return complain("descriptor set unknown");
		for (uint32_t i = 0; i < 5; ++i) { const auto f = t->second.find(i << 8); if (f == t->second.end()) return complain("binding missing", float(i)); d[i] = f->second; }
	}
	const auto *high = g_host.mapped(d[0].buffer), *low = g_host.mapped(d[1].buffer);
	if (!high || !low || bound.offset_count != 2) return complain("constants not readable");
	float h[12][4];
	memcpy(h, high + d[0].offset + bound.offsets[0], sizeof(h));
	Resolve &in = l.in; in = {};
	memcpy(in.low, low + d[1].offset + bound.offsets[1], sizeof(in.low));
	memcpy(in.prev, h[1], sizeof(in.prev));
	device *dev = cmd->get_device();
	const auto view = dev->get_resource_view_desc(l.target); const auto desc = dev->get_resource_desc(dev->get_resource_from_view(l.target));
	in.width = in.out_width = desc.texture.width; in.height = in.out_height = desc.texture.height;
	g_scene_depth = dev->get_resource_from_view({ d[2].view }).handle; g_scene_w = in.out_width; g_scene_h = in.out_height;
	if (!g_dlaa) return;
	if (view.format != format::r11g11b10_float) return complain("unexpected target format", float(unsigned(view.format)));
	in.dest_format = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
	if (in.low[3][0] < 0.999f || in.low[3][1] < 0.999f) {
		// Rendered below full size, in the top left of the images. The exact size is the scene's viewport.
		in.width = g_render_w; in.height = g_render_h;
		if (std::abs(in.low[3][0] * in.out_width - in.width) > 2 || std::abs(in.low[3][1] * in.out_height - in.height) > 2)
			return complain("render size does not match the fraction", in.low[3][0] * in.out_width, float(in.width));
	}
	// The low-pass filter weights are exp(-8/9 * distance^2) around this frame's jitter: 8 is top left,
	// top, top right, left; 9 is centre, right, bottom left, bottom. Pixels, y down.
	const float top = h[8][1], left = h[8][3], right = h[9][1], bottom = h[9][3];
	const bool plain = h[9][0] > 0.999f && !top && !left && !right && !bottom; // TAA (1TX): the centre pixel only, no jitter
	if (!plain && !(top > 0 && left > 0 && right > 0 && bottom > 0)) return complain("no jitter in the filter weights");
	// The scene is drawn y up and turned over in the vertex shader, but the game kept its OpenGL weights for the
	// rows, so the picture really moves the other way vertically.
	in.jitter[0] = plain ? 0 : std::log(right / left) * (9.0f / 32.0f); in.jitter[1] = plain ? 0 : -std::log(bottom / top) * (9.0f / 32.0f);
	if (std::abs(in.jitter[0]) > 1 || std::abs(in.jitter[1]) > 1) return complain("jitter out of range", in.jitter[0], in.jitter[1]);
	g_still = jitter::count_still(g_still, in.jitter);
	if (g_still == 2) log("the game has no jitter (TAA): the add-on supplies it");
	if (g_extra_draws) { in.jitter[0] += g_extra[0]; in.jitter[1] += g_extra[1]; }
	const auto native = [](uint64_t v) { return (VkImageView)v; };
	in.depth = native(d[2].view); in.velocity = native(d[3].view); in.color = native(d[4].view); in.dest = native(l.target.handle);
	l.pending = in.depth && in.velocity && in.color;
}
// --- Super Resolution -------------------------------------------------------------------------------
// True while the engine renders at a fraction and DLSS enlarged the last frames.
bool sr_active() { return g_dlaa && !g_dlss.failed && g_replace.ready && g_sr_frame && g_sr_frame + 3 >= g_frame; }
VkCommandBuffer native(command_list *cmd) { return (VkCommandBuffer)cmd->get_native(); }

bool descriptor(const Bound &b, uint32_t binding, Descriptor &out) {
	Shard &sh = shard(b.table); const std::lock_guard lock(sh.mutex);
	const auto t = sh.tables.find(b.table); if (t == sh.tables.end()) return false;
	const auto d = t->second.find(binding << 8); if (d == t->second.end()) return false;
	out = d->second; return true;
}
// Address and size of a constant block, its dynamic offset included.
const uint8_t *constants(const Bound &b, uint32_t binding, uint32_t &size, uint64_t *key = nullptr) {
	Descriptor d; if (!descriptor(b, binding, d) || !d.buffer) return nullptr;
	const uint8_t *data = g_host.mapped(d.buffer); if (!data) return nullptr;
	uint64_t offset = d.offset;
	if (d.type == descriptor_type::constant_buffer_with_dynamic_offset) { const int i = Replace::dynamic_index(g_dlss, b, binding); if (i < 0) return nullptr; offset += b.offsets[i]; }
	uint64_t whole = 0;
	{ const std::shared_lock lock(g_sets->mutex); if (const auto w = g_sets->buffer_sizes.find(d.buffer); w != g_sets->buffer_sizes.end()) whole = w->second; }
	if (offset >= whole) return nullptr;
	size = uint32_t(min(min(d.size, whole - offset), uint64_t(4096)));
	if (key) *key = d.buffer * 31 + offset;
	return data + offset;
}
// The changes of one draw.
struct Changes {
	Change list[6]; size_t count = 0; bool ok = true;
	const Bound &bound; unsigned frame;
	Changes(const Bound &b, unsigned f) : bound(b), frame(f) {}
	void image(uint32_t binding, VkImageView view) {
		Descriptor d; if (!view || !descriptor(bound, binding, d)) { ok = false; return; }
		list[count++] = { binding, view, d.sampler ? (VkSampler)d.sampler : g_dlss.sampler };
	}
	float *constants(uint32_t binding, uint32_t least) { // writable copy
		uint32_t size = 0, offset = 0; const uint8_t *from = vk::constants(bound, binding, size);
		uint8_t *to = from && size >= least ? g_replace.constants(frame, from, size, offset) : nullptr;
		if (!to) { ok = false; return nullptr; }
		list[count++] = { binding, VK_NULL_HANDLE, VK_NULL_HANDLE, offset, size };
		return reinterpret_cast<float *>(to);
	}
	bool apply(command_list *cmd, bool compute, Bound &b) {
		if (ok && count && g_replace.apply(g_dlss, native(cmd), frame, compute, b, list, count)) return true;
		static std::atomic<unsigned> said = 0; if (said++ % 600 == 0) log("Super Resolution: a pass could not be changed (%zu changes, ok %d)", count, ok);
		return false;
	}
};
void set_area(command_list *cmd, Live &l, float w, float h, uint32_t sw, uint32_t sh) {
	const VkViewport v{ 0, 0, w, h, 0, 1 }; const VkRect2D s{ {}, { sw, sh } };
	g_dlss.CmdSetViewport(native(cmd), 0, 1, &v); g_dlss.CmdSetScissor(native(cmd), 0, 1, &s); l.area_changed = true;
}
void game_area(command_list *cmd, Live &l) {
	const VkViewport v{ l.view.x, l.view.y, l.view.width, l.view.height, l.view.min_depth, l.view.max_depth };
	const VkRect2D s{ { l.scissor.left, l.scissor.top }, { uint32_t(l.scissor.right - l.scissor.left), uint32_t(l.scissor.bottom - l.scissor.top) } };
	if (l.view.width != 0) g_dlss.CmdSetViewport(native(cmd), 0, 1, &v);
	if (l.scissor.right > l.scissor.left) g_dlss.CmdSetScissor(native(cmd), 0, 1, &s);
	l.area_changed = l.shifted = false;
}
// After passes of ours between the game's: everything they bound goes back.
void restore(command_list *cmd, Live &l) {
	for (int c = 0; c < 2; ++c) {
		if (l.pipelines[c]) g_dlss.CmdBindPipeline(native(cmd), c ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipeline)l.pipelines[c]);
		Replace::give_back(g_dlss, native(cmd), c, l.bound[c]);
	}
	game_area(cmd, l);
}

// Images of the add-on that the passes around DLSS read. Full-size layout, filled from the top left.
struct Helpers {
	std::mutex mutex;
	Dlss::Image ao, ao_depth, stretched[3];
	VkFramebuffer frame{}; VkRenderPass pass{};
	unsigned stretched_frame[3] = {};
	bool ensure(Dlss::Image &i, uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage) {
		if (i.view && i.width == w && i.height == h) return true;
		if (i.image) { Dlss::Dead d; d.images.push_back(i); i = {}; g_dlss.bury(std::move(d)); }
		return g_dlss.create(i, w, h, format, usage);
	}
} g_helpers;
// Which: 0 speed, 1 tile velocity, 2 lens flares. They fill only the render fraction of their image, and the
// velocities are in units of the scaled picture.
void stretch(command_list *cmd, const Live &l, int which) {
	const uint64_t view = g_helper_views[which]; if (!view) return;
	device *dev = cmd->get_device(); const auto desc = dev->get_resource_desc(dev->get_resource_from_view({ view }));
	const std::lock_guard lock(g_helpers.mutex);
	Dlss::Image &to = g_helpers.stretched[which];
	if (!g_helpers.ensure(to, desc.texture.width, desc.texture.height, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT)) return;
	const float fx = l.fraction[0], fy = l.fraction[1];
	const float push[3][6] = { { fx, 1, 1, 1, fx, fy }, { 1 / fx, 1 / fy, 1, 1, fx, fy }, { 1, 1, 1, 1, fx, fy } };
	g_dlss.small_pass(native(cmd), g_dlss.stretch_pipeline, (VkImageView)view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, to, push[which], to.width, to.height);
	g_helpers.stretched_frame[which] = g_frame;
}
VkImageView stretched(int which) { return g_helpers.stretched_frame[which] == g_frame ? g_helpers.stretched[which].view : VK_NULL_HANDLE; }

// The engine draws ambient occlusion at half the render size, so small creases vanish at low scales. Its draw
// is repeated here at the render size, with ray depth of that size, for the one pass that reads it.
void run_ao(command_list *cmd, Live &l) {
	AoJob job = l.ao; l.ao.pending = false;
	const uint32_t w = g_scene_w, h = g_scene_h, rw = g_render_w, rh = g_render_h; const unsigned frame = g_frame;
	Descriptor depth; uint32_t size = 0; const auto *low = reinterpret_cast<const float *>(constants(job.bound, 1, size));
	if (!low || size < 16 || !descriptor(job.bound, 3, depth) || !l.pass) return;
	const std::lock_guard lock(g_helpers.mutex);
	auto &H = g_helpers;
	const VkImage before = H.ao.image;
	if (!H.ensure(H.ao, w, h, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || !H.ensure(H.ao_depth, w, h, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT)) return;
	if (H.pass != l.pass || before != H.ao.image) {
		if (H.frame) { Dlss::Dead d; d.frames.push_back(H.frame); g_dlss.bury(std::move(d)); }
		VkFramebufferCreateInfo info{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO }; info.renderPass = l.pass; info.attachmentCount = 1; info.pAttachments = &H.ao.view; info.width = w; info.height = h; info.layers = 1;
		H.frame = VK_NULL_HANDLE; H.pass = l.pass;
		if (!g_dlss.check(g_dlss.CreateFramebuffer(g_dlss.layer->device, &info, nullptr, &H.frame), "occlusion framebuffer")) return;
	}
	const auto buffer = native(cmd);
	const float push[6] = { low[2], low[3], float(rw) / w, 0, float(rw - 1), float(rh - 1) };
	g_dlss.small_pass(buffer, g_dlss.ao_depth_pipeline, (VkImageView)depth.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, H.ao_depth, push, rw, rh);
	g_dlss.barrier(buffer, H.ao.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
	Changes c(job.bound, frame);
	if (float *high = c.constants(0, 64)) { high[2] = high[14] = 1.0f / w; high[3] = high[15] = 1.0f / h; }
	c.image(6, H.ao_depth.view); c.image(7, H.ao_depth.view);
	if (c.apply(cmd, false, job.bound)) {
		VkRenderPassBeginInfo begin{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO }; begin.renderPass = l.pass; begin.framebuffer = H.frame; begin.renderArea.extent = { w, h };
		VkClearValue clear[2]{}; begin.clearValueCount = 2; begin.pClearValues = clear;
		g_dlss.CmdBeginRenderPass(buffer, &begin, VK_SUBPASS_CONTENTS_INLINE);
		g_dlss.CmdBindPipeline(buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, job.pipeline);
		set_area(cmd, l, float(w), float(h), min(w, rw + 2), min(h, rh + 2));
		g_dlss.CmdDrawIndexed(buffer, job.count, 1, job.first, job.vertex, 0);
		g_dlss.CmdEndRenderPass(buffer);
		g_dlss.barrier(buffer, H.ao.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		g_ao_frame = frame;
		static bool said = false; if (!said) { said = true; log("ambient occlusion at %ux%u", rw, rh); }
	}
	restore(cmd, l);
}
// Before the first command after a render pass: the work that has to be outside of one.
void flush(command_list *cmd, Live &l) {
	if (l.in_pass) return;
	if (l.ao.pending) { g_profile.mark(g_dlss, native(cmd), "ADD-ON occlusion"); run_ao(cmd, l); g_profile.mark(g_dlss, native(cmd), "after ADD-ON occlusion"); }
	if (!l.pending) return;
	l.pending = false;
	const bool scaled = l.in.width != l.in.out_width || l.in.height != l.in.out_height;
	g_dlss.supersample = g_supersample / 100.0f;
	g_profile.mark(g_dlss, native(cmd), "ADD-ON DLSS");
	if (g_dlss.run(native(cmd), l.in, g_frame, g_sharpness) && scaled) {
		if (g_sr_frame + 3 < g_frame) log("super resolution from frame %u, %ux%u", g_frame.load(), l.in.width, l.in.height);
		g_sr_frame = g_frame.load();
		l.scaled = g_replace.ready; l.resolved = cmd->get_device()->get_resource_from_view(l.target).handle; l.full.clear();
		l.fraction[0] = l.in.low[3][0]; l.fraction[1] = l.in.low[3][1];
	}
	g_profile.mark(g_dlss, native(cmd), "after DLSS");
	restore(cmd, l);
}
// The passes after the resolve draw at full size but read only the render fraction of the picture. They get the
// enlarged picture and a fraction of 1.
void patch_post(command_list *cmd, Live &l) {
	Bound &b = l.bound[0]; const unsigned frame = g_frame;
	const float w = float(g_scene_w), h = float(g_scene_h);
	bool scaled = l.scaled;
	Changes c(b, frame);
	const auto resource_at = [&](uint32_t binding) { Descriptor d; return descriptor(b, binding, d) && d.view ? cmd->get_device()->get_resource_from_view({ d.view }).handle : 0; };
	const auto helper = [&](uint32_t binding, int which) { Descriptor d; if (descriptor(b, binding, d)) g_helper_views[which] = d.view; if (const auto v = stretched(which)) c.image(binding, v); };
	if (l.fs == kFinalHash) { // to the back buffer with the UI; on a command list of its own
		uint32_t size = 0; const auto *low = reinterpret_cast<const float *>(constants(b, 1, size));
		if (!low || size < 16) return;
		scaled = low[0] < 0.999f && sr_active();
		// w: 1 is the picture as it is, above 1 is sharpened (2 whatever the game's slider says).
		const bool soften = !g_game_sharpening && low[3] > 1 && g_dlaa && g_dlss.evaluations && g_dlss.last_eval + 2 >= frame;
		if (!scaled && !soften) return;
		if (scaled) if (float *high = c.constants(0, 16)) { high[2] = 1 / w; high[3] = 1 / h; }
		if (float *v = c.constants(1, 16)) { if (scaled) v[0] = v[1] = 1; if (soften) v[3] = 1; }
	} else if (!l.scaled) return;
	else if (l.fs == kBlurHash) {
		if (float *v = c.constants(0, 48)) { v[8] = 1 - 0.5f / w; v[9] = 1 - 0.5f / h; }
		helper(3, 0); helper(1, 1);
		if (resource_at(2) == l.resolved) c.image(2, g_dlss.full.view);
		l.full.push_back(cmd->get_device()->get_resource_from_view(l.target).handle);
	} else if (l.fs == kDownsampleHash) { // only the first ones read a full-size picture
		const uint64_t from = resource_at(2);
		if (from != l.resolved && std::find(l.full.begin(), l.full.end(), from) == l.full.end()) return;
		if (float *v = c.constants(1, 16)) v[0] = v[1] = v[2] = v[3] = 1;
		if (from == l.resolved) c.image(2, g_dlss.full.view);
	} else if (l.fs == kGradeHash) {
		if (float *v = c.constants(3, 16)) v[0] = v[1] = v[2] = v[3] = 1;
		helper(7, 2);
		if (resource_at(5) == l.resolved) c.image(5, g_dlss.full.view);
	} else return;
	const bool applied = c.apply(cmd, false, b);
	if (static std::atomic<bool> said = false; applied && l.fs == kFinalHash && !g_game_sharpening && !said.exchange(true)) log("the game's sharpening is off in the final pass");
	if (applied && scaled && l.fs != kDownsampleHash) set_area(cmd, l, w, h, uint32_t(w), uint32_t(h));
}
// Virtual textures take their detail level from the size of a pixel. Scaling the texture width they derive it
// from gives the detail of the output size. A few blocks of constants serve hundreds of draws.
DetailConstant detail_of(uint32_t fs) {
	static std::shared_mutex mutex; static std::unordered_map<uint32_t, DetailConstant> known;
	{ const std::shared_lock lock(mutex); if (const auto k = known.find(fs); k != known.end()) return k->second; }
	DetailConstant c;
	{ const std::lock_guard lock(g_host.metadata->mutex); if (const auto m = g_host.metadata->modules.find(fs); m != g_host.metadata->modules.end()) c = find_detail_constant(m->second); }
	const std::lock_guard lock(mutex); known[fs] = c; return c;
}
void patch_detail(command_list *cmd, Live &l) {
	const DetailConstant where = detail_of(l.fs); if (where.binding < 0) return;
	Bound &b = l.bound[0]; const unsigned frame = g_frame;
	uint32_t size = 0; uint64_t key = 0; const uint8_t *from = constants(b, uint32_t(where.binding), size, &key);
	if (!from || where.offset + 4 > size) return;
	auto &slot = g_replace.slots[frame % Replace::kSlots];
	Change change{ uint32_t(where.binding) }; change.size = size; VkDescriptorSet set{};
	{
		const std::lock_guard lock(slot.mutex);
		key = key * 31 + where.offset;
		if (const auto k = slot.constants.find(key); k != slot.constants.end()) change.offset = k->second;
		else {
			uint8_t *to = g_replace.constants(frame, from, size, change.offset); if (!to) return;
			*reinterpret_cast<float *>(to + where.offset) *= float(g_render_w) / float(g_scene_w);
			slot.constants[key] = change.offset;
		}
		VkDescriptorSet &mine = slot.sets[b.table * 31 + uint64_t(where.binding) * 7 + size];
		if (!mine) mine = g_replace.copy(g_dlss, slot, b, &change, 1);
		set = mine;
	}
	if (set) g_replace.bind(g_dlss, native(cmd), false, b, set, &change, 1);
}
// True: the draw is not to happen.
bool before_draw(command_list *cmd, Live &l, uint32_t count, uint32_t first, int32_t vertex) {
	if (!g_dlss.available || g_dlss.failed) return false;
	if (l.bound[0].replaced) Replace::give_back(g_dlss, native(cmd), false, l.bound[0]);
	if (l.area_changed) game_area(cmd, l);
	if (l.scene && !l.fullscreen && l.view.width > 0 && l.view.x == 0) { g_render_w = uint32_t(l.view.width + 0.5f); g_render_h = uint32_t(std::abs(l.view.height) + 0.5f); }
	shift_draw(cmd, l);
	if (l.fs == kResolveHash) { note_resolve(cmd, l); return false; }
	if (!g_replace.ready) return false;
	if (l.fs == kFinalHash || l.scaled) { patch_post(cmd, l); return false; }
	if (!sr_active() || g_render_w >= g_scene_w) return false;
	if (l.fs == kAoHash && g_full_ao && count && l.targets == 1) {
		// The game's own small draw still happens: if ours fails, its reader must not get an old picture.
		l.ao = { true, (VkPipeline)l.pipelines[0], l.bound[0], count, first, vertex }; return false;
	}
	if (g_detail && l.scene && !l.fullscreen) patch_detail(cmd, l);
	return false;
}
void before_dispatch(command_list *cmd, Live &l) {
	flush(cmd, l);
	if (g_profile.active) { std::string label; add(label, "dispatch %08x", l.cs); g_profile.mark(g_dlss, native(cmd), label); }
	if (!g_replace.ready) return;
	if (l.bound[1].replaced) Replace::give_back(g_dlss, native(cmd), true, l.bound[1]);
	if (l.cs != kAoReaderHash || g_ao_frame != g_frame) return;
	Changes c(l.bound[1], g_frame); c.image(3, g_helpers.ao.view); c.apply(cmd, true, l.bound[1]);
}
// From the layer, right before the game's render pass begins (same thread as the event).
thread_local Live *t_beginning = nullptr;
void begin_pass(VkCommandBuffer, VkRenderPassBeginInfo &info, VkExtent2D size) {
	if (t_beginning) t_beginning->pass = info.renderPass;
	t_beginning = nullptr;
	if (sr_active() && size.width == g_scene_w && size.height == g_scene_h) info.renderArea = { {}, size };
}

// --- Events ----------------------------------------------------------------------------------------
void reset_command_list(command_list *cmd) {
	live(cmd) = {};
	if (!g_capturing) return;
	const std::lock_guard lock(g_mutex);
	auto &l = g_lists[cmd]; l = {}; l.whole = true;
}
void bind_pipeline(command_list *cmd, pipeline_stage, pipeline handle) {
	uint32_t hash[8] = {};
	{
		const std::lock_guard lock(g_host.metadata->mutex);
		if (const auto p = g_host.metadata->programs.find(handle.handle); p != g_host.metadata->programs.end()) memcpy(hash, p->second.hash, sizeof(hash));
	}
	{
		Live &l = live(cmd);
		if (hash[1]) { l.fs = hash[5]; l.fullscreen = hash[1] == kFullscreenVs; l.pipelines[0] = handle.handle; }
		else if (hash[6] || hash[7]) { l.cs = hash[6] ? hash[6] : hash[7]; l.pipelines[1] = handle.handle; }
	}
	if (!g_capturing) return;
	const std::lock_guard lock(g_mutex);
	List &l = g_lists[cmd];
	const bool compute = !hash[1];
	for (int i = 1; i < 8; ++i) if (compute ? i >= 6 : i < 6) l.hash[i] = hash[i];
}
void bind_viewports(command_list *cmd, uint32_t first, uint32_t count, const viewport *v) {
	if (!first && count) {
		// ReShade reports Vulkan viewports upside down (y at the bottom, negative height): turn it back.
		Live &l = live(cmd); l.view = v[0]; l.view.y += l.view.height; l.view.height = -l.view.height; l.shifted = l.area_changed = false;
	}
	if (!g_capturing || !count) return;
	const std::lock_guard lock(g_mutex); g_lists[cmd].view = v[0];
}
void bind_scissor_rects(command_list *cmd, uint32_t first, uint32_t count, const rect *r) {
	if (!first && count) live(cmd).scissor = r[0];
	if (!g_capturing || !count) return;
	const std::lock_guard lock(g_mutex); g_lists[cmd].scissor = r[0];
}
bool begin_render_pass(command_list *cmd, uint32_t count, const render_pass_render_target_desc *rts, const render_pass_depth_stencil_desc *ds, render_pass_flags) {
	Live &now = live(cmd); flush(cmd, now); now.in_pass = true; now.target = count ? rts[0].view : resource_view{};
	now.targets = count; now.scene = ds && ds->view.handle && cmd->get_device()->get_resource_from_view(ds->view).handle == g_scene_depth;
	if (now.scaled) {
		device *dev = cmd->get_device();
		if (count && dev->get_resource_desc(dev->get_resource_from_view(rts[0].view)).texture.width == g_scene_w) {
			if (count == 1 && stretched(1) == VK_NULL_HANDLE) { stretch(cmd, now, 0); stretch(cmd, now, 1); restore(cmd, now); }
			if (count == 2) { stretch(cmd, now, 2); restore(cmd, now); }
		}
	}
	if (g_profile.active) {
		std::string label = "pass";
		if (count) { const auto d = cmd->get_device()->get_resource_desc(cmd->get_device()->get_resource_from_view(rts[0].view)); add(label, " %ux%u format %u, %u targets", d.texture.width, d.texture.height, unsigned(d.texture.format), count); }
		if (ds && ds->view.handle) { const auto d = cmd->get_device()->get_resource_desc(cmd->get_device()->get_resource_from_view(ds->view)); add(label, " depth %ux%u%s", d.texture.width, d.texture.height, now.scene ? " (scene)" : ""); }
		g_profile.mark(g_dlss, native(cmd), label);
	}
	t_beginning = &now;
	if (!g_capturing) return false;
	std::string targets;
	for (uint32_t i = 0; i < count; ++i) { if (i) targets += ','; targets += image(cmd->get_device(), rts[i].view); add(targets, "/load%u", unsigned(rts[i].load_op)); }
	if (ds && ds->view.handle) { targets += " ds="; targets += image(cmd->get_device(), ds->view); }
	const std::lock_guard lock(g_mutex);
	List &l = g_lists[cmd]; l.targets = targets; l.text += "pass " + targets + '\n';
	return false;
}
bool end_render_pass(command_list *cmd) {
	live(cmd).in_pass = false;
	if (!g_capturing) return false;
	const std::lock_guard lock(g_mutex); g_lists[cmd].text += "endpass\n"; return false;
}
void bind_descriptor_tables(command_list *cmd, shader_stage stages, pipeline_layout layout, uint32_t first, uint32_t count, const descriptor_table *tables, uint32_t offsets, const uint32_t *values) {
	if (!first && count) {
		Bound &b = live(cmd).bound[(unsigned(stages) & unsigned(shader_stage::pixel)) == 0];
		b = {}; b.layout = (VkPipelineLayout)layout.handle; b.table = count == 1 && offsets <= 8 ? tables[0].handle : 0; b.offset_count = b.table ? offsets : 0;
		for (uint32_t i = 0; i < b.offset_count; ++i) b.offsets[i] = values[i];
	}
	if (!g_capturing) return;
	const std::lock_guard lock(g_mutex);
	List &l = g_lists[cmd];
	const bool compute = (unsigned(stages) & unsigned(shader_stage::pixel)) == 0;
	for (uint32_t i = 0; i < count && first + i < 8; ++i) { l.tables[compute][first + i] = tables[i].handle; l.offsets[compute][first + i].clear(); }
	if (offsets && first < 8) l.offsets[compute][first].assign(values, values + offsets);
}
bool update_descriptor_tables(device *dev, uint32_t count, const descriptor_table_update *updates) {
	for (uint32_t i = 0; i < count; ++i) {
		const auto &u = updates[i];
		Shard &sh = shard(u.table.handle); const std::lock_guard lock(sh.mutex);
		Table &table = sh.tables[u.table.handle];
		for (uint32_t k = 0; k < u.count; ++k) {
			Descriptor d{ u.type };
			d.frame = g_frame;
			switch (u.type) {
			case descriptor_type::sampler: break;
			case descriptor_type::sampler_with_resource_view: { const auto &s = static_cast<const sampler_with_resource_view *>(u.descriptors)[k]; d.view = s.view.handle; d.sampler = s.sampler.handle; break; }
			case descriptor_type::shader_resource_view: case descriptor_type::unordered_access_view: d.view = static_cast<const resource_view *>(u.descriptors)[k].handle; break;
			case descriptor_type::constant_buffer: case descriptor_type::constant_buffer_with_dynamic_offset:
			case descriptor_type::shader_storage_buffer: case descriptor_type::shader_storage_buffer_with_dynamic_offset: {
				const auto &b = static_cast<const buffer_range *>(u.descriptors)[k]; d.buffer = b.buffer.handle; d.offset = b.offset; d.size = b.size; break;
			}
			default: break;
			}
#ifndef D16_RELEASE
			know_view(dev, d.view); know_buffer(dev, d.buffer); // only captures print them
#endif
			table[u.binding << 8 | (u.array_offset + k)] = d;
		}
	}
	return false;
}
void barrier(command_list *cmd, uint32_t count, const resource *res, const resource_usage *before, const resource_usage *after) {
	flush(cmd, live(cmd));
	if (!g_capturing) return;
	device *dev = cmd->get_device(); std::string text;
	for (uint32_t i = 0; i < count; ++i) {
		if (!res[i].handle) continue;
		const auto desc = dev->get_resource_desc(res[i]);
		if (desc.type == resource_type::buffer) continue;
		add(text, "barrier %llx:%ux%u %x>%x\n", res[i].handle, desc.texture.width, desc.texture.height, unsigned(before[i]), unsigned(after[i]));
	}
	const std::lock_guard lock(g_mutex); g_lists[cmd].text += text;
}
bool draw(command_list *cmd, uint32_t n, uint32_t i, uint32_t f, uint32_t) { before_draw(cmd, live(cmd), 0, 0, 0); if (g_capturing) record(cmd, "draw", n, i, f, false); return false; }
bool draw_indexed(command_list *cmd, uint32_t n, uint32_t i, uint32_t f, int32_t v, uint32_t) { const bool skip = before_draw(cmd, live(cmd), n, f, v); if (g_capturing) record(cmd, "indexed", n, i, f, false); return skip; }
bool dispatch(command_list *cmd, uint32_t x, uint32_t y, uint32_t z) { before_dispatch(cmd, live(cmd)); if (g_capturing) record(cmd, "dispatch", x, y, z, true); return false; }
bool indirect(command_list *cmd, indirect_command type, resource, uint64_t offset, uint32_t n, uint32_t) {
	if (type != indirect_command::dispatch) before_draw(cmd, live(cmd), 0, 0, 0); else before_dispatch(cmd, live(cmd));
	if (g_capturing) record(cmd, "indirect", unsigned(type), uint32_t(offset), n, type == indirect_command::dispatch); return false;
}
// Shader constants are complete once the list is submitted; the text gets their place in the blob.
void execute_command_list(command_queue *queue, command_list *cmd) {
	if (!g_capturing) return;
	const std::lock_guard lock(g_mutex);
	const auto found = g_lists.find(cmd);
	if (found == g_lists.end()) return;
	List &l = found->second;
	std::map<std::pair<uint64_t, uint64_t>, size_t> seen;
	for (const auto &c : l.constants) {
		const auto *data = g_host.mapped(c.buffer);
		if (!data) { l.text.replace(c.text, 10, "gpu       "); continue; }
		auto [at, fresh] = seen.try_emplace({ c.buffer, c.offset }, g_blob.size());
		if (fresh) { const size_t size = size_t(min(c.size, uint64_t(4096))); g_blob.insert(g_blob.end(), data + c.offset, data + c.offset + size); }
		char number[16]; snprintf(number, sizeof(number), "%-10zu", at->second); l.text.replace(c.text, 10, number);
	}
	add(g_text, "== frame %u submit %u queue %llx list %p whole %d draws %u\n", g_frame.load(), g_submits++, queue->get_native(), static_cast<void *>(cmd), l.whole, l.draws);
	g_text += l.text; l = {};
}

void write_capture() {
	const std::wstring dir = std::wstring(g_host.dir) + L"\\doomdlss_capture\\";
	CreateDirectoryW(dir.c_str(), nullptr);
	const auto put = [](const std::wstring &path, const void *data, size_t size) { if (FILE *f = _wfopen(path.c_str(), L"wb")) { fwrite(data, 1, size, f); fclose(f); } };
	const auto base = dir + L"vk_frame_" + std::to_wstring(g_capture_frame);
	put(base + L".txt", g_text.data(), g_text.size()); put(base + L".bin", g_blob.data(), g_blob.size());
	const std::lock_guard lock(g_host.metadata->mutex);
	for (uint32_t hash : g_used) if (const auto m = g_host.metadata->modules.find(hash); m != g_host.metadata->modules.end()) {
		wchar_t name[32]; swprintf_s(name, L"%08x.spv", hash);
		if (GetFileAttributesW((dir + name).c_str()) == INVALID_FILE_ATTRIBUTES) put(dir + name, m->second.data(), m->second.size());
	}
}
bool g_f8_down = false;
constexpr unsigned kModels[] = { 0, 10, 11, 12, 13 };
constexpr char kModelNames[] = "Default (DLSS decides)\0J\0K\0L\0M\0";
#ifndef D16_RELEASE
// Average time between two presents, logged apart for every setting that changes it.
void time_frame() {
	static LARGE_INTEGER last{}, rate{}; static double sum = 0; static unsigned count = 0, setting = 0, windows = 0;
	if (!rate.QuadPart) QueryPerformanceFrequency(&rate);
	LARGE_INTEGER now; QueryPerformanceCounter(&now);
	const double ms = double(now.QuadPart - last.QuadPart) * 1000 / rate.QuadPart; last = now;
	const unsigned current = g_dlaa ? 1 + g_dlss.model * 100 + unsigned(g_quality) * 10000 + unsigned(g_supersample) * 1000000 : 0;
	if (current != setting) { setting = current; sum = 0; count = 0; windows = 0; return; }
	if (ms > 50) return; // loading, alt-tab
	sum += ms;
	if (++count == 100 && windows++ % 5 == 0) { std::string name; add(name, "DLSS %s, mode %d, scene %ux%u", g_dlaa ? "on" : "off", g_quality, g_render_w.load(), g_render_h.load()); g_profile.start(g_dlss, g_frame, name); }
	if (count == 500) {
		log("frame time %.2f ms (%.0f FPS): DLSS %s, mode %d, model %u, supersample %d, DLSS %.2f ms", sum / count, 1000 * count / sum, g_dlaa ? "on" : "off", g_quality, g_dlss.model, g_supersample, g_dlaa ? g_dlss.ms[1] : 0.0);
		sum = 0; count = 0;
	}
}
#endif
void save() {
	const auto put = [](const wchar_t *key, int value) { WritePrivateProfileStringW(L"DLSS", key, std::to_wstring(value).c_str(), g_ini.c_str()); };
	put(L"Dlaa", g_dlaa); put(L"SharpHundredths", int(g_sharpness * 100 + 0.5f)); put(L"Supersample", g_supersample); put(L"Hotkeys", g_hotkeys); put(L"MoreJitter", g_more_jitter); put(L"Model", int(g_dlss.model));
	put(L"Quality", g_quality); put(L"FullOcclusion", g_full_ao); put(L"SharpTextures", g_detail); put(L"GameSharpening", g_game_sharpening);
}
#ifndef D16_RELEASE
int g_shots = 0;
// The finished picture of the frames whose DLSS images F11 saves, after every pass of the game.
void save_screen(effect_runtime *runtime) {
	uint32_t w = 0, h = 0; runtime->get_screenshot_width_and_height(&w, &h);
	const auto desc = runtime->get_device()->get_resource_desc(runtime->get_current_back_buffer());
	const uint32_t bytes = format_row_pitch(desc.texture.format, 1);
	std::vector<uint8_t> pixels(size_t(w) * h * bytes);
	const bool ok = !pixels.empty() && runtime->capture_screenshot(pixels.data());
	log("screen picture: frame %u, %ux%u, format %u, %u bytes per pixel, ok %d", g_frame.load(), w, h, unsigned(desc.texture.format), bytes, ok);
	if (!ok) return;
	CreateDirectoryW((std::wstring(g_host.dir) + L"\\doomdlss_capture").c_str(), nullptr);
	const std::wstring name = std::wstring(g_host.dir) + L"\\doomdlss_capture\\img_" + std::to_wstring(g_frame) + L"_screen_" + std::to_wstring(w) + L"x" + std::to_wstring(h) + L".raw";
	if (FILE *f = _wfopen(name.c_str(), L"wb")) { fwrite(pixels.data(), 1, pixels.size(), f); fclose(f); }
}
#endif
void present(effect_runtime *runtime) {
#ifndef D16_RELEASE
	if (g_shots > 0) { --g_shots; save_screen(runtime); }
#endif
	g_dlss.start(g_host.layer(), g_host.dir);
	if (g_dlss.layer && *g_dlss.layer->begin_pass != &begin_pass) *g_dlss.layer->begin_pass = begin_pass; // an older core may have cleared it
#ifndef D16_RELEASE
	time_frame();
#endif
	++g_frame; g_dlss.now = g_frame; g_replace.start(g_dlss); g_replace.begin_frame(g_dlss, g_frame); next_extra(); g_profile.frame(g_dlss, g_frame);
	// Below full size only while DLSS is really resolving frames, so a wrong anti-aliasing mode does not leave a blurry picture.
	engine::apply_scale(g_dlaa && g_replace.ready && !g_dlss.failed && g_dlss.evaluations && g_frame - g_dlss.last_eval < 600 ? kQualityModes[g_quality].scale : 1.0f);
#ifndef D16_RELEASE
	if (g_dlss.layer) g_dlss.write_dumps(std::wstring(g_host.dir) + L"\\doomdlss_capture", g_frame);
#endif
	const bool focused = GetForegroundWindow() == static_cast<HWND>(runtime->get_hwnd());
	const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
	if (f8 && !g_f8_down && g_hotkeys && focused) { g_dlaa = !g_dlaa; save(); }
	g_f8_down = f8;
#ifndef D16_RELEASE
	const bool down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
	if (down && !g_key_down && g_hotkeys) g_request = true;
	g_key_down = down;
	if (g_frame == g_auto_capture) g_request = true;
	if (g_capturing) {
		if (--g_frames_left) return;
		g_capturing = false;
		const std::lock_guard lock(g_mutex);
		write_capture();
		log("Vulkan capture %u: %u submits, %zu shaders, %zu KB text, %zu KB constants", g_capture_frame, g_submits, g_used.size(), g_text.size() / 1024, g_blob.size() / 1024);
		g_status = "Captured frame " + std::to_string(g_capture_frame);
		g_text = {}; g_blob = {}; g_used.clear(); g_lists.clear();
	} else if (g_request) {
		g_request = false; g_submits = 0; g_frames_left = 4; g_capture_frame = g_frame; g_capturing = true; g_dlss.dump_left = 2; g_shots = 2;
	}
#endif
}
void overlay(effect_runtime *) {
	ImGui::TextUnformatted("Renderer: Vulkan");
	bool changed = ImGui::Checkbox("DLSS / DLAA (F8)", &g_dlaa);
	if (engine::g_rs_enable && engine::g_rs_x && engine::g_rs_y) {
		std::string modes; for (const auto &mode : kQualityModes) modes += std::string(mode.name) + '\0';
		changed |= ImGui::Combo("Mode", &g_quality, modes.c_str());
		if (g_quality) {
			changed |= ImGui::Checkbox("Sharp textures in Super Resolution", &g_detail);
			changed |= ImGui::Checkbox("Finer ambient occlusion in Super Resolution", &g_full_ao);
		}
	} else ImGui::TextUnformatted("Super Resolution: engine render scale not found.");
	if (changed) save();
	int model = 0;
	for (int i = 0; i < int(std::size(kModels)); ++i) if (kModels[i] == g_dlss.model) model = i;
	if (ImGui::Combo("DLSS model", &model, kModelNames)) { g_dlss.model = kModels[model]; save(); }
	int super = g_supersample >= 150 ? 2 : g_supersample > 100;
	if (ImGui::Combo("Supersampled edges", &super, "Off\0001.25x\0001.5x (smoothest, costs FPS)\0")) { g_supersample = 100 + 25 * super; save(); }
	if (g_supersample > 100 && g_dlss.super_width && g_dlss.super_width == g_dlss.out_width) ImGui::TextUnformatted("Not possible in this mode: DLSS enlarges three times at most.");
	if (ImGui::Checkbox("More jitter positions", &g_more_jitter)) save();
	if (g_extra_on) ImGui::Text("Extra shift %.3f, %.3f px on %u draws", g_extra[0], g_extra[1], g_extra_seen);
	if (ImGui::SliderFloat("Sharpness", &g_sharpness, 0, 1, "%.2f")) save();
	if (ImGui::Checkbox("Keep the game's own sharpening", &g_game_sharpening)) save();
	ImGui::Text("DLSS: %s, evaluations %llu, history resets %llu", g_dlss.failed ? "FAILED (see doomdlss.log)" : g_dlss.available ? "available" : "NOT available (see doomdlss.log and doomdlss-layer.log)",
		static_cast<unsigned long long>(g_dlss.evaluations), static_cast<unsigned long long>(g_dlss.resets));
	if (g_dlss.evaluations) ImGui::Text("GPU time: DLSS %.2f ms, add-on passes %.2f ms", g_dlss.ms[1], g_dlss.ms[0] + g_dlss.ms[2]);
	const unsigned seen = g_resolve_frame;
	ImGui::TextUnformatted(g_dlss.last_eval + 2 >= g_frame && g_dlss.evaluations ? g_dlss.width < g_dlss.out_width ? "Super Resolution is running" : "DLAA is running" : seen + 2 >= g_frame ? "TAA found; DLAA is not running" : "Not running: set Anti-Aliasing to TAA (1TX) or TSSAA (8TX) and load a level");
	ImGui::Text("Rendering %ux%u, DLSS %ux%u, screen %ux%u", g_dlss.width, g_dlss.height, g_dlss.super_width, g_dlss.super_height, g_dlss.out_width, g_dlss.out_height);
#ifndef D16_RELEASE
	if (ImGui::Button("Capture frame (F11)")) g_request = true;
	if (!g_status.empty()) { ImGui::SameLine(); ImGui::TextUnformatted(g_status.c_str()); }
#endif
	if (ImGui::Checkbox("Enable hotkeys", &g_hotkeys)) save();
	ImGui::TextUnformatted("Version " D16_VERSION);
}
bool start(const Host *host) {
	g_host = *host;
	g_logfile = _wfsopen((std::wstring(host->dir) + L"\\doomdlss.log").c_str(), g_log_mode, _SH_DENYNO);
	g_ini = std::wstring(host->dir) + L"\\doomdlss.ini";
	g_hotkeys = GetPrivateProfileIntW(L"DLSS", L"Hotkeys", 1, g_ini.c_str()) != 0;
#ifndef D16_RELEASE
	wchar_t number[16]{};
	if (GetEnvironmentVariableW(L"DOOMDLSS_CAPTURE_FRAME", number, 16)) g_auto_capture = _wtoi(number);
#endif
	g_dlaa = GetPrivateProfileIntW(L"DLSS", L"Dlaa", 1, g_ini.c_str()) != 0;
	g_more_jitter = GetPrivateProfileIntW(L"DLSS", L"MoreJitter", 0, g_ini.c_str()) != 0;
	g_sharpness = std::clamp(int(GetPrivateProfileIntW(L"DLSS", L"SharpHundredths", 0, g_ini.c_str())) / 100.0f, 0.0f, 1.0f);
	g_supersample = std::clamp(int(GetPrivateProfileIntW(L"DLSS", L"Supersample", 100, g_ini.c_str())), 100, 150);
	g_dlss.model = GetPrivateProfileIntW(L"DLSS", L"Model", 0, g_ini.c_str());
	if (std::find(std::begin(kModels), std::end(kModels), g_dlss.model) == std::end(kModels)) g_dlss.model = 0;
	{
		const std::lock_guard lock(host->metadata->mutex);
		if (!host->metadata->descriptors || host->metadata->descriptors_version != kDescriptorsVersion) {
			host->metadata->descriptors = new Descriptors; host->metadata->descriptors_version = kDescriptorsVersion;
		}
		g_sets = static_cast<Descriptors *>(host->metadata->descriptors);
	}
	const auto flag = [](const wchar_t *key, int fallback) { return int(GetPrivateProfileIntW(L"DLSS", key, fallback, g_ini.c_str())); };
	g_quality = std::clamp(flag(L"Quality", 0), 0, int(std::size(kQualityModes)) - 1); g_full_ao = flag(L"FullOcclusion", 1) != 0; g_detail = flag(L"SharpTextures", 1) != 0; g_game_sharpening = flag(L"GameSharpening", 0) != 0;
	if (const auto *layer = host->layer()) *layer->begin_pass = begin_pass;
	engine::say = log; engine::start_variables();
	imgui_function_table_instance() = host->imgui;
	log("--- Vulkan core started, version %s", D16_VERSION);
	return true;
}
void stop() {
	engine::apply_scale(1.0f); if (engine::g_variable_thread.joinable()) engine::g_variable_thread.join();
	// On a reload the next core has started already and its hook must stay.
	if (g_dlss.layer) { auto mine = &begin_pass; g_dlss.layer->begin_pass->compare_exchange_strong(mine, nullptr); }
#ifndef D16_RELEASE
	g_capturing = false;
#endif
	if (g_dlss.layer) g_profile.stop(g_dlss);
	g_dlss.stop();
#ifdef D16_STANDALONE
	// The game may make another device, and then this same core starts again: nothing of the old one may be left.
	g_replace = {}; std::destroy_at(&g_helpers); std::construct_at(&g_helpers); g_live.clear();
	for (auto &h : g_helper_views) h = 0;
	g_scene_depth = 0; g_resolve_frame = g_sr_frame = g_ao_frame = 0; g_render_w = g_render_h = g_scene_w = g_scene_h = 0; g_still = 0; g_extra_on = false;
	g_host.metadata->descriptors = nullptr; delete g_sets; g_sets = nullptr;
#endif
	if (g_logfile) fclose(g_logfile);
	g_logfile = nullptr;
#ifdef D16_RELEASE
	g_log_mode = L"a";
#endif
}
}
}
const d16::Core *d16::vulkan_core() {
	using namespace d16::vk;
	static const Core core = [] {
		Core c{};
		c.version = kVersion; c.size = sizeof(Core); c.start = start; c.stop = stop; c.present = present; c.overlay = overlay;
		c.bind_pipeline = bind_pipeline; c.bind_viewports = bind_viewports; c.bind_scissor_rects = bind_scissor_rects;
		c.draw = draw; c.draw_indexed = draw_indexed; c.dispatch = dispatch; c.draw_or_dispatch_indirect = indirect;
		c.reset_command_list = reset_command_list; c.execute_command_list = execute_command_list;
		c.begin_render_pass = begin_render_pass; c.end_render_pass = end_render_pass;
		c.bind_descriptor_tables = bind_descriptor_tables; c.update_descriptor_tables = update_descriptor_tables; c.barrier = barrier;
		c.destroy_resource = destroy_resource; c.destroy_resource_view = destroy_resource_view;
		return c;
	}();
	return &core;
}
