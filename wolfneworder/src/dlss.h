// Included by core.cpp after interop.h. DLSS runs on a private D3D11 device. The game's scene colour
// and depth are copied into textures shared through WGL_NV_DX_interop2; a GL pass builds depth and
// motion vectors from the game's camera matrices; NGX evaluates; the result is copied back over the
// game's colour texture. Render thread only, with the game's GL context current.
#pragma once

namespace dlss {
using interop::ComPtr;

constexpr char kVertex[] = R"(#version 330 core
void main() {
	vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
})";

// Depth and motion from the game's depth and camera matrices. uInv rows map (uv, depth, 1) to
// world space (the game's _fa_[1..4]); uPrev rows are last frame's world-to-clip (_fa_[8..11]).
// Neither contains the viewport jitter, so the unjittered position is the pixel centre minus it.
// Motion is previous minus current in pixels of the texture (row index grows with v).
constexpr char kFragment[] = R"(#version 330 core
uniform sampler2D uDepth;
uniform vec4 uInv[4];
uniform vec4 uPrev[4];
uniform vec2 uJitter;
uniform vec2 uSize;
uniform vec2 uInvScale; // screen uv to the uv the inverse matrix takes (the render fraction, or 1)
uniform float uNearDepth; // window depth below which motion is zero (first-person hands and weapon), 0 = off
layout(location = 0) out float oDepth;
layout(location = 1) out vec2 oMotion;
void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	float d = texelFetch(uDepth, p, 0).r;
	vec2 uv = (vec2(p) + 0.5 - uJitter) / uSize;
	vec4 wp = vec4(uv * uInvScale, min(d, 0.99999), 1.0);
	vec4 world = vec4(dot(wp, uInv[0]), dot(wp, uInv[1]), dot(wp, uInv[2]), dot(wp, uInv[3]));
	world = vec4(world.xyz / world.w, 1.0);
	vec4 clip = vec4(dot(world, uPrev[0]), dot(world, uPrev[1]), dot(world, uPrev[2]), dot(world, uPrev[3]));
	vec2 motion = vec2(0.0);
	if (clip.w > 0.0001 && d >= uNearDepth) motion = ((clip.xy / clip.w) * 0.5 + 0.5 - uv) * uSize;
	oDepth = d;
	oMotion = motion;
})";

// Sharpening on the DLSS output (the DLSS runtime has no sharpness control any more). Bounded
// overshoot, so edges do not ring.
constexpr char kSharpen[] = R"(
cbuffer Constants : register(b0) { float Strength; float3 Padding; };
Texture2D<float4> Source : register(t0);
RWTexture2D<unorm float4> Target : register(u0);
float3 load_color(int2 p, int2 size) { return Source.Load(int3(clamp(p,0,size-1),0)).rgb; }
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
    uint width,height; Target.GetDimensions(width,height);
    if (id.x >= width || id.y >= height) return;
    int2 p = id.xy, size = int2(width,height);
    float4 center = Source.Load(int3(p,0));
    float3 n = load_color(p+int2(0,-1),size), s = load_color(p+int2(0,1),size);
    float3 w = load_color(p+int2(-1,0),size), e = load_color(p+int2(1,0),size);
    float3 lo = min(center.rgb,min(n,min(s,min(w,e))));
    float3 hi = max(center.rgb,max(n,max(s,max(w,e))));
    float3 detail = center.rgb - 0.25*(n+s+w+e);
    float3 headroom = 0.25*Strength*(hi-lo);
    Target[p] = float4(saturate(clamp(center.rgb + 2*Strength*detail, lo-headroom, hi+headroom)), center.a);
}
)";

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

