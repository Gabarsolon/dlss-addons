// Included by core.cpp after interop.h. DLSS runs on a private D3D11 device; textures are shared
// through WGL_NV_DX_interop2. A GL pass converts the inputs of the game's TSSAA resolve, NGX evaluates,
// and a second GL pass writes the result over the resolve's output. Render thread, GL context current.
#pragma once

namespace dlss {
using interop::ComPtr;

constexpr char kVertex[] = R"(#version 330 core
void main() {
	vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
})";

// uHigh and uLow are the resolve's own uniforms (_fa_freqHigh, _fa_freqLow). The velocity texture holds
// current minus previous in screen uv for moving objects and 1 or more elsewhere, where the motion comes
// from depth and last frame's matrix, as the game does it. Neither contains the jitter, so the point a
// pixel shows is the pixel centre minus the jitter. Output is previous minus current in pixels.
constexpr char kInputs[] = R"(#version 330 core
uniform sampler2D uColor;
uniform sampler2D uDepth;
uniform sampler2D uVelocity;
uniform vec4 uHigh[4];
uniform vec4 uLow[7];
uniform vec2 uJitter;
uniform vec2 uSize; // render size
uniform vec2 uFull; // full size: the engine multiplies object velocity by the render fraction
layout(location = 0) out vec4 oColor;
layout(location = 1) out float oDepth;
layout(location = 2) out vec2 oMotion;
void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	vec3 color = texelFetch(uColor, p, 0).rgb;
	float d = texelFetch(uDepth, p, 0).r;
	vec2 object = texelFetch(uVelocity, p, 0).xy;
	vec2 motion;
	if (object.x < 1.0) motion = -object * uFull;
	else {
		vec2 uv = (vec2(p) + 0.5 - uJitter) / uSize;
		float z = uLow[0].w / (d + uLow[0].z);
		z *= z < 1.0 ? 10.0 : 1.0; // the game's first-person rescale
		vec3 top = mix(uLow[1].xyz, uLow[2].xyz, uv.x), bottom = mix(uLow[4].xyz, uLow[5].xyz, uv.x);
		vec4 world = vec4(uLow[6].xyz + mix(bottom, top, uv.y) * z, 1.0);
		float w = dot(world, uHigh[1]);
		motion = w > 0.0001 ? vec2(dot(world, uHigh[2]), dot(world, uHigh[3])) / w * uSize - uv * uSize : vec2(0.0);
	}
	oColor = vec4(any(isnan(color)) || any(isinf(color)) ? vec3(0.0) : color, 1.0);
	oDepth = d;
	oMotion = motion;
})";

