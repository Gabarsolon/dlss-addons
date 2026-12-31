#include <set>
// Hot-swappable core: DLAA, frame capture, overlay. Reloads while the game runs.
// WOB_RELEASE (build_release.bat) builds it into the loader and leaves out every development tool.
#define NOMINMAX
#define ImTextureID ImU64
#include "host.h"
#include "version.h"
#include <cstring>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <GL/gl.h>
#include <wrl/client.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <unordered_map>
#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>
#include <string>
#include <unordered_set>
#include <algorithm>
#include <cmath>

using namespace reshade::api;
using reshade::addon_event;

namespace {
const wob::Host *g_host = nullptr;
std::wstring g_ini;
FILE *g_logfile = nullptr;

bool g_hotkeys = true;
// Jitter (on while DLAA is on): fractional viewport offset on scene geometry draws.
bool g_dlaa = false, g_no_dof = false, g_hide = false;
uint32_t g_hide_vs = 0;
// Stepper for the debug hide tool: every vertex shader that drew into a scene target last frame.
std::mutex g_seen_mutex;
std::unordered_set<uint32_t> g_seen_now;
std::vector<uint32_t> g_seen_list;
int g_step = 0; bool g_step_follow = true; bool g_auto_step = false; unsigned g_auto_frame = 0;

char g_hide_text[16] = "c4fa6c6a";
float g_sharpness = 0.5f;
// Super Resolution: the engine's own resolution scale (rs_* variables, as in The Evil Within).
struct QualityMode { const char *name; float scale; };
constexpr QualityMode kQualityModes[] = { { "DLAA (100%)", 1.0f }, { "Quality (67%)", 0.667f }, { "Balanced (58%)", 0.58f },
	{ "Performance (50%)", 0.5f }, { "Ultra performance (33%)", 0.333f } };
constexpr int kQualityCount = sizeof(kQualityModes) / sizeof(kQualityModes[0]);
int g_quality = 0;
constexpr unsigned kModels[] = { 0, 5, 6, 10, 11, 12, 13 };
constexpr int kModelCount = sizeof(kModels) / sizeof(kModels[0]);
constexpr char kModelNames[] = "Default (DLSS decides)\0E (deprecated)\0F (deprecated)\0J\0K\0L\0M\0";
unsigned g_model = 0;
float g_jitter_strength = 1.0f; // pixels, peak to peak
bool g_opti_menu = false; // a D3D11 window OptiScaler can draw its menu into
bool g_opti_found = false; // OptiScaler.ini is in the game folder
constexpr bool g_seq_on_f11 = true; // development: F11 records a sequence; the overlay button captures one frame
int g_hands_distance = 0; // world units; motion is zero closer than this (first-person hands), 0 = off

void log(const char *fmt, ...)
{
	if (!g_logfile) return;
	va_list args; va_start(args, fmt);
	vfprintf(g_logfile, fmt, args); fputc('\n', g_logfile); fflush(g_logfile);
	va_end(args);
}
int read_int(const wchar_t *key, int fallback) { return GetPrivateProfileIntW(L"DLSS", key, fallback, g_ini.c_str()); }
void write_int(const wchar_t *key, int value) { WritePrivateProfileStringW(L"DLSS", key, std::to_wstring(value).c_str(), g_ini.c_str()); }
namespace objmotion { extern bool enabled; }
#ifdef WOB_VIDEO_SDK
namespace video { extern bool enabled; extern int quality; }
#endif
void save() { write_int(L"Dlaa", g_dlaa); write_int(L"NoDof", g_no_dof); write_int(L"ObjectMotion", objmotion::enabled); write_int(L"SharpHundredths", int(g_sharpness * 100.0f + 0.5f)); write_int(L"Quality", g_quality); write_int(L"Model", int(g_model)); write_int(L"JitterTenths", int(g_jitter_strength * 10.0f + 0.5f)); write_int(L"Hotkeys", g_hotkeys);
#ifndef WOB_RELEASE
	write_int(L"HandsDistance", g_hands_distance);
#endif
#ifdef WOB_VIDEO_SDK
	write_int(L"VideoVSR", video::enabled); write_int(L"VideoVSRQuality", video::quality);
#endif
	if (g_opti_found) write_int(L"OptiMenu", g_opti_menu);
}

#include "cvar.h"
#include "interop.h"
#include "dlss.h"
#ifdef WOB_VIDEO_SDK
#include "video.h"
#endif
#include "objmotion.h"
#include "flares.h"
#include "optimenu.h"
#ifndef WOB_RELEASE
#include "motionprobe.h"
#endif
dlss::Engine g_engine;
uint64_t g_dlaa_done = 0, g_grade_frame = 0; // frame in which the grade pass was reached: nothing after it is jittered

#ifndef WOB_RELEASE
// ---- HDR state log -------------------------------------------------------------------------
// Logs every change of a display's advanced colour (HDR) state with the window's state, to find
// what turns HDR off while the game has focus.
std::wstring g_hdr_last;
unsigned g_hdr_tick = 0;
void log_hdr(HWND hwnd)
{
	if (++g_hdr_tick % 20) return;
	UINT32 paths = 0, modes = 0;
	if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS) return;
	std::vector<DISPLAYCONFIG_PATH_INFO> p(paths); std::vector<DISPLAYCONFIG_MODE_INFO> m(modes);
	if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, p.data(), &modes, m.data(), nullptr) != ERROR_SUCCESS) return;
	wchar_t text[256]; std::wstring state;
	for (UINT32 i = 0; i < paths; ++i)
	{
		DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO info{};
		info.header = { DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(info), p[i].targetInfo.adapterId, p[i].targetInfo.id };
		if (DisplayConfigGetDeviceInfo(&info.header) != ERROR_SUCCESS) continue;
		swprintf(text, 256, L"[%u supported=%u enabled=%u enc=%d bpc=%u] ", i, info.advancedColorSupported, info.advancedColorEnabled, (int)info.colorEncoding, info.bitsPerColorChannel);
		state += text;
	}
	RECT r{}; GetWindowRect(hwnd, &r);
	swprintf(text, 256, L"fg=%d style=%08llx rect=%ld,%ld,%ld,%ld", GetForegroundWindow() == hwnd, (long long)GetWindowLongPtrW(hwnd, GWL_STYLE), r.left, r.top, r.right, r.bottom);
	const std::wstring now_hdr = state, full = state + text;
	if (now_hdr != g_hdr_last) { g_hdr_last = now_hdr; log("hdr %ls", full.c_str()); }
}

#endif

// ---- Pipeline classes and camera matrices -------------------------------------------------------
// scene_vs: the vertex shader reads in_Normal (world meshes). ssr: the SSR pass (fragment shader
// c038e9ce) receives the world-to-clip rows as _fa_[8..11] = words 32..47 of its uniform block.
// The hashes are The New Order's; The Old Blood is the same engine, so a pass with other text is
// recognised by the samplers it reads. by_name marks those: their constants are checked before use.
struct PipeClass { bool scene_vs = false, ssr = false, grade = false, final_copy = false, haze = false, ssr_composite = false, by_name = false; uint32_t vs = 0, fs = 0; int vt_index = -1, vt_component = 0, window_index = -1; };
std::mutex g_class_mutex;
std::unordered_map<uint64_t, PipeClass> g_classes;
// Whole-word search: samp_viewtarget must not match samp_viewtargetms.
bool uses(const std::string &source, const char *name)
{
	const size_t length = strlen(name);
	for (size_t at = 0; (at = source.find(name, at)) != std::string::npos; at += length)
	{
		const char next = at + length < source.size() ? source[at + length] : 0;
		if (!isalnum(static_cast<unsigned char>(next)) && next != '_') return true;
	}
	return false;
}
PipeClass classify(uint64_t pipe)
{
	{
		const std::lock_guard lock(g_class_mutex);
		auto it = g_classes.find(pipe);
		if (it != g_classes.end()) return it->second;
	}
	PipeClass c;
	{
		const std::lock_guard lock(g_host->metadata->mutex);
		auto it = g_host->metadata->programs.find(pipe);
		if (it == g_host->metadata->programs.end()) return c; // not known yet: do not cache
		// Any vertex shader that transforms by matrices (meshes, particles, light volumes). Full-screen
		// shaders just pass in_Position through.
		c.scene_vs = it->second.source[1].find("_va_[") != std::string::npos;
		c.ssr = it->second.hash[5] == 0xc038e9ce;
		c.grade = it->second.hash[5] == 0xa8439887;
		c.final_copy = it->second.hash[5] == 0x419dac37; // scales the render area up to the back buffer
		c.haze = it->second.hash[5] == 0x0088d2b1;
		c.ssr_composite = it->second.hash[5] == 0xbceef930;
		c.vs = it->second.hash[1]; c.fs = it->second.hash[5];
		const char *known = c.ssr ? "SSR trace" : c.grade ? "grade" : c.final_copy ? "final copy" : c.haze ? "haze flare" : c.ssr_composite ? "SSR composite" : nullptr;
		if (known) log("pass %s: fs %08x, same text as The New Order", known, c.fs);
		else if (c.fs && !c.scene_vs)
		{
			const std::string &text = it->second.source[5];
			const bool depth = uses(text, "samp_viewdepthmap");
			c.ssr = depth && uses(text, "samp_viewnormalmap") && uses(text, "samp_viewtarget");
			c.grade = depth && uses(text, "samp_viewcolormap") && uses(text, "samp_glaremap");
			c.haze = !c.grade && uses(text, "samp_hazeflaremap");
			c.ssr_composite = !c.ssr && uses(text, "samp_ssrmap");
			c.by_name = c.ssr || c.grade || c.haze || c.ssr_composite;
			if (c.by_name) log("pass %s: fs %08x vs %08x, recognised by its samplers", c.ssr ? "SSR trace" : c.grade ? "grade" : c.haze ? "haze flare" : "SSR composite", c.fs, c.vs);
		}
		// Virtual texture sampling takes its LOD from screen derivatives times widthInTexels.
		const std::string &fs_source = it->second.source[5];
		const size_t at = fs_source.find("widthInTexels = _fa_[");
		if (at != std::string::npos)
		{
			const char *p = fs_source.c_str() + at + 21;
			c.vt_index = atoi(p);
			const char *dot = strchr(p, '.');
			if (dot) c.vt_component = dot[1] == 'x' ? 0 : dot[1] == 'y' ? 1 : dot[1] == 'z' ? 2 : 3;
		}
	}
	{
		// Passes that rebuild a position from depth: "window.xy = screenPosToTexcoord( gl_FragCoord.xy, _fa_[2 ] )".
		const std::lock_guard meta(g_host->metadata->mutex);
		const std::string &text = g_host->metadata->programs[pipe].source[5];
		static const char *const forms[] = { "window.xy = screenPosToTexcoord( gl_FragCoord.xy, _fa_[", "windowPosition.xy = screenPosToTexcoord( gl_FragCoord.xy, _fa_[" };
		for (const char *form : forms)
		{
			const size_t found = text.find(form);
			if (found != std::string::npos) c.window_index = atoi(text.c_str() + found + strlen(form));
		}
	}
	const std::lock_guard lock(g_class_mutex);
	g_classes[pipe] = c;
	return c;
}
float g_vp_cur[16] = {}, g_vp_prev[16] = {}, g_inv_cur[16] = {};
// The shader gets one combined matrix and an identity "previous": world positions are thousands of
// units from the origin, and going through them in float made motion jump by tenths of a pixel.
float g_reproj[16] = {};
constexpr float kIdentity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
// Screen uv and window depth of this frame to last frame's clip space. The game's own inverse matrix
// is not the exact inverse of its world-to-clip matrix: both are rounded to float with translations
// of thousands of units, and their round trip was off by up to 0.13 px sideways (at 1280 px, 16000
// units from the origin), a different amount each frame, which blurred everything. So invert the
// world-to-clip matrix here, in double.
const float *reprojection()
{
	double a[4][8] = {};
	for (int r = 0; r < 4; ++r) { for (int c = 0; c < 4; ++c) a[r][c] = g_vp_cur[r * 4 + c]; a[r][4 + r] = 1.0; }
	for (int c = 0; c < 4; ++c)
	{
		int pivot = c;
		for (int r = c + 1; r < 4; ++r) if (std::abs(a[r][c]) > std::abs(a[pivot][c])) pivot = r;
		if (std::abs(a[pivot][c]) < 1e-12) return g_reproj; // not invertible: keep the last one
		if (pivot != c) for (int k = 0; k < 8; ++k) std::swap(a[c][k], a[pivot][k]);
		const double scale = 1.0 / a[c][c];
		for (int k = 0; k < 8; ++k) a[c][k] *= scale;
		for (int r = 0; r < 4; ++r) if (r != c) { const double f = a[r][c]; if (f != 0.0) for (int k = 0; k < 8; ++k) a[r][k] -= f * a[c][k]; }
	}
	for (int r = 0; r < 4; ++r)
	{
		double m[4] = {};
		for (int c = 0; c < 4; ++c) for (int k = 0; k < 4; ++k) m[c] += double(g_vp_prev[r * 4 + k]) * a[k][4 + c];
		// (uv, depth, 1) to normalized device coordinates is 2x - 1 on the first three.
		for (int c = 0; c < 3; ++c) g_reproj[r * 4 + c] = float(2.0 * m[c]);
		g_reproj[r * 4 + 3] = float(m[3] - m[0] - m[1] - m[2]);
	}
	return g_reproj;
}
bool g_vp_valid = false, g_vp_prev_valid = false;
unsigned g_vp_updates = 0;
float g_jx = 0.0f, g_jy = 0.0f;
// Render area (lower-left of the scene targets): the grade pass's viewport. Equal to the target size
// unless the engine's resolution scale is on.
uint32_t g_render_w = 0, g_render_h = 0;
// Set while the add-on draws through GL itself (DLSS inputs, replays): ReShade reports those draws too.
bool g_in_replay = false;
bool g_rs_written_flag = false; // the engine scale is ours and below 1
constexpr float kUnitScale[2] = { 1.0f, 1.0f }; // reprojection() takes plain screen uv
unsigned g_jitter_frame = 0;
unsigned g_phases = 0; // development: jitter pattern length, 0 = automatic

float halton(unsigned index, unsigned base)
{
	float f = 1.0f, r = 0.0f;
	for (; index; index /= base) { f /= base; r += f * (index % base); }
	return r;
}

