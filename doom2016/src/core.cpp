// Hot-swappable core: DLAA and DLSS Super Resolution in place of the game's TSSAA resolve, plus the frame capture used to find
// the passes. Reloads while the game runs. D16_RELEASE (build_release.bat) leaves out every development tool.
#define NOMINMAX
#define ImTextureID ImU64
#include "host.h"
#include "engine_vars.h"
#include "jitter.h"
#include "version.h"
#include <d3d11.h>
#include <GL/gl.h>
#include <wrl/client.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace reshade::api;

namespace {
const d16::Host *g_host = nullptr;
d16::Host g_host_copy{};
std::wstring g_ini;
FILE *g_logfile = nullptr;
#ifdef D16_RELEASE
const wchar_t *g_log_mode = L"w"; // the last run only; a second context in it adds to the file
#else
constexpr wchar_t g_log_mode[] = L"a";
#endif
bool g_hotkeys = true, g_key_down = false;

void log(const char *fmt, ...)
{
	if (!g_logfile) return;
	va_list args; va_start(args, fmt);
	vfprintf(g_logfile, fmt, args); fputc('\n', g_logfile); fflush(g_logfile);
	va_end(args);
}

#include "interop.h"
#include "dlss.h"

// ---- OpenGL functions (read-only queries) -------------------------------------------------------
using GLchar = char;
#define GL_FUNCTIONS(X) \
	X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
	X(void, GetActiveUniform, (GLuint, GLuint, GLsizei, GLsizei *, GLint *, GLenum *, GLchar *)) \
	X(GLint, GetUniformLocation, (GLuint, const GLchar *)) \
	X(void, GetUniformiv, (GLuint, GLint, GLint *)) \
	X(void, GetUniformfv, (GLuint, GLint, GLfloat *)) \
	X(void, GetIntegeri_v, (GLenum, GLuint, GLint *)) \
	X(void, GetInteger64i_v, (GLenum, GLuint, long long *)) \
	X(void, GetTextureLevelParameteriv, (GLuint, GLint, GLenum, GLint *)) \
	X(void, GetActiveUniformBlockiv, (GLuint, GLuint, GLenum, GLint *)) \
	X(void, GetActiveUniformBlockName, (GLuint, GLuint, GLsizei, GLsizei *, GLchar *)) \
	X(void, GetNamedBufferSubData, (GLuint, ptrdiff_t, ptrdiff_t, void *)) \
	X(void, GetNamedBufferParameteriv, (GLuint, GLenum, GLint *)) \
	X(void, GetAttachedShaders, (GLuint, GLsizei, GLsizei *, GLuint *)) \
	X(void, GetShaderiv, (GLuint, GLenum, GLint *)) \
	X(void, GetShaderSource, (GLuint, GLsizei, GLsizei *, GLchar *)) \
	X(void, GetProgramPipelineiv, (GLuint, GLenum, GLint *)) \
	X(void, ActiveTexture, (GLenum))
#define X(ret, name, args) ret (APIENTRY *gl##name##_) args = nullptr;
GL_FUNCTIONS(X)
#undef X
bool g_gl = false;
bool load_gl()
{
	if (g_gl) return true;
	bool all = true;
#define X(ret, name, args) gl##name##_ = reinterpret_cast<decltype(gl##name##_)>(wglGetProcAddress("gl" #name)); \
	if (!gl##name##_) { log("missing gl" #name); all = false; }
	GL_FUNCTIONS(X)
#undef X
	return g_gl = all;
}

// ---- Engine variables: engine_vars.h ----
using namespace d16::engine;

// ---- Frame capture, and what is bound ------------------------------------------------------------------------------
// Written to doomdlss_capture in the game folder. It holds game GLSL: never commit it.
unsigned g_frame = 0, g_draw = 0, g_last_draws = 0;
thread_local uint64_t t_pipe = 0, t_rtv[8] = {}, t_dsv = 0;
thread_local uint32_t t_rtv_count = 0;
thread_local viewport t_vp = {};
thread_local bool t_shifted = false; thread_local unsigned t_shift_frame = 0; thread_local float t_shift_vp[4] = {}; // the viewport as this add-on set it
struct Seen { uint32_t hash[8] = {}; bool source = false; };
#ifndef D16_RELEASE
FILE *g_cap = nullptr, *g_blocks = nullptr;
bool g_request = false;
std::unordered_map<GLuint, Seen> g_programs; // programs met in this capture
std::unordered_set<uint32_t> g_written;
std::wstring capture_dir() { return std::wstring(g_host->dir) + L"\\doomdlss_capture"; }

uint32_t fnv(const char *text, size_t size)
{
	uint32_t hash = 2166136261u;
	for (size_t i = 0; i < size; ++i) hash = (hash ^ uint8_t(text[i])) * 16777619u;
	return hash;
}
void write_source(int stage, uint32_t hash, const std::string &source)
{
	if (!g_written.insert(hash ^ uint32_t(stage)).second) return;
	wchar_t name[MAX_PATH]; swprintf(name, MAX_PATH, L"%s\\%d_%08x.glsl", capture_dir().c_str(), stage, hash);
	if (FILE *f = _wfopen(name, L"wb")) { fwrite(source.data(), 1, source.size(), f); fclose(f); }
}
// The text ReShade saw when the program was linked, or what GL still keeps. A program loaded with
// glProgramBinary has neither.
const Seen &program_info(GLuint program)
{
	const auto it = g_programs.find(program);
	if (it != g_programs.end()) return it->second;
	Seen seen;
	{
		const std::lock_guard lock(g_host->metadata->mutex);
		const auto meta = g_host->metadata->programs.find(t_pipe);
		if (meta != g_host->metadata->programs.end() && GLuint(t_pipe & 0xffffffff) == program)
			for (int s = 1; s < 8; ++s) if (!meta->second.source[s].empty())
			{ seen.hash[s] = meta->second.hash[s]; seen.source = true; write_source(s, seen.hash[s], meta->second.source[s]); }
	}
	if (!seen.source && program)
	{
		GLuint shaders[8]; GLsizei count = 0; glGetAttachedShaders_(program, 8, &count, shaders);
		for (GLsizei i = 0; i < count; ++i)
		{
			GLint type = 0, length = 0; glGetShaderiv_(shaders[i], 0x8B4F, &type); glGetShaderiv_(shaders[i], 0x8B88, &length);
			if (length <= 1) continue;
			std::string text(size_t(length), '\0'); GLsizei got = 0; glGetShaderSource_(shaders[i], length, &got, text.data()); text.resize(size_t(got));
			const int stage = type == 0x8B31 ? 1 : type == 0x8E88 ? 2 : type == 0x8E87 ? 3 : type == 0x8DD9 ? 4 : type == 0x8B30 ? 5 : 6;
			seen.hash[stage] = fnv(text.data(), text.size()); seen.source = true; write_source(stage, seen.hash[stage], text);
		}
	}
	return g_programs.emplace(program, seen).first->second;
}
void log_texture(const char *name, const char *kind, GLint unit, GLint texture)
{
	GLint w = 0, h = 0, d = 0, format = 0;
	if (texture)
	{
		glGetTextureLevelParameteriv_(GLuint(texture), 0, GL_TEXTURE_WIDTH, &w); glGetTextureLevelParameteriv_(GLuint(texture), 0, GL_TEXTURE_HEIGHT, &h);
		glGetTextureLevelParameteriv_(GLuint(texture), 0, 0x8071, &d); glGetTextureLevelParameteriv_(GLuint(texture), 0, 0x1003, &format);
	}
	fprintf(g_cap, "  %s %s unit=%d tex=%d %dx%dx%d internal=0x%x\n", kind, name, unit, texture, w, h, d, format);
}
// Everything a program reads: textures and images with their sizes, plain uniforms, uniform blocks.
// Block contents go to a binary file; the text line gives the offset in it.
void log_inputs(GLuint program)
{
	GLint count = 0; glGetProgramiv_(program, 0x8B86, &count);
	GLint active = 0; glGetIntegerv(0x84E0, &active);
	for (GLint i = 0; i < count; ++i)
	{
		char name[256] = {}; GLint size = 0; GLenum type = 0;
		glGetActiveUniform_(program, GLuint(i), sizeof name, nullptr, &size, &type, name);
		const GLint location = glGetUniformLocation_(program, name);
		if (location < 0) continue; // member of a block
		const bool image = type >= 0x904C && type <= 0x906C;
		GLenum binding = 0;
		switch (type)
		{
		case 0x8B5E: case 0x8B62: case 0x8DCA: case 0x8DD2: binding = 0x8069; break; // 2D
		case 0x8B5F: case 0x8DCB: case 0x8DD3: binding = 0x806A; break; // 3D
		case 0x8B60: case 0x8DC5: case 0x8DCC: case 0x8DD4: binding = 0x8514; break; // cube
		case 0x8DC1: case 0x8DC4: case 0x8DCF: case 0x8DD7: binding = 0x8C1D; break; // 2D array
		case 0x9108: case 0x9109: case 0x910A: binding = 0x9104; break; // 2D multisample
		case 0x900C: case 0x900D: case 0x900E: case 0x900F: binding = 0x900A; break; // cube array
		case 0x8DC2: case 0x8DD0: case 0x8DD8: binding = 0x8C2C; break; // buffer
		}
		if (image)
		{
			GLint unit = 0, texture = 0; glGetUniformiv_(program, location, &unit);
			glGetIntegeri_v_(0x8F3A, GLuint(unit), &texture); log_texture(name, "image", unit, texture);
		}
		else if (binding)
		{
			GLint unit = 0, texture = 0; glGetUniformiv_(program, location, &unit);
			if (unit < 0 || unit > 191) { fprintf(g_cap, "  sampler %s unit=%d (bindless?)\n", name, unit); continue; }
			glActiveTexture_(0x84C0 + GLenum(unit)); glGetIntegerv(binding, &texture);
			log_texture(name, "sampler", unit, binding == 0x8C2C ? 0 : texture);
		}
		else if (type == 0x8B52 || type == 0x1406 || type == 0x8B50 || type == 0x8B51)
			for (GLint e = 0; e < std::min(size, 96); ++e)
			{
				GLfloat v[4] = {}; glGetUniformfv_(program, location + e, v);
				fprintf(g_cap, "  uniform %s+%d = %.9g %.9g %.9g %.9g\n", name, e, v[0], v[1], v[2], v[3]);
			}
		else fprintf(g_cap, "  other %s type=0x%x size=%d\n", name, type, size);
	}
	glActiveTexture_(GLenum(active));
	GLint blocks = 0; glGetProgramiv_(program, 0x8A36, &blocks);
	for (GLint i = 0; i < blocks; ++i)
	{
		char name[256] = {}; GLint slot = 0, wanted = 0, buffer = 0, whole = 0; long long offset = 0;
		glGetActiveUniformBlockName_(program, GLuint(i), sizeof name, nullptr, name);
		glGetActiveUniformBlockiv_(program, GLuint(i), 0x8A3F, &slot); glGetActiveUniformBlockiv_(program, GLuint(i), 0x8A40, &wanted);
		glGetIntegeri_v_(0x8A28, GLuint(slot), &buffer); glGetInteger64i_v_(0x8A29, GLuint(slot), &offset);
		long at = -1; GLint bytes = 0;
		if (buffer && g_blocks)
		{
			glGetNamedBufferParameteriv_(GLuint(buffer), 0x8764, &whole);
			bytes = GLint(std::min<long long>(std::min(wanted, 16384), whole - offset));
			if (bytes > 0)
			{
				std::vector<uint8_t> content(size_t(bytes), 0); glGetNamedBufferSubData_(GLuint(buffer), ptrdiff_t(offset), bytes, content.data());
				at = ftell(g_blocks); fwrite(content.data(), 1, content.size(), g_blocks);
			}
		}
		fprintf(g_cap, "  block %s slot=%d size=%d buffer=%d offset=%lld dump=%ld+%d\n", name, slot, wanted, buffer, offset, at, bytes);
	}
}
void record(command_list *cmd, const char *kind, uint32_t a, uint32_t b, uint32_t c, bool compute)
{
	if (!g_cap) return;
	GLint program = 0, pipeline = 0; glGetIntegerv(0x8B8D, &program);
	if (!program)
	{
		glGetIntegerv(0x825A, &pipeline);
		if (pipeline) glGetProgramPipelineiv_(GLuint(pipeline), compute ? 0x91B9 : 0x8B30, &program);
	}
	const Seen seen = program_info(GLuint(program));
	device *dev = cmd->get_device();
	fprintf(g_cap, "%u %s %u %u %u prog=%d ppo=%d%s vs=%08x fs=%08x cs=%08x vp=%.2f,%.2f,%.0fx%.0f", g_draw++, kind, a, b, c, program, pipeline,
		seen.source ? "" : " NOSOURCE", seen.hash[1], seen.hash[5], seen.hash[6], t_vp.x, t_vp.y, t_vp.width, t_vp.height);
	bool scene = false;
	if (!compute)
	{
		GLint box[4] = {}; glGetIntegerv(0x0C10, box);
		fprintf(g_cap, " sc=%d,%d,%dx%d%s", box[0], box[1], box[2], box[3], glIsEnabled(0x0C11) ? "" : "(off)");
		const auto target = [&](const char *label, uint64_t view)
		{
			if (!view) return;
			const resource r = dev->get_resource_from_view({ view }); const auto d = dev->get_resource_desc(r);
			fprintf(g_cap, " %s=%u:%ux%u:f%u", label, unsigned(r.handle & 0xffffffff), d.texture.width, d.texture.height, unsigned(d.texture.format));
		};
		for (uint32_t i = 0; i < t_rtv_count; ++i) target("rt", t_rtv[i]);
		target("ds", t_dsv);
		scene = a > 6;
	}
	fputc('\n', g_cap);
	// Full-screen passes and compute always; for meshes the first draw of each program.
	static thread_local std::unordered_set<uint64_t> detailed;
	if (g_draw == 1) detailed.clear();
	if (program && (!scene || detailed.insert(uint64_t(program)).second)) log_inputs(GLuint(program));
}
void begin_capture()
{
	if (!load_gl()) return;
	CreateDirectoryW(capture_dir().c_str(), nullptr);
	wchar_t name[MAX_PATH];
	swprintf(name, MAX_PATH, L"%s\\frame_%u.txt", capture_dir().c_str(), g_frame); g_cap = _wfopen(name, L"w");
	swprintf(name, MAX_PATH, L"%s\\frame_%u.blocks", capture_dir().c_str(), g_frame); g_blocks = _wfopen(name, L"wb");
	g_draw = 0; g_programs.clear(); g_written.clear();
	if (g_cap) setvbuf(g_cap, nullptr, _IOFBF, 1 << 20);
}
void end_capture()
{
	if (g_cap) fclose(g_cap);
	if (g_blocks) fclose(g_blocks);
	g_cap = g_blocks = nullptr; g_last_draws = g_draw;
	size_t without = 0; for (const auto &p : g_programs) without += !p.second.source;
	while (glGetError() != GL_NO_ERROR) {} // ours; the queries above can raise them
	log("capture of frame %u: %u draws, %zu programs, %zu without source", g_frame, g_draw, g_programs.size(), without);
}

#else
void record(command_list *, const char *, uint32_t, uint32_t, uint32_t, bool) {}
#endif

// ---- DLAA ---------------------------------------------------------------------------------------
// The TSSAA resolve (fragment shader caf1a65c) reads the HDR scene (samp_tex0), depth (samp_tex4),
// object velocity (samp_tex2), an opaque-only copy (samp_tex3) and the history (samp_tex1). It writes the
// resolved image and a second target for motion blur, so the game's draw stays; its image is replaced
// before the next draw reads it.
constexpr uint32_t kResolveHash = 0xcaf1a65c;
dlss::Engine g_engine;
bool g_dlaa = true, g_f8_down = false, g_interop = false;
float g_sharpness = 0.0f;
int g_supersample = 100; // size of DLSS's picture in percent of the screen's, each way
bool g_game_sharpening = false; // the game's own in the final pass; it brings back the steps DLSS removes
int g_quality = 0; // index into kQualityModes
bool g_sharp_textures = true, g_full_ao = true; // Super Resolution only
bool g_more_jitter = false; // opt-in
bool g_own = false; // the add-on is drawing: ReShade reports those calls too
bool g_pending = false;
dlss::Resolve g_resolve;
uint32_t g_scene_w = 0, g_scene_h = 0; // size of the resolve, kept for the next frame
float g_extra[2] = {}; // this frame's shift
bool g_extra_on = false; unsigned g_extra_draws = 0, g_extra_seen = 0;
bool g_jitter_found = false; float g_jitter[2] = {}; unsigned g_jitter_tries = 0;
unsigned g_resolve_frame = 0, g_no_jitter = 0, g_still = 0; // g_still: frames in a row without jitter from the game
constexpr unsigned kModels[] = { 0, 10, 11, 12, 13 };
constexpr char kModelNames[] = "Default (DLSS decides)\0J\0K\0L\0M\0";
constexpr uint32_t kFullscreenVs = 0xc869a983; // full-screen passes; they read the scene where they draw, so they must not move
constexpr char kSuperNames[] = "Off\0001.25x\0001.5x (smoothest, costs FPS)\0";

int read_int(const wchar_t *key, int fallback) { return GetPrivateProfileIntW(L"DLSS", key, fallback, g_ini.c_str()); }
void write_int(const wchar_t *key, int value) { WritePrivateProfileStringW(L"DLSS", key, std::to_wstring(value).c_str(), g_ini.c_str()); }
void save() { write_int(L"Dlaa", g_dlaa); write_int(L"Quality", g_quality); write_int(L"SharpTextures", g_sharp_textures); write_int(L"FullOcclusion", g_full_ao); write_int(L"MoreJitter", g_more_jitter); write_int(L"SharpHundredths", int(g_sharpness * 100.0f + 0.5f)); write_int(L"Supersample", g_supersample); write_int(L"GameSharpening", g_game_sharpening); write_int(L"Model", int(g_engine.model)); write_int(L"Hotkeys", g_hotkeys); }

struct QualityMode { const char *name; float scale; };
constexpr QualityMode kQualityModes[] = { { "DLAA (100%)", 1.0f }, { "Quality (67%)", 0.667f }, { "Balanced (58%)", 0.58f },
	{ "Performance (50%)", 0.5f }, { "Ultra performance (33%)", 0.333f } };
uint32_t g_render_w = 0, g_render_h = 0; // the scene's viewport, from the draw that gave the jitter
unsigned g_dlss_frame = 0, g_sr_frame = 0; // last frame DLSS wrote an image; last frame it upscaled one

// What the draw handlers need to know about a program, by ReShade pipeline handle.
struct PipeClass { uint32_t vs = 0, fs = 0, cs = 0; int vt_index = -1, vt_component = 0; bool vt_low = true; };
std::unordered_map<uint64_t, PipeClass> g_classes; // render thread only
PipeClass classify()
{
	const auto known = g_classes.find(t_pipe);
	if (known != g_classes.end()) return known->second;
	PipeClass c;
	{
		const std::lock_guard lock(g_host->metadata->mutex);
		const auto it = g_host->metadata->programs.find(t_pipe);
		if (it == g_host->metadata->programs.end()) return c; // not known yet: do not cache
		c.vs = it->second.hash[1]; c.fs = it->second.hash[5]; c.cs = it->second.hash[6];
		// Virtual textures take their detail level from screen derivatives times widthInTexels.
		const std::string &source = it->second.source[5];
		const size_t at = source.find("widthInTexels = _fa_freq");
		if (at != std::string::npos)
		{
			const char *p = source.c_str() + at + strlen("widthInTexels = _fa_freq");
			c.vt_low = *p == 'L';
			const char *open = strchr(p, '['), *dot = strchr(p, '.');
			if (open && dot && dot - open < 8 && dot > open) { c.vt_index = atoi(open + 1); c.vt_component = dot[1] == 'x' ? 0 : dot[1] == 'y' ? 1 : dot[1] == 'z' ? 2 : 3; }
		}
	}
	return g_classes[t_pipe] = c;
}

// Values changed for one draw. The engine does not send a uniform or bind a texture it believes is
// already there, so everything goes back before the next draw or program change.
struct Patch { GLuint program; GLint location; GLfloat old[4]; };
struct Swap { GLint unit; GLuint ours, old; };
std::vector<Patch> g_patches; std::vector<Swap> g_swaps;
// The engine clips the passes after the resolve to the render area with the scissor. The size opened for
// them is one the game never sets, so a rectangle the game sends in between is recognised and kept.
bool g_scissor_open = false; GLint g_scissor_old[4] = {}, g_scissor_ours[4] = {};
void open_scissor(GLint w, GLint h)
{
	if (g_scissor_open) return;
	glGetIntegerv(0x0C10, g_scissor_old);
	const GLint ours[4] = { 0, 0, w + 7, h + 7 }; memcpy(g_scissor_ours, ours, sizeof ours);
	g_own = true; interop::glScissorIndexed(0, 0, 0, ours[2], ours[3]); g_own = false;
	g_scissor_open = true;
}
// The occlusion pass drawn into a texture of the add-on. As with the scissor, the viewport is one the game
// never sets; the pass only looks at pixel positions, so the extra size changes nothing.
bool g_ao_open = false; GLuint g_ao_fbo = 0; GLint g_ao_old_fbo = 0; GLfloat g_ao_old_vp[4] = {}, g_ao_vp[4] = {};
void close_ao()
{
	if (!g_ao_open) return;
	g_ao_open = false;
	GLint fbo = 0; GLfloat vp[4] = {}; glGetIntegerv(0x8CA6, &fbo); interop::glGetFloati_v(0x0BA2, 0, vp);
	g_own = true;
	if (GLuint(fbo) == g_ao_fbo) interop::glBindFramebuffer(0x8CA9, GLuint(g_ao_old_fbo));
	if (!memcmp(vp, g_ao_vp, sizeof vp)) interop::glViewportIndexedf(0, g_ao_old_vp[0], g_ao_old_vp[1], g_ao_old_vp[2], g_ao_old_vp[3]);
	g_own = false;
}
void restore_draw()
{
	close_ao();
	if (g_scissor_open)
	{
		GLint now[4] = {}; glGetIntegerv(0x0C10, now); g_scissor_open = false;
		if (!memcmp(now, g_scissor_ours, sizeof now)) { g_own = true; interop::glScissorIndexed(0, g_scissor_old[0], g_scissor_old[1], g_scissor_old[2], g_scissor_old[3]); g_own = false; }
	}
	if (g_patches.empty() && g_swaps.empty()) return;
	g_own = true;
	for (const Patch &p : g_patches) interop::glProgramUniform4fv(p.program, p.location, 1, p.old);
	g_patches.clear();
	if (!g_swaps.empty())
	{
		GLint active = 0; glGetIntegerv(0x84E0, &active);
		for (const Swap &s : g_swaps)
		{
			GLint now = 0; interop::glActiveTexture(0x84C0 + GLenum(s.unit)); glGetIntegerv(GL_TEXTURE_BINDING_2D, &now);
			if (GLuint(now) == s.ours) glBindTexture(GL_TEXTURE_2D, s.old); // else the game bound something itself
		}
		interop::glActiveTexture(GLenum(active)); g_swaps.clear();
	}
	g_own = false;
}
void patch(GLuint program, const char *array, int index, const float *factor_or_value, unsigned mask, bool multiply)
{
	const GLint base = glGetUniformLocation_(program, array);
	if (base < 0) return;
	Patch p{ program, base + index, {} };
	glGetUniformfv_(program, p.location, p.old);
	GLfloat now[4];
	for (int i = 0; i < 4; ++i) now[i] = !(mask & (1u << i)) ? p.old[i] : multiply ? p.old[i] * factor_or_value[i] : factor_or_value[i];
	g_own = true; interop::glProgramUniform4fv(program, p.location, 1, now); g_own = false;
	g_patches.push_back(p);
}
std::unordered_set<GLuint> g_filtered; // own textures that already have the filtering of the one they replace
void swap_texture(GLuint program, const char *name, GLuint ours)
{
	const GLint location = glGetUniformLocation_(program, name);
	if (location < 0 || !ours) return;
	GLint unit = -1, active = 0, old = 0; glGetUniformiv_(program, location, &unit);
	if (unit < 0 || unit > 191) return;
	g_own = true;
	glGetIntegerv(0x84E0, &active); interop::glActiveTexture(0x84C0 + GLenum(unit));
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &old);
	constexpr GLenum kFilter[] = { GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T };
	const bool filter = old && g_filtered.insert(ours).second; GLint values[4] = {};
	if (filter) for (int i = 0; i < 4; ++i) glGetTexParameteriv(GL_TEXTURE_2D, kFilter[i], &values[i]);
	glBindTexture(GL_TEXTURE_2D, ours);
	if (filter) for (int i = 0; i < 4; ++i) glTexParameteri(GL_TEXTURE_2D, kFilter[i], values[i]);
	interop::glActiveTexture(GLenum(active));
	g_own = false;
	g_swaps.push_back({ unit, ours, GLuint(old) });
}
struct OwnTexture { GLuint tex = 0; GLint w = 0, h = 0; GLenum format = 0; unsigned frame = 0; GLuint source = 0; };
OwnTexture g_full, g_speed, g_tiles, g_flares, g_mapping, g_ao, g_ao_depth;
unsigned g_ao_frame = 0; // frame in which g_ao was drawn
bool own_texture(OwnTexture &t, GLint w, GLint h, GLenum format)
{
	if (t.tex && t.w == w && t.h == h && t.format == format) return true;
	if (t.tex) glDeleteTextures(1, &t.tex);
	t = {}; interop::glCreateTextures(GL_TEXTURE_2D, 1, &t.tex);
	if (!t.tex) return false;
	g_filtered.erase(t.tex);
	interop::glTextureStorage2D(t.tex, 1, format, w, h); t.w = w; t.h = h; t.format = format;
	return true;
}
void free_textures() {
	for (OwnTexture *t : { &g_full, &g_speed, &g_tiles, &g_flares, &g_mapping, &g_ao, &g_ao_depth }) { if (t->tex) glDeleteTextures(1, &t->tex); *t = {}; }
	if (g_ao_fbo) interop::glDeleteFramebuffers(1, &g_ao_fbo);
	g_ao_fbo = 0; g_filtered.clear();
}

// The jitter from a world draw's model-view-projection rows. Without it the x and y rows are
// perpendicular to the w row (the view direction); with it each has jitter times the w row added.
// Rows start at vector 0 or 1, by shader. Everything that is not a plain perspective matrix of an
// unscaled object is rejected.
void find_jitter(command_list *cmd)
{
	if (g_jitter_found || !g_scene_w || g_jitter_tries > 200) return;
	if (t_vp.x != 0 || t_vp.y != 0 || !t_dsv || t_vp.width > g_scene_w + 0.5f || t_vp.width < g_scene_w * 0.3f) return;
	if (std::abs(t_vp.width / g_scene_w - t_vp.height / g_scene_h) > 0.01f) return;
	const auto depth = cmd->get_device()->get_resource_desc(cmd->get_device()->get_resource_from_view({ t_dsv }));
	if (depth.texture.width != g_scene_w || depth.texture.height != g_scene_h) return; // shadow maps
	GLint program = 0; glGetIntegerv(0x8B8D, &program);
	if (!program) return;
	const GLint location = glGetUniformLocation_(GLuint(program), "_va_freqHigh[0]");
	if (location < 0 || glGetUniformLocation_(GLuint(program), "_va_freqHigh[3]") != location + 3) return;
	const int count = glGetUniformLocation_(GLuint(program), "_va_freqHigh[4]") == location + 4 ? 5 : 4;
	++g_jitter_tries;
	float v[5][4] = {};
	for (int i = 0; i < count; ++i) glGetUniformfv_(GLuint(program), location + i, v[i]);
	const auto dot = [](const float *a, const float *b) { return double(a[0]) * b[0] + double(a[1]) * b[1] + double(a[2]) * b[2]; };
	for (int first = 0; first + 4 <= count; ++first)
	{
		const float *x = v[first], *y = v[first + 1], *z = v[first + 2], *w = v[first + 3];
		const double ww = dot(w, w), xx = dot(x, x), yy = dot(y, y), zz = dot(z, z), zw = dot(z, w);
		if (ww < 0.98 || ww > 1.02 || xx < 0.05 || yy < 0.05 || zz < 0.5) continue;
		if (std::abs(zw * zw - zz * ww) > 1e-3 * zz * ww) continue; // z and w rows are parallel
		const double jx = dot(x, w) / ww, jy = dot(y, w) / ww;
		if (std::abs(dot(x, y) - jx * jy * ww) > 2e-3 * std::sqrt(xx * yy)) continue;
		const double px = jx * t_vp.width * 0.5, py = jy * t_vp.height * 0.5; // render pixels
		if (std::abs(px) > 1.0 || std::abs(py) > 1.0) continue;
		g_jitter[0] = float(px); g_jitter[1] = float(py); g_jitter_found = true;
		g_render_w = uint32_t(t_vp.width + 0.5f); g_render_h = uint32_t(t_vp.height + 0.5f);
		return;
	}
}
GLuint bound_texture(GLuint program, const char *name)
{
	const GLint location = glGetUniformLocation_(program, name);
	if (location < 0) return 0;
	GLint unit = -1, active = 0, texture = 0; glGetUniformiv_(program, location, &unit);
	if (unit < 0 || unit > 191) return 0;
	glGetIntegerv(0x84E0, &active);
	glActiveTexture_(0x84C0 + GLenum(unit)); glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture); glActiveTexture_(GLenum(active));
	return GLuint(texture);
}
// Before the resolve draws: note its inputs and where it writes.
void note_resolve(command_list *cmd)
{
	if (classify().fs != kResolveHash || !t_rtv_count || !t_rtv[0]) return;
	device *dev = cmd->get_device();
	const resource dest = dev->get_resource_from_view({ t_rtv[0] }); const auto desc = dev->get_resource_desc(dest);
	g_scene_w = desc.texture.width; g_scene_h = desc.texture.height; g_resolve_frame = g_frame;
	if (!g_dlaa) return;
	if (!g_jitter_found) { if (g_no_jitter++ % 600 == 1) log("no jitter found in frame %u after %u draws", g_frame, g_jitter_tries); return; }
	GLint program = 0; glGetIntegerv(0x8B8D, &program);
	dlss::Resolve &in = g_resolve; in = {};
	in.color = bound_texture(GLuint(program), "samp_tex0"); in.velocity = bound_texture(GLuint(program), "samp_tex2"); in.depth = bound_texture(GLuint(program), "samp_tex4");
	in.dest = GLuint(dest.handle & 0xffffffff); in.width = g_render_w; in.height = g_render_h; in.out_width = g_scene_w; in.out_height = g_scene_h;
	in.jitter[0] = g_jitter[0]; in.jitter[1] = g_jitter[1];
	g_still = jitter::count_still(g_still, g_jitter);
	if (g_still == 2) log("the game has no jitter (TAA): the add-on supplies it");
	if (g_extra_draws) { in.jitter[0] += g_extra[0]; in.jitter[1] += g_extra[1]; }
	const GLint high = glGetUniformLocation_(GLuint(program), "_fa_freqHigh[0]"), low = glGetUniformLocation_(GLuint(program), "_fa_freqLow[0]");
	if (!in.color || !in.velocity || !in.depth || !in.dest || high < 0 || low < 0) return;
	for (int i = 0; i < 4; ++i) glGetUniformfv_(GLuint(program), high + i, in.high[i]);
	for (int i = 0; i < 7; ++i) glGetUniformfv_(GLuint(program), low + i, in.low[i]);
	// _fa_freqLow[3].xy is the fraction this frame was really rendered at.
	if (std::abs(in.low[3][0] * g_scene_w - g_render_w) > 2.0f || std::abs(in.low[3][1] * g_scene_h - g_render_h) > 2.0f)
	{ static unsigned said = 0; if (said++ % 600 == 0) log("render size %ux%u does not match fraction %.4f %.4f", g_render_w, g_render_h, in.low[3][0], in.low[3][1]); return; }
	g_pending = true;
}
int log_fault(EXCEPTION_POINTERS *info)
{
	HMODULE module = nullptr; wchar_t name[MAX_PATH] = L"?";
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(info->ExceptionRecord->ExceptionAddress), &module);
	if (module) GetModuleFileNameW(module, name, MAX_PATH);
	log("FAULT code=%08lx offset=0x%llx module=%ls", info->ExceptionRecord->ExceptionCode,
		(unsigned long long)(reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress) - reinterpret_cast<uintptr_t>(module)), name);
	return EXCEPTION_EXECUTE_HANDLER;
}
bool guarded_run()
{
	__try
	{
		if (!g_engine.ready && !g_engine.failed) g_engine.init(g_host->dir, log);
		g_engine.supersample = g_supersample / 100.0f;
		return g_engine.run(g_resolve, g_frame, g_sharpness);
	}
	__except (log_fault(GetExceptionInformation())) { g_engine.failed = true; return false; }
}
// With a capture: the pictures of that frame and the next as raw files (rows bottom-up), to check motion,
// jitter and the result outside the game.
#ifdef D16_RELEASE
constexpr int g_dump_left = 0;
GLuint g_dump_ao = 0;
#else
int g_dump_left = 0;
GLuint g_dump_normals = 0, g_dump_ao = 0; // what the occlusion pass and its reader used this frame
void write_raw(const wchar_t *name, const void *data, size_t size)
{
	wchar_t path[MAX_PATH]; swprintf(path, MAX_PATH, L"%s\\img_%u_%s.raw", capture_dir().c_str(), g_frame, name);
	if (FILE *f = _wfopen(path, L"wb")) { fwrite(data, 1, size, f); fclose(f); }
}
void dump_texture(const wchar_t *name, GLuint texture, GLenum format, GLenum type, size_t pixel)
{
	GLint w = 0, h = 0, pack = 0, alignment = 0;
	glGetTextureLevelParameteriv_(texture, 0, GL_TEXTURE_WIDTH, &w); glGetTextureLevelParameteriv_(texture, 0, GL_TEXTURE_HEIGHT, &h);
	if (w <= 0 || h <= 0) return;
	std::vector<uint8_t> data(size_t(w) * h * pixel);
	glGetIntegerv(0x88ED, &pack); glGetIntegerv(0x0D05, &alignment);
	if (pack) interop::glBindBuffer(0x88EB, 0);
	glPixelStorei(0x0D05, 1);
	interop::glGetTextureImage(texture, 0, format, type, GLsizei(data.size()), data.data());
	glPixelStorei(0x0D05, alignment); if (pack) interop::glBindBuffer(0x88EB, GLuint(pack));
	write_raw(name, data.data(), data.size());
	log("image %u %ls %dx%d", g_frame, name, w, h);
}
void dump_dlss(GLuint dest)
{
	HANDLE objects[3] = { g_engine.color.object, g_engine.depth.object, g_engine.motion.object };
	if (interop::wglDXLockObjectsNV(g_engine.gl_device, 3, objects))
	{
		dump_texture(L"color_rgba16f", g_engine.color.gl, GL_RGBA, 0x140B, 8);
		dump_texture(L"depth_r32f", g_engine.depth.gl, GL_RED, GL_FLOAT, 4);
		dump_texture(L"motion_rg16f", g_engine.motion.gl, 0x8227, 0x140B, 4);
		interop::wglDXUnlockObjectsNV(g_engine.gl_device, 3, objects);
	}
	dump_texture(L"output_rgba16f", dest, GL_RGBA, 0x140B, 8);
	if (g_dump_normals) dump_texture(L"normals_rg16f", g_dump_normals, 0x8227, 0x140B, 4);
	if (g_dump_ao) dump_texture(L"ao_r8", g_dump_ao, GL_RED, GL_UNSIGNED_BYTE, 1);
	g_dump_normals = g_dump_ao = 0;
	log("image %u jitter %.6f %.6f", g_frame, g_resolve.jitter[0], g_resolve.jitter[1]);
}
void dump_screen()
{
	GLint viewport_size[4] = {}, read = 0, buffer = 0, pack = 0, alignment = 0; RECT r{};
	const HWND window = WindowFromDC(wglGetCurrentDC()); GetClientRect(window, &r);
	const GLsizei w = r.right, h = r.bottom; (void)viewport_size;
	if (w <= 0 || h <= 0) return;
	std::vector<uint8_t> data(size_t(w) * h * 4);
	glGetIntegerv(0x8CAA, &read); interop::glBindFramebuffer(0x8CA8, 0); glGetIntegerv(0x0C02, &buffer);
	glGetIntegerv(0x88ED, &pack); glGetIntegerv(0x0D05, &alignment);
	if (pack) interop::glBindBuffer(0x88EB, 0);
	glReadBuffer(GL_BACK); glPixelStorei(0x0D05, 1);
	glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
	glPixelStorei(0x0D05, alignment); glReadBuffer(GLenum(buffer)); if (pack) interop::glBindBuffer(0x88EB, GLuint(pack));
	interop::glBindFramebuffer(0x8CA8, GLuint(read));
	write_raw(L"screen_rgba8", data.data(), data.size()); log("image %u screen_rgba8 %dx%d", g_frame, w, h);
}