// Result to the game's texture, with optional sharpening (bounded overshoot, so edges do not ring).
// Same filter as shaders/vk_result.frag: sharpens inside surfaces, leaves hard edges alone.
constexpr char kResult[] = R"(#version 330 core
uniform sampler2D uColor;
uniform float uStrength;
layout(location = 0) out vec4 oColor;
float peak(vec3 v) { return max(v.r, max(v.g, v.b)); }
vec3 at(ivec2 p, ivec2 top) { vec3 v = max(texelFetch(uColor, clamp(p, ivec2(0), top), 0).rgb, vec3(0.0)); return v / (1.0 + peak(v)); }
void main() {
	ivec2 p = ivec2(gl_FragCoord.xy), top = textureSize(uColor, 0) - 1;
	vec3 color = max(texelFetch(uColor, p, 0).rgb, vec3(0.0));
	if (uStrength > 0.001) {
		vec3 c = at(p, top), n = at(p + ivec2(0, 1), top), s = at(p - ivec2(0, 1), top), e = at(p + ivec2(1, 0), top), w = at(p - ivec2(1, 0), top);
		vec3 lo = min(c, min(min(n, s), min(e, w))), hi = max(c, max(max(n, s), max(e, w)));
		float edge = peak(hi - lo) / max(peak(hi), 1e-4), amount = 2.0 * uStrength * clamp(1.0 - 2.0 * edge, 0.0, 1.0);
		c = clamp(c + amount * (c - 0.25 * (n + s + e + w)), lo, hi);
		if (amount > 0.0) color = c / max(1.0 - peak(c), 1e-3);
	}
	oColor = vec4(color, 1.0);
})";
// Same filter as shaders/vk_down.comp: DLSS's picture, larger than the screen, scaled to it one axis at a time.
constexpr char kDown[] = R"(#version 330 core
uniform sampler2D uColor;
uniform vec2 uAxis; // (1, 0) first, then (0, 1)
uniform vec2 uTo;   // size of the result
layout(location = 0) out vec4 oColor;
float sinc(float x) { x *= 3.14159265; return x < 1e-4 ? 1.0 : sin(x) / x; }
void main() {
	ivec2 p = ivec2(gl_FragCoord.xy), axis = ivec2(uAxis), from = textureSize(uColor, 0);
	float ratio = dot(vec2(from) / uTo, uAxis), x = (float(p.x * axis.x + p.y * axis.y) + 0.5) * ratio - 0.5, total = 0.0;
	int base = int(floor(x)), reach = int(ceil(3.0 * ratio));
	vec4 sum = vec4(0.0), lo = vec4(1e9), hi = vec4(0.0);
	for (int i = 1 - reach; i <= reach; ++i) {
		float d = abs(float(base + i) - x) / ratio;
		if (d >= 3.0) continue;
		vec4 c = texelFetch(uColor, clamp(p * (1 - axis) + axis * (base + i), ivec2(0), from - 1), 0);
		if (axis.x == 1) { c = vec4(clamp(c.rgb, 0.0, 60000.0), 1.0); c /= 1.0 + 8.0 * max(c.r, max(c.g, c.b)); }
		float w = sinc(d) * sinc(d / 3.0);
		sum += c * w; total += w;
		if (i > -2 && i < 3) { lo = min(lo, c); hi = max(hi, c); }
	}
	sum = clamp(sum / total, lo, hi);
	oColor = axis.y == 1 ? vec4(sum.rgb / sum.a, 1.0) : sum;
})";

// The part of a target the scaled scene fills (its lower-left), enlarged to the whole target.
constexpr char kStretch[] = R"(#version 330 core
uniform sampler2D uColor;
uniform vec2 uFraction;
uniform vec4 uScale;
layout(location = 0) out vec4 oColor;
void main() {
	vec2 size = vec2(textureSize(uColor, 0));
	vec2 p = min(gl_FragCoord.xy * uFraction, size * uFraction - 0.5);
	oColor = texelFetch(uColor, ivec2(p), 0) * uScale;
})";

// Depth for the occlusion rays, in the form the game's own reduced copies have: 1 - depth, first-person
// arms times 10. Those copies keep the farthest of 2x2 and 4x4 pixels, which at low scales swallows the
// occlusion of small detail. This one stays at the render size and moves back by a little of the
// slope: 1.25 output pixels nearby, less far away, where 1.25 removed the shading of distant terrain. The
// numbers were fitted to the game's own result at full scale (docs/doom-2016.md).
constexpr char kAoDepth[] = R"(#version 330 core
uniform sampler2D uColor;
uniform vec2 uLimit;
uniform vec4 uScale; // projection z, w; render fraction
layout(location = 0) out vec4 oColor;
float at(ivec2 p) { return texelFetch(uColor, clamp(p, ivec2(0), ivec2(uLimit)), 0).x; }
float slope(float a, float b, float c) { return min(abs(b - a), abs(c - b)); } // the smaller side: not across an edge
void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	float d = at(p);
	float s = slope(at(p - ivec2(1, 0)), d, at(p + ivec2(1, 0))) + slope(at(p - ivec2(0, 1)), d, at(p + ivec2(0, 1)));
	float distance = uScale.y / (min(d, 0.9999999) + uScale.x);
	float bias = mix(1.25, 0.4, clamp((distance - 3000.0) / 4000.0, 0.0, 1.0));
	d = min(d + s * bias * uScale.z, 1.0);
	float arms = uScale.y / 3.5 - uScale.x;
	oColor = vec4(1.0 - (d < arms ? d * 10.0 : d));
})";