// ---- Frame capture ----------------------------------------------------------------------
// F11 records the next frame. Used GLSL goes to wobdlaa_capture; it is game source: never commit.
std::mutex g_cap_mutex;
FILE *g_cap = nullptr;
std::atomic<bool> g_capturing = false;
bool g_key_down = false;
uint32_t g_frame = 0, g_draw = 0;
std::unordered_set<uint64_t> g_used;
thread_local uint64_t t_pipe = 0, t_rtv0 = 0, t_dsv = 0;
thread_local viewport t_vp = {};
thread_local uint32_t t_rt_w = 0, t_rt_h = 0, t_ds_w = 0, t_ds_h = 0;
uint32_t g_scene_w = 0, g_scene_h = 0; // size of the image DLSS works on, taken at the grade pass
thread_local bool t_jittered = false, t_in_viewport = false;
thread_local unsigned t_jitter_frame = 0;

bool g_gl_loaded = false;
uint32_t g_hide_fs = 0;
#ifndef WOB_RELEASE
bool g_watch_all = false; // capture: log sampler textures of every draw
std::wstring capture_dir() { return std::wstring(g_host->dir) + L"\\wobdlaa_capture"; }

// Capture only: which GL texture feeds each named sampler of a watched program. Reads the GL state
// of the render thread and restores the active texture unit.
void log_samplers(uint64_t pipe)
{
	if (!g_gl_loaded) { g_gl_loaded = interop::load_functions(log); if (!g_gl_loaded) return; }
	static const char *names[] = { "samp_viewcolormap", "samp_viewdepthmap", "samp_viewnormalmap", "samp_viewtarget", "samp_currentrendermap", "samp_transmap1",
		"samp_hazeflaremap", "samp_glaremap", "samp_transmap", "samp_adaptiveluminance", "samp_postdistortionmap" };
	const GLuint program = GLuint(pipe & 0xffffffff);
	GLint active = 0; glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	for (const char *name : names)
	{
		const GLint location = interop::glGetUniformLocation(program, name);
		if (location < 0) continue;
		GLint unit = -1; interop::glGetUniformiv(program, location, &unit);
		if (unit < 0 || unit > 31) continue;
		interop::glActiveTexture(interop::GL_TEXTURE0_ + unit);
		GLint texture = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
		GLint w = 0, h = 0, format = 0;
		if (texture) {
			interop::glGetTextureLevelParameteriv(texture, 0, GL_TEXTURE_WIDTH, &w);
			interop::glGetTextureLevelParameteriv(texture, 0, GL_TEXTURE_HEIGHT, &h);
			interop::glGetTextureLevelParameteriv(texture, 0, 0x1003 /* GL_TEXTURE_INTERNAL_FORMAT */, &format);
		}
		if (g_cap) fprintf(g_cap, "T %s unit=%d tex=%d %dx%d internal=0x%x\n", name, unit, texture, w, h, format);
	}
	interop::glActiveTexture(active);
}

// Capture only: writes a colour texture as it is before draw number g_dump_at (development aid).
unsigned g_dump_at = 0; GLuint g_dump_tex = 0;
uint32_t g_dump_fs = 0; int g_dump_rel = 0; unsigned g_dump_anchor = 0; // dump relative to the first draw of a fragment shader
void write_bmp(const wchar_t *name, const uint8_t *bgra, uint32_t w, uint32_t h)
{
	FILE *f = _wfopen(name, L"wb");
	if (!f) return;
	BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
	ih.biSize = sizeof ih; ih.biWidth = LONG(w); ih.biHeight = LONG(h); ih.biPlanes = 1; ih.biBitCount = 32; ih.biCompression = BI_RGB;
	fh.bfType = 0x4d42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = DWORD(fh.bfOffBits + size_t(w) * h * 4);
	fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f); fwrite(bgra, 1, size_t(w) * h * 4, f); fclose(f);
}
void dump_texture(GLuint texture, unsigned at)
{
	if (!g_gl_loaded && !(g_gl_loaded = interop::load_functions(log))) return;
	GLint w = 0, h = 0;
	interop::glGetTextureLevelParameteriv(texture, 0, GL_TEXTURE_WIDTH, &w);
	interop::glGetTextureLevelParameteriv(texture, 0, GL_TEXTURE_HEIGHT, &h);
	if (w <= 0 || h <= 0) { log("dump: texture %u has no level 0", texture); return; }
	std::vector<uint8_t> pixels(size_t(w) * h * 4);
	GLint pack_alignment = 0, pack_buffer = 0;
	glGetIntegerv(0x0D05, &pack_alignment); glGetIntegerv(0x88ED, &pack_buffer);
	glPixelStorei(0x0D05, 1); if (pack_buffer) interop::glBindBuffer(0x88EB, 0);
	while (glGetError() != GL_NO_ERROR) {}
	interop::glGetTextureImage(texture, 0, 0x80E1 /* GL_BGRA */, GL_UNSIGNED_BYTE, GLsizei(pixels.size()), pixels.data());
	const GLenum error = glGetError();
	if (pack_buffer) interop::glBindBuffer(0x88EB, GLuint(pack_buffer));
	glPixelStorei(0x0D05, pack_alignment);
	wchar_t name[MAX_PATH]; swprintf(name, MAX_PATH, L"%s\\tex_%u_before_%u.bmp", capture_dir().c_str(), texture, at);
	if (error == GL_NO_ERROR) write_bmp(name, pixels.data(), uint32_t(w), uint32_t(h));
	log("dump texture %u before draw %u: %dx%d error 0x%x", texture, at, w, h, error);
}

void record(command_list *cmd, const char *kind, uint32_t a, uint32_t b)
{
	if (!g_capturing) return;
	if (g_dump_fs && !g_dump_anchor && classify(t_pipe).fs == g_dump_fs) { g_dump_anchor = g_draw; if (g_dump_rel == 0) dump_texture(g_dump_tex, g_draw); }
	if (g_dump_fs && g_dump_anchor && g_dump_rel > 0 && g_draw == g_dump_anchor + unsigned(g_dump_rel)) dump_texture(g_dump_tex, g_draw);
	if (!g_dump_fs && g_dump_at && g_draw == g_dump_at && g_dump_tex) dump_texture(g_dump_tex, g_dump_at);
	device *dev = cmd->get_device();
	uint32_t w = 0, h = 0, f = 0, df = 0;
	if (t_rtv0) { auto d = dev->get_resource_desc(dev->get_resource_from_view({t_rtv0})); w = d.texture.width; h = d.texture.height; f = (uint32_t)d.texture.format; }
	if (t_dsv) df = (uint32_t)dev->get_resource_desc(dev->get_resource_from_view({t_dsv})).texture.format;
	const PipeClass pass = classify(t_pipe);
	uint32_t vs = 0, fs = 0, cs = 0; bool known = false;
	{
		const std::lock_guard lock(g_host->metadata->mutex);
		auto it = g_host->metadata->programs.find(t_pipe);
		if (it != g_host->metadata->programs.end()) { known = true; vs = it->second.hash[1]; fs = it->second.hash[5]; cs = it->second.hash[7]; }
	}
	const std::lock_guard lock(g_cap_mutex);
	if (!g_cap) return;
	if (known) g_used.insert(t_pipe);
	const bool watched = pass.ssr || pass.grade || pass.final_copy || pass.haze || pass.ssr_composite || fs == 0xa8439887 || fs == 0xc038e9ce || fs == 0x6d720456 || fs == 0x419dac37 || fs == 0xa48bf858 || fs == 0x0088d2b1 || fs == 0x578d439b || g_watch_all;
	fprintf(g_cap, "%u %s %u %u p=%llx%s vs=%08x fs=%08x cs=%08x rt=%ux%u fmt=%u ds=%u vp=%.0fx%.0f dr=%.3f-%.3f j=%d rtv=%llx\n",
		g_draw++, kind, a, b, (unsigned long long)t_pipe, known ? "" : "?", vs, fs, cs, w, h, f, df, t_vp.width, t_vp.height, t_vp.min_depth, t_vp.max_depth, t_jittered ? 1 : 0, (unsigned long long)t_rtv0);
	if (watched) log_samplers(t_pipe);
}
void end_capture()
{
	const std::lock_guard lock(g_cap_mutex);
	g_capturing = false;
	if (g_cap) { fclose(g_cap); g_cap = nullptr; }
	const std::lock_guard meta(g_host->metadata->mutex);
	for (uint64_t handle : g_used)
	{
		auto it = g_host->metadata->programs.find(handle);
		if (it == g_host->metadata->programs.end()) continue;
		for (int t = 1; t < 8; ++t)
			if (!it->second.source[t].empty())
			{
				wchar_t name[MAX_PATH];
				swprintf(name, MAX_PATH, L"%s\\%d_%08x.glsl", capture_dir().c_str(), t, it->second.hash[t]);
				if (FILE *f = _wfopen(name, L"wb")) { fwrite(it->second.source[t].data(), 1, it->second.source[t].size(), f); fclose(f); }
			}
	}
	g_used.clear();
	log("capture written, %u draws", g_draw);
}
void begin_capture()
{
	CreateDirectoryW(capture_dir().c_str(), nullptr);
	g_dump_anchor = 0;
	wchar_t name[MAX_PATH];
	swprintf(name, MAX_PATH, L"%s\\frame_%u.txt", capture_dir().c_str(), g_frame);
	const std::lock_guard lock(g_cap_mutex);
	g_draw = 0; g_cap = _wfopen(name, L"w");
	g_capturing = g_cap != nullptr;
}
#else
void record(command_list *, const char *, uint32_t, uint32_t) {}
#endif
bool g_capture_request = false, g_interop_request = false, g_f8_down = false;

// Vertex array state binds as an input-assembler pipeline (handle tag 0x8074); only shader programs count.
void bind_pipeline(command_list *, pipeline_stage stages, pipeline handle)
{
	constexpr uint32_t shader_stages = (uint32_t)pipeline_stage::vertex_shader | (uint32_t)pipeline_stage::pixel_shader | (uint32_t)pipeline_stage::compute_shader;
	if ((uint32_t)stages & shader_stages) t_pipe = handle.handle;
}
void bind_viewports(command_list *, uint32_t first, uint32_t count, const viewport *vp)
{
	if (t_in_viewport) return; // our own jittered viewport
	if (count && first == 0) { t_vp = vp[0]; t_jittered = false; } // the game set the real state
}
void bind_targets(command_list *cmd, uint32_t count, const resource_view *rtvs, resource_view dsv)
{
	t_rtv0 = count ? rtvs[0].handle : 0; t_dsv = dsv.handle; t_rt_w = t_rt_h = t_ds_w = t_ds_h = 0;
	device *dev = cmd->get_device();
	if (t_rtv0)
	{
		const auto d = dev->get_resource_desc(dev->get_resource_from_view({t_rtv0}));
		t_rt_w = d.texture.width; t_rt_h = d.texture.height;
	}
	if (t_dsv)
	{
		const auto d = dev->get_resource_desc(dev->get_resource_from_view({t_dsv}));
		t_ds_w = d.texture.width; t_ds_h = d.texture.height;
	}
}

// The GL texture bound to a named sampler of the current program, read from the render thread's GL state.
GLuint bound_texture(uint64_t pipe, const char *name)
{
	if (!g_gl_loaded) { g_gl_loaded = interop::load_functions(log); if (!g_gl_loaded) return 0; }
	const GLuint program = GLuint(pipe & 0xffffffff);
	const GLint location = interop::glGetUniformLocation(program, name);
	if (location < 0) return 0;
	GLint unit = -1; interop::glGetUniformiv(program, location, &unit);
	if (unit < 0 || unit > 31) return 0;
	GLint active = 0; glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	interop::glActiveTexture(interop::GL_TEXTURE0_ + unit);
	GLint texture = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
	interop::glActiveTexture(active);
	return GLuint(texture);
}

// Catches a crash inside the DLAA code: logs where, and turns DLAA off so the game keeps running.
int log_fault(EXCEPTION_POINTERS *info)
{
	HMODULE module = nullptr; wchar_t name[MAX_PATH] = L"?";
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		static_cast<LPCWSTR>(info->ExceptionRecord->ExceptionAddress), &module);
	if (module) GetModuleFileNameW(module, name, MAX_PATH);
	log("FAULT code=%08lx address=%p offset=0x%llx module=%ls", info->ExceptionRecord->ExceptionCode, info->ExceptionRecord->ExceptionAddress,
		(unsigned long long)(reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress) - reinterpret_cast<uintptr_t>(module)), name);
	if (info->ExceptionRecord->NumberParameters >= 2 && info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
		log("FAULT access violation: %s address %p", info->ExceptionRecord->ExceptionInformation[0] ? "write" : "read", (void *)info->ExceptionRecord->ExceptionInformation[1]);
	return EXCEPTION_EXECUTE_HANDLER;
}
bool guarded_init()
{
	__try { return g_engine.init(g_host->dir, log); }
	__except (log_fault(GetExceptionInformation())) { g_dlaa = false; return false; }
}
bool guarded_run(GLuint color, GLuint depth, const float jitter[2])
{
	__try { return g_engine.run(color, depth, t_rt_w, t_rt_h, t_rt_w, t_rt_h, kUnitScale, reprojection(), kIdentity, jitter, g_frame, false, g_sharpness, color); }
	__except (log_fault(GetExceptionInformation())) { g_dlaa = false; g_engine.failed = true; return false; }
}

// Runs once per frame, just before the game's grade pass reads the scene colour.
void maybe_dlaa()
{
	if (g_dlaa && classify(t_pipe).grade) { g_grade_frame = g_frame; g_scene_w = t_rt_w; g_scene_h = t_rt_h; g_render_w = uint32_t(t_vp.width + 0.5f); g_render_h = uint32_t(t_vp.height + 0.5f); }
	if (!g_dlaa || g_dlaa_done == g_frame || !g_vp_valid || !g_vp_prev_valid || !classify(t_pipe).grade) return;
	g_dlaa_done = g_frame;
	if (g_quality != 0) return; // Super Resolution runs at the final copy (sr_final_copy)
	if (!g_gl_loaded) g_gl_loaded = interop::load_functions(log); // the GL entry points belong to this core copy
	if (!g_gl_loaded) { g_dlaa = false; return; }
	if (!g_engine.ready && !g_engine.failed) guarded_init();
	if (!g_engine.ready) return;
	const GLuint color = bound_texture(t_pipe, "samp_viewcolormap"), depth = bound_texture(t_pipe, "samp_viewdepthmap");
	if (!color || !depth || !t_rt_w || !t_rt_h) return;
	const float jitter[2] = { g_jx, g_jy };
	g_in_replay = true; guarded_run(color, depth, jitter); g_in_replay = false;
}