#endif
// Called at the start of every draw and dispatch: the resolve has drawn, nothing has read it yet.
void finish_resolve()
{
	if (!g_pending) return;
	g_pending = false;
	if (g_engine.failed) return;
	if (!g_interop && !(g_interop = interop::load_functions(log))) { g_engine.failed = true; return; }
	// With a scaled scene the game's resolved image stays as it is: next frame's reflections read it at the
	// render fraction. The full-size image goes to a texture of the add-on, for the passes that follow.
	const bool scaled = g_resolve.width != g_resolve.out_width;
	const GLuint game_dest = g_resolve.dest;
	g_own = true;
	if (scaled) { if (!own_texture(g_full, GLint(g_resolve.out_width), GLint(g_resolve.out_height), 0x881A /* RGBA16F */)) { g_own = false; return; } g_resolve.dest = g_full.tex; }
	const bool done = guarded_run();
#ifndef D16_RELEASE
	if (done && g_dump_left > 0) dump_dlss(g_resolve.dest);
#endif
	g_own = false;
	g_resolve.dest = game_dest;
	if (!done) return;
	g_dlss_frame = g_frame;
	if (scaled) { if (g_sr_frame + 1 != g_frame) log("super resolution from frame %u, %ux%u", g_frame, g_resolve.width, g_resolve.height); g_sr_frame = g_frame; }
}
// A full-layout copy of a texture that a scaled pass filled only in its lower-left, once a frame.
GLuint stretched(OwnTexture &t, GLuint source, GLenum format, float x, float y, bool whole = false)
{
	if (!source) return 0;
	if (t.tex && t.frame == g_frame && t.source == source) return t.tex;
	GLint w = 0, h = 0; glGetTextureLevelParameteriv_(source, 0, GL_TEXTURE_WIDTH, &w); glGetTextureLevelParameteriv_(source, 0, GL_TEXTURE_HEIGHT, &h);
	const float scale[4] = { x, y, 1, 1 }, fraction[2] = { whole ? 1.0f : g_resolve.low[3][0], whole ? 1.0f : g_resolve.low[3][1] };
	g_own = true;
	const bool ok = w > 0 && h > 0 && own_texture(t, w, h, format) && g_engine.stretch(source, t.tex, UINT(w), UINT(h), fraction, scale);
	g_own = false;
	if (!ok) return 0;
	t.frame = g_frame; t.source = source;
	return t.tex;
}
// The passes after the resolve draw at full size but read only the render fraction of the image. Give
// them the upscaled image and tell them the fraction is 1.
std::vector<GLuint> g_full_images; // game textures that hold a full-size image this frame
void patch_post(uint32_t fs)
{
	constexpr float kOne[4] = { 1, 1, 1, 1 };
	GLint current = 0; glGetIntegerv(0x8B8D, &current);
	const GLuint program = GLuint(current);
	const float fx = g_resolve.low[3][0], fy = g_resolve.low[3][1], full_w = float(g_resolve.out_width), full_h = float(g_resolve.out_height);
	const GLuint color = bound_texture(program, "samp_tex0");
	const bool resolved = color && color == g_resolve.dest;
	if (fs == 0x841ad6cf || fs == 0x589a8f6d || fs == 0xefba39ba) open_scissor(GLint(g_resolve.out_width), GLint(g_resolve.out_height));
	switch (fs)
	{
	case 0x841ad6cf: // motion blur, two passes
	{
		const float limit[4] = { 1.0f - 0.5f / full_w, 1.0f - 0.5f / full_h, 0, 0 };
		patch(program, "_fa_freqHigh[0]", 2, limit, 3, false);
		// Velocities are in units of the scaled image: 1 / speed and the tiles' largest velocity.
		const GLuint speed = stretched(g_speed, bound_texture(program, "samp_tex1"), 0x822F, fx, 1.0f);
		const GLuint tiles = stretched(g_tiles, bound_texture(program, "samp_tex2"), 0x822F, 1.0f / fx, 1.0f / fy);
		swap_texture(program, "samp_tex1", speed); swap_texture(program, "samp_tex2", tiles);
		if (resolved) swap_texture(program, "samp_tex0", g_full.tex);
		if (t_rtv_count) g_full_images.push_back(GLuint(t_rtv[0] & 0xffffffff));
		break;
	}
	case 0x6c25974c: // downsample: only the first one reads the full-size image
		if (!resolved && std::find(g_full_images.begin(), g_full_images.end(), color) == g_full_images.end()) break;
		patch(program, "_fa_freqLow[0]", 0, kOne, 15, false);
		if (resolved) swap_texture(program, "samp_tex0", g_full.tex);
		break;
	case 0x589a8f6d: // colour grade
	{
		patch(program, "_fa_freqLow[0]", 0, kOne, 15, false);
		const GLuint flares = stretched(g_flares, bound_texture(program, "samp_tex3"), 0x881A, 1.0f, 1.0f);
		swap_texture(program, "samp_tex3", flares);
		if (resolved) swap_texture(program, "samp_tex0", g_full.tex);
		break;
	}
	case 0xefba39ba: // to the back buffer, with the UI
	{
		const float texel[4] = { 0, 0, 1.0f / full_w, 1.0f / full_h };
		patch(program, "_fa_freqHigh[0]", 0, texel, 12, false);
		patch(program, "_fa_freqLow[0]", 0, kOne, g_game_sharpening ? 3 : 11, false); // w: sharpening, 1 is none
		break;
	}
	default:
		if (resolved) // for example depth of field, not seen in a capture yet
		{
			static std::unordered_set<uint32_t> said;
			if (said.insert(fs).second) log("pass %08x reads the resolved image and is not handled in super resolution", fs);
		}
	}
}
// TAA (1TX) has no jitter of its own: every draw into the scene's depth buffer is moved through the viewport.
// TSSAA has 8 positions. The option adds small steps inside their cell (multiples of 1/9 pixel across, 1/8 up).
// DLSS is told the sum. The steps stay small on purpose: larger ones, or DLSS's usual 64 positions, make thin
// lines worse while the camera moves slowly.
void next_extra() // at the start of a frame, before anything is drawn
{
	g_extra_seen = g_extra_draws; g_extra_draws = 0; g_extra[0] = g_extra[1] = 0;
	g_extra_on = (g_more_jitter || g_still > 1) && g_dlaa && !g_engine.failed && g_dlss_frame && g_dlss_frame + 1 == g_frame && g_render_w;
	if (!g_extra_on) return;
	jitter::shift(g_frame, g_still > 1, g_more_jitter, g_extra);
}
// The HUD draws at the scene's size too, but into a depth buffer of its own.
bool scene_depth(command_list *cmd)
{
	thread_local uint64_t view = 0, resource = 0;
	if (view != t_dsv) { view = t_dsv; resource = view ? cmd->get_device()->get_resource_from_view({ view }).handle & 0xffffffff : 0; }
	return resource && resource == g_resolve.depth;
}
void shift_draw(command_list *cmd, bool fullscreen)
{
	const bool want = g_extra_on && !fullscreen && g_dlss_frame != g_frame && t_vp.x == 0 && t_vp.y == 0 &&
		std::abs(t_vp.width - float(g_render_w)) < 0.5f && std::abs(t_vp.height - float(g_render_h)) < 0.5f && scene_depth(cmd);
	if (want) ++g_extra_draws;
	if (want == t_shifted && (!want || t_shift_frame == g_frame)) return;
	g_own = true;
	if (want)
	{
		interop::glViewportIndexedf(0, g_extra[0], g_extra[1], t_vp.width, t_vp.height);
		interop::glGetFloati_v(0x0BA2, 0, t_shift_vp);
	}
	else
	{
		// Only if the shifted one is still there: the game may have set its own.
		GLfloat now[4] = {}; interop::glGetFloati_v(0x0BA2, 0, now);
		if (!memcmp(now, t_shift_vp, sizeof now)) interop::glViewportIndexedf(0, t_vp.x, t_vp.y, t_vp.width, t_vp.height);
	}
	g_own = false;
	t_shifted = want; t_shift_frame = g_frame;
}