struct Shared {
	ComPtr<ID3D11Texture2D> d3d;
	GLuint gl = 0;
	HANDLE object = nullptr;
	bool create(ID3D11Device *device, HANDLE gl_device, UINT w, UINT h, DXGI_FORMAT format) {
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = w; desc.Height = h; desc.Format = format;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS;
		if (FAILED(device->CreateTexture2D(&desc, nullptr, &d3d))) return false;
		glGenTextures(1, &gl);
		object = interop::wglDXRegisterObjectNV(gl_device, d3d.Get(), gl, GL_TEXTURE_2D, interop::WGL_ACCESS_READ_WRITE_NV_);
		return object != nullptr;
	}
	void destroy(HANDLE gl_device) {
		if (object && gl_device) interop::wglDXUnregisterObjectNV(gl_device, object);
		if (gl) glDeleteTextures(1, &gl);
		object = nullptr; gl = 0; d3d.Reset();
	}
};

// Saves and restores the GL state the two passes change.
struct GlState {
	static constexpr int kUnits = 3, kFirstUnit = 13, kBuffers = 3;
	GLint program, vao, fbo, active, sampler[kUnits], texture[kUnits];
	GLfloat viewport[4];
	GLboolean mask[kBuffers][4], blend[kBuffers];
	GLboolean depth, cull, scissor, stencil, srgb;
	GlState() {
		glGetIntegerv(interop::GL_CURRENT_PROGRAM_, &program);
		glGetIntegerv(interop::GL_VERTEX_ARRAY_BINDING_, &vao);
		glGetIntegerv(interop::GL_DRAW_FRAMEBUFFER_BINDING_, &fbo);
		glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
		interop::glGetFloati_v(interop::GL_VIEWPORT_, 0, viewport);
		for (int i = 0; i < kBuffers; ++i) { interop::glGetBooleani_v(GL_COLOR_WRITEMASK, i, mask[i]); blend[i] = interop::glIsEnabledi(interop::GL_BLEND_, i); }
		depth = glIsEnabled(interop::GL_DEPTH_TEST_); cull = glIsEnabled(interop::GL_CULL_FACE_);
		scissor = glIsEnabled(interop::GL_SCISSOR_TEST_); stencil = glIsEnabled(interop::GL_STENCIL_TEST_); srgb = glIsEnabled(interop::GL_FRAMEBUFFER_SRGB_);
		for (int i = 0; i < kUnits; ++i) {
			interop::glActiveTexture(interop::GL_TEXTURE0_ + kFirstUnit + i);
			glGetIntegerv(interop::GL_SAMPLER_BINDING_, &sampler[i]); glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture[i]);
		}
		for (int i = 0; i < kBuffers; ++i) { interop::glColorMaski(i, 1, 1, 1, 1); interop::glDisablei(interop::GL_BLEND_, i); }
		glDisable(interop::GL_DEPTH_TEST_); glDisable(interop::GL_CULL_FACE_); glDisable(interop::GL_SCISSOR_TEST_);
		glDisable(interop::GL_STENCIL_TEST_); glDisable(interop::GL_FRAMEBUFFER_SRGB_);
	}
	~GlState() {
		for (int i = 0; i < kUnits; ++i) {
			interop::glActiveTexture(interop::GL_TEXTURE0_ + kFirstUnit + i);
			glBindTexture(GL_TEXTURE_2D, texture[i]); interop::glBindSampler(kFirstUnit + i, sampler[i]);
		}
		interop::glActiveTexture(active);
		interop::glUseProgram(program); interop::glBindVertexArray(vao);
		interop::glBindFramebuffer(interop::GL_DRAW_FRAMEBUFFER_, fbo);
		interop::glViewportIndexedf(0, viewport[0], viewport[1], viewport[2], viewport[3]);
		for (int i = 0; i < kBuffers; ++i) {
			interop::glColorMaski(i, mask[i][0], mask[i][1], mask[i][2], mask[i][3]);
			if (blend[i]) interop::glEnablei(interop::GL_BLEND_, i);
		}
		const auto set = [](GLenum cap, GLboolean on) { if (on) glEnable(cap); };
		set(interop::GL_DEPTH_TEST_, depth); set(interop::GL_CULL_FACE_, cull); set(interop::GL_SCISSOR_TEST_, scissor);
		set(interop::GL_STENCIL_TEST_, stencil); set(interop::GL_FRAMEBUFFER_SRGB_, srgb);
	}
};