// Super Resolution. The engine renders the scene into the lower-left render area of its targets and
// runs its post chain there. At the grade pass (a8439887) DLSS upscales the clean, ungraded render
// area to the output size; the add-on then draws the grade once more at full size into its own
// texture, with the grade's render-area inputs (depth, glare, distortion) stretched to full layout
// and the two uniforms the engine scales put back (_fa_[1] window scale, _fa_[10].x blur size). The
// game's own grade still runs at render size, so the chain after it (exposure, haze) is unchanged.
// The haze flare (0088d2b1) is added to the full-size image the same way, and the final copy
// (419dac37) shows the full-size image instead of scaling up the render area.
struct OwnTex { GLuint tex = 0; GLint w = 0, h = 0, format = 0; };
OwnTex g_full_color, g_full_graded;           // DLSS output (with mips: the grade blurs with them); graded
std::unordered_map<GLuint, OwnTex> g_stretched; // full-layout copies of render-area textures, by source
GLuint g_fbo_a = 0, g_fbo_b = 0;
uint64_t g_sr_frame = 0, g_sr_graded_frame = 0;
int g_sr_debug = 0; // 1: show the DLSS output without the grade

GLuint g_tri_vbo = 0, g_tri_vao[16] = {};

#ifndef WOB_RELEASE
bool g_dump_grade = true; // once per core load, and again for each recorded sequence
// Every 2D sampler and _fa_ constant of a program, to the log, and its source to the capture folder.
void dump_pass(uint64_t pipe)
{
	std::string source; uint32_t hash = 0;
	{
		const std::lock_guard lock(g_host->metadata->mutex);
		auto it = g_host->metadata->programs.find(pipe);
		if (it == g_host->metadata->programs.end()) return;
		source.assign(reinterpret_cast<const char *>(it->second.source[5].data()), it->second.source[5].size()); hash = it->second.hash[5];
	}
	CreateDirectoryW(capture_dir().c_str(), nullptr);
	wchar_t file[MAX_PATH]; swprintf(file, MAX_PATH, L"%s\\5_%08x.glsl", capture_dir().c_str(), hash);
	if (FILE *f = _wfopen(file, L"wb")) { fwrite(source.data(), 1, source.size(), f); fclose(f); }
	GLint box[4] = {}; glGetIntegerv(0x0C10 /* GL_SCISSOR_BOX */, box);
	log("pass %08x: render %ux%u of %ux%u, scissor %s %d,%d %dx%d", hash, g_render_w, g_render_h, g_scene_w, g_scene_h, glIsEnabled(interop::GL_SCISSOR_TEST_) ? "on" : "off", box[0], box[1], box[2], box[3]);
	for (size_t at = 0; (at = source.find("samp_", at)) != std::string::npos;)
	{
		size_t end = at; while (end < source.size() && (isalnum((unsigned char)source[end]) || source[end] == '_')) ++end;
		const std::string name = source.substr(at, end - at);
		const bool first = source.find(name) == at; at = end;
		if (!first) continue;
		const GLuint tex = bound_texture(pipe, name.c_str());
		if (!tex) { log("  %s: none", name.c_str()); continue; }
		GLint w = 0, h = 0, format = 0;
		interop::glGetTextureLevelParameteriv(tex, 0, GL_TEXTURE_WIDTH, &w); interop::glGetTextureLevelParameteriv(tex, 0, GL_TEXTURE_HEIGHT, &h);
		interop::glGetTextureLevelParameteriv(tex, 0, 0x1003, &format);
		log("  %s: tex %u %dx%d format 0x%x", name.c_str(), tex, w, h, format);
	}
	const GLuint program = GLuint(pipe & 0xffffffff);
	for (int i = 0; i < 25; ++i)
	{
		char name[16]; snprintf(name, sizeof name, "_fa_[%d]", i);
		const GLint location = interop::glGetUniformLocation(program, name);
		if (location < 0) continue;
		GLfloat v[4] = {}; interop::glGetUniformfv(program, location, v);
		log("  %s = %g %g %g %g", name, v[0], v[1], v[2], v[3]);
	}
}
#endif

bool sr_active() { return g_dlaa && g_quality != 0 && g_rs_written_flag; }
bool own_texture(OwnTex &t, GLint w, GLint h, GLint format, bool mips)
{
	if (t.tex && t.w == w && t.h == h && t.format == format) return true;
	if (t.tex) glDeleteTextures(1, &t.tex);
	GLint levels = 1;
	if (mips) for (GLint m = (std::max)(w, h); m > 1; m >>= 1) ++levels;
	interop::glCreateTextures(GL_TEXTURE_2D, 1, &t.tex);
	interop::glTextureStorage2D(t.tex, levels, GLenum(format), w, h);
	t.w = w; t.h = h; t.format = format;
	return t.tex != 0;
}
bool is_depth_format(GLint f) { return f == 0x88F0 || f == 0x81A5 || f == 0x81A6 || f == 0x81A7 || f == 0x8CAC || f == 0x8CAD || f == 0x1902; }
// Full-layout copy of a texture whose lower-left (fraction of its size) holds the render area.
GLuint stretched(GLuint source)
{
	if (!source) return 0;
	GLint w = 0, h = 0, format = 0;
	interop::glGetTextureLevelParameteriv(source, 0, GL_TEXTURE_WIDTH, &w);
	interop::glGetTextureLevelParameteriv(source, 0, GL_TEXTURE_HEIGHT, &h);
	interop::glGetTextureLevelParameteriv(source, 0, 0x1003 /* GL_TEXTURE_INTERNAL_FORMAT */, &format);
	if (w <= 0 || h <= 0 || !g_scene_w || !g_scene_h) return 0;
	OwnTex &t = g_stretched[source];
	if (!own_texture(t, w, h, format, false)) return 0;
	const GLint sw = (std::max)(1, GLint(std::lround(double(w) * g_render_w / g_scene_w)));
	const GLint sh = (std::max)(1, GLint(std::lround(double(h) * g_render_h / g_scene_h)));
	const bool depth = is_depth_format(format);
	const GLenum attachment = depth ? (format == 0x88F0 || format == 0x8CAD ? 0x821A /* DEPTH_STENCIL */ : 0x8D00 /* DEPTH */) : interop::GL_COLOR_ATTACHMENT0_;
	interop::glNamedFramebufferTexture(g_fbo_a, attachment, source, 0);
	interop::glNamedFramebufferTexture(g_fbo_b, attachment, t.tex, 0);
	// Blits obey the scissor test, and the game reaches the grade with the scissor on the render area:
	// the depth outside it stayed 0 (touching the camera) and depth of field blurred all of it.
	const GLboolean scissor = glIsEnabled(interop::GL_SCISSOR_TEST_);
	glDisable(interop::GL_SCISSOR_TEST_);
	interop::glBlitNamedFramebuffer(g_fbo_a, g_fbo_b, 0, 0, sw, sh, 0, 0, w, h, depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT, depth ? GL_NEAREST : GL_LINEAR);
	if (scissor) glEnable(interop::GL_SCISSOR_TEST_);
	interop::glNamedFramebufferTexture(g_fbo_a, attachment, 0, 0);
	interop::glNamedFramebufferTexture(g_fbo_b, attachment, 0, 0);
	return t.tex;
}

// Swaps textures and uniforms of the bound program for one replayed draw and puts them back.
struct Replay {
	GLuint program;
	struct Unit { GLint unit; GLint old; };
	std::vector<Unit> units;
	struct Uniform { GLint location; GLfloat old[4]; };
	std::vector<Uniform> uniforms;
	explicit Replay(GLuint p) : program(p) {}
	void texture(const char *sampler, GLuint tex)
	{
		const GLint location = interop::glGetUniformLocation(program, sampler);
		if (location < 0 || !tex) return;
		GLint unit = -1; interop::glGetUniformiv(program, location, &unit);
		if (unit < 0 || unit > 31) return;
		interop::glActiveTexture(interop::GL_TEXTURE0_ + unit);
		GLint old = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &old);
		glBindTexture(GL_TEXTURE_2D, tex);
		units.push_back({ unit, old });
	}
	// Reads _fa_[index], lets edit change it, uploads it.
	template <typename F> void uniform(int index, F edit)
	{
		char name[16]; snprintf(name, sizeof name, "_fa_[%d]", index);
		const GLint location = interop::glGetUniformLocation(program, name);
		if (location < 0) return;
		Uniform u{ location, {} };
		interop::glGetUniformfv(program, location, u.old);
		GLfloat v[4] = { u.old[0], u.old[1], u.old[2], u.old[3] };
		edit(v);
		interop::glUniform4fv(location, 1, v);
		uniforms.push_back(u);
	}
	~Replay()
	{
		for (auto it = units.rbegin(); it != units.rend(); ++it) { interop::glActiveTexture(interop::GL_TEXTURE0_ + it->unit); glBindTexture(GL_TEXTURE_2D, GLuint(it->old)); }
		for (const auto &u : uniforms) interop::glUniform4fv(u.location, 1, u.old);
	}
};

// Draws the bound draw call again into g_full_graded at full size.
template <typename F> void replay_full(command_list *cmd, uint32_t count, uint32_t first, int32_t vertex_offset, bool indexed, F setup)
{
	GLint draw_fbo = 0, active = 0; GLfloat viewport[4];
	glGetIntegerv(interop::GL_DRAW_FRAMEBUFFER_BINDING_, &draw_fbo);
	glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	interop::glGetFloati_v(interop::GL_VIEWPORT_, 0, viewport);
	const GLboolean scissor = glIsEnabled(interop::GL_SCISSOR_TEST_);
	{
		Replay r(GLuint(t_pipe & 0xffffffff));
		setup(r);
		interop::glNamedFramebufferTexture(g_fbo_b, interop::GL_COLOR_ATTACHMENT0_, g_full_graded.tex, 0);
		interop::glBindFramebuffer(interop::GL_DRAW_FRAMEBUFFER_, g_fbo_b);
		glDisable(interop::GL_SCISSOR_TEST_);
		interop::glViewportIndexedf(0, 0, 0, float(g_full_graded.w), float(g_full_graded.h));
		g_in_replay = true;
		// The game draws its full-screen quads from client-side indices, which cannot be replayed: draw one
		// full-screen triangle of our own through the game's program (its vertex shader only reads in_Position).
		(void)cmd; (void)count; (void)first; (void)vertex_offset; (void)indexed;
		const GLint position = interop::glGetAttribLocation(r.program, "in_Position");
		if (position >= 0)
		{
			GLuint &vao = g_tri_vao[position & 15];
			if (!vao)
			{
				if (!g_tri_vbo)
				{
					static const float vertices[] = { -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1 };
					interop::glCreateBuffers(1, &g_tri_vbo);
					interop::glNamedBufferData(g_tri_vbo, sizeof vertices, vertices, 0x88E4 /* GL_STATIC_DRAW */);
				}
				interop::glCreateVertexArrays(1, &vao);
				interop::glVertexArrayVertexBuffer(vao, 0, g_tri_vbo, 0, 16);
				interop::glEnableVertexArrayAttrib(vao, GLuint(position));
				interop::glVertexArrayAttribFormat(vao, GLuint(position), 4, GL_FLOAT, 0, 0);
				interop::glVertexArrayAttribBinding(vao, GLuint(position), 0);
			}
			GLint old_vao = 0; glGetIntegerv(interop::GL_VERTEX_ARRAY_BINDING_, &old_vao);
			interop::glBindVertexArray(vao);
			glDrawArrays(GL_TRIANGLES, 0, 3);
			interop::glBindVertexArray(GLuint(old_vao));
		}
		g_in_replay = false;
	}
	interop::glNamedFramebufferTexture(g_fbo_b, interop::GL_COLOR_ATTACHMENT0_, 0, 0);
	interop::glBindFramebuffer(interop::GL_DRAW_FRAMEBUFFER_, GLuint(draw_fbo));
	interop::glViewportIndexedf(0, viewport[0], viewport[1], viewport[2], viewport[3]);
	if (scissor) glEnable(interop::GL_SCISSOR_TEST_);
	interop::glActiveTexture(GLenum(active));
}

bool sr_run_guarded(GLuint color, GLuint depth, UINT ow, UINT oh, const float jitter[2])
{
	__try { return g_engine.run(color, depth, g_render_w, g_render_h, ow, oh, kUnitScale, reprojection(), kIdentity, jitter, g_frame, false, g_sharpness, g_full_color.tex); }
	__except (log_fault(GetExceptionInformation())) { g_dlaa = false; g_engine.failed = true; return false; }
}