// The engine draws ambient occlusion at half the render size, so small creases vanish at low scales. In
// Super Resolution it is drawn at the render size into a texture of the add-on, for the one pass that
// reads it (kAoReaderHash). The pass takes its position from gl_FragCoord and the texel size alone.
constexpr uint32_t kAoHash = 0xcd0bfb84, kAoReaderHash = 0x3b08261d;
void redirect_ao(GLuint program)
{
	const GLint w = GLint(g_scene_w), h = GLint(g_scene_h);
	if (!program || !own_texture(g_ao, w, h, 0x8229 /* R8 */)) return;
	const GLuint depth = bound_texture(program, "samp_viewdepthmap");
	bool rays = false;
	if (depth && own_texture(g_ao_depth, w, h, 0x822E /* R32F */))
	{
		float projection[4] = {}; const GLint low = glGetUniformLocation_(program, "_fa_freqLow[0]");
		if (low >= 0) glGetUniformfv_(program, low, projection);
		const float values[4] = { projection[2], projection[3], float(g_render_w) / g_scene_w, 0 };
		g_own = true; rays = low >= 0 && projection[3] != 0 && g_engine.ao_depth(depth, g_ao_depth.tex, g_render_w, g_render_h, values); g_own = false;
	}
	if (rays) { swap_texture(program, "samp_tex1", g_ao_depth.tex); swap_texture(program, "samp_tex2", g_ao_depth.tex); }
	static bool said = false; if (!said) { said = true; log("occlusion rays use %s depth", rays ? "render-size" : "the game's reduced"); }
	g_own = true;
	if (!g_ao_fbo) interop::glCreateFramebuffers(1, &g_ao_fbo);
	interop::glNamedFramebufferTexture(g_ao_fbo, 0x8CE0, g_ao.tex, 0);
	glGetIntegerv(0x8CA6, &g_ao_old_fbo); interop::glGetFloati_v(0x0BA2, 0, g_ao_old_vp);
	const GLfloat vp[4] = { 0, 0, float(w + 8), float(h + 8) }; memcpy(g_ao_vp, vp, sizeof vp);
	interop::glBindFramebuffer(0x8CA9, g_ao_fbo); interop::glViewportIndexedf(0, vp[0], vp[1], vp[2], vp[3]);
	g_own = false;
	g_ao_open = true;
	open_scissor(w, h);
	const float texel[4] = { 0, 0, 1.0f / w, 1.0f / h };
	patch(program, "_fa_freqHigh[0]", 0, texel, 12, false); patch(program, "_fa_freqHigh[0]", 3, texel, 12, false);
	g_ao_frame = g_frame;
}
void use_ao()
{
	if ((g_ao_frame != g_frame && g_dump_left <= 0) || classify().cs != kAoReaderHash) return;
	GLint program = 0; glGetIntegerv(0x8B8D, &program);
	if (g_ao_frame != g_frame) { g_dump_ao = program ? bound_texture(GLuint(program), "samp_tex4") : 0; return; }
	if (!program) return;
	// Its noise stays in, as at full scale: it changes every frame and DLSS averages it. Filtering it here
	// took a fifth of the fine contrast away.
	swap_texture(GLuint(program), "samp_tex4", g_ao.tex);
	if (g_dump_left > 0) g_dump_ao = g_ao.tex;
	static bool said = false; if (!said) { said = true; log("ambient occlusion at %ux%u, used %d", g_render_w, g_render_h, !g_swaps.empty()); }
}
#ifndef D16_RELEASE
void log_page_filter(GLuint program)
{
	static bool said = false; if (said) return;
	const GLint location = glGetUniformLocation_(program, "samp_vmtrphysicalpagesmaparray0"); if (location < 0) return;
	said = true;
	GLint unit = 0, active = 0, sampler = 0, v[4] = {}; glGetUniformiv_(program, location, &unit);
	g_own = true; glGetIntegerv(0x84E0, &active); interop::glActiveTexture(0x84C0 + GLenum(unit));
	glGetIntegerv(0x8919, &sampler);
	constexpr GLenum kNames[] = { GL_TEXTURE_MIN_FILTER, 0x84FE, 0x813D, 0x82DF };
	for (int i = 0; i < 4; ++i) glGetTexParameteriv(0x8C1A, kNames[i], &v[i]);
	interop::glActiveTexture(GLenum(active)); g_own = false;
	log("texture pages: sampler %d min filter 0x%x anisotropy %d max level %d levels %d", sampler, v[0], v[1], v[2], v[3]);
}
#endif
void before_draw(command_list *cmd)
{
	restore_draw(); finish_resolve();
	if (!load_gl()) return;
	const PipeClass c = classify();
	shift_draw(cmd, c.vs == kFullscreenVs); find_jitter(cmd); note_resolve(cmd);
	if (g_sr_frame == g_frame) { patch_post(c.fs); return; }
	if (c.fs == 0xefba39ba && !g_game_sharpening && g_dlaa && g_engine.evaluations && g_engine.last_eval + 2 >= g_frame)
	{
		constexpr float kOne[4] = { 1, 1, 1, 1 };
		GLint program = 0; glGetIntegerv(0x8B8D, &program); patch(GLuint(program), "_fa_freqLow[0]", 0, kOne, 8, false);
		static bool said = false; if (!said) { said = true; log("the game's sharpening is off in the final pass, was %.2f", g_patches.empty() ? 0.0f : g_patches.back().old[3]); }
		return;
	}
	// Texture detail for the output size: scale what the shader derives its detail level from. Last frame's
	// fraction is close enough; the check on the viewport keeps full-size and shadow draws out.
	const bool scaled = g_interop && g_sr_frame + 2 > g_frame && g_render_w < g_scene_w;
#ifndef D16_RELEASE
	if (g_dump_left > 0 && c.fs == kAoHash)
	{
		GLint program = 0; glGetIntegerv(0x8B8D, &program); g_dump_normals = program ? bound_texture(GLuint(program), "samp_tex0") : 0;
	}
#endif
	if (scaled && g_full_ao && c.fs == kAoHash)
	{
		GLint program = 0; glGetIntegerv(0x8B8D, &program); redirect_ao(GLuint(program));
		return;
	}
	if (c.vt_index >= 0 && scaled && std::abs(t_vp.width - float(g_render_w)) < 0.5f)
	{
		GLint program = 0; glGetIntegerv(0x8B8D, &program);
		const float f = float(g_render_w) / g_scene_w, factor[4] = { f, f, f, f };
		if (!program) return;
		patch(GLuint(program), c.vt_low ? "_fa_freqLow[0]" : "_fa_freqHigh[0]", c.vt_index, factor, 1u << c.vt_component, true);
		// The page is then right, but it is filtered over the derivatives of the small image, which averages
		// its detail away. The y of this table multiplies them, and nothing else uses it.
		if (g_sharp_textures)
		{
#ifndef D16_RELEASE
			log_page_filter(GLuint(program));
#endif
			swap_texture(GLuint(program), "samp_vmtrphysicalmappingsmap", stretched(g_mapping, bound_texture(GLuint(program), "samp_vmtrphysicalmappingsmap"), 0x8814 /* RGBA32F */, 1.0f, f, true));
		}
	}
}