// Saves and restores the GL state the depth/motion pass changes.
struct GlState {
	GLint program, vao, fbo, active, sampler15, texture15, mask_fix = 0;
	GLfloat viewport[4];
	GLboolean color_mask[4];
	GLboolean blend, depth, cull, scissor, stencil, srgb;
	GlState() {
		glGetIntegerv(interop::GL_CURRENT_PROGRAM_, &program);
		glGetIntegerv(interop::GL_VERTEX_ARRAY_BINDING_, &vao);
		glGetIntegerv(interop::GL_DRAW_FRAMEBUFFER_BINDING_, &fbo);
		glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
		interop::glGetFloati_v(interop::GL_VIEWPORT_, 0, viewport);
		glGetBooleanv(GL_COLOR_WRITEMASK, color_mask);
		blend = glIsEnabled(interop::GL_BLEND_); depth = glIsEnabled(interop::GL_DEPTH_TEST_);
		cull = glIsEnabled(interop::GL_CULL_FACE_); scissor = glIsEnabled(interop::GL_SCISSOR_TEST_);
		stencil = glIsEnabled(interop::GL_STENCIL_TEST_); srgb = glIsEnabled(interop::GL_FRAMEBUFFER_SRGB_);
		interop::glActiveTexture(interop::GL_TEXTURE0_ + 15);
		glGetIntegerv(interop::GL_SAMPLER_BINDING_, &sampler15);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture15);
		interop::glActiveTexture(active);
	}
	~GlState() {
		interop::glActiveTexture(interop::GL_TEXTURE0_ + 15);
		glBindTexture(GL_TEXTURE_2D, texture15);
		interop::glBindSampler(15, sampler15);
		interop::glActiveTexture(active);
		interop::glUseProgram(program); interop::glBindVertexArray(vao);
		interop::glBindFramebuffer(interop::GL_FRAMEBUFFER_, fbo);
		interop::glViewportIndexedf(0, viewport[0], viewport[1], viewport[2], viewport[3]);
		glColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
		auto set = [](GLenum cap, GLboolean on) { if (on) glEnable(cap); else glDisable(cap); };
		set(interop::GL_BLEND_, blend); set(interop::GL_DEPTH_TEST_, depth); set(interop::GL_CULL_FACE_, cull);
		set(interop::GL_SCISSOR_TEST_, scissor); set(interop::GL_STENCIL_TEST_, stencil); set(interop::GL_FRAMEBUFFER_SRGB_, srgb);
	}
};

struct Engine {
	ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> ctx;
	HANDLE gl_device = nullptr;
	Shared color, depth, motion, output, sharpened;
	ComPtr<ID3D11ComputeShader> sharpen_shader; ComPtr<ID3D11Buffer> sharpen_constants;
	ComPtr<ID3D11ShaderResourceView> output_srv; ComPtr<ID3D11UnorderedAccessView> sharpened_uav;
	GLuint fbo = 0, blit_fbo = 0, vao = 0, program = 0, sampler = 0; GLint u_inv_scale = -1, u_near_depth = -1;
	float hands_distance = 0.0f; // world units; pixels closer than this move with the camera (0 = off)
	UINT out_width = 0, out_height = 0;
		GLint u_depth = -1, u_inv = -1, u_prev = -1, u_jitter = -1, u_size = -1;
	NVSDK_NGX_Parameter *parameters = nullptr;
	NVSDK_NGX_Handle *feature = nullptr;
	UINT width = 0, height = 0;
	bool ready = false, failed = false, ngx = false;
	uint64_t last_eval = ~0ull, evaluations = 0;
	float report_sign[2] = { 1.0f, 1.0f }; // development: sign of the jitter reported to DLSS
	// Development: called with the shared textures locked; stage 0 after the inputs are written,
	// stage 1 after the result went to dest.
	void (*recorder)(Engine &, int stage, UINT w, UINT h, UINT ow, UINT oh, bool reset, const float jitter[2], GLuint result) = nullptr;
	// Adds the motion of moving objects over the camera motion; runs inside the saved GL state.
	void (*draw_objects)(GLuint depth, GLuint motion, UINT w, UINT h, const float jitter[2]) = nullptr;
	void (*log)(const char *, ...) = nullptr;