// Called before each draw. Returns true when the game's draw must be skipped.
bool sr_draw(command_list *cmd, uint32_t count, uint32_t first, int32_t vertex_offset, bool indexed)
{
	if (g_in_replay || !sr_active()) return false;
	const PipeClass c = classify(t_pipe);
	if (c.grade && g_sr_frame != g_frame)
	{
		g_sr_frame = g_frame;
		if (!g_vp_valid || !g_vp_prev_valid || !t_rt_w || !t_rt_h) return false;
		const UINT W = t_rt_w, H = t_rt_h;
		if (g_render_w >= W || g_render_h >= H) return false; // engine not scaling (yet)
		if (!g_gl_loaded && !(g_gl_loaded = interop::load_functions(log))) return false;
		if (!g_engine.ready && !g_engine.failed) guarded_init();
		if (!g_engine.ready) return false;
		if (!g_fbo_a) { interop::glCreateFramebuffers(1, &g_fbo_a); interop::glCreateFramebuffers(1, &g_fbo_b); }
		const GLuint color = bound_texture(t_pipe, "samp_viewcolormap"), depth = bound_texture(t_pipe, "samp_viewdepthmap");
		if (!color || !depth) return false;
#ifndef WOB_RELEASE
		if (g_dump_grade) { g_dump_grade = false; dump_pass(t_pipe); }
#endif
		if (!own_texture(g_full_color, GLint(W), GLint(H), 0x8058 /* GL_RGBA8 */, true) || !own_texture(g_full_graded, GLint(W), GLint(H), 0x8058, false)) return false;
		const float jitter[2] = { g_jx, g_jy };
		g_in_replay = true;
		const bool ran = sr_run_guarded(color, depth, W, H, jitter);
		g_in_replay = false;
		if (!ran) return false;
		interop::glGenerateTextureMipmap(g_full_color.tex);
		const GLuint depth_full = stretched(depth), glare_full = stretched(bound_texture(t_pipe, "samp_glaremap")),
			distortion_full = stretched(bound_texture(t_pipe, "samp_postdistortionmap"));
		const float sx = float(g_render_w) / W, sy = float(g_render_h) / H;
		replay_full(cmd, count, first, vertex_offset, indexed, [&](Replay &r) {
			r.texture("samp_viewcolormap", g_full_color.tex);
			r.texture("samp_viewdepthmap", depth_full);
			r.texture("samp_glaremap", glare_full);
			r.texture("samp_postdistortionmap", distortion_full);
			r.uniform(1, [&](GLfloat *v) { v[2] *= sx; v[3] *= sy; });  // window scale: 1 / render size -> 1 / output size
			r.uniform(10, [&](GLfloat *v) { v[0] /= sx; });              // blur size in output pixels
		});
		g_sr_graded_frame = g_frame;
		return false;
	}
	if (g_sr_graded_frame != g_frame) return false;
	// Only the pass that adds the flare to the image: its small blur steps use the same sampler, and one of
	// them (5b82374c, 320x180, no blending) replaced the whole picture with black.
	if (c.haze && GLint(t_rt_w) == g_full_graded.w && GLint(t_rt_h) == g_full_graded.h)
	{
		const GLuint haze_full = stretched(bound_texture(t_pipe, "samp_hazeflaremap"));
		const float sx = float(g_render_w) / g_full_graded.w, sy = float(g_render_h) / g_full_graded.h;
		replay_full(cmd, count, first, vertex_offset, indexed, [&](Replay &r) {
			r.texture("samp_hazeflaremap", haze_full);
			r.uniform(2, [&](GLfloat *v) { v[2] += 1.0f - sx; v[3] += 1.0f - sy; }); // mirror clamp: render fraction -> whole
		});
		return false;
	}
	if (c.final_copy)
	{
		// Show the full-size image: blit it to the bound back buffer instead of the game's scaled copy.
		GLint draw_fbo = 0; glGetIntegerv(interop::GL_DRAW_FRAMEBUFFER_BINDING_, &draw_fbo);
		const GLboolean scissor = glIsEnabled(interop::GL_SCISSOR_TEST_);
		glDisable(interop::GL_SCISSOR_TEST_);
		interop::glNamedFramebufferTexture(g_fbo_a, interop::GL_COLOR_ATTACHMENT0_, g_sr_debug == 1 ? g_full_color.tex : g_full_graded.tex, 0);
		interop::glBlitNamedFramebuffer(g_fbo_a, GLuint(draw_fbo), 0, 0, g_full_graded.w, g_full_graded.h, 0, 0, g_full_graded.w, g_full_graded.h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		interop::glNamedFramebufferTexture(g_fbo_a, interop::GL_COLOR_ATTACHMENT0_, 0, 0);
		if (scissor) glEnable(interop::GL_SCISSOR_TEST_);
		return true;
	}
	return false;
}

// The SSR pass (c038e9ce) discards where nothing reflects, so its target keeps older contents: the
// skin pass's hands from the frame before. The composite (bceef930) stretches the whole target over
// the render area, so with the engine's resolution scale those leftovers showed as a small copy of
// the hands in the lower-left. Clear the target first while the engine renders smaller.
uint64_t g_ssr_clear_frame = 0;
// The trace also reads its inputs as if the scene filled them: depth, normals and colour at the
// texture coordinates of the full-size target, while the scene only fills the render area. The
// composite then shrinks the result into the render area, so a small copy of whatever reflects
// showed in the lower-left. So for these two draws: the trace gets full-layout copies of its inputs
// and draws into the render area only, and the composite gets a full-layout copy of the result.
// The trace must run at the render resolution: it takes the surface direction from the depth of
// neighbouring pixels, and enlarged depth has equal neighbours, which rejected every reflection.
struct Swap { GLint unit; GLuint ours, old; };
std::vector<Swap> g_ssr_swaps;
uint64_t g_ssr_traced = 0; bool g_ssr_viewport = false; GLfloat g_ssr_old_viewport[4] = {};
void ssr_restore()
{
	if (g_ssr_viewport)
	{
		g_ssr_viewport = false;
		GLfloat now[4] = {}; glGetFloatv(GL_VIEWPORT, now);
		if (now[2] == float(g_render_w) && now[3] == float(g_render_h) && !g_ssr_swaps.empty() && t_vp.width == g_ssr_old_viewport[2]) // the game set none since
			interop::glViewportIndexedf(0, g_ssr_old_viewport[0], g_ssr_old_viewport[1], g_ssr_old_viewport[2], g_ssr_old_viewport[3]);
	}
	if (g_ssr_swaps.empty()) return;
	GLint active = 0; glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	for (const Swap &w : g_ssr_swaps)
	{
		interop::glActiveTexture(interop::GL_TEXTURE0_ + w.unit);
		GLint bound = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
		if (GLuint(bound) == w.ours) glBindTexture(GL_TEXTURE_2D, w.old); // unless the game bound something since
	}
	interop::glActiveTexture(active);
	g_ssr_swaps.clear();
}
void ssr_swap(std::initializer_list<const char *> names)
{
	if (!g_fbo_a) { interop::glCreateFramebuffers(1, &g_fbo_a); interop::glCreateFramebuffers(1, &g_fbo_b); }
	const GLuint program = GLuint(t_pipe & 0xffffffff);
	GLint active = 0; glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	for (const char *name : names)
	{
		const GLuint old = bound_texture(t_pipe, name), ours = stretched(old);
		GLint unit = -1; interop::glGetUniformiv(program, interop::glGetUniformLocation(program, name), &unit);
		if (!old || !ours || unit < 0) continue;
		interop::glActiveTexture(interop::GL_TEXTURE0_ + unit); glBindTexture(GL_TEXTURE_2D, ours);
		g_ssr_swaps.push_back({ unit, ours, old });
	}
	interop::glActiveTexture(active);
}
#ifdef WOB_VIDEO_SDK
video::Enhancer g_video;
bool video_run_guarded(const GLuint planes[3], UINT w, UINT h)
{
	__try { return g_video.run(g_engine, planes, w, h); }
	__except (log_fault(GetExceptionInformation())) { g_video.failed = true; video::status = "failed (see the log)"; return false; }
}
// Before the draw of a pre-rendered video: hand it planes enlarged by RTX Video Super Resolution. They
// are taken off again before the next draw, like the swaps above.
void video_enhance()
{
	if (!video::enabled || g_video.failed || classify(t_pipe).fs != 0x74af5057 || !t_vp.width || !t_vp.height) return;
	if (!g_gl_loaded && !(g_gl_loaded = interop::load_functions(log))) return;
	if (!g_engine.ready && !g_engine.failed) guarded_init();
	if (!g_engine.ready) { video::status = "unavailable: DLSS did not start"; return; }
	GLuint planes[3]; GLint unit[3];
	for (int i = 0; i < 3; ++i)
	{
		const GLuint program = GLuint(t_pipe & 0xffffffff);
		if (!(planes[i] = bound_texture(t_pipe, video::kPlanes[i]))) return;
		interop::glGetUniformiv(program, interop::glGetUniformLocation(program, video::kPlanes[i]), &unit[i]);
	}
	GLint w = 0, h = 0; interop::glGetTextureLevelParameteriv(planes[0], 0, GL_TEXTURE_WIDTH, &w); interop::glGetTextureLevelParameteriv(planes[0], 0, GL_TEXTURE_HEIGHT, &h);
	if (w != GLint(video::kWidth) || h != GLint(video::kPlaneHeight))
	{
		static bool told = false; if (!told) { told = true; log("video VSR: planes are %dx%d, left alone", w, h); }
		video::status = "this video's size is not supported"; return;
	}
	const UINT oh = UINT((std::min)(t_vp.height, t_vp.width * 9.0f / 16.0f) + 0.5f), ow = UINT(oh * 16.0f / 9.0f + 0.5f);
	g_in_replay = true;
	const bool ran = video_run_guarded(planes, ow, oh);
	g_in_replay = false;
	if (!ran) return;
	GLint active = 0; glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	for (int i = 0; i < 3; ++i)
	{
		interop::glActiveTexture(interop::GL_TEXTURE0_ + unit[i]); glBindTexture(GL_TEXTURE_2D, g_video.planes[i]);
		g_ssr_swaps.push_back({ unit[i], g_video.planes[i], planes[i] });
	}
	interop::glActiveTexture(active);
}
#else
void video_enhance() {}
#endif
bool ssr_scaled() { return sr_active() && g_gl_loaded && g_render_w && g_render_h && g_render_w < g_scene_w && g_render_h < g_scene_h; }
void ssr_trace_inputs()
{
	if (!ssr_scaled()) return;
	ssr_swap({ "samp_viewdepthmap", "samp_viewnormalmap", "samp_viewtarget" });
	if (g_ssr_swaps.size() != 3) return;
	glGetFloatv(GL_VIEWPORT, g_ssr_old_viewport);
	const viewport game = t_vp;
	t_in_viewport = true; interop::glViewportIndexedf(0, 0.0f, 0.0f, float(g_render_w), float(g_render_h)); t_in_viewport = false;
	t_vp = game; g_ssr_viewport = true; g_ssr_traced = g_frame;
}
void ssr_composite_input() { if (g_ssr_traced == g_frame && classify(t_pipe).ssr_composite && ssr_scaled()) ssr_swap({ "samp_ssrmap" }); }
void clear_ssr_target()
{
	if (!g_dlaa || g_quality == 0 || !g_rs_written_flag || g_ssr_clear_frame == g_frame || !classify(t_pipe).ssr || !t_rtv0) return;
	if (!g_gl_loaded && !(g_gl_loaded = interop::load_functions(log))) return;
	g_ssr_clear_frame = g_frame;
	const GLboolean scissor = glIsEnabled(interop::GL_SCISSOR_TEST_);
	GLboolean mask[4]; glGetBooleanv(GL_COLOR_WRITEMASK, mask);
	glDisable(interop::GL_SCISSOR_TEST_); glColorMask(1, 1, 1, 1);
	const GLfloat zero[4] = {};
	interop::glClearBufferfv(GL_COLOR, 0, zero);
	if (scissor) glEnable(interop::GL_SCISSOR_TEST_);
	glColorMask(mask[0], mask[1], mask[2], mask[3]);
	ssr_trace_inputs();
}

// Texture detail while rendering smaller: virtual texture shaders compute their LOD from screen
// derivatives times widthInTexels, so scaling that uniform by the render fraction biases the LOD by
// log2(fraction), for sampling and for the page requests alike. Patched per draw before the grade,
// put back before the next draw (by program, as another may be bound by then) and at present.
bool g_vt_enabled = true; uint32_t g_vt_patched = 0;
struct VtPatch { GLuint program = 0; GLint location = -1; GLfloat old[4] = {}; } g_vt_patch, g_sss_patch, g_window_patch;
std::unordered_map<uint64_t, GLint> g_vt_locations, g_sss_locations;
// Skin subsurface scattering (533bac8f) blurs with a step of _fa_[3].xy in texture coordinates of the
// full-size target. In the smaller render area that covers proportionally more of the face, which
// flattened face shading at low scales: scale the step by the render fraction.
constexpr uint32_t kSkinSssShaderHash = 0x533bac8f;
bool g_sss_enabled = true, g_lixel_enabled = true;
void restore_patch(VtPatch &p)
{
	if (p.location < 0) return;
	interop::glProgramUniform4fv(p.program, p.location, 1, p.old);
	p.location = -1;
}
void vt_restore() { restore_patch(g_vt_patch); restore_patch(g_sss_patch); restore_patch(g_window_patch); }
// The game set the patched uniform itself since: its value stands, nothing to put back. ReShade
// reports glUniform* with first = location * 4.
void drop_patch(VtPatch &p, uint32_t first, uint32_t count)
{
	if (p.location >= 0 && p.program == GLuint(t_pipe & 0xffffffff) && uint32_t(p.location) * 4 + 4 > first && uint32_t(p.location) * 4 < first + count) p.location = -1;
}
// Scales components of _fa_[index] of the bound program until the next draw.
void patch_uniform(VtPatch &p, std::unordered_map<uint64_t, GLint> &locations, int index, const bool components[4], float factor)
{
	const GLuint program = GLuint(t_pipe & 0xffffffff);
	auto found = locations.find(t_pipe);
	if (found == locations.end())
	{
		char name[16]; snprintf(name, sizeof name, "_fa_[%d]", index);
		found = locations.emplace(t_pipe, interop::glGetUniformLocation(program, name)).first;
	}
	if (found->second < 0) return;
	GLfloat v[4];
	interop::glGetUniformfv(program, found->second, v);
	p.program = program; p.location = found->second;
	memcpy(p.old, v, sizeof v);
	for (int i = 0; i < 4; ++i) if (components[i]) v[i] *= factor;
	interop::glProgramUniform4fv(program, found->second, 1, v);
}
// Only while DLSS is actually resolving the frames: it reached the grade pass in the previous frame
// and has not failed.
bool jitter_live() { return g_dlaa && !g_engine.failed && g_dlaa_done + 1 >= g_frame; }
// Character shadows and fog rebuild each pixel's position from the depth and its screen position. The
// depth is jittered, the screen position is not, so the shadow landed up to half a render pixel off,
// another way each frame: at a third of the resolution, patches of shadow flashed on characters. Pixel
// p shows what an unjittered frame has at p minus the jitter, so shift the offset (_fa_[n].xy).
bool g_window_enabled = true;
std::unordered_map<uint64_t, GLint> g_window_locations;
void window_patch()
{
	if (!g_window_enabled || !jitter_live() || g_grade_frame == g_frame || !t_rtv0 || t_rt_w != g_scene_w || t_rt_h != g_scene_h) return;
	const int index = classify(t_pipe).window_index;
	if (index < 0) return;
	if (!g_gl_loaded && !(g_gl_loaded = interop::load_functions(log))) return;
	const GLuint program = GLuint(t_pipe & 0xffffffff);
	auto found = g_window_locations.find(t_pipe);
	if (found == g_window_locations.end())
	{
		char name[16]; snprintf(name, sizeof name, "_fa_[%d]", index);
		found = g_window_locations.emplace(t_pipe, interop::glGetUniformLocation(program, name)).first;
		log("jitter correction: fs %08x, _fa_[%d]", classify(t_pipe).fs, index);
	}
	if (found->second < 0) return;
	GLfloat v[4];
	interop::glGetUniformfv(program, found->second, v);
	g_window_patch.program = program; g_window_patch.location = found->second;
	memcpy(g_window_patch.old, v, sizeof v);
	v[0] -= g_jx * v[2]; v[1] -= g_jy * v[3];
	interop::glProgramUniform4fv(program, found->second, 1, v);
}
void vt_patch()
{
	vt_restore();
	window_patch();
	if (!g_vt_enabled || !sr_active() || g_grade_frame == g_frame || !g_scene_w || !g_render_w) return;
	const PipeClass c = classify(t_pipe);
	if (c.vt_index < 0 && c.fs != kSkinSssShaderHash) return;
	if (!g_gl_loaded && !(g_gl_loaded = interop::load_functions(log))) return;
	const float fraction = float(g_render_w) / float(g_scene_w);
	if (c.vt_index >= 0)
	{
		++g_vt_patched;
		bool components[4] = {}; components[c.vt_component] = true;
		patch_uniform(g_vt_patch, g_vt_locations, c.vt_index, components, fraction);
	}
	if (c.fs == kSkinSssShaderHash && g_sss_enabled)
	{
		const bool components[4] = { true, true, false, false };
		patch_uniform(g_sss_patch, g_sss_locations, 3, components, fraction);
	}
}

void note_scene_draw()
{
	if (!g_hide || !t_dsv || !t_rtv0 || t_rt_w < 1280) return;
	const uint32_t vs = classify(t_pipe).vs;
	if (!vs) return;
	const std::lock_guard lock(g_seen_mutex);
	g_seen_now.insert(vs);
}

// Sub-pixel jitter without touching any matrix: shift the viewport of world-mesh draws that go to a
// full-size scene target with depth. glViewportIndexedf takes a fractional origin.
void apply_jitter(command_list *cmd)
{
	// Only while DLSS is actually resolving the frames: it reached the grade pass in the previous frame
	// and has not failed. Menus and loading screens have no grade pass (or no camera), and jitter there
	// with nothing to resolve it flickers. A DLSS start failure (no NVIDIA runtime) must not leave
	// jitter on either.
	const bool jit = jitter_live();
	if (!jit && !t_jittered) return;
	// No depth requirement: the skin SSS mask is drawn into a full-size target without depth, and an
	// unjittered mask under jittered skin made hands flicker. Shadow maps have no colour target.
	// Depth-only draws into the full-size scene depth count too: the first-person hands and weapon
	// have a depth pre-pass, and an unjittered one under jittered colour made their edges flicker.
	// Shadow maps are depth-only at other sizes and stay out.
	const uint32_t tw = t_rtv0 ? t_rt_w : t_ds_w, th = t_rtv0 ? t_rt_h : t_ds_h;
	const bool scene_depth = !t_rtv0 && t_dsv && g_scene_w && tw == g_scene_w && th == g_scene_h;
	// The scene fills the lower-left render area: the whole target, or the engine's scaled part of it.
	const float aw = g_scene_w && g_render_w ? float(g_render_w) * tw / g_scene_w : float(tw);
	const float ah = g_scene_h && g_render_h ? float(g_render_h) * th / g_scene_h : float(th);
	const bool want = jit && g_grade_frame != g_frame && (t_rtv0 || scene_depth) && tw && t_vp.x == 0.0f && t_vp.y == 0.0f &&
		std::abs(t_vp.width - aw) < 1.5f && std::abs(t_vp.height - ah) < 1.5f && classify(t_pipe).scene_vs;
	if (!want && !t_jittered) return;
	if (want && t_jittered && t_jitter_frame == g_jitter_frame) return;
	viewport v = t_vp;
	// The offset is in scene pixels: a quarter-size target moves by a quarter as many of its own.
	if (want) { v.x += g_jx * (g_scene_w ? float(tw) / g_scene_w : 1.0f); v.y += g_jy * (g_scene_h ? float(th) / g_scene_h : 1.0f); }
	t_in_viewport = true; cmd->bind_viewports(0, 1, &v); t_in_viewport = false;
	t_jittered = want; t_jitter_frame = g_jitter_frame;
}
void seq_scene_matrices();
void world_camera();
uint32_t g_index_size = 2;
GLenum g_draw_mode = 4; // GL_TRIANGLES or GL_TRIANGLE_STRIP; 0 = something else
std::string vertex_source(uint64_t pipe)
{
	const std::lock_guard lock(g_host->metadata->mutex);
	auto it = g_host->metadata->programs.find(pipe);
	if (it == g_host->metadata->programs.end()) return {};
	return it->second.source[1].c_str(); // up to the terminating zero, which the stored text includes
}
std::unordered_map<GLuint, uint64_t> g_object_pipes; // GL program to ReShade handle
// The jitter rule already picks exactly the scene's mesh draws.
void note_object(uint32_t count, uint32_t instances, uint32_t first, int32_t base)
{
	if (objmotion::explain && t_dsv && g_grade_frame != g_frame && t_ds_w == g_scene_w && t_ds_h == g_scene_h && (!t_jittered || instances > 1 || count < 3 || !g_draw_mode))
		objmotion::skipped(!t_jittered ? "not jittered" : instances > 1 ? "instanced" : "not triangles", classify(t_pipe).vs, count, first, instances, log);
	if (!objmotion::enabled || !t_jittered || !t_dsv || instances > 1 || count < 3 || !g_draw_mode || !g_gl_loaded || g_grade_frame == g_frame) return;
	const uint64_t pipe = t_pipe; const GLuint program = GLuint(pipe & 0xffffffff);
	g_object_pipes[program] = pipe;
	objmotion::note(g_frame, program, classify(pipe).vs, [pipe] { return vertex_source(pipe); }, count, first, base, g_index_size, g_draw_mode, log);
}
void draw_objects(GLuint depth, GLuint motion, UINT w, UINT h, const float jitter[2])
{
	objmotion::replay(g_frame, depth, motion, w, h, jitter, g_vp_cur, g_vp_prev, [](GLuint program) { return vertex_source(g_object_pipes[program]); }, log);
}
void bind_index_buffer(command_list *, resource, uint64_t, uint32_t size) { if (size) g_index_size = size; }
// ReShade reports a change of the draw mode before the draw. Our own draws are reported too.
void bind_pipeline_states(command_list *, uint32_t count, const dynamic_state *states, const uint32_t *values)
{
	for (uint32_t i = 0; i < count; ++i)
		if (states[i] == dynamic_state::primitive_topology)
			g_draw_mode = values[i] == uint32_t(primitive_topology::triangle_list) ? 4 : values[i] == uint32_t(primitive_topology::triangle_strip) ? 5 : 0;
}

#ifndef WOB_RELEASE
#define PROBE_DRAW probe_draw
int g_probe_left = 0; unsigned g_probe_draw = 0;
void probe_start()
{
	if (!g_gl_loaded) g_gl_loaded = interop::load_functions(log);
	if (!g_gl_loaded || !probe::load()) { log("probe: GL functions missing"); return; }
	CreateDirectoryW(capture_dir().c_str(), nullptr);
	probe::file = _wfopen((capture_dir() + L"\\probe.txt").c_str(), L"w");
	if (!probe::file) return;
	probe::described.clear(); g_probe_left = 3; g_probe_draw = 0; log("probe started");
}
void probe_draw(bool indexed, uint32_t count, uint32_t first, int32_t base)
{
	if (g_probe_left <= 0 || g_grade_frame == g_frame) return;
	const PipeClass c = classify(t_pipe);
	const uint32_t w = t_rtv0 ? t_rt_w : t_ds_w, h = t_rtv0 ? t_rt_h : t_ds_h;
	if (!c.scene_vs || !g_scene_w || w != g_scene_w || h != g_scene_h) return;
	probe::draw(g_frame, g_probe_draw++, c.vs, c.fs, indexed, count, first, base, w, h, t_rtv0 != 0);
	const std::lock_guard lock(g_cap_mutex); g_used.insert(t_pipe);
}
void probe_present()
{
	if (g_probe_left <= 0) return;
	fprintf(probe::file, "FRAME %llu vp", (unsigned long long)g_frame);
	for (float f : g_vp_cur) fprintf(probe::file, " %.9g", f);
	fputc('\n', probe::file); g_probe_draw = 0;
	if (--g_probe_left == 0) { fclose(probe::file); probe::file = nullptr; log("probe written"); }
}
#else
#define PROBE_DRAW(...) ((void)0)
#endif

#ifndef WOB_RELEASE
// While a sequence records: every draw made inside an occlusion query, and the query's result.
namespace qlog {
	struct Entry { GLuint id; GLenum target; uint32_t vs, fs, count; GLint colour, depth_write, depth_func; GLfloat va[24]; bool jittered; uint32_t first; int32_t base; GLint vao, vbo, stride; int64_t offset; GLfloat pos[16]; };
	std::vector<Entry> entries;
	void (APIENTRY *get_query)(GLenum, GLenum, GLint *) = nullptr;
	void (APIENTRY *get_result)(GLuint, GLenum, GLuint *) = nullptr;
	extern bool active();
	void draw(uint32_t count, uint32_t first = 0, int32_t base = 0)
	{
		if (!active() || !g_gl_loaded) return;
		if (!get_query)
		{
			get_query = reinterpret_cast<decltype(get_query)>(wglGetProcAddress("glGetQueryiv"));
			get_result = reinterpret_cast<decltype(get_result)>(wglGetProcAddress("glGetQueryObjectuiv"));
			if (!get_query || !get_result) { get_query = nullptr; return; }
		}
		for (GLenum target : { 0x8914u, 0x8C2Fu, 0x8D6Au }) // SAMPLES_PASSED, ANY_SAMPLES_PASSED, the conservative one
		{
			GLint id = 0; get_query(target, 0x8865 /* CURRENT_QUERY */, &id);
			if (!id) continue;
			const PipeClass c = classify(t_pipe);
			Entry e = { GLuint(id), target, c.vs, c.fs, count };
			GLboolean mask[4] = {}; glGetBooleanv(0x0C23, mask); e.colour = mask[0]; glGetIntegerv(0x0B72, &e.depth_write); glGetIntegerv(0x0B74, &e.depth_func);
			const GLuint program = GLuint(t_pipe & 0xffffffff);
			for (int k = 0; k < 6; ++k)
			{
				char name[16]; snprintf(name, sizeof name, "_va_[%d]", k);
				const GLint at = interop::glGetUniformLocation(program, name);
				if (at >= 0) interop::glGetUniformfv(program, at, e.va + 4 * k);
			}
			e.jittered = t_jittered; e.first = first; e.base = base;
			if (c.vs == 0x8fcaad94)
			{
				glGetIntegerv(interop::GL_VERTEX_ARRAY_BINDING_, &e.vao);
				const GLint at = interop::glGetAttribLocation(program, "in_Position");
				static auto attrib_i = reinterpret_cast<void (APIENTRY *)(GLuint, GLenum, GLint *)>(wglGetProcAddress("glGetVertexAttribiv"));
				static auto attrib_p = reinterpret_cast<void (APIENTRY *)(GLuint, GLenum, void **)>(wglGetProcAddress("glGetVertexAttribPointerv"));
				static auto read = reinterpret_cast<void (APIENTRY *)(GLuint, intptr_t, intptr_t, void *)>(wglGetProcAddress("glGetNamedBufferSubData"));
				if (at >= 0 && attrib_i && attrib_p && read)
				{
					void *pointer = nullptr;
					attrib_i(GLuint(at), 0x889F, &e.vbo); attrib_i(GLuint(at), 0x8624, &e.stride); attrib_p(GLuint(at), 0x8645, &pointer); e.offset = int64_t(pointer);
					if (e.vbo) for (int k = 0; k < 4; ++k) read(GLuint(e.vbo), e.offset + int64_t(e.stride) * (base + k), 12, e.pos + 4 * k);
				}
			}
			entries.push_back(e);
		}
	}
}
#define QLOG qlog::draw
#else
#define QLOG(...) ((void)0)
#endif
void steady_flare()
{
	if (!sr_active() || !jitter_live() || g_grade_frame == g_frame || !g_vp_valid || !g_gl_loaded || classify(t_pipe).vs != flares::kVertexShader) return;
	flares::draw(g_frame, g_vp_cur, g_render_w, g_render_h, g_in_replay, log);
}
bool draw(command_list *cmd, uint32_t v, uint32_t i, uint32_t, uint32_t) { if (g_in_replay) return false; QLOG(v); note_scene_draw(); if ((g_hide && classify(t_pipe).vs == g_hide_vs) || (g_hide_fs && classify(t_pipe).fs == g_hide_fs)) return true; ssr_restore(); video_enhance(); clear_ssr_target(); ssr_composite_input(); seq_scene_matrices(); vt_patch(); apply_jitter(cmd); if (objmotion::explain && t_dsv && g_grade_frame != g_frame && t_ds_w == g_scene_w) objmotion::skipped("not indexed", classify(t_pipe).vs, v, 0, i, log); maybe_dlaa(); if (sr_draw(cmd, v, i, 0, false)) return true; PROBE_DRAW(false, v, i, 0); record(cmd, "draw", v, i); return false; }
bool draw_indexed(command_list *cmd, uint32_t n, uint32_t i, uint32_t first, int32_t vo, uint32_t) { if (g_in_replay) return false; QLOG(n, first, vo); note_scene_draw(); if ((g_hide && classify(t_pipe).vs == g_hide_vs) || (g_hide_fs && classify(t_pipe).fs == g_hide_fs)) return true; ssr_restore(); video_enhance(); clear_ssr_target(); ssr_composite_input(); seq_scene_matrices(); vt_patch(); world_camera(); apply_jitter(cmd); steady_flare(); note_object(n, i, first, vo); maybe_dlaa(); if (sr_draw(cmd, n, i, vo, true)) return true; PROBE_DRAW(true, n, first, vo); record(cmd, "idx", n, i); return false; }
bool dispatch(command_list *cmd, uint32_t x, uint32_t y, uint32_t) { record(cmd, "disp", x, y); return false; }

// Words 4..19 must map (uv, depth, 1) to world and words 32..47 world to clip: their product is then
// "2x - 1" on the first three, up to scale. A pass recognised only by its samplers has to prove it.
bool camera_layout(const float *words)
{
	double m[4][4] = {};
	for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) for (int k = 0; k < 4; ++k) m[r][c] += double(words[32 + r * 4 + k]) * words[4 + k * 4 + c];
	const double w = m[3][3];
	if (!std::isfinite(w) || std::abs(w) < 1e-9) return false;
	for (auto &row : m) for (double &v : row) v /= w;
	const auto near_to = [](double v, double wanted) { return std::abs(v - wanted) < 0.05; };
	for (int r = 0; r < 3; ++r) if (!near_to(m[r][3], -1.0) || m[r][r] < 1.9) return false;
	return near_to(m[0][1], 0) && near_to(m[1][0], 0) && near_to(m[3][0], 0) && near_to(m[3][1], 0);
}
int g_camera_logged = 0;