// What the game's resolve pass was about to use, and where it writes.
struct Resolve {
	GLuint color = 0, depth = 0, velocity = 0, dest = 0;
	UINT width = 0, height = 0;         // render size: the lower-left of the textures
	UINT out_width = 0, out_height = 0; // full size
	float high[4][4] = {}, low[7][4] = {}, jitter[2] = {};
};

struct Engine {
	ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> ctx;
	HANDLE gl_device = nullptr;
	Shared color, depth, motion, output;
	GLuint inputs_fbo = 0, result_fbo = 0, vao = 0, inputs = 0, result = 0, stretch_program = 0, ao_depth_program = 0, down_program = 0, sampler = 0;
	NVSDK_NGX_Parameter *parameters = nullptr;
	NVSDK_NGX_Handle *feature = nullptr;
	UINT width = 0, height = 0, out_width = 0, out_height = 0;
	// Supersampling: DLSS writes a picture larger than the screen, which is then scaled down to it.
	float supersample = 1.0f; UINT super_width = 0, super_height = 0; GLuint across = 0, fitted = 0;
	unsigned model = 0, created_model = 0; // DLSS render preset hint, 0 = the runtime's default
	bool ready = false, failed = false, ngx = false;
	uint64_t last_eval = ~0ull, evaluations = 0;
	float report_sign[2] = { 1.0f, 1.0f }; // development: sign of the jitter reported to DLSS
	void (*log)(const char *, ...) = nullptr;

	GLuint compile(GLenum type, const char *source) {
		const GLuint shader = interop::glCreateShader(type);
		interop::glShaderSource(shader, 1, &source, nullptr); interop::glCompileShader(shader);
		GLint ok = 0; interop::glGetShaderiv(shader, interop::GL_COMPILE_STATUS_, &ok);
		if (!ok) { char text[1024] = {}; interop::glGetShaderInfoLog(shader, sizeof text, nullptr, text); log("GL shader error: %s", text); return 0; }
		return shader;
	}
	GLuint link(const char *fragment) {
		const GLuint vs = compile(interop::GL_VERTEX_SHADER_, kVertex), fs = compile(interop::GL_FRAGMENT_SHADER_, fragment);
		if (!vs || !fs) return 0;
		const GLuint program = interop::glCreateProgram();
		interop::glAttachShader(program, vs); interop::glAttachShader(program, fs); interop::glLinkProgram(program);
		interop::glDeleteShader(vs); interop::glDeleteShader(fs);
		GLint ok = 0; interop::glGetProgramiv(program, interop::GL_LINK_STATUS_, &ok);
		if (!ok) { char text[1024] = {}; interop::glGetProgramInfoLog(program, sizeof text, nullptr, text); log("GL link error: %s", text); return 0; }
		return program;
	}