// ---- Events -------------------------------------------------------------------------------------
void bind_pipeline(command_list *, pipeline_stage stages, pipeline handle)
{
	if (g_own) return;
	restore_draw();
	constexpr uint32_t shaders = uint32_t(pipeline_stage::vertex_shader) | uint32_t(pipeline_stage::pixel_shader) | uint32_t(pipeline_stage::compute_shader);
	if (uint32_t(stages) & shaders) t_pipe = handle.handle; // vertex arrays bind as pipelines too
}
void bind_viewports(command_list *, uint32_t first, uint32_t count, const viewport *vp) { if (!g_own && count && first == 0) { t_vp = vp[0]; t_shifted = false; } }
void bind_targets(command_list *, uint32_t count, const resource_view *rtvs, resource_view dsv)
{
	if (g_own) return;
	t_rtv_count = std::min(count, 8u);
	for (uint32_t i = 0; i < t_rtv_count; ++i) t_rtv[i] = rtvs[i].handle;
	t_dsv = dsv.handle;
}
bool draw(command_list *cmd, uint32_t count, uint32_t instances, uint32_t first, uint32_t) { if (g_own) return false; before_draw(cmd); record(cmd, "draw", count, instances, first, false); return false; }
bool draw_indexed(command_list *cmd, uint32_t count, uint32_t instances, uint32_t first, int32_t, uint32_t) { if (g_own) return false; before_draw(cmd); record(cmd, "indexed", count, instances, first, false); return false; }
// The game sent a value itself: ours is gone, and the old one must not come back over it. The program
// is the patched one, because a program change restores everything first.
void push_constants(command_list *, shader_stage, pipeline_layout, uint32_t, uint32_t first, uint32_t count, const void *)
{
	if (g_own || g_patches.empty()) return;
	std::erase_if(g_patches, [&](const Patch &p) { const uint32_t at = uint32_t(p.location) * 4; return first < at + 4 && at < first + count; });
}
bool dispatch(command_list *cmd, uint32_t x, uint32_t y, uint32_t z) { if (g_own) return false; restore_draw(); finish_resolve(); if (load_gl()) use_ao(); record(cmd, "dispatch", x, y, z, true); return false; }
bool indirect(command_list *cmd, indirect_command type, resource, uint64_t, uint32_t count, uint32_t stride)
{
	if (g_own) return false;
	restore_draw(); finish_resolve();
	const bool compute = type == indirect_command::dispatch;
	if (!compute && load_gl()) shift_draw(cmd, false);
	record(cmd, compute ? "dispatch-indirect" : "draw-indirect", compute ? count : 1000 + count, stride, uint32_t(type), compute); return false;
}
void present(effect_runtime *runtime)
{
	restore_draw(); g_full_images.clear();
#ifndef D16_RELEASE
	if (g_dump_left > 0) { if (g_interop) { g_own = true; dump_screen(); g_own = false; } --g_dump_left; }
	if (g_cap) end_capture();
#endif
	++g_frame; g_pending = false; g_jitter_found = false; g_jitter_tries = 0;
	// Scale only while DLSS is really resolving frames, so a wrong anti-aliasing mode does not leave a blurry picture.
	apply_scale(g_dlaa && !g_engine.failed && g_dlss_frame && g_frame - g_dlss_frame < 600 ? kQualityModes[g_quality].scale : 1.0f);
	next_extra();
#ifndef D16_RELEASE
	const bool down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
	if (down && !g_key_down && g_hotkeys && GetForegroundWindow() == static_cast<HWND>(runtime->get_hwnd())) g_request = true;
	g_key_down = down;
	if (g_request) { g_request = false; begin_capture(); g_dump_left = 2; }
#endif
	const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
	if (f8 && !g_f8_down && g_hotkeys && GetForegroundWindow() == static_cast<HWND>(runtime->get_hwnd())) { g_dlaa = !g_dlaa; save(); log("DLAA %s", g_dlaa ? "on" : "off"); }
	g_f8_down = f8;
}
void overlay(effect_runtime *)
{
	ImGui::TextUnformatted("Renderer: OpenGL");
	bool changed = ImGui::Checkbox("DLSS / DLAA (F8)", &g_dlaa);
	if (g_rs_enable && g_rs_x && g_rs_y)
	{
		std::string modes; for (const auto &mode : kQualityModes) modes += std::string(mode.name) + '\0';
		changed |= ImGui::Combo("Mode", &g_quality, modes.c_str());
		if (g_quality)
		{
			changed |= ImGui::Checkbox("Sharp textures in Super Resolution", &g_sharp_textures);
			changed |= ImGui::Checkbox("Finer ambient occlusion in Super Resolution", &g_full_ao);
		}
	}
	else ImGui::TextUnformatted("Super Resolution: engine render scale not found.");
	int model = 0;
	for (int i = 0; i < int(std::size(kModels)); ++i) if (kModels[i] == g_engine.model) model = i;
	if (ImGui::Combo("DLSS model", &model, kModelNames)) { g_engine.model = kModels[model]; changed = true; }
	int super = g_supersample >= 150 ? 2 : g_supersample > 100;
	if (ImGui::Combo("Supersampled edges", &super, kSuperNames)) { g_supersample = 100 + 25 * super; changed = true; }
	if (g_supersample > 100 && g_engine.super_width && g_engine.super_width == g_engine.out_width) ImGui::TextUnformatted("Not possible in this mode: DLSS enlarges three times at most.");
	changed |= ImGui::Checkbox("More jitter positions", &g_more_jitter);
	if (g_extra_on) ImGui::Text("Extra shift %.3f, %.3f px on %u draws", g_extra[0], g_extra[1], g_extra_seen);
	changed |= ImGui::SliderFloat("Sharpness", &g_sharpness, 0.0f, 1.0f, "%.2f");
	changed |= ImGui::Checkbox("Keep the game's own sharpening", &g_game_sharpening);
	const bool resolving = g_resolve_frame && g_resolve_frame + 3 > g_frame;
	if (g_dlaa && !resolving) ImGui::TextWrapped("Not running: set Anti-Aliasing to TAA (1TX) or TSSAA (8TX) and load a level.");
	ImGui::Text("DLSS: %s, evaluations %llu", g_engine.failed ? "FAILED (see doomdlss.log)" : g_engine.ready ? "ready" : "not started", (unsigned long long)g_engine.evaluations);
	ImGui::Text("Rendering %ux%u, DLSS %ux%u, screen %ux%u, jitter %.3f, %.3f px", g_render_w, g_render_h, g_engine.super_width, g_engine.super_height, g_scene_w, g_scene_h, g_jitter[0], g_jitter[1]);
#ifndef D16_RELEASE
	bool invert_x = g_engine.report_sign[0] < 0, invert_y = g_engine.report_sign[1] < 0;
	if (ImGui::Checkbox("Test: invert reported jitter X", &invert_x)) g_engine.report_sign[0] = invert_x ? -1.0f : 1.0f;
	if (ImGui::Checkbox("Test: invert reported jitter Y", &invert_y)) g_engine.report_sign[1] = invert_y ? -1.0f : 1.0f;
	ImGui::Separator();
	if (ImGui::Button("Capture one frame (F11)")) g_request = true;
	if (ImGui::Button("List engine variables again")) start_variables();
	ImGui::Text("Last capture: %u draws", g_last_draws);
#endif
	ImGui::Separator();
	changed |= ImGui::Checkbox("Enable hotkeys", &g_hotkeys);
	ImGui::TextUnformatted("Version " D16_VERSION);
	if (changed) save();
}
bool start(const d16::Host *host)
{
	g_host_copy = *host; g_host = &g_host_copy;
	g_logfile = _wfsopen((std::wstring(host->dir) + L"\\doomdlss.log").c_str(), g_log_mode, _SH_DENYNO);
	g_ini = std::wstring(host->dir) + L"\\doomdlss.ini";
	g_hotkeys = read_int(L"Hotkeys", 1) != 0; g_dlaa = read_int(L"Dlaa", 1) != 0;
	g_sharp_textures = read_int(L"SharpTextures", 1) != 0; g_full_ao = read_int(L"FullOcclusion", 1) != 0; g_more_jitter = read_int(L"MoreJitter", 0) != 0;
	g_quality = std::clamp(read_int(L"Quality", 0), 0, int(std::size(kQualityModes)) - 1);
	g_supersample = std::clamp(read_int(L"Supersample", 100), 100, 150); g_game_sharpening = read_int(L"GameSharpening", 0) != 0;
	g_sharpness = std::clamp(read_int(L"SharpHundredths", 0) / 100.0f, 0.0f, 1.0f); g_engine.model = unsigned(read_int(L"Model", 0));
	if (std::find(std::begin(kModels), std::end(kModels), g_engine.model) == std::end(kModels)) g_engine.model = 0;
	reshade::internal::get_reshade_module_handle(host->reshade); reshade::internal::get_current_module_handle(host->owner);
	imgui_function_table_instance() = host->imgui;
	log("core started, version %s, DLAA %s", D16_VERSION, g_dlaa ? "on" : "off");
	say = log; start_variables();
	return true;
}
void stop()
{
#ifndef D16_RELEASE
	if (g_cap) end_capture();
#endif
	if (g_variable_thread.joinable()) g_variable_thread.join();
	restore_draw(); apply_scale(1.0f);
	g_own = true; free_textures(); g_engine.stop(); g_own = false;
	log("core stopped"); if (g_logfile) fclose(g_logfile); g_logfile = nullptr;
#ifdef D16_STANDALONE
	// The game may make another context, and then this same core starts again: nothing of the old one may be left.
	g_engine = {}; g_resolve = {}; g_pending = g_interop = g_jitter_found = g_extra_on = false;
	g_classes.clear(); g_full_images.clear(); t_pipe = t_dsv = 0; t_rtv_count = 0; t_vp = {};
	g_scene_w = g_scene_h = g_render_w = g_render_h = 0; g_resolve_frame = g_dlss_frame = g_sr_frame = g_ao_frame = g_still = 0;
#endif
#ifdef D16_RELEASE
	g_log_mode = L"a";
#endif
}
// The OpenGL backend; the Vulkan one is in vk_core.cpp.
const d16::Core g_api = {
	d16::kVersion, sizeof(d16::Core), start, stop,
	bind_pipeline, bind_viewports, bind_targets, draw, draw_indexed, dispatch, push_constants, present, overlay,
	nullptr, nullptr, nullptr, nullptr, indirect, nullptr,
};
}
extern "C" __declspec(dllexport) const d16::Core *d16_get_core_api(uint32_t version, uint32_t size, reshade::api::device_api api)
{
	if (version != d16::kVersion || size != sizeof(d16::Core)) return nullptr;
	return api == reshade::api::device_api::vulkan ? d16::vulkan_core() : &g_api;
}