// The camera from the scene itself, so DLSS does not depend on Screen Space Reflections (only the Ultra
// preset turns them on). The world shader d8b11a86 gets all 11 _va_ constants in one upload:
// _va_[2..5] is object to clip and _va_[7..9] object to world. World geometry has an identity
// object matrix, which makes the first one world to clip: the same matrix the SSR pass uses.
constexpr uint32_t kWorldVs = 0xd8b11a86;
thread_local float t_world[44]; thread_local uint64_t t_world_pipe = 0;
uint64_t g_world_camera_frame = ~0ull;
void note_world_constants(uint32_t count, const void *values)
{
	if (count != 44 || classify(t_pipe).vs != kWorldVs) return;
	memcpy(t_world, values, sizeof t_world); t_world_pipe = t_pipe;
}
// At the draw, when the target is known: only the full scene image with depth, not shadow maps or
// remote views, and only until the grade pass.
void world_camera()
{
	if (g_world_camera_frame == g_frame || t_world_pipe != t_pipe || g_grade_frame == g_frame) return;
	if (!t_rtv0 || !t_dsv || !g_scene_w || t_rt_w != g_scene_w || t_rt_h != g_scene_h) return;
	if (t_vp.x != 0.0f || t_vp.y != 0.0f || std::abs(t_vp.width - float(g_render_w)) > 1.5f || std::abs(t_vp.height - float(g_render_h)) > 1.5f) return;
	const float *world = t_world + 28, *clip = t_world + 8;
	for (int i = 0; i < 12; ++i) if (world[i] != (i % 5 == 0 ? 1.0f : 0.0f)) return;
	// Perspective with the z row equal to the w row apart from the near plane.
	for (int i = 0; i < 3; ++i) if (clip[8 + i] != clip[12 + i]) return;
	if (clip[12] == 0.0f && clip[13] == 0.0f && clip[14] == 0.0f) return;
	if (g_world_camera_frame == ~0ull) log("camera found in the world geometry");
	memcpy(g_vp_cur, clip, sizeof g_vp_cur);
	g_vp_valid = true; ++g_vp_updates; g_world_camera_frame = g_frame;
}