	GLuint compile(GLenum type, const char *source) {
		const GLuint shader = interop::glCreateShader(type);
		interop::glShaderSource(shader, 1, &source, nullptr);
		interop::glCompileShader(shader);
		GLint ok = 0; interop::glGetShaderiv(shader, interop::GL_COMPILE_STATUS_, &ok);
		if (!ok) { char text[1024]; interop::glGetShaderInfoLog(shader, sizeof text, nullptr, text); log("DLSS GL shader error: %s", text); return 0; }
		return shader;
	}

	bool init(const wchar_t *dir, void (*logger)(const char *, ...)) {
		if (ready || failed) return ready;
		log = logger;
		failed = true;
		log("DLSS init: start");
		const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
		if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &ctx)))
		{ log("DLSS: D3D11 device failed"); return false; }
		log("DLSS init: D3D11 device ok");
		gl_device = interop::wglDXOpenDeviceNV(device.Get());
		if (!gl_device) { log("DLSS: wglDXOpenDeviceNV failed (%lu)", GetLastError()); return false; }
		log("DLSS init: interop device ok, compiling GL shaders");
		const GLuint vs = compile(interop::GL_VERTEX_SHADER_, kVertex), fs = compile(interop::GL_FRAGMENT_SHADER_, kFragment);
		if (!vs || !fs) return false;
		program = interop::glCreateProgram();
		interop::glAttachShader(program, vs); interop::glAttachShader(program, fs);
		interop::glLinkProgram(program);
		GLint ok = 0; interop::glGetProgramiv(program, interop::GL_LINK_STATUS_, &ok);
		interop::glDeleteShader(vs); interop::glDeleteShader(fs);
		if (!ok) { char text[1024]; interop::glGetProgramInfoLog(program, sizeof text, nullptr, text); log("DLSS GL link error: %s", text); return false; }
		u_depth = interop::glGetUniformLocation(program, "uDepth"); u_inv = interop::glGetUniformLocation(program, "uInv[0]");
		u_prev = interop::glGetUniformLocation(program, "uPrev[0]"); u_jitter = interop::glGetUniformLocation(program, "uJitter");
		u_size = interop::glGetUniformLocation(program, "uSize");
		u_inv_scale = interop::glGetUniformLocation(program, "uInvScale");
		u_near_depth = interop::glGetUniformLocation(program, "uNearDepth");
		log("DLSS init: GL program ok");
		interop::glGenVertexArrays(1, &vao);
		interop::glGenFramebuffers(1, &fbo); interop::glGenFramebuffers(1, &blit_fbo);
		interop::glGenSamplers(1, &sampler);
		interop::glSamplerParameteri(sampler, interop::GL_TEXTURE_MIN_FILTER_, interop::GL_NEAREST_);
		interop::glSamplerParameteri(sampler, interop::GL_TEXTURE_MAG_FILTER_, interop::GL_NEAREST_);
		interop::glSamplerParameteri(sampler, interop::GL_TEXTURE_WRAP_S_, interop::GL_CLAMP_TO_EDGE_);
		interop::glSamplerParameteri(sampler, interop::GL_TEXTURE_WRAP_T_, interop::GL_CLAMP_TO_EDGE_);
		{
			GLint old_fbo = 0; glGetIntegerv(interop::GL_DRAW_FRAMEBUFFER_BINDING_, &old_fbo);
			interop::glBindFramebuffer(interop::GL_FRAMEBUFFER_, fbo);
			const GLenum buffers[2] = { interop::GL_COLOR_ATTACHMENT0_, interop::GL_COLOR_ATTACHMENT1_ };
			interop::glDrawBuffers(2, buffers);
			interop::glBindFramebuffer(interop::GL_FRAMEBUFFER_, old_fbo);
		}

		{
			ComPtr<ID3DBlob> code, errors;
			HRESULT hr = D3DCompile(kSharpen, strlen(kSharpen), nullptr, nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
			if (SUCCEEDED(hr)) hr = device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &sharpen_shader);
			D3D11_BUFFER_DESC cb{}; cb.ByteWidth = 16; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			if (SUCCEEDED(hr)) hr = device->CreateBuffer(&cb, nullptr, &sharpen_constants);
			if (FAILED(hr)) { log("DLSS: sharpen shader failed 0x%08x %s", hr, errors ? (const char *)errors->GetBufferPointer() : ""); return false; }
		}
		log("DLSS init: GL objects ok, starting NGX");
		const wchar_t *paths[]{dir};
		NVSDK_NGX_FeatureCommonInfo info{};
		info.PathListInfo.Path = paths; info.PathListInfo.Length = 1;
		const auto init_result = NVSDK_NGX_D3D11_Init_with_ProjectID("3d6b5a1e-87f2-4c09-b1a4-5e0c7d92f38a",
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
		output_srv.Reset(); sharpened_uav.Reset();
		color.destroy(gl_device); depth.destroy(gl_device); motion.destroy(gl_device); output.destroy(gl_device); sharpened.destroy(gl_device);
		width = height = out_width = out_height = 0; last_eval = ~0ull;
	}

	unsigned model = 0, created_model = 0; // DLSS render preset hint, 0 = the runtime's default
	// w x h: render size (DLSS inputs); ow x oh: output size. Equal sizes are DLAA.
	bool ensure(UINT w, UINT h, UINT ow, UINT oh) {
		if (feature && width == w && height == h && out_width == ow && out_height == oh && created_model == model) return true;
		release_feature();
		if (!color.create(device.Get(), gl_device, w, h, DXGI_FORMAT_R8G8B8A8_UNORM) ||
			!output.create(device.Get(), gl_device, ow, oh, DXGI_FORMAT_R8G8B8A8_UNORM) ||
			!depth.create(device.Get(), gl_device, w, h, DXGI_FORMAT_R32_FLOAT) ||
			!motion.create(device.Get(), gl_device, w, h, DXGI_FORMAT_R16G16_FLOAT) ||
			!sharpened.create(device.Get(), gl_device, ow, oh, DXGI_FORMAT_R8G8B8A8_UNORM) ||
			FAILED(device->CreateShaderResourceView(output.d3d.Get(), nullptr, &output_srv)) ||
			FAILED(device->CreateUnorderedAccessView(sharpened.d3d.Get(), nullptr, &sharpened_uav)))
		{ log("DLSS: shared texture creation failed"); failed = true; return false; }
		width = w; height = h; out_width = ow; out_height = oh;
		NVSDK_NGX_DLSS_Create_Params params{};
		params.Feature.InWidth = w; params.Feature.InHeight = h;
		params.Feature.InTargetWidth = ow; params.Feature.InTargetHeight = oh;
		const float ratio = float(w) / float(ow);
		params.Feature.InPerfQualityValue = ratio > 0.99f ? NVSDK_NGX_PerfQuality_Value_DLAA : ratio > 0.62f ? NVSDK_NGX_PerfQuality_Value_MaxQuality :
			ratio > 0.54f ? NVSDK_NGX_PerfQuality_Value_Balanced : ratio > 0.42f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
		params.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes; // LDR, not inverted depth
		for (const char *key : { NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
				NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
				NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraQuality })
			parameters->Set(key, model);
		created_model = model;
		const auto result = NGX_D3D11_CREATE_DLSS_EXT(ctx.Get(), &feature, parameters, &params);
		log("DLSS create %ux%u -> %ux%u model %u result=0x%08x", w, h, ow, oh, model, result);
		if (NVSDK_NGX_FAILED(result)) { failed = true; return false; }
		return true;
	}

	// invvp / prevvp: 16 floats, row major as the game stores them (4 rows of vec4).
	// The game's colour and depth hold the render image in their lower-left w x h. The result (ow x oh)
	// is copied into dest: game_color itself for DLAA, a full-size texture of the add-on for SR.
	// inv_scale: what screen uv is multiplied by for the inverse matrix (the render fraction or 1).
	bool run(GLuint game_color, GLuint game_depth, UINT w, UINT h, UINT ow, UINT oh, const float inv_scale[2],
		const float *invvp, const float *prevvp, const float jitter[2], uint64_t frame, bool reset, float sharpness, GLuint dest) {
		if (!ready || failed) return false;
		if (!feature) log("DLSS run: creating feature");
		if (!ensure(w, h, ow, oh)) return false;
		HANDLE objects[5] = { color.object, depth.object, motion.object, output.object, sharpened.object };
		if (evaluations < 3) log("DLSS run: lock, copy, GL pass");
		if (!interop::wglDXLockObjectsNV(gl_device, 5, objects)) { log("DLSS: lock failed (%lu)", GetLastError()); failed = true; return false; }
		interop::glCopyImageSubData(game_color, GL_TEXTURE_2D, 0, 0, 0, 0, color.gl, GL_TEXTURE_2D, 0, 0, 0, 0, w, h, 1);
		{
			const GlState saved;
			interop::glBindFramebuffer(interop::GL_FRAMEBUFFER_, fbo);
			interop::glFramebufferTexture2D(interop::GL_FRAMEBUFFER_, interop::GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D, depth.gl, 0);
			interop::glFramebufferTexture2D(interop::GL_FRAMEBUFFER_, interop::GL_COLOR_ATTACHMENT1_, GL_TEXTURE_2D, motion.gl, 0);
			if (interop::glCheckFramebufferStatus(interop::GL_FRAMEBUFFER_) == interop::GL_FRAMEBUFFER_COMPLETE_) {
				glDisable(interop::GL_BLEND_); glDisable(interop::GL_DEPTH_TEST_); glDisable(interop::GL_CULL_FACE_);
				glDisable(interop::GL_SCISSOR_TEST_); glDisable(interop::GL_STENCIL_TEST_); glDisable(interop::GL_FRAMEBUFFER_SRGB_);
				glColorMask(1, 1, 1, 1);
				interop::glViewportIndexedf(0, 0, 0, float(w), float(h));
				interop::glUseProgram(program);
				interop::glBindVertexArray(vao);
				interop::glActiveTexture(interop::GL_TEXTURE0_ + 15);
				glBindTexture(GL_TEXTURE_2D, game_depth);
				interop::glBindSampler(15, sampler);
				interop::glUniform1i(u_depth, 15);
				interop::glUniform4fv(u_inv, 4, invvp);
				interop::glUniform4fv(u_prev, 4, prevvp);
				interop::glUniform2f(u_jitter, jitter[0], jitter[1]);
				interop::glUniform2f(u_size, float(w), float(h));
				interop::glUniform2f(u_inv_scale, inv_scale[0], inv_scale[1]);
				// Forward z with near plane 6 and no far plane: window depth = 1 - 6 / view distance.
				interop::glUniform1f(u_near_depth, hands_distance > 6.0f ? 1.0f - 6.0f / hands_distance : 0.0f);
				glDrawArrays(interop::GL_TRIANGLES_, 0, 3);
				if (draw_objects) draw_objects(depth.gl, motion.gl, w, h, jitter);
			}
		}
		const bool do_reset = reset || last_eval == ~0ull || last_eval + 1 != frame;
		if (recorder) recorder(*this, 0, w, h, ow, oh, do_reset, jitter, 0);
		interop::wglDXUnlockObjectsNV(gl_device, 5, objects);

		if (evaluations < 3) log("DLSS run: evaluate");
		NVSDK_NGX_D3D11_DLSS_Eval_Params params{};
		params.Feature.pInColor = color.d3d.Get(); params.Feature.pInOutput = output.d3d.Get();
		params.pInDepth = depth.d3d.Get(); params.pInMotionVectors = motion.d3d.Get();
		params.InRenderSubrectDimensions.Width = w; params.InRenderSubrectDimensions.Height = h;
		params.InMVScaleX = params.InMVScaleY = 1;
		params.InJitterOffsetX = jitter[0] * report_sign[0]; params.InJitterOffsetY = jitter[1] * report_sign[1];
		params.InReset = do_reset;
		const auto result = NGX_D3D11_EVALUATE_DLSS_EXT(ctx.Get(), feature, parameters, &params);
		if (NVSDK_NGX_FAILED(result)) { failed = true; log("DLSS evaluate failed=0x%08x", result); return false; }
		if (last_eval == ~0ull) log("DLSS evaluate ok, jitter=(%g,%g)", jitter[0], jitter[1]);
		last_eval = frame; ++evaluations;
		const bool sharpen = sharpness > 0.001f;
		if (sharpen) {
			const float values[4] = { sharpness, 0, 0, 0 };
			ctx->UpdateSubresource(sharpen_constants.Get(), 0, nullptr, values, 0, 0);
			ID3D11ShaderResourceView *input = output_srv.Get(); ID3D11UnorderedAccessView *target = sharpened_uav.Get();
			ID3D11Buffer *constants = sharpen_constants.Get();
			ctx->CSSetShader(sharpen_shader.Get(), nullptr, 0);
			ctx->CSSetConstantBuffers(0, 1, &constants);
			ctx->CSSetShaderResources(0, 1, &input);
			ctx->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
			ctx->Dispatch((ow + 7) / 8, (oh + 7) / 8, 1);
			ctx->ClearState();
		}

		if (evaluations < 3) log("DLSS run: copy back");
		if (!interop::wglDXLockObjectsNV(gl_device, 5, objects)) { failed = true; return false; }
		const GLuint result_texture = sharpen ? sharpened.gl : output.gl;
		interop::glCopyImageSubData(result_texture, GL_TEXTURE_2D, 0, 0, 0, 0, dest, GL_TEXTURE_2D, 0, 0, 0, 0, ow, oh, 1);
		if (recorder) recorder(*this, 1, w, h, ow, oh, do_reset, jitter, result_texture);
		interop::wglDXUnlockObjectsNV(gl_device, 5, objects);
		return true;
	}

	// For OptiScaler's menu: evaluate the last frame's inputs again and drop the result. The game pauses when it
	// loses focus and stops reaching run(), and OptiScaler's menu then reports DLSS as unused.
	// last_eval stays as it was, so the next real frame resets the history.
	void evaluate_idle() {
		if (!ready || failed || !feature || last_eval == ~0ull) return;
		NVSDK_NGX_D3D11_DLSS_Eval_Params params{};
		params.Feature.pInColor = color.d3d.Get(); params.Feature.pInOutput = output.d3d.Get();
		params.pInDepth = depth.d3d.Get(); params.pInMotionVectors = motion.d3d.Get();
		params.InRenderSubrectDimensions.Width = width; params.InRenderSubrectDimensions.Height = height;
		params.InMVScaleX = params.InMVScaleY = 1;
		params.InReset = 1;
		const auto result = NGX_D3D11_EVALUATE_DLSS_EXT(ctx.Get(), feature, parameters, &params);
		if (NVSDK_NGX_FAILED(result)) { failed = true; log("DLSS idle evaluate failed=0x%08x", result); }
	}

	void stop() {
		release_feature();
		if (parameters) NVSDK_NGX_D3D11_DestroyParameters(parameters);
		parameters = nullptr;
		if (ngx && device) NVSDK_NGX_D3D11_Shutdown1(device.Get());
		ngx = false;
		if (fbo) interop::glDeleteFramebuffers(1, &fbo);
		if (blit_fbo) interop::glDeleteFramebuffers(1, &blit_fbo);
		if (gl_device) interop::wglDXCloseDeviceNV(gl_device);
		gl_device = nullptr; fbo = blit_fbo = 0; ready = failed = false;
		sharpen_shader.Reset(); sharpen_constants.Reset();
		ctx.Reset(); device.Reset();
	}
};
}