	bool init(const wchar_t *dir, void (*logger)(const char *, ...)) {
		if (ready || failed) return ready;
		log = logger; failed = true;
		const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
		if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &ctx)))
		{ log("DLSS: D3D11 device failed"); return false; }
		gl_device = interop::wglDXOpenDeviceNV(device.Get());
		if (!gl_device) { log("DLSS: wglDXOpenDeviceNV failed (%lu)", GetLastError()); return false; }
		inputs = link(kInputs); result = link(kResult); stretch_program = link(kStretch); ao_depth_program = link(kAoDepth); down_program = link(kDown);
		if (!inputs || !result || !stretch_program || !ao_depth_program || !down_program) return false;
		interop::glGenVertexArrays(1, &vao); interop::glGenFramebuffers(1, &inputs_fbo); interop::glGenFramebuffers(1, &result_fbo);
		interop::glGenSamplers(1, &sampler);
		for (GLenum key : { interop::GL_TEXTURE_MIN_FILTER_, interop::GL_TEXTURE_MAG_FILTER_ }) interop::glSamplerParameteri(sampler, key, interop::GL_NEAREST_);
		for (GLenum key : { interop::GL_TEXTURE_WRAP_S_, interop::GL_TEXTURE_WRAP_T_ }) interop::glSamplerParameteri(sampler, key, interop::GL_CLAMP_TO_EDGE_);
		const wchar_t *paths[]{ dir };
		NVSDK_NGX_FeatureCommonInfo info{};
		info.PathListInfo.Path = paths; info.PathListInfo.Length = 1;
		const auto init_result = NVSDK_NGX_D3D11_Init_with_ProjectID("7c1e2f64-5b0d-4d1b-9a7e-2f3f6d0c8e16",
			NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", dir, device.Get(), &info);
		ngx = NVSDK_NGX_SUCCEED(init_result);
		const auto capability = ngx ? NVSDK_NGX_D3D11_GetCapabilityParameters(&parameters) : init_result;
		int available = 0;
		if (parameters) parameters->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
		log("NGX init=0x%08x capability=0x%08x DLSS available=%d", init_result, capability, available);
		if (!ngx || NVSDK_NGX_FAILED(capability) || !available) return false;
		failed = false; ready = true;
		return true;
	}
	void release_feature() {
		if (feature) NVSDK_NGX_D3D11_ReleaseFeature(feature);
		feature = nullptr;
		for (Shared *s : { &color, &depth, &motion, &output }) s->destroy(gl_device);
		for (GLuint *t : { &across, &fitted }) { if (*t) glDeleteTextures(1, t); *t = 0; }
		width = height = out_width = out_height = 0; last_eval = ~0ull;
	}
	bool ensure(UINT w, UINT h, UINT ow, UINT oh) {
		const float super = std::max(1.0f, std::min(supersample, 3.0f * w / ow)); // DLSS enlarges three times at most
		const UINT sw = UINT(ow * super + 0.5f), sh = UINT(oh * super + 0.5f);
		if (feature && width == w && height == h && out_width == ow && out_height == oh && super_width == sw && super_height == sh && created_model == model) return true;
		release_feature();
		if (!color.create(device.Get(), gl_device, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT) || !output.create(device.Get(), gl_device, sw, sh, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
			!depth.create(device.Get(), gl_device, w, h, DXGI_FORMAT_R32_FLOAT) || !motion.create(device.Get(), gl_device, w, h, DXGI_FORMAT_R16G16_FLOAT))
		{ log("DLSS: shared texture creation failed"); failed = true; return false; }
		if (sw != ow || sh != oh) {
			interop::glCreateTextures(GL_TEXTURE_2D, 1, &across); interop::glTextureStorage2D(across, 1, 0x881A /* RGBA16F */, GLsizei(ow), GLsizei(sh));
			interop::glCreateTextures(GL_TEXTURE_2D, 1, &fitted); interop::glTextureStorage2D(fitted, 1, 0x881A, GLsizei(ow), GLsizei(oh));
		}
		width = w; height = h; out_width = ow; out_height = oh; super_width = sw; super_height = sh;
		NVSDK_NGX_DLSS_Create_Params params{};
		params.Feature.InWidth = w; params.Feature.InHeight = h; params.Feature.InTargetWidth = sw; params.Feature.InTargetHeight = sh;
		const float ratio = float(w) / float(sw);
		params.Feature.InPerfQualityValue = ratio > 0.99f ? NVSDK_NGX_PerfQuality_Value_DLAA : ratio > 0.62f ? NVSDK_NGX_PerfQuality_Value_MaxQuality :
			ratio > 0.54f ? NVSDK_NGX_PerfQuality_Value_Balanced : ratio > 0.42f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
		params.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
		for (const char *key : { NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
				NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
				NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance })
			parameters->Set(key, model);
		created_model = model;
		const auto created = NGX_D3D11_CREATE_DLSS_EXT(ctx.Get(), &feature, parameters, &params);
		log("DLSS create %ux%u -> %ux%u model %u result=0x%08x", w, h, sw, sh, model, created);
		if (NVSDK_NGX_FAILED(created)) { failed = true; return false; }
		return true;
	}
	void bind(GLuint program, int slot, const char *name, GLuint texture) {
		interop::glActiveTexture(interop::GL_TEXTURE0_ + GlState::kFirstUnit + slot);
		glBindTexture(GL_TEXTURE_2D, texture); interop::glBindSampler(GlState::kFirstUnit + slot, sampler);
		interop::glUniform1i(interop::glGetUniformLocation(program, name), GlState::kFirstUnit + slot);
	}
	bool target(GLuint fbo, std::initializer_list<GLuint> textures) {
		interop::glBindFramebuffer(interop::GL_DRAW_FRAMEBUFFER_, fbo);
		GLenum buffers[3]; GLsizei count = 0;
		for (GLuint texture : textures) {
			buffers[count] = interop::GL_COLOR_ATTACHMENT0_ + GLenum(count);
			interop::glFramebufferTexture2D(interop::GL_DRAW_FRAMEBUFFER_, buffers[count], GL_TEXTURE_2D, texture, 0); ++count;
		}
		interop::glDrawBuffers(count, buffers);
		const GLenum status = interop::glCheckFramebufferStatus(interop::GL_DRAW_FRAMEBUFFER_);
		if (status != interop::GL_FRAMEBUFFER_COMPLETE_) { log("DLSS: framebuffer incomplete 0x%x", status); failed = true; }
		return status == interop::GL_FRAMEBUFFER_COMPLETE_;
	}
	bool down(GLuint from, GLuint to, UINT w, UINT h, float x, float y) {
		if (!target(result_fbo, { to })) return false;
		interop::glViewportIndexedf(0, 0, 0, float(w), float(h)); interop::glUseProgram(down_program); bind(down_program, 0, "uColor", from);
		interop::glUniform2f(interop::glGetUniformLocation(down_program, "uAxis"), x, y);
		interop::glUniform2f(interop::glGetUniformLocation(down_program, "uTo"), float(w), float(h));
		glDrawArrays(interop::GL_TRIANGLES_, 0, 3);
		return true;
	}
	bool run(const Resolve &in, uint64_t frame, float sharpness) {
		if (!ready || failed || !ensure(in.width, in.height, in.out_width, in.out_height)) return false;
		HANDLE objects[4] = { color.object, depth.object, motion.object, output.object };
		if (!interop::wglDXLockObjectsNV(gl_device, 4, objects)) { log("DLSS: lock failed (%lu)", GetLastError()); failed = true; return false; }
		const GlState saved;
		interop::glBindVertexArray(vao); interop::glViewportIndexedf(0, 0, 0, float(in.width), float(in.height));
		const bool complete = target(inputs_fbo, { color.gl, depth.gl, motion.gl });
		if (complete) {
			interop::glUseProgram(inputs);
			bind(inputs, 0, "uColor", in.color); bind(inputs, 1, "uDepth", in.depth); bind(inputs, 2, "uVelocity", in.velocity);
			interop::glUniform4fv(interop::glGetUniformLocation(inputs, "uHigh"), 4, in.high[0]);
			interop::glUniform4fv(interop::glGetUniformLocation(inputs, "uLow"), 7, in.low[0]);
			interop::glUniform2f(interop::glGetUniformLocation(inputs, "uJitter"), in.jitter[0], in.jitter[1]);
			interop::glUniform2f(interop::glGetUniformLocation(inputs, "uSize"), float(in.width), float(in.height));
			interop::glUniform2f(interop::glGetUniformLocation(inputs, "uFull"), float(in.out_width), float(in.out_height));
			glDrawArrays(interop::GL_TRIANGLES_, 0, 3);
		}
		interop::wglDXUnlockObjectsNV(gl_device, 4, objects);
		if (!complete) return false;

		NVSDK_NGX_D3D11_DLSS_Eval_Params params{};
		params.Feature.pInColor = color.d3d.Get(); params.Feature.pInOutput = output.d3d.Get();
		params.pInDepth = depth.d3d.Get(); params.pInMotionVectors = motion.d3d.Get();
		params.InRenderSubrectDimensions.Width = in.width; params.InRenderSubrectDimensions.Height = in.height;
		params.InMVScaleX = params.InMVScaleY = 1;
		params.InJitterOffsetX = in.jitter[0] * report_sign[0]; params.InJitterOffsetY = in.jitter[1] * report_sign[1];
		params.InReset = last_eval == ~0ull || last_eval + 1 != frame;
		const auto evaluated = NGX_D3D11_EVALUATE_DLSS_EXT(ctx.Get(), feature, parameters, &params);
		if (NVSDK_NGX_FAILED(evaluated)) { failed = true; log("DLSS evaluate failed=0x%08x", evaluated); return false; }
		if (last_eval == ~0ull) log("DLSS evaluate ok, jitter=(%g,%g)", in.jitter[0], in.jitter[1]);
		last_eval = frame; ++evaluations;

		if (!interop::wglDXLockObjectsNV(gl_device, 4, objects)) { failed = true; return false; }
		const bool written = (!fitted || (down(output.gl, across, out_width, super_height, 1, 0) && down(across, fitted, out_width, out_height, 0, 1))) && target(result_fbo, { in.dest });
		if (written) {
			interop::glViewportIndexedf(0, 0, 0, float(in.out_width), float(in.out_height));
			interop::glUseProgram(result); bind(result, 0, "uColor", fitted ? fitted : output.gl);
			interop::glUniform1f(interop::glGetUniformLocation(result, "uStrength"), sharpness);
			glDrawArrays(interop::GL_TRIANGLES_, 0, 3);
		}
		interop::wglDXUnlockObjectsNV(gl_device, 4, objects);
		return written;
	}
	bool ao_depth(GLuint source, GLuint dest, UINT w, UINT h, const float projection_bias[4]) {
		if (!ready || failed) return false;
		const GlState saved;
		if (!target(result_fbo, { dest })) return false;
		interop::glBindVertexArray(vao); interop::glViewportIndexedf(0, 0, 0, float(w), float(h));
		interop::glUseProgram(ao_depth_program); bind(ao_depth_program, 0, "uColor", source);
		interop::glUniform2f(interop::glGetUniformLocation(ao_depth_program, "uLimit"), float(w - 1), float(h - 1));
		interop::glUniform4fv(interop::glGetUniformLocation(ao_depth_program, "uScale"), 1, projection_bias);
		glDrawArrays(interop::GL_TRIANGLES_, 0, 3);
		return true;
	}
	bool stretch(GLuint source, GLuint dest, UINT w, UINT h, const float fraction[2], const float scale[4]) {
		if (!ready || failed) return false;
		const GlState saved;
		if (!target(result_fbo, { dest })) return false;
		interop::glBindVertexArray(vao); interop::glViewportIndexedf(0, 0, 0, float(w), float(h));
		interop::glUseProgram(stretch_program); bind(stretch_program, 0, "uColor", source);
		interop::glUniform2f(interop::glGetUniformLocation(stretch_program, "uFraction"), fraction[0], fraction[1]);
		interop::glUniform4fv(interop::glGetUniformLocation(stretch_program, "uScale"), 1, scale);
		glDrawArrays(interop::GL_TRIANGLES_, 0, 3);
		return true;
	}
	void stop() {
		release_feature();
		if (parameters) NVSDK_NGX_D3D11_DestroyParameters(parameters);
		parameters = nullptr;
		if (ngx && device) NVSDK_NGX_D3D11_Shutdown1(device.Get());
		ngx = false;
		if (inputs_fbo) interop::glDeleteFramebuffers(1, &inputs_fbo);
		if (result_fbo) interop::glDeleteFramebuffers(1, &result_fbo);
		if (inputs) interop::glDeleteProgram(inputs);
		if (result) interop::glDeleteProgram(result);
		if (stretch_program) interop::glDeleteProgram(stretch_program);
		if (ao_depth_program) interop::glDeleteProgram(ao_depth_program);
		if (down_program) interop::glDeleteProgram(down_program);
		if (vao) interop::glDeleteVertexArrays(1, &vao);
		if (sampler) interop::glDeleteSamplers(1, &sampler);
		if (gl_device) interop::wglDXCloseDeviceNV(gl_device);
		gl_device = nullptr; inputs_fbo = result_fbo = vao = inputs = result = stretch_program = ao_depth_program = down_program = sampler = 0; ready = failed = false;
		ctx.Reset(); device.Reset();
	}
};
}