// glUniform* arrives as push_constants: param is the uniform location, values are 32-bit words.
void push_constants(command_list *, shader_stage, pipeline_layout, uint32_t param, uint32_t first, uint32_t count, const void *values)
{
	drop_patch(g_vt_patch, first, count); drop_patch(g_sss_patch, first, count); drop_patch(g_window_patch, first, count);
	if (!g_in_replay) objmotion::constants(GLuint(t_pipe & 0xffffffff), first, count, values);
	if (g_in_replay) return;
	if (first + count <= 16 && classify(t_pipe).vs == flares::kVertexShader) memcpy(flares::constants + first, values, count * sizeof(float));
	note_world_constants(count, values);
	const bool camera_pass = classify(t_pipe).ssr;
	if (camera_pass && g_camera_logged < 12)
	{
		++g_camera_logged;
		const float *f = static_cast<const float *>(values);
		log("SSR constants: param=%u first=%u count=%u, camera layout %s", param, first, count, first == 0 && count >= 48 ? (camera_layout(f) ? "ok" : "NOT matched") : "not in this upload");
		for (uint32_t i = 0; i + 3 < count && i < 64; i += 4) log("  %2u: %.9g %.9g %.9g %.9g", i, f[i], f[i + 1], f[i + 2], f[i + 3]);
	}
	if (first == 0 && count >= 48 && camera_pass && (!classify(t_pipe).by_name || camera_layout(static_cast<const float *>(values))))
	{
		if (g_world_camera_frame != g_frame) memcpy(g_vp_cur, static_cast<const float *>(values) + 32, sizeof g_vp_cur);
		memcpy(g_inv_cur, static_cast<const float *>(values) + 4, sizeof g_inv_cur);
		g_vp_valid = true; ++g_vp_updates;
	}
#ifndef WOB_RELEASE
	if (!g_capturing) return;
	const std::lock_guard lock(g_cap_mutex);
	if (!g_cap) return;
	fprintf(g_cap, "U p=%llx loc=%u first=%u n=%u:", (unsigned long long)t_pipe, param, first, count);
	const float *f = static_cast<const float *>(values);
	for (uint32_t i = 0; i < count && i < 256; ++i) fprintf(g_cap, " %g", f[i]);
	fputc('\n', g_cap);
#endif
}

// Depth of field: r_postProcessDofMode is -1 for off. The original value is restored when unticked.
cvar::Variable g_dof; bool g_dof_found = false, g_dof_written = false; float g_dof_original = 0.0f;
void apply_dof()
{
	if (!g_dof_found) { g_dof_found = true; g_dof = cvar::find_loose("r_postProcessDofMode"); log("r_postProcessDofMode %s, value %g", g_dof.valid() ? "found" : "not found", g_dof.valid() ? g_dof.read() : 0.0f); }
	if (!g_dof.valid()) return;
	if (g_no_dof)
	{
		if (!g_dof_written) { g_dof_original = g_dof.read(); g_dof_written = true; }
		g_dof.write(-1.0f);
	}
	else if (g_dof_written) { g_dof.write(g_dof_original); g_dof_written = false; }
}

// Writes rs_enable / rs_forceFractionX / rs_forceFractionY while DLAA is on with a scaled mode;
// otherwise puts back the values they had before the add-on wrote them.
cvar::Variable g_rs_enable, g_rs_x, g_rs_y; bool g_rs_found = false, g_rs_written = false; float g_rs_orig[3] = {};
// Character shadow maps are sized from their projected size in render pixels (times the lixel scale),
// capped by a resolution cap that the engine's scale shrinks too (2048 became 688 at a third). Both
// shrank with the render size: faces lost their self-shadows, first up close (the cap), then at a
// distance (the lixel scale). Multiplying all four by 1 / scale gives the output resolution's sizes.
constexpr const char *kLixelNames[] = { "r_selfShadowResolutionCap", "r_dimShadowResolutionCap", "r_selfShadowLixelScale", "r_dimShadowLixelScale" };
constexpr int kLixels = 4;
cvar::Variable g_lixel[kLixels]; float g_lixel_orig[kLixels] = {};
float render_scale() { return g_dlaa ? kQualityModes[g_quality].scale : 1.0f; }
void apply_scale()
{
	if (!g_rs_found)
	{
		g_rs_found = true;
		g_rs_enable = cvar::find_loose("rs_enable"); g_rs_x = cvar::find_loose("rs_forceFractionX"); g_rs_y = cvar::find_loose("rs_forceFractionY");
		for (int i = 0; i < kLixels; ++i)
		{
			g_lixel[i] = cvar::find_loose(kLixelNames[i]);
			log("%s %s, value %g", kLixelNames[i], g_lixel[i].valid() ? (g_lixel[i].is_float ? "found" : "found (not float)") : "not found", g_lixel[i].valid() ? g_lixel[i].read() : 0.0f);
		}
		log("rs_enable %d (%g), rs_forceFractionX %d (%g), rs_forceFractionY %d (%g)", g_rs_enable.valid(), g_rs_enable.valid() ? g_rs_enable.read() : 0.0f,
			g_rs_x.valid(), g_rs_x.valid() ? g_rs_x.read() : 0.0f, g_rs_y.valid(), g_rs_y.valid() ? g_rs_y.read() : 0.0f);
	}
	if (!g_rs_enable.valid() || !g_rs_x.valid() || !g_rs_y.valid() || !g_rs_x.is_float || !g_rs_y.is_float) return;
	// A DLSS start failure leaves nothing to upscale: keep the native resolution.
	const float scale = g_engine.failed ? 1.0f : render_scale();
	if (scale < 0.999f)
	{
		g_rs_written_flag = true;
		if (!g_rs_written)
		{
			g_rs_orig[0] = g_rs_enable.read(); g_rs_orig[1] = g_rs_x.read(); g_rs_orig[2] = g_rs_y.read(); g_rs_written = true; log("render scale %.3f", scale);
			for (int i = 0; i < kLixels; ++i) if (g_lixel[i].valid()) g_lixel_orig[i] = g_lixel[i].read();
		}
		g_rs_enable.write(1.0f); g_rs_x.write(scale); g_rs_y.write(scale);
		for (int i = 0; i < kLixels; ++i) if (g_lixel[i].valid() && g_lixel_enabled) g_lixel[i].write(g_lixel_orig[i] / scale);
		for (int i = 0; i < kLixels; ++i) if (g_lixel[i].valid() && !g_lixel_enabled) g_lixel[i].write(g_lixel_orig[i]);
		static float logged_scale = 0;
		if (logged_scale != scale) { logged_scale = scale; for (int i = 0; i < kLixels; ++i) if (g_lixel[i].valid()) log("%s now %g (was %g)", kLixelNames[i], g_lixel[i].read(), g_lixel_orig[i]); }
	}
	else if (g_rs_written)
	{
		g_rs_enable.write(g_rs_orig[0]); g_rs_x.write(g_rs_orig[1]); g_rs_y.write(g_rs_orig[2]);
		for (int i = 0; i < kLixels; ++i) if (g_lixel[i].valid()) g_lixel[i].write(g_lixel_orig[i]);
		g_rs_written = false; g_rs_written_flag = false; log("render scale restored");
	}
}

#ifndef WOB_RELEASE
// Development: shimmer sequence. For kSeqFrames consecutive frames, the centre kSeqW x kSeqH of the
// final image (also with DLSS off), and with DLSS on of its colour input, depth, motion and output,
// appended to raw files in the capture folder; seq.txt has one line per frame (jitter, reset, camera).
constexpr int kSeqW = 640, kSeqH = 360, kSeqFrames = 32;
int g_seq_left = 0, g_seq_index = 0;
std::wstring g_seq_dir = L"seq";
LARGE_INTEGER g_seq_last{};
struct PackState {
	GLint alignment = 0, buffer = 0;
	PackState() { glGetIntegerv(0x0D05, &alignment); glGetIntegerv(0x88ED, &buffer); glPixelStorei(0x0D05, 1); if (buffer) interop::glBindBuffer(0x88EB, 0); }
	~PackState() { if (buffer) interop::glBindBuffer(0x88EB, GLuint(buffer)); glPixelStorei(0x0D05, alignment); }
};
FILE *seq_file(const wchar_t *name, const wchar_t *mode = L"ab")
{
	const std::wstring dir = capture_dir() + L"\\" + g_seq_dir;
	CreateDirectoryW(capture_dir().c_str(), nullptr); CreateDirectoryW(dir.c_str(), nullptr);
	return _wfopen((dir + L"\\" + name).c_str(), mode);
}
void seq_crop(GLuint tex, UINT w, UINT h, GLenum format, GLenum type, size_t pixel_bytes, const wchar_t *name)
{
	std::vector<uint8_t> data(size_t(kSeqW) * kSeqH * pixel_bytes);
	const GLint x = (std::max)(0, GLint(w) / 2 - kSeqW / 2), y = (std::max)(0, GLint(h) / 2 - kSeqH / 2);
	{ const PackState pack; interop::glGetTextureSubImage(tex, 0, x, y, 0, kSeqW, kSeqH, 1, format, type, GLsizei(data.size()), data.data()); }
	if (FILE *f = seq_file(name)) { fwrite(data.data(), 1, data.size(), f); fclose(f); }
}
uint64_t g_seq_va_frame = ~0ull;
// The matrices the scene is drawn with: _va_[2..5] (object to clip) and _va_[7..9] (object to world)
// of the first main scene draw (VS d8b11a86) in the frame.
void seq_scene_matrices()
{
	if (g_seq_left <= 0 || g_seq_va_frame == g_frame || classify(t_pipe).vs != 0xd8b11a86) return;
	if (!g_gl_loaded && !(g_gl_loaded = interop::load_functions(log))) return;
	g_seq_va_frame = g_frame;
	const GLuint program = GLuint(t_pipe & 0xffffffff);
	if (FILE *f = seq_file(L"seq.txt"))
	{
		fprintf(f, "va %d frame=%llu jittered=%d", g_seq_index, (unsigned long long)g_frame, t_jittered ? 1 : 0);
		for (int index : { 2, 3, 4, 5, 7, 8, 9, 10 })
		{
			char name[16]; snprintf(name, sizeof name, "_va_[%d]", index);
			GLfloat v[4] = {};
			const GLint location = interop::glGetUniformLocation(program, name);
			if (location >= 0) interop::glGetUniformfv(program, location, v);
			fprintf(f, " %d=%.9g,%.9g,%.9g,%.9g", index, v[0], v[1], v[2], v[3]);
		}
		fputc('\n', f); fclose(f);
	}
}
void seq_start()
{
	// The recorder calls GL functions that are otherwise loaded when DLSS starts: F11 before that
	// (a menu, or DLSS not finding its passes) called a null pointer and crashed the game.
	if (!g_gl_loaded) g_gl_loaded = interop::load_functions(log);
	if (!g_gl_loaded) { log("sequence not started: no GL functions"); return; }
	g_seq_dir = L"seq_" + std::to_wstring(g_frame) + (g_dlaa ? (g_quality ? L"_sr" : L"_dlaa") : L"_off");
	for (const wchar_t *name : { L"final.raw", L"in.raw", L"depth.raw", L"mv.raw", L"out.raw", L"seq.txt" }) if (FILE *f = seq_file(name, L"wb")) fclose(f);
	g_dump_grade = true; objmotion::explain = true;
	g_seq_left = kSeqFrames; g_seq_index = 0; QueryPerformanceCounter(&g_seq_last);
	log("sequence started: %d frames, crop %dx%d", kSeqFrames, kSeqW, kSeqH);
}
void seq_recorder(dlss::Engine &, int stage, UINT w, UINT h, UINT ow, UINT oh, bool reset, const float jitter[2], GLuint result)
{
	if (g_seq_left <= 0) return;
	if (stage == 0)
	{
		seq_crop(g_engine.color.gl, w, h, GL_RGBA, GL_UNSIGNED_BYTE, 4, L"in.raw");
		seq_crop(g_engine.depth.gl, w, h, GL_RED, GL_FLOAT, 4, L"depth.raw");
		seq_crop(g_engine.motion.gl, w, h, 0x8227 /* GL_RG */, GL_FLOAT, 8, L"mv.raw");
		if (FILE *f = seq_file(L"seq.txt")) { fprintf(f, "run %d frame=%llu render=%ux%u out=%ux%u reset=%d jitter=%.5f,%.5f reported=%.5f,%.5f\n", g_seq_index, (unsigned long long)g_frame, w, h, ow, oh, reset ? 1 : 0, jitter[0], jitter[1], jitter[0] * g_engine.report_sign[0], jitter[1] * g_engine.report_sign[1]); fclose(f); }
	}
	else seq_crop(result, ow, oh, GL_RGBA, GL_UNSIGNED_BYTE, 4, L"out.raw");
}
bool qlog::active() { return g_seq_left > 0; }
void seq_present(effect_runtime *runtime)
{
	if (FILE *f = seq_file(L"queries.txt"))
	{
		for (const auto &e : qlog::entries)
		{
			GLuint result = 0; qlog::get_result(e.id, 0x8866 /* QUERY_RESULT */, &result);
			fprintf(f, "%d id=%u target=%x vs=%08x fs=%08x n=%u colour=%d zwrite=%d zfunc=%x j=%d result=%u va=", g_seq_index, e.id, e.target, e.vs, e.fs, e.count, e.colour, e.depth_write, e.depth_func, e.jittered ? 1 : 0, result);
			for (float v : e.va) fprintf(f, "%.7g,", v);
			if (e.vs == 0x8fcaad94) { fprintf(f, " first=%u base=%d vao=%d vbo=%d stride=%d offset=%lld pos=", e.first, e.base, e.vao, e.vbo, e.stride, (long long)e.offset); for (float v : e.pos) fprintf(f, "%.6g,", v); }
			fputc('\n', f);
		}
		fclose(f);
	}
	qlog::entries.clear();
	uint32_t w = 0, h = 0; runtime->get_screenshot_width_and_height(&w, &h);
	std::vector<uint8_t> data(size_t(kSeqW) * kSeqH * 4);
	GLint read_fbo = 0, read_buffer = 0;
	glGetIntegerv(interop::GL_READ_FRAMEBUFFER_BINDING_, &read_fbo); glGetIntegerv(0x0C02, &read_buffer);
	interop::glBindFramebuffer(interop::GL_READ_FRAMEBUFFER_, 0); glReadBuffer(GL_BACK);
	{ const PackState pack; glReadPixels(GLint(w / 2) - kSeqW / 2, GLint(h / 2) - kSeqH / 2, kSeqW, kSeqH, GL_RGBA, GL_UNSIGNED_BYTE, data.data()); }
	glReadBuffer(GLenum(read_buffer)); interop::glBindFramebuffer(interop::GL_READ_FRAMEBUFFER_, GLuint(read_fbo));
	if (FILE *f = seq_file(L"final.raw")) { fwrite(data.data(), 1, data.size(), f); fclose(f); }
	LARGE_INTEGER now, freq; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&freq);
	if (FILE *f = seq_file(L"seq.txt"))
	{
		fprintf(f, "present %d frame=%llu dlaa=%d quality=%d dt=%.2fms jitter=%.5f,%.5f vp_updates=%u evaluations=%llu cam=", g_seq_index, (unsigned long long)g_frame, g_dlaa ? 1 : 0, g_quality,
			1000.0 * double(now.QuadPart - g_seq_last.QuadPart) / double(freq.QuadPart), g_jx, g_jy, g_vp_updates, (unsigned long long)g_engine.evaluations);
		for (int i = 0; i < 16; ++i) fprintf(f, "%s%.9g", i ? "," : "", g_vp_cur[i]);
		fprintf(f, " inv=");
		for (int i = 0; i < 16; ++i) fprintf(f, "%s%.9g", i ? "," : "", g_inv_cur[i]);
		fputc('\n', f); fclose(f);
	}
	g_seq_last = now; ++g_seq_index;
	if (--g_seq_left == 0) log("sequence written: %d frames", g_seq_index);
}

// Development only: commands from wobdlaa_cmd.txt in the game folder, read every 30 frames and then
// deleted. One per line: "capture", "dlaa 0|1", "quality N", "model N", "hide <hash>|off".
void read_commands()
{
	if (g_frame % 30) return;
	const std::wstring path = std::wstring(g_host->dir) + L"\\wobdlaa_cmd.txt";
	FILE *f = _wfopen(path.c_str(), L"rb");
	if (!f) return;
	char line[128];
	while (fgets(line, sizeof line, f))
	{
		char word[32] = {}, arg[32] = {};
		if (sscanf(line, "%31s %31s", word, arg) < 1) continue;
		if (!strcmp(word, "capture")) g_capture_request = true;
		else if (!strcmp(word, "dlaa")) g_dlaa = atoi(arg) != 0;
		else if (!strcmp(word, "quality")) g_quality = std::clamp(atoi(arg), 0, kQualityCount - 1);
		else if (!strcmp(word, "model")) g_model = unsigned(atoi(arg));
		else if (!strcmp(word, "jitter")) g_jitter_strength = float(atoi(arg)) / 10.0f;
		else if (!strcmp(word, "sharp")) g_sharpness = float(atoi(arg)) / 100.0f;
		else if (!strcmp(word, "srdebug")) g_sr_debug = atoi(arg);
		else if (!strcmp(word, "sss")) g_sss_enabled = atoi(arg) != 0;
		else if (!strcmp(word, "phases")) g_phases = unsigned(std::clamp(atoi(arg), 0, 128));
		else if (!strcmp(word, "findfs")) // every fragment shader with this text: hashes, and its source to the capture folder
		{
			CreateDirectoryW(capture_dir().c_str(), nullptr);
			const std::lock_guard lock(g_host->metadata->mutex);
			std::set<uint32_t> done;
			for (const auto &[handle, program] : g_host->metadata->programs)
			{
				const std::string text = program.source[5].c_str();
				if (text.find(arg) == std::string::npos || !done.insert(program.hash[5]).second) continue;
				log("findfs %s: fs %08x vs %08x", arg, program.hash[5], program.hash[1]);
				wchar_t name[32]; swprintf_s(name, L"\\5_%08x.glsl", program.hash[5]);
				if (FILE *out = _wfopen((capture_dir() + name).c_str(), L"wb")) { fwrite(text.data(), 1, text.size(), out); fclose(out); }
			}
			log("findfs %s: %zu of %zu programs", arg, done.size(), g_host->metadata->programs.size());
		}
#ifdef WOB_VIDEO_SDK
		else if (!strcmp(word, "vsrdump")) // the next video frame before and after VSR, and what reaches the screen
		{
			g_capture_request = true;
			video::dump = [](GLuint input, GLuint output, UINT w, UINT h) {
				const PackState pack; CreateDirectoryW(capture_dir().c_str(), nullptr);
				auto write = [](const std::wstring &name, GLuint texture, UINT tw, UINT th) {
					std::vector<uint8_t> data(size_t(tw) * th * 4);
					interop::glGetTextureSubImage(texture, 0, 0, 0, 0, GLsizei(tw), GLsizei(th), 1, GL_RGBA, GL_UNSIGNED_BYTE, GLsizei(data.size()), data.data());
					if (FILE *f = _wfopen((capture_dir() + L"\\" + name).c_str(), L"wb")) { fwrite(data.data(), 1, data.size(), f); fclose(f); }
				};
				write(L"vsr_in.raw", input, video::kWidth, video::kHeight); write(L"vsr_out.raw", output, w, h);
				log("video VSR: frame written, %ux%u, quality %d", w, h, video::quality);
			};
		}
		else if (!strcmp(word, "vsr")) { const int level = std::clamp(atoi(arg), 0, 4); video::enabled = level != 0; if (level) video::quality = level; }
#endif
		else if (!strcmp(word, "flares")) flares::enabled = atoi(arg) != 0;
		else if (!strcmp(word, "window")) g_window_enabled = atoi(arg) != 0;
		else if (!strcmp(word, "lixel")) g_lixel_enabled = atoi(arg) != 0;
		else if (!strcmp(word, "jsign")) { int x = 1, y = 1; sscanf(arg, "%d %d", &x, &y); g_engine.report_sign[0] = float(x); g_engine.report_sign[1] = float(y); log("jitter sign %d %d", x, y); }
		else if (!strcmp(word, "sequence")) seq_start();
		else if (!strcmp(word, "vt")) { g_vt_enabled = atoi(arg) != 0; log("vt patch %d, patched draws so far %u\n", g_vt_enabled ? 1 : 0, g_vt_patched); }
		else if (!strcmp(word, "watchall")) g_watch_all = atoi(arg) != 0;
		else if (!strcmp(word, "dumpfs")) { unsigned fs = 0, tex = 0; int rel = 0; sscanf(line, "%*s %x %d %u", &fs, &rel, &tex); g_dump_fs = fs; g_dump_rel = rel; g_dump_tex = tex; }
		else if (!strcmp(word, "dump")) { unsigned at = 0, tex = 0; sscanf(line, "%*s %u %u", &at, &tex); g_dump_at = at; g_dump_tex = tex; }
		else if (!strcmp(word, "hidefs")) g_hide_fs = strcmp(arg, "off") ? uint32_t(strtoul(arg, nullptr, 16)) : 0;
		else if (!strcmp(word, "hide")) { g_step_follow = false; g_hide = strcmp(arg, "off") != 0; if (g_hide) { g_hide_vs = uint32_t(strtoul(arg, nullptr, 16)); snprintf(g_hide_text, sizeof g_hide_text, "%08x", g_hide_vs); } }
		log("command: %s %s", word, arg);
	}
	fclose(f);
	_wremove(path.c_str());
}

#else
void seq_scene_matrices() {}
#endif

// Why DLSS is not running, for the log and the overlay. MSAA switches the game to other versions of
// the passes this add-on looks for; the game has no menu entry for it, but tweak tools force it on.
int g_msaa = 0;
void watch_state()
{
	static cvar::Variable msaa = cvar::find_loose("r_multiSamples");
	g_msaa = msaa.valid() ? int(msaa.read()) : 0;
	// Forced off while DLSS is on, and left off: tweak tools set it again on every level load.
	if (g_dlaa && g_msaa > 0) { log("r_multiSamples was %d, set to 0", g_msaa); msaa.write(0.0f); }
	static int logged = -1;
	const bool grade = g_grade_frame + 2 >= g_frame && g_grade_frame, ran = g_dlaa_done + 2 >= g_frame && g_dlaa_done;
	const int state = (grade ? 1 : 0) | (g_vp_valid ? 2 : 0) | (ran ? 4 : 0) | (g_dlaa ? 8 : 0) | (g_msaa << 4);
	if (state != logged) log("state: on=%d grade pass=%d camera=%d reached=%d r_multiSamples=%d", g_dlaa ? 1 : 0, grade ? 1 : 0, g_vp_valid ? 1 : 0, ran ? 1 : 0, g_msaa);
	logged = state;
}

void opti_menu_frame()
{
	if (!g_opti_menu || !g_opti_found) { if (optimenu::window) optimenu::close(); return; }
	// Not before DLSS has run: at game start OptiScaler has not hooked DXGI yet and misses the
	// swapchain, and its menu has nothing to control until a DLSS feature exists.
	if (!g_engine.ready || (!optimenu::window && g_engine.evaluations < 30)) return;
	if (g_dlaa && optimenu::window && !IsIconic(optimenu::window) && g_engine.last_eval + 3 < g_frame) g_engine.evaluate_idle();
	const bool alive = optimenu::window ? optimenu::frame(g_engine.ctx.Get()) : optimenu::open(g_engine.device.Get(), log);
	if (!alive) { g_opti_menu = false; save(); } // it could not be created
}
void guarded_opti_menu()
{
	__try { opti_menu_frame(); }
	__except (log_fault(GetExceptionInformation())) { g_opti_menu = false; }
}

void present(effect_runtime *runtime)
{
	if (g_gl_loaded) { vt_restore(); ssr_restore(); }
#ifndef WOB_RELEASE
	// One frame of explanations: replay() clears this too, but never runs while DLSS does not, and the
	// log then grew by hundreds of megabytes.
	// The overlay button sets it just before this runs, so it stays until the present after that.
	static bool explained = false;
	if (explained) objmotion::explain = false;
	explained = objmotion::explain;
	read_commands();
#endif
	flares::present(g_frame);
	apply_dof();
	apply_scale();
	watch_state();
	g_engine.model = g_model;
	g_engine.draw_objects = draw_objects;
	objmotion::end_frame();
	++g_frame;
#ifndef WOB_RELEASE
	g_engine.recorder = seq_recorder;
	g_engine.hands_distance = float(g_hands_distance);
	if (g_hide)
	{
		const std::lock_guard lock(g_seen_mutex);
		if (!g_seen_now.empty()) { g_seen_list.assign(g_seen_now.begin(), g_seen_now.end()); std::sort(g_seen_list.begin(), g_seen_list.end()); }
		g_seen_now.clear();
		if (g_auto_step && ++g_auto_frame % 120 == 0 && !g_seen_list.empty()) g_step = (g_step + 1) % (int)g_seen_list.size();
		if (g_step_follow && !g_seen_list.empty()) { g_step = std::clamp(g_step, 0, (int)g_seen_list.size() - 1); g_hide_vs = g_seen_list[g_step]; snprintf(g_hide_text, sizeof g_hide_text, "%08x", g_hide_vs); }
	}
#endif
	if (g_vp_valid)
	{
		memcpy(g_vp_prev, g_vp_cur, sizeof g_vp_prev); g_vp_prev_valid = true;
	}
	{
		// 8 phases at full resolution, 8 / scale^2 when rendering smaller (DLSS programming guide).
		const float scale = g_dlaa ? kQualityModes[g_quality].scale : 1.0f;
		const unsigned phases = g_phases ? g_phases : std::clamp(unsigned(std::lround(8.0f / (scale * scale))), 8u, 72u);
		const unsigned phase = unsigned(g_frame % phases) + 1;
		g_jx = (halton(phase, 2) - 0.5f) * g_jitter_strength;
		g_jy = (halton(phase, 3) - 0.5f) * g_jitter_strength;
		g_jitter_frame = g_frame;
	}
#ifndef WOB_RELEASE
	if (g_frame % 600 == 0) { const auto &o = objmotion::last_stats; log("objects: %u noted, %u moving, %u world, %u new, %u failed; %.0f + %.0f us", o.noted, o.drawn, o.still, o.fresh, o.failed, o.note_us, o.draw_us); }
	if (g_seq_left > 0) seq_present(runtime);
	probe_present();
	if (g_capturing)
	{
		end_capture();
		// The finished frame as a BMP next to the capture, to see what the player sees.
		uint32_t w = 0, h = 0; runtime->get_screenshot_width_and_height(&w, &h);
		std::vector<uint8_t> pixels(size_t(w) * h * 4);
		bool shot = false;
		if (w && h && (g_gl_loaded || (g_gl_loaded = interop::load_functions(log))))
		{
			// Back buffer of the default framebuffer, before the swap. Saves and restores what it changes.
			GLint read_fbo = 0, read_buffer = 0, pack_alignment = 0, pack_buffer = 0;
			glGetIntegerv(interop::GL_READ_FRAMEBUFFER_BINDING_, &read_fbo); glGetIntegerv(0x0C02 /* GL_READ_BUFFER */, &read_buffer);
			glGetIntegerv(0x0D05 /* GL_PACK_ALIGNMENT */, &pack_alignment); glGetIntegerv(0x88ED /* GL_PIXEL_PACK_BUFFER_BINDING */, &pack_buffer);
			interop::glBindFramebuffer(interop::GL_READ_FRAMEBUFFER_, 0);
			glReadBuffer(GL_BACK); glPixelStorei(0x0D05, 1);
			if (pack_buffer) interop::glBindBuffer(0x88EB /* GL_PIXEL_PACK_BUFFER */, 0);
			while (glGetError() != GL_NO_ERROR) {}
			glReadPixels(0, 0, GLsizei(w), GLsizei(h), 0x80E1 /* GL_BGRA */, GL_UNSIGNED_BYTE, pixels.data());
			shot = glGetError() == GL_NO_ERROR;
			if (pack_buffer) interop::glBindBuffer(0x88EB, GLuint(pack_buffer));
			glPixelStorei(0x0D05, pack_alignment); glReadBuffer(GLenum(read_buffer));
			interop::glBindFramebuffer(interop::GL_READ_FRAMEBUFFER_, GLuint(read_fbo));
		}
		log("screenshot %ux%u %s", w, h, shot ? "ok" : "failed");
		if (shot)
		{
			wchar_t name[MAX_PATH]; swprintf(name, MAX_PATH, L"%s\\frame_%u.bmp", capture_dir().c_str(), unsigned(g_frame));
			if (FILE *f = _wfopen(name, L"wb"))
			{
				BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
				ih.biSize = sizeof ih; ih.biWidth = LONG(w); ih.biHeight = LONG(h); /* GL rows run bottom-up, as BMP does */ ih.biPlanes = 1; ih.biBitCount = 32; ih.biCompression = BI_RGB;
				fh.bfType = 0x4d42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = DWORD(fh.bfOffBits + pixels.size());
				fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f); fwrite(pixels.data(), 1, pixels.size(), f); fclose(f);
			}
		}
	}
	// Keys are tracked even when disabled so enabling does not fire a held key.
	const bool down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
	if ((g_hotkeys && down && !g_key_down) || g_capture_request) 
	{
		// With DLSS on but not running there is nothing to record: capture the frame's passes instead.
		const bool stuck = g_dlaa && g_dlaa_done + 3 < g_frame;
		if (g_seq_on_f11 && !g_capture_request && !stuck) seq_start(); else { begin_capture(); objmotion::explain = true; if (!stuck) probe_start(); }
		g_capture_request = false;
	}
	g_key_down = down;
#endif
	const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
	if (g_hotkeys && f8 && !g_f8_down) { g_dlaa = !g_dlaa; save(); }
	g_f8_down = f8;
	guarded_opti_menu();
#ifndef WOB_RELEASE
	if (g_interop_request) { g_interop_request = false; interop::self_test(log); }
	log_hdr(static_cast<HWND>(runtime->get_hwnd()));
#endif
}

void overlay(effect_runtime *)
{
	bool changed = ImGui::Checkbox("DLAA (F8)", &g_dlaa);
	if (g_dlaa)
	{
		if (g_rs_enable.valid() && g_rs_x.valid() && g_rs_y.valid())
		{
			std::string modes;
			for (const auto &mode : kQualityModes) modes += std::string(mode.name) + '\0';
			changed |= ImGui::Combo("Mode", &g_quality, modes.c_str());
		}
		else ImGui::TextUnformatted("Super Resolution: engine scale variables not found.");
		int model = 0;
		for (int i = 0; i < kModelCount; ++i) if (kModels[i] == g_model) model = i;
		if (ImGui::Combo("DLSS model", &model, kModelNames)) { g_model = kModels[model]; changed = true; }
		changed |= ImGui::SliderFloat("Sharpening", &g_sharpness, 0.0f, 1.0f, "%.2f");
	}
	changed |= ImGui::Checkbox("Disable depth of field", &g_no_dof);
	if (g_dlaa && g_msaa > 0) ImGui::TextWrapped("MSAA is on (r_multiSamples %d), so DLSS cannot run. The add-on is turning it off; load a level or restart the game if this stays.", g_msaa);
	if (g_dlaa) ImGui::Text("DLSS: %s, evaluations %llu", g_engine.ready ? "ready" : g_engine.failed ? "FAILED (see wobdlaa.log)" : "starting", (unsigned long long)g_engine.evaluations);
	ImGui::Separator();
	changed |= ImGui::SliderFloat("Jitter strength (1.0 = DLSS standard)", &g_jitter_strength, 0.0f, 2.0f, "%.1f");
#ifdef WOB_RELEASE
	if (g_dlaa && !g_vp_valid) ImGui::TextUnformatted("Camera not found yet: load a level. If this stays, turn on Screen Space Reflections (Advanced video options).");
#else
	{
		// Test: the sign of the jitter reported to DLSS. A wrong sign shows as shimmer over the whole image.
		bool invert_x = g_engine.report_sign[0] < 0, invert_y = g_engine.report_sign[1] < 0;
		if (ImGui::Checkbox("Test: invert reported jitter X", &invert_x)) g_engine.report_sign[0] = invert_x ? -1.0f : 1.0f;
		if (ImGui::Checkbox("Test: invert reported jitter Y", &invert_y)) g_engine.report_sign[1] = invert_y ? -1.0f : 1.0f;
	}
	changed |= ImGui::SliderInt("No motion closer than (units, 0 = off)", &g_hands_distance, 0, 120);
	if (ImGui::IsItemHovered()) ImGui::SetTooltip("First-person hands and weapon move with the camera. Pixels closer than this get no camera motion.");
	ImGui::Text("Camera matrix: %s, updates %u. Jitter %.2f, %.2f", g_vp_valid ? "found" : "not found", g_vp_updates, g_jx, g_jy);
	ImGui::Separator();
	ImGui::Text("Debug: hide draws of one vertex shader (finds the weapon)");
	ImGui::InputText("vertex shader hash", g_hide_text, sizeof g_hide_text);
	if (!g_step_follow) g_hide_vs = (uint32_t)strtoul(g_hide_text, nullptr, 16);
	ImGui::Checkbox("Hide these draws", &g_hide);
	ImGui::Checkbox("Step through shaders", &g_step_follow);
	if (g_step_follow && g_hide)
	{
		const std::lock_guard lock(g_seen_mutex);
		ImGui::Text("Hiding %08x (%d of %zu)", g_hide_vs, g_step + 1, g_seen_list.size());
		if (ImGui::Button("Previous") && !g_seen_list.empty()) g_step = (g_step + (int)g_seen_list.size() - 1) % (int)g_seen_list.size();
		ImGui::SameLine();
		if (ImGui::Button("Next") && !g_seen_list.empty()) g_step = (g_step + 1) % (int)g_seen_list.size();
		ImGui::SameLine();
		ImGui::Checkbox("Auto (2 s)", &g_auto_step);
	}
	ImGui::Separator();
	{
		const auto &o = objmotion::last_stats;
		ImGui::Text("Objects: %u noted, %u moving, %u world, %u new, %u failed; %.0f + %.0f us", o.noted, o.drawn, o.still, o.fresh, o.failed, o.note_us, o.draw_us);
	}
	{
		bool no_ssr = g_hide_fs == 0xbceef930;
		if (ImGui::Checkbox("Test: hide screen space reflections", &no_ssr)) g_hide_fs = no_ssr ? 0xbceef930 : 0;
	}
	if (ImGui::Button("Capture frame")) g_capture_request = true;
	ImGui::SameLine();
	if (ImGui::Button("Record 32-frame sequence (F11)")) seq_start();
	ImGui::SameLine();
	if (ImGui::Button("GL/D3D11 interop test")) g_interop_request = true;
#endif
	ImGui::Separator();
	changed |= ImGui::Checkbox("Object motion vectors", &objmotion::enabled);
	if (g_opti_found)
	{
		changed |= ImGui::Checkbox("OptiScaler menu window", &g_opti_menu);
		ImGui::TextWrapped("Opens minimized once DLSS runs. Restore it from the taskbar, click it and press Insert.");
	}
#ifdef WOB_VIDEO_SDK
	changed |= ImGui::Checkbox("RTX Video Super Resolution for videos", &video::enabled);
	int vsr = video::quality - 1;
	if (ImGui::Combo("VSR quality", &vsr, "Low\0Medium\0High\0Ultra\0")) { video::quality = vsr + 1; changed = true; }
	if (video::enabled) ImGui::Text("VSR: %s", video::status);
#endif
	changed |= ImGui::Checkbox("Enable hotkeys", &g_hotkeys);
	ImGui::TextUnformatted("Version " WOB_VERSION);
	if (changed) save();
}

bool start(const wob::Host *host)
{
	reshade::internal::get_reshade_module_handle(host->reshade);
	reshade::internal::get_current_module_handle(host->owner);
	imgui_function_table_instance() = host->imgui;
	static wob::Host copy;
	copy = *host; g_host = &copy;
	g_ini = std::wstring(host->dir) + L"\\wobdlaa.ini";
	if (!g_logfile) g_logfile = _wfopen((std::wstring(host->dir) + L"\\wobdlaa.log").c_str(), L"a");
	g_hotkeys = read_int(L"Hotkeys", 1) != 0;
#ifndef WOB_RELEASE
	g_hands_distance = (std::max)(0, (std::min)(120, read_int(L"HandsDistance", 0)));
#endif
	g_dlaa = read_int(L"Dlaa", 1) != 0; // on for new installs; a saved choice wins
	g_no_dof = read_int(L"NoDof", 0) != 0;
	objmotion::enabled = read_int(L"ObjectMotion", 1) != 0;
	g_opti_found = GetFileAttributesW((std::wstring(host->dir) + L"\\OptiScaler.ini").c_str()) != INVALID_FILE_ATTRIBUTES;
	g_opti_menu = g_opti_found && read_int(L"OptiMenu", 1) != 0; // its menu has no other way to show in an OpenGL game
	if (g_opti_found) log("OptiScaler found, menu window %s", g_opti_menu ? "on" : "off");
	g_sharpness = read_int(L"SharpHundredths", 50) / 100.0f;
#ifdef WOB_VIDEO_SDK
	video::enabled = read_int(L"VideoVSR", 1) != 0; video::quality = std::clamp(read_int(L"VideoVSRQuality", 2), 1, 4);
#endif
	g_quality = std::clamp(read_int(L"Quality", 0), 0, kQualityCount - 1);
	g_model = unsigned(read_int(L"Model", 0));
	g_jitter_strength = read_int(L"JitterTenths", 10) / 10.0f;
	log("core started");
	log("Wolfenstein TOB DLSS " WOB_VERSION " started");
#ifndef WOB_RELEASE
	for (const char *name : { "r_multiSamples", "r_screenSpaceReflections", "r_postProcessDofMode", "rs_enable", "rs_forceFractionX", "r_dimShadowCapFactor", "r_dimShadowLixelScale", "r_selfShadowLixelScale", "r_dimShadowQuality", "r_selfShadowQuality", "r_dimShadowDensity", "r_selfShadowDensity" }) cvar::discover(name, log);
#endif
	return true;
}
void stop() { const bool was = g_dlaa; g_dlaa = false; apply_scale(); g_dlaa = was;
	optimenu::close(); // before the device goes
	if (g_gl_loaded) objmotion::stop();
#ifdef WOB_VIDEO_SDK
	if (g_gl_loaded) { ssr_restore(); g_video.stop(g_engine); }
#endif
	g_engine.stop(); log("core stopped"); }

const wob::Core g_api = {
	wob::kVersion, sizeof(wob::Core), start, stop,
	bind_pipeline, bind_viewports, bind_targets, draw, draw_indexed, dispatch, push_constants, present, overlay,
	bind_index_buffer, nullptr, nullptr, bind_pipeline_states,
};
}

extern "C" __declspec(dllexport) const wob::Core *wob_get_core_api(uint32_t version, uint32_t size)
{
	return version == wob::kVersion && size == sizeof(wob::Core) ? &g_api : nullptr;
}
